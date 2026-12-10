// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors

/// @file
/// Tests of the job table, the job runner and the job handlers.

#include <deckcast/keep/jobs.hpp>
#include <deckcast/keep/runner.hpp>

#include <gtest/gtest.h>

#include "keep_test_util.hpp"

namespace dc::keep {
namespace {

using test::KeepHost;

/// A queued job can be claimed once, and a finished job keeps its result.
TEST(Jobs, EnqueueClaimFinish) {
    KeepHost keep;
    auto lease = keep.pool_->acquire();
    auto& conn = lease.value()->connection();
    auto id = enqueue_job(conn, JobKind::scan, keep.storage_, nlohmann::json{{"hash", true}}, "admin");
    ASSERT_TRUE(id.ok()) << id.error().message;
    EXPECT_TRUE(has_open_job(conn, JobKind::scan, keep.storage_).value());
    EXPECT_FALSE(has_open_job(conn, JobKind::hash, keep.storage_).value());
    EXPECT_TRUE(claim_job(conn, id.value(), keep.host_, 100).value());
    EXPECT_FALSE(claim_job(conn, id.value(), keep.host_, 101).value());
    ASSERT_TRUE(set_job_progress(conn, id.value(), 3, 10).ok());
    ASSERT_TRUE(finish_job(conn, id.value(), JobState::done, nlohmann::json{{"files", 10}}, "", 200).ok());
    auto job = find_job(conn, id.value()).value();
    ASSERT_TRUE(job.has_value());
    EXPECT_EQ(job->state, JobState::done);
    EXPECT_EQ(job->done, 3);
    EXPECT_EQ(job->total, 10);
    EXPECT_EQ(job->result["files"], 10);
    EXPECT_EQ(job->options["hash"], true);
    EXPECT_EQ(job->requested_by, "admin");
    EXPECT_EQ(job->started_ms, 100);
    EXPECT_EQ(job->finished_ms, 200);
    EXPECT_FALSE(has_open_job(conn, JobKind::scan, keep.storage_).value());
}

/// A queued job is cancelled at once, a running job gets the flag, and a finished job is a conflict.
TEST(Jobs, Cancel) {
    KeepHost keep;
    auto lease = keep.pool_->acquire();
    auto& conn = lease.value()->connection();
    const auto queued = enqueue_job(conn, JobKind::hash, keep.storage_, {}, "admin").value();
    EXPECT_EQ(request_cancel(conn, queued, 1).value(), JobState::cancelled);
    EXPECT_EQ(request_cancel(conn, queued, 2).error().code, ErrorCode::conflict);
    EXPECT_FALSE(claim_job(conn, queued, keep.host_, 3).value());

    const auto running = enqueue_job(conn, JobKind::hash, keep.storage_, {}, "admin").value();
    ASSERT_TRUE(claim_job(conn, running, keep.host_, 4).value());
    EXPECT_EQ(request_cancel(conn, running, 5).value(), JobState::running);
    EXPECT_TRUE(cancel_requested(conn, running).value());
    EXPECT_EQ(request_cancel(conn, 999999, 6).error().code, ErrorCode::not_found);
}

/// list_jobs filters by state and pages with "before"; fail_running_jobs ends stale jobs.
TEST(Jobs, ListAndFailRunning) {
    KeepHost keep;
    auto lease = keep.pool_->acquire();
    auto& conn = lease.value()->connection();
    std::vector<std::int64_t> ids;
    for (int i = 0; i < 5; ++i) {
        ids.push_back(enqueue_job(conn, JobKind::scan, keep.storage_, {}, "schedule").value());
    }
    ASSERT_TRUE(claim_job(conn, ids[0], keep.host_, 10).value());
    JobQuery query;
    query.limit = 2;
    auto page = list_jobs(conn, query).value();
    ASSERT_EQ(page.size(), 2U);
    EXPECT_EQ(page[0].id, ids[4]);
    query.before = page[1].id;
    page = list_jobs(conn, query).value();
    ASSERT_EQ(page.size(), 2U);
    EXPECT_EQ(page[0].id, ids[2]);
    JobQuery running;
    running.state = JobState::running;
    EXPECT_EQ(list_jobs(conn, running).value().size(), 1U);
    EXPECT_EQ(queued_jobs(conn, 10).value().size(), 4U);
    EXPECT_EQ(fail_running_jobs(conn, keep.host_, "keepd stopped.", 20).value(), 1);
    EXPECT_EQ(find_job(conn, ids[0]).value()->state, JobState::failed);
    EXPECT_GT(last_job_ms(conn, JobKind::scan, keep.storage_).value(), 0);
    EXPECT_EQ(last_job_ms(conn, JobKind::hash, keep.storage_).value(), 0);
}

/// The runner runs a scan job that registers a new file, and a hash job after it.
TEST(JobRunner, RunsScanAndHash) {
    KeepHost keep;
    assets::test::write_file(keep.root_, "new/song.flac", "new song");
    JobRunner runner(*keep.pool_, keep.host_);
    std::int64_t scan = 0;
    {
        auto lease = keep.pool_->acquire();
        scan = enqueue_job(lease.value()->connection(), JobKind::scan, keep.storage_,
                           nlohmann::json{{"register", true}, {"hash", true}}, "admin")
                   .value();
    }
    auto ran = runner.run_one();
    ASSERT_TRUE(ran.ok()) << ran.error().message;
    EXPECT_EQ(ran.value(), scan);
    {
        auto lease = keep.pool_->acquire();
        auto job = find_job(lease.value()->connection(), scan).value();
        ASSERT_TRUE(job.has_value());
        EXPECT_EQ(job->state, JobState::done) << job->message;
        EXPECT_EQ(job->result["registered"], 1);
    }
    std::int64_t hash = 0;
    {
        auto lease = keep.pool_->acquire();
        hash = enqueue_job(lease.value()->connection(), JobKind::hash, keep.storage_, nlohmann::json{{"all", true}},
                           "admin")
                   .value();
    }
    ASSERT_EQ(runner.run_one().value(), hash);
    auto lease = keep.pool_->acquire();
    auto job = find_job(lease.value()->connection(), hash).value();
    EXPECT_EQ(job->state, JobState::done) << job->message;
    EXPECT_EQ(job->result["checked"], 1);
    EXPECT_EQ(job->result["ok"], 1);
    EXPECT_EQ(runner.run_one().value(), 0);
}

/// The schedule adds one scan and one hash job for each storage, and no second job while one is open.
TEST(JobRunner, Schedule) {
    KeepHost keep;
    JobRunner runner(*keep.pool_, keep.host_);
    EXPECT_EQ(runner.schedule(1000).value(), 2);
    EXPECT_EQ(runner.schedule(2000).value(), 0);
}

/// The job handlers check the role and the body.
TEST(JobService, Handlers) {
    KeepHost keep;
    JobRunner runner(*keep.pool_, keep.host_);
    keep.service_->attach(&runner, nullptr);
    const auto body = nlohmann::json{{"kind", "scan"}, {"storage", keep.storage_}}.dump();
    EXPECT_EQ(keep.service_->add_job(keep.caller(Role::editor), body).status, 403);
    EXPECT_EQ(keep.service_->add_job(keep.caller(Role::admin), R"({"kind":"x","storage":1})").status, 400);
    EXPECT_EQ(keep.service_->add_job(keep.caller(Role::admin), R"({"kind":"scan","storage":99999})").status, 404);
    auto added = keep.service_->add_job(keep.caller(Role::admin), body);
    ASSERT_EQ(added.status, 201) << added.body.dump();
    const auto id = added.body["id"].get<std::int64_t>();
    EXPECT_EQ(added.body["state"], "queued");
    EXPECT_EQ(keep.service_->get_job(keep.caller(Role::reader), id).status, 200);
    EXPECT_EQ(keep.service_->list_jobs(keep.caller(Role::reader), {}).body["items"].size(), 1U);
    EXPECT_EQ(keep.service_->cancel_job(keep.caller(Role::reader), id).status, 403);
    auto cancelled = keep.service_->cancel_job(keep.caller(Role::admin), id);
    EXPECT_EQ(cancelled.status, 200);
    EXPECT_EQ(cancelled.body["state"], "cancelled");
    EXPECT_EQ(keep.service_->cancel_job(keep.caller(Role::admin), id).status, 409);
    EXPECT_EQ(keep.service_->get_job(keep.caller(Role::reader), 424242).status, 404);
}

}  // namespace
}  // namespace dc::keep
