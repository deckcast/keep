// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors

/// @file
/// keepd: the DeckCast Keep server. See docs/server.md.

#include <deckcast/assets/identity.hpp>
#include <deckcast/assets/store.hpp>
#include <deckcast/base/about.hpp>
#include <deckcast/base/folders.hpp>
#include <deckcast/base/log.hpp>
#include <deckcast/base/path.hpp>
#include <deckcast/base/types.hpp>
#include <deckcast/db/profile.hpp>
#include <deckcast/keep/pool.hpp>
#include <deckcast/keep/routes.hpp>
#include <deckcast/keep/runner.hpp>
#include <deckcast/keep/service.hpp>
#include <deckcast/keep/settings.hpp>
#include <deckcast/keep/tokens.hpp>
#include <deckcast/keep/uploads.hpp>
#include <deckcast/server/server.hpp>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

using dc::s64;
using dc::usize;

namespace dc::keep {
/// Gives the About data of keepd. dc_add_about in server/CMakeLists.txt makes it at build time.
dc::AboutInfo about_info();
}  // namespace dc::keep

namespace {

using namespace dc;

/// The command line of keepd.
struct Options {
    std::optional<std::filesystem::path> config;  ///< --config FILE.
    std::optional<std::string> token_name;        ///< --create-token NAME.
    keep::Role token_role{keep::Role::reader};    ///< --role ROLE.
    std::optional<assets::HostId> token_host;     ///< --host ID.
    bool help{false};                             ///< --help.
    bool version{false};                          ///< --version.
    bool licenses{false};                         ///< --licenses.
};

/// Prints the usage text.
void print_usage() {
    std::puts(
        "Usage: keepd [--config FILE]\n"
        "       keepd [--config FILE] --create-token NAME --role reader|editor|admin|host [--host ID]\n"
        "       keepd --version | --licenses\n"
        "\n"
        "Without --config, keepd reads keepd.json in the system settings folder when it exists.\n"
        "--create-token writes a new token to the standard output and stops. Keep the token secret:\n"
        "the database keeps only its hash.\n"
        "--version writes the version, the source code URL and the third-party components.\n"
        "--licenses writes the full licence text and the notice of each third-party component.");
}

/// Reads the command line. Gives an error for an unknown or incomplete option.
Result<Options> parse_options(const std::vector<std::string_view>& args) {
    Options o;
    for (usize i = 0; i < args.size(); ++i) {
        const std::string_view arg = args[i];
        const bool has_value = i + 1 < args.size();
        if (arg == "--help" || arg == "-h") {
            o.help = true;
        } else if (arg == "--version") {
            o.version = true;
        } else if (arg == "--licenses" || arg == "--licences") {
            o.licenses = true;
        } else if (arg == "--config" && has_value) {
            o.config = path_from_utf8(args[++i]);
        } else if (arg == "--create-token" && has_value) {
            o.token_name = std::string(args[++i]);
        } else if (arg == "--role" && has_value) {
            auto role = keep::parse_role(args[++i]);
            if (!role) {
                return role.error();
            }
            o.token_role = role.value();
        } else if (arg == "--host" && has_value) {
            const std::string_view text = args[++i];
            assets::HostId host = 0;
            const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), host);
            if (ec != std::errc{} || end != text.data() + text.size() || host <= 0) {
                return Error{ErrorCode::invalid_argument, "--host needs a host ID."};
            }
            o.token_host = host;
        } else {
            return Error{ErrorCode::invalid_argument, "Unknown or incomplete option: " + std::string(arg)};
        }
    }
    return o;
}

/// Reads the settings from --config, or from keepd.json in the system settings folder, or gives
/// the defaults.
Result<keep::ServerSettings> read_settings(const Options& options) {
    if (options.config) {
        return keep::load_settings(*options.config);
    }
    const auto file = system_settings_folder() / "keepd.json";
    std::error_code ec;
    if (std::filesystem::exists(file, ec)) {
        return keep::load_settings(file);
    }
    return keep::ServerSettings{};
}

/// Reads the database profile of the settings, or finds the default profile.
Result<db::Config> database_config(const keep::ServerSettings& settings) {
    auto profile = settings.database.empty() ? db::find_profile() : db::load_profile(settings.database);
    if (!profile) {
        return profile.error();
    }
    return db::resolve(profile.value());
}

/// Gives the time in ms since 1970.
s64 now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

/// Prints an error and gives the exit code 1.
int fail(std::string_view what, const Error& error) {
    std::fprintf(stderr, "keepd: %.*s: %s\n", static_cast<int>(what.size()), what.data(), error.message.c_str());
    return 1;
}

