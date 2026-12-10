// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors
#include <deckcast/base/path.hpp>
#include <deckcast/keep/settings.hpp>

#include <nlohmann/json.hpp>

#include <fstream>
#include <sstream>

namespace dc::keep {

namespace {

using json = nlohmann::json;

/// Gives an invalid_argument error for a key.
Error bad_key(std::string_view key, std::string_view need) {
    return Error{ErrorCode::invalid_argument,
                 "The setting \"" + std::string(key) + "\" must be " + std::string(need) + "."};
}

/// Reads a whole number in a range.
Result<std::int64_t> read_int(const json& value, std::string_view key, std::int64_t low, std::int64_t high) {
    if (!value.is_number_integer() || value.get<std::int64_t>() < low || value.get<std::int64_t>() > high) {
        return bad_key(key, "a whole number from " + std::to_string(low) + " to " + std::to_string(high));
    }
    return value.get<std::int64_t>();
}

/// Reads a text.
Result<std::string> read_text(const json& value, std::string_view key) {
    if (!value.is_string()) {
        return bad_key(key, "a text");
    }
    return value.get<std::string>();
}

}  // namespace

/// Reads each known key, and refuses unknown keys.
Result<ServerSettings> parse_settings(std::string_view text) {
    const json j = json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
        return Error{ErrorCode::parse, "The settings are not a JSON object."};
    }
    ServerSettings s;
    for (const auto& [key, value] : j.items()) {
        if (key == "listen") {
            auto v = read_text(value, key);
            if (!v) {
                return v.error();
            }
            s.listen = std::move(v).value();
        } else if (key == "port") {
            auto v = read_int(value, key, 1, 65535);
            if (!v) {
                return v.error();
            }
            s.port = static_cast<std::uint16_t>(v.value());
        } else if (key == "tls") {
            if (!value.is_object() || !value.contains("cert") || !value.contains("key") ||
                !value.at("cert").is_string() || !value.at("key").is_string()) {
                return bad_key(key, "an object with \"cert\" and \"key\" (file paths)");
            }
            s.tls_cert = path_from_utf8(value.at("cert").get<std::string>());
            s.tls_key = path_from_utf8(value.at("key").get<std::string>());
        } else if (key == "allow_plain_http") {
            if (!value.is_boolean()) {
                return bad_key(key, "true or false");
            }
            s.allow_plain_http = value.get<bool>();
        } else if (key == "io_threads") {
            auto v = read_int(value, key, 0, 256);
            if (!v) {
                return v.error();
            }
            s.io_threads = static_cast<std::size_t>(v.value());
        } else if (key == "workers") {
            auto v = read_int(value, key, 1, 256);
            if (!v) {
                return v.error();
            }
            s.workers = static_cast<std::size_t>(v.value());
        } else if (key == "database") {
            auto v = read_text(value, key);
            if (!v) {
                return v.error();
            }
            s.database = path_from_utf8(v.value());
        } else if (key == "host_name") {
            auto v = read_text(value, key);
            if (!v) {
                return v.error();
            }
            s.host_name = std::move(v).value();
        } else if (key == "check_mounts_seconds") {
            auto v = read_int(value, key, 5, 86400);
            if (!v) {
                return v.error();
            }
            s.check_mounts_seconds = static_cast<int>(v.value());
        } else if (key == "max_body_bytes") {
            auto v = read_int(value, key, 1024, std::int64_t{1} << 40);
            if (!v) {
                return v.error();
            }
            s.max_body_bytes = static_cast<std::uint64_t>(v.value());
        } else if (key == "job_threads") {
            auto v = read_int(value, key, 1, 64);
            if (!v) {
                return v.error();
            }
            s.job_threads = static_cast<std::size_t>(v.value());
        } else if (key == "scan_every_minutes") {
            auto v = read_int(value, key, 0, 525600);
            if (!v) {
                return v.error();
            }
            s.scan_every_minutes = static_cast<int>(v.value());
        } else if (key == "hash_every_hours") {
            auto v = read_int(value, key, 0, 8760);
            if (!v) {
                return v.error();
            }
            s.hash_every_hours = static_cast<int>(v.value());
        } else if (key == "verify_age_days") {
            auto v = read_int(value, key, 0, 3650);
            if (!v) {
                return v.error();
            }
            s.verify_age_days = static_cast<int>(v.value());
        } else if (key == "upload_max_bytes") {
            auto v = read_int(value, key, 0, std::int64_t{1} << 50);
            if (!v) {
                return v.error();
            }
            s.upload_max_bytes = static_cast<std::uint64_t>(v.value());
        } else if (key == "upload_chunk_bytes") {
            auto v = read_int(value, key, 1 << 16, std::int64_t{1} << 32);
            if (!v) {
                return v.error();
            }
            s.upload_chunk_bytes = static_cast<std::uint64_t>(v.value());
        } else if (key == "upload_expire_hours") {
            auto v = read_int(value, key, 1, 8760);
            if (!v) {
                return v.error();
            }
            s.upload_expire_hours = static_cast<int>(v.value());
        } else {
            return Error{ErrorCode::invalid_argument, "The setting \"" + key + "\" is not known."};
        }
    }
    return s;
}

/// Compares the address with the loopback forms.
bool is_loopback(std::string_view address) noexcept {
    return address == "localhost" || address == "::1" || address.starts_with("127.");
}

/// Refuses plain HTTP on an address that other computers can reach, unless the settings allow it.
Result<void> check_settings(const ServerSettings& settings) {
    if (settings.tls_cert.empty() != settings.tls_key.empty()) {
        return Error{ErrorCode::invalid_argument, "TLS needs both \"cert\" and \"key\"."};
    }
    if (settings.tls_cert.empty() && !is_loopback(settings.listen) && !settings.allow_plain_http) {
        return Error{ErrorCode::invalid_argument,
                     "keepd listens on " + settings.listen +
                         " without TLS. Tokens would cross the network as plain text. Set \"tls\", or set "
                         "\"allow_plain_http\" when a TLS proxy is in front of keepd."};
    }
    return {};
}

/// Reads the file and parses it.
Result<ServerSettings> load_settings(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        return Error{ErrorCode::not_found, "Cannot open the settings file " + path_to_utf8(file) + "."};
    }
    std::ostringstream text;
    text << in.rdbuf();
    auto settings = parse_settings(text.str());
    if (!settings) {
        return Error{settings.error().code, path_to_utf8(file) + ": " + settings.error().message};
    }
    return settings;
}

}  // namespace dc::keep
