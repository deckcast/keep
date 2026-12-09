// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors
#pragma once

/// @file
/// A pool of asset stores, one connection each, for the worker threads of keepd. An AssetStore is
/// for one thread at a time: a thread takes a Lease, uses the store and destroys the lease.

#include <deckcast/assets/store.hpp>
#include <deckcast/base/result.hpp>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

namespace dc::keep {

/// A pool of AssetStore objects. Safe to use from many threads.
class StorePool {
public:
    /// Opens one store. The pool calls it for each new store.
    using Factory = std::function<Result<std::unique_ptr<assets::AssetStore>>()>;

    /// A store that a thread uses. Destroy it to give the store back.
    class Lease {
    public:
        /// Gives the store back to the pool.
        ~Lease();

        /// Moves the lease.
        Lease(Lease&& other) noexcept;

        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;
        Lease& operator=(Lease&&) = delete;

        /// Gives the store.
        [[nodiscard]] assets::AssetStore& operator*() const noexcept { return *store_; }

        /// Gives the store.
        [[nodiscard]] assets::AssetStore* operator->() const noexcept { return store_.get(); }

    private:
        friend class StorePool;

        /// Takes a store from the pool.
        Lease(StorePool* pool, std::unique_ptr<assets::AssetStore> store, std::uint64_t generation) noexcept;

        StorePool* pool_;
        std::unique_ptr<assets::AssetStore> store_;
        std::uint64_t generation_;
    };

    /// Makes a pool and opens the first store, so that a bad configuration fails at once.
    [[nodiscard]] static Result<std::unique_ptr<StorePool>> create(Factory factory, std::size_t max_stores);

    /// Lends an idle store, opens a new one below the maximum, or waits. A wait that ends at the
    /// timeout gives ErrorCode::conflict.
    [[nodiscard]] Result<Lease> acquire(std::chrono::milliseconds timeout = std::chrono::seconds(10));

    /// Tells all stores to read the mounts and storages again before their next resolve. Call it
    /// after a mount check or a change of a mount or a storage.
    void mounts_changed() noexcept;

    /// Gives the maximum number of stores.
    [[nodiscard]] std::size_t max_stores() const noexcept { return max_; }

private:
    /// Keeps the factory and the first store.
    StorePool(Factory factory, std::size_t max_stores, std::unique_ptr<assets::AssetStore> first);

    /// Takes a store back from a lease.
    void give_back(std::unique_ptr<assets::AssetStore> store, std::uint64_t generation) noexcept;

    /// An idle store and the mount generation that it has read.
    struct Idle {
        std::unique_ptr<assets::AssetStore> store;  ///< The store.
        std::uint64_t generation{0};                ///< The generation when it was last used.
    };

    Factory factory_;
    std::size_t max_;
    std::mutex mutex_;
    std::condition_variable available_;
    std::vector<Idle> idle_;
    std::size_t open_{0};
    std::uint64_t generation_{0};
};

}  // namespace dc::keep