/// Answers requests until a signal ends the program, and does the regular work: the mount checks, the schedule of the
/// scans and hash jobs, and the expiry of old uploads.
void serve(server::HttpServer& http, keep::Service& service, keep::JobRunner& runner, keep::Uploads& uploads,
           std::chrono::seconds check_mounts_every) {
    using Clock = std::chrono::steady_clock;
    constexpr std::chrono::seconds schedule_every{60};
    auto next_check = Clock::now();  // The first mount check runs at once.
    auto next_schedule = next_check + schedule_every;
    do {
        const auto now = Clock::now();
        if (now >= next_check) {
            (void)service.check_mounts();
            next_check = now + check_mounts_every;
        }
        if (now >= next_schedule) {
            (void)runner.schedule(now_ms());
            (void)uploads.expire(now_ms());
            next_schedule = now + schedule_every;
        }
    } while (http.wait_for(std::chrono::seconds(1)));
}

/// Starts keepd: settings, database, host identity, then the HTTP server.
int run(const Options& options) {
    auto settings = read_settings(options);
    if (!settings) {
        return fail("settings", settings.error());
    }
    if (auto checked = server::check_settings(settings.value()); !checked) {
        return fail("settings", checked.error());
    }
    auto config = database_config(settings.value());
    if (!config) {
        return fail("database profile", config.error());
    }
    const db::Config db_config = config.value();
    auto pool = keep::StorePool::create([db_config] { return assets::AssetStore::open(db_config, "keepd"); },
                                        settings.value().workers);
    if (!pool) {
        return fail("database", pool.error());
    }

    std::string host_uuid;
    assets::HostId self = 0;
    {
        auto lease = pool.value()->acquire();
        if (!lease) {
            return fail("database", lease.error());
        }
        auto& store = *lease.value();
        if (auto schema = keep::install_keep_schema(store.connection()); !schema) {
            return fail("schema", schema.error());
        }
        if (options.token_name) {
            auto token =
                keep::create_token(store.connection(), *options.token_name, options.token_role, options.token_host);
            if (!token) {
                return fail("token", token.error());
            }
            std::puts(token.value().c_str());
            return 0;
        }
        auto identity = assets::load_host_identity();
        if (!identity) {
            return fail("host identity", identity.error());
        }
        host_uuid = identity.value().uuid;
        const std::string name =
            settings.value().host_name.empty() ? identity.value().name : settings.value().host_name;
        auto registered = store.register_host(assets::Host{0, host_uuid, name, "keep", now_ms()});
        if (!registered) {
            return fail("host", registered.error());
        }
        self = registered.value();
    }

    const auto& s = settings.value();
    keep::Service service(*pool.value(), self, host_uuid);
    keep::RunnerSettings runner_settings;
    runner_settings.threads = s.job_threads;
    runner_settings.scan_every_ms = s64{s.scan_every_minutes} * 60000;
    runner_settings.hash_every_ms = s64{s.hash_every_hours} * 3600000;
    runner_settings.verify_age_ms = s64{s.verify_age_days} * 86400000;
    keep::JobRunner runner(*pool.value(), self, runner_settings);
    keep::UploadSettings upload_settings;
    upload_settings.max_size = s.upload_max_bytes;
    upload_settings.expire_ms = s64{s.upload_expire_hours} * 3600000;
    keep::Uploads uploads(*pool.value(), self, upload_settings);
    service.attach(&runner, &uploads);
    if (auto started = runner.start(); !started) {
        return fail("jobs", started.error());
    }

    server::ServerOptions http_options;
    http_options.settings = s;
    http_options.name = "keepd";
    http_options.end_on_signals = true;
    auto http = server::make_web_server(
        keep::make_api(service, *pool.value(),
                       {s.upload_max_bytes, (std::max)(s.max_body_bytes, s.upload_chunk_bytes)}),
        http_options);
    if (!http) {
        return fail("server", http.error());
    }
    if (auto started = http.value()->start(); !started) {
        return fail("server", started.error());
    }
    if (s.tls_cert.empty() && !server::is_loopback(s.listen)) {
        log::warning("keepd listens without TLS (allow_plain_http). A TLS proxy must be in front of keepd.");
    }
    log::info("keepd listens on " + s.listen + ":" + std::to_string(http.value()->port()) + " as host " +
              std::to_string(self) + " (" + host_uuid + ")");
    serve(*http.value(), service, runner, uploads, std::chrono::seconds(s.check_mounts_seconds));
    // The open requests use the runner, so end them first.
    http.value().reset();
    runner.stop();
    return 0;
}

}  // namespace

/// Reads the command line and runs keepd.
int main(int argc, char** argv) {
    std::vector<std::string_view> args(argv + 1, argv + argc);
    auto options = parse_options(args);
    if (!options) {
        std::fprintf(stderr, "keepd: %s\n", options.error().message.c_str());
        print_usage();
        return 2;
    }
    if (options.value().help) {
        print_usage();
        return 0;
    }
    if (options.value().version) {
        std::fputs(dc::format_about(dc::keep::about_info()).c_str(), stdout);
        return 0;
    }
    if (options.value().licenses) {
        std::fputs(dc::format_notices(dc::keep::about_info()).c_str(), stdout);
        return 0;
    }
    return run(options.value());
}
