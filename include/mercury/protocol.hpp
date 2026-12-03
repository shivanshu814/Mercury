#pragma once

#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <tuple>
#include <type_traits>

#include "mercury/config.hpp"

namespace mercury {

static_assert(std::endian::native == std::endian::little,
              "the wire format is little-endian; big-endian hosts need byte swaps");

inline constexpr std::uint8_t kProtocolVersion = 1;
inline constexpr std::uint16_t kEndOfSession = 0xFFFF;
inline constexpr std::size_t kMaxDatagram = 1472;
inline constexpr std::size_t kMaxMessageSize = 48;

enum PacketFlags : std::uint8_t {
    kFlagNone = 0,
    kFlagUnavailable = 1,
};

enum class Side : std::uint8_t { Buy = 'B', Sell = 'S' };

template <class T>
[[nodiscard]] MERCURY_ALWAYS_INLINE T load(const std::byte* p) noexcept {
    static_assert(std::is_trivially_copyable_v<T>);
    T v;
    std::memcpy(&v, p, sizeof v);
    return v;
}

template <class T>
MERCURY_ALWAYS_INLINE void store(std::byte* p, const T& v) noexcept {
    static_assert(std::is_trivially_copyable_v<T>);
    std::memcpy(p, &v, sizeof v);
}

// Headers are read field by field too; these structs only name the layout.
struct PacketHeader {
    std::uint64_t seq;
    std::uint32_t session;
    std::uint16_t count;
    std::uint8_t version;
    std::uint8_t flags;
};
static_assert(sizeof(PacketHeader) == 16 && std::has_unique_object_representations_v<PacketHeader>);

// Every message starts with u16 length (header included) and a one-byte type.
inline constexpr std::size_t kMessageHeaderSize = 3;
inline constexpr std::size_t kMessageTypeOffset = 2;

struct RecoveryRequest {
    std::uint32_t session;
    std::uint32_t count;
    std::uint64_t seq;
};
static_assert(sizeof(RecoveryRequest) == 16 && std::has_unique_object_representations_v<RecoveryRequest>);

// Message bodies are naturally aligned structs; Fields<M> lists the members in wire order, and the
// codec copies each one at a compile-time offset. Handlers never see a packed (misaligned) field.
struct AddOrder {
    static constexpr char kType = 'A';
    std::uint64_t ts;
    std::uint64_t order_id;
    std::uint32_t instrument;
    std::int64_t price;
    std::uint32_t qty;
    Side side;
};

struct OrderExecuted {
    static constexpr char kType = 'E';
    std::uint64_t ts;
    std::uint64_t order_id;
    std::uint32_t qty;
    std::uint64_t match_id;
};

struct OrderCancel {
    static constexpr char kType = 'X';
    std::uint64_t ts;
    std::uint64_t order_id;
    std::uint32_t qty;
};

struct OrderDelete {
    static constexpr char kType = 'D';
    std::uint64_t ts;
    std::uint64_t order_id;
};

struct OrderReplace {
    static constexpr char kType = 'U';
    std::uint64_t ts;
    std::uint64_t old_order_id;
    std::uint64_t new_order_id;
    std::int64_t price;
    std::uint32_t qty;
};

struct Trade {
    static constexpr char kType = 'P';
    std::uint64_t ts;
    std::uint32_t instrument;
    std::int64_t price;
    std::uint32_t qty;
    Side side;
    std::uint64_t match_id;
};

template <class M>
struct Fields;

template <> struct Fields<AddOrder> {
    static constexpr auto value = std::make_tuple(&AddOrder::ts, &AddOrder::order_id, &AddOrder::instrument,
                                                  &AddOrder::price, &AddOrder::qty, &AddOrder::side);
};
template <> struct Fields<OrderExecuted> {
    static constexpr auto value = std::make_tuple(&OrderExecuted::ts, &OrderExecuted::order_id,
                                                  &OrderExecuted::qty, &OrderExecuted::match_id);
};
template <> struct Fields<OrderCancel> {
    static constexpr auto value = std::make_tuple(&OrderCancel::ts, &OrderCancel::order_id, &OrderCancel::qty);
};
template <> struct Fields<OrderDelete> {
    static constexpr auto value = std::make_tuple(&OrderDelete::ts, &OrderDelete::order_id);
};
template <> struct Fields<OrderReplace> {
    static constexpr auto value = std::make_tuple(&OrderReplace::ts, &OrderReplace::old_order_id,
                                                  &OrderReplace::new_order_id, &OrderReplace::price,
                                                  &OrderReplace::qty);
};
template <> struct Fields<Trade> {
    static constexpr auto value = std::make_tuple(&Trade::ts, &Trade::instrument, &Trade::price, &Trade::qty,
                                                  &Trade::side, &Trade::match_id);
};

namespace detail {

template <class M, class T>
constexpr std::size_t field_size(T M::*) noexcept {
    return sizeof(T);
}

template <class M, std::size_t... I>
constexpr std::size_t body_size(std::index_sequence<I...>) noexcept {
    return (field_size(std::get<I>(Fields<M>::value)) + ... + 0);
}

}  // namespace detail

template <class M>
inline constexpr std::size_t kWireSize =
    kMessageHeaderSize +
    detail::body_size<M>(std::make_index_sequence<std::tuple_size_v<decltype(Fields<M>::value)>>{});

template <class M>
concept WireMessage = std::is_trivially_copyable_v<M> && requires {
    { M::kType } -> std::convertible_to<char>;
    Fields<M>::value;
} && kWireSize<M> <= kMaxMessageSize;

static_assert(kWireSize<AddOrder> == 36);
static_assert(kWireSize<OrderExecuted> == 31);
static_assert(kWireSize<OrderCancel> == 23);
static_assert(kWireSize<OrderDelete> == 19);
static_assert(kWireSize<OrderReplace> == 39);
static_assert(kWireSize<Trade> == 36);

// Writes header and body; out must hold kWireSize<M> bytes.
template <WireMessage M>
MERCURY_ALWAYS_INLINE void encode(const M& m, std::byte* out) noexcept {
    store(out, static_cast<std::uint16_t>(kWireSize<M>));
    out[kMessageTypeOffset] = static_cast<std::byte>(M::kType);
    std::size_t off = kMessageHeaderSize;
    std::apply([&](auto... f) { ((store(out + off, m.*f), off += sizeof(m.*f)), ...); }, Fields<M>::value);
}

// Reads the body of a message whose length was already checked against kWireSize<M>.
template <WireMessage M>
[[nodiscard]] MERCURY_ALWAYS_INLINE M decode_body(const std::byte* msg) noexcept {
    M m{};
    std::size_t off = kMessageHeaderSize;
    std::apply(
        [&](auto... f) {
            ((m.*f = load<std::remove_reference_t<decltype(m.*f)>>(msg + off), off += sizeof(m.*f)), ...);
        },
        Fields<M>::value);
    return m;
}

}  // namespace mercury
