#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <thread>
#include <vector>

#include "mercury/clock.hpp"
#include "mercury/net/recovery_client.hpp"
#include "mercury/parser.hpp"
#include "mercury/sim/generator.hpp"
#include "mercury/sim/recovery_server.hpp"
#include "spin.hpp"

namespace {

using namespace mercury;
using namespace std::chrono_literals;
using mercury::testing::spin_until;

class RecoveryLink : public ::testing::Test {
protected:
    sim::Journal journal = sim::generate({.seed = 8, .messages = 50'000});
    std::atomic<std::uint64_t> published{journal.end_seq()};

    struct Received {
        std::vector<std::uint64_t> seqs;
        std::vector<std::pair<std::uint64_t, std::uint16_t>> unavailable;
    };

    Received fetch(net::RecoveryClient& client, std::uint64_t seq, std::uint32_t count, std::size_t expect) {
        Received r;
        EXPECT_TRUE(client.request(seq, count));
        spin_until([&] {
            client.poll(now_ns(), [&](std::span<const std::byte> pkt) {
                PacketView v{};
                ASSERT_EQ(validate_packet(pkt.data(), pkt.size(), v), PacketStatus::Ok);
                if (v.is_unavailable()) {
                    r.unavailable.emplace_back(v.header.seq, v.header.count);
                    return;
                }
                for_each_message(v, [&](std::uint64_t s, const std::byte* p, std::uint16_t len) {
                    ASSERT_EQ(len, journal.length(s));
                    ASSERT_TRUE(std::equal(p, p + len, journal.data(s)));
                    r.seqs.push_back(s);
                });
            });
            std::uint64_t n = r.seqs.size();
            for (const auto& u : r.unavailable) n += u.second;
            return n >= expect;
        });
        return r;
    }
};

TEST_F(RecoveryLink, ServesTheRequestedRangeInOrder) {
    sim::RecoveryServer server(journal, published, {.session = 1});
    net::RecoveryClient client({.port = server.port(), .session = 1});
    ASSERT_TRUE(client.connected());

    const auto r = fetch(client, 1'000, 20'000, 20'000);
    ASSERT_EQ(r.seqs.size(), 20'000u);
    for (std::size_t i = 0; i < r.seqs.size(); ++i) ASSERT_EQ(r.seqs[i], 1'000 + i);
    EXPECT_TRUE(r.unavailable.empty());
    EXPECT_GT(client.stats().packets, 1u);
}

TEST_F(RecoveryLink, ReportsUnretainedMessagesAsUnavailable) {
    sim::RecoveryServer server(journal, published, {.session = 1, .retain = 10'000});
    net::RecoveryClient client({.port = server.port(), .session = 1});

    const auto r = fetch(client, 39'000, 2'000, 2'000);
    ASSERT_EQ(r.unavailable.size(), 1u);
    EXPECT_EQ(r.unavailable[0], (std::pair<std::uint64_t, std::uint16_t>{39'000, 1'001}));
    ASSERT_EQ(r.seqs.size(), 999u);
    EXPECT_EQ(r.seqs.front(), 40'001u);
}

TEST_F(RecoveryLink, NeverServesPastWhatWasPublished) {
    published = 101;
    sim::RecoveryServer server(journal, published, {.session = 1});
    net::RecoveryClient client({.port = server.port(), .session = 1});
    const auto r = fetch(client, 90, 50, 11);
    std::this_thread::sleep_for(50ms);
    client.poll(now_ns(), [](std::span<const std::byte>) { FAIL() << "served unpublished data"; });
    EXPECT_EQ(r.seqs.size(), 11u);
}

TEST_F(RecoveryLink, IgnoresOtherSessions) {
    sim::RecoveryServer server(journal, published, {.session = 1});
    net::RecoveryClient client({.port = server.port(), .session = 2});
    ASSERT_TRUE(client.request(1, 10));
    ASSERT_TRUE(spin_until([&] { return server.stats().requests.load() == 1; }));
    std::this_thread::sleep_for(20ms);
    EXPECT_EQ(client.poll(now_ns(), [](std::span<const std::byte>) {}), 0u);
}

TEST(RecoveryClient, ReportsFailureWhenNobodyListens) {
    std::uint16_t port = 0;
    {
        sim::Journal j;
        std::atomic<std::uint64_t> pub{1};
        sim::RecoveryServer probe(j, pub, {});
        port = probe.port();
    }
    net::RecoveryClient client({.port = port, .connect_timeout_ms = 50});
    EXPECT_FALSE(client.connected());
    EXPECT_FALSE(client.request(1, 1));
}

TEST(RecoveryClient, ReconnectsAfterTheServerComesBack) {
    sim::Journal j = sim::generate({.seed = 1, .messages = 100});
    std::atomic<std::uint64_t> pub{j.end_seq()};
    auto server = std::make_unique<sim::RecoveryServer>(j, pub, sim::RecoveryServerOptions{});
    const auto port = server->port();
    net::RecoveryClient client({.port = port, .reconnect_interval_ns = 1'000'000});
    ASSERT_TRUE(client.connected());
    server.reset();

    spin_until([&] {
        client.poll(now_ns(), [](std::span<const std::byte>) {});
        return !client.connected();
    });
    ASSERT_FALSE(client.connected());

    server = std::make_unique<sim::RecoveryServer>(j, pub, sim::RecoveryServerOptions{.port = port});
    ASSERT_TRUE(spin_until([&] {
        client.poll(now_ns(), [](std::span<const std::byte>) {});
        return client.connected();
    }));
    EXPECT_GE(client.stats().connects, 2u);
}

}  // namespace
