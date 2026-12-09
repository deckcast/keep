// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors
#include <deckcast/keep/api.hpp>

#include <algorithm>

#include <array>
#include <charconv>
#include <utility>

namespace dc::keep {

namespace {

using json = nlohmann::json;

/// The purpose flags and their names, in the order of the flags.
constexpr std::array<std::pair<std::uint32_t, const char*>, 5> purpose_names = {{
    {assets::purpose_library, "library"},
    {assets::purpose_ingest, "ingest"},
    {assets::purpose_cache, "cache"},
    {assets::purpose_archive, "archive"},
    {assets::purpose_proxy, "proxy"},
}};

/// Finds the enum value whose name is the text, from first to last. No match gives invalid_argument.
template <class E>
Result<E> parse_enum(std::string_view text, int first, int last, const char* what) {
    for (int v = first; v <= last; ++v) {
        if (text == assets::to_string(static_cast<E>(v))) {
            return static_cast<E>(v);
        }
    }
    return Error{ErrorCode::invalid_argument, "Unknown " + std::string(what) + ": \"" + std::string(text) + "\"."};
}

/// Reads an unsigned decimal number. Gives no value for an empty or bad text.
std::optional<std::uint64_t> read_number(std::string_view text) {
    if (text.empty()) {
        return std::nullopt;
    }
    std::uint64_t value = 0;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (ec != std::errc{} || end != text.data() + text.size()) {
        return std::nullopt;
    }
    return value;
}

}  // namespace

/// Gives the name of the role.
const char* to_string(Role role) noexcept {
    switch (role) {
        case Role::reader: return "reader";
        case Role::editor: return "editor";
        case Role::admin: return "admin";
        case Role::host: return "host";
    }
    return "unknown";
}

/// Compares the text with each role name.
Result<Role> parse_role(std::string_view text) {
    for (Role role : {Role::reader, Role::editor, Role::admin, Role::host}) {
        if (text == to_string(role)) {
            return role;
        }
    }
    return Error{ErrorCode::invalid_argument, "Unknown role: \"" + std::string(text) + "\"."};
}

/// reader < editor < admin. A host token permits reader operations and host operations only.
bool permits(Role have, Role need) noexcept {
    if (need == Role::host) {
        return have == Role::host || have == Role::admin;
    }
    if (have == Role::host) {
        return need == Role::reader;
    }
    return static_cast<int>(have) >= static_cast<int>(need);
}

/// Maps the codes of core to HTTP statuses.
int http_status(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::invalid_argument:
        case ErrorCode::parse: return 400;
        case ErrorCode::not_found: return 404;
        case ErrorCode::conflict: return 409;
        case ErrorCode::unsupported: return 501;
        case ErrorCode::io:
        case ErrorCode::internal: return 500;
    }
    return 500;
}

/// Uses the name of the code and the message.
json error_json(const Error& error) {
    // The code names of the API use underscores ("not_found"), not the spaces of dc::to_string().
    std::string code(dc::to_string(error.code));
    std::replace(code.begin(), code.end(), ' ', '_');
    return json{{"code", std::move(code)}, {"message", error.message}};
}

/// Parses the names 1 to 7.
Result<assets::AssetKind> parse_asset_kind(std::string_view text) {
    return parse_enum<assets::AssetKind>(text, 1, 7, "asset kind");
}

/// Parses the names 1 to 3.
Result<assets::AssetState> parse_asset_state(std::string_view text) {
    return parse_enum<assets::AssetState>(text, 1, 3, "asset state");
}

/// Parses the names 1 to 4.
Result<assets::StorageKind> parse_storage_kind(std::string_view text) {
    return parse_enum<assets::StorageKind>(text, 1, 4, "storage kind");
}

/// Lists the names of the set flags.
json purposes_json(std::uint32_t purposes) {
    json out = json::array();
    for (const auto& [flag, name] : purpose_names) {
        if ((purposes & flag) != 0) {
            out.push_back(name);
        }
    }
    return out;
}

/// Sets the flag of each name.
Result<std::uint32_t> parse_purposes(const json& list) {
    if (!list.is_array()) {
        return Error{ErrorCode::invalid_argument, "\"purposes\" must be a list of names."};
    }
    std::uint32_t out = 0;
    for (const auto& item : list) {
        bool found = false;
        if (item.is_string()) {
            for (const auto& [flag, name] : purpose_names) {
                if (item.get<std::string>() == name) {
                    out |= flag;
                    found = true;
                }
            }
        }
        if (!found) {
            return Error{ErrorCode::invalid_argument, "Unknown purpose: " + item.dump() + "."};
        }
    }
    return out;
}

/// Writes all the fields of the host.
json to_json(const assets::Host& host) {
    return json{{"id", host.id},
                {"uuid", host.uuid},
                {"name", host.name},
                {"role", host.role},
                {"last_seen_ms", host.last_seen_ms}};
}

/// Writes all the fields of the storage. No owner is null.
json to_json(const assets::Storage& storage) {
    return json{{"id", storage.id},
                {"uuid", storage.uuid},
                {"name", storage.name},
                {"kind", assets::to_string(storage.kind)},
                {"purposes", purposes_json(storage.purposes)},
                {"priority", storage.priority},
                {"read_only", storage.read_only},
                {"owner_host", storage.owner_host ? json(*storage.owner_host) : json(nullptr)},
                {"quota_bytes", storage.quota_bytes}};
}

