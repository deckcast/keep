// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors
#include <deckcast/keep/service.hpp>

#include <deckcast/base/types.hpp>

#include <gtest/gtest.h>

#include "keep_test_util.hpp"

using dc::s64;

namespace {

using dc::keep::Caller;
using dc::keep::Download;
using dc::keep::Params;
using dc::keep::Reply;
using dc::keep::Role;
using dc::keep::test::KeepHost;
using nlohmann::json;

/// Gives the reply of a download that failed, or a reply with status 0.
Reply reply_of(const std::variant<Download, Reply>& result) {
    return std::holds_alternative<Reply>(result) ? std::get<Reply>(result) : Reply{0, {}};
}

/// A missing, malformed or unknown token gives 401.
TEST(Service, Authenticate) {
    KeepHost keep;
    for (const char* header : {"", "Basic abc", "Bearer keep_unknown"}) {
        auto result = keep.service_->authenticate(header);
        ASSERT_TRUE(std::holds_alternative<Reply>(result)) << header;
        EXPECT_EQ(std::get<Reply>(result).status, 401);
        EXPECT_EQ(std::get<Reply>(result).body["code"], "unauthorized");
    }
    EXPECT_EQ(keep.caller(Role::editor).role, Role::editor);
}

/// The status names the host, without a token.
TEST(Service, Status) {
    KeepHost keep;
    const Reply reply = keep.service_->status();
    EXPECT_EQ(reply.status, 200);
    EXPECT_EQ(reply.body["host_uuid"], keep.host_uuid_);
}

/// The asset list finds by title, pages with "after" and refuses bad parameters.
TEST(Service, ListAssets) {
    KeepHost keep;
    keep.add_track("Blue Monday", "a/1.flac");
    keep.add_track("Blue Velvet", "a/2.flac");
    keep.add_track("Red Rain", "a/3.flac");
    const Caller reader = keep.caller(Role::reader);

    Reply all = keep.service_->list_assets(reader, Params{{"q", "blue"}});
    ASSERT_EQ(all.status, 200);
    EXPECT_EQ(all.body["items"].size(), 2U);
    EXPECT_TRUE(all.body["next_after"].is_null());

    Reply first = keep.service_->list_assets(reader, Params{{"limit", "2"}});
    ASSERT_EQ(first.body["items"].size(), 2U);
    ASSERT_FALSE(first.body["next_after"].is_null());
    Reply rest = keep.service_->list_assets(
        reader, Params{{"limit", "2"}, {"after", std::to_string(first.body["next_after"].get<s64>())}});
    ASSERT_EQ(rest.body["items"].size(), 1U);
    EXPECT_EQ(rest.body["items"][0]["title"], "Red Rain");

    EXPECT_EQ(keep.service_->list_assets(reader, Params{{"limit", "x"}}).status, 400);
    EXPECT_EQ(keep.service_->list_assets(reader, Params{{"kind", "hologram"}}).status, 400);
}

/// An asset comes with its files and their replicas.
TEST(Service, GetAssetAndFile) {
    KeepHost keep;
    const auto file = keep.add_track("Song", "s/song.flac");
    const Caller reader = keep.caller(Role::reader);
    Reply f = keep.service_->get_file(reader, file);
    ASSERT_EQ(f.status, 200);
    ASSERT_EQ(f.body["replicas"].size(), 1U);
    EXPECT_EQ(f.body["replicas"][0]["rel_path"], "s/song.flac");
    Reply a = keep.service_->get_asset(reader, f.body["asset"].get<s64>());
    ASSERT_EQ(a.status, 200);
    EXPECT_EQ(a.body["files"].size(), 1U);
    EXPECT_EQ(keep.service_->get_asset(reader, 9999).status, 404);
    EXPECT_EQ(keep.service_->get_file(reader, 9999).status, 404);
}

/// Storage changes need the admin role, and the list counts replicas.
TEST(Service, Storages) {
    KeepHost keep;
    keep.add_track("Song", "s/song.flac");
    const json body{{"name", "Archive"}, {"kind", "network"}, {"purposes", json::array({"archive"})}};
    EXPECT_EQ(keep.service_->add_storage(keep.caller(Role::editor), body.dump()).status, 403);
    Reply added = keep.service_->add_storage(keep.caller(Role::admin), body.dump());
    ASSERT_EQ(added.status, 201) << added.body.dump();
    const auto id = added.body["id"].get<s64>();

    Reply changed = keep.service_->update_storage(keep.caller(Role::admin), id, R"({"priority": 5})");
    ASSERT_EQ(changed.status, 200) << changed.body.dump();
    EXPECT_EQ(changed.body["priority"], 5);
    EXPECT_EQ(changed.body["name"], "Archive");
    EXPECT_EQ(keep.service_->update_storage(keep.caller(Role::admin), id, "not json").status, 400);

    Reply list = keep.service_->list_storages(keep.caller(Role::reader));
    ASSERT_EQ(list.status, 200);
    ASSERT_EQ(list.body["items"].size(), 2U);
    for (const auto& item : list.body["items"]) {
        EXPECT_EQ(item["replica_count"], item["id"] == keep.storage_ ? 1 : 0) << item.dump();
    }

    Reply one = keep.service_->get_storage(keep.caller(Role::reader), keep.storage_);
    ASSERT_EQ(one.status, 200);
    EXPECT_EQ(one.body["mounts"].size(), 1U);
}

/// A host token sets the mounts of its own host only.
TEST(Service, SetMount) {
    KeepHost keep;
    std::string secret;
    dc::assets::HostId engine = 0;
    {
        auto lease = keep.pool_->acquire().value();
        engine = dc::assets::test::add_host(*lease, "engine");
        secret = dc::keep::create_token(lease->connection(), "engine", Role::host, engine).value();
    }
    const Caller host = std::get<Caller>(keep.service_->authenticate("Bearer " + secret));
    const std::string body = json{{"root", "/mnt/library"}}.dump();
    Reply own = keep.service_->set_mount(host, engine, keep.storage_, body);
    EXPECT_EQ(own.status, 200) << own.body.dump();
    EXPECT_EQ(keep.service_->set_mount(host, keep.host_, keep.storage_, body).status, 403);
    EXPECT_EQ(keep.service_->set_mount(keep.caller(Role::editor), engine, keep.storage_, body).status, 403);
    Reply mounts = keep.service_->host_mounts(keep.caller(Role::reader), engine);
    ASSERT_EQ(mounts.status, 200);
    EXPECT_EQ(mounts.body["items"].size(), 1U);
}

/// Resolve gives a path on the Keep host, and the sources for a host without a mount.
TEST(Service, Resolve) {
    KeepHost keep;
    const auto file = keep.add_track("Song", "s/song.flac");
    dc::assets::HostId engine = 0;
    {
        auto lease = keep.pool_->acquire().value();
        engine = dc::assets::test::add_host(*lease, "engine");
    }
    const Caller reader = keep.caller(Role::reader);
    Reply here = keep.service_->resolve(reader, json{{"host", keep.host_}, {"files", {file}}}.dump());
    ASSERT_EQ(here.status, 200) << here.body.dump();
    EXPECT_TRUE(here.body["items"][0]["path"].is_string());

    Reply there = keep.service_->resolve(reader, json{{"host", engine}, {"files", {file}}}.dump());
    ASSERT_EQ(there.status, 200) << there.body.dump();
    EXPECT_TRUE(there.body["items"][0]["path"].is_null());
    ASSERT_EQ(there.body["items"][0]["sources"].size(), 1U);
    EXPECT_EQ(there.body["items"][0]["sources"][0]["storage"], keep.storage_);

    EXPECT_EQ(keep.service_->resolve(reader, R"({"host": 1})").status, 400);
    EXPECT_EQ(keep.service_->resolve(reader, R"({"host": 1, "files": ["a"]})").status, 400);
    json many{{"host", keep.host_}, {"files", json::array()}};
    for (int i = 0; i < 1001; ++i) {
        many["files"].push_back(i);
    }
    EXPECT_EQ(keep.service_->resolve(reader, many.dump()).status, 400);
}

/// The change log gives the asset changes after a position.
TEST(Service, Changes) {
    KeepHost keep;
    const Caller reader = keep.caller(Role::reader);
    Reply before = keep.service_->changes(reader, {});
    ASSERT_EQ(before.status, 200) << before.body.dump();
    const auto last = before.body["last"].get<s64>();
    keep.add_track("Song", "s/song.flac");
    Reply after = keep.service_->changes(reader, Params{{"after", std::to_string(last)}});
    ASSERT_EQ(after.status, 200);
    ASSERT_FALSE(after.body["items"].empty());
    for (const auto& item : after.body["items"]) {
        EXPECT_GT(item["id"].get<s64>(), last);
    }
}

/// A download plans the whole file or a range; a range outside the file gives 416.
TEST(Service, Download) {
    KeepHost keep;
    const auto file = keep.add_track("Song", "s/song.flac", "0123456789");
    const Caller reader = keep.caller(Role::reader);

    auto whole = keep.service_->download(reader, file, "");
    ASSERT_TRUE(std::holds_alternative<Download>(whole)) << reply_of(whole).body.dump();
    EXPECT_EQ(std::get<Download>(whole).size, 10U);
    EXPECT_EQ(std::get<Download>(whole).length, 10U);
    EXPECT_FALSE(std::get<Download>(whole).partial);
    EXPECT_EQ(std::get<Download>(whole).media_type, "audio/flac");

    auto part = keep.service_->download(reader, file, "bytes=2-4");
    ASSERT_TRUE(std::holds_alternative<Download>(part));
    EXPECT_EQ(std::get<Download>(part).offset, 2U);
    EXPECT_EQ(std::get<Download>(part).length, 3U);
    EXPECT_TRUE(std::get<Download>(part).partial);

    EXPECT_EQ(reply_of(keep.service_->download(reader, file, "bytes=10-")).status, 416);
    EXPECT_EQ(reply_of(keep.service_->download(reader, 9999, "")).status, 404);

    std::filesystem::remove(keep.root_ / "s" / "song.flac");
    EXPECT_NE(reply_of(keep.service_->download(reader, file, "")).status, 0);
}

/// The mount check finds the marker of the library, and a missing root.
TEST(Service, CheckMounts) {
    KeepHost keep;
    Reply ok = keep.service_->check_mounts();
    ASSERT_EQ(ok.status, 200) << ok.body.dump();
    ASSERT_EQ(ok.body["items"].size(), 1U);
    EXPECT_EQ(ok.body["items"][0]["state"], "online");
    std::filesystem::remove_all(keep.root_);
    Reply gone = keep.service_->check_mounts();
    EXPECT_NE(gone.body["items"][0]["state"], "online");
}

}  // namespace
