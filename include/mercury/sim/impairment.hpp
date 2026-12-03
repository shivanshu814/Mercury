#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "mercury/sim/rng.hpp"

namespace mercury::sim {

struct Impairment {
    double loss = 0.0;
    double burst_enter = 0.0;
    double burst_exit = 0.25;
    double duplicate = 0.0;
    double reorder = 0.0;
    std::uint32_t reorder_depth = 16;
    std::uint64_t seed = 7;
};

struct ImpairmentStats {
    std::uint64_t sent = 0;
    std::uint64_t dropped = 0;
    std::uint64_t duplicated = 0;
    std::uint64_t reordered = 0;
};

// Gilbert-Elliott loss (independent drops plus bursts where every packet is lost), duplicates and
// reordering. Works on packet indices; the caller owns the bytes.
class Impairer {
public:
    explicit Impairer(const Impairment& cfg) : cfg_(cfg), rng_(cfg.seed) {}

    template <class Emit>
    void push(std::size_t packet, Emit&& emit) {
        ++tick_;
        release(emit, false);

        if (lost()) {
            ++stats_.dropped;
            return;
        }
        if (rng_.chance(cfg_.reorder)) {
            hold(packet);
            ++stats_.reordered;
        } else {
            out(packet, emit);
        }
        if (rng_.chance(cfg_.duplicate)) {
            hold(packet);
            ++stats_.duplicated;
        }
    }

    template <class Emit>
    void flush(Emit&& emit) {
        release(emit, true);
    }

    [[nodiscard]] const ImpairmentStats& stats() const noexcept { return stats_; }

private:
    struct Held {
        std::uint64_t due;
        std::size_t packet;
    };

    bool lost() {
        if (bad_) {
            if (rng_.chance(cfg_.burst_exit)) bad_ = false;
            return true;
        }
        if (rng_.chance(cfg_.burst_enter)) {
            bad_ = true;
            return true;
        }
        return rng_.chance(cfg_.loss);
    }

    void hold(std::size_t packet) {
        held_.push_back({tick_ + 1 + rng_.below(std::max<std::uint32_t>(1, cfg_.reorder_depth)), packet});
    }

    template <class Emit>
    void out(std::size_t packet, Emit& emit) {
        ++stats_.sent;
        emit(packet);
    }

    template <class Emit>
    void release(Emit& emit, bool all) {
        std::size_t keep = 0;
        for (std::size_t i = 0; i < held_.size(); ++i) {
            if (all || held_[i].due <= tick_) {
                out(held_[i].packet, emit);
            } else {
                held_[keep++] = held_[i];
            }
        }
        held_.resize(keep);
    }

    Impairment cfg_;
    Rng rng_;
    std::vector<Held> held_;
    std::uint64_t tick_ = 0;
    bool bad_ = false;
    ImpairmentStats stats_;
};

}  // namespace mercury::sim
