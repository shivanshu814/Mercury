#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <set>
#include <vector>

#include "mercury/parser.hpp"
#include "mercury/sim/generator.hpp"
#include "mercury/sim/impairment.hpp"
#include "mercury/sim/packetizer.hpp"

namespace {

using namespace mercury;
using namespace mercury::sim;

TEST(Generator, IsDeterministicPerSeed) {
    const auto a = generate({.seed = 5, .messages = 20'000});
    const auto b = generate({.seed = 5, .messages = 20'000});
    const auto c = generate({.seed = 6, .messages = 20'000});
    EXPECT_EQ(a.size(), 20'000u);
    EXPECT_EQ(a.digest(), b.digest());
    EXPECT_NE(a.digest(), c.digest());
}

struct Validity {
    std::set<std::uint64_t> live;
    std::uint64_t errors = 0;
    std::uint64_t seen = 0;

    void need(std::uint64_t id) { errors += live.count(id) == 0; }
    void on(const AddOrder& m) { ++seen; errors += !live.insert(m.order_id).second; }
    void on(const OrderExecuted& m) { ++seen; need(m.order_id); }
    void on(const OrderCancel& m) { ++seen; need(m.order_id); }
    void on(const OrderDelete& m) { ++seen; need(m.order_id); live.erase(m.order_id); }
    void on(const OrderReplace& m) {
        ++seen;
        need(m.old_order_id);
        live.erase(m.old_order_id);
        errors += !live.insert(m.new_order_id).second;
    }
    void on(const Trade&) { ++seen; }
};

TEST(Generator, ReferencesOnlyLiveOrders) {
    const auto j = generate({.seed = 9, .messages = 50'000, .target_live_orders = 500});
    Validity v;
    for (std::uint64_t s = 1; s <= j.size(); ++s) ASSERT_EQ(decode(j.data(s), j.length(s), v), DecodeStatus::Ok);
    EXPECT_EQ(v.seen, j.size());
    EXPECT_EQ(v.errors, 0u);
    EXPECT_GT(v.live.size(), 100u);
}

TEST(Packetizer, CoversEveryMessageOnceInOrder) {
    const auto j = generate({.seed = 3, .messages = 30'000});
    const auto ps = packetize(j, {.session = 4});

    std::uint64_t expect = 1;
    for (std::size_t i = 0; i < ps.size(); ++i) {
        PacketView v{};
        const auto pkt = ps[i];
        ASSERT_LE(pkt.size(), kMaxDatagram);
        ASSERT_EQ(validate_packet(pkt.data(), pkt.size(), v), PacketStatus::Ok);
        EXPECT_EQ(v.header.session, 4u);
        ASSERT_EQ(v.header.seq, expect);
        ASSERT_GE(v.header.count, 1u);
        for_each_message(v, [&](std::uint64_t seq, const std::byte* p, std::uint16_t len) {
            ASSERT_EQ(len, j.length(seq));
            ASSERT_TRUE(std::equal(p, p + len, j.data(seq)));
        });
        expect += v.header.count;
    }
    EXPECT_EQ(expect, j.end_seq());
}

TEST(Packetizer, FullBatchesFillTheDatagram) {
    const auto j = generate({.seed = 3, .messages = 10'000});
    const auto ps = packetize(j, {.max_messages = 1000, .random_batches = false});
    for (std::size_t i = 0; i + 1 < ps.size(); ++i) EXPECT_GT(ps[i].size(), kMaxDatagram - kMaxMessageSize);
}

std::vector<std::size_t> run(const Impairment& cfg, std::size_t n, ImpairmentStats* stats = nullptr) {
    Impairer imp(cfg);
    std::vector<std::size_t> out;
    auto emit = [&](std::size_t p) { out.push_back(p); };
    for (std::size_t i = 0; i < n; ++i) imp.push(i, emit);
    imp.flush(emit);
    if (stats) *stats = imp.stats();
    return out;
}

TEST(Impairer, CleanProfileIsIdentity) {
    const auto out = run({}, 1000);
    ASSERT_EQ(out.size(), 1000u);
    for (std::size_t i = 0; i < out.size(); ++i) EXPECT_EQ(out[i], i);
}

TEST(Impairer, LossRateIsRoughlyAsConfigured) {
    ImpairmentStats st;
    const auto out = run({.loss = 0.05}, 100'000, &st);
    EXPECT_NEAR(static_cast<double>(st.dropped) / 100'000.0, 0.05, 0.005);
    EXPECT_EQ(out.size() + st.dropped, 100'000u);
}

TEST(Impairer, BurstsDropRunsOfPackets) {
    const auto out = run({.burst_enter = 0.001, .burst_exit = 0.05}, 200'000);
    std::size_t longest = 0;
    for (std::size_t i = 1; i < out.size(); ++i) longest = std::max(longest, out[i] - out[i - 1] - 1);
    EXPECT_GT(longest, 20u);
}

TEST(Impairer, DuplicatesAndReordersWithoutLosing) {
    ImpairmentStats st;
    const auto out = run({.duplicate = 0.05, .reorder = 0.1, .reorder_depth = 8}, 10'000, &st);
    EXPECT_EQ(out.size(), 10'000u + st.duplicated);
    EXPECT_GT(st.reordered, 0u);
    EXPECT_FALSE(std::is_sorted(out.begin(), out.end()));
    EXPECT_EQ(std::set<std::size_t>(out.begin(), out.end()).size(), 10'000u);
}

}  // namespace
