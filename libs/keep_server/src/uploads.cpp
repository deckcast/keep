// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors
#include <deckcast/assets/hash.hpp>
#include <deckcast/assets/identity.hpp>
#include <deckcast/assets/paths.hpp>
#include <deckcast/assets/scan.hpp>
#include <deckcast/assets/store.hpp>
#include <deckcast/base/path.hpp>
#include <deckcast/keep/api.hpp>
#include <deckcast/keep/uploads.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <ctime>
#include <fstream>
#include <system_error>
#include <utility>

#include "sql_util.hpp"

namespace dc::keep {

namespace {

using db::Value;
using detail::as_int;
using detail::as_text;
using detail::is_null;
using json = nlohmann::json;

/// The names of the upload states, by the state number.
constexpr std::array<const char*, 5> state_names = {"", "open", "done", "failed", "expired"};

/// The columns of keep_upload, in the order of read_upload().
constexpr std::string_view upload_columns =
    "id, uuid, storage_id, upload_length, upload_offset, metadata, upload_state, token_id, asset_id, file_id, "
    "message, created_ms, updated_ms";

/// The value of one base64 character, or -1.
int base64_value(char c) noexcept {
    if (c >= 'A' && c <= 'Z') {
        return c - 'A';
    }
    if (c >= 'a' && c <= 'z') {
        return c - 'a' + 26;
    }
    if (c >= '0' && c <= '9') {
        return c - '0' + 52;
    }
    if (c == '+') {
        return 62;
    }
    if (c == '/') {
        return 63;
    }
    return -1;
}

/// Decodes standard base64 with padding. Gives no value for a bad text.
std::optional<std::string> base64_decode(std::string_view text) {
    if (text.size() % 4 != 0) {
        return std::nullopt;
    }
    std::string out;
    out.reserve(text.size() / 4 * 3);
    for (std::size_t i = 0; i < text.size(); i += 4) {
        int v[4] = {0, 0, 0, 0};
        int pad = 0;
        for (int k = 0; k < 4; ++k) {
            const char c = text[i + static_cast<std::size_t>(k)];
            if (c == '=' && i + 4 == text.size() && k >= 2) {
                ++pad;
                continue;
            }
            if (pad > 0) {
                return std::nullopt;
            }
            v[k] = base64_value(c);
            if (v[k] < 0) {
                return std::nullopt;
            }
        }
        const unsigned bits = (static_cast<unsigned>(v[0]) << 18U) | (static_cast<unsigned>(v[1]) << 12U) |
                              (static_cast<unsigned>(v[2]) << 6U) | static_cast<unsigned>(v[3]);
        out += static_cast<char>((bits >> 16U) & 0xFFU);
        if (pad < 2) {
            out += static_cast<char>((bits >> 8U) & 0xFFU);
        }
        if (pad < 1) {
            out += static_cast<char>(bits & 0xFFU);
        }
    }
    return out;
}

/// Removes spaces at the start and the end.
std::string_view trim(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
        text.remove_prefix(1);
    }
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) {
        text.remove_suffix(1);
    }
    return text;
}

/// Reads a positive decimal ID.
std::optional<std::int64_t> to_id(std::string_view text) {
    std::int64_t value = 0;
    for (char c : text) {
        if (c < '0' || c > '9' || value > (INT64_MAX - 9) / 10) {
            return std::nullopt;
        }
        value = value * 10 + (c - '0');
    }
    if (text.empty() || value <= 0) {
        return std::nullopt;
    }
    return value;
}

/// Reads the name of a file role.
Result<assets::FileRole> parse_file_role(std::string_view text) {
    for (int i = 1; i <= 6; ++i) {
        const auto role = static_cast<assets::FileRole>(i);
        if (text == assets::to_string(role)) {
            return role;
        }
    }
    return Error{ErrorCode::invalid_argument, "Unknown file role: \"" + std::string(text) + "\"."};
}

/// Checks a file name: one name of a relative path, with no folder.
Result<void> check_filename(std::string_view name) {
    if (name.empty() || name == "." || name == ".." || name.size() > 255 ||
        name.find_first_of("/\\") != std::string_view::npos) {
        return Error{ErrorCode::invalid_argument, "The file name must be one name without folders."};
    }
    if (!assets::is_valid_rel_path(name)) {
        return Error{ErrorCode::invalid_argument, "The file name is not a valid name."};
    }
    return {};
}

