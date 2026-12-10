// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors
#include <deckcast/assets/paths.hpp>
#include <deckcast/base/path.hpp>
#include <deckcast/db/changes.hpp>
#include <deckcast/keep/jobs.hpp>
#include <deckcast/keep/runner.hpp>
#include <deckcast/keep/service.hpp>
#include <deckcast/keep/tokens.hpp>
#include <deckcast/keep/uploads.hpp>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <filesystem>
#include <system_error>

namespace dc::keep {

namespace {

using json = nlohmann::json;

/// Gives a reply with the status of the error code and the error body.
Reply fail(const Error& error) {
    return Reply{http_status(error.code), error_json(error)};
}

/// Gives a reply with a status and an error body with a code name of Keep.
Reply fail(int status, std::string_view code, std::string_view message) {
    return Reply{status, json{{"code", code}, {"message", message}}};
}

/// Reads a whole decimal integer. Gives no value for a bad text.
std::optional<std::int64_t> to_int(std::string_view text) {
    std::int64_t value = 0;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (text.empty() || ec != std::errc{} || end != text.data() + text.size()) {
        return std::nullopt;
    }
    return value;
}

/// Reads an integer parameter. A missing parameter gives the fallback; a bad one gives an error.
Result<std::int64_t> int_param(const Params& params, std::string_view name, std::int64_t fallback) {
    const auto it = params.find(name);
    if (it == params.end() || it->second.empty()) {
        return fallback;
    }
    if (auto value = to_int(it->second)) {
        return *value;
    }
    return Error{ErrorCode::invalid_argument, "The parameter \"" + std::string(name) + "\" is not an integer."};
}

/// Gives the time now in milliseconds since 1970.
std::int64_t detail_now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

/// Parses a JSON body. A bad body gives an invalid_argument error.
Result<json> parse_body(std::string_view body) {
    json j = json::parse(body, nullptr, false);
    if (j.is_discarded()) {
        return Error{ErrorCode::invalid_argument, "The body is not JSON."};
    }
    return j;
}

/// Gives the replicas of a file as JSON, or an error.
Result<json> replicas_json(assets::AssetStore& store, assets::FileId file) {
    auto replicas = store.replicas(file);
    if (!replicas) {
        return replicas.error();
    }
    json out = json::array();
    for (const auto& r : replicas.value()) {
        out.push_back(to_json(r));
    }
    return out;
}

/// Gives a file with its replicas as JSON, or an error.
Result<json> file_json(assets::AssetStore& store, const assets::AssetFile& file) {
    json out = to_json(file);
    auto replicas = replicas_json(store, file.id);
    if (!replicas) {
        return replicas.error();
    }
    out["replicas"] = std::move(replicas).value();
    return out;
}

}  // namespace

/// Keeps the pool and the identity of the Keep host.
Service::Service(StorePool& pool, assets::HostId self, std::string host_uuid)
    : pool_(pool), self_(self), host_uuid_(std::move(host_uuid)) {}

/// Takes the token after "Bearer " and checks it in the database.
std::variant<Caller, Reply> Service::authenticate(std::string_view authorization) {
    constexpr std::string_view scheme = "Bearer ";
    if (!authorization.starts_with(scheme)) {
        return fail(401, "unauthorized", "Send a token in the header \"Authorization: Bearer keep_...\".");
    }
    auto lease = pool_.acquire();
    if (!lease) {
        return fail(lease.error());
    }
    auto token = check_token(lease.value()->connection(), authorization.substr(scheme.size()));
    if (!token) {
        if (token.error().code == ErrorCode::not_found) {
            return fail(401, "unauthorized", token.error().message);
        }
        return fail(token.error());
    }
    return Caller{token.value().id, token.value().name, token.value().role, token.value().host};
}

/// Compares the roles.
std::optional<Reply> Service::require(const Caller& caller, Role need) {
    if (permits(caller.role, need)) {
        return std::nullopt;
    }
    return fail(403, "forbidden", "The token has the role \"" + std::string(to_string(caller.role)) + "\".");
}

/// Gives the version and the identity of the host.
Reply Service::status() const {
    return Reply{200, json{{"service", "keep"}, {"api", api_version}, {"host", self_}, {"host_uuid", host_uuid_}}};
}

/// Reads the filters, runs find_assets() and gives the next "after" value.
Reply Service::list_assets(const Caller& caller, const Params& params) {
    if (auto denied = require(caller, Role::reader)) {
        return *denied;
    }
    assets::AssetQuery query;
    if (auto it = params.find("q"); it != params.end()) {
        query.text = it->second;
    }
    if (auto it = params.find("kind"); it != params.end() && !it->second.empty()) {
        auto kind = parse_asset_kind(it->second);
        if (!kind) {
            return fail(kind.error());
        }
        query.kind = kind.value();
    }
    if (auto it = params.find("state"); it != params.end() && !it->second.empty()) {
        auto state = parse_asset_state(it->second);
        if (!state) {
            return fail(state.error());
        }
        query.state = state.value();
    }
    auto storage = int_param(params, "storage", 0);
    auto after = int_param(params, "after", 0);
    auto limit = int_param(params, "limit", 100);
    for (const auto* r : {&storage, &after, &limit}) {
        if (!*r) {
            return fail(r->error());
        }
    }
    if (storage.value() != 0) {
        query.on_storage = storage.value();
    }
    query.after = after.value();
    query.limit = static_cast<int>(std::clamp<std::int64_t>(limit.value(), 0, 501));
    auto lease = pool_.acquire();
    if (!lease) {
        return fail(lease.error());
    }
    auto found = lease.value()->find_assets(query);
    if (!found) {
        return fail(found.error());
    }
    json items = json::array();
    for (const auto& a : found.value()) {
        items.push_back(to_json(a));
    }
    json body{{"items", std::move(items)}};
    if (static_cast<int>(found.value().size()) == query.limit) {
        body["next_after"] = found.value().back().id;
    } else {
        body["next_after"] = nullptr;
    }
    return Reply{200, std::move(body)};
}

/// Reads the asset, its files and the replicas of each file.
Reply Service::get_asset(const Caller& caller, assets::AssetId id) {
    if (auto denied = require(caller, Role::reader)) {
        return *denied;
    }
    auto lease = pool_.acquire();
    if (!lease) {
        return fail(lease.error());
    }
    auto& store = *lease.value();
    auto asset = store.find_asset(id);
    if (!asset) {
        return fail(asset.error());
    }
    if (!asset.value()) {
        return fail(Error{ErrorCode::not_found, "The asset does not exist."});
    }
    auto files = store.files(id);
    if (!files) {
        return fail(files.error());
    }
    json body = to_json(*asset.value());
    body["files"] = json::array();
    for (const auto& f : files.value()) {
        auto one = file_json(store, f);
        if (!one) {
            return fail(one.error());
        }
        body["files"].push_back(std::move(one).value());
    }
    return Reply{200, std::move(body)};
}

/// Reads the file and its replicas.
Reply Service::get_file(const Caller& caller, assets::FileId id) {
    if (auto denied = require(caller, Role::reader)) {
        return *denied;
    }
    auto lease = pool_.acquire();
    if (!lease) {
        return fail(lease.error());
    }
    auto file = lease.value()->find_file(id);
    if (!file) {
        return fail(file.error());
    }
    if (!file.value()) {
        return fail(Error{ErrorCode::not_found, "The file does not exist."});
    }
    auto body = file_json(*lease.value(), *file.value());
    if (!body) {
        return fail(body.error());
    }
    return Reply{200, std::move(body).value()};
}

/// Reads all storages and counts their replicas.
Reply Service::list_storages(const Caller& caller) {
    if (auto denied = require(caller, Role::reader)) {
        return *denied;
    }
    auto lease = pool_.acquire();
    if (!lease) {
        return fail(lease.error());
    }
    auto storages = lease.value()->storages();
    if (!storages) {
        return fail(storages.error());
    }
    json items = json::array();
    for (const auto& s : storages.value()) {
        json item = to_json(s);
        auto count = lease.value()->replica_count(s.id);
        if (!count) {
            return fail(count.error());
        }
        item["replica_count"] = count.value();
        items.push_back(std::move(item));
    }
    return Reply{200, json{{"items", std::move(items)}}};
}

/// Reads one storage and its mounts on all hosts.
Reply Service::get_storage(const Caller& caller, assets::StorageId id) {
    if (auto denied = require(caller, Role::reader)) {
        return *denied;
    }
    auto lease = pool_.acquire();
    if (!lease) {
        return fail(lease.error());
    }
    auto storage = lease.value()->find_storage(id);
    if (!storage) {
        return fail(storage.error());
    }
    if (!storage.value()) {
        return fail(Error{ErrorCode::not_found, "The storage does not exist."});
    }
    auto mounts = lease.value()->storage_mounts(id);
    if (!mounts) {
        return fail(mounts.error());
    }
    json body = to_json(*storage.value());
    body["mounts"] = json::array();
    for (const auto& m : mounts.value()) {
        body["mounts"].push_back(to_json(m));
    }
    return Reply{200, std::move(body)};
}

/// Reads the storage from the body and adds it.
Reply Service::add_storage(const Caller& caller, std::string_view body) {
    if (auto denied = require(caller, Role::admin)) {
        return *denied;
    }
    auto j = parse_body(body);
    if (!j) {
        return fail(j.error());
    }
    auto storage = storage_from_json(j.value());
    if (!storage) {
        return fail(storage.error());
    }
    auto lease = pool_.acquire();
    if (!lease) {
        return fail(lease.error());
    }
    auto id = lease.value()->add_storage(storage.value());
    if (!id) {
        return fail(id.error());
    }
    pool_.mounts_changed();
    auto added = lease.value()->find_storage(id.value());
    if (!added || !added.value()) {
        return fail(Error{ErrorCode::internal, "The new storage cannot be read."});
    }
    return Reply{201, to_json(*added.value())};
}

/// Reads the storage, applies the keys of the body and writes it.
Reply Service::update_storage(const Caller& caller, assets::StorageId id, std::string_view body) {
    if (auto denied = require(caller, Role::admin)) {
        return *denied;
    }
    auto j = parse_body(body);
    if (!j) {
        return fail(j.error());
    }
    auto lease = pool_.acquire();
    if (!lease) {
        return fail(lease.error());
    }
    auto existing = lease.value()->find_storage(id);
    if (!existing) {
        return fail(existing.error());
    }
    if (!existing.value()) {
        return fail(Error{ErrorCode::not_found, "The storage does not exist."});
    }
    auto storage = storage_from_json(j.value(), *existing.value());
    if (!storage) {
        return fail(storage.error());
    }
    if (auto updated = lease.value()->update_storage(storage.value()); !updated) {
        return fail(updated.error());
    }
    pool_.mounts_changed();
    return Reply{200, to_json(storage.value())};
}

/// Finds the mount of the Keep host and writes the marker there.
Reply Service::prepare_storage(const Caller& caller, assets::StorageId id) {
    if (auto denied = require(caller, Role::admin)) {
        return *denied;
    }
    auto lease = pool_.acquire();
    if (!lease) {
        return fail(lease.error());
    }
    auto mounts = lease.value()->mounts(self_);
    if (!mounts) {
        return fail(mounts.error());
    }
    for (const auto& m : mounts.value()) {
        if (m.storage == id) {
            if (auto prepared = lease.value()->prepare_root(id, path_from_utf8(m.root)); !prepared) {
                return fail(prepared.error());
            }
            return check_mounts();
        }
    }
    return fail(Error{ErrorCode::not_found, "The Keep host has no mount of the storage."});
}

/// Reads all hosts.
Reply Service::list_hosts(const Caller& caller) {
    if (auto denied = require(caller, Role::reader)) {
        return *denied;
    }
    auto lease = pool_.acquire();
    if (!lease) {
        return fail(lease.error());
    }
    auto hosts = lease.value()->hosts();
    if (!hosts) {
        return fail(hosts.error());
    }
    json items = json::array();
    for (const auto& h : hosts.value()) {
        items.push_back(to_json(h));
    }
    return Reply{200, json{{"items", std::move(items)}}};
}

/// Reads the mounts of a host.
Reply Service::host_mounts(const Caller& caller, assets::HostId host) {
    if (auto denied = require(caller, Role::reader)) {
        return *denied;
    }
    auto lease = pool_.acquire();
    if (!lease) {
        return fail(lease.error());
    }
    auto mounts = lease.value()->mounts(host);
    if (!mounts) {
        return fail(mounts.error());
    }
    json items = json::array();
    for (const auto& m : mounts.value()) {
        items.push_back(to_json(m));
    }
    return Reply{200, json{{"items", std::move(items)}}};
}

/// An admin sets any mount. A host token sets the mounts of its own host only.
Reply Service::set_mount(const Caller& caller, assets::HostId host, assets::StorageId storage, std::string_view body) {
    const bool own_host = caller.role == Role::host && caller.host && *caller.host == host;
    if (!own_host) {
        if (auto denied = require(caller, Role::admin)) {
            return *denied;
        }
    }
    auto j = parse_body(body);
    if (!j) {
        return fail(j.error());
    }
    auto mount = mount_from_json(j.value(), host, storage);
    if (!mount) {
        return fail(mount.error());
    }
    auto lease = pool_.acquire();
    if (!lease) {
        return fail(lease.error());
    }
    if (auto set = lease.value()->set_mount(mount.value()); !set) {
        return fail(set.error());
    }
    pool_.mounts_changed();
    return Reply{200, to_json(mount.value())};
}

/// Reads the host and the file IDs, then resolves them all with resolve_many(). For a file that
/// the host cannot read, gives the storages that have a copy.
Reply Service::resolve(const Caller& caller, std::string_view body) {
    if (auto denied = require(caller, Role::reader)) {
        return *denied;
    }
    auto j = parse_body(body);
    if (!j) {
        return fail(j.error());
    }
    const json& request = j.value();
    if (!request.is_object() || !request.contains("host") || !request.at("host").is_number_integer() ||
        !request.contains("files") || !request.at("files").is_array()) {
        return fail(
            Error{ErrorCode::invalid_argument, "The body needs \"host\" (an ID) and \"files\" (a list of IDs)."});
    }
    if (request.at("files").size() > max_resolve_files) {
        return fail(Error{ErrorCode::invalid_argument, "At most 1000 files in one request."});
    }
    std::vector<assets::FileId> files;
    for (const auto& f : request.at("files")) {
        if (!f.is_number_integer()) {
            return fail(Error{ErrorCode::invalid_argument, "Each file must be an ID."});
        }
        files.push_back(f.get<assets::FileId>());
    }
    const auto host = request.at("host").get<assets::HostId>();
    auto lease = pool_.acquire();
    if (!lease) {
        return fail(lease.error());
    }
    auto resolved = lease.value()->resolve_many(files, host);
    if (!resolved) {
        return fail(resolved.error());
    }
    json items = json::array();
    for (std::size_t i = 0; i < files.size(); ++i) {
        json item{{"file", files[i]}};
        if (const auto& r = resolved.value()[i]) {
            item["path"] = path_to_utf8(r->path);
            item["replica"] = r->replica;
            item["storage"] = r->storage;
        } else {
            auto sources = lease.value()->sources(files[i]);
            if (!sources) {
                return fail(sources.error());
            }
            item["path"] = nullptr;
            item["sources"] = json::array();
            for (const auto& s : sources.value()) {
                item["sources"].push_back(json{{"replica", s.id}, {"storage", s.storage}});
            }
        }
        items.push_back(std::move(item));
    }
    return Reply{200, json{{"items", std::move(items)}}};
}

/// Reads the change log after the ID and keeps the changes of the module "assets".
Reply Service::changes(const Caller& caller, const Params& params) {
    if (auto denied = require(caller, Role::reader)) {
        return *denied;
    }
    auto after = int_param(params, "after", 0);
    if (!after) {
        return fail(after.error());
    }
    auto lease = pool_.acquire();
    if (!lease) {
        return fail(lease.error());
    }
    // A reader with no gap timeout gives the changes that are committed now and does not wait for gaps.
    db::ChangeReader reader(after.value(), std::chrono::milliseconds(0));
    auto batch = reader.poll(lease.value()->connection(), 1000);
    if (!batch) {
        return fail(batch.error());
    }
    json items = json::array();
    for (const auto& c : batch.value().changes) {
        if (c.module != assets::module) {
            continue;
        }
        items.push_back(json{{"id", c.id},
                             {"entity", c.entity},
                             {"entity_id", c.entity_id},
                             {"type", static_cast<int>(c.type)},
                             {"changed_at_ms", c.changed_at_ms},
                             {"origin", c.origin}});
    }
    return Reply{200, json{{"items", std::move(items)}, {"last", reader.position()}, {"reload", batch.value().reload}}};
}

/// Resolves the file for the Keep host with a check that it exists, then reads its size and the
/// range.
std::variant<Download, Reply> Service::download(const Caller& caller, assets::FileId id, std::string_view range) {
    if (auto denied = require(caller, Role::reader)) {
        return *denied;
    }
    auto lease = pool_.acquire();
    if (!lease) {
        return fail(lease.error());
    }
    auto file = lease.value()->find_file(id);
    if (!file) {
        return fail(file.error());
    }
    if (!file.value()) {
        return fail(Error{ErrorCode::not_found, "The file does not exist."});
    }
    if (file.value()->is_bundle) {
        return fail(Error{ErrorCode::unsupported, "Bundles download as tar streams in a later version."});
    }
    assets::ResolveOptions options;
    options.verify = assets::Verify::exists;
    auto resolved = lease.value()->resolve(id, self_, options);
    if (!resolved) {
        return fail(resolved.error());
    }
    std::error_code ec;
    const std::uint64_t size = std::filesystem::file_size(resolved.value().path, ec);
    if (ec) {
        return fail(Error{ErrorCode::io, "Cannot read the size of the file: " + ec.message() + "."});
    }
    Download d;
    d.path = path_to_utf8(resolved.value().path);
    d.size = size;
    d.length = size;
    d.content_hash = file.value()->content_hash;
    d.media_type = file.value()->media_type.empty() ? "application/octet-stream" : file.value()->media_type;
    auto replica = lease.value()->find_replica(resolved.value().replica);
    if (replica && replica.value()) {
        d.mtime = replica.value()->mtime;
    }
    d.etag =
        "\"" + (d.content_hash.empty() ? std::to_string(size) + "-" + std::to_string(d.mtime) : d.content_hash) + "\"";
    auto part = parse_range(range, size);
    if (!part) {
        Reply reply = fail(416, "range_not_satisfiable", part.error().message);
        reply.body["size"] = size;
        return reply;
    }
    if (part.value()) {
        d.offset = part.value()->offset;
        d.length = part.value()->length;
        d.partial = true;
    }
    return d;
}

/// Runs check_mounts() for the Keep host and gives the states.
Reply Service::check_mounts() {
    auto lease = pool_.acquire();
    if (!lease) {
        return fail(lease.error());
    }
    auto checks = lease.value()->check_mounts(self_);
    if (!checks) {
        return fail(checks.error());
    }
    pool_.mounts_changed();
    json items = json::array();
    for (const auto& c : checks.value()) {
        items.push_back(json{{"storage", c.storage}, {"state", assets::to_string(c.state)}, {"message", c.message}});
    }
    return Reply{200, json{{"items", std::move(items)}}};
}

/// Keeps the two pointers.
void Service::attach(JobRunner* runner, Uploads* uploads) noexcept {
    runner_ = runner;
    uploads_ = uploads;
}

/// Reads the filters and runs list_jobs().
Reply Service::list_jobs(const Caller& caller, const Params& params) {
    if (auto denied = require(caller, Role::reader)) {
        return *denied;
    }
    JobQuery query;
    if (auto it = params.find("state"); it != params.end() && !it->second.empty()) {
        auto state = parse_job_state(it->second);
        if (!state) {
            return fail(state.error());
        }
        query.state = state.value();
    }
    if (auto it = params.find("kind"); it != params.end() && !it->second.empty()) {
        auto kind = parse_job_kind(it->second);
        if (!kind) {
            return fail(kind.error());
        }
        query.kind = kind.value();
    }
    auto storage = int_param(params, "storage", 0);
    auto before = int_param(params, "before", 0);
    auto limit = int_param(params, "limit", 100);
    for (const auto* value : {&storage, &before, &limit}) {
        if (!*value) {
            return fail(value->error());
        }
    }
    if (storage.value() > 0) {
        query.storage = storage.value();
    }
    query.before = before.value();
    query.limit = static_cast<int>(std::clamp<std::int64_t>(limit.value(), 0, 1000));
    auto lease = pool_.acquire();
    if (!lease) {
        return fail(lease.error());
    }
    auto jobs = keep::list_jobs(lease.value()->connection(), query);
    if (!jobs) {
        return fail(jobs.error());
    }
    json items = json::array();
    for (const auto& job : jobs.value()) {
        items.push_back(to_json(job));
    }
    json body{{"items", items}};
    if (static_cast<int>(jobs.value().size()) == query.limit) {
        body["before"] = jobs.value().back().id;
    }
    return Reply{200, body};
}

/// Finds one job.
Reply Service::get_job(const Caller& caller, std::int64_t id) {
    if (auto denied = require(caller, Role::reader)) {
        return *denied;
    }
    auto lease = pool_.acquire();
    if (!lease) {
        return fail(lease.error());
    }
    auto job = find_job(lease.value()->connection(), id);
    if (!job) {
        return fail(job.error());
    }
    if (!job.value()) {
        return fail(404, "not_found", "The job does not exist.");
    }
    return Reply{200, to_json(*job.value())};
}

/// Checks the body and the storage, adds the job and wakes the runner.
Reply Service::add_job(const Caller& caller, std::string_view body) {
    if (auto denied = require(caller, Role::admin)) {
        return *denied;
    }
    auto j = parse_body(body);
    if (!j) {
        return fail(j.error());
    }
    if (!j.value().is_object() || !j.value().contains("kind") || !j.value()["kind"].is_string()) {
        return fail(400, "invalid_argument", "The body needs \"kind\": \"scan\" or \"hash\".");
    }
    auto kind = parse_job_kind(j.value()["kind"].get<std::string>());
    if (!kind) {
        return fail(kind.error());
    }
    if (!j.value().contains("storage") || !j.value()["storage"].is_number_integer()) {
        return fail(400, "invalid_argument", "The body needs \"storage\": the ID of a storage.");
    }
    const auto storage = j.value()["storage"].get<std::int64_t>();
    json options = j.value().value("options", json::object());
    if (!options.is_object()) {
        return fail(400, "invalid_argument", "\"options\" must be an object.");
    }
    auto lease = pool_.acquire();
    if (!lease) {
        return fail(lease.error());
    }
    auto found = lease.value()->find_storage(storage);
    if (!found) {
        return fail(found.error());
    }
    if (!found.value()) {
        return fail(404, "not_found", "The storage does not exist.");
    }
    auto id = enqueue_job(lease.value()->connection(), kind.value(), storage, options, caller.name);
    if (!id) {
        return fail(id.error());
    }
    auto job = find_job(lease.value()->connection(), id.value());
    if (!job || !job.value()) {
        return fail(job ? Error{ErrorCode::internal, "The new job is gone."} : job.error());
    }
    if (runner_ != nullptr) {
        runner_->wake();
    }
    return Reply{201, to_json(*job.value())};
}

/// Sets the cancel flag in the table, and tells the runner of this process.
Reply Service::cancel_job(const Caller& caller, std::int64_t id) {
    if (auto denied = require(caller, Role::admin)) {
        return *denied;
    }
    auto lease = pool_.acquire();
    if (!lease) {
        return fail(lease.error());
    }
    auto state = request_cancel(lease.value()->connection(), id, detail_now_ms());
    if (!state) {
        return fail(state.error());
    }
    if (runner_ != nullptr) {
        runner_->cancel(id);
    }
    auto job = find_job(lease.value()->connection(), id);
    if (!job || !job.value()) {
        return fail(job ? Error{ErrorCode::not_found, "The job does not exist."} : job.error());
    }
    return Reply{200, to_json(*job.value())};
}

/// Reads the length and the metadata, and makes the upload.
Reply Service::create_upload(const Caller& caller, std::string_view length, std::string_view metadata) {
    if (auto denied = require(caller, Role::editor)) {
        return *denied;
    }
    if (uploads_ == nullptr) {
        return fail(501, "unsupported", "This server does not take uploads.");
    }
    const auto size = to_int(length);
    if (!size || *size < 0) {
        return fail(400, "invalid_argument",
                    "Upload-Length must be the size of the file in bytes. "
                    "Deferred lengths are not supported.");
    }
    const auto max = uploads_->settings().max_size;
    if (max > 0 && static_cast<std::uint64_t>(*size) > max) {
        return fail(413, "too_large", "The file is larger than " + std::to_string(max) + " bytes.");
    }
    auto parsed = parse_upload_metadata(metadata);
    if (!parsed) {
        return fail(parsed.error());
    }
    auto upload = uploads_->create(caller.token, static_cast<std::uint64_t>(*size), parsed.value());
    if (!upload) {
        return fail(upload.error());
    }
    return Reply{201, to_json(upload.value())};
}

/// Finds the upload of the caller. An admin sees all uploads.
Reply Service::get_upload(const Caller& caller, std::string_view uuid) {
    if (auto denied = require(caller, Role::editor)) {
        return *denied;
    }
    if (uploads_ == nullptr) {
        return fail(501, "unsupported", "This server does not take uploads.");
    }
    auto upload = uploads_->find(uuid, caller.token, permits(caller.role, Role::admin));
    if (!upload) {
        return fail(upload.error());
    }
    return Reply{200, to_json(upload.value())};
}

/// Lists the uploads of the caller, or all uploads for an admin with all=1.
Reply Service::list_uploads(const Caller& caller, const Params& params) {
    if (auto denied = require(caller, Role::editor)) {
        return *denied;
    }
    if (uploads_ == nullptr) {
        return fail(501, "unsupported", "This server does not take uploads.");
    }
    const auto all_param = params.find("all");
    const bool all = all_param != params.end() && all_param->second == "1" && permits(caller.role, Role::admin);
    auto limit = int_param(params, "limit", 100);
    if (!limit) {
        return fail(limit.error());
    }
    auto uploads =
        uploads_->list(caller.token, all, static_cast<int>(std::clamp<std::int64_t>(limit.value(), 0, 1000)));
    if (!uploads) {
        return fail(uploads.error());
    }
    json items = json::array();
    for (const auto& u : uploads.value()) {
        items.push_back(to_json(u));
    }
    return Reply{200, json{{"items", items}}};
}

/// Checks the content type and the offset, and adds the part.
Reply Service::patch_upload(const Caller& caller, std::string_view uuid, std::string_view offset,
                            std::string_view content_type, std::span<const std::byte> data) {
    if (auto denied = require(caller, Role::editor)) {
        return *denied;
    }
    if (uploads_ == nullptr) {
        return fail(501, "unsupported", "This server does not take uploads.");
    }
    if (content_type.substr(0, content_type.find(';')) != "application/offset+octet-stream") {
        return fail(415, "unsupported_media_type", "The content type must be application/offset+octet-stream.");
    }
    const auto at = to_int(offset);
    if (!at || *at < 0) {
        return fail(400, "invalid_argument", "Upload-Offset must be a byte offset.");
    }
    auto upload =
        uploads_->append(uuid, caller.token, permits(caller.role, Role::admin), static_cast<std::uint64_t>(*at), data);
    if (!upload) {
        return fail(upload.error());
    }
    return Reply{204, to_json(upload.value())};
}

/// Ends the upload.
Reply Service::delete_upload(const Caller& caller, std::string_view uuid) {
    if (auto denied = require(caller, Role::editor)) {
        return *denied;
    }
    if (uploads_ == nullptr) {
        return fail(501, "unsupported", "This server does not take uploads.");
    }
    if (auto ended = uploads_->terminate(uuid, caller.token, permits(caller.role, Role::admin)); !ended) {
        return fail(ended.error());
    }
    return Reply{204, json::object()};
}

}  // namespace dc::keep
