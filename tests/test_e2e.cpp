#include <gtest/gtest.h>

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>

#include "mercury/feed_handler.hpp"
#include "mercury/order_book.hpp"
#include "mercury/sim/generator.hpp"
#include "mercury/sim/packetizer.hpp"
#include "mercury/sim/publisher.hpp"
#include "mercury/sim/recovery_server.hpp"

namespace {

using namespace mercury;

constexpr std::uint32_t kSession = 7;

struct Case {
    std::string name;
    sim::Impairment impairment;
    double packets_per_second;
    std::uint32_t burst;
};

class EndToEnd : public ::testing::TestWithParam<Case> {
protected:
    static void SetUpTestSuite() {
        journal_ = new sim::Journal(sim::generate({.seed = 99, .messages = 200'000, .target_live_orders = 5'000}));
        stream_ = new sim::PacketStream(sim::packetize(*journal_, {.session = kSession}));
        reference_ = new MarketBook();
        for (std::uint64_t s = 1; s <= journal_->size(); ++s) decode(journal_->data(s), journal_->length(s), *reference_);
    }
    static void TearDownTestSuite() {
        delete reference_;
        delete stream_;
        delete journal_;
    }

    static inline sim::Journal* journal_ = nullptr;
    static inline sim::PacketStream* stream_ = nullptr;
    static inline MarketBook* reference_ = nullptr;
};

// The exchange (publisher and recovery server threads) and the feed handler over real loopback
// sockets. Besides the injected impairments, the kernel drops whatever overflows the receive buffer.
TEST_P(EndToEnd, FeedReproducesTheExchangeExactly) {
    const Case& c = GetParam();
    std::atomic<std::uint64_t> published{1};
    sim::RecoveryServer server(*journal_, published, {.session = kSession});

    FeedHandler feed({.udp = {.bind_address = "127.0.0.1"},
                      .recovery = {.port = server.port(), .session = kSession},
                      .sequencer = {.session = kSession, .gap_timeout_ns = 200'000, .request_timeout_ns = 50'000'000},
                      .expected_orders = 1 << 14,
                      .digest = true});

    std::atomic<bool> stop{false};
    sim::PublisherStats sent;
    std::thread exchange([&] {
        sim::Publisher pub(*journal_, *stream_, published,
                           {.port = feed.udp_port(),
                            .session = kSession,
                            .packets_per_second = c.packets_per_second,
                            .burst = c.burst,
                            .impairment = c.impairment});
        sent = pub.run(stop);
    });

    const bool complete = feed.run(stop, 5'000'000'000);
    stop = true;
    exchange.join();

    ASSERT_TRUE(complete) << "next=" << feed.stats().delivered + 1;
    EXPECT_EQ(feed.stats().delivered, journal_->size());
    EXPECT_EQ(feed.stats().lost, 0u);
    EXPECT_EQ(feed.sink().decode_errors(), 0u);
    EXPECT_EQ(feed.sink().digest(), journal_->digest());
    EXPECT_EQ(feed.book().checksum(), reference_->checksum());
    if (sent.impairment.dropped > 0) EXPECT_GT(feed.stats().recovered, 0u);
}

INSTANTIATE_TEST_SUITE_P(
    Loopback, EndToEnd,
    ::testing::Values(Case{"paced_clean", {}, 200'000, 1},
                      Case{"paced_lossy", {.loss = 0.02, .duplicate = 0.01, .reorder = 0.02}, 200'000, 1},
                      Case{"bursts_with_burst_loss", {.burst_enter = 0.002, .burst_exit = 0.1, .reorder = 0.01}, 100'000, 64},
                      Case{"unpaced_blast", {.loss = 0.01}, 0, 1}),
    [](const auto& info) { return info.param.name; });

}  // namespace
