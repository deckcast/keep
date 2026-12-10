// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors

/// @file
/// keepctl: the command-line client of DeckCast Keep. See docs/keepctl.md.

#include <deckcast/base/about.hpp>
#include <deckcast/keep/api.hpp>

#include <drogon/HttpClient.h>
#include <trantor/net/EventLoopThread.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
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
    "  check-mounts                   Checks the mounts of the server now (admin).\n"
    "  jobs [--state S] [--kind K] [--storage ID] [--before ID]\n"
    "                                 The jobs, newest first.\n"
    "  job ID                         One job with its progress and result.\n"
    "  scan STORAGE [--hash] [--register]\n"
    "                                 Adds a scan job for a storage (admin).\n"
    "  hash STORAGE [--all]           Adds a hash check job for a storage (admin).\n"
    "  cancel ID                      Cancels a job (admin).\n"
    "  uploads [--all]                Your uploads, or all uploads (admin).\n"
    "  upload FILE [--title T] [--kind K] [--asset ID] [--role R] [--name N]\n"
    "         [--storage ID] [--hash BLAKE3] [--chunk BYTES] [--resume UPLOAD]\n"
    "                                 Sends a file in parts. --resume continues an upload.\n"
    "  cancel-upload UPLOAD           Stops an upload and removes its part file.\n";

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

