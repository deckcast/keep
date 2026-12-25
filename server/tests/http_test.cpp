// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors
#include <deckcast/base/types.hpp>
#include <deckcast/keep/routes.hpp>
#include <deckcast/net/http.hpp>

#include <gtest/gtest.h>

#include <filesystem>
#include <memory>
#include <string>

#include "keep_test_util.hpp"

namespace {

using namespace dc;
using dc::keep::Role;
using dc::keep::test::KeepHost;

/// The routes of keepd on a free port, with a working folder that has files in it. A process can have
/// only one web server, so all the tests share it.
class Http : public ::testing::Test {
protected:
    /// Makes the working folder with its files and starts the server.
    static void SetUpTestSuite() {
        host_ = std::make_unique<KeepHost>();
        work_ = std::make_unique<assets::test::TempFolder>();
        old_folder_ = std::filesystem::current_path();
        for (const char* file :
             {"note.txt", "index.html", "sub/index.html", "api/v1/note.txt", "api/v1/sub/index.html", "data.json"}) {
            assets::test::write_file(work_->path(), file, "private");
        }
        std::filesystem::current_path(work_->path());

        server::ServerOptions options;
        options.settings.workers = 2;
        options.settings.io_threads = 1;
        auto made = server::make_web_server(keep::make_api(*host_->service_, *host_->pool_), options);
        ASSERT_TRUE(made.ok()) << made.error().message;
        server_ = std::move(made).value();
        const auto started = server_->start();
        ASSERT_TRUE(started.ok()) << started.error().message;
        client_ = net::make_curl_client({});
    }

    /// Stops the server and goes back to the old working folder.
    static void TearDownTestSuite() {
        client_.reset();
        server_.reset();
        std::filesystem::current_path(old_folder_);
        work_.reset();
        host_.reset();
    }

    /// Makes a GET request, with the token of the reader when with_token is true.
    static net::HttpRequest get_request(const std::string& path, bool with_token = false) {
        net::HttpRequest request;
        request.url = "http://127.0.0.1:" + std::to_string(server_->port()) + path;
        if (with_token) {
            request.headers.emplace_back("Authorization", "Bearer " + host_->tokens_[static_cast<int>(Role::reader)]);
        }
        return request;
    }

    /// Sends a GET request. Gives the status 0 when no response arrives.
    static net::HttpResponse get(const std::string& path, bool with_token = false) {
        auto response = client_->send(get_request(path, with_token));
        EXPECT_TRUE(response.ok()) << path;
        return response ? std::move(response).value() : net::HttpResponse{};
    }

    static inline std::unique_ptr<KeepHost> host_;                  ///< The Keep host.
    static inline std::unique_ptr<assets::test::TempFolder> work_;  ///< The working folder.
    static inline std::filesystem::path old_folder_;                ///< The working folder before the tests.
    static inline std::unique_ptr<server::HttpServer> server_;      ///< The server.
    static inline std::unique_ptr<net::HttpClient> client_;         ///< The client.
};

/// The API answers: the status without a token, and a query only with a token.
TEST_F(Http, ApiAnswers) {
    EXPECT_EQ(get("/api/v1/status").status, 200);
    EXPECT_EQ(get("/api/v1/assets").status, 401);
    EXPECT_EQ(get("/api/v1/assets", true).status, 200);
}

/// A path outside the API gives the same 404 for a file, a folder and a path that does not exist.
TEST_F(Http, WorkingFolderIsHidden) {
    const auto missing = get("/missing.txt");
    ASSERT_EQ(missing.status, 404);
    // "%2f" keeps the ".." in the path. libcurl removes a plain "..".
    for (const char* path : {"/note.txt", "/", "/index.html", "/sub", "/sub/", "/data.json", "/api/v1", "/api/v1x",
                             "/api/v1/..%2f..%2fnote.txt", "/..%2fnote.txt"}) {
        const auto response = get(path);
        EXPECT_EQ(response.status, 404) << path;
        EXPECT_EQ(response.body, missing.body) << path;
    }
}

/// A file below a folder with the name of the API does not go out.
TEST_F(Http, FilesBelowApiPathAreRefused) {
    for (const char* path : {"/api/v1/note.txt", "/api/v1/sub", "/api/v1/sub/", "/api/v1/sub/index.html"}) {
        const auto response = get(path);
        EXPECT_GE(response.status, 400) << path;
        EXPECT_EQ(response.body.find("private"), std::string::npos) << path;
    }
}

/// A download sends the whole file or a range of it, with the headers of the file.
TEST_F(Http, Download) {
    const auto file = host_->add_track("Song", "s/song.flac", "0123456789");
    const std::string path = "/api/v1/files/" + std::to_string(file) + "/content";
    const auto whole = get(path, true);
    ASSERT_EQ(whole.status, 200) << whole.body;
    EXPECT_EQ(whole.body, "0123456789");
    EXPECT_EQ(whole.header("content-type"), "audio/flac");
    EXPECT_FALSE(whole.header("etag").empty());

    auto request = get_request(path, true);
    request.headers.emplace_back("Range", "bytes=2-4");
    const auto part = client_->send(request);
    ASSERT_TRUE(part.ok());
    EXPECT_EQ(part.value().status, 206);
    EXPECT_EQ(part.value().body, "234");
    EXPECT_EQ(part.value().header("content-range"), "bytes 2-4/10");
}

}  // namespace
