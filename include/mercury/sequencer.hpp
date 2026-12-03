#pragma once

#include <algorithm>
#include <bit>
#include <cassert>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <limits>
#include <vector>

#include "mercury/config.hpp"
#include "mercury/parser.hpp"
#include "mercury/protocol.hpp"

namespace mercury {

struct SequencerConfig {
    std::uint32_t session = 0;
    std::uint64_t first_seq = 1;
    std::size_t window = std::size_t{1} << 16;
    std::uint64_t gap_timeout_ns = 100'000;
    std::uint64_t request_timeout_ns = 10'000'000;
    std::uint64_t min_request_timeout_ns = 1'000'000;
    std::uint64_t max_request_timeout_ns = 1'000'000'000;
    std::uint32_t max_request = 16'384;
    std::uint32_t max_retries = 10;
};

struct SequencerStats {
    std::uint64_t packets = 0;
    std::uint64_t recovery_packets = 0;
    std::uint64_t bad_packets = 0;
    std::uint64_t foreign_packets = 0;
    std::uint64_t delivered = 0;
    std::uint64_t duplicates = 0;
    std::uint64_t buffered = 0;
    std::uint64_t overflow = 0;
    std::uint64_t recovered = 0;
    std::uint64_t lost = 0;
    std::uint64_t gaps = 0;
    std::uint64_t requests = 0;
    std::uint64_t retries = 0;
    std::uint64_t max_depth = 0;
};

enum class Source : std::uint8_t { Live, Recovery };

template <class S>
concept SequencerSink = requires(S& s, std::uint64_t seq, const std::byte* p, std::uint16_t len) {
    s.on_message(seq, p, len);
    s.on_loss(seq, seq);
};

template <class R>
concept RecoveryChannel = requires(R& r, std::uint64_t seq, std::uint32_t n) {
    { r.request(seq, n) } -> std::convertible_to<bool>;
};

// Turns a lossy, duplicated, reordered packet stream into each message exactly once, in sequence
// order. See docs/MERCURY_DESIGN.md for the invariants.
template <SequencerSink Sink, RecoveryChannel Recovery>
class Sequencer {
public:
    Sequencer(const SequencerConfig& cfg, Sink& sink, Recovery& recovery)
        : cfg_(cfg),
          sink_(sink),
          recovery_(recovery),
          ring_(cfg.window),
          mask_(cfg.window - 1),
          next_(cfg.first_seq),
          high_(cfg.first_seq),
          frontier_(cfg.first_seq) {
        assert(std::has_single_bit(cfg.window));
        assert(cfg.max_request > 0);
        assert(cfg.first_seq > 0);
    }

    PacketStatus on_packet(const std::byte* data, std::size_t len, std::uint64_t now_ns,
                           Source src = Source::Live) {
        PacketView v;
        const auto st = validate_packet(data, len, v);
        if (st != PacketStatus::Ok) [[unlikely]] {
            ++stats_.bad_packets;
            return st;
        }
        if (cfg_.session != 0 && v.header.session != cfg_.session) [[unlikely]] {
            ++stats_.foreign_packets;
            return st;
        }
        ++(src == Source::Live ? stats_.packets : stats_.recovery_packets);

        if (v.carries_messages() && v.header.seq == next_ && high_ == next_) [[likely]] {
            for_each_message(v, [this](std::uint64_t s, const std::byte* p, std::uint16_t n) { deliver(s, p, n); });
            high_ = next_;
            if (src == Source::Recovery) stats_.recovered += v.header.count;
            return st;
        }
        slow_path(v, now_ns, src);
        return st;
    }

    void poll(std::uint64_t now_ns) {
        if (high_ > next_) [[unlikely]]
            service(now_ns, true);
    }

