// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors
#include <deckcast/base/types.hpp>

#include "http.hpp"

#include <drogon/drogon.h>

#include <charconv>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace dc::keep::server {

namespace {

using drogon::HttpRequestPtr;
using drogon::HttpResponse;
using drogon::HttpResponsePtr;
using Callback = std::function<void(const HttpResponsePtr&)>;
using JsonHandler = std::function<Reply(const Caller&)>;

/// The tus version that Keep speaks.
constexpr const char* tus_version = "1.0.0";

/// Makes a JSON response from a reply.
HttpResponsePtr to_response(const Reply& reply) {
    auto response = HttpResponse::newHttpResponse();
    response->setStatusCode(static_cast<drogon::HttpStatusCode>(reply.status));
    response->setContentTypeCode(drogon::CT_APPLICATION_JSON);
    response->setBody(reply.body.dump());
    return response;
}

/// Reads an ID from a path part. Gives no value for a text that is not a positive integer.
std::optional<s64> to_id(const std::string& text) {
    s64 value = 0;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (text.empty() || ec != std::errc{} || end != text.data() + text.size() || value <= 0) {
        return std::nullopt;
    }
    return value;
}

/// Gives the 400 reply for a bad ID in the path.
Reply bad_id() {
    return Reply{400, nlohmann::json{{"code", "invalid_argument"}, {"message", "The ID in the path is not correct."}}};
}

/// Copies the query parameters of a request.
Params params_of(const HttpRequestPtr& request) {
    Params params;
    for (const auto& [key, value] : request->getParameters()) {
        params.emplace(key, value);
    }
    return params;
}

/// Gives the body of a request as text.
std::string body_of(const HttpRequestPtr& request) {
    return std::string(request->body());
}

/// Holds what one request needs on the worker queue.
class Dispatcher {
public:
    /// Keeps the service and the queue.
    Dispatcher(Service& service, trantor::ConcurrentTaskQueue& workers, u64 max_json_bytes)
        : service_(service), workers_(workers), max_json_bytes_(max_json_bytes) {}

    /// Runs a JSON handler on the worker queue after the token check, and sends its reply.
    void json(const HttpRequestPtr& request, Callback&& callback, JsonHandler handler) {
        if (request->body().size() > max_json_bytes_) {
            callback(to_response(Reply{
                413, nlohmann::json{{"code", "too_large"}, {"message", "The body is larger than max_body_bytes."}}}));
            return;
        }
        auto done = std::make_shared<Callback>(std::move(callback));
        std::string authorization = request->getHeader("authorization");
        workers_.runTaskInQueue([this, done, authorization = std::move(authorization), handler = std::move(handler)] {
            auto caller = service_.authenticate(authorization);
            if (auto* reply = std::get_if<Reply>(&caller)) {
                (*done)(to_response(*reply));
                return;
            }
            (*done)(to_response(handler(std::get<Caller>(caller))));
        });
    }

    /// Plans a download on the worker queue, then sends the file or the error.
    void download(const HttpRequestPtr& request, Callback&& callback, const std::string& id_text) {
        auto done = std::make_shared<Callback>(std::move(callback));
        const auto id = to_id(id_text);
        if (!id) {
            (*done)(to_response(bad_id()));
            return;
        }
        std::string authorization = request->getHeader("authorization");
        std::string range = request->getHeader("range");
        std::string if_range = request->getHeader("if-range");
        workers_.runTaskInQueue([this, done, file = *id, authorization = std::move(authorization),
                                 range = std::move(range), if_range = std::move(if_range)]() mutable {
            auto caller = service_.authenticate(authorization);
            if (auto* reply = std::get_if<Reply>(&caller)) {
                (*done)(to_response(*reply));
                return;
            }
            auto plan = service_.download(std::get<Caller>(caller), file, range);
            // An If-Range with an other entity tag means that the file changed: send it all.
            if (const auto* d = std::get_if<Download>(&plan);
                d != nullptr && !if_range.empty() && if_range != d->etag && d->partial) {
                plan = service_.download(std::get<Caller>(caller), file, "");
            }
            if (auto* reply = std::get_if<Reply>(&plan)) {
                auto response = to_response(*reply);
                if (reply->status == 416) {
                    response->addHeader("Content-Range", "bytes */" + std::to_string(reply->body.value("size", 0)));
                }
                (*done)(response);
                return;
            }
            const auto& d = std::get<Download>(plan);
            // A length of 0 tells Drogon to send to the end of the file.
            auto response = HttpResponse::newFileResponse(d.path, d.offset, d.partial ? d.length : 0, false);
            response->setContentTypeString(d.media_type);
            response->addHeader("Accept-Ranges", "bytes");
            response->addHeader("ETag", d.etag);
            if (d.mtime > 0) {
                response->addHeader("Last-Modified", drogon::utils::getHttpFullDate(trantor::Date(d.mtime * 1000000)));
            }
            if (d.partial) {
                response->setStatusCode(drogon::k206PartialContent);
                response->addHeader("Content-Range", "bytes " + std::to_string(d.offset) + "-" +
                                                         std::to_string(d.offset + d.length - 1) + "/" +
                                                         std::to_string(d.size));
            }
            (*done)(response);
        });
    }

