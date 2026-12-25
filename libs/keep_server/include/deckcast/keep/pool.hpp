// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors
#pragma once

/// @file
/// A pool of asset stores for the worker threads of keepd.

#include <deckcast/assets/store.hpp>
#include <deckcast/base/object_pool.hpp>
#include <deckcast/base/result.hpp>
#include <deckcast/base/types.hpp>

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <utility>

namespace dc::keep {

/// Lends asset stores to threads. Each store has its own database connection and its own cache of
/// the mounts, which the pool renews after a change.
class StorePool {
    /// A store and the mount generation that it has read.
    struct Entry {
        std::unique_ptr<assets::AssetStore> store;  ///< The store.
        u64 generation{0};                          ///< The generation of its mounts.
    };

public:
    /// Opens one store. The pool calls it for each new store.
    using Factory = std::function<Result<std::unique_ptr<assets::AssetStore>>()>;

    /// A store that a thread uses. Destroy it to give the store back.
    class Lease {
    public:
        /// Gives the store.
        [[nodiscard]] assets::AssetStore& operator*() const noexcept { return *entry_->store; }

        /// Gives the store.
        [[nodiscard]] assets::AssetStore* operator->() const noexcept { return entry_->store.get(); }

    private:
        friend class StorePool;

        /// Keeps the lease of the entry.
        explicit Lease(ObjectPool<Entry>::Lease entry) noexcept : entry_(std::move(entry)) {}

        ObjectPool<Entry>::Lease entry_;
    };

    /// Makes a pool and opens the first store, so that a bad configuration fails at once.
    [[nodiscard]] static Result<std::unique_ptr<StorePool>> create(Factory factory, usize max_stores);

    /// Lends an idle store, opens a new one below the maximum, or waits. A wait that ends at the
    /// timeout gives ErrorCode::conflict.
    [[nodiscard]] Result<Lease> acquire(std::chrono::milliseconds timeout = std::chrono::seconds(10));

    /// Tells all stores to read the mounts and storages again before their next resolve. Call it
    /// after a mount check or a change of a mount or a storage.
    void mounts_changed() noexcept { ++generation_; }

    /// Gives the maximum number of stores.
    [[nodiscard]] usize max_stores() const noexcept { return pool_->max(); }

private:
    /// Makes an empty pool. Use create().
    StorePool() = default;

    std::atomic<u64> generation_{0};
    std::unique_ptr<ObjectPool<Entry>> pool_;
};

}  // namespace dc::keep