    [[nodiscard]] std::uint64_t next_seq() const noexcept { return next_; }
    [[nodiscard]] std::uint64_t high_seq() const noexcept { return high_; }
    [[nodiscard]] std::uint64_t depth() const noexcept { return high_ - next_; }
    [[nodiscard]] bool in_gap() const noexcept { return high_ > next_; }
    [[nodiscard]] bool done() const noexcept { return end_ != 0 && next_ >= end_; }
    [[nodiscard]] std::size_t open_holes() const noexcept { return holes_.size(); }
    [[nodiscard]] std::uint64_t srtt_ns() const noexcept { return srtt_; }

    // Retransmission timeout (RFC 6298 style): smoothed RTT + 4 x deviation, clamped; the configured
    // request_timeout_ns until the first sample.
    [[nodiscard]] std::uint64_t rto_ns() const noexcept {
        const std::uint64_t rto = srtt_ == 0 ? cfg_.request_timeout_ns : srtt_ + 4 * rttvar_;
        return std::clamp(rto, cfg_.min_request_timeout_ns, cfg_.max_request_timeout_ns);
    }
    [[nodiscard]] const SequencerStats& stats() const noexcept { return stats_; }

private:
    struct alignas(kCacheLine) Slot {
        std::uint64_t seq = std::numeric_limits<std::uint64_t>::max();
        std::uint16_t len = 0;
        std::byte data[kMaxMessageSize];
    };
    static_assert(sizeof(Slot) == kCacheLine);

    struct Hole {
        std::uint64_t lo;
        std::uint64_t hi;
        std::uint64_t seen_ns;
        std::uint64_t sent_ns = 0;
        std::uint32_t attempts = 0;
        bool sampled = false;
    };

    struct Range {
        std::uint64_t lo;
        std::uint64_t hi;
    };

    MERCURY_ALWAYS_INLINE void deliver(std::uint64_t seq, const std::byte* p, std::uint16_t len) {
        sink_.on_message(seq, p, len);
        ++next_;
        ++stats_.delivered;
    }

    void slow_path(const PacketView& v, std::uint64_t now_ns, Source src) {
        if (v.carries_messages()) {
            if (src == Source::Recovery) sample_rtt(v.header.seq, now_ns);
            on_messages(v, now_ns, src);
        } else if (v.is_unavailable()) {
            on_unavailable(v.header.seq, v.header.seq + v.header.count, now_ns);
        } else {
            if (v.is_end_of_session()) end_ = v.header.seq;
            extend(v.header.seq, now_ns);
        }
        drain();
        service(now_ns, false);
    }

    // Invariant: every seq in [next_, high_) is buffered in the ring, inside a hole, or inside a
    // dead range. Holes are opened only at high_, so they stay sorted by both seq and age.
    void extend(std::uint64_t end, std::uint64_t now_ns) {
        if (end <= high_) return;
        open_hole(high_, end, now_ns);
        high_ = end;
    }

    void open_hole(std::uint64_t lo, std::uint64_t hi, std::uint64_t now_ns) {
        if (lo >= hi) return;
        // Extending a hole nobody has asked for yet keeps one request where there would be many. A
        // requested hole is never extended: its attempt count must describe all of it.
        if (!holes_.empty() && holes_.back().hi == lo && holes_.back().attempts == 0) {
            holes_.back().hi = hi;
            return;
        }
        holes_.push_back({lo, hi, now_ns});
        ++stats_.gaps;
    }

    void on_messages(const PacketView& v, std::uint64_t now_ns, Source src) {
        const std::uint64_t first = v.header.seq;
        const std::uint64_t end = first + v.header.count;
        if (end <= next_) {
            stats_.duplicates += v.header.count;
            return;
        }
        const std::uint64_t accepted_before = stats_.delivered + stats_.buffered;
        const std::uint64_t old_high = high_;
        const std::uint64_t old_next = next_;

        if (first > old_high) open_hole(old_high, first, now_ns);
        for_each_message(v, [this](std::uint64_t s, const std::byte* p, std::uint16_t n) { accept(s, p, n); });
        // Messages past the ring were seen but not kept: in new territory they need a hole of their own.
        if (first > old_next) open_hole(std::max({first, old_high, old_next + ring_.size()}), end, now_ns);
        high_ = std::max(high_, end);

        if (src == Source::Recovery) stats_.recovered += stats_.delivered + stats_.buffered - accepted_before;
    }