/// Converts a file time to seconds since 1970.
std::int64_t to_unix_seconds(std::filesystem::file_time_type time) {
#if defined(_MSC_VER)
    const auto system = std::chrono::clock_cast<std::chrono::system_clock>(time);
#else
    const auto system = std::chrono::file_clock::to_sys(time);
#endif
    return std::chrono::duration_cast<std::chrono::seconds>(system.time_since_epoch()).count();
}

/// Gives the UTC year and month of a time in ms, as "yyyy/mm".
std::string year_month(std::int64_t ms) {
    const std::time_t seconds = static_cast<std::time_t>(ms / 1000);
    std::tm utc{};
#if defined(_WIN32)
    gmtime_s(&utc, &seconds);
#else
    gmtime_r(&seconds, &utc);
#endif
    const int year = std::clamp(utc.tm_year + 1900, 0, 9999);
    const int month = std::clamp(utc.tm_mon + 1, 1, 12);
    std::string text = std::to_string(year);
    text.insert(0, 4 - text.size(), '0');
    text += month < 10 ? "/0" : "/";
    text += std::to_string(month);
    return text;
}

/// Reads the metadata JSON of a row. Values that are not valid are left out.
UploadMetadata metadata_from_json(const json& j) {
    UploadMetadata m;
    m.filename = j.value("filename", "");
    if (auto kind = parse_asset_kind(j.value("kind", "")); kind) {
        m.kind = kind.value();
    }
    m.title = j.value("title", "");
    if (j.contains("asset") && j["asset"].is_number_integer()) {
        m.asset = j["asset"].get<std::int64_t>();
    }
    if (auto role = parse_file_role(j.value("role", "original")); role) {
        m.role = role.value();
    }
    m.name = j.value("name", "");
    m.media_type = j.value("media_type", "");
    m.hash = j.value("hash", "");
    if (j.contains("storage") && j["storage"].is_number_integer()) {
        m.storage = j["storage"].get<std::int64_t>();
    }
    return m;
}

/// Reads an upload row.
Upload read_upload(const std::vector<Value>& row, std::int64_t expire_ms) {
    Upload u;
    u.id = as_int(row[0]);
    u.uuid = as_text(row[1]);
    u.storage = as_int(row[2]);
    u.length = static_cast<std::uint64_t>(as_int(row[3]));
    u.offset = static_cast<std::uint64_t>(as_int(row[4]));
    u.metadata = metadata_from_json(detail::as_json(row[5]));
    u.state = static_cast<UploadState>(as_int(row[6]));
    u.token = as_int(row[7]);
    if (!is_null(row[8])) {
        u.asset = as_int(row[8]);
    }
    if (!is_null(row[9])) {
        u.file = as_int(row[9]);
    }
    u.message = as_text(row[10]);
    u.created_ms = as_int(row[11]);
    u.updated_ms = as_int(row[12]);
    u.expires_ms = u.state == UploadState::open ? u.updated_ms + expire_ms : 0;
    return u;
}

/// Gives the path of the part file of an upload.
std::filesystem::path part_path(const std::filesystem::path& root, std::string_view uuid) {
    return root / path_from_utf8(upload_folder) / path_from_utf8(std::string(uuid) + ".part");
}

/// Sets the state and the message of an upload row.
Result<void> set_state(db::Connection& connection, std::int64_t id, UploadState state, std::string_view message) {
    auto ran =
        connection.run("UPDATE keep_upload SET upload_state = ?, message = ?, updated_ms = ? WHERE id = ?",
                       {static_cast<std::int64_t>(state), std::string(message.substr(0, 2000)), detail::now_ms(), id});
    if (!ran) {
        return ran.error();
    }
    return {};
}

}  // namespace

/// Looks the name up in the table of state names.
const char* to_string(UploadState state) noexcept {
    const auto i = static_cast<std::size_t>(state);
    return i < state_names.size() ? state_names[i] : "";
}

