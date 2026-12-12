// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors
#include <deckcast/base/types.hpp>
#include <deckcast/keep/jobs.hpp>
#include <deckcast/keep/service.hpp>
#include <deckcast/keep/uploads.hpp>

#include <benchmark/benchmark.h>

#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "../tests/keep_test_util.hpp"

using dc::u64;

namespace {

using dc::keep::Params;
using dc::keep::Role;

/// A Keep host with a library of 2000 tracks, made once for all benchmarks.
dc::keep::test::KeepHost& library() {
    static auto* keep = [] {
        auto* k = new dc::keep::test::KeepHost();
        for (int i = 0; i < 2000; ++i) {
            k->add_track("Track " + std::to_string(i), "t/" + std::to_string(i) + ".flac");
        }
        return k;
    }();
    return *keep;
}

/// Checks a token, as each request does.
void BM_Authenticate(benchmark::State& state) {
    auto& keep = library();
    const std::string header = "Bearer " + keep.tokens_[static_cast<int>(Role::reader)];
    for (auto _ : state) {
        benchmark::DoNotOptimize(keep.service_->authenticate(header));
    }
}
BENCHMARK(BM_Authenticate);

/// One page of 100 assets that match a text, as JSON.
void BM_ListAssets(benchmark::State& state) {
    auto& keep = library();
    const auto caller = keep.caller(Role::reader);
    const Params params{{"q", "track 1"}, {"limit", "100"}};
    for (auto _ : state) {
        benchmark::DoNotOptimize(keep.service_->list_assets(caller, params));
    }
}
BENCHMARK(BM_ListAssets)->Unit(benchmark::kMicrosecond);

/// POST /resolve of a number of files for the Keep host.
void BM_Resolve(benchmark::State& state) {
    auto& keep = library();
    const auto caller = keep.caller(Role::reader);
    nlohmann::json body{{"host", keep.host_}, {"files", nlohmann::json::array()}};
    for (int i = 1; i <= state.range(0); ++i) {
        body["files"].push_back(i);
    }
    const std::string text = body.dump();
    for (auto _ : state) {
        benchmark::DoNotOptimize(keep.service_->resolve(caller, text));
    }
    state.SetItemsProcessed(state.iterations() * state.range(0));
}
BENCHMARK(BM_Resolve)->Arg(1)->Arg(100)->Arg(1000)->Unit(benchmark::kMicrosecond);

/// Plans a ranged download: resolve with an existence check, and the size of the file.
void BM_PlanDownload(benchmark::State& state) {
    auto& keep = library();
    const auto caller = keep.caller(Role::reader);
    for (auto _ : state) {
        benchmark::DoNotOptimize(keep.service_->download(caller, 1, "bytes=0-0"));
    }
}
BENCHMARK(BM_PlanDownload)->Unit(benchmark::kMicrosecond);

/// Adds a part of an upload: the lock, the part file write and the offset update. The argument is
/// the part size in bytes. A new upload starts when the current one is full.
void BM_UploadAppend(benchmark::State& state) {
    dc::keep::test::KeepHost keep;
    {
        auto lease = keep.pool_->acquire();
        auto& store = *lease.value();
        auto storage = store.find_storage(keep.storage_).value().value();
        storage.purposes |= dc::assets::purpose_ingest;
        (void)store.update_storage(storage);
    }
    keep.pool_->mounts_changed();
    dc::keep::Uploads uploads(*keep.pool_, keep.host_);
    const auto part = static_cast<u64>(state.range(0));
    const u64 length = part * 1024 + 1;  // The last byte is never sent, so no upload finishes.
    const std::vector<std::byte> data(part, std::byte{0x5A});
    dc::keep::UploadMetadata metadata;
    metadata.filename = "bench.bin";
    std::string id;
    u64 offset = length;
    for (auto _ : state) {
        if (offset + part >= length) {
            state.PauseTiming();
            if (!id.empty()) {
                (void)uploads.terminate(id, 1, false);
            }
            id = uploads.create(1, length, metadata).value().uuid;
            offset = 0;
            state.ResumeTiming();
        }
        auto u = uploads.append(id, 1, false, offset, data);
        offset = u.value().offset;
    }
    state.SetBytesProcessed(state.iterations() * state.range(0));
}
BENCHMARK(BM_UploadAppend)->Arg(64 << 10)->Arg(1 << 20)->Unit(benchmark::kMicrosecond);

/// Adds a job, claims it and finishes it, as the runner does for each job.
void BM_JobLifecycle(benchmark::State& state) {
    auto& keep = library();
    auto lease = keep.pool_->acquire();
    auto& conn = lease.value()->connection();
    for (auto _ : state) {
        const auto id = dc::keep::enqueue_job(conn, dc::keep::JobKind::scan, keep.storage_, {}, "bench").value();
        benchmark::DoNotOptimize(dc::keep::claim_job(conn, id, keep.host_, 1));
        benchmark::DoNotOptimize(dc::keep::set_job_progress(conn, id, 1, 2));
        benchmark::DoNotOptimize(dc::keep::finish_job(conn, id, dc::keep::JobState::done, {}, "", 2));
    }
}
BENCHMARK(BM_JobLifecycle)->Unit(benchmark::kMicrosecond);

}  // namespace
