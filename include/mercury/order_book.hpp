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

// One side as a price ladder: a dense array indexed by price - base, so add, cancel and execute
// touch one 16-byte cell. Books cluster around the touch, so the ladder stays small; a price
// outside it grows the array and re-centres. When the best level empties, the touch walks toward
// worse prices to the next occupied cell.
template <Side S>
class BookSide {
public:
    // false if price is further than kMaxTicks from the rest of the side.
    bool add(std::int64_t price, std::uint32_t qty) {
        if (!covers(price) && !fit(price)) [[unlikely]]
            return false;
        const std::size_t i = index(price);
        Cell& c = cells_[i];
        if (c.orders++ == 0) {
            ++occupied_;
            if (occupied_ == 1 || better_index(i, best_)) best_ = i;
        }
        c.qty += qty;
        return true;
    }

    // Removes qty shares at price; gone means the order left the book.
    bool reduce(std::int64_t price, std::uint32_t qty, bool gone) {
        if (!covers(price)) [[unlikely]]
            return false;
        const std::size_t i = index(price);
        Cell& c = cells_[i];
        if (c.orders == 0) [[unlikely]]
            return false;
        c.qty -= qty;
        if (gone && --c.orders == 0) {
            c.qty = 0;
            if (--occupied_ > 0 && i == best_) best_ = next_worse(i);
        }
        return true;
    }

    [[nodiscard]] std::optional<Level> best() const noexcept {
        if (occupied_ == 0) return std::nullopt;
        return level_at(best_);
    }

    [[nodiscard]] std::size_t depth() const noexcept { return occupied_; }

    // Level n counted from the touch (0 = best). Walks the ladder: for inspection, not the hot path.
    [[nodiscard]] Level level(std::size_t n) const noexcept {
        std::size_t i = best_;
        for (; n > 0; --n) i = next_worse(i);
        return level_at(i);
    }

    // Every level, worst to best.
    [[nodiscard]] std::vector<Level> levels() const {
        std::vector<Level> out;
        out.reserve(occupied_);
        for (std::size_t n = occupied_; n > 0; --n) out.push_back(level(n - 1));
        return out;
    }

private:
    struct Cell {
        std::uint64_t qty = 0;
        std::uint32_t orders = 0;
    };

    static constexpr std::size_t kInitialTicks = 256;
    static constexpr std::int64_t kMaxTicks = std::int64_t{1} << 20;

    [[nodiscard]] bool covers(std::int64_t price) const noexcept {
        return price >= base_ && static_cast<std::uint64_t>(price - base_) < cells_.size();
    }
    [[nodiscard]] std::size_t index(std::int64_t price) const noexcept {
        return static_cast<std::size_t>(price - base_);
    }
    [[nodiscard]] Level level_at(std::size_t i) const noexcept {
        return {base_ + static_cast<std::int64_t>(i), cells_[i].qty, cells_[i].orders};
    }
    static constexpr bool better_index(std::size_t a, std::size_t b) noexcept {
        return S == Side::Buy ? a > b : a < b;
    }
    [[nodiscard]] std::size_t next_worse(std::size_t i) const noexcept {
        do {
            i = S == Side::Buy ? i - 1 : i + 1;
        } while (cells_[i].orders == 0);
        return i;
    }

    bool fit(std::int64_t price) {
        if (cells_.empty()) {
            cells_.resize(kInitialTicks);
            base_ = price - static_cast<std::int64_t>(kInitialTicks / 2);
            return true;
        }
        if (price < base_ - kMaxTicks || price > base_ + kMaxTicks) return false;
        const std::int64_t lo = std::min(price, base_);
        const std::int64_t hi = std::max(price, base_ + static_cast<std::int64_t>(cells_.size()) - 1);
        std::size_t size = cells_.size();
        while (static_cast<std::int64_t>(size) < 2 * (hi - lo + 1)) size *= 2;
        const std::int64_t new_base = lo - (static_cast<std::int64_t>(size) - (hi - lo + 1)) / 2;
        std::vector<Cell> grown(size);
        std::copy(cells_.begin(), cells_.end(), grown.begin() + (base_ - new_base));
        best_ += static_cast<std::size_t>(base_ - new_base);
        cells_ = std::move(grown);
        base_ = new_base;
        return true;
    }

    std::vector<Cell> cells_;
    std::int64_t base_ = 0;
    std::size_t best_ = 0;
    std::size_t occupied_ = 0;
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
        if (!add_level(book(m.instrument), m.side, m.price, m.qty)) [[unlikely]] {
            orders_.erase(m.order_id);
            ++stats_.rejected;
        }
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
        if (!add_level(books_[old.instrument], old.side, m.price, m.qty)) [[unlikely]] {
            orders_.erase(m.new_order_id);
            ++stats_.rejected;
        }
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

    static bool add_level(InstrumentBook& b, Side side, std::int64_t price, std::uint32_t qty) {
        return side == Side::Buy ? b.bids.add(price, qty) : b.asks.add(price, qty);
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