/// Splits the pairs at the commas, decodes each value and checks the known keys. Unknown keys are
/// ignored, as tus permits.
Result<UploadMetadata> parse_upload_metadata(std::string_view header) {
    UploadMetadata m;
    while (!header.empty()) {
        const auto comma = header.find(',');
        const std::string_view pair = trim(header.substr(0, comma));
        header = comma == std::string_view::npos ? std::string_view{} : header.substr(comma + 1);
        if (pair.empty()) {
            continue;
        }
        const auto space = pair.find(' ');
        const std::string_view key = pair.substr(0, space);
        std::string value;
        if (space != std::string_view::npos) {
            auto decoded = base64_decode(trim(pair.substr(space + 1)));
            if (!decoded) {
                return Error{ErrorCode::invalid_argument,
                             "The value of \"" + std::string(key) + "\" in Upload-Metadata is not base64."};
            }
            value = std::move(decoded).value();
        }
        if (key == "filename") {
            m.filename = value;
        } else if (key == "kind") {
            auto kind = parse_asset_kind(value);
            if (!kind) {
                return kind.error();
            }
            m.kind = kind.value();
        } else if (key == "title") {
            m.title = value;
        } else if (key == "asset") {
            auto id = to_id(value);
            if (!id) {
                return Error{ErrorCode::invalid_argument, "The asset in Upload-Metadata is not an ID."};
            }
            m.asset = *id;
        } else if (key == "role") {
            auto role = parse_file_role(value);
            if (!role) {
                return role.error();
            }
            m.role = role.value();
        } else if (key == "name") {
            m.name = value;
        } else if (key == "media_type" || key == "filetype") {
            m.media_type = value;
        } else if (key == "hash") {
            if (!value.empty() && !assets::is_blake3_text(value)) {
                return Error{ErrorCode::invalid_argument,
                             "The hash in Upload-Metadata must be \"blake3:\" and 64 hex digits."};
            }
            m.hash = value;
        } else if (key == "storage") {
            auto id = to_id(value);
            if (!id) {
                return Error{ErrorCode::invalid_argument, "The storage in Upload-Metadata is not an ID."};
            }
            m.storage = *id;
        }
    }
    if (auto checked = check_filename(m.filename); !checked) {
        return checked.error();
    }
    if (m.role == assets::FileRole::sidecar && m.name.empty()) {
        return Error{ErrorCode::invalid_argument, "A sidecar file needs a name in Upload-Metadata."};
    }
    return m;
}

/// Writes the fields that are set.
json to_json(const UploadMetadata& m) {
    json j{{"filename", m.filename}, {"role", assets::to_string(m.role)}};
    if (m.kind) {
        j["kind"] = assets::to_string(*m.kind);
    }
    if (!m.title.empty()) {
        j["title"] = m.title;
    }
    if (m.asset) {
        j["asset"] = *m.asset;
    }
    if (!m.name.empty()) {
        j["name"] = m.name;
    }
    if (!m.media_type.empty()) {
        j["media_type"] = m.media_type;
    }
    if (!m.hash.empty()) {
        j["hash"] = m.hash;
    }
    if (m.storage) {
        j["storage"] = *m.storage;
    }
    return j;
}

/// Writes all fields. A missing asset or file is null.
json to_json(const Upload& u) {
    return json{{"id", u.uuid},
                {"storage", u.storage},
                {"length", u.length},
                {"offset", u.offset},
                {"metadata", to_json(u.metadata)},
                {"state", to_string(u.state)},
                {"asset", u.asset ? json(*u.asset) : json(nullptr)},
                {"file", u.file ? json(*u.file) : json(nullptr)},
                {"message", u.message},
                {"created_ms", u.created_ms},
                {"updated_ms", u.updated_ms},
                {"expires_ms", u.expires_ms}};
}

/// Keeps the pool, the host and the settings.
Uploads::Uploads(StorePool& pool, assets::HostId self, UploadSettings settings)
    : pool_(pool), self_(self), settings_(settings) {}

