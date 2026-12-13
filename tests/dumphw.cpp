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
 * @file dumphw.cpp
 * @brief Tests for the dump hardware block: its strings are stored as given, whether or not they end in NUL.
 */

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "../include/aaruformat.h"
#include "gtest/gtest.h"

namespace
{

constexpr uint32_t kMediaTypeCdRom  = 15;
constexpr uint32_t kSectorSizeMode1 = 2048;
constexpr size_t   kSectors         = 16;

/// One entry: manufacturer and model as given, the model without a terminating NUL, and one extent
std::vector<uint8_t> BuildDumpHardware(const std::string &manufacturer, const std::string &model)
{
    DumpHardwareEntry entry{};
    entry.manufacturerLength = static_cast<uint32_t>(manufacturer.size());
    entry.modelLength        = static_cast<uint32_t>(model.size());
    entry.extents            = 1;

    std::vector<uint8_t> payload(reinterpret_cast<const uint8_t *>(&entry),
                                 reinterpret_cast<const uint8_t *>(&entry) + sizeof(entry));
    payload.insert(payload.end(), manufacturer.begin(), manufacturer.end());
    payload.insert(payload.end(), model.begin(), model.end());

    const uint64_t extent[2] = {0, kSectors - 1};
    payload.insert(payload.end(), reinterpret_cast<const uint8_t *>(extent),
                   reinterpret_cast<const uint8_t *>(extent) + sizeof(extent));

    DumpHardwareHeader header{};
    header.identifier = DumpHardwareBlock;
    header.entries    = 1;
    header.length     = static_cast<uint32_t>(payload.size());
    header.crc64      = aaruf_crc64_data(payload.data(), static_cast<uint32_t>(payload.size()));

    std::vector<uint8_t> block(sizeof(DumpHardwareHeader));
    memcpy(block.data(), &header, sizeof(DumpHardwareHeader));
    block.insert(block.end(), payload.begin(), payload.end());

    return block;
}

void *CreateImage(const char *filename)
{
    void *ctx = aaruf_create(filename, kMediaTypeCdRom, kSectorSizeMode1, kSectors, 0, 0,
                             "deduplicate=false;compress=false", reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0,
                             false);
    if(ctx == nullptr) return nullptr;

    TrackEntry track{};
    track.sequence = 1;
    track.type     = kTrackTypeCdMode1;
    track.start    = 0;
    track.end      = kSectors - 1;
    track.session  = 1;
    track.flags    = 0x04;

    if(aaruf_set_tracks(ctx, &track, 1) != AARUF_STATUS_OK)
    {
        aaruf_close(ctx);
        return nullptr;
    }

    uint8_t sector[kSectorSizeMode1];

    for(size_t i = 0; i < kSectors; i++)
    {
        memset(sector, static_cast<int>(i), sizeof(sector));

        if(aaruf_write_sector(ctx, i, false, sector, SectorStatusDumped, sizeof(sector)) != AARUF_STATUS_OK)
        {
            aaruf_close(ctx);
            return nullptr;
        }
    }

    return ctx;
}

std::vector<uint8_t> GetDumpHardware(void *ctx)
{
    size_t length = 0;

    if(aaruf_get_dumphw(ctx, nullptr, &length) != AARUF_ERROR_BUFFER_TOO_SMALL) return {};

    std::vector<uint8_t> block(length);

    if(aaruf_get_dumphw(ctx, block.data(), &length) != AARUF_STATUS_OK) return {};

    return block;
}

} // namespace

class DumpHardwareFixture : public testing::Test
{
};

TEST_F(DumpHardwareFixture, StringsWithoutTerminatorAreKeptWhole)
{
    const char                *kFilename = "test_dumphw_strings.aif";
    std::string                with_nul  = "Maker";
    with_nul.push_back('\0');
    const std::vector<uint8_t> written = BuildDumpHardware(with_nul, "Drive");

    void *ctx = CreateImage(kFilename);
    ASSERT_NE(ctx, nullptr);

    std::vector<uint8_t> block = written;
    ASSERT_EQ(aaruf_set_dumphw(ctx, block.data(), block.size()), AARUF_STATUS_OK);
    EXPECT_EQ(GetDumpHardware(ctx), written);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    EXPECT_EQ(GetDumpHardware(ctx), written);
    aaruf_close(ctx);

    remove(kFilename);
}
