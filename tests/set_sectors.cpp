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

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "../include/aaruformat.h"
#include "gtest/gtest.h"

namespace
{
const char *kOptions = "deduplicate=false;compress=false";

std::vector<uint8_t> Pattern(const size_t length, const uint8_t seed)
{
    std::vector<uint8_t> data(length);
    for(size_t i = 0; i < length; i++) data[i] = static_cast<uint8_t>(seed + i * 7);
    return data;
}

void *Create(const char *filename, const uint64_t sectors)
{
    return aaruf_create(filename, DOS_525_DS_DD_9, 512, sectors, 0, 0, kOptions,
                        reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);
}

TrackLayoutMapping Mapping(const uint64_t first_lba, const uint8_t region, const uint16_t first_cylinder,
                           const uint16_t last_cylinder)
{
    TrackLayoutMapping mapping;
    memset(&mapping, 0, sizeof(mapping));
    mapping.firstLba        = first_lba;
    mapping.region          = region;
    mapping.firstCylinder   = first_cylinder;
    mapping.lastCylinder    = last_cylinder;
    mapping.firstHead       = 0;
    mapping.lastHead        = 1;
    mapping.sectorsPerTrack = 9;
    mapping.firstSectorId   = 1;
    mapping.sectorSize      = 512;
    mapping.sizeCode        = 2;
    return mapping;
}

/// DOS 360K with a formatted cylinder 40 in the overflow area.
const TrackLayoutMapping kDos360[2] = {Mapping(0, kFloppyMappingRegionUser, 0, 39),
                                       Mapping(0, kFloppyMappingRegionOverflow, 40, 40)};

/// Flux of a track, its contents told by the track and capture.
void WriteFlux(void *ctx, const uint16_t track, const uint32_t capture)
{
    const auto flux  = Pattern(4096, static_cast<uint8_t>(track * 16 + capture));
    const auto index = Pattern(16, static_cast<uint8_t>(0x80 + track));
    ASSERT_EQ(aaruf_write_flux_capture(ctx, 0, track, 0, capture, 41619, 41619, flux.data(),
                                       static_cast<uint32_t>(flux.size()), index.data(),
                                       static_cast<uint32_t>(index.size())),
              AARUF_STATUS_OK);
}

/// Writes head 0 of a cylinder: its nine sectors, the data of each told by the cylinder, the sector and a seed, and
/// sector 0x40, which no mapping covers, when asked.
void WriteTrack(void *ctx, const uint16_t cylinder, const uint8_t seed, const bool loose = false,
                const uint16_t errored = 0)
{
    std::vector<FloppySectorInfo> sectors;
    std::vector<uint8_t>          data;

    auto add = [&](const uint16_t id) {
        FloppySectorInfo sector;
        memset(&sector, 0, sizeof(sector));
        sector.idCylinder = cylinder;
        sector.idSector   = id;
        sector.idSizeCode = 2;
        sector.flags      = id == errored ? kFloppySectorDataCrcError : 0;
        sector.status     = id == errored ? SectorStatusErrored : SectorStatusDumped;
        sector.offset     = static_cast<uint32_t>(data.size());
        sector.length     = 512;
        const auto bytes  = Pattern(512, static_cast<uint8_t>(cylinder * 9 + id + seed));
        data.insert(data.end(), bytes.begin(), bytes.end());
        sectors.push_back(sector);
    };

    for(uint16_t id = 1; id <= 9; id++) add(id);

    if(loose) add(0x40);

    FloppyTrackInfo info;
    memset(&info, 0, sizeof(info));
    info.track        = cylinder;
    info.encoding     = kFloppyEncodingMfm;
    info.flags        = kFloppyTrackComplete;
    info.dataRateKbps = 250;
    ASSERT_EQ(aaruf_write_floppy_track(ctx, &info, sectors.data(), sectors.size(), data.data(), data.size()),
              AARUF_STATUS_OK);
}

/// Checks a sector of head 0 holds what WriteTrack() wrote, with the status given.
void ExpectSector(void *ctx, const uint16_t cylinder, const uint16_t id, const uint8_t seed,
                  const uint8_t expected_status = SectorStatusDumped)
{
    std::vector<uint8_t> data(512);
    uint32_t             length = 512;
    uint8_t              status = 0;
    ASSERT_EQ(aaruf_read_sector(ctx, cylinder * 18u + id - 1, false, data.data(), &length, &status), AARUF_STATUS_OK)
        << cylinder << "/" << id;
    EXPECT_EQ(status, expected_status) << cylinder << "/" << id;
    EXPECT_EQ(data, Pattern(512, static_cast<uint8_t>(cylinder * 9 + id + seed))) << cylinder << "/" << id;
}

size_t CountCaptures(void *ctx)
{
    size_t length = 0;
    if(aaruf_get_flux_captures(ctx, nullptr, &length) != AARUF_ERROR_BUFFER_TOO_SMALL) return 0;

    return length / sizeof(FluxCaptureMeta);
}

void ExpectSectors(void *ctx, const uint64_t user, const uint32_t overflow)
{
    uint64_t user_sectors     = 0;
    uint32_t overflow_sectors = 0;
    EXPECT_EQ(aaruf_get_user_sectors(ctx, &user_sectors), AARUF_STATUS_OK);
    EXPECT_EQ(aaruf_get_overflow_sectors(ctx, &overflow_sectors), AARUF_STATUS_OK);
    EXPECT_EQ(user_sectors, user);
    EXPECT_EQ(overflow_sectors, overflow);
}
}  // namespace

