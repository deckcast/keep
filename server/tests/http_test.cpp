// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors
#include "http.hpp"

#include <deckcast/base/types.hpp>

#include <drogon/HttpClient.h>
#include <drogon/drogon.h>
#include <gtest/gtest.h>
#include <trantor/net/EventLoopThread.h>

#include <filesystem>
#include <future>
#include <memory>
#include <string>
#include <thread>

#include "keep_test_util.hpp"

namespace {

using namespace dc;
using dc::keep::Role;
using dc::keep::test::KeepHost;

/// The routes of keepd on a free port, with a working folder that has files in it. Drogon can run
/// only one time in a process, so all the tests share one server.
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

        workers_ = std::make_unique<trantor::ConcurrentTaskQueue>(2, "test-workers");
        keep::server::register_routes(*host_->service_, *workers_, 1 << 20, 0);
        std::promise<void> started;
        auto& app = drogon::app();
        app.addListener("127.0.0.1", 0).setThreadNum(1).disableSigtermHandling();
        app.registerBeginningAdvice([&started] { started.set_value(); });
        server_ = std::thread([] { drogon::app().run(); });
        started.get_future().wait();

        client_loop_ = std::make_unique<trantor::EventLoopThread>();
        client_loop_->run();
        const auto port = app.getListeners().front().toPort();
        client_ =
            drogon::HttpClient::newHttpClient("http://127.0.0.1:" + std::to_string(port), client_loop_->getLoop());
    }

    /// Stops the server and goes back to the old working folder.
    static void TearDownTestSuite() {
        client_.reset();
        client_loop_.reset();
        drogon::app().quit();
        server_.join();
        workers_.reset();
        std::filesystem::current_path(old_folder_);
        work_.reset();
        host_.reset();
    }

    /// Sends a GET request, with the token of the reader when with_token is true. Gives no value when
    /// no response arrives.
    static drogon::HttpResponsePtr get(const std::string& path, bool with_token = false) {
        auto request = drogon::HttpRequest::newHttpRequest();
        request->setPath(path);
        request->setPathEncode(false);  // Send "%2e" as it is.
        if (with_token) {
            request->addHeader("Authorization", "Bearer " + host_->tokens_[static_cast<int>(Role::reader)]);
        }
        return client_->sendRequest(request, 10.0).second;
    }

    static inline std::unique_ptr<KeepHost> host_;                         ///< The Keep host.
    static inline std::unique_ptr<assets::test::TempFolder> work_;         ///< The working folder.
    static inline std::filesystem::path old_folder_;                       ///< The working folder before the tests.
    static inline std::unique_ptr<trantor::ConcurrentTaskQueue> workers_;  ///< The worker queue.
    static inline std::thread server_;                                     ///< The thread that runs Drogon.
    static inline std::unique_ptr<trantor::EventLoopThread> client_loop_;  ///< The loop of the client.
    static inline drogon::HttpClientPtr client_;                           ///< The client.
};

/// The API answers: the status without a token, and a query only with a token.
TEST_F(Http, ApiAnswers) {
    const auto status = get("/api/v1/status");
    ASSERT_TRUE(status);
    EXPECT_EQ(status->statusCode(), drogon::k200OK);
    const auto denied = get("/api/v1/assets");
    ASSERT_TRUE(denied);
    EXPECT_EQ(denied->statusCode(), drogon::k401Unauthorized);
    const auto assets = get("/api/v1/assets", true);
    ASSERT_TRUE(assets);
    EXPECT_EQ(assets->statusCode(), drogon::k200OK);
}

/// A path outside the API gives the same 404 for a file, a folder and a path that does not exist.
TEST_F(Http, WorkingFolderIsHidden) {
    const auto missing = get("/missing.txt");
    ASSERT_TRUE(missing);
    ASSERT_EQ(missing->statusCode(), drogon::k404NotFound);
    for (const char* path : {"/note.txt", "/", "/index.html", "/sub", "/sub/", "/data.json", "/api/v1", "/api/v1x",
                             "/../note.txt", "/api/v1/../../note.txt", "/api/v1/%2e%2e/%2e%2e/note.txt"}) {
        const auto response = get(path);
        ASSERT_TRUE(response) << path;
        EXPECT_EQ(response->statusCode(), drogon::k404NotFound) << path;
        EXPECT_EQ(response->body(), missing->body()) << path;
    }
}

/// A file below a folder with the name of the API does not go out.
TEST_F(Http, FilesBelowApiPathAreRefused) {
    for (const char* path : {"/api/v1/note.txt", "/api/v1/sub", "/api/v1/sub/", "/api/v1/sub/index.html"}) {
        const auto response = get(path);
        ASSERT_TRUE(response) << path;
        EXPECT_GE(static_cast<int>(response->statusCode()), 400) << path;
        EXPECT_EQ(response->body().find("private"), std::string_view::npos) << path;
    }
}

}  // namespace
