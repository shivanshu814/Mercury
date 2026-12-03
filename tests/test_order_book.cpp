#include <gtest/gtest.h>

#include <cstdint>
#include <map>
#include <unordered_map>
#include <vector>

#include "mercury/book_sink.hpp"
#include "mercury/order_book.hpp"
#include "mercury/order_map.hpp"
#include "mercury/sim/generator.hpp"
#include "mercury/sim/packetizer.hpp"
#include "mercury/sim/replay.hpp"
#include "mercury/sim/rng.hpp"

namespace {

using namespace mercury;

TEST(OrderMap, MatchesStdUnorderedMapUnderChurn) {
    OrderMap<std::uint64_t> m(4);
    std::unordered_map<std::uint64_t, std::uint64_t> ref;
    sim::Rng rng(1);
    for (int i = 0; i < 300'000; ++i) {
        const std::uint64_t k = 1 + rng.below(5'000);
        switch (rng.below(3)) {
            case 0: EXPECT_EQ(m.insert(k, k * 3), ref.emplace(k, k * 3).second); break;
            case 1: EXPECT_EQ(m.erase(k), ref.erase(k) == 1); break;
            default: {
                const auto* v = m.find(k);
                const auto it = ref.find(k);
                ASSERT_EQ(v != nullptr, it != ref.end());
                if (v) EXPECT_EQ(*v, it->second);
            }
        }
    }
    EXPECT_EQ(m.size(), ref.size());
    std::size_t seen = 0;
    m.for_each([&](std::uint64_t k, std::uint64_t v) {
        EXPECT_EQ(ref.at(k), v);
        ++seen;
    });
    EXPECT_EQ(seen, ref.size());
}

TEST(OrderMap, SequentialIdsAcrossGrowth) {
    OrderMap<std::uint32_t> m(1);
    for (std::uint64_t k = 1; k <= 100'000; ++k) ASSERT_TRUE(m.insert(k, static_cast<std::uint32_t>(k)));
    for (std::uint64_t k = 1; k <= 100'000; k += 2) ASSERT_TRUE(m.erase(k));
    for (std::uint64_t k = 1; k <= 100'000; ++k) {
        const auto* v = m.find(k);
        ASSERT_EQ(v != nullptr, k % 2 == 0) << k;
    }
    EXPECT_LE(m.size() * 2, m.capacity());
}

TEST(MarketBook, MaintainsLevelsThroughEveryMessageType) {
    MarketBook b;
    b.on(AddOrder{0, 1, 7, 100, 300, Side::Buy});
    b.on(AddOrder{0, 2, 7, 101, 200, Side::Buy});
    b.on(AddOrder{0, 3, 7, 101, 100, Side::Buy});
    b.on(AddOrder{0, 4, 7, 103, 500, Side::Sell});
    b.on(AddOrder{0, 5, 7, 102, 50, Side::Sell});

    const auto* book = b.instrument(7);
    ASSERT_NE(book, nullptr);
    EXPECT_EQ(book->bids.best(), (Level{101, 300, 2}));
    EXPECT_EQ(book->asks.best(), (Level{102, 50, 1}));
    EXPECT_EQ(book->bids.level(1), (Level{100, 300, 1}));

    b.on(OrderExecuted{0, 2, 150, 1});
    EXPECT_EQ(book->bids.best(), (Level{101, 150, 2}));
    b.on(OrderCancel{0, 3, 100});
    EXPECT_EQ(book->bids.best(), (Level{101, 50, 1}));
    b.on(OrderExecuted{0, 2, 50, 2});
    EXPECT_EQ(book->bids.best(), (Level{100, 300, 1}));

    b.on(OrderReplace{0, 5, 6, 104, 75});
    EXPECT_EQ(book->asks.best(), (Level{103, 500, 1}));
    EXPECT_EQ(book->asks.level(1), (Level{104, 75, 1}));

    b.on(OrderDelete{0, 4});
    EXPECT_EQ(book->asks.best(), (Level{104, 75, 1}));
    EXPECT_EQ(b.live_orders(), 2u);
    EXPECT_EQ(b.stats().unknown_orders, 0u);
}

TEST(MarketBook, CountsMessagesForUnknownOrdersInsteadOfApplyingThem) {
    MarketBook b;
    b.on(OrderExecuted{0, 99, 1, 1});
    b.on(OrderDelete{0, 98});
    b.on(OrderReplace{0, 97, 96, 10, 10});
    EXPECT_EQ(b.stats().unknown_orders, 3u);
    EXPECT_EQ(b.live_orders(), 0u);

    b.on(AddOrder{0, 1, 0, 10, 10, Side::Buy});
    b.on(AddOrder{0, 1, 0, 11, 10, Side::Buy});
    EXPECT_EQ(b.stats().duplicate_orders, 1u);
    b.on(AddOrder{0, 2, 0, 11, 10, static_cast<Side>('Z')});
    EXPECT_EQ(b.stats().rejected, 1u);
    b.on(AddOrder{0, 3, 0, 1'000'000'000'000'000, 10, Side::Buy});
    EXPECT_EQ(b.stats().rejected, 2u) << "a wild price must not grow the ladder without bound";
    EXPECT_EQ(b.live_orders(), 1u);
}

// Reference book on std::map, written for obviousness rather than speed.
struct RefBook {
    struct Order {
        std::uint32_t instrument;
        std::int64_t price;
        std::uint32_t qty;
        Side side;
    };
    std::map<std::uint64_t, Order> orders;
    std::map<std::tuple<std::uint32_t, char, std::int64_t>, Level> levels;

    void add(const Order& o, bool new_order) {
        auto& l = levels[{o.instrument, static_cast<char>(o.side), o.price}];
        l.price = o.price;
        l.qty += o.qty;
        l.orders += new_order;
    }
    void sub(const Order& o, std::uint32_t qty, bool gone) {
        const std::tuple<std::uint32_t, char, std::int64_t> key{o.instrument, static_cast<char>(o.side), o.price};
        auto& l = levels.at(key);
        l.qty -= qty;
        if (gone && --l.orders == 0) levels.erase(key);
    }
    void take(std::uint64_t id, std::uint32_t qty) {
        auto& o = orders.at(id);
        sub(o, qty, qty == o.qty);
        o.qty -= qty;
        if (o.qty == 0) orders.erase(id);
    }
    void on(const AddOrder& m) {
        orders[m.order_id] = {m.instrument, m.price, m.qty, m.side};
        add(orders[m.order_id], true);
    }
    void on(const OrderExecuted& m) { take(m.order_id, m.qty); }
    void on(const OrderCancel& m) { take(m.order_id, m.qty); }
    void on(const OrderDelete& m) {
        sub(orders.at(m.order_id), orders.at(m.order_id).qty, true);
        orders.erase(m.order_id);
    }
    void on(const OrderReplace& m) {
        Order o = orders.at(m.old_order_id);
        sub(o, o.qty, true);
        orders.erase(m.old_order_id);
        o.price = m.price;
        o.qty = m.qty;
        orders[m.new_order_id] = o;
        add(o, true);
    }
    void on(const Trade&) {}
};

TEST(MarketBook, LadderGrowsAndRecentresBothWays) {
    MarketBook b;
    std::uint64_t id = 1;
    for (std::int64_t p : {1'000, 5'000, 200, 9'000, 1'000}) b.on(AddOrder{0, id++, 0, p, 1, Side::Sell});
    const auto* ib = b.instrument(0);
    EXPECT_EQ(ib->asks.depth(), 4u);
    EXPECT_EQ(ib->asks.best()->price, 200);
    EXPECT_EQ(ib->asks.level(1), (Level{1'000, 2, 2}));
    EXPECT_EQ(ib->asks.level(3).price, 9'000);
    b.on(OrderDelete{0, 3});
    EXPECT_EQ(ib->asks.best(), (Level{1'000, 2, 2}));
}

TEST(MarketBook, AgreesWithAReferenceBookOnGeneratedFlow) {
    const auto j = sim::generate({.seed = 17, .messages = 200'000, .instruments = 16, .target_live_orders = 5'000});
    MarketBook book;
    RefBook ref;
    for (std::uint64_t s = 1; s <= j.size(); ++s) {
        ASSERT_EQ(decode(j.data(s), j.length(s), book), DecodeStatus::Ok);
        decode(j.data(s), j.length(s), ref);
    }
    EXPECT_EQ(book.live_orders(), ref.orders.size());
    EXPECT_EQ(book.stats().unknown_orders + book.stats().rejected + book.stats().duplicate_orders, 0u);

    std::size_t levels = 0;
    for (std::uint32_t i = 0; i < book.instruments(); ++i) {
        const auto* ib = book.instrument(i);
        for (std::size_t n = 0; n < ib->bids.depth(); ++n, ++levels) {
            const Level l = ib->bids.level(n);
            EXPECT_EQ(l, ref.levels.at({i, 'B', l.price}));
            if (n > 0) EXPECT_LT(l.price, ib->bids.level(n - 1).price);
        }
        for (std::size_t n = 0; n < ib->asks.depth(); ++n, ++levels) {
            const Level l = ib->asks.level(n);
            EXPECT_EQ(l, ref.levels.at({i, 'S', l.price}));
            if (n > 0) EXPECT_GT(l.price, ib->asks.level(n - 1).price);
        }
    }
    EXPECT_EQ(levels, ref.levels.size());
}

TEST(MarketBook, RecoveredFeedBuildsTheSameBookAsACleanOne) {
    const auto j = sim::generate({.seed = 4, .messages = 100'000, .target_live_orders = 3'000});
    const auto ps = sim::packetize(j, {});

    MarketBook clean;
    for (std::uint64_t s = 1; s <= j.size(); ++s) decode(j.data(s), j.length(s), clean);

    MarketBook book;
    BookSink sink(book);
    sim::ReplayConfig cfg;
    cfg.impairment = {.loss = 0.03, .burst_enter = 0.001, .burst_exit = 0.1, .duplicate = 0.02, .reorder = 0.05};
    const auto r = sim::replay(j, ps, cfg, sink);

    ASSERT_TRUE(r.complete);
    EXPECT_GT(r.sequencer.recovered, 0u);
    EXPECT_EQ(sink.decode_errors(), 0u);
    EXPECT_EQ(sink.lost(), 0u);
    EXPECT_EQ(book.checksum(), clean.checksum());
    EXPECT_EQ(book.live_orders(), clean.live_orders());
}

}  // namespace