    /// Runs an admin task on the worker queue.
    void check_mounts(const HttpRequestPtr& request, Callback&& callback) {
        json(request, std::move(callback), [this](const Caller& caller) {
            if (auto denied = Service::require(caller, Role::admin)) {
                return *denied;
            }
            return service_.check_mounts();
        });
    }

    /// Runs an upload handler on the worker queue after the token check. The handler gets the
    /// request, which stays alive until it ends, and gives the response.
    void upload(const HttpRequestPtr& request, Callback&& callback,
                std::function<HttpResponsePtr(const Caller&, const HttpRequestPtr&)> handler) {
        const std::string version = request->getHeader("tus-resumable");
        if (!version.empty() && version != tus_version) {
            auto response = to_response(
                Reply{412, nlohmann::json{{"code", "unsupported"}, {"message", "Keep supports tus 1.0.0."}}});
            response->addHeader("Tus-Version", tus_version);
            callback(response);
            return;
        }
        auto done = std::make_shared<Callback>(std::move(callback));
        workers_.runTaskInQueue([this, done, request, handler = std::move(handler)] {
            auto caller = service_.authenticate(request->getHeader("authorization"));
            HttpResponsePtr response;
            if (auto* reply = std::get_if<Reply>(&caller)) {
                response = to_response(*reply);
            } else {
                response = handler(std::get<Caller>(caller), request);
            }
            response->addHeader("Tus-Resumable", tus_version);
            (*done)(response);
        });
    }

    Service& service_;                       ///< The handlers.
    trantor::ConcurrentTaskQueue& workers_;  ///< The worker queue.
    u64 max_json_bytes_;                     ///< The largest JSON body.
};

/// Adds the tus headers of an upload to a response: the offset, the length and the expiry time.
void add_upload_headers(const HttpResponsePtr& response, const nlohmann::json& upload) {
    response->addHeader("Upload-Offset", std::to_string(upload.value("offset", u64{0})));
    response->addHeader("Upload-Length", std::to_string(upload.value("length", u64{0})));
    const auto expires = upload.value("expires_ms", s64{0});
    if (expires > 0) {
        response->addHeader("Upload-Expires", drogon::utils::getHttpFullDate(trantor::Date(expires * 1000)));
    }
}

/// Makes the response of an upload request: a JSON error, or the status of the reply with the tus
/// headers and, for GET and POST, the upload as JSON.
HttpResponsePtr upload_response(const Reply& reply, bool with_body) {
    if (reply.status >= 300) {
        return to_response(reply);
    }
    auto response = with_body ? to_response(reply) : HttpResponse::newHttpResponse();
    response->setStatusCode(static_cast<drogon::HttpStatusCode>(reply.status));
    add_upload_headers(response, reply.body);
    response->addHeader("Cache-Control", "no-store");
    return response;
}

/// Wraps a handler that takes one ID from the path.
template <typename F>
JsonHandler with_id(const std::string& text, F f) {
    const auto id = to_id(text);
    if (!id) {
        return [](const Caller&) { return bad_id(); };
    }
    return [id = *id, f = std::move(f)](const Caller& caller) { return f(caller, id); };
}

/// Tells if a path can belong to the API: it starts with the prefix of the API and has no "..".
bool is_api_path(std::string_view path) {
    return path.starts_with(api_prefix) && path.substr(api_prefix.size()).starts_with('/') &&
           path.find("..") == std::string_view::npos;
}

/// Stops the file server of Drogon. It is on by default, and it sends files from the working folder of
/// keepd to a request with no token. Keep sends files only through GET /files/{id}/content.
void stop_file_server(drogon::HttpAppFramework& app) {
    // Each path outside the API gets the same reply, so that the reply does not tell if a file exists.
    app.registerSyncAdvice([](const HttpRequestPtr& request) {
        if (is_api_path(request->path())) {
            return HttpResponsePtr();
        }
        return to_response(
            Reply{404, nlohmann::json{{"code", "not_found"}, {"message", "The path is not in the API."}}});
    });
    // For an API path with no route: permit no file type, and no index.html of a folder.
    app.setFileTypes({});
    app.setImplicitPageEnable(false);
}

}  // namespace

