// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors
#pragma once

/// @file
/// The job runner of keepd: worker threads that take queued jobs (jobs.hpp) and run them with
/// dc_assets, and the schedule that adds the regular scans and hash checks. See docs/design.md,
/// section 5.

#include <deckcast/assets/types.hpp>
#include <deckcast/base/result.hpp>
#include <deckcast/keep/jobs.hpp>
#include <deckcast/keep/pool.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace dc::keep {

/// The settings of the job runner.
struct RunnerSettings {
    std::size_t threads{2};                       ///< The worker threads. Each one uses one store of the pool.
    std::chrono::milliseconds poll{2000};         ///< The time between two looks for queued jobs.
    std::int64_t progress_interval_ms{1000};      ///< The shortest time between two progress writes.
    std::int64_t verify_age_ms{30LL * 86400000};  ///< A hash job checks replicas verified before this age.
    std::int64_t scan_every_ms{3600000};          ///< The time between two scheduled scans of a storage. 0: none.
    std::int64_t hash_every_ms{86400000};         ///< The time between two scheduled hash jobs of a storage. 0: none.
};

/// Runs the jobs of one Keep host.
class JobRunner {
public:
    /// Uses the pool and the host of the Keep server. Does not start the threads.
    JobRunner(StorePool& pool, assets::HostId self, RunnerSettings settings = {});

    /// Stops the threads.
    ~JobRunner();

    JobRunner(const JobRunner&) = delete;
    JobRunner& operator=(const JobRunner&) = delete;

    /// Sets the jobs that the host left running to failed (keepd stopped while they ran), then
    /// starts the worker threads.
    [[nodiscard]] Result<void> start();

    /// Asks the running jobs to stop, and waits for the threads. A stopped job stays running in
    /// the table until the next start() sets it to failed.
    void stop();

    /// Wakes a worker, for example after a new job was added.
    void wake();

    /// Takes one queued job that this host can run, and runs it on the calling thread. Gives the ID
    /// of the job, or 0 when no job was ready. The tests and the benchmarks use it.
    [[nodiscard]] Result<std::int64_t> run_one();

    /// Tells a job that runs in this process to stop at its next check. request_cancel() in the
    /// table stops it too, within the progress interval.
    void cancel(std::int64_t job);

    /// Adds the scheduled scans and hash jobs of the storages that the host mounts online: one of
    /// each kind when the last one is older than its interval and none is open. Gives the number of
    /// new jobs.
    [[nodiscard]] Result<int> schedule(std::int64_t now_ms);

private:
    /// The loop of one worker thread.
    void loop();

    /// Tells if the host can run the job: its storage has an online mount on the host.
    [[nodiscard]] static bool can_run(assets::AssetStore& store, assets::HostId self, const Job& job);

    /// Runs a claimed job and writes its final state.
    void execute(assets::AssetStore& store, const Job& job);

    StorePool& pool_;
    assets::HostId self_;
    RunnerSettings settings_;
    std::mutex mutex_;
    std::condition_variable wake_;
    bool stopping_{false};
    bool woken_{false};
    std::vector<std::thread> threads_;
    std::map<std::int64_t, std::shared_ptr<std::atomic<bool>>> running_;  ///< The cancel flag of each running job.
};

}  // namespace dc::keep
