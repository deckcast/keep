// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors
#include <deckcast/keep/tokens.hpp>

#include "sql_util.hpp"

#include <openssl/evp.h>
#include <openssl/rand.h>

#include <array>
#include <chrono>

namespace dc::keep {

namespace {

using db::Value;
using detail::as_int;
using detail::now_ms;

/// The columns of keep_token, in the order of read_token().
constexpr std::string_view token_columns = "id, name, token_role, host_id, created_ms, last_used_ms, revoked";

/// Reads a token row.
TokenInfo read_token(const std::vector<Value>& row) {
    TokenInfo t;
    t.id = as_int(row[0]);
    if (const auto* s = std::get_if<std::string>(&row[1])) {
        t.name = *s;
    }
    t.role = static_cast<Role>(as_int(row[2]));
    if (!std::holds_alternative<std::nullptr_t>(row[3])) {
        t.host = as_int(row[3]);
    }
    t.created_ms = as_int(row[4]);
    t.last_used_ms = as_int(row[5]);
    t.revoked = as_int(row[6]) != 0;
    return t;
}

/// Gives bytes as lower-case hexadecimal digits.
std::string to_hex(const unsigned char* data, std::size_t size) {
    constexpr char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(size * 2);
    for (std::size_t i = 0; i < size; ++i) {
        out += digits[data[i] >> 4U];
        out += digits[data[i] & 0xFU];
    }
    return out;
}

}  // namespace

/// Uses the one-shot digest of OpenSSL.
std::string sha256_hex(std::string_view text) {
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int size = 0;
    EVP_Digest(text.data(), text.size(), digest.data(), &size, EVP_sha256(), nullptr);
    return to_hex(digest.data(), size);
}

/// Makes 32 random bytes, keeps the hash of the secret and gives the secret.
Result<std::string> create_token(db::Connection& connection, std::string_view name, Role role,
                                 std::optional<assets::HostId> host) {
    if (role == Role::host && !host) {
        return Error{ErrorCode::invalid_argument, "A host token needs a host."};
    }
    std::array<unsigned char, 32> bytes{};
    if (RAND_bytes(bytes.data(), static_cast<int>(bytes.size())) != 1) {
        return Error{ErrorCode::internal, "The random source of OpenSSL failed."};
    }
    const std::string secret = std::string(token_prefix) + to_hex(bytes.data(), bytes.size());
    auto ran = connection.run(
        "INSERT INTO keep_token (name, token_hash, token_role, host_id, created_ms, last_used_ms, revoked) "
        "VALUES (?, ?, ?, ?, ?, 0, 0)",
        {std::string(name), sha256_hex(secret), static_cast<std::int64_t>(role), host ? Value{*host} : Value{nullptr},
         now_ms()});
    if (!ran) {
        return ran.error();
    }
    return secret;
}

/// Looks up the hash, refuses revoked tokens and updates the last use at most once a minute.
Result<TokenInfo> check_token(db::Connection& connection, std::string_view secret) {
    if (!secret.starts_with(token_prefix)) {
        return Error{ErrorCode::not_found, "The token is not known."};
    }
    auto rows = connection.query("SELECT " + std::string(token_columns) + " FROM keep_token WHERE token_hash = ?",
                                 {sha256_hex(secret)});
    if (!rows) {
        return rows.error();
    }
    if (rows.value().rows.empty()) {
        return Error{ErrorCode::not_found, "The token is not known."};
    }
    TokenInfo token = read_token(rows.value().rows.front());
    if (token.revoked) {
        return Error{ErrorCode::not_found, "The token was revoked."};
    }
    const std::int64_t now = now_ms();
    if (now - token.last_used_ms > 60000) {
        // A failed update does not stop the request: the last use is only for people.
        (void)connection.run("UPDATE keep_token SET last_used_ms = ? WHERE id = ?", {now, token.id});
        token.last_used_ms = now;
    }
    return token;
}

/// Sets the revoked flag.
Result<void> revoke_token(db::Connection& connection, std::int64_t id) {
    auto ran = connection.run("UPDATE keep_token SET revoked = 1 WHERE id = ?", {id});
    if (!ran) {
        return ran.error();
    }
    if (ran.value() == 0) {
        return Error{ErrorCode::not_found, "The token does not exist."};
    }
    return {};
}

/// Selects all token rows.
Result<std::vector<TokenInfo>> tokens(db::Connection& connection) {
    auto rows = connection.query("SELECT " + std::string(token_columns) + " FROM keep_token ORDER BY id");
    if (!rows) {
        return rows.error();
    }
    std::vector<TokenInfo> out;
    for (const auto& row : rows.value().rows) {
        out.push_back(read_token(row));
    }
    return out;
}

}  // namespace dc::keep