/// Finds the online mount of the storage on the Keep host.
Result<std::filesystem::path> Uploads::root_of(assets::AssetStore& store, assets::StorageId storage) {
    auto mounts = store.mounts(self_);
    if (!mounts) {
        return mounts.error();
    }
    for (const auto& m : mounts.value()) {
        if (m.storage == storage && m.enabled && m.state == assets::MountState::online) {
            return path_from_utf8(m.root);
        }
    }
    return Error{ErrorCode::conflict, "The ingest storage is not mounted online on the Keep host."};
}

/// Gives the shared lock of the UUID, and forgets the locks that no upload holds.
std::shared_ptr<std::mutex> Uploads::lock_of(const std::string& uuid) {
    std::lock_guard guard(locks_mutex_);
    for (auto it = locks_.begin(); it != locks_.end();) {
        it = it->second.expired() ? locks_.erase(it) : std::next(it);
    }
    auto& weak = locks_[uuid];
    auto lock = weak.lock();
    if (!lock) {
        lock = std::make_shared<std::mutex>();
        weak = lock;
    }
    return lock;
}

/// Picks the storage, makes the empty part file and inserts the row.
Result<Upload> Uploads::create(std::int64_t token, std::uint64_t length, const UploadMetadata& metadata) {
    if (auto checked = check_filename(metadata.filename); !checked) {
        return checked.error();
    }
    if (settings_.max_size > 0 && length > settings_.max_size) {
        return Error{ErrorCode::invalid_argument, "The file is larger than the largest upload of this server."};
    }
    if (length > static_cast<std::uint64_t>(INT64_MAX)) {
        return Error{ErrorCode::invalid_argument, "The length is too large."};
    }
    auto lease = pool_.acquire();
    if (!lease) {
        return lease.error();
    }
    auto& store = *lease.value();
    std::optional<assets::StorageId> storage = metadata.storage;
    if (!storage) {
        auto storages = store.storages();
        if (!storages) {
            return storages.error();
        }
        for (const auto& s : storages.value()) {
            if ((s.purposes & assets::purpose_ingest) != 0 && !s.read_only && root_of(store, s.id)) {
                storage = s.id;
                break;
            }
        }
        if (!storage) {
            return Error{ErrorCode::conflict, "No ingest storage is mounted online on the Keep host."};
        }
    } else {
        auto found = store.find_storage(*storage);
        if (!found) {
            return found.error();
        }
        if (!found.value()) {
            return Error{ErrorCode::not_found, "The storage does not exist."};
        }
        if (found.value()->read_only) {
            return Error{ErrorCode::conflict, "The storage is read-only."};
        }
    }
    auto root = root_of(store, *storage);
    if (!root) {
        return root.error();
    }
    if (metadata.asset) {
        auto asset = store.find_asset(*metadata.asset);
        if (!asset) {
            return asset.error();
        }
        if (!asset.value()) {
            return Error{ErrorCode::not_found, "The asset of the upload does not exist."};
        }
    }
    Upload u;
    u.uuid = assets::make_uuid();
    u.storage = *storage;
    u.length = length;
    u.metadata = metadata;
    u.token = token;
    u.created_ms = detail::now_ms();
    u.updated_ms = u.created_ms;
    u.expires_ms = u.updated_ms + settings_.expire_ms;
    const auto part = part_path(root.value(), u.uuid);
    std::error_code ec;
    std::filesystem::create_directories(part.parent_path(), ec);
    if (ec) {
        return Error{ErrorCode::io, "Cannot make the upload folder: " + ec.message()};
    }
    if (!std::ofstream(part, std::ios::binary | std::ios::trunc)) {
        return Error{ErrorCode::io, "Cannot make the part file of the upload."};
    }
    auto ran = store.connection().run(
        "INSERT INTO keep_upload (uuid, storage_id, upload_length, upload_offset, metadata, upload_state, token_id, "
        "asset_id, file_id, message, created_ms, updated_ms) VALUES (?, ?, ?, 0, ?, ?, ?, NULL, NULL, '', ?, ?)",
        {u.uuid, u.storage, static_cast<std::int64_t>(length), to_json(metadata).dump(),
         static_cast<std::int64_t>(UploadState::open), token, u.created_ms, u.updated_ms});
    if (!ran) {
        std::filesystem::remove(part, ec);
        return ran.error();
    }
    u.id = store.connection().last_insert_id();
    if (length == 0) {
        return finish(store, std::move(u), part);
    }
    return u;
}

