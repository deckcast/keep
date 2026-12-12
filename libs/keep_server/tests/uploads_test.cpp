// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors

/// @file
/// Tests of the resumable uploads and their handlers.

#include <deckcast/assets/hash.hpp>
#include <deckcast/base/types.hpp>
#include <deckcast/keep/uploads.hpp>

#include <gtest/gtest.h>

#include <cstddef>
#include <span>
#include <string>

#include "keep_test_util.hpp"

namespace dc::keep {
namespace {

using test::KeepHost;

/// Gives the bytes of a text.
std::span<const std::byte> bytes(const std::string& text) {
    return {reinterpret_cast<const std::byte*>(text.data()), text.size()};
}

/// Makes the library storage of the test host an ingest storage.
void make_ingest(KeepHost& keep) {
    auto lease = keep.pool_->acquire();
    auto& store = *lease.value();
    auto storage = store.find_storage(keep.storage_).value().value();
    storage.purposes |= assets::purpose_ingest;
    ASSERT_TRUE(store.update_storage(storage).ok());
    keep.pool_->mounts_changed();
}

/// Gives the base64 text of "song.flac".
constexpr const char* song_b64 = "c29uZy5mbGFj";

/// The metadata header is read: base64 values, known keys and a required file name.
TEST(UploadMetadata, Parse) {
    auto m = parse_upload_metadata(std::string("filename ") + song_b64 + ",title VGl0bGU=,kind YXVkaW8=");
    ASSERT_TRUE(m.ok()) << m.error().message;
    EXPECT_EQ(m.value().filename, "song.flac");
    EXPECT_EQ(m.value().title, "Title");
    EXPECT_EQ(m.value().kind, assets::AssetKind::audio);
    EXPECT_FALSE(parse_upload_metadata("title VGl0bGU=").ok());
    EXPECT_FALSE(parse_upload_metadata("filename !!!").ok());
    EXPECT_FALSE(parse_upload_metadata("filename Li4vZXRj").ok());  // "../etc"
    EXPECT_FALSE(parse_upload_metadata(std::string("filename ") + song_b64 + ",hash eA==").ok());
}

/// Two parts make the file. The upload adds an asset, a file and a verified replica.
TEST(Uploads, TwoPartsMakeAnAsset) {
    KeepHost keep;
    make_ingest(keep);
    Uploads uploads(*keep.pool_, keep.host_);
    const std::string content = "0123456789abcdef";
    UploadMetadata m;
    m.filename = "song.flac";
    m.title = "Song";
    auto u = uploads.create(1, content.size(), m);
    ASSERT_TRUE(u.ok()) << u.error().message;
    EXPECT_EQ(u.value().state, UploadState::open);
    const auto id = u.value().uuid;

    EXPECT_EQ(uploads.append(id, 1, false, 4, bytes(content.substr(0, 4))).error().code, ErrorCode::conflict);
    EXPECT_EQ(uploads.find(id, 2).error().code, ErrorCode::not_found);
    auto first = uploads.append(id, 1, false, 0, bytes(content.substr(0, 10)));
    ASSERT_TRUE(first.ok()) << first.error().message;
    EXPECT_EQ(first.value().offset, 10U);
    auto last = uploads.append(id, 1, false, 10, bytes(content.substr(10)));
    ASSERT_TRUE(last.ok()) << last.error().message;
    EXPECT_EQ(last.value().state, UploadState::done) << last.value().message;
    ASSERT_TRUE(last.value().asset && last.value().file);

    auto lease = keep.pool_->acquire();
    auto& store = *lease.value();
    auto asset = store.find_asset(*last.value().asset).value();
    ASSERT_TRUE(asset.has_value());
    EXPECT_EQ(asset->title, "Song");
    auto file = store.find_file(*last.value().file).value();
    ASSERT_TRUE(file.has_value());
    EXPECT_EQ(file->size, static_cast<s64>(content.size()));
    auto replicas = store.replicas(file->id).value();
    ASSERT_EQ(replicas.size(), 1U);
    EXPECT_EQ(replicas[0].state, assets::ReplicaState::present);
    EXPECT_TRUE(std::filesystem::exists(keep.root_ / replicas[0].rel_path));
    EXPECT_EQ(file->content_hash, assets::hash_file(keep.root_ / replicas[0].rel_path).value());
    EXPECT_FALSE(std::filesystem::exists(keep.root_ / ".deckcast-uploads" / (id + ".part")));
}

/// A wrong client hash fails the upload, and the file does not stay in the library.
TEST(Uploads, WrongHashFails) {
    KeepHost keep;
    make_ingest(keep);
    Uploads uploads(*keep.pool_, keep.host_);
    UploadMetadata m;
    m.filename = "song.flac";
    m.hash = "blake3:" + std::string(64, '0');
    auto u = uploads.create(1, 3, m).value();
    auto done = uploads.append(u.uuid, 1, false, 0, bytes("abc"));
    ASSERT_TRUE(done.ok()) << done.error().message;
    EXPECT_EQ(done.value().state, UploadState::failed);
    EXPECT_FALSE(done.value().asset.has_value());
    auto lease = keep.pool_->acquire();
    EXPECT_EQ(lease.value()->asset_count().value(), 0);
}

/// terminate() and expire() end open uploads and remove their part files.
TEST(Uploads, TerminateAndExpire) {
    KeepHost keep;
    make_ingest(keep);
    UploadSettings settings;
    settings.expire_ms = 1000;
    Uploads uploads(*keep.pool_, keep.host_, settings);
    UploadMetadata m;
    m.filename = "a.flac";
    auto a = uploads.create(1, 10, m).value();
    auto b = uploads.create(1, 10, m).value();
    const auto part = keep.root_ / ".deckcast-uploads" / (a.uuid + ".part");
    EXPECT_TRUE(std::filesystem::exists(part));
    ASSERT_TRUE(uploads.terminate(a.uuid, 1, false).ok());
    EXPECT_FALSE(std::filesystem::exists(part));
    EXPECT_EQ(uploads.find(a.uuid, 1).value().state, UploadState::expired);
    EXPECT_EQ(uploads.expire(b.updated_ms + 500).value(), 0);
    EXPECT_EQ(uploads.expire(b.updated_ms + 5000).value(), 1);
    EXPECT_EQ(uploads.find(b.uuid, 1).value().state, UploadState::expired);
    EXPECT_EQ(uploads.list(1, false).value().size(), 2U);
    EXPECT_EQ(uploads.list(2, false).value().size(), 0U);
    EXPECT_EQ(uploads.list(2, true).value().size(), 2U);
}

/// The upload handlers check the role, the length, the content type and the offset.
TEST(UploadService, Handlers) {
    KeepHost keep;
    make_ingest(keep);
    UploadSettings settings;
    settings.max_size = 100;
    Uploads uploads(*keep.pool_, keep.host_, settings);
    keep.service_->attach(nullptr, &uploads);
    const std::string meta = std::string("filename ") + song_b64;
    EXPECT_EQ(keep.service_->create_upload(keep.caller(Role::reader), "3", meta).status, 403);
    EXPECT_EQ(keep.service_->create_upload(keep.caller(Role::editor), "", meta).status, 400);
    EXPECT_EQ(keep.service_->create_upload(keep.caller(Role::editor), "101", meta).status, 413);
    auto created = keep.service_->create_upload(keep.caller(Role::editor), "3", meta);
    ASSERT_EQ(created.status, 201) << created.body.dump();
    const auto id = created.body["id"].get<std::string>();
    const auto editor = keep.caller(Role::editor);
    EXPECT_EQ(keep.service_->patch_upload(editor, id, "0", "text/plain", bytes("abc")).status, 415);
    EXPECT_EQ(keep.service_->patch_upload(editor, id, "1", "application/offset+octet-stream", bytes("abc")).status,
              409);
    auto patched = keep.service_->patch_upload(editor, id, "0", "application/offset+octet-stream", bytes("abc"));
    ASSERT_EQ(patched.status, 204) << patched.body.dump();
    auto got = keep.service_->get_upload(editor, id);
    EXPECT_EQ(got.body["state"], "done");
    EXPECT_EQ(got.body["offset"], 3);
    EXPECT_EQ(keep.service_->list_uploads(editor, {}).body["items"].size(), 1U);
}

/// Without attached uploads, the handlers give 501.
TEST(UploadService, NotAttached) {
    KeepHost keep;
    EXPECT_EQ(keep.service_->create_upload(keep.caller(Role::editor), "3", "filename YQ==").status, 501);
}

}  // namespace
}  // namespace dc::keep
