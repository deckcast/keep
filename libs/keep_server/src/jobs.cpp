// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors
#include <deckcast/keep/jobs.hpp>

#include <array>
#include <utility>

#include "sql_util.hpp"

namespace dc::keep {

namespace {

using db::Value;
using detail::as_int;
using detail::as_json;
using detail::as_text;
using detail::is_null;
using json = nlohmann::json;

/// The names of the job kinds, by the kind number.
constexpr std::array<const char*, 3> kind_names = {"", "scan", "hash"};

/// The names of the job states, by the state number.
constexpr std::array<const char*, 6> state_names = {"", "queued", "running", "done", "failed", "cancelled"};

/// The columns of keep_job, in the order of read_job().
constexpr std::string_view job_columns =
    "id, kind, job_state, storage_id, options, host_id, requested_by, progress_done, progress_total, result, "
    "message, cancel_requested, created_ms, started_ms, finished_ms";

/// The longest message that a job keeps, in bytes. Firebird keeps at most 4000 characters.
constexpr std::size_t max_message_bytes = 2000;

/// The longest JSON text of a result, in bytes. Firebird keeps at most 8000 characters.
constexpr std::size_t max_result_bytes = 7000;

/// Cuts a UTF-8 text to at most n bytes, at the start of a character.
std::string cut_utf8(std::string_view text, std::size_t n) {
    if (text.size() <= n) {
        return std::string(text);
    }
    while (n > 0 && (static_cast<unsigned char>(text[n]) & 0xC0U) == 0x80U) {
        --n;
    }
    return std::string(text.substr(0, n));
}

/// Gives the JSON text of a result that fits in the column: long lists become shorter until it fits,
/// and their full length goes to "<name>_count".
std::string result_text(json result) {
    std::string text = result.dump();
    if (text.size() <= max_result_bytes) {
        return text;
    }
    for (std::size_t keep = 100; keep > 0; keep /= 2) {
        for (auto& [key, value] : result.items()) {
            if (value.is_array() && value.size() > keep) {
                if (!result.contains(key + "_count")) {
                    result[key + "_count"] = value.size();
                }
                value.erase(value.begin() + static_cast<std::ptrdiff_t>(keep), value.end());
            }
        }
        text = result.dump();
        if (text.size() <= max_result_bytes) {
            return text;
        }
    }
    return json{{"truncated", true}}.dump();
}

/// Reads a job row.
Job read_job(const std::vector<Value>& row) {
    Job j;
    j.id = as_int(row[0]);
    auto kind = parse_job_kind(as_text(row[1]));
    j.kind = kind ? kind.value() : JobKind::scan;
    j.state = static_cast<JobState>(as_int(row[2]));
    if (!is_null(row[3])) {
        j.storage = as_int(row[3]);
    }
    j.options = as_json(row[4]);
    if (!is_null(row[5])) {
        j.host = as_int(row[5]);
    }
    j.requested_by = as_text(row[6]);
    j.done = as_int(row[7]);
    j.total = as_int(row[8]);
    j.result = as_json(row[9]);
    j.message = as_text(row[10]);
    j.cancel_requested = as_int(row[11]) != 0;
    j.created_ms = as_int(row[12]);
    j.started_ms = as_int(row[13]);
    j.finished_ms = as_int(row[14]);
    return j;
}

/// Runs a query and reads its rows as jobs.
Result<std::vector<Job>> query_jobs(db::Connection& connection, std::string_view sql, std::span<const Value> values) {
    auto statement = connection.prepare(sql);
    if (!statement) {
        return statement.error();
    }
    db::Statement& s = *statement.value();
    if (auto bound = s.bind_all(values); !bound) {
        return bound.error();
    }
    std::vector<Job> out;
    std::vector<Value> row(static_cast<std::size_t>(s.column_count()));
    while (true) {
        auto step = s.step();
        if (!step) {
            return step.error();
        }
        if (!step.value()) {
            break;
        }
        for (int c = 0; c < s.column_count(); ++c) {
            row[static_cast<std::size_t>(c)] = s.column(c);
        }
        out.push_back(read_job(row));
    }
    return out;
}

/// Runs an update and the record of the change in one transaction.
Result<std::int64_t> update_and_record(db::Connection& connection, std::string_view sql,
                                       std::initializer_list<Value> values, std::int64_t id) {
    auto tx = db::Transaction::begin(connection);
    if (!tx) {
        return tx.error();
    }
    auto ran = connection.run(sql, values);
    if (!ran) {
        return ran.error();
    }
    if (ran.value() > 0) {
        if (auto recorded = detail::record_change(connection, "job", id, db::ChangeType::update); !recorded) {
            return recorded.error();
        }
    }
    if (auto committed = tx.value().commit(); !committed) {
        return committed.error();
    }
    return ran.value();
}

}  // namespace

/// Looks the name up in the table of kind names.
const char* to_string(JobKind kind) noexcept {
    const auto i = static_cast<std::size_t>(kind);
    return i < kind_names.size() ? kind_names[i] : "";
}

/// Compares the text with each kind name.
Result<JobKind> parse_job_kind(std::string_view text) {
    for (std::size_t i = 1; i < kind_names.size(); ++i) {
        if (text == kind_names[i]) {
            return static_cast<JobKind>(i);
        }
    }
    return Error{ErrorCode::invalid_argument, "Unknown job kind: \"" + std::string(text) + "\"."};
}

/// Looks the name up in the table of state names.
const char* to_string(JobState state) noexcept {
    const auto i = static_cast<std::size_t>(state);
    return i < state_names.size() ? state_names[i] : "";
}

/// Compares the text with each state name.
Result<JobState> parse_job_state(std::string_view text) {
    for (std::size_t i = 1; i < state_names.size(); ++i) {
        if (text == state_names[i]) {
            return static_cast<JobState>(i);
        }
    }
    return Error{ErrorCode::invalid_argument, "Unknown job state: \"" + std::string(text) + "\"."};
}

/// Done, failed and cancelled are final.
bool is_finished(JobState state) noexcept {
    return state == JobState::done || state == JobState::failed || state == JobState::cancelled;
}

/// Writes all fields. A missing storage or host is null.
json to_json(const Job& job) {
    return json{{"id", job.id},
                {"kind", to_string(job.kind)},
                {"state", to_string(job.state)},
                {"storage", job.storage ? json(*job.storage) : json(nullptr)},
                {"options", job.options},
                {"host", job.host ? json(*job.host) : json(nullptr)},
                {"requested_by", job.requested_by},
                {"done", job.done},
                {"total", job.total},
                {"result", job.result},
                {"message", job.message},
                {"cancel_requested", job.cancel_requested},
                {"created_ms", job.created_ms},
                {"started_ms", job.started_ms},
                {"finished_ms", job.finished_ms}};
}

/// Inserts the row and records the change in one transaction.
Result<std::int64_t> enqueue_job(db::Connection& connection, JobKind kind, std::optional<assets::StorageId> storage,
                                 const json& options, std::string_view requested_by) {
    if (!storage) {
        return Error{ErrorCode::invalid_argument, "A scan or a hash job needs a storage."};
    }
    if (!options.is_object() && !options.is_null()) {
        return Error{ErrorCode::invalid_argument, "The options of a job must be a JSON object."};
    }
    auto tx = db::Transaction::begin(connection);
    if (!tx) {
        return tx.error();
    }
    auto ran = connection.run(
        "INSERT INTO keep_job (kind, job_state, storage_id, options, host_id, requested_by, progress_done, "
        "progress_total, result, message, cancel_requested, created_ms, started_ms, finished_ms) "
        "VALUES (?, ?, ?, ?, NULL, ?, 0, 0, '{}', '', 0, ?, 0, 0)",
        {std::string(to_string(kind)), static_cast<std::int64_t>(JobState::queued), *storage,
         cut_utf8(options.is_null() ? std::string("{}") : options.dump(), 3000), cut_utf8(requested_by, 1000),
         detail::now_ms()});
    if (!ran) {
        return ran.error();
    }
    const std::int64_t id = connection.last_insert_id();
    if (auto recorded = detail::record_change(connection, "job", id, db::ChangeType::insert); !recorded) {
        return recorded.error();
    }
    if (auto committed = tx.value().commit(); !committed) {
        return committed.error();
    }
    return id;
}

/// Selects one row by ID.
Result<std::optional<Job>> find_job(db::Connection& connection, std::int64_t id) {
    const Value values[] = {id};
    auto jobs = query_jobs(connection, "SELECT " + std::string(job_columns) + " FROM keep_job WHERE id = ?", values);
    if (!jobs) {
        return jobs.error();
    }
    if (jobs.value().empty()) {
        return std::optional<Job>{};
    }
    return std::optional<Job>{std::move(jobs.value().front())};
}

/// Builds the WHERE clause from the filters and pages by descending ID.
Result<std::vector<Job>> list_jobs(db::Connection& connection, const JobQuery& query) {
    if (query.limit < 1 || query.limit > 500) {
        return Error{ErrorCode::invalid_argument, "The limit must be 1 to 500."};
    }
    std::string sql = "SELECT " + std::string(job_columns) + " FROM keep_job WHERE 1 = 1";
    std::vector<Value> values;
    values.reserve(4);  // At most four filters. Also avoids a false -Wstringop-overflow of GCC 13 at -O3.
    if (query.state) {
        sql += " AND job_state = ?";
        values.emplace_back(static_cast<std::int64_t>(*query.state));
    }
    if (query.kind) {
        sql += " AND kind = ?";
        values.emplace_back(std::string(to_string(*query.kind)));
    }
    if (query.storage) {
        sql += " AND storage_id = ?";
        values.emplace_back(*query.storage);
    }
    if (query.before > 0) {
        sql += " AND id < ?";
        values.emplace_back(query.before);
    }
    sql += " ORDER BY id DESC" + detail::limit_clause(connection.backend(), query.limit);
    return query_jobs(connection, sql, values);
}

/// Selects the oldest queued rows.
Result<std::vector<Job>> queued_jobs(db::Connection& connection, int limit) {
    const Value values[] = {static_cast<std::int64_t>(JobState::queued)};
    return query_jobs(connection,
                      "SELECT " + std::string(job_columns) + " FROM keep_job WHERE job_state = ? ORDER BY id" +
                          detail::limit_clause(connection.backend(), limit),
                      values);
}

/// A compare-and-set update: only one worker sees one changed row. This works the same on all back
/// ends, with no lock syntax.
Result<bool> claim_job(db::Connection& connection, std::int64_t id, assets::HostId host, std::int64_t now_ms) {
    auto changed = update_and_record(
        connection,
        "UPDATE keep_job SET job_state = ?, host_id = ?, started_ms = ? WHERE id = ? AND job_state = ? "
        "AND cancel_requested = 0",
        {static_cast<std::int64_t>(JobState::running), host, now_ms, id, static_cast<std::int64_t>(JobState::queued)},
        id);
    if (!changed) {
        return changed.error();
    }
    return changed.value() == 1;
}

/// Updates the two progress columns.
Result<void> set_job_progress(db::Connection& connection, std::int64_t id, std::int64_t done, std::int64_t total) {
    auto changed = update_and_record(
        connection, "UPDATE keep_job SET progress_done = ?, progress_total = ? WHERE id = ?", {done, total, id}, id);
    if (!changed) {
        return changed.error();
    }
    return {};
}

/// Writes the final state, the result and the message.
Result<void> finish_job(db::Connection& connection, std::int64_t id, JobState state, const json& result,
                        std::string_view message, std::int64_t now_ms) {
    if (!is_finished(state)) {
        return Error{ErrorCode::invalid_argument, "A job finishes as done, failed or cancelled."};
    }
    auto changed = update_and_record(
        connection, "UPDATE keep_job SET job_state = ?, result = ?, message = ?, finished_ms = ? WHERE id = ?",
        {static_cast<std::int64_t>(state), result_text(result.is_object() ? result : json::object()),
         cut_utf8(message, max_message_bytes), now_ms, id},
        id);
    if (!changed) {
        return changed.error();
    }
    if (changed.value() == 0) {
        return Error{ErrorCode::not_found, "The job does not exist."};
    }
    return {};
}

/// Cancels a queued job at once, or sets the flag of a running job.
Result<JobState> request_cancel(db::Connection& connection, std::int64_t id, std::int64_t now_ms) {
    auto cancelled = update_and_record(
        connection,
        "UPDATE keep_job SET job_state = ?, cancel_requested = 1, finished_ms = ?, message = ? "
        "WHERE id = ? AND job_state = ?",
        {static_cast<std::int64_t>(JobState::cancelled), now_ms, std::string("Cancelled before it started."), id,
         static_cast<std::int64_t>(JobState::queued)},
        id);
    if (!cancelled) {
        return cancelled.error();
    }
    if (cancelled.value() == 1) {
        return JobState::cancelled;
    }
    auto flagged =
        update_and_record(connection, "UPDATE keep_job SET cancel_requested = 1 WHERE id = ? AND job_state = ?",
                          {id, static_cast<std::int64_t>(JobState::running)}, id);
    if (!flagged) {
        return flagged.error();
    }
    if (flagged.value() == 1) {
        return JobState::running;
    }
    auto job = find_job(connection, id);
    if (!job) {
        return job.error();
    }
    if (!job.value()) {
        return Error{ErrorCode::not_found, "The job does not exist."};
    }
    return Error{ErrorCode::conflict, "The job is already " + std::string(to_string(job.value()->state)) + "."};
}

/// Reads the flag.
Result<bool> cancel_requested(db::Connection& connection, std::int64_t id) {
    auto rows = connection.query("SELECT cancel_requested FROM keep_job WHERE id = ?", {id});
    if (!rows) {
        return rows.error();
    }
    if (rows.value().rows.empty()) {
        return Error{ErrorCode::not_found, "The job does not exist."};
    }
    return as_int(rows.value().rows.front()[0]) != 0;
}

/// Updates all running rows of the host, then records one change for each.
Result<std::int64_t> fail_running_jobs(db::Connection& connection, assets::HostId host, std::string_view message,
                                       std::int64_t now_ms) {
    auto rows = connection.query("SELECT id FROM keep_job WHERE job_state = ? AND host_id = ?",
                                 {static_cast<std::int64_t>(JobState::running), host});
    if (!rows) {
        return rows.error();
    }
    std::int64_t count = 0;
    for (const auto& row : rows.value().rows) {
        const std::int64_t id = as_int(row[0]);
        auto changed = update_and_record(
            connection,
            "UPDATE keep_job SET job_state = ?, message = ?, finished_ms = ? WHERE id = ? AND job_state = ?",
            {static_cast<std::int64_t>(JobState::failed), cut_utf8(message, max_message_bytes), now_ms, id,
             static_cast<std::int64_t>(JobState::running)},
            id);
        if (!changed) {
            return changed.error();
        }
        count += changed.value();
    }
    return count;
}

/// Counts the queued and running rows of the kind and storage.
Result<bool> has_open_job(db::Connection& connection, JobKind kind, assets::StorageId storage) {
    auto rows =
        connection.query("SELECT COUNT(*) FROM keep_job WHERE kind = ? AND storage_id = ? AND job_state IN (?, ?)",
                         {std::string(to_string(kind)), storage, static_cast<std::int64_t>(JobState::queued),
                          static_cast<std::int64_t>(JobState::running)});
    if (!rows) {
        return rows.error();
    }
    return !rows.value().rows.empty() && as_int(rows.value().rows.front()[0]) > 0;
}

/// Selects the largest creation time of the kind and storage.
Result<std::int64_t> last_job_ms(db::Connection& connection, JobKind kind, assets::StorageId storage) {
    auto rows = connection.query("SELECT MAX(created_ms) FROM keep_job WHERE kind = ? AND storage_id = ?",
                                 {std::string(to_string(kind)), storage});
    if (!rows) {
        return rows.error();
    }
    if (rows.value().rows.empty()) {
        return std::int64_t{0};
    }
    return as_int(rows.value().rows.front()[0]);
}

}  // namespace dc::keep
