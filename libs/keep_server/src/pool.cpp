// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors
#include <deckcast/keep/pool.hpp>

#include <utility>

namespace dc::keep {

/// Gives the shared pool a function that opens a store and remembers the mount generation.
Result<std::unique_ptr<StorePool>> StorePool::create(Factory factory, usize max_stores) {
    if (!factory) {
        return Error{ErrorCode::invalid_argument, "The store pool needs a factory."};
    }
    std::unique_ptr<StorePool> stores(new StorePool());
    ObjectPool<Entry>::Options options;
    options.open = [factory = std::move(factory),
                    &generation = stores->generation_]() -> Result<std::unique_ptr<Entry>> {
        // Read the generation first: a change during the open makes the store read the mounts again.
        const u64 now = generation;
        auto store = factory();
        if (!store) {
            return store.error();
        }
        return std::make_unique<Entry>(Entry{std::move(store).value(), now});
    };
    options.busy_message = "All database connections of Keep are busy.";
    auto pool = ObjectPool<Entry>::create(std::move(options), max_stores);
    if (!pool) {
        return pool.error();
    }
    stores->pool_ = std::move(pool).value();
    return stores;
}

/// Renews the mounts of a store that has an old generation.
Result<StorePool::Lease> StorePool::acquire(std::chrono::milliseconds timeout) {
    auto entry = pool_->acquire(timeout);
    if (!entry) {
        return entry.error();
    }
    Entry& e = *entry.value();
    if (const u64 now = generation_; e.generation != now) {
        e.store->reload_mounts();
        e.generation = now;
    }
    return Lease(std::move(entry).value());
}

}  // namespace dc::keep
