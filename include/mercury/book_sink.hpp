#pragma once

#include <cstddef>
#include <cstdint>

#include "mercury/order_book.hpp"
#include "mercury/parser.hpp"

namespace mercury {

// Sequencer sink that applies each delivered message to a MarketBook.
class BookSink {
public:
    explicit BookSink(MarketBook& book) noexcept : book_(book) {}

    MERCURY_ALWAYS_INLINE void on_message(std::uint64_t, const std::byte* p, std::uint16_t len) {
        if (decode(p, len, book_) != DecodeStatus::Ok) [[unlikely]]
            ++decode_errors_;
    }

    void on_loss(std::uint64_t lo, std::uint64_t hi) noexcept {
        lost_ += hi - lo;
        ++loss_events_;
    }

    [[nodiscard]] std::uint64_t decode_errors() const noexcept { return decode_errors_; }
    [[nodiscard]] std::uint64_t lost() const noexcept { return lost_; }
    [[nodiscard]] std::uint64_t loss_events() const noexcept { return loss_events_; }

private:
    MarketBook& book_;
    std::uint64_t decode_errors_ = 0;
    std::uint64_t lost_ = 0;
    std::uint64_t loss_events_ = 0;
};

}  // namespace mercury