/// Writes all the fields of the mount.
json to_json(const assets::Mount& mount) {
    return json{{"host", mount.host},
                {"storage", mount.storage},
                {"root", mount.root},
                {"enabled", mount.enabled},
                {"state", assets::to_string(mount.state)},
                {"checked_ms", mount.checked_ms}};
}

/// Writes all the fields of the asset.
json to_json(const assets::Asset& asset) {
    return json{{"id", asset.id},
                {"uuid", asset.uuid},
                {"kind", assets::to_string(asset.kind)},
                {"title", asset.title},
                {"state", assets::to_string(asset.state)},
                {"created_ms", asset.created_ms},
                {"updated_ms", asset.updated_ms}};
}

/// Writes all the fields of the file.
json to_json(const assets::AssetFile& file) {
    return json{{"id", file.id},
                {"asset", file.asset},
                {"role", assets::to_string(file.role)},
                {"name", file.name},
                {"media_type", file.media_type},
                {"size", file.size},
                {"content_hash", file.content_hash},
                {"duration_ms", file.duration_ms},
                {"is_bundle", file.is_bundle}};
}

/// Writes all the fields of the replica.
json to_json(const assets::Replica& replica) {
    return json{{"id", replica.id},
                {"file", replica.file},
                {"storage", replica.storage},
                {"rel_path", replica.rel_path},
                {"size", replica.size},
                {"mtime", replica.mtime},
                {"state", assets::to_string(replica.state)},
                {"verified_ms", replica.verified_ms},
                {"last_used_ms", replica.last_used_ms},
                {"pinned_until_ms", replica.pinned_until_ms}};
}

/// Reads each known key that is present, and checks its type.
Result<assets::Storage> storage_from_json(const json& j, assets::Storage base) {
    if (!j.is_object()) {
        return Error{ErrorCode::invalid_argument, "The storage must be a JSON object."};
    }
    try {
        if (j.contains("name")) {
            base.name = j.at("name").get<std::string>();
        }
        if (j.contains("kind")) {
            auto kind = parse_storage_kind(j.at("kind").get<std::string>());
            if (!kind) {
                return kind.error();
            }
            base.kind = kind.value();
        }
        if (j.contains("purposes")) {
            auto purposes = parse_purposes(j.at("purposes"));
            if (!purposes) {
                return purposes.error();
            }
            base.purposes = purposes.value();
        }
        if (j.contains("priority")) {
            base.priority = j.at("priority").get<int>();
        }
        if (j.contains("read_only")) {
            base.read_only = j.at("read_only").get<bool>();
        }
        if (j.contains("owner_host")) {
            const auto& owner = j.at("owner_host");
            base.owner_host = owner.is_null() ? std::nullopt : std::optional<assets::HostId>(owner.get<std::int64_t>());
        }
        if (j.contains("quota_bytes")) {
            base.quota_bytes = j.at("quota_bytes").get<std::int64_t>();
        }
    } catch (const json::exception& e) {
        return Error{ErrorCode::invalid_argument, std::string("A storage field has the wrong type: ") + e.what()};
    }
    return base;
}

/// Reads "root" (required) and "enabled" (default true).
Result<assets::Mount> mount_from_json(const json& j, assets::HostId host, assets::StorageId storage) {
    if (!j.is_object() || !j.contains("root") || !j.at("root").is_string()) {
        return Error{ErrorCode::invalid_argument, "The mount needs a \"root\" text."};
    }
    assets::Mount mount;
    mount.host = host;
    mount.storage = storage;
    mount.root = j.at("root").get<std::string>();
    if (j.contains("enabled")) {
        if (!j.at("enabled").is_boolean()) {
            return Error{ErrorCode::invalid_argument, "\"enabled\" must be true or false."};
        }
        mount.enabled = j.at("enabled").get<bool>();
    }
    return mount;
}

/// Reads "bytes=first-last", "bytes=first-" or "bytes=-suffix". Other forms are ignored.
Result<std::optional<ByteRange>> parse_range(std::string_view header, std::uint64_t size) {
    constexpr std::string_view unit = "bytes=";
    if (header.empty() || !header.starts_with(unit)) {
        return std::optional<ByteRange>{};
    }
    const std::string_view spec = header.substr(unit.size());
    const std::size_t dash = spec.find('-');
    if (dash == std::string_view::npos || spec.find(',') != std::string_view::npos) {
        return std::optional<ByteRange>{};
    }
    const auto first = read_number(spec.substr(0, dash));
    const auto last = read_number(spec.substr(dash + 1));
    if (!first) {
        // A first position that is not a number is a bad range, which the server ignores.
        if (dash != 0) {
            return std::optional<ByteRange>{};
        }
        // A suffix range: the last n bytes.
        if (!last || *last == 0) {
            return std::optional<ByteRange>{};
        }
        const std::uint64_t n = std::min(*last, size);
        if (n == 0) {
            return Error{ErrorCode::conflict, "The range is outside the file."};
        }
        return std::optional<ByteRange>(ByteRange{size - n, n});
    }
    if (!spec.substr(dash + 1).empty() && !last) {
        return std::optional<ByteRange>{};
    }
    if (last && *last < *first) {
        return std::optional<ByteRange>{};
    }
    if (*first >= size) {
        return Error{ErrorCode::conflict, "The range is outside the file."};
    }
    const std::uint64_t end = last ? std::min(*last, size - 1) : size - 1;
    return std::optional<ByteRange>(ByteRange{*first, end - *first + 1});
}

}  // namespace dc::keep
