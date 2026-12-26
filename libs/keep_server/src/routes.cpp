// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors
#include <deckcast/base/path.hpp>
#include <deckcast/keep/routes.hpp>
#include <deckcast/keep/tokens.hpp>

#include <cstddef>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

namespace dc::keep {

namespace {

using server::Access;
using server::Handler;
using server::HttpReply;
using server::HttpRequest;
using server::Route;

/// The tus version that Keep speaks.
constexpr const char* tus_version = "1.0.0";

/// Makes an HTTP reply from the reply of a handler.
HttpReply to_http(const Reply& reply) {
    return HttpReply::json(reply.body.dump(), reply.status);
}

/// Gives the parameters of the query. The first of two equal names counts.
Params params_of(const HttpRequest& request) {
    Params params;
    for (auto& [name, value] : request.query_values()) {
        params.emplace(std::move(name), std::move(value));
    }
    return params;
}

/// Gives the body of a request as bytes.
std::span<const std::byte> bytes_of(const HttpRequest& request) {
    return std::as_bytes(std::span(request.body));
}

/// Wraps a function that takes the ID in the path.
template <typename F>
Handler with_id(F f) {
    return [f = std::move(f)](const Caller&, const HttpRequest& request) {
        const auto id = request.id("id");
        return id ? to_http(f(id.value(), request)) : HttpReply::error(id.error());
    };
}

/// Wraps a function that takes the query parameters.
template <typename F>
Handler with_params(F f) {
    return [f = std::move(f)](const Caller&, const HttpRequest& request) { return to_http(f(params_of(request))); };
}

/// Makes the reply that sends a file or a part of it.
HttpReply send_file(const Download& d) {
    HttpReply reply;
    reply.status = d.partial ? 206 : 200;
    reply.content_type = d.media_type;
    reply.file = server::FilePart{path_from_utf8(d.path), d.offset, d.partial ? d.length : 0};
    reply.headers = {{"Accept-Ranges", "bytes"}, {"ETag", d.etag}};
    if (d.mtime > 0) {
        reply.headers.emplace_back("Last-Modified", server::http_date(d.mtime));
    }
    if (d.partial) {
        reply.headers.emplace_back("Content-Range", "bytes " + std::to_string(d.offset) + "-" +
                                                        std::to_string(d.offset + d.length - 1) + "/" +
                                                        std::to_string(d.size));
    }
    return reply;
}

/// Answers GET /files/{id}/content.
HttpReply download(Service& service, const HttpRequest& request) {
    const auto id = request.id("id");
    if (!id) {
        return HttpReply::error(id.error());
    }
    auto plan = service.download(id.value(), request.header("range"));
    // An If-Range with a different entity tag means that the file changed: send it all.
    const std::string_view if_range = request.header("if-range");
    if (const auto* d = std::get_if<Download>(&plan);
        d != nullptr && d->partial && !if_range.empty() && if_range != d->etag) {
        plan = service.download(id.value(), "");
    }
    if (const auto* d = std::get_if<Download>(&plan)) {
        return send_file(*d);
    }
    const Reply& refused = std::get<Reply>(plan);
    HttpReply reply = to_http(refused);
    if (refused.status == 416) {
        reply.headers.emplace_back("Content-Range", "bytes */" + std::to_string(refused.body.value("size", u64{0})));
    }
    return reply;
}

/// Makes the reply of an upload request: an error, or the tus headers of the upload. with_body adds the upload as JSON.
HttpReply upload_reply(const Reply& reply, bool with_body) {
    if (reply.status >= 300) {
        return to_http(reply);
    }
    HttpReply out = with_body ? to_http(reply) : HttpReply::empty(reply.status);
    out.headers = {{"Upload-Offset", std::to_string(reply.body.value("offset", u64{0}))},
                   {"Upload-Length", std::to_string(reply.body.value("length", u64{0}))},
                   {"Cache-Control", "no-store"}};
    if (const auto expires = reply.body.value("expires_ms", s64{0}); expires > 0) {
        out.headers.emplace_back("Upload-Expires", server::http_date(expires / 1000));
    }
    return out;
}

/// Answers POST /uploads. The first part of the file can come with the request (creation-with-upload).
HttpReply create_upload(Service& service, const Caller& caller, const HttpRequest& request) {
    Reply reply = service.create_upload(caller, request.header("upload-length"), request.header("upload-metadata"));
    if (reply.status == 201 && !request.body.empty()) {
        Reply part = service.patch_upload(caller, reply.body.value("id", ""), "0", request.header("content-type"),
                                          bytes_of(request));
        if (part.status >= 300) {
            return to_http(part);
        }
        reply.body = std::move(part.body);
    }
    HttpReply out = upload_reply(reply, true);
    if (reply.status == 201) {
        out.headers.emplace_back("Location", std::string(api_prefix) + "/uploads/" + reply.body.value("id", ""));
    }
    return out;
}

/// Makes a route of the tus protocol. It refuses a client that speaks a different version.
Route tus_route(std::string method, std::string pattern, u64 max_body, Handler handler) {
    Route route{std::move(method), std::move(pattern), "edit",
                [handler = std::move(handler)](const Caller& caller, const HttpRequest& request) {
                    const std::string_view version = request.header("tus-resumable");
                    if (version.empty() || version == tus_version) {
                        return handler(caller, request);
                    }
                    HttpReply reply = HttpReply::error(412, "unsupported", "Keep supports tus 1.0.0.");
                    reply.headers.emplace_back("Tus-Version", tus_version);
                    return reply;
                }};
    route.max_body = max_body;
    route.headers = {{"Tus-Resumable", tus_version}};
    return route;
}

/// Adds the routes of the uploads.
void add_uploads(server::Router& router, Service& service, const std::string& path, const UploadLimits& limits) {
    // The discovery of tus needs no sign-in.
    Route discovery{"OPTIONS", path, "", [max_size = limits.max_size](const Caller&, const HttpRequest&) {
                        HttpReply reply = HttpReply::empty();
                        reply.headers = {{"Tus-Version", tus_version},
                                         {"Tus-Extension", "creation,creation-with-upload,termination,expiration"}};
                        if (max_size > 0) {
                            reply.headers.emplace_back("Tus-Max-Size", std::to_string(max_size));
                        }
                        return reply;
                    }};
    discovery.access = Access::open;
    discovery.headers = {{"Tus-Resumable", tus_version}};
    router.add(std::move(discovery));

    router.add({"GET", path, "edit", [&service](const Caller& caller, const HttpRequest& request) {
                    return to_http(service.list_uploads(caller, params_of(request)));
                }});
    router.add(tus_route("POST", path, limits.max_part, [&service](const Caller& caller, const HttpRequest& request) {
        return create_upload(service, caller, request);
    }));
    const std::string one = path + "/{id}";
    router.add(tus_route("GET", one, 0, [&service](const Caller& caller, const HttpRequest& request) {
        return upload_reply(service.get_upload(caller, request.param("id")), request.method != "HEAD");
    }));
    router.add(tus_route("PATCH", one, limits.max_part, [&service](const Caller& caller, const HttpRequest& request) {
        return upload_reply(service.patch_upload(caller, request.param("id"), request.header("upload-offset"),
                                                 request.header("content-type"), bytes_of(request)),
                            false);
    }));
    router.add(tus_route("DELETE", one, 0, [&service](const Caller& caller, const HttpRequest& request) {
        return upload_reply(service.delete_upload(caller, request.param("id")), false);
    }));
}

/// Adds the routes of the assets, the files, the storages, the hosts and the jobs.
void add_library(server::Router& router, Service& service, const std::string& api) {
    auto* s = &service;
    router.add({"GET", api + "/assets", "read", with_params([s](const Params& p) { return s->list_assets(p); })})
        .add({"GET", api + "/assets/{id}", "read", with_id([s](s64 id, const auto&) { return s->get_asset(id); })})
        .add({"GET", api + "/files/{id}", "read", with_id([s](s64 id, const auto&) { return s->get_file(id); })})
        .add({"GET", api + "/files/{id}/content", "read",
              [s](const Caller&, const HttpRequest& r) { return download(*s, r); }})
        .add({"GET", api + "/storages", "read",
              [s](const Caller&, const HttpRequest&) { return to_http(s->list_storages()); }})
        .add({"POST", api + "/storages", "manage",
              [s](const Caller&, const HttpRequest& r) { return to_http(s->add_storage(r.body)); }})
        .add({"GET", api + "/storages/{id}", "read", with_id([s](s64 id, const auto&) { return s->get_storage(id); })})
        .add({"PUT", api + "/storages/{id}", "manage",
              with_id([s](s64 id, const HttpRequest& r) { return s->update_storage(id, r.body); })})
        .add({"POST", api + "/storages/{id}/prepare", "manage",
              with_id([s](s64 id, const auto&) { return s->prepare_storage(id); })})
        .add({"GET", api + "/hosts", "read",
              [s](const Caller&, const HttpRequest&) { return to_http(s->list_hosts()); }})
        .add({"GET", api + "/hosts/{id}/mounts", "read",
              with_id([s](s64 id, const auto&) { return s->host_mounts(id); })})
        .add({"PUT", api + "/hosts/{id}/mounts/{storage}", "mount",
              [s](const Caller& caller, const HttpRequest& r) {
                  const auto host = r.id("id");
                  const auto storage = r.id("storage");
                  if (!host || !storage) {
                      return HttpReply::error(host ? storage.error() : host.error());
                  }
                  return to_http(s->set_mount(caller, host.value(), storage.value(), r.body));
              }})
        .add({"POST", api + "/resolve", "read",
              [s](const Caller&, const HttpRequest& r) { return to_http(s->resolve(r.body)); }})
        .add({"GET", api + "/changes", "read", with_params([s](const Params& p) { return s->changes(p); })})
        .add({"POST", api + "/check-mounts", "manage",
              [s](const Caller&, const HttpRequest&) { return to_http(s->check_mounts()); }})
        .add({"GET", api + "/jobs", "read", with_params([s](const Params& p) { return s->list_jobs(p); })})
        .add({"POST", api + "/jobs", "manage",
              [s](const Caller& caller, const HttpRequest& r) { return to_http(s->add_job(caller, r.body)); }})
        .add({"GET", api + "/jobs/{id}", "read", with_id([s](s64 id, const auto&) { return s->get_job(id); })})
        .add({"POST", api + "/jobs/{id}/cancel", "manage",
              with_id([s](s64 id, const auto&) { return s->cancel_job(id); })});
}

}  // namespace

/// Adds the status, which is open, then the routes that need a role.
server::Api make_api(Service& service, StorePool& pool, const UploadLimits& limits) {
    server::Api api;
    api.roles.add(to_string(Role::reader), {"read"})
        .add(to_string(Role::editor), {"edit"}, {to_string(Role::reader)})
        .add(to_string(Role::admin), {"manage", "mount"}, {to_string(Role::editor)})
        .add(to_string(Role::host), {"mount"}, {to_string(Role::reader)});
    api.sign_in.push_back(std::make_unique<server::TokenSignIn>(
        token_store(), [&pool](const std::function<Result<void>(db::Connection&)>& use) -> Result<void> {
            auto lease = pool.acquire();
            return lease ? use(lease.value()->connection()) : Result<void>(lease.error());
        }));
    const std::string prefix(api_prefix);
    api.router.add({"GET", prefix + "/status", "",
                    [&service](const Caller&, const HttpRequest&) { return to_http(service.status()); }, Access::open});
    add_library(api.router, service, prefix);
    add_uploads(api.router, service, prefix + "/uploads", limits);
    return api;
}

}  // namespace dc::keep
