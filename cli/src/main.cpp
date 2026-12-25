// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors

/// @file
/// keepctl: the command-line client of DeckCast Keep. See docs/keepctl.md.

#include <deckcast/base/about.hpp>
#include <deckcast/base/crypto.hpp>
#include <deckcast/base/path.hpp>
#include <deckcast/base/types.hpp>
#include <deckcast/client/server_link.hpp>
#include <deckcast/keep/api.hpp>
#include <deckcast/net/http.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using dc::u64;
using dc::u8;
using dc::usize;

namespace dc::keep {
/// Gives the About data of keepctl. dc_add_about in cli/CMakeLists.txt makes it at build time.
dc::AboutInfo about_info();
}  // namespace dc::keep

namespace {

using dc::client::ApiRequest;
using dc::net::url_encode;
using nlohmann::json;

/// The response of the server. No value: no response arrived.
using Response = std::optional<dc::net::HttpResponse>;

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
    usize size = 0;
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

/// Encodes text as base64, as the Upload-Metadata header of tus needs.
std::string base64(std::string_view text) {
    return dc::to_base64(std::span(reinterpret_cast<const u8*>(text.data()), text.size()));
}

/// Prints why a request got no response.
void print_failure(const dc::Error& error) {
    std::fprintf(stderr, "keepctl: the request failed: %s\n", error.message.c_str());
}

/// Sends requests to one server with one token.
class Client {
public:
    /// Makes the link to the server.
    Client(const std::string& server, std::string token)
        : link_({true, server, std::move(token)}, dc::net::make_curl_client(options()),
                std::string(dc::keep::api_prefix)) {}

    /// Sends a request with an optional JSON body and waits for the response.
    Response send(std::string method, const std::string& path, std::string body = {}) {
        ApiRequest request;
        request.method = std::move(method);
        request.path = path;
        if (!body.empty()) {
            request.headers.emplace_back("Content-Type", "application/json");
            request.body = std::move(body);
        }
        return send(std::move(request));
    }

    /// Sends a prepared request and waits for the response.
    Response send(ApiRequest request) {
        request.timeout = timeout;
        auto response = link_.exchange(request);
        if (!response) {
            print_failure(response.error());
            return std::nullopt;
        }
        return std::move(response).value();
    }

    /// Writes the body of a GET request to a file. Gives the size of the file.
    std::optional<u64> download(const std::string& path, const std::filesystem::path& file) {
        ApiRequest request;
        request.path = path;
        request.timeout = timeout;
        // A part file can be from a different file of Keep, so do not continue it.
        dc::net::DownloadOptions from_start;
        from_start.resume = false;
        const auto result = link_.download(request, file, from_start);
        if (!result) {
            print_failure(result.error());
            return std::nullopt;
        }
        return result.value().bytes;
    }

private:
    /// The longest time for one request, or for a download with no data.
    static constexpr std::chrono::seconds timeout{300};

    /// Gives the options of the HTTP client. A range of a file can be large.
    static dc::net::CurlClientOptions options() {
        dc::net::CurlClientOptions o;
        o.user_agent = "keepctl/" + dc::keep::about_info().version;
        o.max_body = (std::numeric_limits<usize>::max)() / 2;
        return o;
    }

