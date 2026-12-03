#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <vector>

#include "mercury/packet_writer.hpp"
#include "mercury/parser.hpp"

namespace {

using namespace mercury;

struct Recorder {
    std::vector<AddOrder> adds;
    std::vector<OrderExecuted> execs;
    std::vector<OrderCancel> cancels;
    std::vector<OrderDelete> deletes;
    std::vector<OrderReplace> replaces;
    std::vector<Trade> trades;

    void on(const AddOrder& m) { adds.push_back(m); }
    void on(const OrderExecuted& m) { execs.push_back(m); }
    void on(const OrderCancel& m) { cancels.push_back(m); }
    void on(const OrderDelete& m) { deletes.push_back(m); }
    void on(const OrderReplace& m) { replaces.push_back(m); }
    void on(const Trade& m) { trades.push_back(m); }
};

class Packet {
public:
    Packet(std::uint64_t seq = 100, std::uint32_t session = 7) : w_(buf_.data(), buf_.size()) {
        w_.begin(session, seq);
    }
    template <class M>
    Packet& add(const M& m) {
        EXPECT_TRUE(w_.append(m));
        return *this;
    }
    std::vector<std::byte> bytes() {
        const auto n = w_.finish();
        return {buf_.begin(), buf_.begin() + static_cast<std::ptrdiff_t>(n)};
    }

private:
    std::array<std::byte, kMaxDatagram> buf_{};
    PacketWriter w_;
};

PacketStatus validate(const std::vector<std::byte>& b, PacketView& v) {
    return validate_packet(b.data(), b.size(), v);
}

TEST(Parser, RoundTripsEveryMessageType) {
    auto bytes = Packet{}
                     .add(AddOrder{1, 11, 3, 10'050, 200, Side::Buy})
                     .add(OrderExecuted{2, 11, 50, 900})
                     .add(OrderCancel{3, 11, 25})
                     .add(OrderReplace{4, 11, 12, 10'060, 125})
                     .add(OrderDelete{5, 12})
                     .add(Trade{6, 3, 10'055, 10, Side::Sell, 901})
                     .bytes();

    PacketView v{};
    ASSERT_EQ(validate(bytes, v), PacketStatus::Ok);
    EXPECT_EQ(v.header.seq, 100u);
    EXPECT_EQ(v.header.session, 7u);
    EXPECT_EQ(v.header.count, 6u);

    Recorder r;
    std::vector<std::uint64_t> seqs;
    for_each_message(v, [&](std::uint64_t seq, const std::byte* p, std::uint16_t len) {
        seqs.push_back(seq);
        EXPECT_EQ(decode(p, len, r), DecodeStatus::Ok);
    });
    EXPECT_EQ(seqs, (std::vector<std::uint64_t>{100, 101, 102, 103, 104, 105}));

    ASSERT_EQ(r.adds.size(), 1u);
    EXPECT_EQ(r.adds[0].order_id, 11u);
    EXPECT_EQ(r.adds[0].instrument, 3u);
    EXPECT_EQ(r.adds[0].price, 10'050);
    EXPECT_EQ(r.adds[0].qty, 200u);
    EXPECT_EQ(r.adds[0].side, Side::Buy);
    ASSERT_EQ(r.execs.size(), 1u);
    EXPECT_EQ(r.execs[0].qty, 50u);
    EXPECT_EQ(r.execs[0].match_id, 900u);
    ASSERT_EQ(r.cancels.size(), 1u);
    EXPECT_EQ(r.cancels[0].qty, 25u);
    ASSERT_EQ(r.replaces.size(), 1u);
    EXPECT_EQ(r.replaces[0].new_order_id, 12u);
    EXPECT_EQ(r.replaces[0].price, 10'060);
    ASSERT_EQ(r.deletes.size(), 1u);
    EXPECT_EQ(r.deletes[0].order_id, 12u);
    ASSERT_EQ(r.trades.size(), 1u);
    EXPECT_EQ(r.trades[0].side, Side::Sell);
}

TEST(Parser, ControlPacketsCarryNoMessages) {
    std::array<std::byte, sizeof(PacketHeader)> buf{};
    PacketView v{};

    write_heartbeat(buf.data(), 1, 42);
    ASSERT_EQ(validate_packet(buf.data(), buf.size(), v), PacketStatus::Ok);
    EXPECT_TRUE(v.is_heartbeat());
    EXPECT_FALSE(v.carries_messages());

    write_end_of_session(buf.data(), 1, 42);
    ASSERT_EQ(validate_packet(buf.data(), buf.size(), v), PacketStatus::Ok);
    EXPECT_TRUE(v.is_end_of_session());

    write_unavailable(buf.data(), 1, 42, 9);
    ASSERT_EQ(validate_packet(buf.data(), buf.size(), v), PacketStatus::Ok);
    EXPECT_TRUE(v.is_unavailable());
    EXPECT_EQ(v.header.count, 9u);
}

TEST(Parser, RejectsShortPacket) {
    std::vector<std::byte> b(sizeof(PacketHeader) - 1);
    PacketView v{};
    EXPECT_EQ(validate(b, v), PacketStatus::TooShort);
}

TEST(Parser, RejectsWrongVersion) {
    auto b = Packet{}.add(OrderDelete{1, 1}).bytes();
    b[offsetof(PacketHeader, version)] = std::byte{2};
    PacketView v{};
    EXPECT_EQ(validate(b, v), PacketStatus::BadVersion);
}

TEST(Parser, RejectsTruncatedMessage) {
    auto b = Packet{}.add(AddOrder{}).bytes();
    b.pop_back();
    PacketView v{};
    EXPECT_EQ(validate(b, v), PacketStatus::Truncated);
}

TEST(Parser, RejectsCountLargerThanPayload) {
    auto b = Packet{}.add(OrderDelete{}).bytes();
    store(b.data() + offsetof(PacketHeader, count), std::uint16_t{2});
    PacketView v{};
    EXPECT_EQ(validate(b, v), PacketStatus::Truncated);
}

TEST(Parser, RejectsTrailingBytes) {
    auto b = Packet{}.add(OrderDelete{}).bytes();
    b.push_back(std::byte{0});
    PacketView v{};
    EXPECT_EQ(validate(b, v), PacketStatus::TrailingBytes);
}

TEST(Parser, RejectsImpossibleMessageLengths) {
    auto b = Packet{}.add(OrderDelete{}).bytes();
    PacketView v{};
    store(b.data() + sizeof(PacketHeader), std::uint16_t{2});
    EXPECT_EQ(validate(b, v), PacketStatus::BadMessageLength);
    store(b.data() + sizeof(PacketHeader), static_cast<std::uint16_t>(kMaxMessageSize + 1));
    EXPECT_EQ(validate(b, v), PacketStatus::BadMessageLength);
}

TEST(Parser, DecodeRejectsShortBodyAndUnknownType) {
    Recorder r;
    std::array<std::byte, kWireSize<AddOrder>> buf{};
    encode(AddOrder{}, buf.data());
    EXPECT_EQ(decode(buf.data(), kWireSize<AddOrder> - 1, r), DecodeStatus::BadLength);
    buf[kMessageTypeOffset] = std::byte{'?'};
    EXPECT_EQ(decode(buf.data(), kWireSize<AddOrder>, r), DecodeStatus::UnknownType);
    EXPECT_TRUE(r.adds.empty());
}

TEST(Parser, AcceptsLongerMessagesFromNewerVersions) {
    std::array<std::byte, kWireSize<OrderDelete> + 4> buf{};
    encode(OrderDelete{9, 77}, buf.data());
    store(buf.data(), static_cast<std::uint16_t>(buf.size()));

    std::array<std::byte, kMaxDatagram> pkt{};
    PacketWriter w(pkt.data(), pkt.size());
    w.begin(1, 1);
    ASSERT_TRUE(w.append_raw(buf.data(), buf.size()));
    const auto n = w.finish();

    PacketView v{};
    ASSERT_EQ(validate_packet(pkt.data(), n, v), PacketStatus::Ok);
    Recorder r;
    for_each_message(v, [&](std::uint64_t, const std::byte* p, std::uint16_t len) {
        EXPECT_EQ(decode(p, len, r), DecodeStatus::Ok);
    });
    ASSERT_EQ(r.deletes.size(), 1u);
    EXPECT_EQ(r.deletes[0].order_id, 77u);
}

TEST(PacketWriter, StopsAtCapacity) {
    std::array<std::byte, sizeof(PacketHeader) + 2 * kWireSize<AddOrder> + 10> buf{};
    PacketWriter w(buf.data(), buf.size());
    w.begin(1, 1);
    EXPECT_TRUE(w.append(AddOrder{}));
    EXPECT_TRUE(w.append(AddOrder{}));
    EXPECT_FALSE(w.append(AddOrder{}));
    EXPECT_EQ(w.count(), 2u);
}

}  // namespace
