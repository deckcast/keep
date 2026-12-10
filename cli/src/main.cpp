// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors

/// @file
/// keepctl: the command-line client of DeckCast Keep. See docs/keepctl.md.

#include <deckcast/base/about.hpp>
#include <deckcast/keep/api.hpp>

#include <drogon/HttpClient.h>
#include <trantor/net/EventLoopThread.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dc::keep {
/// Gives the About data of keepctl. dc_add_about in cli/CMakeLists.txt makes it at build time.
dc::AboutInfo about_info();
}  // namespace dc::keep

namespace {

using drogon::HttpClient;
using drogon::HttpRequest;
using nlohmann::json;

/// The usage text.
constexpr const char* usage =
    "Usage: keepctl [--server URL] [--token TOKEN] COMMAND [ARGUMENTS]\n"
    "       keepctl --version | --licenses\n"
    "\n"
    "The server and the token come from the options, or from KEEP_URL and KEEP_TOKEN.\n"
    "\n"
    "Commands:\n"
    "  status                         The API version and the host of the server.\n"
    "  assets [TEXT] [--after ID]     Assets whose title contains the text.\n"
    "  asset ID                       One asset with its files and replicas.\n"
    "  file ID                        One file with its replicas.\n"
    "  storages                       All storages.\n"
    "  storage ID                     One storage with its mounts.\n"
    "  hosts                          All hosts.\n"
    "  mounts HOST                    The mounts of a host.\n"
    "  resolve HOST FILE...           The path of each file on the host, or its sources.\n"
    "  changes [AFTER]                The asset changes after a change ID.\n"
    "  download FILE OUT [--range R]  Writes the content of a file, or a range such as 0-99.\n"
    "  check-mounts                   Checks the mounts of the server now (admin).\n";

/// Reads an environment variable, or gives an empty text.
std::string environment(const char* name) {
#if defined(_MSC_VER)
    char* buffer = nullptr;
    std::size_t size = 0;
    if (_dupenv_s(&buffer, &size, name) != 0 || buffer == nullptr) {
        return {};
    }
    std::string value(buffer);
    std::free(buffer);
    return value;
#else
    const char* value = std::getenv(name);  // NOLINT(concurrency-mt-unsafe): keepctl has one thread here.
    return value != nullptr ? std::string(value) : std::string();
#endif
}

/// Percent-encodes a query value.
std::string encode(std::string_view text) {
    static constexpr char hex[] = "0123456789ABCDEF";
    std::string out;
    for (const char ch : text) {
        const auto c = static_cast<unsigned char>(ch);
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
            c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 15]);
        }
    }
    return out;
}

/// Sends requests to one server with one token.
class Client {
public:
    /// Starts the event loop of the client.
    Client(const std::string& server, std::string token) : token_(std::move(token)) {
        loop_.run();
        client_ = HttpClient::newHttpClient(server, loop_.getLoop());
    }

    /// Sends a request and waits for the response. Gives no value when the server cannot be reached.
    drogon::HttpResponsePtr send(drogon::HttpMethod method, const std::string& path,
                                 const std::string& body = std::string(), const std::string& range = std::string()) {
        auto request = HttpRequest::newHttpRequest();
        request->setMethod(method);
        request->setPath(std::string(dc::keep::api_prefix) + path);
        if (!token_.empty()) {
            request->addHeader("Authorization", "Bearer " + token_);
        }
        if (!range.empty()) {
            request->addHeader("Range", "bytes=" + range);
        }
        if (!body.empty()) {
            request->setContentTypeCode(drogon::CT_APPLICATION_JSON);
            request->setBody(body);
        }
        auto [result, response] = client_->sendRequest(request, 60.0);
        if (result != drogon::ReqResult::Ok) {
            const std::string why(drogon::to_string_view(result));
            std::fprintf(stderr, "keepctl: the request failed: %s\n", why.c_str());
            return nullptr;
        }
        return response;
    }

private:
    std::string token_;
    trantor::EventLoopThread loop_;
    drogon::HttpClientPtr client_;
};