    dc::client::ServerLink link_;
};

/// Prints a JSON response and gives the exit code: 0 for 2xx, 1 for other statuses.
int print(const Response& response) {
    if (!response) {
        return 1;
    }
    const json body = json::parse(response->body, nullptr, false);
    const std::string text = body.is_discarded() ? response->body : body.dump(2);
    const bool ok = response->status >= 200 && response->status < 300;
    std::fprintf(ok ? stdout : stderr, "%s\n", text.c_str());
    return ok ? 0 : 1;
}

/// The options of the upload command.
struct UploadOptions {
    std::string file;                                           ///< The local file.
    std::string resume;                                         ///< The upload to continue, or empty for a new upload.
    u64 chunk = 8U << 20;                                       ///< The bytes in one PATCH request.
    std::vector<std::pair<std::string, std::string>> metadata;  ///< The tus metadata pairs.
};

/// Makes a tus request for the upload API.
ApiRequest tus_request(std::string method, std::string path) {
    ApiRequest request;
    request.method = std::move(method);
    request.path = std::move(path);
    request.headers.emplace_back("Tus-Resumable", "1.0.0");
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
    for (usize i = 1; i + 1 < args.size(); i += 2) {
        const std::string& key = args[i];
        const std::string& value = args[i + 1];
        if (key == "--resume") {
            o.resume = value;
        } else if (key == "--chunk") {
            o.chunk = (std::max)(static_cast<u64>(std::stoull(value)), u64{1});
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
    u64 offset = 0;
    if (id.empty()) {
        auto request = tus_request("POST", "/uploads");
        request.headers.emplace_back("Upload-Length", std::to_string(size));
        std::string metadata;
        for (const auto& [key, value] : o.metadata) {
            metadata += (metadata.empty() ? "" : ",") + key + " " + base64(value);
        }
        request.headers.emplace_back("Upload-Metadata", metadata);
        auto response = client.send(std::move(request));
        if (!response || response->status != 201) {
            return print(response);
        }
        const std::string location = response->header("location");
        id = location.substr(location.rfind('/') + 1);
        std::fprintf(stderr, "keepctl: upload %s started\n", id.c_str());
    } else {
        auto response = client.send(tus_request("HEAD", "/uploads/" + url_encode(id)));
        if (!response || response->status >= 300) {
            std::fprintf(stderr, "keepctl: the upload %s cannot be continued\n", id.c_str());
            return 1;
        }
        offset = std::stoull(response->header("upload-offset"));
    }
    std::ifstream in(o.file, std::ios::binary);
    std::string part;
    while (offset < size) {
        part.resize(static_cast<usize>((std::min)(o.chunk, static_cast<u64>(size - offset))));
        in.seekg(static_cast<std::streamoff>(offset));
        in.read(part.data(), static_cast<std::streamsize>(part.size()));
        if (!in) {
            std::fprintf(stderr, "keepctl: cannot read %s\n", o.file.c_str());
            return 1;
        }
        auto request = tus_request("PATCH", "/uploads/" + url_encode(id));
        request.headers.emplace_back("Upload-Offset", std::to_string(offset));
        request.headers.emplace_back("Content-Type", "application/offset+octet-stream");
        request.body = part;
        auto response = client.send(std::move(request));
        if (!response || response->status != 204) {
            std::fprintf(stderr, "keepctl: the upload stopped at byte %llu; continue with --resume %s\n",
                         static_cast<unsigned long long>(offset), id.c_str());
            return response ? print(response) : 1;
        }
        offset = std::stoull(response->header("upload-offset"));
        std::fprintf(stderr, "keepctl: %llu of %llu bytes\n", static_cast<unsigned long long>(offset),
                     static_cast<unsigned long long>(size));
    }
    return print(client.send("GET", "/uploads/" + url_encode(id)));
}

/// Runs one command with its arguments.
int run(Client& client, const std::string& command, const std::vector<std::string>& args) {
    const auto arg = [&args](usize i) { return i < args.size() ? args[i] : std::string(); };
    if (command == "status") {
        return print(client.send("GET", "/status"));
    }
    if (command == "assets") {
        std::string query = "?limit=100";
        for (usize i = 0; i < args.size(); ++i) {
            if (args[i] == "--after" && i + 1 < args.size()) {
                query += "&after=" + url_encode(args[++i]);
            } else {
                query += "&q=" + url_encode(args[i]);
            }
        }
        return print(client.send("GET", "/assets" + query));
    }
    if ((command == "asset" || command == "file" || command == "storage") && args.size() == 1) {
        return print(client.send("GET", "/" + command + "s/" + url_encode(args[0])));
    }
    if (command == "storages" || command == "hosts") {
        return print(client.send("GET", "/" + command));
    }
    if (command == "mounts" && args.size() == 1) {
        return print(client.send("GET", "/hosts/" + url_encode(args[0]) + "/mounts"));
    }
    if (command == "resolve" && args.size() >= 2) {
        json body{{"host", std::stoll(args[0])}, {"files", json::array()}};
        for (usize i = 1; i < args.size(); ++i) {
            body["files"].push_back(std::stoll(args[i]));
        }
        return print(client.send("POST", "/resolve", body.dump()));
    }
    if (command == "changes") {
        return print(client.send("GET", "/changes?after=" + url_encode(arg(0).empty() ? "0" : arg(0))));
    }
    if (command == "check-mounts") {
        return print(client.send("POST", "/check-mounts"));
    }
    if (command == "jobs") {
        std::string query = "?limit=100";
        for (usize i = 0; i + 1 < args.size(); i += 2) {
            query += "&" + args[i].substr(args[i].rfind('-') + 1) + "=" + url_encode(args[i + 1]);
        }
        return print(client.send("GET", "/jobs" + query));
    }
    if (command == "job" && args.size() == 1) {
        return print(client.send("GET", "/jobs/" + url_encode(args[0])));
    }
    if ((command == "scan" || command == "hash") && !args.empty()) {
        json body{{"kind", command}, {"storage", std::stoll(args[0])}, {"options", json::object()}};
        for (usize i = 1; i < args.size(); ++i) {
            body["options"][args[i].substr(args[i].rfind('-') + 1)] = true;
        }
        return print(client.send("POST", "/jobs", body.dump()));
    }
    if (command == "cancel" && args.size() == 1) {
        return print(client.send("POST", "/jobs/" + url_encode(args[0]) + "/cancel"));
    }
    if (command == "uploads") {
        return print(client.send("GET", std::string("/uploads") + (arg(0) == "--all" ? "?all=1" : "")));
    }
    if (command == "upload") {
        if (auto options = parse_upload(args)) {
            return upload(client, *options);
        }
    }
    if (command == "cancel-upload" && args.size() == 1) {
        auto response = client.send(tus_request("DELETE", "/uploads/" + url_encode(args[0])));
        if (response && response->status == 204) {
            std::printf("The upload %s is cancelled.\n", args[0].c_str());
            return 0;
        }
        return print(response);
    }
    if (command == "download" && (args.size() == 2 || (args.size() == 4 && args[2] == "--range"))) {
        const std::string path = "/files/" + url_encode(args[0]) + "/content";
        const auto file = dc::path_from_utf8(args[1]);
        std::optional<u64> written;
        if (args.size() == 2) {
            written = client.download(path, file);
            if (!written) {
                return 1;
            }
        } else {
            ApiRequest request;
            request.path = path;
            request.headers.emplace_back("Range", "bytes=" + args[3]);
            const auto response = client.send(std::move(request));
            if (!response || response->status >= 300) {
                return print(response);
            }
            std::ofstream out(file, std::ios::binary);
            out.write(response->body.data(), static_cast<std::streamsize>(response->body.size()));
            if (!out) {
                std::fprintf(stderr, "keepctl: cannot write %s\n", args[1].c_str());
                return 1;
            }
            written = response->body.size();
        }
        std::printf("%llu bytes written to %s\n", static_cast<unsigned long long>(*written), args[1].c_str());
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
