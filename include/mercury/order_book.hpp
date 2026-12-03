#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "mercury/config.hpp"
#include "mercury/digest.hpp"
#include "mercury/order_map.hpp"
#include "mercury/protocol.hpp"

namespace mercury {

struct Level {
    std::int64_t price;
    std::uint64_t qty;
    std::uint32_t orders;

    friend bool operator==(const Level&, const Level&) = default;
};

// Price levels of one side, sorted worst to best so the touch is at the back: most activity is
// near the top, where inserts and erases move nothing.
template <Side S>
class BookSide {
public:
    void add(std::int64_t price, std::uint32_t qty) {
        const auto i = position(price);
        if (i < levels_.size() && levels_[i].price == price) {
            levels_[i].qty += qty;
            ++levels_[i].orders;
        } else {
            levels_.insert(levels_.begin() + static_cast<std::ptrdiff_t>(i), Level{price, qty, 1});
        }
    }

    // Removes qty shares at price; gone means the order left the book.
    bool reduce(std::int64_t price, std::uint32_t qty, bool gone) {
        const auto i = position(price);
        if (i >= levels_.size() || levels_[i].price != price) [[unlikely]]
            return false;
        Level& l = levels_[i];
        l.qty -= qty;
        if (gone && --l.orders == 0) levels_.erase(levels_.begin() + static_cast<std::ptrdiff_t>(i));
        return true;
    }

    [[nodiscard]] std::optional<Level> best() const noexcept {
        if (levels_.empty()) return std::nullopt;
        return levels_.back();
    }

    // Level n counted from the touch (0 = best).
    [[nodiscard]] const Level& level(std::size_t n) const noexcept { return levels_[levels_.size() - 1 - n]; }
    [[nodiscard]] std::size_t depth() const noexcept { return levels_.size(); }
    [[nodiscard]] const std::vector<Level>& levels() const noexcept { return levels_; }

private:
    static constexpr bool worse(std::int64_t a, std::int64_t b) noexcept {
        return S == Side::Buy ? a < b : a > b;
    }

    // Index of the level at price, or where it would go.
    [[nodiscard]] MERCURY_ALWAYS_INLINE std::size_t position(std::int64_t price) const noexcept {
        std::size_t i = levels_.size();
        for (std::size_t n = 0; n < 8 && i > 0; ++n, --i) {
            if (!worse(price, levels_[i - 1].price)) return levels_[i - 1].price == price ? i - 1 : i;
        }
        if (i == 0) return 0;
        const auto it = std::lower_bound(levels_.begin(), levels_.begin() + static_cast<std::ptrdiff_t>(i), price,
                                         [](const Level& l, std::int64_t p) { return worse(l.price, p); });
        return static_cast<std::size_t>(it - levels_.begin());
    }

    std::vector<Level> levels_;
};

struct InstrumentBook {
    BookSide<Side::Buy> bids;
    BookSide<Side::Sell> asks;
};

struct BookStats {
    std::uint64_t adds = 0;
    std::uint64_t executions = 0;
    std::uint64_t cancels = 0;
    std::uint64_t deletes = 0;
    std::uint64_t replaces = 0;
    std::uint64_t trades = 0;
    std::uint64_t unknown_orders = 0;
    std::uint64_t duplicate_orders = 0;
    std::uint64_t rejected = 0;
};

// Order-by-order book for every instrument. A message naming an order it does not know (possible
// only after reported loss) is counted and ignored rather than trusted.
class MarketBook {
public:
    static constexpr std::uint32_t kMaxInstruments = 1u << 16;

    explicit MarketBook(std::size_t expected_orders = 1 << 16) : orders_(expected_orders) {}

    void on(const AddOrder& m) {
        ++stats_.adds;
        if (m.instrument >= kMaxInstruments || m.qty == 0 || !valid(m.side)) [[unlikely]] {
            ++stats_.rejected;
            return;
        }
        if (!orders_.insert(m.order_id, Order{m.price, m.instrument, m.qty, m.side})) [[unlikely]] {
            ++stats_.duplicate_orders;
            return;
        }
        add_level(book(m.instrument), m.side, m.price, m.qty);
    }