/// Encodes bytes as base64 with padding, as the Upload-Metadata header of tus needs.
std::string base64(std::string_view text) {
    static constexpr char table[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((text.size() + 2) / 3) * 4);
    std::size_t i = 0;
    for (; i + 3 <= text.size(); i += 3) {
        const auto n = (static_cast<std::uint32_t>(static_cast<unsigned char>(text[i])) << 16) |
                       (static_cast<std::uint32_t>(static_cast<unsigned char>(text[i + 1])) << 8) |
                       static_cast<std::uint32_t>(static_cast<unsigned char>(text[i + 2]));
        out.push_back(table[(n >> 18) & 63]);
        out.push_back(table[(n >> 12) & 63]);
        out.push_back(table[(n >> 6) & 63]);
        out.push_back(table[n & 63]);
    }
    const std::size_t rest = text.size() - i;
    if (rest > 0) {
        std::uint32_t n = static_cast<std::uint32_t>(static_cast<unsigned char>(text[i])) << 16;
        if (rest == 2) {
            n |= static_cast<std::uint32_t>(static_cast<unsigned char>(text[i + 1])) << 8;
        }
        out.push_back(table[(n >> 18) & 63]);
        out.push_back(table[(n >> 12) & 63]);
        out.push_back(rest == 2 ? table[(n >> 6) & 63] : '=');
        out.push_back('=');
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
        if (!range.empty()) {
            request->addHeader("Range", "bytes=" + range);
        }
        if (!body.empty()) {
            request->setContentTypeCode(drogon::CT_APPLICATION_JSON);
            request->setBody(body);
        }
        return send(request);
    }

    /// Adds the token to a prepared request, sends it and waits for the response.
    drogon::HttpResponsePtr send(const drogon::HttpRequestPtr& request) {
        if (!token_.empty() && request->getHeader("authorization").empty()) {
            request->addHeader("Authorization", "Bearer " + token_);
        }
        auto [result, response] = client_->sendRequest(request, 300.0);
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

/// The options of the upload command.
struct UploadOptions {
    std::string file;                                           ///< The local file.
    std::string resume;                                         ///< The upload to continue, or empty for a new upload.
    std::uint64_t chunk = 8U << 20;                             ///< The bytes in one PATCH request.
    std::vector<std::pair<std::string, std::string>> metadata;  ///< The tus metadata pairs.
};

/// Makes a tus request for the upload API.
drogon::HttpRequestPtr tus_request(drogon::HttpMethod method, const std::string& path) {
    auto request = HttpRequest::newHttpRequest();
    request->setMethod(method);
    request->setPath(std::string(dc::keep::api_prefix) + path);
    request->addHeader("Tus-Resumable", "1.0.0");
    return request;
}

/// Reads the options of the upload command. Gives no value when an option is not known.
std::optional<UploadOptions> parse_upload(const std::vector<std::string>& args) {
    if (args.empty()) {
        return std::nullopt;
    }
    UploadOptions o;
    o.file = args[0];
    o.metadata.emplace_back("filename", std::filesystem::path(o.file).filename().string());
    for (std::size_t i = 1; i + 1 < args.size(); i += 2) {
        const std::string& key = args[i];
        const std::string& value = args[i + 1];
        if (key == "--resume") {
            o.resume = value;
        } else if (key == "--chunk") {
            o.chunk = (std::max)(static_cast<std::uint64_t>(std::stoull(value)), std::uint64_t{1});
        } else if (key == "--title" || key == "--kind" || key == "--asset" || key == "--role" || key == "--name" ||
                   key == "--storage" || key == "--hash") {
            o.metadata.emplace_back(key.substr(2), value);
        } else {
            return std::nullopt;
        }
    }
    if (args.size() % 2 == 0) {
        return std::nullopt;
    }
    return o;
}

/// Sends a file with tus: makes the upload (or reads its offset), then sends the rest in parts.
int upload(Client& client, const UploadOptions& o) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(o.file, ec);
    if (ec) {
        std::fprintf(stderr, "keepctl: cannot read %s\n", o.file.c_str());
        return 1;
    }
    std::string id = o.resume;
    std::uint64_t offset = 0;
    if (id.empty()) {
        auto request = tus_request(drogon::Post, "/uploads");
        request->addHeader("Upload-Length", std::to_string(size));
        std::string metadata;
        for (const auto& [key, value] : o.metadata) {
            metadata += (metadata.empty() ? "" : ",") + key + " " + base64(value);
        }
        request->addHeader("Upload-Metadata", metadata);
        auto response = client.send(request);
        if (!response || response->statusCode() != drogon::k201Created) {
            return print(response);
        }
        const std::string location = response->getHeader("location");
        id = location.substr(location.rfind('/') + 1);
        std::fprintf(stderr, "keepctl: upload %s started\n", id.c_str());
    } else {
        auto response = client.send(tus_request(drogon::Head, "/uploads/" + encode(id)));
        if (!response || response->statusCode() >= 300) {
            std::fprintf(stderr, "keepctl: the upload %s cannot be continued\n", id.c_str());
            return 1;
        }
        offset = std::stoull(response->getHeader("upload-offset"));
    }
    std::ifstream in(o.file, std::ios::binary);
    std::string part;
    while (offset < size) {
        part.resize(static_cast<std::size_t>((std::min)(o.chunk, static_cast<std::uint64_t>(size - offset))));
        in.seekg(static_cast<std::streamoff>(offset));
        in.read(part.data(), static_cast<std::streamsize>(part.size()));
        if (!in) {
            std::fprintf(stderr, "keepctl: cannot read %s\n", o.file.c_str());
            return 1;
        }
        auto request = tus_request(drogon::Patch, "/uploads/" + encode(id));
        request->addHeader("Upload-Offset", std::to_string(offset));
        request->setContentTypeString("application/offset+octet-stream");
        request->setBody(part);
        auto response = client.send(request);
        if (!response || response->statusCode() != drogon::k204NoContent) {
            std::fprintf(stderr, "keepctl: the upload stopped at byte %llu; continue with --resume %s\n",
                         static_cast<unsigned long long>(offset), id.c_str());
            return response ? print(response) : 1;
        }
        offset = std::stoull(response->getHeader("upload-offset"));
        std::fprintf(stderr, "keepctl: %llu of %llu bytes\n", static_cast<unsigned long long>(offset),
                     static_cast<unsigned long long>(size));
    }
    return print(client.send(drogon::Get, "/uploads/" + encode(id)));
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
    if (command == "jobs") {
        std::string query = "?limit=100";
        for (std::size_t i = 0; i + 1 < args.size(); i += 2) {
            query += "&" + args[i].substr(args[i].rfind('-') + 1) + "=" + encode(args[i + 1]);
        }
        return print(client.send(Get, "/jobs" + query));
    }
    if (command == "job" && args.size() == 1) {
        return print(client.send(Get, "/jobs/" + encode(args[0])));
    }
    if ((command == "scan" || command == "hash") && !args.empty()) {
        json body{{"kind", command}, {"storage", std::stoll(args[0])}, {"options", json::object()}};
        for (std::size_t i = 1; i < args.size(); ++i) {
            body["options"][args[i].substr(args[i].rfind('-') + 1)] = true;
        }
        return print(client.send(Post, "/jobs", body.dump()));
    }
    if (command == "cancel" && args.size() == 1) {
        return print(client.send(Post, "/jobs/" + encode(args[0]) + "/cancel"));
    }
    if (command == "uploads") {
        return print(client.send(Get, std::string("/uploads") + (arg(0) == "--all" ? "?all=1" : "")));
    }
    if (command == "upload") {
        if (auto options = parse_upload(args)) {
            return upload(client, *options);
        }
    }
    if (command == "cancel-upload" && args.size() == 1) {
        auto response = client.send(tus_request(drogon::Delete, "/uploads/" + encode(args[0])));
        if (response && response->statusCode() == drogon::k204NoContent) {
            std::printf("The upload %s is cancelled.\n", args[0].c_str());
            return 0;
        }
        return print(response);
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