/// Selects the row by UUID and checks the owner.
Result<Upload> Uploads::find(std::string_view uuid, std::int64_t token, bool all) {
    auto lease = pool_.acquire();
    if (!lease) {
        return lease.error();
    }
    auto rows = lease.value()->connection().query(
        "SELECT " + std::string(upload_columns) + " FROM keep_upload WHERE uuid = ?", {std::string(uuid)});
    if (!rows) {
        return rows.error();
    }
    if (rows.value().rows.empty()) {
        return Error{ErrorCode::not_found, "The upload does not exist."};
    }
    Upload u = read_upload(rows.value().rows.front(), settings_.expire_ms);
    if (!all && u.token != token) {
        return Error{ErrorCode::not_found, "The upload does not exist."};
    }
    return u;
}

/// Selects the newest rows of the token, or of all tokens.
Result<std::vector<Upload>> Uploads::list(std::int64_t token, bool all, int limit) {
    if (limit < 1 || limit > 500) {
        return Error{ErrorCode::invalid_argument, "The limit must be 1 to 500."};
    }
    auto lease = pool_.acquire();
    if (!lease) {
        return lease.error();
    }
    auto& connection = lease.value()->connection();
    const std::string end = " ORDER BY id DESC" + detail::limit_clause(connection.backend(), limit);
    auto rows =
        all ? connection.query("SELECT " + std::string(upload_columns) + " FROM keep_upload" + end)
            : connection.query("SELECT " + std::string(upload_columns) + " FROM keep_upload WHERE token_id = ?" + end,
                               {token});
    if (!rows) {
        return rows.error();
    }
    std::vector<Upload> out;
    for (const auto& row : rows.value().rows) {
        out.push_back(read_upload(row, settings_.expire_ms));
    }
    return out;
}

/// Checks the offset, writes the part at the end of the part file and updates the row.
Result<Upload> Uploads::append(std::string_view uuid, std::int64_t token, bool all, std::uint64_t offset,
                               std::span<const std::byte> data) {
    auto lock = lock_of(std::string(uuid));
    std::lock_guard guard(*lock);
    auto found = find(uuid, token, all);
    if (!found) {
        return found.error();
    }
    Upload u = std::move(found).value();
    if (u.state != UploadState::open) {
        return Error{ErrorCode::not_found, "The upload is " + std::string(to_string(u.state)) + "."};
    }
    if (offset != u.offset) {
        return Error{ErrorCode::conflict,
                     "The offset is " + std::to_string(u.offset) + ", not " + std::to_string(offset) + "."};
    }
    if (data.size() > u.length - u.offset) {
        return Error{ErrorCode::invalid_argument, "The part goes past the length of the upload."};
    }
    auto lease = pool_.acquire();
    if (!lease) {
        return lease.error();
    }
    auto& store = *lease.value();
    auto root = root_of(store, u.storage);
    if (!root) {
        return root.error();
    }
    const auto part = part_path(root.value(), u.uuid);
    std::error_code ec;
    const auto size = std::filesystem::file_size(part, ec);
    if (ec) {
        return Error{ErrorCode::io, "The part file of the upload is gone: " + ec.message()};
    }
    // A part that was written before a crash, but not counted, is removed: the client sends it again.
    if (size != u.offset) {
        std::filesystem::resize_file(part, u.offset, ec);
        if (ec) {
            return Error{ErrorCode::io, "Cannot cut the part file: " + ec.message()};
        }
    }
    // std::ofstream takes the native path, so that a name that is not ASCII works on Windows too.
    std::ofstream out(part, std::ios::binary | std::ios::app);
    if (!out) {
        return Error{ErrorCode::io, "Cannot open the part file of the upload."};
    }
    out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    out.flush();
    const bool written = static_cast<bool>(out);
    out.close();
    if (!written || out.fail()) {
        std::filesystem::resize_file(part, u.offset, ec);
        return Error{ErrorCode::io, "Cannot write the part file of the upload (is the disk full?)."};
    }
    u.offset += data.size();
    u.updated_ms = detail::now_ms();
    u.expires_ms = u.updated_ms + settings_.expire_ms;
    auto ran = store.connection().run("UPDATE keep_upload SET upload_offset = ?, updated_ms = ? WHERE id = ?",
                                      {static_cast<std::int64_t>(u.offset), u.updated_ms, u.id});
    if (!ran) {
        return ran.error();
    }
    if (u.offset == u.length) {
        return finish(store, std::move(u), part);
    }
    return u;
}