class SetSectorsFixture : public testing::Test
{
};

/// An image created with no sectors, as a floppy dumped as flux, gets them once its tracks are decoded, and keeps its
/// flux captures.
TEST_F(SetSectorsFixture, ImageWithoutSectorsGetsThem)
{
    const char *kFilename = "test_set_sectors_flux_first.aif";
    void       *ctx       = Create(kFilename, 0);
    ASSERT_NE(ctx, nullptr);
    WriteFlux(ctx, 0, 0);

    // None asked for: still an image without sectors
    EXPECT_EQ(aaruf_set_user_sectors(ctx, 0), AARUF_STATUS_OK);
    EXPECT_EQ(aaruf_set_overflow_sectors(ctx, 0), AARUF_STATUS_OK);

    ASSERT_EQ(aaruf_set_user_sectors(ctx, 720), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_set_overflow_sectors(ctx, 18), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_set_sector_size(ctx, 512), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_set_floppy_mappings(ctx, kDos360, 2), AARUF_STATUS_OK);
    WriteTrack(ctx, 0, 0);
    WriteTrack(ctx, 40, 0);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    EXPECT_EQ(aaruf_verify_image(ctx), AARUF_STATUS_OK);
    ExpectSectors(ctx, 720, 18);
    ExpectSector(ctx, 0, 5, 0);
    EXPECT_EQ(CountCaptures(ctx), 1u);
    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// Before any sector is written the sectors can be anything the mappings hold; after, sectors written never move.
TEST_F(SetSectorsFixture, SectorsWrittenDoNotMove)
{
    const char *kFilename = "test_set_sectors_refused.aif";
    void       *ctx       = Create(kFilename, 0);
    ASSERT_NE(ctx, nullptr);

    EXPECT_EQ(aaruf_set_user_sectors(nullptr, 720), AARUF_ERROR_NOT_AARUFORMAT);
    EXPECT_EQ(aaruf_set_overflow_sectors(nullptr, 18), AARUF_ERROR_NOT_AARUFORMAT);
    EXPECT_EQ(aaruf_set_sector_size(nullptr, 512), AARUF_ERROR_NOT_AARUFORMAT);
    EXPECT_EQ(aaruf_set_sector_size(ctx, 0), AARUF_ERROR_INCORRECT_DATA_SIZE);

    // Nothing written: any size, even a smaller one
    ASSERT_EQ(aaruf_set_user_sectors(ctx, 1000), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_set_user_sectors(ctx, 720), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_set_sector_size(ctx, 256), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_set_sector_size(ctx, 512), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_set_floppy_mappings(ctx, kDos360, 2), AARUF_STATUS_OK);
    ExpectSectors(ctx, 720, 18);

    // But not fewer than the mappings give addresses to
    EXPECT_EQ(aaruf_set_user_sectors(ctx, 700), AARUF_ERROR_INVALID_FLOPPY_MAPPING);
    EXPECT_EQ(aaruf_set_overflow_sectors(ctx, 17), AARUF_ERROR_INVALID_FLOPPY_MAPPING);

    WriteTrack(ctx, 0, 0);

    // The same values again are accepted at any time
    EXPECT_EQ(aaruf_set_user_sectors(ctx, 720), AARUF_STATUS_OK);
    EXPECT_EQ(aaruf_set_overflow_sectors(ctx, 18), AARUF_STATUS_OK);
    EXPECT_EQ(aaruf_set_sector_size(ctx, 512), AARUF_STATUS_OK);

    // Smaller, or another sector size, are not
    EXPECT_EQ(aaruf_set_user_sectors(ctx, 719), AARUF_ERROR_SECTOR_OUT_OF_BOUNDS);
    EXPECT_EQ(aaruf_set_sector_size(ctx, 1024), AARUF_ERROR_INCORRECT_DATA_SIZE);

    // Bigger are, while the overflow area is empty
    EXPECT_EQ(aaruf_set_user_sectors(ctx, 740), AARUF_STATUS_OK);
    EXPECT_EQ(aaruf_set_overflow_sectors(ctx, 20), AARUF_STATUS_OK);
    EXPECT_EQ(aaruf_set_overflow_sectors(ctx, 19), AARUF_ERROR_SECTOR_OUT_OF_BOUNDS);
    ExpectSectors(ctx, 740, 20);

    // A sector in the overflow area keeps the user sectors from growing, as its address would move
    WriteTrack(ctx, 1, 0, true);
    EXPECT_EQ(aaruf_set_user_sectors(ctx, 760), AARUF_ERROR_SECTOR_OUT_OF_BOUNDS);
    EXPECT_EQ(aaruf_set_overflow_sectors(ctx, 40), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    EXPECT_EQ(aaruf_verify_image(ctx), AARUF_STATUS_OK);
    ExpectSectors(ctx, 740, 40);
    ExpectSector(ctx, 0, 1, 0);
    ExpectSector(ctx, 1, 9, 0);
    EXPECT_EQ(aaruf_set_user_sectors(ctx, 740), AARUF_READ_ONLY);
    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// A floppy dump stopped before its end has only flux: resumed, it gets its sectors the first time, from every track.
TEST_F(SetSectorsFixture, InterruptedThenResumed)
{
    const char *kFilename = "test_set_sectors_interrupted.aif";
    void       *ctx       = Create(kFilename, 0);
    ASSERT_NE(ctx, nullptr);
    WriteFlux(ctx, 0, 0);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, true, kOptions);
    ASSERT_NE(ctx, nullptr);
    WriteFlux(ctx, 1, 0);
    ASSERT_EQ(aaruf_set_user_sectors(ctx, 720), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_set_overflow_sectors(ctx, 18), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_set_sector_size(ctx, 512), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_set_floppy_mappings(ctx, kDos360, 2), AARUF_STATUS_OK);
    WriteTrack(ctx, 0, 0);
    WriteTrack(ctx, 1, 0, true);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    EXPECT_EQ(aaruf_verify_image(ctx), AARUF_STATUS_OK);
    ExpectSectors(ctx, 720, 19);
    ExpectSector(ctx, 0, 3, 0);
    ExpectSector(ctx, 1, 9, 0);
    EXPECT_EQ(CountCaptures(ctx), 2u);
    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// A finished floppy dump resumed to read its failed tracks again: the same sectors and mappings are given again,
/// every track is written again, the one read better replacing what it held, and a new loose sector grows the overflow
/// area.
TEST_F(SetSectorsFixture, FinishedThenResumedWithRetries)
{
    const char *kFilename = "test_set_sectors_finished.aif";
    void       *ctx       = Create(kFilename, 0);
    ASSERT_NE(ctx, nullptr);
    WriteFlux(ctx, 0, 0);
    WriteFlux(ctx, 1, 0);
    ASSERT_EQ(aaruf_set_user_sectors(ctx, 720), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_set_overflow_sectors(ctx, 19), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_set_sector_size(ctx, 512), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_set_floppy_mappings(ctx, kDos360, 2), AARUF_STATUS_OK);
    WriteTrack(ctx, 0, 0, true);
    WriteTrack(ctx, 1, 0, false, 4);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, true, kOptions);
    ASSERT_NE(ctx, nullptr);
    WriteFlux(ctx, 1, 1);
    WriteFlux(ctx, 2, 0);

    // Fewer, or another sector size, would lose what is written
    EXPECT_EQ(aaruf_set_user_sectors(ctx, 360), AARUF_ERROR_SECTOR_OUT_OF_BOUNDS);
    EXPECT_EQ(aaruf_set_overflow_sectors(ctx, 18), AARUF_ERROR_SECTOR_OUT_OF_BOUNDS);
    EXPECT_EQ(aaruf_set_sector_size(ctx, 256), AARUF_ERROR_INCORRECT_DATA_SIZE);

    ASSERT_EQ(aaruf_set_user_sectors(ctx, 720), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_set_overflow_sectors(ctx, 20), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_set_sector_size(ctx, 512), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_set_floppy_mappings(ctx, kDos360, 2), AARUF_STATUS_OK);
    WriteTrack(ctx, 0, 0, true);
    WriteTrack(ctx, 1, 0x30, true);
    WriteTrack(ctx, 2, 0);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    EXPECT_EQ(aaruf_verify_image(ctx), AARUF_STATUS_OK);
    ExpectSectors(ctx, 720, 20);
    ExpectSector(ctx, 0, 1, 0);
    ExpectSector(ctx, 1, 4, 0x30);
    ExpectSector(ctx, 2, 9, 0);
    EXPECT_EQ(CountCaptures(ctx), 4u);

    // Track 0 kept its loose address, track 1 took the next one
    FloppySectorInfo layout[10];
    size_t           count = 10;
    ASSERT_EQ(aaruf_get_floppy_track_layout(ctx, 0, 0, 0, nullptr, layout, &count), AARUF_STATUS_OK);
    ASSERT_EQ(count, 10u);
    EXPECT_EQ(layout[9].sectorAddress, 738u);
    count = 10;
    ASSERT_EQ(aaruf_get_floppy_track_layout(ctx, 0, 1, 0, nullptr, layout, &count), AARUF_STATUS_OK);
    ASSERT_EQ(count, 10u);
    EXPECT_EQ(layout[9].sectorAddress, 739u);
    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}
