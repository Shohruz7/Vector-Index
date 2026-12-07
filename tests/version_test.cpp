#include "vindex/version.hpp"

#include <gtest/gtest.h>

TEST(Version, IsSet) { EXPECT_FALSE(vindex::version().empty()); }
