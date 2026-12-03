#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <utility>
#include <vector>

#include "mercury/packet_writer.hpp"
#include "mercury/sequencer.hpp"

namespace {

using namespace mercury;

constexpr std::uint32_t kSession = 3;

struct Sink {
    std::vector<std::uint64_t> seqs;
    std::vector<std::uint64_t> order_ids;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> losses;

    void on_message(std::uint64_t seq, const std::byte* p, std::uint16_t) {
        seqs.push_back(seq);
        order_ids.push_back(decode_body<OrderDelete>(p).order_id);
    }
    void on_loss(std::uint64_t lo, std::uint64_t hi) { losses.emplace_back(lo, hi); }
};

struct Recovery {
    std::vector<std::pair<std::uint64_t, std::uint32_t>> requests;
    bool up = true;
    bool request(std::uint64_t seq, std::uint32_t n) {
        requests.emplace_back(seq, n);
        return up;
    }
};

// Message seq s carries order id s * 10, so tests can tell a message came from the right packet.
std::vector<std::byte> packet(std::uint64_t first, std::uint16_t count, std::uint32_t session = kSession) {
    std::array<std::byte, kMaxDatagram> buf{};
    PacketWriter w(buf.data(), buf.size());
    w.begin(session, first);
    for (std::uint64_t s = first; s < first + count; ++s) w.append(OrderDelete{0, s * 10});
    const auto n = w.finish();
    return {buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(n)};
}

std::vector<std::byte> control(std::size_t (*write)(std::byte*, std::uint32_t, std::uint64_t), std::uint64_t seq) {
    std::vector<std::byte> b(sizeof(PacketHeader));
    write(b.data(), kSession, seq);
    return b;
}

std::vector<std::uint64_t> range(std::uint64_t lo, std::uint64_t hi) {
    std::vector<std::uint64_t> v;
    for (auto s = lo; s < hi; ++s) v.push_back(s);
    return v;
}

class SequencerTest : public ::testing::Test {
protected:
    SequencerConfig cfg{.session = kSession, .window = 64, .gap_timeout_ns = 1'000,
                        .request_timeout_ns = 10'000, .max_request = 32, .max_retries = 2};
    Sink sink;
    Recovery recovery;
    Sequencer<Sink, Recovery> seq{cfg, sink, recovery};

    void feed(const std::vector<std::byte>& b, std::uint64_t now = 0, Source src = Source::Live) {
        EXPECT_EQ(seq.on_packet(b.data(), b.size(), now, src), PacketStatus::Ok);
    }
};

TEST_F(SequencerTest, DeliversInOrderStream) {
    feed(packet(1, 3));
    feed(packet(4, 2));
    EXPECT_EQ(sink.seqs, range(1, 6));
    EXPECT_EQ(sink.order_ids, (std::vector<std::uint64_t>{10, 20, 30, 40, 50}));
    EXPECT_EQ(seq.next_seq(), 6u);
    EXPECT_FALSE(seq.in_gap());
    EXPECT_EQ(seq.stats().delivered, 5u);
    EXPECT_EQ(seq.stats().buffered, 0u);
}

TEST_F(SequencerTest, DropsWholeAndPartialDuplicates) {
    feed(packet(1, 4));
    feed(packet(1, 4));
    feed(packet(3, 4));
    EXPECT_EQ(sink.seqs, range(1, 7));
    EXPECT_EQ(sink.order_ids.back(), 60u);
    EXPECT_EQ(seq.stats().duplicates, 6u);
}

TEST_F(SequencerTest, ReordersWithoutRecoveryWhenTheHoleFillsInTime) {
    feed(packet(1, 2), 0);
    feed(packet(5, 2), 100);
    feed(packet(4, 1), 200);
    EXPECT_TRUE(seq.in_gap());
    EXPECT_EQ(sink.seqs, range(1, 3));
    feed(packet(3, 1), 300);
    EXPECT_EQ(sink.seqs, range(1, 7));
    EXPECT_EQ(sink.order_ids, (std::vector<std::uint64_t>{10, 20, 30, 40, 50, 60}));
    EXPECT_FALSE(seq.in_gap());
    seq.poll(1'000'000);
    EXPECT_TRUE(recovery.requests.empty());
    EXPECT_EQ(seq.stats().buffered, 3u);
}

TEST_F(SequencerTest, DuplicateOfABufferedMessageIsDroppedOnce) {
    feed(packet(1, 1));
    feed(packet(3, 2));
    feed(packet(3, 2));
    feed(packet(2, 1));
    EXPECT_EQ(sink.seqs, range(1, 5));
    EXPECT_EQ(seq.stats().duplicates, 2u);
}

TEST_F(SequencerTest, RequestsExactlyTheMissingRunAfterTheTimeout) {
    feed(packet(1, 2), 0);
    feed(packet(6, 2), 100);
    feed(packet(10, 1), 200);
    seq.poll(900);
    EXPECT_TRUE(recovery.requests.empty());
    seq.poll(1'100);
    ASSERT_EQ(recovery.requests.size(), 1u);
    EXPECT_EQ(recovery.requests[0], (std::pair<std::uint64_t, std::uint32_t>{3, 3}));

    feed(packet(3, 3), 2'000, Source::Recovery);
    EXPECT_EQ(sink.seqs, range(1, 8));
    ASSERT_EQ(recovery.requests.size(), 2u);
    EXPECT_EQ(recovery.requests[1], (std::pair<std::uint64_t, std::uint32_t>{8, 2}));

    feed(packet(8, 2), 3'000, Source::Recovery);
    EXPECT_EQ(sink.seqs, range(1, 11));
    EXPECT_FALSE(seq.in_gap());
    EXPECT_EQ(seq.stats().recovered, 5u);
    EXPECT_EQ(seq.stats().gaps, 2u);
}

TEST_F(SequencerTest, RetriesThenReportsLossAndMovesOn) {
    feed(packet(1, 1), 0);
    feed(packet(4, 1), 0);
    seq.poll(1'000);
    seq.poll(11'000);
    seq.poll(21'000);
    ASSERT_EQ(recovery.requests.size(), 3u);
    for (const auto& r : recovery.requests) EXPECT_EQ(r, (std::pair<std::uint64_t, std::uint32_t>{2, 2}));
    EXPECT_TRUE(sink.losses.empty());

    seq.poll(31'000);
    ASSERT_EQ(sink.losses.size(), 1u);
    EXPECT_EQ(sink.losses[0], (std::pair<std::uint64_t, std::uint64_t>{2, 4}));
    EXPECT_EQ(sink.seqs, (std::vector<std::uint64_t>{1, 4}));
    EXPECT_EQ(seq.stats().lost, 2u);
    EXPECT_EQ(seq.stats().retries, 2u);
    EXPECT_FALSE(seq.in_gap());

    feed(packet(2, 2), 40'000, Source::Recovery);
    EXPECT_EQ(sink.seqs.size(), 2u);
}

TEST_F(SequencerTest, UnavailableReplyReportsLossImmediately) {
    feed(packet(1, 1), 0);
    feed(packet(5, 1), 0);
    seq.poll(1'000);
    std::vector<std::byte> b(sizeof(PacketHeader));
    write_unavailable(b.data(), kSession, 2, 2);
    feed(b, 1'500, Source::Recovery);
    feed(packet(4, 1), 1'600, Source::Recovery);
    EXPECT_EQ(sink.losses, (std::vector<std::pair<std::uint64_t, std::uint64_t>>{{2, 4}}));
    EXPECT_EQ(sink.seqs, (std::vector<std::uint64_t>{1, 4, 5}));
    EXPECT_FALSE(seq.in_gap());
}

TEST_F(SequencerTest, HeartbeatRevealsLossAtTheTail) {
    feed(packet(1, 3), 0);
    feed(control(write_heartbeat, 8), 100);
    EXPECT_TRUE(seq.in_gap());
    seq.poll(2'000);
    ASSERT_EQ(recovery.requests.size(), 1u);
    EXPECT_EQ(recovery.requests[0], (std::pair<std::uint64_t, std::uint32_t>{4, 4}));
}

TEST_F(SequencerTest, EndOfSessionCompletesOnlyOnceEverythingArrived) {
    feed(packet(1, 2));
    feed(control(write_end_of_session, 5));
    EXPECT_FALSE(seq.done());
    feed(packet(3, 2), 10, Source::Recovery);
    EXPECT_TRUE(seq.done());
}

TEST_F(SequencerTest, OverflowBeyondTheWindowIsRecoveredNotLost) {
    using Req = std::pair<std::uint64_t, std::uint32_t>;
    feed(packet(1, 1), 0);
    feed(packet(3, 40), 10);
    EXPECT_EQ(recovery.requests, (std::vector<Req>{{2, 1}})) << "a half-full ring must not wait for the timeout";

    feed(packet(70, 5), 20);
    EXPECT_EQ(seq.stats().overflow, 5u);
    EXPECT_EQ(recovery.requests, (std::vector<Req>{{2, 1}, {43, 23}})) << "never request past the ring";

    feed(packet(2, 1), 30, Source::Recovery);
    EXPECT_EQ(seq.next_seq(), 43u);
    EXPECT_EQ(recovery.requests, (std::vector<Req>{{2, 1}, {43, 23}, {66, 9}})) << "adjacent holes merge";

    feed(packet(43, 32), 3'000, Source::Recovery);
    EXPECT_EQ(sink.seqs, range(1, 75));
    EXPECT_FALSE(seq.in_gap());
    EXPECT_EQ(seq.open_holes(), 0u);
}

TEST_F(SequencerTest, OverlappingHolesAreRequestedIndependently) {
    feed(packet(1, 1), 0);
    feed(packet(3, 1), 0);
    feed(packet(5, 1), 500);
    feed(packet(7, 1), 900);
    seq.poll(1'000);
    EXPECT_EQ(recovery.requests.size(), 1u);
    seq.poll(1'500);
    EXPECT_EQ(recovery.requests.size(), 2u);
    feed(packet(4, 1), 1'600, Source::Recovery);
    EXPECT_EQ(sink.seqs, (std::vector<std::uint64_t>{1})) << "the older hole still blocks delivery";
    feed(packet(2, 1), 1'700, Source::Recovery);
    EXPECT_EQ(sink.seqs, range(1, 6));
    seq.poll(1'900);
    ASSERT_EQ(recovery.requests.size(), 3u);
    EXPECT_EQ(recovery.requests[2], (std::pair<std::uint64_t, std::uint32_t>{6, 1}));
}

TEST_F(SequencerTest, RecoveryChannelDownStillRetriesThenGivesUp) {
    recovery.up = false;
    feed(packet(1, 1), 0);
    feed(packet(3, 1), 0);
    for (std::uint64_t t = 1'000; t <= 100'000; t += 1'000) seq.poll(t);
    EXPECT_EQ(recovery.requests.size(), 3u);
    EXPECT_EQ(sink.losses.size(), 1u);
    EXPECT_EQ(sink.seqs, (std::vector<std::uint64_t>{1, 3}));
}

TEST_F(SequencerTest, IgnoresForeignSessionsAndRejectsCorruptPackets) {
    auto foreign = packet(1, 2, kSession + 1);
    feed(foreign);
    EXPECT_EQ(seq.stats().foreign_packets, 1u);

    auto bad = packet(1, 2);
    bad.pop_back();
    EXPECT_EQ(seq.on_packet(bad.data(), bad.size(), 0), PacketStatus::Truncated);
    EXPECT_EQ(seq.stats().bad_packets, 1u);
    EXPECT_TRUE(sink.seqs.empty());
    EXPECT_EQ(seq.next_seq(), 1u);
}

}  // namespace

namespace {

TEST(SequencerRobustness, TruncatedAndGarbageDatagramsNeverApply) {
    Sink sink;
    Recovery recovery;
    Sequencer<Sink, Recovery> seq({.session = kSession}, sink, recovery);
    std::uint64_t x = 0x1234567;
    auto rnd = [&] { return x = x * 6364136223846793005ULL + 1442695040888963407ULL; };

    for (std::uint64_t first = 1; first < 2'000; first += 5) {
        const auto good = packet(first, 5);
        for (std::size_t cut = 0; cut < good.size(); cut += 7) {
            EXPECT_NE(seq.on_packet(good.data(), cut, 0), PacketStatus::Ok);
        }
        std::vector<std::byte> junk(rnd() % 64);
        for (auto& b : junk) b = static_cast<std::byte>(rnd() >> 56);
        seq.on_packet(junk.data(), junk.size(), 0);
        EXPECT_EQ(seq.on_packet(good.data(), good.size(), 0), PacketStatus::Ok);
    }
    EXPECT_EQ(sink.seqs, range(1, 2'001));
    EXPECT_TRUE(recovery.requests.empty());
}

}  // namespace

namespace {

TEST_F(SequencerTest, ABusyRecoveryStreamPostponesRetries) {
    feed(packet(1, 1), 0);
    feed(packet(3, 1), 0);
    feed(packet(6, 1), 0);
    seq.poll(1'000);
    ASSERT_EQ(recovery.requests.size(), 2u);
    for (std::uint64_t t = 5'000; t <= 60'000; t += 5'000) {
        if (t == 5'000) feed(packet(2, 1), t, Source::Recovery);
        else feed(packet(1, 1), t, Source::Recovery);
        seq.poll(t);
    }
    EXPECT_EQ(recovery.requests.size(), 2u) << "replies kept arriving, so nothing timed out";
    EXPECT_TRUE(sink.losses.empty());
    seq.poll(200'000);
    EXPECT_EQ(recovery.requests.size(), 3u);
}

}  // namespace
