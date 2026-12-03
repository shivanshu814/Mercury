#include <gtest/gtest.h>

#include "mercury/config.hpp"

namespace {

TEST(Config, CacheLineIsAPowerOfTwo) {
    EXPECT_GE(mercury::kCacheLine, 64u);
    EXPECT_EQ(mercury::kCacheLine & (mercury::kCacheLine - 1), 0u);
}

}  // namespace
