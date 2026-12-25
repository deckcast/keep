// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors

/// @file
/// Tests of the routes: the roles, the headers of a download and the tus protocol.

#include <deckcast/keep/routes.hpp>
#include <deckcast/keep/uploads.hpp>
#include <deckcast/server/local_server.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <string>
#include <vector>

#include "keep_test_util.hpp"

namespace dc::keep {
namespace {

using server::HttpReply;

/// Gives the value of a header of a reply, or an empty text.
std::string header(const HttpReply& reply, std::string_view name) {
    const auto found = std::ranges::find(reply.headers, name, &std::pair<std::string, std::string>::first);
    return found != reply.headers.end() ? found->second : std::string();
}

/// The routes of a Keep host with uploads, and no network.
class Routes : public ::testing::Test {
protected:
    /// Starts the server and permits uploads to the library.
    void SetUp() override {
        keep_.permit_uploads();
        keep_.service_->attach(nullptr, &uploads_);
        ASSERT_TRUE(server_.start().ok());
    }

    /// Sends a request with the token of a role.
    HttpReply send(Role role, std::string method, std::string path, std::string_view body = {},
                   net::Fields headers = {}) {
        headers.emplace_back("authorization", "Bearer " + keep_.tokens_[static_cast<int>(role)]);
        return send(std::move(method), std::move(path), body, std::move(headers));
    }

    /// Sends a request with no token.
    HttpReply send(std::string method, std::string path, std::string_view body = {}, net::Fields headers = {}) {
        server::HttpRequest request;
        request.method = std::move(method);
        const auto query = path.find('?');
        request.path = std::string(api_prefix) + path.substr(0, query);
        request.query = query == std::string::npos ? "" : path.substr(query + 1);
        request.body = body;
        request.headers = std::move(headers);
        return server_.send(std::move(request));
    }