/// Registers each route with the method and connects it to the handler of the service.
void register_routes(Service& service, trantor::ConcurrentTaskQueue& workers, u64 max_json_bytes,
                     u64 max_upload_bytes) {
    using drogon::Delete;
    using drogon::Get;
    using drogon::Head;
    using drogon::Patch;
    using drogon::Post;
    using drogon::Put;
    auto d = std::make_shared<Dispatcher>(service, workers, max_json_bytes);
    auto& app = drogon::app();
    const std::string api(api_prefix);
    stop_file_server(app);

    app.registerHandler(
        api + "/status",
        [d](const HttpRequestPtr&, Callback&& callback) { callback(to_response(d->service_.status())); }, {Get});

    app.registerHandler(api + "/assets",
                        [d](const HttpRequestPtr& request, Callback&& callback) {
                            d->json(request, std::move(callback), [d, params = params_of(request)](const Caller& c) {
                                return d->service_.list_assets(c, params);
                            });
                        },
                        {Get});
    app.registerHandler(api + "/assets/{id}",
                        [d](const HttpRequestPtr& request, Callback&& callback, const std::string& id) {
                            d->json(request, std::move(callback), with_id(id, [d](const Caller& c, s64 asset) {
                                        return d->service_.get_asset(c, asset);
                                    }));
                        },
                        {Get});
    app.registerHandler(api + "/files/{id}",
                        [d](const HttpRequestPtr& request, Callback&& callback, const std::string& id) {
                            d->json(request, std::move(callback), with_id(id, [d](const Caller& c, s64 file) {
                                        return d->service_.get_file(c, file);
                                    }));
                        },
                        {Get});
    app.registerHandler(api + "/files/{id}/content",
                        [d](const HttpRequestPtr& request, Callback&& callback, const std::string& id) {
                            d->download(request, std::move(callback), id);
                        },
                        {Get});

    app.registerHandler(
        api + "/storages",
        [d](const HttpRequestPtr& request, Callback&& callback) {
            if (request->method() == drogon::Post) {
                d->json(request, std::move(callback),
                        [d, body = body_of(request)](const Caller& c) { return d->service_.add_storage(c, body); });
            } else {
                d->json(request, std::move(callback), [d](const Caller& c) { return d->service_.list_storages(c); });
            }
        },
        {Get, Post});
    app.registerHandler(api + "/storages/{id}",
                        [d](const HttpRequestPtr& request, Callback&& callback, const std::string& id) {
                            if (request->method() == drogon::Put) {
                                d->json(request, std::move(callback),
                                        with_id(id, [d, body = body_of(request)](const Caller& c, s64 storage) {
                                            return d->service_.update_storage(c, storage, body);
                                        }));
                            } else {
                                d->json(request, std::move(callback), with_id(id, [d](const Caller& c, s64 storage) {
                                            return d->service_.get_storage(c, storage);
                                        }));
                            }
                        },
                        {Get, Put});
    app.registerHandler(api + "/storages/{id}/prepare",
                        [d](const HttpRequestPtr& request, Callback&& callback, const std::string& id) {
                            d->json(request, std::move(callback), with_id(id, [d](const Caller& c, s64 storage) {
                                        return d->service_.prepare_storage(c, storage);
                                    }));
                        },
                        {Post});

    app.registerHandler(api + "/hosts",
                        [d](const HttpRequestPtr& request, Callback&& callback) {
                            d->json(request, std::move(callback),
                                    [d](const Caller& c) { return d->service_.list_hosts(c); });
                        },
                        {Get});
    app.registerHandler(api + "/hosts/{id}/mounts",
                        [d](const HttpRequestPtr& request, Callback&& callback, const std::string& id) {
                            d->json(request, std::move(callback), with_id(id, [d](const Caller& c, s64 host) {
                                        return d->service_.host_mounts(c, host);
                                    }));
                        },
                        {Get});
    app.registerHandler(
        api + "/hosts/{id}/mounts/{storage}",
        [d](const HttpRequestPtr& request, Callback&& callback, const std::string& id, const std::string& storage) {
            const auto storage_id = to_id(storage);
            if (!storage_id) {
                callback(to_response(bad_id()));
                return;
            }
            d->json(request, std::move(callback),
                    with_id(id, [d, storage = *storage_id, body = body_of(request)](const Caller& c, s64 host) {
                        return d->service_.set_mount(c, host, storage, body);
                    }));
        },
        {Put});

    app.registerHandler(api + "/resolve",
                        [d](const HttpRequestPtr& request, Callback&& callback) {
                            d->json(request, std::move(callback), [d, body = body_of(request)](const Caller& c) {
                                return d->service_.resolve(c, body);
                            });
                        },
                        {Post});
    app.registerHandler(api + "/changes",
                        [d](const HttpRequestPtr& request, Callback&& callback) {
                            d->json(request, std::move(callback), [d, params = params_of(request)](const Caller& c) {
                                return d->service_.changes(c, params);
                            });
                        },
                        {Get});
    app.registerHandler(
        api + "/check-mounts",
        [d](const HttpRequestPtr& request, Callback&& callback) { d->check_mounts(request, std::move(callback)); },
        {Post});

    app.registerHandler(
        api + "/jobs",
        [d](const HttpRequestPtr& request, Callback&& callback) {
            if (request->method() == drogon::Post) {
                d->json(request, std::move(callback),
                        [d, body = body_of(request)](const Caller& c) { return d->service_.add_job(c, body); });
            } else {
                d->json(request, std::move(callback),
                        [d, params = params_of(request)](const Caller& c) { return d->service_.list_jobs(c, params); });
            }
        },
        {Get, Post});
    app.registerHandler(api + "/jobs/{id}",
                        [d](const HttpRequestPtr& request, Callback&& callback, const std::string& id) {
                            d->json(request, std::move(callback),
                                    with_id(id, [d](const Caller& c, s64 job) { return d->service_.get_job(c, job); }));
                        },
                        {Get});
    app.registerHandler(api + "/jobs/{id}/cancel",
                        [d](const HttpRequestPtr& request, Callback&& callback, const std::string& id) {
                            d->json(request, std::move(callback), with_id(id, [d](const Caller& c, s64 job) {
                                        return d->service_.cancel_job(c, job);
                                    }));
                        },
                        {Post});

    // Drogon answers OPTIONS itself before the handlers, so the tus discovery runs as an advice.
    app.registerSyncAdvice([uploads_path = api + "/uploads", max_upload_bytes](const HttpRequestPtr& request) {
        if (request->method() != drogon::Options || request->path() != uploads_path) {
            return HttpResponsePtr();
        }
        auto response = HttpResponse::newHttpResponse();
        response->setStatusCode(drogon::k204NoContent);
        response->addHeader("Tus-Resumable", tus_version);
        response->addHeader("Tus-Version", tus_version);
        response->addHeader("Tus-Extension", "creation,creation-with-upload,termination,expiration");
        if (max_upload_bytes > 0) {
            response->addHeader("Tus-Max-Size", std::to_string(max_upload_bytes));
        }
        return response;
    });
    app.registerHandler(api + "/uploads",
                        [d](const HttpRequestPtr& request, Callback&& callback) {
                            if (request->method() == drogon::Post) {
                                d->upload(request, std::move(callback), [d](const Caller& c, const HttpRequestPtr& r) {
                                    auto reply = d->service_.create_upload(c, r->getHeader("upload-length"),
                                                                           r->getHeader("upload-metadata"));
                                    // creation-with-upload: the first part can come with the POST.
                                    if (reply.status == 201 && !r->body().empty()) {
                                        const auto body = r->body();
                                        auto part = d->service_.patch_upload(
                                            c, reply.body.value("id", ""), "0", r->getHeader("content-type"),
                                            std::span(reinterpret_cast<const std::byte*>(body.data()), body.size()));
                                        if (part.status >= 300) {
                                            return to_response(part);
                                        }
                                        reply.body = part.body;
                                    }
                                    auto response = upload_response(reply, true);
                                    response->addHeader("Location", std::string(api_prefix) + "/uploads/" +
                                                                        reply.body.value("id", std::string()));
                                    return response;
                                });
                                return;
                            }
                            d->json(request, std::move(callback), [d, params = params_of(request)](const Caller& c) {
                                return d->service_.list_uploads(c, params);
                            });
                        },
                        {Get, Post});
    app.registerHandler(
        api + "/uploads/{id}",
        [d](const HttpRequestPtr& request, Callback&& callback, const std::string& id) {
            const auto method = request->method();
            d->upload(request, std::move(callback), [d, id, method](const Caller& c, const HttpRequestPtr& r) {
                if (method == drogon::Patch) {
                    const auto body = r->body();
                    return upload_response(d->service_.patch_upload(
                                               c, id, r->getHeader("upload-offset"), r->getHeader("content-type"),
                                               std::span(reinterpret_cast<const std::byte*>(body.data()), body.size())),
                                           false);
                }
                if (method == drogon::Delete) {
                    return upload_response(d->service_.delete_upload(c, id), false);
                }
                return upload_response(d->service_.get_upload(c, id), method == drogon::Get);
            });
        },
        {Get, Head, Patch, Delete});
}

}  // namespace dc::keep::server
