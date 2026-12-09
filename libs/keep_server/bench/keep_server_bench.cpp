// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors
#include <deckcast/keep/service.hpp>

#include <benchmark/benchmark.h>

#include <memory>
#include <string>

#include "../tests/keep_test_util.hpp"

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

}  // namespace
