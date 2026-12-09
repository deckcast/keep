// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors
#include <deckcast/keep/pool.hpp>

#include <utility>

namespace dc::keep {

/// Keeps the store and the generation that the caller read.
StorePool::Lease::Lease(StorePool* pool, std::unique_ptr<assets::AssetStore> store, std::uint64_t generation) noexcept
    : pool_(pool), store_(std::move(store)), generation_(generation) {}

/// Takes the store of the other lease, which then gives nothing back.
StorePool::Lease::Lease(Lease&& other) noexcept
    : pool_(other.pool_), store_(std::move(other.store_)), generation_(other.generation_) {
    other.pool_ = nullptr;
}

/// Gives the store back when the lease still has one.
StorePool::Lease::~Lease() {
    if (pool_ != nullptr && store_) {
        pool_->give_back(std::move(store_), generation_);
    }
}

/// Opens the first store, then makes the pool.
Result<std::unique_ptr<StorePool>> StorePool::create(Factory factory, std::size_t max_stores) {
    if (!factory || max_stores == 0) {
        return Error{ErrorCode::invalid_argument, "The store pool needs a factory and at least one store."};
    }
    auto first = factory();
    if (!first) {
        return first.error();
    }
    return std::unique_ptr<StorePool>(new StorePool(std::move(factory), max_stores, std::move(first).value()));
}

/// Puts the first store in the idle list.
StorePool::StorePool(Factory factory, std::size_t max_stores, std::unique_ptr<assets::AssetStore> first)
    : factory_(std::move(factory)), max_(max_stores), open_(1) {
    idle_.push_back(Idle{std::move(first), 0});
}

/// Takes an idle store, or opens one outside the lock, or waits until a store comes back.
Result<StorePool::Lease> StorePool::acquire(std::chrono::milliseconds timeout) {
    std::unique_lock lock(mutex_);
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (true) {
        if (!idle_.empty()) {
            Idle idle = std::move(idle_.back());
            idle_.pop_back();
            const std::uint64_t now = generation_;
            lock.unlock();
            if (idle.generation != now) {
                idle.store->reload_mounts();
            }
            return Lease(this, std::move(idle.store), now);
        }
        if (open_ < max_) {
            ++open_;
            const std::uint64_t now = generation_;
            lock.unlock();
            auto store = factory_();
            if (!store) {
                const std::lock_guard again(mutex_);
                --open_;
                available_.notify_one();
                return store.error();
            }
            return Lease(this, std::move(store).value(), now);
        }
        if (available_.wait_until(lock, deadline) == std::cv_status::timeout && idle_.empty() && open_ >= max_) {
            return Error{ErrorCode::conflict, "All database connections of Keep are busy."};
        }
    }
}

/// Increases the generation. Each store reads the mounts again on its next lease.
void StorePool::mounts_changed() noexcept {
    const std::lock_guard lock(mutex_);
    ++generation_;
}

/// Puts the store in the idle list and wakes one waiting thread.
void StorePool::give_back(std::unique_ptr<assets::AssetStore> store, std::uint64_t generation) noexcept {
    const std::lock_guard lock(mutex_);
    idle_.push_back(Idle{std::move(store), generation});
    available_.notify_one();
}

}  // namespace dc::keep
