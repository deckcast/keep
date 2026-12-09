// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors
#include "http.hpp"

#include <drogon/drogon.h>

#include <charconv>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace dc::keep::server {

namespace {

using drogon::HttpRequestPtr;
using drogon::HttpResponse;
using drogon::HttpResponsePtr;
using Callback = std::function<void(const HttpResponsePtr&)>;
using JsonHandler = std::function<Reply(const Caller&)>;

/// Makes a JSON response from a reply.
HttpResponsePtr to_response(const Reply& reply) {
    auto response = HttpResponse::newHttpResponse();
    response->setStatusCode(static_cast<drogon::HttpStatusCode>(reply.status));
    response->setContentTypeCode(drogon::CT_APPLICATION_JSON);
    response->setBody(reply.body.dump());
    return response;
}

/// Reads an ID from a path part. Gives no value for a text that is not a positive integer.
std::optional<std::int64_t> to_id(const std::string& text) {
    std::int64_t value = 0;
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
    Dispatcher(Service& service, trantor::ConcurrentTaskQueue& workers) : service_(service), workers_(workers) {}

    /// Runs a JSON handler on the worker queue after the token check, and sends its reply.
    void json(const HttpRequestPtr& request, Callback&& callback, JsonHandler handler) {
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

    Service& service_;                       ///< The handlers.
    trantor::ConcurrentTaskQueue& workers_;  ///< The worker queue.
};

/// Wraps a handler that takes one ID from the path.
template <typename F>
JsonHandler with_id(const std::string& text, F f) {
    const auto id = to_id(text);
    if (!id) {
        return [](const Caller&) { return bad_id(); };
    }
    return [id = *id, f = std::move(f)](const Caller& caller) { return f(caller, id); };
}

}  // namespace

/// Registers each route with the method and connects it to the handler of the service.
void register_routes(Service& service, trantor::ConcurrentTaskQueue& workers) {
    using drogon::Get;
    using drogon::Post;
    using drogon::Put;
    auto d = std::make_shared<Dispatcher>(service, workers);
    auto& app = drogon::app();
    const std::string api(api_prefix);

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
                            d->json(request, std::move(callback), with_id(id, [d](const Caller& c, std::int64_t asset) {
                                        return d->service_.get_asset(c, asset);
                                    }));
                        },
                        {Get});
    app.registerHandler(api + "/files/{id}",
                        [d](const HttpRequestPtr& request, Callback&& callback, const std::string& id) {
                            d->json(request, std::move(callback), with_id(id, [d](const Caller& c, std::int64_t file) {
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
    app.registerHandler(
        api + "/storages/{id}",
        [d](const HttpRequestPtr& request, Callback&& callback, const std::string& id) {
            if (request->method() == drogon::Put) {
                d->json(request, std::move(callback),
                        with_id(id, [d, body = body_of(request)](const Caller& c, std::int64_t storage) {
                            return d->service_.update_storage(c, storage, body);
                        }));
            } else {
                d->json(request, std::move(callback), with_id(id, [d](const Caller& c, std::int64_t storage) {
                            return d->service_.get_storage(c, storage);
                        }));
            }
        },
        {Get, Put});
    app.registerHandler(api + "/storages/{id}/prepare",
                        [d](const HttpRequestPtr& request, Callback&& callback, const std::string& id) {
                            d->json(request, std::move(callback),
                                    with_id(id, [d](const Caller& c, std::int64_t storage) {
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
                            d->json(request, std::move(callback), with_id(id, [d](const Caller& c, std::int64_t host) {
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
            d->json(
                request, std::move(callback),
                with_id(id, [d, storage = *storage_id, body = body_of(request)](const Caller& c, std::int64_t host) {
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
}

}  // namespace dc::keep::server