    MERCURY_ALWAYS_INLINE void accept(std::uint64_t s, const std::byte* p, std::uint16_t len) {
        if (s == next_) {
            deliver(s, p, len);
        } else if (s < next_) {
            ++stats_.duplicates;
        } else if (s - next_ >= ring_.size()) {
            ++stats_.overflow;
        } else {
            Slot& slot = ring_[s & mask_];
            if (slot.seq == s) {
                ++stats_.duplicates;
                return;
            }
            slot.seq = s;
            slot.len = len;
            std::memcpy(slot.data, p, len);
            ++stats_.buffered;
        }
    }

    void drain() {
        for (;;) {
            while (next_ < high_) {
                const Slot& slot = ring_[next_ & mask_];
                if (slot.seq != next_) break;
                deliver(next_, slot.data, slot.len);
            }
            while (!dead_.empty() && dead_.front().hi <= next_) dead_.erase(dead_.begin());
            if (dead_.empty() || next_ >= high_ || dead_.front().lo > next_) return;
            skip_missing(dead_.front().hi);
        }
    }

    [[nodiscard]] bool present(std::uint64_t s) const noexcept {
        return s - next_ < ring_.size() && ring_[s & mask_].seq == s;
    }

    // Declares [next_, first buffered message before limit) lost. The caller drains afterwards.
    void skip_missing(std::uint64_t limit) {
        std::uint64_t end = next_ + 1;
        while (end < limit && !present(end)) ++end;
        stats_.lost += end - next_;
        sink_.on_loss(next_, end);
        next_ = end;
    }

    void on_unavailable(std::uint64_t lo, std::uint64_t hi, std::uint64_t now_ns) {
        if (hi <= next_) return;
        extend(hi, now_ns);
        const auto at = std::lower_bound(dead_.begin(), dead_.end(), lo,
                                         [](const Range& r, std::uint64_t v) { return r.lo < v; });
        dead_.insert(at, {lo, hi});
    }

    void pop_closed_holes() {
        while (!holes_.empty() && holes_.front().hi <= next_) {
            holes_.pop_front();
            if (cursor_ > 0) --cursor_;
        }
    }

    void service(std::uint64_t now_ns, bool check_retries) {
        stats_.max_depth = std::max(stats_.max_depth, high_ - next_);
        pop_closed_holes();
        if (holes_.empty()) return;

        if (check_retries && now_ns >= next_retry_check_) {
            next_retry_check_ = now_ns + rto_ns() / 4;
            if (retry_or_abandon(now_ns)) return;
        }

        // First requests go out in seq order, never past the ring: a reply we cannot keep is wasted.
        const bool pressure = high_ - next_ >= ring_.size() / 2;
        const std::uint64_t limit = next_ + ring_.size();
        frontier_ = std::max(frontier_, next_);
        while (cursor_ < holes_.size()) {
            Hole& h = holes_[cursor_];
            if (!pressure && now_ns - h.seen_ns < cfg_.gap_timeout_ns) break;
            const std::uint64_t lo = std::max(h.lo, frontier_);
            const std::uint64_t hi = std::min(h.hi, limit);
            if (lo >= hi || (hi < h.hi && hi - lo < ring_.size() / 8)) break;
            if (hi < h.hi) {
                // Split at the ring's edge so the part sent now and the part sent later keep their
                // own attempt counts.
                const Hole rest{hi, h.hi, h.seen_ns};
                h.hi = hi;
                holes_.insert(holes_.begin() + static_cast<std::ptrdiff_t>(cursor_ + 1), rest);
            }
            Hole& sent = holes_[cursor_];
            request_missing(lo, hi);
            sent.sent_ns = now_ns;
            sent.attempts = 1;
            frontier_ = hi;
            ++cursor_;
        }
    }

