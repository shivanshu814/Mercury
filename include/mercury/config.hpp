#pragma once

#include <cstddef>

#if defined(__GNUC__) || defined(__clang__)
#define MERCURY_ALWAYS_INLINE inline __attribute__((always_inline))
#define MERCURY_NOINLINE __attribute__((noinline))
#else
#define MERCURY_ALWAYS_INLINE inline
#define MERCURY_NOINLINE
#endif

namespace mercury {

inline constexpr std::size_t kCacheLine = 64;

}  // namespace mercury
