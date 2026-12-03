#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

#include "mercury/sim/generator.hpp"
#include "mercury/sim/packetizer.hpp"
#include "mercury/sim/replay.hpp"

namespace {

using namespace mercury;
using namespace mercury::sim;

struct Profile {
    std::string name;
    Impairment impairment;
    ArrivalModel arrival;
    RecoveryModel recovery;
};

std::vector<Profile> profiles() {
    return {
        {"clean", {}, {}, {}},
        {"loss_1pct", {.loss = 0.01}, {}, {}},
        {"loss_10pct", {.loss = 0.10}, {}, {}},
        {"burst_loss", {.burst_enter = 0.002, .burst_exit = 0.02}, {}, {}},
        {"duplicates", {.duplicate = 0.2}, {}, {}},
        {"reorder", {.reorder = 0.2, .reorder_depth = 32}, {}, {}},
        {"everything", {.loss = 0.02, .burst_enter = 0.001, .burst_exit = 0.05, .duplicate = 0.05, .reorder = 0.1}, {}, {}},
        {"traffic_bursts", {.loss = 0.01, .reorder = 0.05}, {.burst_start = 0.01, .burst_packets = 4096, .burst_interval_ns = 20}, {}},
        {"lossy_recovery", {.loss = 0.03, .burst_enter = 0.001}, {}, {.drop_request = 0.3}},
        {"slow_recovery", {.loss = 0.02, .reorder = 0.05}, {.burst_start = 0.005}, {.latency_ns = 5'000'000}},
    };
}

class RecoveryProperty : public ::testing::TestWithParam<std::tuple<Profile, std::uint64_t>> {};

TEST_P(RecoveryProperty, DeliversEveryMessageExactlyOnceInOrder) {
    const auto& [profile, seed] = GetParam();
    const auto journal = generate({.seed = seed, .messages = 60'000, .target_live_orders = 2'000});
    const auto stream = packetize(journal, {.seed = seed});

    ReplayConfig cfg;
    cfg.impairment = profile.impairment;
    cfg.impairment.seed = seed * 31 + 1;
    cfg.arrival = profile.arrival;
    cfg.recovery = profile.recovery;
    cfg.sequencer.window = 1 << 12;
    cfg.sequencer.max_request = 1 << 11;
    cfg.sequencer.max_retries = 50;

    DigestSink sink;
    const auto r = replay(journal, stream, cfg, sink);

    ASSERT_TRUE(r.complete) << "stuck at a gap";
    EXPECT_TRUE(sink.losses().empty());
    EXPECT_EQ(r.sequencer.lost, 0u);
    EXPECT_EQ(sink.messages(), journal.size());
    EXPECT_EQ(r.sequencer.delivered, journal.size());
    EXPECT_EQ(sink.digest(), journal.digest());
    if (r.impairment.dropped > 0) {
        EXPECT_GT(r.sequencer.recovered, 0u);
    }
}

INSTANTIATE_TEST_SUITE_P(Profiles, RecoveryProperty,
                         ::testing::Combine(::testing::ValuesIn(profiles()), ::testing::Values(1u, 2u, 3u, 4u)),
                         [](const auto& info) {
                             return std::get<0>(info.param).name + "_seed" + std::to_string(std::get<1>(info.param));
                         });

TEST(Recovery, ReportsExactlyTheUnretainedRangeAsLost) {
    const auto journal = generate({.seed = 21, .messages = 40'000, .target_live_orders = 1'000});
    const auto stream = packetize(journal, {});

    ReplayConfig cfg;
    cfg.impairment = {.loss = 0.05, .burst_enter = 0.002, .burst_exit = 0.05};
    cfg.recovery.retained_from = 20'000;

    DigestSink sink;
    const auto r = replay(journal, stream, cfg, sink);

    ASSERT_TRUE(r.complete);
    ASSERT_FALSE(sink.losses().empty());
    std::uint64_t lost = 0;
    for (const auto& [lo, hi] : sink.losses()) {
        EXPECT_LT(lo, hi);
        EXPECT_LE(hi, 20'000u) << "only unretained messages may be lost";
        lost += hi - lo;
    }
    EXPECT_EQ(lost, r.sequencer.lost);
    EXPECT_EQ(sink.messages() + lost, journal.size());
    EXPECT_EQ(sink.digest(), expected_digest(journal, sink.losses()));
}

TEST(Recovery, DeadRecoveryChannelDegradesToReportedLoss) {
    const auto journal = generate({.seed = 22, .messages = 20'000, .target_live_orders = 1'000});
    const auto stream = packetize(journal, {});

    ReplayConfig cfg;
    cfg.impairment = {.loss = 0.02};
    cfg.recovery.connected = false;
    cfg.sequencer.max_retries = 2;

    DigestSink sink;
    const auto r = replay(journal, stream, cfg, sink);

    ASSERT_TRUE(r.complete);
    EXPECT_GT(r.sequencer.lost, 0u);
    EXPECT_EQ(sink.messages() + r.sequencer.lost, journal.size());
    EXPECT_EQ(sink.digest(), expected_digest(journal, sink.losses()));
}

}  // namespace