/// Hashes the part file, compares the hash, moves the file to "<yyyy>/<mm>/<asset uuid>/<name>" and
/// adds the asset, the file and the replica in one transaction. On a failure, the file goes back to
/// the part file name, and the state becomes failed.
Result<Upload> Uploads::finish(assets::AssetStore& store, Upload u, const std::filesystem::path& part) {
    auto fail = [&](const std::string& message) -> Result<Upload> {
        std::error_code ec;
        std::filesystem::remove(part, ec);
        if (auto set = set_state(store.connection(), u.id, UploadState::failed, message); !set) {
            return set.error();
        }
        u.state = UploadState::failed;
        u.message = message;
        u.expires_ms = 0;
        return u;
    };
    auto hash = assets::hash_file(part);
    if (!hash) {
        return fail("Cannot read the uploaded file: " + hash.error().message);
    }
    if (!u.metadata.hash.empty() && u.metadata.hash != hash.value()) {
        return fail("The hash of the uploaded file is " + hash.value() + ", not " + u.metadata.hash + ".");
    }
    auto root = root_of(store, u.storage);
    if (!root) {
        return fail(root.error().message);
    }

    assets::Asset asset;
    if (u.metadata.asset) {
        auto found = store.find_asset(*u.metadata.asset);
        if (!found || !found.value()) {
            return fail("The asset of the upload does not exist.");
        }
        asset = *found.value();
    } else {
        const auto [kind, media] = assets::kind_of_path(u.metadata.filename);
        asset.uuid = assets::make_uuid();
        asset.kind = u.metadata.kind.value_or(kind);
        asset.title = u.metadata.title.empty() ? u.metadata.filename : u.metadata.title;
    }
    auto rel = assets::normalize_rel_path(year_month(u.created_ms) + "/" + asset.uuid + "/" + u.metadata.filename);
    if (!rel) {
        return fail(rel.error().message);
    }
    const auto target = assets::join_root(path_to_utf8(root.value()), rel.value());
    std::error_code ec;
    if (std::filesystem::exists(target, ec)) {
        return fail("A file exists at " + rel.value() + ".");
    }
    std::filesystem::create_directories(target.parent_path(), ec);
    if (ec) {
        return fail("Cannot make the folder of the file: " + ec.message());
    }
    std::filesystem::rename(part, target, ec);
    if (ec) {
        return fail("Cannot move the uploaded file: " + ec.message());
    }
    const auto mtime = std::filesystem::last_write_time(target, ec);
    const std::int64_t mtime_s = ec ? 0 : to_unix_seconds(mtime);

    auto added = [&]() -> Result<std::pair<assets::AssetId, assets::FileId>> {
        auto tx = db::Transaction::begin(store.connection());
        if (!tx) {
            return tx.error();
        }
        if (asset.id == 0) {
            auto id = store.add_asset(asset);
            if (!id) {
                return id.error();
            }
            asset.id = id.value();
        }
        const auto media =
            u.metadata.media_type.empty() ? assets::kind_of_path(u.metadata.filename).second : u.metadata.media_type;
        assets::FileId file_id = 0;
        auto existing = store.find_file(asset.id, u.metadata.role, u.metadata.name);
        if (!existing) {
            return existing.error();
        }
        if (existing.value()) {
            assets::AssetFile f = *existing.value();
            if (!f.content_hash.empty() && f.content_hash != hash.value()) {
                return Error{ErrorCode::conflict, "The asset has a different " +
                                                      std::string(assets::to_string(u.metadata.role)) +
                                                      " file. Upload it as a new asset, or with a different role."};
            }
            if (f.content_hash.empty() || f.size != static_cast<std::int64_t>(u.length)) {
                f.content_hash = hash.value();
                f.size = static_cast<std::int64_t>(u.length);
                if (auto updated = store.update_file(f); !updated) {
                    return updated.error();
                }
            }
            file_id = f.id;
        } else {
            assets::AssetFile f;
            f.asset = asset.id;
            f.role = u.metadata.role;
            f.name = u.metadata.name;
            f.media_type = media;
            f.size = static_cast<std::int64_t>(u.length);
            f.content_hash = hash.value();
            auto id = store.add_file(f);
            if (!id) {
                return id.error();
            }
            file_id = id.value();
        }
        assets::Replica r;
        r.file = file_id;
        r.storage = u.storage;
        r.rel_path = rel.value();
        r.size = static_cast<std::int64_t>(u.length);
        r.mtime = mtime_s;
        r.state = assets::ReplicaState::present;
        r.verified_ms = detail::now_ms();
        if (auto id = store.add_replica(r); !id) {
            return id.error();
        }
        auto ran = store.connection().run(
            "UPDATE keep_upload SET upload_state = ?, asset_id = ?, file_id = ?, updated_ms = ? WHERE id = ?",
            {static_cast<std::int64_t>(UploadState::done), asset.id, file_id, detail::now_ms(), u.id});
        if (!ran) {
            return ran.error();
        }
        if (auto committed = tx.value().commit(); !committed) {
            return committed.error();
        }
        return std::pair{asset.id, file_id};
    }();
    if (!added) {
        // Put the file back, so that the failure removes it with the part file.
        std::filesystem::rename(target, part, ec);
        return fail(added.error().message);
    }
    u.state = UploadState::done;
    u.asset = added.value().first;
    u.file = added.value().second;
    u.expires_ms = 0;
    return u;
}

