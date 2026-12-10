// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors
#include <deckcast/keep/tokens.hpp>

#include <gtest/gtest.h>

#include "assets_test_util.hpp"

namespace {

using dc::ErrorCode;
using dc::keep::Role;

/// Runs a token test on SQLite in memory, or on a test server that an environment variable names.
class Tokens : public ::testing::TestWithParam<dc::db::Backend> {
protected:
    /// Opens the connection, removes the tables of an earlier run and installs the schema.
    void SetUp() override {
        dc::db::Config config;
        config.backend = GetParam();
        if (GetParam() != dc::db::Backend::sqlite) {
            if (!dc::db::has_backend(GetParam())) {
                GTEST_SKIP() << dc::db::to_string(GetParam()) << " is not in this build.";
            }
            const auto text = dc::db::test::environment(dc::db::test::variable_of(GetParam()));
            if (!text) {
                GTEST_SKIP() << "Set " << dc::db::test::variable_of(GetParam()) << " to run this test.";
            }
            config = dc::db::test::parse_config(GetParam(), *text);
        }
        auto connection = dc::db::Connection::open(config);
        ASSERT_TRUE(connection.ok()) << connection.error().message;
        db_ = std::move(connection).value();
        if (GetParam() != dc::db::Backend::sqlite) {
            for (const char* table :
                 {"keep_job", "keep_upload", "keep_token", "dc_schema_version", "dc_module_version", "dc_change"}) {
                auto dropped = db_->execute(dc::db::test::drop_sql(GetParam(), table));
                ASSERT_TRUE(dropped.ok()) << table << ": " << dropped.error().message;
            }
        }
        auto installed = dc::keep::install_keep_schema(*db_);
        ASSERT_TRUE(installed.ok()) << installed.error().message;
    }

    std::unique_ptr<dc::db::Connection> db_;  ///< The connection.
};

/// The SHA-256 of a known text.
TEST(Sha256, KnownValue) {
    EXPECT_EQ(dc::keep::sha256_hex("abc"), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

/// A new token has the prefix, checks as its role, and the database keeps only its hash.
TEST_P(Tokens, CreateAndCheck) {
    auto secret = dc::keep::create_token(*db_, "Editor 1", Role::editor);
    ASSERT_TRUE(secret.ok()) << secret.error().message;
    EXPECT_TRUE(secret.value().starts_with("keep_"));
    EXPECT_EQ(secret.value().size(), 5U + 64U);
    auto info = dc::keep::check_token(*db_, secret.value());
    ASSERT_TRUE(info.ok()) << info.error().message;
    EXPECT_EQ(info.value().name, "Editor 1");
    EXPECT_EQ(info.value().role, Role::editor);
    EXPECT_FALSE(info.value().host.has_value());
    EXPECT_GT(info.value().last_used_ms, 0);
    EXPECT_EQ(dc::keep::check_token(*db_, "keep_wrong").error().code, ErrorCode::not_found);
    EXPECT_EQ(dc::keep::check_token(*db_, "").error().code, ErrorCode::not_found);
}

/// A host token needs a host and keeps it.
TEST_P(Tokens, HostToken) {
    EXPECT_EQ(dc::keep::create_token(*db_, "Engine", Role::host).error().code, ErrorCode::invalid_argument);
    auto secret = dc::keep::create_token(*db_, "Engine", Role::host, 7);
    ASSERT_TRUE(secret.ok()) << secret.error().message;
    auto info = dc::keep::check_token(*db_, secret.value());
    ASSERT_TRUE(info.ok());
    EXPECT_EQ(info.value().host, std::optional<dc::assets::HostId>(7));
}

/// A revoked token does not check, and the list shows it as revoked.
TEST_P(Tokens, Revoke) {
    auto secret = dc::keep::create_token(*db_, "Reader", Role::reader).value();
    const auto id = dc::keep::check_token(*db_, secret).value().id;
    ASSERT_TRUE(dc::keep::revoke_token(*db_, id).ok());
    EXPECT_EQ(dc::keep::check_token(*db_, secret).error().code, ErrorCode::not_found);
    EXPECT_EQ(dc::keep::revoke_token(*db_, id + 1000).error().code, ErrorCode::not_found);
    auto all = dc::keep::tokens(*db_);
    ASSERT_TRUE(all.ok());
    ASSERT_EQ(all.value().size(), 1U);
    EXPECT_TRUE(all.value()[0].revoked);
}

INSTANTIATE_TEST_SUITE_P(Backends, Tokens, dc::assets::test::all_backends(), dc::assets::test::backend_name);

}  // namespace