    // Karn's rule: only a first attempt gives an unambiguous sample. A busy server shows up as a
    // growing RTT, so it is waited for rather than flooded with duplicate requests.
    void sample_rtt(std::uint64_t seq, std::uint64_t now_ns) {
        auto it = std::upper_bound(holes_.begin(), holes_.end(), seq,
                                   [](std::uint64_t s, const Hole& h) { return s < h.lo; });
        if (it == holes_.begin()) return;
        Hole& h = *--it;
        if (seq >= h.hi || h.attempts != 1 || h.sampled) return;
        h.sampled = true;
        const std::uint64_t r = std::max<std::uint64_t>(now_ns - h.sent_ns, 1);
        if (srtt_ == 0) {
            srtt_ = r;
            rttvar_ = r / 2;
        } else {
            const std::uint64_t err = r > srtt_ ? r - srtt_ : srtt_ - r;
            rttvar_ = (3 * rttvar_ + err) / 4;
            srtt_ = (7 * srtt_ + r) / 8;
        }
    }

    // Returns true if it gave up on the oldest hole. Each retry doubles the hole's timeout, except
    // for the oldest hole while the ring is half full: it blocks all delivery, so waiting costs more
    // than a duplicate request.
    bool retry_or_abandon(std::uint64_t now_ns) {
        const std::uint64_t rto = rto_ns();
        const bool pressure = high_ - next_ >= ring_.size() / 2;
        const std::size_t sent = std::min(cursor_ + 1, holes_.size());
        for (std::size_t i = 0; i < sent; ++i) {
            Hole& h = holes_[i];
            if (h.attempts == 0) continue;
            const std::uint32_t backoff = i == 0 && pressure ? 0 : std::min<std::uint32_t>(h.attempts - 1, 20);
            const std::uint64_t timeout = std::min(rto << backoff, cfg_.max_request_timeout_ns);
            if (now_ns - h.sent_ns < timeout) continue;
            if (h.attempts <= cfg_.max_retries) {
                const std::uint64_t lo = std::max(h.lo, next_);
                const std::uint64_t hi = std::min(h.hi, frontier_);
                if (lo < hi && request_missing(lo, hi)) ++stats_.retries;
                h.sent_ns = now_ns;
                ++h.attempts;
            } else if (i == 0 && h.lo <= next_) {
                give_up_front();
                return true;
            }
        }
        return false;
    }

    // Only what was actually requested: the hole may have grown past the frontier since.
    void give_up_front() {
        const std::uint64_t hi = std::min(holes_.front().hi, frontier_);
        while (next_ < hi && next_ < high_) {
            skip_missing(hi);
            drain();
        }
        pop_closed_holes();
    }

    bool request_missing(std::uint64_t lo, std::uint64_t hi) {
        bool any = false;
        std::uint64_t s = lo;
        while (s < hi) {
            if (present(s)) {
                ++s;
                continue;
            }
            std::uint64_t e = s + 1;
            while (e < hi && e - s < cfg_.max_request && !present(e)) ++e;
            ++stats_.requests;
            (void)recovery_.request(s, static_cast<std::uint32_t>(e - s));
            any = true;
            s = e;
        }
        return any;
    }

    SequencerConfig cfg_;
    Sink& sink_;
    Recovery& recovery_;
    std::vector<Slot> ring_;
    std::uint64_t mask_;
    std::uint64_t next_;
    std::uint64_t high_;
    std::uint64_t end_ = 0;

    std::deque<Hole> holes_;
    std::size_t cursor_ = 0;
    std::uint64_t frontier_;
    std::vector<Range> dead_;
    std::uint64_t next_retry_check_ = 0;
    std::uint64_t srtt_ = 0;
    std::uint64_t rttvar_ = 0;

    SequencerStats stats_;
};

}  // namespace mercury
