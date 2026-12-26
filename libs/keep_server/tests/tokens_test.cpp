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
            for (const char* table : {"keep_job", "keep_upload", "keep_token", "server_token", "dc_schema_version",
                                      "dc_module_version", "dc_change"}) {
                auto dropped = db_->execute(dc::db::test::drop_sql(GetParam(), table));
                ASSERT_TRUE(dropped.ok()) << table << ": " << dropped.error().message;
            }
        }
        auto installed = dc::keep::install_keep_schema(*db_);
        ASSERT_TRUE(installed.ok()) << installed.error().message;
    }

    std::unique_ptr<dc::db::Connection> db_;  ///< The connection.
};

/// A token of Keep has the prefix "keep_" and keeps its role.
TEST_P(Tokens, Create) {
    auto secret = dc::keep::create_token(*db_, "Editor 1", Role::editor);
    ASSERT_TRUE(secret.ok()) << secret.error().message;
    EXPECT_TRUE(secret.value().starts_with("keep_"));
    auto info = dc::keep::token_store().find(*db_, secret.value());
    ASSERT_TRUE(info.ok()) << info.error().message;
    EXPECT_EQ(info.value().name, "Editor 1");
    EXPECT_EQ(info.value().role, "editor");
    EXPECT_EQ(info.value().subject, 0);
}

/// A host token needs a host and keeps it.
TEST_P(Tokens, HostToken) {
    EXPECT_EQ(dc::keep::create_token(*db_, "Engine", Role::host).error().code, ErrorCode::invalid_argument);
    auto secret = dc::keep::create_token(*db_, "Engine", Role::host, 7);
    ASSERT_TRUE(secret.ok()) << secret.error().message;
    EXPECT_EQ(dc::keep::token_store().find(*db_, secret.value()).value().subject, 7);
}

/// The tokens of version 2 of the schema work after the update, and an upload stays with its token.
TEST_P(Tokens, OldTokens) {
    // Runs a statement and shows its error.
    const auto run = [this](std::string_view sql, std::initializer_list<dc::db::Value> values = {}) {
        auto ran = db_->run(sql, values);
        ASSERT_TRUE(ran.ok()) << sql << ": " << ran.error().message;
    };
    // Go back to version 2: the tables are the same, and the tokens are in keep_token.
    ASSERT_TRUE(dc::keep::create_token(*db_, "Other", Role::reader).ok());
    run("UPDATE dc_module_version SET version = 2 WHERE module = 'keep'");
    const char* insert_token =
        "INSERT INTO keep_token (name, token_hash, token_role, host_id, created_ms, revoked) VALUES (?, ?, ?, ?, 5, ?)";
    using dc::s64;
    run(insert_token, {"Old editor", dc::server::token_hash("keep_editor"), s64{2}, nullptr, s64{0}});
    run(insert_token, {"Old engine", dc::server::token_hash("keep_engine"), s64{4}, s64{7}, s64{0}});
    run(insert_token, {"Old admin", dc::server::token_hash("keep_admin"), s64{3}, nullptr, s64{1}});
    run("INSERT INTO keep_upload (uuid, storage_id, upload_length, upload_state, token_id, created_ms, updated_ms) "
        "SELECT 'u-1', 1, 10, 1, id, 1, 1 FROM keep_token WHERE name = 'Old engine'");

    auto installed = dc::keep::install_keep_schema(*db_);
    ASSERT_TRUE(installed.ok()) << installed.error().message;
    const auto store = dc::keep::token_store();
    auto editor = store.find(*db_, "keep_editor");
    ASSERT_TRUE(editor.ok()) << editor.error().message;
    EXPECT_EQ(editor.value().name, "Old editor");
    EXPECT_EQ(editor.value().role, "editor");
    EXPECT_EQ(editor.value().created_ms, 5);
    auto engine = store.find(*db_, "keep_engine");
    ASSERT_TRUE(engine.ok()) << engine.error().message;
    EXPECT_EQ(engine.value().role, "host");
    EXPECT_EQ(engine.value().subject, 7);
    EXPECT_EQ(store.find(*db_, "keep_admin").error().code, ErrorCode::not_found);
    EXPECT_EQ(store.list(*db_).value().size(), 4U);
    auto upload = db_->query("SELECT token_id FROM keep_upload WHERE uuid = 'u-1'");
    ASSERT_TRUE(upload.ok()) << upload.error().message;
    ASSERT_EQ(upload.value().rows.size(), 1U);
    EXPECT_EQ(std::get<s64>(upload.value().rows[0][0]), engine.value().id);
}

INSTANTIATE_TEST_SUITE_P(Backends, Tokens, dc::assets::test::all_backends(), dc::assets::test::backend_name);

}  // namespace
