// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors
#include <deckcast/assets/scan.hpp>
#include <deckcast/keep/runner.hpp>

#include <algorithm>
#include <utility>

#include "sql_util.hpp"

namespace dc::keep {

namespace {

using json = nlohmann::json;

/// The number of queued jobs that one look reads.
constexpr int queued_page = 20;

/// Gives the report of a scan as JSON.
json report_json(const assets::ScanReport& r) {
    return json{{"files", r.files},         {"unchanged", r.unchanged},   {"changed", r.changed},
                {"restored", r.restored},   {"corrupt", r.corrupt},       {"missing", r.missing},
                {"moved", r.moved},         {"registered", r.registered}, {"part_files_removed", r.part_files_removed},
                {"new_files", r.new_files}, {"warnings", r.warnings}};
}

/// Gives the report of a hash check as JSON.
json report_json(const assets::VerifyReport& r) {
    return json{{"checked", r.checked}, {"ok", r.ok},         {"corrupt", r.corrupt},
                {"missing", r.missing}, {"filled", r.filled}, {"skipped", r.skipped}};
}

/// Reads a boolean option of a job. A missing or wrong value gives the fallback.
bool bool_option(const json& options, const char* name, bool fallback) {
    const auto it = options.find(name);
    return it != options.end() && it->is_boolean() ? it->get<bool>() : fallback;
}

}  // namespace

/// Keeps the settings. A setting of 0 threads gives one thread.
JobRunner::JobRunner(StorePool& pool, assets::HostId self, RunnerSettings settings)
    : pool_(pool), self_(self), settings_(settings) {
    settings_.threads = std::max<std::size_t>(settings_.threads, 1);
}

/// Stops the threads before the members go.
JobRunner::~JobRunner() {
    stop();
}

/// Fails the jobs that the last run of keepd left, then starts the threads.
Result<void> JobRunner::start() {
    {
        auto lease = pool_.acquire();
        if (!lease) {
            return lease.error();
        }
        auto failed =
            fail_running_jobs(lease.value()->connection(), self_, "keepd stopped while the job ran.", detail::now_ms());
        if (!failed) {
            return failed.error();
        }
    }
    std::lock_guard lock(mutex_);
    stopping_ = false;
    for (std::size_t i = 0; i < settings_.threads; ++i) {
        threads_.emplace_back([this] { loop(); });
    }
    return {};
}

/// Sets the stop flag and the cancel flag of each running job, then joins the threads.
void JobRunner::stop() {
    std::vector<std::thread> threads;
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
        for (auto& [id, flag] : running_) {
            flag->store(true);
        }
        threads.swap(threads_);
    }
    wake_.notify_all();
    for (auto& t : threads) {
        if (t.joinable()) {
            t.join();
        }
    }
}

/// Sets the wake flag and wakes one waiting thread.
void JobRunner::wake() {
    {
        std::lock_guard lock(mutex_);
        woken_ = true;
    }
    wake_.notify_one();
}

/// Sets the flag of the job when it runs in this process.
void JobRunner::cancel(std::int64_t job) {
    std::lock_guard lock(mutex_);
    if (auto it = running_.find(job); it != running_.end()) {
        it->second->store(true);
    }
}

/// Runs jobs until no job is ready, then waits for the poll time or a wake.
void JobRunner::loop() {
    while (true) {
        {
            std::lock_guard lock(mutex_);
            if (stopping_) {
                return;
            }
        }
        auto ran = run_one();
        if (ran && ran.value() != 0) {
            continue;
        }
        std::unique_lock lock(mutex_);
        wake_.wait_for(lock, settings_.poll, [this] { return stopping_ || woken_; });
        woken_ = false;
    }
}

/// Looks for an online mount of the storage of the job on the host.
bool JobRunner::can_run(assets::AssetStore& store, assets::HostId self, const Job& job) {
    if (!job.storage) {
        return false;
    }
    auto mounts = store.mounts(self);
    if (!mounts) {
        return false;
    }
    return std::any_of(mounts.value().begin(), mounts.value().end(), [&](const assets::Mount& m) {
        return m.storage == *job.storage && m.enabled && m.state == assets::MountState::online;
    });
}