    void on(const OrderExecuted& m) {
        ++stats_.executions;
        take(m.order_id, m.qty);
    }

    void on(const OrderCancel& m) {
        ++stats_.cancels;
        take(m.order_id, m.qty);
    }

    void on(const OrderDelete& m) {
        ++stats_.deletes;
        Order* o = orders_.find(m.order_id);
        if (!o) [[unlikely]] {
            ++stats_.unknown_orders;
            return;
        }
        remove_level(*o, o->qty, true);
        orders_.erase(m.order_id);
    }

    void on(const OrderReplace& m) {
        ++stats_.replaces;
        Order* o = orders_.find(m.old_order_id);
        if (!o) [[unlikely]] {
            ++stats_.unknown_orders;
            return;
        }
        const Order old = *o;
        remove_level(old, old.qty, true);
        orders_.erase(m.old_order_id);
        if (m.qty == 0) return;
        if (!orders_.insert(m.new_order_id, Order{m.price, old.instrument, m.qty, old.side})) [[unlikely]] {
            ++stats_.duplicate_orders;
            return;
        }
        add_level(books_[old.instrument], old.side, m.price, m.qty);
    }

    void on(const Trade&) { ++stats_.trades; }

    [[nodiscard]] const InstrumentBook* instrument(std::uint32_t id) const noexcept {
        return id < books_.size() ? &books_[id] : nullptr;
    }
    [[nodiscard]] std::size_t instruments() const noexcept { return books_.size(); }
    [[nodiscard]] std::size_t live_orders() const noexcept { return orders_.size(); }
    [[nodiscard]] const BookStats& stats() const noexcept { return stats_; }

    // Hash of every level of every book; two books agree iff their checksums do (with high probability).
    [[nodiscard]] std::uint64_t checksum() const noexcept {
        Digest d;
        for (std::uint32_t i = 0; i < books_.size(); ++i) {
            hash_side(d, i, 'B', books_[i].bids.levels());
            hash_side(d, i, 'S', books_[i].asks.levels());
        }
        const std::uint64_t n = orders_.size();
        d.add(n, nullptr, 0);
        return d.value();
    }

private:
    struct Order {
        std::int64_t price;
        std::uint32_t instrument;
        std::uint32_t qty;
        Side side;
    };

    static constexpr bool valid(Side s) noexcept { return s == Side::Buy || s == Side::Sell; }

    InstrumentBook& book(std::uint32_t id) {
        if (id >= books_.size()) [[unlikely]]
            books_.resize(id + 1);
        return books_[id];
    }

    static void add_level(InstrumentBook& b, Side side, std::int64_t price, std::uint32_t qty) {
        if (side == Side::Buy) b.bids.add(price, qty);
        else b.asks.add(price, qty);
    }

    void remove_level(const Order& o, std::uint32_t qty, bool gone) {
        InstrumentBook& b = books_[o.instrument];
        const bool ok = o.side == Side::Buy ? b.bids.reduce(o.price, qty, gone) : b.asks.reduce(o.price, qty, gone);
        if (!ok) [[unlikely]]
            ++stats_.rejected;
    }

    void take(std::uint64_t id, std::uint32_t qty) {
        Order* o = orders_.find(id);
        if (!o) [[unlikely]] {
            ++stats_.unknown_orders;
            return;
        }
        qty = std::min(qty, o->qty);
        o->qty -= qty;
        const bool gone = o->qty == 0;
        remove_level(*o, qty, gone);
        if (gone) orders_.erase(id);
    }

    static void hash_side(Digest& d, std::uint32_t instrument, char side, const std::vector<Level>& levels) {
        for (const Level& l : levels) {
            const std::uint64_t words[3] = {static_cast<std::uint64_t>(l.price), l.qty,
                                           (std::uint64_t{instrument} << 32) | l.orders};
            d.add(static_cast<std::uint64_t>(side), reinterpret_cast<const std::byte*>(words), sizeof words);
        }
    }

    OrderMap<Order> orders_;
    std::vector<InstrumentBook> books_;
    BookStats stats_;
};

}  // namespace mercury
