// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors
#include <deckcast/keep/settings.hpp>

#include <gtest/gtest.h>

namespace {

using dc::ErrorCode;
using dc::keep::parse_settings;

/// An empty object gives the defaults.
TEST(Settings, Defaults) {
    auto s = parse_settings("{}");
    ASSERT_TRUE(s.ok());
    EXPECT_EQ(s.value().port, dc::keep::default_port);
    EXPECT_EQ(s.value().workers, 8U);
    EXPECT_TRUE(s.value().tls_cert.empty());
}

/// All keys are read.
TEST(Settings, AllKeys) {
    auto s = parse_settings(R"({"listen": "127.0.0.1", "port": 9000, "tls": {"cert": "c.pem", "key": "k.pem"},
        "allow_plain_http": true, "io_threads": 2, "workers": 4, "database": "db.json", "host_name": "nas", "check_mounts_seconds": 30,
        "max_body_bytes": 4096})");
    ASSERT_TRUE(s.ok()) << s.error().message;
    EXPECT_EQ(s.value().listen, "127.0.0.1");
    EXPECT_EQ(s.value().port, 9000);
    EXPECT_EQ(s.value().tls_key, "k.pem");
    EXPECT_TRUE(s.value().allow_plain_http);
    EXPECT_EQ(s.value().io_threads, 2U);
    EXPECT_EQ(s.value().workers, 4U);
    EXPECT_EQ(s.value().database, "db.json");
    EXPECT_EQ(s.value().host_name, "nas");
    EXPECT_EQ(s.value().check_mounts_seconds, 30);
    EXPECT_EQ(s.value().max_body_bytes, 4096U);
}

/// Bad values and unknown keys give errors.
TEST(Settings, Errors) {
    EXPECT_EQ(parse_settings("[]").error().code, ErrorCode::parse);
    EXPECT_EQ(parse_settings(R"({"port": 0})").error().code, ErrorCode::invalid_argument);
    EXPECT_EQ(parse_settings(R"({"port": "80"})").error().code, ErrorCode::invalid_argument);
    EXPECT_EQ(parse_settings(R"({"tls": {"cert": "c.pem"}})").error().code, ErrorCode::invalid_argument);
    EXPECT_EQ(parse_settings(R"({"prot": 80})").error().code, ErrorCode::invalid_argument);
}

/// Plain HTTP is refused on an address that is not loopback, unless the settings allow it.
TEST(Settings, PlainHttp) {
    dc::keep::ServerSettings s;
    EXPECT_TRUE(dc::keep::check_settings(s).ok());
    s.listen = "0.0.0.0";
    EXPECT_EQ(dc::keep::check_settings(s).error().code, ErrorCode::invalid_argument);
    s.allow_plain_http = true;
    EXPECT_TRUE(dc::keep::check_settings(s).ok());
    s.allow_plain_http = false;
    s.tls_cert = "c.pem";
    EXPECT_FALSE(dc::keep::check_settings(s).ok());
    s.tls_key = "k.pem";
    EXPECT_TRUE(dc::keep::check_settings(s).ok());
    EXPECT_TRUE(dc::keep::is_loopback("127.0.0.1"));
    EXPECT_TRUE(dc::keep::is_loopback("::1"));
    EXPECT_FALSE(dc::keep::is_loopback("10.0.0.1"));
}

}  // namespace
