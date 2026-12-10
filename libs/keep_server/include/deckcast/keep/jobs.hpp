// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors
#pragma once

/// @file
/// The cataloguing jobs of Keep: the table keep_job of the module "keep". A job is a row with a
/// kind, a state, progress and a result. A worker of a Keep server takes a queued job with a
/// compare-and-set update, so that two Keep servers do not run the same job. See docs/design.md,
/// section 5, and docs/api.md, "Jobs".

#include <deckcast/assets/types.hpp>
#include <deckcast/base/result.hpp>
#include <deckcast/db/connection.hpp>

#include <nlohmann/json.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dc::keep {

/// The kind of a job.
enum class JobKind : std::uint8_t {
    scan = 1,  ///< Scan and reconcile one storage (spec section 8).
    hash = 2,  ///< Compute and compare the hashes of the replicas of one storage (spec section 8.1).
};

/// The state of a job.
enum class JobState : std::uint8_t {
    queued = 1,     ///< Waits for a worker.
    running = 2,    ///< A worker runs it.
    done = 3,       ///< Finished with no error.
    failed = 4,     ///< Stopped with an error. The message tells why.
    cancelled = 5,  ///< A person cancelled it.
};

/// Gives the name of a job kind: "scan" or "hash".
[[nodiscard]] const char* to_string(JobKind kind) noexcept;

/// Reads the name of a job kind. An unknown name gives ErrorCode::invalid_argument.
[[nodiscard]] Result<JobKind> parse_job_kind(std::string_view text);

/// Gives the name of a job state: "queued", "running", "done", "failed" or "cancelled".
[[nodiscard]] const char* to_string(JobState state) noexcept;

/// Reads the name of a job state. An unknown name gives ErrorCode::invalid_argument.
[[nodiscard]] Result<JobState> parse_job_state(std::string_view text);

/// Tells if a job in this state is finished: done, failed or cancelled.
[[nodiscard]] bool is_finished(JobState state) noexcept;

/// One job.
struct Job {
    std::int64_t id{0};                        ///< The database key.
    JobKind kind{JobKind::scan};               ///< What the job does.
    JobState state{JobState::queued};          ///< The state.
    std::optional<assets::StorageId> storage;  ///< The storage of a scan or a hash job.
    nlohmann::json options;                    ///< The options of the job, as a JSON object.
    std::optional<assets::HostId> host;        ///< The host that runs or ran the job.
    std::string requested_by;                  ///< The name of the token, or "schedule".
    std::int64_t done{0};                      ///< The progress: the items that are done.
    std::int64_t total{0};                     ///< The progress: all items, or 0 when not known yet.
    nlohmann::json result;                     ///< The result: the report of the job, as a JSON object.
    std::string message;                       ///< The error of a failed job, or a note.
    bool cancel_requested{false};              ///< True when a person asked to stop a running job.
    std::int64_t created_ms{0};                ///< When the job was added, in ms since 1970.
    std::int64_t started_ms{0};                ///< When a worker took it, or 0.
    std::int64_t finished_ms{0};               ///< When it finished, or 0.
};

/// Gives a job as JSON. See docs/api.md.
[[nodiscard]] nlohmann::json to_json(const Job& job);

/// The filters of list_jobs().
struct JobQuery {
    std::optional<JobState> state;             ///< Only jobs in this state.
    std::optional<JobKind> kind;               ///< Only jobs of this kind.
    std::optional<assets::StorageId> storage;  ///< Only jobs of this storage.
    std::int64_t before{0};                    ///< Only jobs with a lower ID, for the next page. 0: no limit.
    int limit{100};                            ///< The page size, 1 to 500.
};

/// Adds a queued job and records the change. Gives its ID. A scan or a hash job needs a storage.
[[nodiscard]] Result<std::int64_t> enqueue_job(db::Connection& connection, JobKind kind,
                                               std::optional<assets::StorageId> storage, const nlohmann::json& options,
                                               std::string_view requested_by);

/// Finds a job. Gives no value when it does not exist.
[[nodiscard]] Result<std::optional<Job>> find_job(db::Connection& connection, std::int64_t id);

/// Gives the jobs that match the query, newest first.
[[nodiscard]] Result<std::vector<Job>> list_jobs(db::Connection& connection, const JobQuery& query);

/// Gives the queued jobs, oldest first, at most the limit.
[[nodiscard]] Result<std::vector<Job>> queued_jobs(db::Connection& connection, int limit);

/// Takes a queued job for the host: sets it running if it is still queued. Gives false when an
/// other worker took it first, or when it is no longer queued.
[[nodiscard]] Result<bool> claim_job(db::Connection& connection, std::int64_t id, assets::HostId host,
                                     std::int64_t now_ms);

/// Writes the progress of a running job, and records the change.
[[nodiscard]] Result<void> set_job_progress(db::Connection& connection, std::int64_t id, std::int64_t done,
                                            std::int64_t total);

/// Sets the final state, the result and the message of a job, and records the change.
[[nodiscard]] Result<void> finish_job(db::Connection& connection, std::int64_t id, JobState state,
                                      const nlohmann::json& result, std::string_view message, std::int64_t now_ms);

/// Asks to stop a job. A queued job becomes cancelled at once. A running job gets the cancel flag,
/// and its worker stops it. Gives the state of the job after the request. A finished job gives
/// ErrorCode::conflict; a job that does not exist gives ErrorCode::not_found.
[[nodiscard]] Result<JobState> request_cancel(db::Connection& connection, std::int64_t id, std::int64_t now_ms);

/// Tells if a person asked to stop the job.
[[nodiscard]] Result<bool> cancel_requested(db::Connection& connection, std::int64_t id);

/// Sets the running jobs of the host to failed, for example after keepd stopped. Gives the number.
[[nodiscard]] Result<std::int64_t> fail_running_jobs(db::Connection& connection, assets::HostId host,
                                                     std::string_view message, std::int64_t now_ms);

/// Tells if the storage has a queued or running job of the kind.
[[nodiscard]] Result<bool> has_open_job(db::Connection& connection, JobKind kind, assets::StorageId storage);

/// Gives when the newest job of the kind for the storage was added, or 0 when there is none.
[[nodiscard]] Result<std::int64_t> last_job_ms(db::Connection& connection, JobKind kind, assets::StorageId storage);

}  // namespace dc::keep