/// Reads the oldest queued jobs, and claims the first that the host can run.
Result<std::int64_t> JobRunner::run_one() {
    auto lease = pool_.acquire();
    if (!lease) {
        return lease.error();
    }
    auto& store = *lease.value();
    auto queued = queued_jobs(store.connection(), queued_page);
    if (!queued) {
        return queued.error();
    }
    for (const auto& job : queued.value()) {
        if (!can_run(store, self_, job)) {
            continue;
        }
        auto claimed = claim_job(store.connection(), job.id, self_, detail::now_ms());
        if (!claimed) {
            return claimed.error();
        }
        if (!claimed.value()) {
            continue;
        }
        execute(store, job);
        return job.id;
    }
    return std::int64_t{0};
}

/// Runs scan_storage() or verify_storage() with a progress callback that writes the progress at most
/// once in each interval and reads the cancel flag of the table at the same time.
void JobRunner::execute(assets::AssetStore& store, const Job& job) {
    auto flag = std::make_shared<std::atomic<bool>>(false);
    {
        std::lock_guard lock(mutex_);
        running_[job.id] = flag;
        if (stopping_) {
            flag->store(true);
        }
    }
    db::Connection& connection = store.connection();
    std::int64_t last_write = 0;
    auto progress = [&](std::int64_t done, std::int64_t total) {
        const std::int64_t now = detail::now_ms();
        if (now - last_write >= settings_.progress_interval_ms && !connection.in_transaction()) {
            last_write = now;
            (void)set_job_progress(connection, job.id, done, total);
            if (auto wanted = cancel_requested(connection, job.id); wanted && wanted.value()) {
                flag->store(true);
            }
        }
        return !flag->load();
    };

    JobState state = JobState::done;
    json result = json::object();
    std::string message;
    switch (job.kind) {
        case JobKind::scan: {
            assets::ScanOptions options;
            options.hash = bool_option(job.options, "hash", false);
            options.register_new = bool_option(job.options, "register", false);
            options.progress = progress;
            auto report = assets::scan_storage(store, *job.storage, self_, options);
            if (!report) {
                state = JobState::failed;
                message = report.error().message;
            } else {
                result = report_json(report.value());
                if (report.value().cancelled) {
                    state = JobState::cancelled;
                    message = "Cancelled.";
                }
            }
            break;
        }
        case JobKind::hash: {
            assets::VerifyOptions options;
            options.fill_missing_hash = true;
            options.older_than_ms =
                bool_option(job.options, "all", false) ? 0 : detail::now_ms() - settings_.verify_age_ms;
            options.progress = progress;
            options.cancel = flag.get();
            auto report = assets::verify_storage(store, *job.storage, self_, options);
            if (!report) {
                state = JobState::failed;
                message = report.error().message;
            } else {
                result = report_json(report.value());
                if (report.value().cancelled) {
                    state = JobState::cancelled;
                    message = "Cancelled.";
                }
            }
            break;
        }
    }
    // A failed write of the final state leaves the job running; the next start() sets it to failed.
    (void)finish_job(connection, job.id, state, result, message, detail::now_ms());
    std::lock_guard lock(mutex_);
    running_.erase(job.id);
}

/// Adds the jobs whose interval passed, for each online mount of the host.
Result<int> JobRunner::schedule(std::int64_t now_ms) {
    auto lease = pool_.acquire();
    if (!lease) {
        return lease.error();
    }
    auto& store = *lease.value();
    auto mounts = store.mounts(self_);
    if (!mounts) {
        return mounts.error();
    }
    int added = 0;
    const std::pair<JobKind, std::int64_t> plans[] = {{JobKind::scan, settings_.scan_every_ms},
                                                      {JobKind::hash, settings_.hash_every_ms}};
    for (const auto& mount : mounts.value()) {
        if (!mount.enabled || mount.state != assets::MountState::online) {
            continue;
        }
        for (const auto& [kind, every] : plans) {
            if (every <= 0) {
                continue;
            }
            auto open = has_open_job(store.connection(), kind, mount.storage);
            if (!open) {
                return open.error();
            }
            if (open.value()) {
                continue;
            }
            auto last = last_job_ms(store.connection(), kind, mount.storage);
            if (!last) {
                return last.error();
            }
            if (last.value() != 0 && now_ms - last.value() < every) {
                continue;
            }
            auto id = enqueue_job(store.connection(), kind, mount.storage, json::object(), "schedule");
            if (!id) {
                return id.error();
            }
            ++added;
        }
    }
    if (added > 0) {
        wake();
    }
    return added;
}

}  // namespace dc::keep
