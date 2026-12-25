// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors
#pragma once

/// @file
/// Helpers for the keep_server tests: a Keep host on a SQLite file in a temporary folder.

#include <deckcast/assets/store.hpp>
#include <deckcast/keep/pool.hpp>
#include <deckcast/keep/service.hpp>
#include <deckcast/keep/tokens.hpp>

#include <gtest/gtest.h>

#include <memory>
#include <string>

#include "assets_test_util.hpp"

namespace dc::keep::test {

using assets::test::TempFolder;

/// A Keep host for one test: a database file, a pool, the service, one storage with a mount in
/// a temporary folder, and a token for each role.
class KeepHost {
public:
    /// Makes the database, the host, the storage, the mount and the tokens.
    KeepHost() {
        config_.backend = db::Backend::sqlite;
        config_.file = folder_.path() / "keep.db";
        auto pool = StorePool::create([this] { return assets::AssetStore::open(config_, "keep"); }, 4);
        EXPECT_TRUE(pool.ok()) << (pool.ok() ? "" : pool.error().message);
        pool_ = std::move(pool).value();
        auto lease = pool_->acquire();
        auto& store = *lease.value();
        EXPECT_TRUE(install_keep_schema(store.connection()).ok());
        host_uuid_ = assets::make_uuid();
        host_ = store.register_host(assets::Host{0, host_uuid_, "keep", "keep", 0}).value();
        storage_ = assets::test::add_storage(store, "Library");
        root_ = folder_.path() / "library";
        std::filesystem::create_directories(root_);
        EXPECT_TRUE(
            store.set_mount(assets::Mount{host_, storage_, path_to_utf8(root_), true, assets::MountState::online, 0})
                .ok());
        EXPECT_TRUE(store.prepare_root(storage_, root_).ok());
        // A new mount has the state "unknown" until a check finds the marker.
        EXPECT_TRUE(store.check_mounts(host_).ok());
        for (Role role : {Role::reader, Role::editor, Role::admin, Role::host}) {
            tokens_[static_cast<int>(role)] = create_token(store.connection(), to_string(role), role, host_).value();
        }
        service_ = std::make_unique<Service>(*pool_, host_, host_uuid_);
        pool_->mounts_changed();
    }

    /// Gives the caller of a role, as the sign-in gives it.
    [[nodiscard]] Caller caller(Role role) const {
        return Caller{static_cast<s64>(role), to_string(role), to_string(role), host_};
    }

    /// Makes the library an ingest storage, so that uploads can go to it.
    void permit_uploads() {
        auto lease = pool_->acquire();
        auto& store = *lease.value();
        auto storage = store.find_storage(storage_).value().value();
        storage.purposes |= assets::purpose_ingest;
        EXPECT_TRUE(store.update_storage(storage).ok());
        pool_->mounts_changed();
    }

    /// Adds an asset with one file, writes the file in the library and adds its replica. Gives the file.
    assets::FileId add_track(const std::string& title, const std::string& rel_path, const std::string& text = "x") {
        auto lease = pool_->acquire();
        const auto file = assets::test::add_file(*lease.value(), title);
        assets::test::write_file(root_, rel_path, text);
        assets::test::add_replica(*lease.value(), file, storage_, rel_path);
        return file;
    }

    TempFolder folder_;                 ///< The temporary folder.
    db::Config config_;                 ///< The database settings.
    std::unique_ptr<StorePool> pool_;   ///< The pool.
    std::unique_ptr<Service> service_;  ///< The handlers.
    std::string host_uuid_;             ///< The UUID of the Keep host.
    assets::HostId host_{0};            ///< The Keep host.
    assets::StorageId storage_{0};      ///< The library storage.
    std::filesystem::path root_;        ///< The mount root of the library.
    std::string tokens_[5];             ///< The token of each role, by the role number.
};

}  // namespace dc::keep::test