    test::KeepHost keep_;                                                                  ///< The Keep host.
    Uploads uploads_{*keep_.pool_, keep_.host_};                                           ///< The uploads.
    server::LocalServer server_{make_api(*keep_.service_, *keep_.pool_, {100, 1 << 20})};  ///< The server.
};

/// The routes are correct, and only the status and the tus discovery are open.
TEST_F(Routes, SignIn) {
    EXPECT_EQ(send("GET", "/status").status, 200);
    EXPECT_EQ(send("OPTIONS", "/uploads").status, 204);
    for (const char* path : {"/assets", "/files/1/content", "/uploads", "/jobs"}) {
        EXPECT_EQ(send("GET", path).status, 401) << path;
        EXPECT_EQ(send("GET", path, {}, {{"authorization", "Bearer keep_wrong"}}).status, 401) << path;
    }
}

/// Each role can use its own routes and gets the status 403 for the others.
TEST_F(Routes, Permissions) {
    struct Case {
        const char* method;
        std::string path;
        std::vector<Role> permitted;
    };
    const std::string mount = "/hosts/" + std::to_string(keep_.host_) + "/mounts/" + std::to_string(keep_.storage_);
    const std::vector<Role> all{Role::reader, Role::editor, Role::admin, Role::host};
    const std::vector<Case> cases{
        {"GET", "/assets", all},
        {"GET", "/assets/1", all},
        {"GET", "/files/1", all},
        {"GET", "/files/1/content", all},
        {"GET", "/storages", all},
        {"GET", "/storages/1", all},
        {"GET", "/hosts", all},
        {"GET", "/hosts/1/mounts", all},
        {"GET", "/changes", all},
        {"GET", "/jobs", all},
        {"GET", "/jobs/1", all},
        {"POST", "/resolve", all},
        {"POST", "/storages", {Role::admin}},
        {"PUT", "/storages/1", {Role::admin}},
        {"POST", "/storages/1/prepare", {Role::admin}},
        {"POST", "/check-mounts", {Role::admin}},
        {"POST", "/jobs", {Role::admin}},
        {"POST", "/jobs/1/cancel", {Role::admin}},
        {"PUT", mount, {Role::admin, Role::host}},
        {"GET", "/uploads", {Role::editor, Role::admin}},
        {"POST", "/uploads", {Role::editor, Role::admin}},
        {"GET", "/uploads/x", {Role::editor, Role::admin}},
        {"PATCH", "/uploads/x", {Role::editor, Role::admin}},
        {"DELETE", "/uploads/x", {Role::editor, Role::admin}},
    };
    for (const auto& c : cases) {
        for (const Role role : all) {
            const bool permitted = std::ranges::find(c.permitted, role) != c.permitted.end();
            EXPECT_EQ(send(role, c.method, c.path, "{}").status != 403, permitted)
                << c.method << " " << c.path << " " << to_string(role);
        }
    }
}

/// The handlers get the ID, the query and the body of the request.
TEST_F(Routes, Requests) {
    keep_.add_track("Blue Monday", "a/1.flac");
    keep_.add_track("Red Rain", "a/2.flac");
    const auto found = send(Role::reader, "GET", "/assets?q=blue%20mon");
    ASSERT_EQ(found.status, 200) << found.body;
    EXPECT_EQ(nlohmann::json::parse(found.body)["items"].size(), 1U);
    EXPECT_EQ(send(Role::reader, "GET", "/assets/9999").status, 404);
    EXPECT_EQ(send(Role::reader, "GET", "/assets/x").status, 400);
    EXPECT_EQ(send(Role::admin, "PUT", "/storages/" + std::to_string(keep_.storage_), R"({"priority": 5})").status,
              200);
}

/// A download has the headers of the file, and If-Range with an old tag gives the whole file.
TEST_F(Routes, Download) {
    assets::FileId file = 0;
    {
        auto lease = keep_.pool_->acquire();
        assets::test::write_file(keep_.root_, "s/song.flac", "0123456789");
        file = assets::test::add_file(*lease.value(), "Song");
        assets::Replica replica;
        replica.file = file;
        replica.storage = keep_.storage_;
        replica.rel_path = "s/song.flac";
        replica.state = assets::ReplicaState::present;
        replica.mtime = 784111777;
        ASSERT_TRUE(lease.value()->add_replica(replica).ok());
    }
    const std::string path = "/files/" + std::to_string(file) + "/content";
    const auto whole = send(Role::reader, "GET", path);
    ASSERT_EQ(whole.status, 200) << whole.body;
    ASSERT_TRUE(whole.file.has_value());
    EXPECT_EQ(whole.content_type, "audio/flac");
    EXPECT_EQ(header(whole, "Accept-Ranges"), "bytes");
    EXPECT_EQ(header(whole, "Last-Modified"), "Sun, 06 Nov 1994 08:49:37 GMT");
    const std::string tag = header(whole, "ETag");

    const auto part = send(Role::reader, "GET", path, {}, {{"range", "bytes=2-4"}, {"if-range", tag}});
    EXPECT_EQ(part.status, 206);
    ASSERT_TRUE(part.file.has_value());
    EXPECT_EQ(part.file->offset, 2U);
    EXPECT_EQ(part.file->length, 3U);
    EXPECT_EQ(header(part, "Content-Range"), "bytes 2-4/10");
    EXPECT_EQ(send(Role::reader, "GET", path, {}, {{"range", "bytes=2-4"}, {"if-range", "\"old\""}}).status, 200);

    const auto outside = send(Role::reader, "GET", path, {}, {{"range", "bytes=10-"}});
    EXPECT_EQ(outside.status, 416);
    EXPECT_EQ(header(outside, "Content-Range"), "bytes */10");
}

/// The tus protocol: the discovery, a first part with the POST, the offset, the last part and the end.
TEST_F(Routes, Uploads) {
    const auto discovery = send("OPTIONS", "/uploads");
    EXPECT_EQ(header(discovery, "Tus-Version"), "1.0.0");
    EXPECT_EQ(header(discovery, "Tus-Max-Size"), "100");

    const std::string part_type = "application/offset+octet-stream";
    const auto created = send(Role::editor, "POST", "/uploads", "abc",
                              {{"upload-length", "6"},
                               {"upload-metadata", "filename c29uZy5mbGFj"},
                               {"content-type", part_type},
                               {"tus-resumable", "1.0.0"}});
    ASSERT_EQ(created.status, 201) << created.body;
    EXPECT_EQ(header(created, "Upload-Offset"), "3");
    EXPECT_EQ(header(created, "Upload-Length"), "6");
    EXPECT_EQ(header(created, "Tus-Resumable"), "1.0.0");
    EXPECT_TRUE(header(created, "Upload-Expires").ends_with(" GMT"));
    const std::string location = header(created, "Location");
    ASSERT_TRUE(location.starts_with("/api/v1/uploads/"));
    const std::string path = location.substr(api_prefix.size());

    const auto head = send(Role::editor, "HEAD", path);
    EXPECT_EQ(head.status, 200);
    EXPECT_EQ(header(head, "Upload-Offset"), "3");
    EXPECT_EQ(header(head, "Cache-Control"), "no-store");
    EXPECT_TRUE(head.body.empty());

    const net::Fields at_3{{"upload-offset", "3"}, {"content-type", part_type}};
    EXPECT_EQ(send(Role::editor, "PATCH", path, "def", {{"upload-offset", "1"}, {"content-type", part_type}}).status,
              409);
    const auto patched = send(Role::editor, "PATCH", path, "def", at_3);
    EXPECT_EQ(patched.status, 204) << patched.body;
    EXPECT_EQ(header(patched, "Upload-Offset"), "6");
    EXPECT_EQ(send(Role::editor, "PATCH", path, "def", at_3).status, 404);  // The upload is done.
}

/// A different version of tus and a part that is too large are refused.
TEST_F(Routes, UploadLimits) {
    const auto old = send(Role::editor, "GET", "/uploads/x", {}, {{"tus-resumable", "0.2.2"}});
    EXPECT_EQ(old.status, 412);
    EXPECT_EQ(header(old, "Tus-Version"), "1.0.0");
    const std::string large((1 << 20) + 1, 'x');
    EXPECT_EQ(send(Role::editor, "PATCH", "/uploads/x", large).status, 413);
    EXPECT_EQ(send(Role::admin, "POST", "/storages", large).status, 413);
}

}  // namespace
}  // namespace dc::keep
