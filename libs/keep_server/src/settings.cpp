// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors
#include <deckcast/base/path.hpp>
#include <deckcast/base/settings.hpp>
#include <deckcast/base/settings_map.hpp>
#include <deckcast/keep/settings.hpp>

namespace dc::keep {

namespace {

/// Checks the keys and the values of a file, and reads them.
Result<ServerSettings> read(const Settings& file) {
    ServerSettings s;
    SettingsMap map;
    s.bind(map);
    map.bind("database", s.database)
        .bind("host_name", s.host_name)
        .bind("check_mounts_seconds", s.check_mounts_seconds, SettingRange<int>{5, 86400})
        .bind("job_threads", s.job_threads, SettingRange<u32>{1, 64})
        .bind("scan_every_minutes", s.scan_every_minutes, SettingRange<int>{0, 525600})
        .bind("hash_every_hours", s.hash_every_hours, SettingRange<int>{0, 8760})
        .bind("verify_age_days", s.verify_age_days, SettingRange<int>{0, 3650})
        .bind("upload_max_bytes", s.upload_max_bytes, SettingRange<u64>{0, u64{1} << 50U})
        .bind("upload_chunk_bytes", s.upload_chunk_bytes, SettingRange<u64>{1U << 16U, u64{1} << 32U})
        .bind("upload_expire_hours", s.upload_expire_hours, SettingRange<int>{1, 8760});
    if (auto checked = map.check(file); !checked) {
        return checked.error();
    }
    map.load(file);
    if (s.tls_cert.empty() != s.tls_key.empty()) {
        return Error{ErrorCode::invalid_argument, "The setting \"tls\" needs both \"cert\" and \"key\"."};
    }
    return s;
}

}  // namespace

/// Parses the text, then reads the settings.
Result<ServerSettings> parse_settings(std::string_view text) {
    const auto file = Settings::parse(text);
    if (!file) {
        return file.error();
    }
    return read(file.value());
}

/// Puts the name of the file in the message of an error.
Result<ServerSettings> load_settings(const std::filesystem::path& file) {
    const auto parsed = Settings::load(file);
    if (!parsed) {
        return Error{parsed.error().code, path_to_utf8(file) + ": " + parsed.error().message};
    }
    auto settings = read(parsed.value());
    if (!settings) {
        return Error{settings.error().code, path_to_utf8(file) + ": " + settings.error().message};
    }
    return settings;
}

}  // namespace dc::keep
