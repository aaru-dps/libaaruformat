/*
 * This file is part of the Aaru Data Preservation Suite.
 * Copyright (c) 2019-2026 Natalia Portillo.
 *
 * This library is free software; you can redistribute it and/or modify
 * it under the terms of the GNU Lesser General Public License as
 * published by the Free Software Foundation; either version 2.1 of the
 * License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, see <http://www.gnu.org/licenses/>.
 */

/**
 * @file hash_map.cpp
 * @brief Tests of the deduplication hash map, whose keys are 128-bit sector hashes.
 */

#include <cstdint>

// Internal to the library: its header has no C linkage guard of its own
extern "C"
{
#include "../include/aaruformat/hash_map.h"
}

#include "gtest/gtest.h"

/// Two sectors whose hashes share 64 bits are different sectors: each key keeps its own value.
TEST(HashMap, KeysSharingOneHalfAreDifferentKeys)
{
    hash_map_t *map = create_map(16);
    ASSERT_NE(map, nullptr);

    EXPECT_TRUE(insert_map(map, 0x1122334455667788ULL, 1, 100));
    EXPECT_TRUE(insert_map(map, 0x1122334455667788ULL, 2, 200));
    EXPECT_TRUE(insert_map(map, 5, 0x1122334455667788ULL, 300));
    EXPECT_TRUE(insert_map(map, 6, 0x1122334455667788ULL, 400));
    EXPECT_TRUE(insert_map(map, 0, 7, 500));
    EXPECT_TRUE(insert_map(map, 7, 0, 600));
    EXPECT_FALSE(insert_map(map, 0x1122334455667788ULL, 1, 999)) << "the same key was stored twice";

    uint64_t value = 0;
    ASSERT_TRUE(lookup_map(map, 0x1122334455667788ULL, 1, &value));
    EXPECT_EQ(value, 100U);
    ASSERT_TRUE(lookup_map(map, 0x1122334455667788ULL, 2, &value));
    EXPECT_EQ(value, 200U);
    ASSERT_TRUE(lookup_map(map, 5, 0x1122334455667788ULL, &value));
    EXPECT_EQ(value, 300U);
    ASSERT_TRUE(lookup_map(map, 6, 0x1122334455667788ULL, &value));
    EXPECT_EQ(value, 400U);
    ASSERT_TRUE(lookup_map(map, 0, 7, &value));
    EXPECT_EQ(value, 500U);
    ASSERT_TRUE(lookup_map(map, 7, 0, &value));
    EXPECT_EQ(value, 600U);

    EXPECT_FALSE(lookup_map(map, 0x1122334455667788ULL, 3, &value));
    EXPECT_FALSE(lookup_map(map, 0, 0, &value));
    EXPECT_FALSE(insert_map(map, 0, 0, 1)) << "the key of an empty slot cannot be stored";

    free_map(map);
}

/// Keys keep their values when the map grows.
TEST(HashMap, KeysSurviveGrowing)
{
    constexpr uint64_t kKeys = 5000;
    hash_map_t        *map   = create_map(16);
    ASSERT_NE(map, nullptr);

    // Every key has the same low half but one bit, so they collide and only the high half tells them apart
    for(uint64_t i = 1; i <= kKeys; i++) ASSERT_TRUE(insert_map(map, i & 1, i * 0x9E3779B97F4A7C15ULL, i));

    for(uint64_t i = 1; i <= kKeys; i++)
    {
        uint64_t value = 0;
        ASSERT_TRUE(lookup_map(map, i & 1, i * 0x9E3779B97F4A7C15ULL, &value)) << i;
        ASSERT_EQ(value, i);
    }

    free_map(map);
}
