// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors
#include <deckcast/keep/api.hpp>

#include <gtest/gtest.h>

namespace {

using dc::ErrorCode;
using dc::keep::ByteRange;
using dc::keep::parse_range;
using nlohmann::json;

/// Gives the range of a header for a file of 1000 bytes, or {0, 0} for no range.
ByteRange range_of(std::string_view header) {
    auto r = parse_range(header, 1000);
    EXPECT_TRUE(r.ok()) << header;
    return r.ok() && r.value() ? *r.value() : ByteRange{};
}

/// The three forms of one byte range, and the forms that are ignored.
TEST(Range, Forms) {
    EXPECT_EQ(range_of("bytes=0-99"), (ByteRange{0, 100}));
    EXPECT_EQ(range_of("bytes=900-"), (ByteRange{900, 100}));
    EXPECT_EQ(range_of("bytes=-10"), (ByteRange{990, 10}));
    EXPECT_EQ(range_of("bytes=-5000"), (ByteRange{0, 1000}));
    EXPECT_EQ(range_of("bytes=990-5000"), (ByteRange{990, 10}));
    EXPECT_EQ(range_of(""), ByteRange{});
    EXPECT_EQ(range_of("bytes=0-1,5-6"), ByteRange{});
    EXPECT_EQ(range_of("items=0-1"), ByteRange{});
    EXPECT_EQ(range_of("bytes=9-1"), ByteRange{});
    EXPECT_EQ(range_of("bytes=a-1"), ByteRange{});
}

/// A range that starts after the end gives conflict (status 416).
TEST(Range, Outside) {
    EXPECT_EQ(parse_range("bytes=1000-", 1000).error().code, ErrorCode::conflict);
    EXPECT_EQ(parse_range("bytes=-1", 0).error().code, ErrorCode::conflict);
}

/// Roles: admin permits all; a host token permits reads and host operations only.
TEST(Roles, Permits) {
    using dc::keep::Role;
    EXPECT_TRUE(dc::keep::permits(Role::admin, Role::editor));
    EXPECT_TRUE(dc::keep::permits(Role::admin, Role::host));
    EXPECT_TRUE(dc::keep::permits(Role::editor, Role::reader));
    EXPECT_FALSE(dc::keep::permits(Role::reader, Role::editor));
    EXPECT_TRUE(dc::keep::permits(Role::host, Role::reader));
    EXPECT_TRUE(dc::keep::permits(Role::host, Role::host));
    EXPECT_FALSE(dc::keep::permits(Role::host, Role::editor));
    EXPECT_FALSE(dc::keep::permits(Role::editor, Role::host));
    EXPECT_EQ(dc::keep::parse_role("editor").value(), Role::editor);
    EXPECT_FALSE(dc::keep::parse_role("root").ok());
}

/// Error codes map to HTTP statuses, and the body names the code.
TEST(Errors, Status) {
    EXPECT_EQ(dc::keep::http_status(ErrorCode::not_found), 404);
    EXPECT_EQ(dc::keep::http_status(ErrorCode::conflict), 409);
    EXPECT_EQ(dc::keep::http_status(ErrorCode::parse), 400);
    const json body = dc::keep::error_json(dc::Error{ErrorCode::not_found, "No."});
    EXPECT_EQ(body.at("code"), "not_found");
    EXPECT_EQ(body.at("message"), "No.");
}

/// A storage goes to JSON and back with the same fields.
TEST(Json, Storage) {
    dc::assets::Storage s;
    s.id = 3;
    s.uuid = "6f1c2d3e-4a5b-4c6d-8e9f-0a1b2c3d4e5f";
    s.name = "Cache";
    s.kind = dc::assets::StorageKind::local;
    s.purposes = dc::assets::purpose_cache | dc::assets::purpose_proxy;
    s.priority = 5;
    s.read_only = true;
    s.owner_host = 7;
    s.quota_bytes = 1000;
    const json j = dc::keep::to_json(s);
    EXPECT_EQ(j.at("purposes"), json({"cache", "proxy"}));
    auto back = dc::keep::storage_from_json(j);
    ASSERT_TRUE(back.ok()) << back.error().message;
    dc::assets::Storage expected = s;
    expected.id = 0;  // The id and uuid are not read: the server sets them.
    expected.uuid.clear();
    EXPECT_EQ(back.value(), expected);

    EXPECT_FALSE(dc::keep::storage_from_json(json{{"kind", "tape"}}).ok());
    EXPECT_FALSE(dc::keep::storage_from_json(json{{"purposes", {"cache", "x"}}}).ok());
    EXPECT_FALSE(dc::keep::storage_from_json(json{{"priority", "high"}}).ok());
    auto owner = dc::keep::storage_from_json(json{{"owner_host", nullptr}}, s);
    ASSERT_TRUE(owner.ok());
    EXPECT_FALSE(owner.value().owner_host);
}

/// A mount needs a root; enabled is optional.
TEST(Json, Mount) {
    auto m = dc::keep::mount_from_json(json{{"root", "/mnt/media"}, {"enabled", false}}, 1, 2);
    ASSERT_TRUE(m.ok());
    EXPECT_EQ(m.value().root, "/mnt/media");
    EXPECT_FALSE(m.value().enabled);
    EXPECT_FALSE(dc::keep::mount_from_json(json{{"enabled", true}}, 1, 2).ok());
}

/// The enum names read back.
TEST(Json, Enums) {
    EXPECT_EQ(dc::keep::parse_asset_kind("graphics").value(), dc::assets::AssetKind::graphics);
    EXPECT_EQ(dc::keep::parse_asset_state("deleted").value(), dc::assets::AssetState::deleted);
    EXPECT_FALSE(dc::keep::parse_asset_kind("song").ok());
}

}  // namespace
