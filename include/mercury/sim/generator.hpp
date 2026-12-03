#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "mercury/protocol.hpp"
#include "mercury/sim/journal.hpp"
#include "mercury/sim/rng.hpp"

namespace mercury::sim {

struct GeneratorConfig {
    std::uint64_t seed = 1;
    std::uint64_t messages = 1'000'000;
    std::uint32_t instruments = 64;
    std::uint32_t target_live_orders = 20'000;
    std::int64_t start_price = 10'000;
};

// Order flow that is always valid against the book it builds: every execute, cancel, delete and
// replace names a live order, so any divergence downstream is the handler's fault.
class OrderFlow {
public:
    explicit OrderFlow(const GeneratorConfig& cfg)
        : cfg_(cfg), rng_(cfg.seed), mid_(cfg.instruments, cfg.start_price) {
        live_.reserve(cfg.target_live_orders * 2);
    }

    void step(Journal& j) {
        ts_ += 20 + rng_.below(400);
        const auto r = rng_.below(100);
        const bool starving = live_.size() < cfg_.target_live_orders / 4;
        const bool crowded = live_.size() > cfg_.target_live_orders;

        if (live_.empty() || starving || (!crowded && r < 46)) {
            add(j);
        } else if (r < 66) {
            remove(j);
        } else if (r < 76) {
            cancel(j);
        } else if (r < 90) {
            execute(j);
        } else if (r < 96) {
            replace(j);
        } else {
            trade(j);
        }
    }

private:
    struct Live {
        std::uint64_t id;
        std::int64_t price;
        std::uint32_t instrument;
        std::uint32_t qty;
        Side side;
    };

    std::size_t pick() { return static_cast<std::size_t>(rng_.below(live_.size())); }

    void forget(std::size_t i) {
        live_[i] = live_.back();
        live_.pop_back();
    }

    std::int64_t price_for(std::uint32_t instrument, Side side) {
        auto& mid = mid_[instrument];
        if (rng_.chance(0.05)) mid += rng_.chance(0.5) ? 1 : -1;
        std::int64_t depth = 1;
        while (depth < 40 && rng_.chance(0.6)) ++depth;
        return side == Side::Buy ? mid - depth : mid + depth;
    }

    std::uint32_t lot() { return static_cast<std::uint32_t>(100 * (1 + rng_.below(10))); }

    void add(Journal& j) {
        const auto instrument = static_cast<std::uint32_t>(rng_.below(cfg_.instruments));
        const Side side = rng_.chance(0.5) ? Side::Buy : Side::Sell;
        const Live o{next_id_++, price_for(instrument, side), instrument, lot(), side};
        live_.push_back(o);
        j.append(AddOrder{ts_, o.id, o.instrument, o.price, o.qty, o.side});
    }

    void remove(Journal& j) {
        const auto i = pick();
        j.append(OrderDelete{ts_, live_[i].id});
        forget(i);
    }

    void cancel(Journal& j) {
        const auto i = pick();
        auto& o = live_[i];
        if (o.qty <= 1) return remove(j);
        const auto qty = static_cast<std::uint32_t>(1 + rng_.below(o.qty - 1));
        o.qty -= qty;
        j.append(OrderCancel{ts_, o.id, qty});
    }

    void execute(Journal& j) {
        const auto i = pick();
        auto& o = live_[i];
        const auto qty = static_cast<std::uint32_t>(1 + rng_.below(o.qty));
        j.append(OrderExecuted{ts_, o.id, qty, next_match_++});
        o.qty -= qty;
        if (o.qty == 0) forget(i);
    }

    void replace(Journal& j) {
        const auto i = pick();
        auto& o = live_[i];
        const std::uint64_t new_id = next_id_++;
        const std::int64_t price = price_for(o.instrument, o.side);
        const std::uint32_t qty = lot();
        j.append(OrderReplace{ts_, o.id, new_id, price, qty});
        o.id = new_id;
        o.price = price;
        o.qty = qty;
    }

    void trade(Journal& j) {
        const auto instrument = static_cast<std::uint32_t>(rng_.below(cfg_.instruments));
        const Side side = rng_.chance(0.5) ? Side::Buy : Side::Sell;
        j.append(Trade{ts_, instrument, mid_[instrument], lot(), side, next_match_++});
    }

    GeneratorConfig cfg_;
    Rng rng_;
    std::vector<std::int64_t> mid_;
    std::vector<Live> live_;
    std::uint64_t ts_ = 0;
    std::uint64_t next_id_ = 1;
    std::uint64_t next_match_ = 1;
};

inline Journal generate(const GeneratorConfig& cfg) {
    Journal j;
    j.reserve(cfg.messages);
    OrderFlow flow(cfg);
    while (j.size() < cfg.messages) flow.step(j);
    return j;
}

}  // namespace mercury::sim
