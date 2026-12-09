// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors
#include <deckcast/keep/pool.hpp>

#include <gtest/gtest.h>

#include <chrono>
#include <thread>
#include <vector>

#include "keep_test_util.hpp"

namespace {

using dc::ErrorCode;
using dc::keep::StorePool;

/// Gives a factory for stores on one SQLite file.
StorePool::Factory factory_for(const std::filesystem::path& file) {
    return [file] {
        dc::db::Config config;
        config.file = file;
        return dc::assets::AssetStore::open(config, "test");
    };
}

/// A pool without a factory or with no stores is refused.
TEST(Pool, BadArguments) {
    EXPECT_EQ(StorePool::create({}, 2).error().code, ErrorCode::invalid_argument);
    dc::keep::test::TempFolder folder;
    EXPECT_EQ(StorePool::create(factory_for(folder.path() / "a.db"), 0).error().code, ErrorCode::invalid_argument);
}

/// The pool opens stores up to the limit, then the next acquire waits and times out.
TEST(Pool, LimitAndTimeout) {
    dc::keep::test::TempFolder folder;
    auto pool = StorePool::create(factory_for(folder.path() / "a.db"), 2).value();
    auto a = pool->acquire();
    auto b = pool->acquire();
    ASSERT_TRUE(a.ok());
    ASSERT_TRUE(b.ok());
    auto c = pool->acquire(std::chrono::milliseconds(20));
    EXPECT_EQ(c.error().code, ErrorCode::conflict);
}

/// A store that comes back is given to a caller that waits.
TEST(Pool, WaitForReturn) {
    dc::keep::test::TempFolder folder;
    auto pool = StorePool::create(factory_for(folder.path() / "a.db"), 1).value();
    std::thread holder;
    {
        auto first = pool->acquire();
        ASSERT_TRUE(first.ok());
        holder = std::thread([lease = std::move(first).value()]() mutable {
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
        });
    }
    auto second = pool->acquire(std::chrono::seconds(5));
    EXPECT_TRUE(second.ok());
    holder.join();
}

/// After mounts_changed(), a store sees a mount that another store wrote.
TEST(Pool, MountsChanged) {
    dc::keep::test::TempFolder folder;
    auto pool = StorePool::create(factory_for(folder.path() / "a.db"), 2).value();
    dc::assets::HostId host = 0;
    dc::assets::StorageId storage = 0;
    dc::assets::FileId file = 0;
    {
        auto lease = pool->acquire().value();
        host = dc::assets::test::add_host(*lease, "engine");
        storage = dc::assets::test::add_storage(*lease, "NAS");
        file = dc::assets::test::add_file(*lease, "Song");
        dc::assets::test::add_replica(*lease, file, storage, "a/song.flac");
        dc::assets::ResolveOptions options;
        options.verify = dc::assets::Verify::none;
        EXPECT_FALSE(lease->resolve(file, host, options).ok());
    }
    {
        // A second store writes the mount, so the first store does not see it yet.
        auto first = pool->acquire().value();
        auto second = pool->acquire().value();
        ASSERT_TRUE(
            second->set_mount(dc::assets::Mount{host, storage, folder.utf8(), true, dc::assets::MountState::online, 0})
                .ok());
        ASSERT_TRUE(second->prepare_root(storage, folder.path()).ok());
        ASSERT_TRUE(second->check_mounts(host).ok());
    }
    pool->mounts_changed();
    for (int i = 0; i < 2; ++i) {
        auto first = pool->acquire().value();
        auto second = pool->acquire().value();
        dc::assets::ResolveOptions options;
        options.verify = dc::assets::Verify::none;
        EXPECT_TRUE(first->resolve(file, host, options).ok());
        EXPECT_TRUE(second->resolve(file, host, options).ok());
    }
}

}  // namespace