/// Prints a JSON response and gives the exit code: 0 for 2xx, 1 for other statuses.
int print(const drogon::HttpResponsePtr& response) {
    if (!response) {
        return 1;
    }
    const json body = json::parse(response->body(), nullptr, false);
    const std::string text = body.is_discarded() ? std::string(response->body()) : body.dump(2);
    const bool ok = response->statusCode() >= 200 && response->statusCode() < 300;
    std::fprintf(ok ? stdout : stderr, "%s\n", text.c_str());
    return ok ? 0 : 1;
}

/// Runs one command with its arguments.
int run(Client& client, const std::string& command, const std::vector<std::string>& args) {
    using drogon::Get;
    using drogon::Post;
    const auto arg = [&args](std::size_t i) { return i < args.size() ? args[i] : std::string(); };
    if (command == "status") {
        return print(client.send(Get, "/status"));
    }
    if (command == "assets") {
        std::string query = "?limit=100";
        for (std::size_t i = 0; i < args.size(); ++i) {
            if (args[i] == "--after" && i + 1 < args.size()) {
                query += "&after=" + encode(args[++i]);
            } else {
                query += "&q=" + encode(args[i]);
            }
        }
        return print(client.send(Get, "/assets" + query));
    }
    if ((command == "asset" || command == "file" || command == "storage") && args.size() == 1) {
        return print(client.send(Get, "/" + command + "s/" + encode(args[0])));
    }
    if (command == "storages" || command == "hosts") {
        return print(client.send(Get, "/" + command));
    }
    if (command == "mounts" && args.size() == 1) {
        return print(client.send(Get, "/hosts/" + encode(args[0]) + "/mounts"));
    }
    if (command == "resolve" && args.size() >= 2) {
        json body{{"host", std::stoll(args[0])}, {"files", json::array()}};
        for (std::size_t i = 1; i < args.size(); ++i) {
            body["files"].push_back(std::stoll(args[i]));
        }
        return print(client.send(Post, "/resolve", body.dump()));
    }
    if (command == "changes") {
        return print(client.send(Get, "/changes?after=" + encode(arg(0).empty() ? "0" : arg(0))));
    }
    if (command == "check-mounts") {
        return print(client.send(Post, "/check-mounts"));
    }
    if (command == "download" && (args.size() == 2 || (args.size() == 4 && args[2] == "--range"))) {
        auto response = client.send(Get, "/files/" + encode(args[0]) + "/content", {}, arg(3));
        if (!response || response->statusCode() >= 300) {
            return print(response);
        }
        std::ofstream out(args[1], std::ios::binary);
        out.write(response->body().data(), static_cast<std::streamsize>(response->body().size()));
        if (!out) {
            std::fprintf(stderr, "keepctl: cannot write %s\n", args[1].c_str());
            return 1;
        }
        std::printf("%zu bytes written to %s\n", response->body().size(), args[1].c_str());
        return 0;
    }
    std::fputs(usage, stderr);
    return 2;
}

}  // namespace

/// Reads the options and runs the command.
int main(int argc, char** argv) {
    std::string server = environment("KEEP_URL");
    std::string token = environment("KEEP_TOKEN");
    std::vector<std::string> rest;
    for (int i = 1; i < argc; ++i) {
        const std::string_view a = argv[i];
        if (a == "--server" && i + 1 < argc) {
            server = argv[++i];
        } else if (a == "--token" && i + 1 < argc) {
            token = argv[++i];
        } else if (a == "--help" || a == "-h") {
            std::fputs(usage, stdout);
            return 0;
        } else if (a == "--version") {
            std::fputs(dc::format_about(dc::keep::about_info()).c_str(), stdout);
            return 0;
        } else if (a == "--licenses" || a == "--licences") {
            std::fputs(dc::format_notices(dc::keep::about_info()).c_str(), stdout);
            return 0;
        } else {
            rest.emplace_back(a);
        }
    }
    if (rest.empty()) {
        std::fputs(usage, stderr);
        return 2;
    }
    if (server.empty()) {
        server = "http://localhost:8640";
    }
    try {
        Client client(server, token);
        const std::string command = rest.front();
        rest.erase(rest.begin());
        return run(client, command, rest);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "keepctl: %s\n", e.what());
        return 1;
    }
}