/// Sets the state to expired and removes the part file.
Result<void> Uploads::terminate(std::string_view uuid, std::int64_t token, bool all) {
    auto lock = lock_of(std::string(uuid));
    std::lock_guard guard(*lock);
    auto found = find(uuid, token, all);
    if (!found) {
        return found.error();
    }
    if (found.value().state != UploadState::open) {
        return Error{ErrorCode::conflict, "The upload is " + std::string(to_string(found.value().state)) + "."};
    }
    auto lease = pool_.acquire();
    if (!lease) {
        return lease.error();
    }
    if (auto root = root_of(*lease.value(), found.value().storage); root) {
        std::error_code ec;
        std::filesystem::remove(part_path(root.value(), found.value().uuid), ec);
    }
    return set_state(lease.value()->connection(), found.value().id, UploadState::expired, "Ended by the client.");
}

/// Selects the open rows that are too old, and ends each one.
Result<std::int64_t> Uploads::expire(std::int64_t now_ms) {
    std::vector<Upload> old;
    {
        auto lease = pool_.acquire();
        if (!lease) {
            return lease.error();
        }
        auto rows = lease.value()->connection().query(
            "SELECT " + std::string(upload_columns) + " FROM keep_upload WHERE upload_state = ? AND updated_ms < ?",
            {static_cast<std::int64_t>(UploadState::open), now_ms - settings_.expire_ms});
        if (!rows) {
            return rows.error();
        }
        for (const auto& row : rows.value().rows) {
            old.push_back(read_upload(row, settings_.expire_ms));
        }
    }
    std::int64_t count = 0;
    for (const auto& u : old) {
        auto lock = lock_of(u.uuid);
        std::lock_guard guard(*lock);
        auto lease = pool_.acquire();
        if (!lease) {
            return lease.error();
        }
        if (auto root = root_of(*lease.value(), u.storage); root) {
            std::error_code ec;
            std::filesystem::remove(part_path(root.value(), u.uuid), ec);
        }
        auto ran = lease.value()->connection().run(
            "UPDATE keep_upload SET upload_state = ?, message = ? WHERE id = ? AND upload_state = ? AND updated_ms < ?",
            {static_cast<std::int64_t>(UploadState::expired), std::string("No part arrived for the expiry time."), u.id,
             static_cast<std::int64_t>(UploadState::open), now_ms - settings_.expire_ms});
        if (!ran) {
            return ran.error();
        }
        count += ran.value();
    }
    return count;
}

}  // namespace dc::keep
