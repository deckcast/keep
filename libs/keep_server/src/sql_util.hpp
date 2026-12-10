// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors
#pragma once

/// @file
/// Small helpers of keep_server for SQL values, times and page sizes. Internal to the library.

#include <deckcast/db/changes.hpp>
#include <deckcast/db/connection.hpp>

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>

namespace dc::keep::detail {

/// Gives the time now in milliseconds since 1970.
inline std::int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

/// Gives an integer value, or 0 for NULL.
inline std::int64_t as_int(const db::Value& value) noexcept {
    if (const auto* i = std::get_if<std::int64_t>(&value)) {
        return *i;
    }
    if (const auto* d = std::get_if<double>(&value)) {
        return static_cast<std::int64_t>(*d);
    }
    return 0;
}

/// Tells if a value is NULL.
inline bool is_null(const db::Value& value) noexcept {
    return std::holds_alternative<std::nullptr_t>(value);
}

/// Gives a text value, or an empty text for NULL.
inline std::string as_text(const db::Value& value) {
    if (const auto* s = std::get_if<std::string>(&value)) {
        return *s;
    }
    return {};
}

/// Reads a JSON object from a text column. A bad or empty text gives an empty object.
inline nlohmann::json as_json(const db::Value& value) {
    auto j = nlohmann::json::parse(as_text(value), nullptr, false);
    if (j.is_discarded()) {
        return nlohmann::json::object();
    }
    return j;
}

/// Gives the end of a query that keeps the first n rows, in the dialect of the back end. n is a
/// checked integer, so it is safe in the text.
inline std::string limit_clause(db::Backend backend, int n) {
    const std::string count = std::to_string(n);
    switch (backend) {
        case db::Backend::sqlserver: return " OFFSET 0 ROWS FETCH NEXT " + count + " ROWS ONLY";
        case db::Backend::firebird: return " ROWS " + count;
        case db::Backend::mysql:
        case db::Backend::sqlite:
        case db::Backend::postgresql: break;
    }
    return " LIMIT " + count;
}

/// Records a change of the module "keep" in the change log of the connection.
inline Result<void> record_change(db::Connection& connection, std::string_view entity, std::int64_t id,
                                  db::ChangeType type) {
    auto log = db::ChangeLog::open(connection, "keepd");
    if (!log) {
        return log.error();
    }
    return log.value().record("keep", entity, id, type);
}

}  // namespace dc::keep::detail
