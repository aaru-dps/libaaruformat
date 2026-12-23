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
 * @file track_layout.cpp
 * @brief Floppy track layout: address mappings and their validation, physical track writes and reads, records of
 *        sectors written by address, the overflow area growing, and the track layout block on disk.
 */

#include <cstddef>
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

void *Create(const char *filename, const uint32_t media_type, const uint64_t sectors, const uint64_t overflow = 0,
             const char *options = kOptions)
{
    return aaruf_create(filename, media_type, 512, sectors, 0, overflow, options,
                        reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);
}

TrackLayoutMapping Mapping(const uint64_t first_lba, const uint8_t region, const uint16_t first_cylinder,
                           const uint16_t last_cylinder, const uint8_t first_head, const uint8_t last_head,
                           const uint16_t sectors_per_track, const uint16_t first_sector_id,
                           const uint32_t sector_size = 512, const uint8_t size_code = 2)
{
    TrackLayoutMapping mapping;
    memset(&mapping, 0, sizeof(mapping));
    mapping.firstLba        = first_lba;
    mapping.region          = region;
    mapping.firstCylinder   = first_cylinder;
    mapping.lastCylinder    = last_cylinder;
    mapping.firstHead       = first_head;
    mapping.lastHead        = last_head;
    mapping.sectorsPerTrack = sectors_per_track;
    mapping.firstSectorId   = first_sector_id;
    mapping.sectorSize      = sector_size;
    mapping.sizeCode        = size_code;
    return mapping;
}

FloppySectorInfo Sector(const uint16_t cylinder, const uint8_t head, const uint16_t id, const uint8_t size_code,
                        const uint16_t flags, const uint8_t status, const uint32_t offset, const uint32_t length)
{
    FloppySectorInfo sector;
    memset(&sector, 0, sizeof(sector));
    sector.idCylinder = cylinder;
    sector.idHead     = head;
    sector.idSector   = id;
    sector.idSizeCode = size_code;
    sector.flags      = flags;
    sector.status     = status;
    sector.offset     = offset;
    sector.length     = length;
    return sector;
}

FloppyTrackInfo Track(const uint32_t head, const uint16_t track, const uint16_t encoding = kFloppyEncodingMfm,
                      const uint16_t flags = kFloppyTrackComplete, const uint16_t rate = 250)
{
    FloppyTrackInfo info;
    memset(&info, 0, sizeof(info));
    info.head         = head;
    info.track        = track;
    info.encoding     = encoding;
    info.flags        = flags;
    info.dataRateKbps = rate;
    return info;
}

std::vector<FloppySectorInfo> Layout(void *ctx, const uint32_t head, const uint16_t track, FloppyTrackInfo *info)
{
    size_t count = 0;
    if(aaruf_get_floppy_track_layout(ctx, head, track, 0, info, nullptr, &count) != AARUF_ERROR_BUFFER_TOO_SMALL)
        return {};

    std::vector<FloppySectorInfo> sectors(count);
    EXPECT_EQ(aaruf_get_floppy_track_layout(ctx, head, track, 0, info, sectors.data(), &count), AARUF_STATUS_OK);
    return sectors;
}

std::vector<uint8_t> ReadSector(void *ctx, const uint64_t address, uint8_t *status, int32_t *res)
{
    std::vector<uint8_t> data(512);
    uint32_t             length = 512;
    *res                        = aaruf_read_sector(ctx, address, false, data.data(), &length, status);
    data.resize(*res == AARUF_STATUS_OK ? length : 0);
    return data;
}

/// The track of the design's example: sectors 1 to 9 with a repeated 5, a sector 0xF7, a deleted sector, an ID with
/// no data and data with no ID. Returns the data each slot was written with.
std::vector<std::vector<uint8_t>> WriteProtectedTrack(void *ctx)
{
    std::vector<FloppySectorInfo>     sectors;
    std::vector<std::vector<uint8_t>> contents;
    std::vector<uint8_t>              data;

    auto add = [&](const FloppySectorInfo &sector, const uint8_t seed) {
        FloppySectorInfo copy = sector;
        if(copy.length > 0)
        {
            const auto bytes = Pattern(copy.length, seed);
            copy.offset      = static_cast<uint32_t>(data.size());
            data.insert(data.end(), bytes.begin(), bytes.end());
            contents.push_back(bytes);
        }
        else
            contents.emplace_back();
        sectors.push_back(copy);
    };

    for(uint16_t r = 1; r <= 5; r++) add(Sector(5, 0, r, 2, 0, SectorStatusDumped, 0, 512), static_cast<uint8_t>(r));
    add(Sector(5, 0, 5, 2, kFloppySectorDataCrcError, SectorStatusErrored, 0, 512), 0x55);
    add(Sector(5, 0, 6, 2, 0, SectorStatusDumped, 0, 512), 6);
    add(Sector(5, 0, 7, 2, 0, SectorStatusDumped, 0, 512), 7);
    add(Sector(5, 0, 0xF7, 6, kFloppySectorDataCrcError, SectorStatusErrored, 0, 512), 0xF7);
    add(Sector(5, 0, 8, 2, kFloppySectorDeletedMark, SectorStatusDumped, 0, 512), 8);
    add(Sector(5, 0, 9, 2, kFloppySectorNoDataField, SectorStatusNotDumped, 0, 0), 9);
    add(Sector(0, 0, 0, 2, kFloppySectorNoIdField | kFloppySectorIdMismatch, SectorStatusDumped, 0, 512), 0x99);

    const FloppyTrackInfo info = Track(0, 5);
    EXPECT_EQ(aaruf_write_floppy_track(ctx, &info, sectors.data(), sectors.size(), data.data(), data.size()),
              AARUF_STATUS_OK);

    return contents;
}

/// DOS 360K with a formatted cylinder 40 in the overflow area: the design's example.
const TrackLayoutMapping kDos360[2] = {Mapping(0, kFloppyMappingRegionUser, 0, 39, 0, 1, 9, 1),
                                       Mapping(0, kFloppyMappingRegionOverflow, 40, 40, 0, 1, 9, 1)};
}  // namespace

class TrackLayoutFixture : public testing::Test
{
};

/// The structures other languages pass as they are keep their sizes.
TEST_F(TrackLayoutFixture, StructureSizes)
{
    EXPECT_EQ(sizeof(TrackLayoutHeader), 56u);
    EXPECT_EQ(sizeof(TrackLayoutMapping), 32u);
    EXPECT_EQ(sizeof(TrackLayoutTrack), 32u);
    EXPECT_EQ(sizeof(TrackLayoutSector), 32u);
    EXPECT_EQ(sizeof(FloppyTrackInfo), 24u);
    EXPECT_EQ(sizeof(FloppySectorInfo), 48u);
    EXPECT_EQ(offsetof(FloppySectorInfo, idCylinder), 28u);
    EXPECT_EQ(offsetof(FloppySectorInfo, status), 39u);
    EXPECT_EQ(offsetof(FloppySectorInfo, addressKind), 40u);
    EXPECT_EQ(offsetof(FloppySectorInfo, dataOnMedium), 42u);
    EXPECT_EQ(offsetof(TrackLayoutSector, dataOnMedium), 30u);
}

/// Every rule of the mapping validation rejects the whole set and keeps the mappings set before.
TEST_F(TrackLayoutFixture, MappingValidation)
{
    const char *kFilename = "test_track_layout_mappings.aif";
    void       *ctx       = Create(kFilename, DOS_525_DS_DD_9, 720);
    ASSERT_NE(ctx, nullptr);

    ASSERT_EQ(aaruf_set_floppy_mappings(ctx, kDos360, 2), AARUF_STATUS_OK);

    const TrackLayoutMapping good = Mapping(0, kFloppyMappingRegionUser, 0, 39, 0, 1, 9, 1);

    // Physical overlap: tracks 39 and 40 both covered by the user mappings
    TrackLayoutMapping overlap[2] = {good, Mapping(720, kFloppyMappingRegionUser, 39, 40, 0, 1, 9, 1)};
    EXPECT_EQ(aaruf_set_floppy_mappings(ctx, overlap, 2), AARUF_ERROR_INVALID_FLOPPY_MAPPING);

    // Address overlap
    TrackLayoutMapping addresses[2] = {good, Mapping(700, kFloppyMappingRegionUser, 40, 41, 0, 1, 9, 1)};
    EXPECT_EQ(aaruf_set_floppy_mappings(ctx, addresses, 2), AARUF_ERROR_INVALID_FLOPPY_MAPPING);

    // A gap
    TrackLayoutMapping gap[2] = {good, Mapping(721, kFloppyMappingRegionUser, 40, 41, 0, 1, 9, 1)};
    EXPECT_EQ(aaruf_set_floppy_mappings(ctx, gap, 2), AARUF_ERROR_INVALID_FLOPPY_MAPPING);

    // A run that does not start at 0
    TrackLayoutMapping late = Mapping(10, kFloppyMappingRegionUser, 0, 39, 0, 1, 9, 1);
    EXPECT_EQ(aaruf_set_floppy_mappings(ctx, &late, 1), AARUF_ERROR_INVALID_FLOPPY_MAPPING);

    // Last sector ID past 65535
    TrackLayoutMapping ids = Mapping(0, kFloppyMappingRegionUser, 0, 0, 0, 0, 10, 65530);
    EXPECT_EQ(aaruf_set_floppy_mappings(ctx, &ids, 1), AARUF_ERROR_INVALID_FLOPPY_MAPPING);

    // Reserved bytes, inverted ranges, empty tracks, unknown region and order, size code
    TrackLayoutMapping bad = good;
    bad.reserved1          = 1;
    EXPECT_EQ(aaruf_set_floppy_mappings(ctx, &bad, 1), AARUF_ERROR_INVALID_FLOPPY_MAPPING);
    bad              = good;
    bad.lastCylinder = 0;
    bad.firstCylinder = 1;
    EXPECT_EQ(aaruf_set_floppy_mappings(ctx, &bad, 1), AARUF_ERROR_INVALID_FLOPPY_MAPPING);
    bad                 = good;
    bad.sectorsPerTrack = 0;
    EXPECT_EQ(aaruf_set_floppy_mappings(ctx, &bad, 1), AARUF_ERROR_INVALID_FLOPPY_MAPPING);
    bad        = good;
    bad.region = 2;
    EXPECT_EQ(aaruf_set_floppy_mappings(ctx, &bad, 1), AARUF_ERROR_INVALID_FLOPPY_MAPPING);
    bad       = good;
    bad.order = 3;
    EXPECT_EQ(aaruf_set_floppy_mappings(ctx, &bad, 1), AARUF_ERROR_INVALID_FLOPPY_MAPPING);
    bad          = good;
    bad.sizeCode = 8;
    EXPECT_EQ(aaruf_set_floppy_mappings(ctx, &bad, 1), AARUF_ERROR_INVALID_FLOPPY_MAPPING);

    // The mappings set before are kept
    TrackLayoutMapping kept[2];
    size_t             count = 2;
    ASSERT_EQ(aaruf_get_floppy_mappings(ctx, kept, &count), AARUF_STATUS_OK);
    ASSERT_EQ(count, 2u);
    EXPECT_EQ(memcmp(kept, kDos360, sizeof(kDos360)), 0);

    // Once a sector is written only the same mappings are accepted
    const auto data = Pattern(512, 1);
    ASSERT_EQ(aaruf_write_sector(ctx, 0, false, data.data(), SectorStatusDumped, 512), AARUF_STATUS_OK);
    EXPECT_EQ(aaruf_set_floppy_mappings(ctx, &good, 1), AARUF_ERROR_INVALID_FLOPPY_MAPPING);
    EXPECT_EQ(aaruf_set_floppy_mappings(ctx, kDos360, 2), AARUF_STATUS_OK);

    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    // A resumed writer can set the same mappings again
    ctx = aaruf_open(kFilename, true, kOptions);
    ASSERT_NE(ctx, nullptr);
    EXPECT_EQ(aaruf_set_floppy_mappings(ctx, kDos360, 2), AARUF_STATUS_OK);
    EXPECT_EQ(aaruf_set_floppy_mappings(ctx, &good, 1), AARUF_ERROR_INVALID_FLOPPY_MAPPING);
    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// The mappings size the image: user sectors where the user mappings end, overflow for the overflow mappings.
TEST_F(TrackLayoutFixture, MappingsSizeTheImage)
{
    const char *kFilename = "test_track_layout_sizes.aif";
    void       *ctx       = Create(kFilename, DOS_35_HD, 100);
    ASSERT_NE(ctx, nullptr);

    const TrackLayoutMapping mappings[2] = {Mapping(0, kFloppyMappingRegionUser, 0, 79, 0, 1, 18, 1),
                                            Mapping(0, kFloppyMappingRegionOverflow, 80, 83, 0, 1, 18, 1)};
    ASSERT_EQ(aaruf_set_floppy_mappings(ctx, mappings, 2), AARUF_STATUS_OK);

    ImageInfo info;
    ASSERT_EQ(aaruf_get_image_info(ctx, &info), AARUF_STATUS_OK);
    EXPECT_EQ(info.Sectors, 2880u);

    // The last overflow address the mappings give is writable, and track 83 head 1 sector 18 is it
    uint64_t address = 0;
    uint8_t  kind    = 0;
    ASSERT_EQ(aaruf_floppy_chs_to_address(ctx, 1, 83, 18, &address, &kind), AARUF_STATUS_OK);
    EXPECT_EQ(address, 2880u + 143u);
    EXPECT_EQ(kind, kFloppyAddressOverflow);

    const auto data = Pattern(512, 3);
    EXPECT_EQ(aaruf_write_sector(ctx, address, false, data.data(), SectorStatusDumped, 512), AARUF_STATUS_OK);
    EXPECT_EQ(aaruf_write_sector(ctx, address + 1, false, data.data(), SectorStatusDumped, 512),
              AARUF_ERROR_SECTOR_OUT_OF_BOUNDS);

    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    ASSERT_EQ(aaruf_get_image_info(ctx, &info), AARUF_STATUS_OK);
    EXPECT_EQ(info.Sectors, 2880u);

    uint8_t status = 0;
    int32_t res    = 0;
    EXPECT_EQ(ReadSector(ctx, 2880 + 143, &status, &res), data);
    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// The design's protected track gets exactly the addresses, twins and statuses of its example, and reads back.
TEST_F(TrackLayoutFixture, ProtectedTrack)
{
    const char *kFilename = "test_track_layout_protected.aif";
    void       *ctx       = Create(kFilename, DOS_525_DS_DD_9, 720);
    ASSERT_NE(ctx, nullptr);
    ASSERT_EQ(aaruf_set_floppy_mappings(ctx, kDos360, 2), AARUF_STATUS_OK);

    const auto contents = WriteProtectedTrack(ctx);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    EXPECT_EQ(aaruf_verify_image(ctx), AARUF_STATUS_OK);

    FloppyTrackInfo info;
    const auto      sectors = Layout(ctx, 0, 5, &info);
    ASSERT_EQ(sectors.size(), 12u);
    EXPECT_EQ(info.encoding, kFloppyEncodingMfm);
    EXPECT_EQ(info.dataRateKbps, 250);
    EXPECT_EQ(info.flags, kFloppyTrackComplete);

    // slot: address, kind, twin, status, flags
    struct Expected
    {
        uint64_t address;
        uint8_t  kind;
        uint32_t twin;
        uint8_t  status;
        uint16_t flags;
    };
    const Expected expected[12] = {
        {  90,     kFloppyAddressUser, 0,    SectorStatusDumped,                                        0},
        {  91,     kFloppyAddressUser, 0,    SectorStatusDumped,                                        0},
        {  92,     kFloppyAddressUser, 0,    SectorStatusDumped,                                        0},
        {  93,     kFloppyAddressUser, 0,    SectorStatusDumped,                                        0},
        {  94,     kFloppyAddressUser, 0,    SectorStatusDumped,                                        0},
        {  94,     kFloppyAddressUser, 1,    SectorStatusErrored,                       kFloppySectorDataCrcError},
        {  95,     kFloppyAddressUser, 0,    SectorStatusDumped,                                        0},
        {  96,     kFloppyAddressUser, 0,    SectorStatusDumped,                                        0},
        { 738, kFloppyAddressOverflow, 0,    SectorStatusErrored,                       kFloppySectorDataCrcError},
        {  97,     kFloppyAddressUser, 0,    SectorStatusDumped,                        kFloppySectorDeletedMark},
        {   0,     kFloppyAddressNone, 0, SectorStatusNotDumped,                        kFloppySectorNoDataField},
        { 739, kFloppyAddressOverflow, 0,    SectorStatusDumped, kFloppySectorNoIdField | kFloppySectorIdMismatch},
    };

    for(size_t i = 0; i < 12; i++)
    {
        EXPECT_EQ(sectors[i].sectorAddress, expected[i].address) << i;
        EXPECT_EQ(sectors[i].addressKind, expected[i].kind) << i;
        EXPECT_EQ(sectors[i].twinIndex, expected[i].twin) << i;
        EXPECT_EQ(sectors[i].status, expected[i].status) << i;
        EXPECT_EQ(sectors[i].flags, expected[i].flags) << i;
        EXPECT_EQ(sectors[i].length, contents[i].size()) << i;
    }

    EXPECT_EQ(sectors[8].idSector, 0xF7);
    EXPECT_EQ(sectors[8].idSizeCode, 6);

    // Slot reads give each instance's data; the ID with no data field reads as not dumped
    for(uint32_t slot = 0; slot < 12; slot++)
    {
        std::vector<uint8_t> data(512);
        uint32_t             length = 512;
        FloppySectorInfo     sector;
        const int32_t        res = aaruf_read_floppy_sector(ctx, 0, 5, 0, slot, data.data(), &length, &sector);

        if(contents[slot].empty())
        {
            EXPECT_EQ(res, AARUF_STATUS_SECTOR_NOT_DUMPED) << slot;
            EXPECT_EQ(length, 0u) << slot;
            continue;
        }

        ASSERT_EQ(res, AARUF_STATUS_OK) << slot;
        data.resize(length);
        EXPECT_EQ(data, contents[slot]) << slot;
    }

    // By address: the first sector 5 is what a controller finds first, sector 9 is not dumped
    uint8_t status = 0;
    int32_t res    = 0;
    EXPECT_EQ(ReadSector(ctx, 94, &status, &res), contents[4]);
    ReadSector(ctx, 98, &status, &res);
    EXPECT_EQ(res, AARUF_STATUS_SECTOR_NOT_DUMPED);
    EXPECT_EQ(ReadSector(ctx, 738, &status, &res), contents[8]);
    EXPECT_EQ(status, SectorStatusErrored);

    // Finding sectors by ID, and slots by address
    uint32_t slot = 0;
    ASSERT_EQ(aaruf_find_floppy_sector(ctx, 0, 5, 0, 5, 1, &slot), AARUF_STATUS_OK);
    EXPECT_EQ(slot, 5u);
    EXPECT_EQ(aaruf_find_floppy_sector(ctx, 0, 5, 0, 5, 2, &slot), AARUF_ERROR_SECTOR_NOT_FOUND);
    EXPECT_EQ(aaruf_find_floppy_sector(ctx, 0, 6, 0, 1, 0, &slot), AARUF_ERROR_TRACK_NOT_FOUND);

    uint32_t head     = 9;
    uint16_t track    = 0;
    uint8_t  subtrack = 9;
    ASSERT_EQ(aaruf_floppy_address_to_slot(ctx, 94, 0, 1, &head, &track, &subtrack, &slot), AARUF_STATUS_OK);
    EXPECT_EQ(head, 0u);
    EXPECT_EQ(track, 5u);
    EXPECT_EQ(subtrack, 0u);
    EXPECT_EQ(slot, 5u);
    EXPECT_EQ(aaruf_floppy_address_to_slot(ctx, 94, 0, 2, &head, &track, &subtrack, &slot),
              AARUF_ERROR_SECTOR_NOT_FOUND);

    // The whole track: both lengths on the size query, then every slot's data in physical order
    size_t length = 0;
    size_t count  = 0;
    ASSERT_EQ(aaruf_read_floppy_track(ctx, 0, 5, 0, nullptr, &length, nullptr, &count), AARUF_ERROR_BUFFER_TOO_SMALL);
    EXPECT_EQ(length, 11u * 512u);
    EXPECT_EQ(count, 12u);

    std::vector<uint8_t>          track_data(length);
    std::vector<FloppySectorInfo> track_sectors(count);
    ASSERT_EQ(aaruf_read_floppy_track(ctx, 0, 5, 0, track_data.data(), &length, track_sectors.data(), &count),
              AARUF_STATUS_OK);

    for(size_t i = 0; i < 12; i++)
        EXPECT_EQ(std::vector<uint8_t>(track_data.begin() + track_sectors[i].offset,
                                       track_data.begin() + track_sectors[i].offset + track_sectors[i].length),
                  contents[i])
            << i;

    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// Rewriting a track releases what it had and reuses its loose overflow addresses.
TEST_F(TrackLayoutFixture, RewriteTrack)
{
    const char *kFilename = "test_track_layout_rewrite.aif";
    void       *ctx       = Create(kFilename, DOS_525_DS_DD_9, 720);
    ASSERT_NE(ctx, nullptr);
    ASSERT_EQ(aaruf_set_floppy_mappings(ctx, kDos360, 2), AARUF_STATUS_OK);

    WriteProtectedTrack(ctx);

    const auto            data       = Pattern(1024, 0x30);
    const FloppySectorInfo sectors[2] = {Sector(5, 0, 1, 2, 0, SectorStatusDumped, 0, 512),
                                         Sector(5, 0, 0xF7, 6, 0, SectorStatusDumped, 512, 512)};
    const FloppyTrackInfo info       = Track(0, 5);
    ASSERT_EQ(aaruf_write_floppy_track(ctx, &info, sectors, 2, data.data(), data.size()), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);

    const auto layout = Layout(ctx, 0, 5, nullptr);
    ASSERT_EQ(layout.size(), 2u);
    EXPECT_EQ(layout[1].sectorAddress, 738u);

    // The sectors the new layout no longer has are not dumped, and the twin is gone
    uint8_t status = 0;
    int32_t res    = 0;
    for(uint64_t address : {91ULL, 92ULL, 93ULL, 94ULL, 95ULL, 96ULL, 97ULL, 739ULL})
    {
        ReadSector(ctx, address, &status, &res);
        EXPECT_EQ(res, AARUF_STATUS_SECTOR_NOT_DUMPED) << address;
    }

    // Not dumped and no longer twinned: no instance at all
    uint32_t twins = 9;
    ASSERT_EQ(aaruf_get_sector_twin_count(ctx, 94, false, &twins), AARUF_STATUS_OK);
    EXPECT_EQ(twins, 0u);

    EXPECT_EQ(ReadSector(ctx, 738, &status, &res), std::vector<uint8_t>(data.begin() + 512, data.end()));

    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// A skipped sector followed by a repeat of its ID: twin #0 not dumped, twin #1 with data.
TEST_F(TrackLayoutFixture, RepeatAfterSkippedSector)
{
    const char *kFilename = "test_track_layout_skipped.aif";
    void       *ctx       = Create(kFilename, DOS_525_DS_DD_9, 720);
    ASSERT_NE(ctx, nullptr);
    ASSERT_EQ(aaruf_set_floppy_mappings(ctx, kDos360, 2), AARUF_STATUS_OK);

    const auto             data       = Pattern(512, 0x44);
    const FloppySectorInfo sectors[2] = {Sector(6, 1, 3, 2, 0, SectorStatusNotDumped, 0, 0),
                                         Sector(6, 1, 3, 2, 0, SectorStatusDumped, 0, 512)};
    const FloppyTrackInfo  info       = Track(1, 6);
    ASSERT_EQ(aaruf_write_floppy_track(ctx, &info, sectors, 2, data.data(), data.size()), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);

    const uint64_t address = (6 * 2 + 1) * 9 + 2;
    const auto     layout  = Layout(ctx, 1, 6, nullptr);
    ASSERT_EQ(layout.size(), 2u);
    EXPECT_EQ(layout[0].sectorAddress, address);
    EXPECT_EQ(layout[0].status, SectorStatusNotDumped);
    EXPECT_EQ(layout[1].twinIndex, 1u);

    std::vector<uint8_t> twin(512);
    uint32_t             length = 512;
    uint8_t              status = 0;
    ASSERT_EQ(aaruf_read_sector_twin(ctx, address, false, 1, twin.data(), &length, &status), AARUF_STATUS_OK);
    EXPECT_EQ(twin, data);

    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// Repeats that were not imaged take their place among the twins of their address, not dumped, so the repeats
/// after them are written: there are no holes among twins.
TEST_F(TrackLayoutFixture, RepeatsAfterNotImagedRepeats)
{
    const char *kFilename = "test_track_layout_twin_holes.aif";
    void       *ctx       = Create(kFilename, DOS_525_DS_DD_9, 720);
    ASSERT_NE(ctx, nullptr);
    ASSERT_EQ(aaruf_set_floppy_mappings(ctx, kDos360, 2), AARUF_STATUS_OK);

    const auto first = Pattern(512, 0x31);
    const auto last  = Pattern(512, 0x33);

    // Track 0: sector 3 imaged, not imaged, imaged
    std::vector<uint8_t> data(first);
    data.insert(data.end(), last.begin(), last.end());
    const FloppySectorInfo imaged[3] = {Sector(0, 0, 3, 2, 0, SectorStatusDumped, 0, 512),
                                        Sector(0, 0, 3, 2, 0, SectorStatusNotDumped, 0, 0),
                                        Sector(0, 0, 3, 2, 0, SectorStatusDumped, 512, 512)};
    // A track with sectors is not unformatted, whatever its information says
    const FloppyTrackInfo  track0    = Track(0, 0, kFloppyEncodingMfm, kFloppyTrackComplete | kFloppyTrackUnformatted);
    ASSERT_EQ(aaruf_write_floppy_track(ctx, &track0, imaged, 3, data.data(), data.size()), AARUF_STATUS_OK);

    // Track 1: sector 3 not imaged twice, then imaged, appended one by one
    const FloppySectorInfo missing = Sector(1, 0, 3, 2, 0, SectorStatusNotDumped, 0, 0);
    const FloppySectorInfo present = Sector(1, 0, 3, 2, 0, SectorStatusDumped, 0, 512);
    ASSERT_EQ(aaruf_write_floppy_sector(ctx, 0, 1, 0, 0, &missing, nullptr, 0), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_write_floppy_sector(ctx, 0, 1, 0, 1, &missing, nullptr, 0), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_write_floppy_sector(ctx, 0, 1, 0, 2, &present, last.data(), 512), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    EXPECT_EQ(aaruf_verify_image(ctx), AARUF_STATUS_OK);

    for(uint16_t track = 0; track < 2; track++)
    {
        const uint64_t address = track * 2 * 9 + 2;
        FloppyTrackInfo info;
        const auto      layout = Layout(ctx, 0, track, &info);
        ASSERT_EQ(layout.size(), 3u) << track;
        EXPECT_FALSE(info.flags & kFloppyTrackUnformatted) << track;

        for(uint32_t twin = 0; twin < 3; twin++)
        {
            EXPECT_EQ(layout[twin].sectorAddress, address) << track << " " << twin;
            EXPECT_EQ(layout[twin].twinIndex, twin) << track << " " << twin;
        }

        EXPECT_EQ(layout[1].status, SectorStatusNotDumped) << track;
        EXPECT_EQ(layout[2].status, SectorStatusDumped) << track;

        std::vector<uint8_t> sector(512);
        uint32_t             length = 512;
        uint8_t              status = 0;
        ASSERT_EQ(aaruf_read_sector_twin(ctx, address, false, 2, sector.data(), &length, &status), AARUF_STATUS_OK)
            << track;
        EXPECT_EQ(sector, last) << track;

        length = 512;
        EXPECT_EQ(aaruf_read_sector_twin(ctx, address, false, 1, sector.data(), &length, &status),
                  AARUF_STATUS_SECTOR_NOT_DUMPED)
            << track;
    }

    uint8_t status = 0;
    int32_t res    = 0;
    EXPECT_EQ(ReadSector(ctx, 2, &status, &res), first);

    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// Apple 400K, written by address or by track, reads the same; by address the records are generated.
TEST_F(TrackLayoutFixture, Mac400KBothWays)
{
    const TrackLayoutMapping mac400k[5] = {Mapping(0, kFloppyMappingRegionUser, 0, 15, 0, 0, 12, 0),
                                           Mapping(192, kFloppyMappingRegionUser, 16, 31, 0, 0, 11, 0),
                                           Mapping(368, kFloppyMappingRegionUser, 32, 47, 0, 0, 10, 0),
                                           Mapping(528, kFloppyMappingRegionUser, 48, 63, 0, 0, 9, 0),
                                           Mapping(672, kFloppyMappingRegionUser, 64, 79, 0, 0, 8, 0)};
    std::vector<uint8_t>     disk(800 * 524);
    for(size_t i = 0; i < disk.size(); i++) disk[i] = static_cast<uint8_t>(i * 31 + i / 524);

    // Option A: the usual loop by address
    const char *kByAddress = "test_track_layout_mac_a.aif";
    void       *ctx        = Create(kByAddress, AppleSonySS, 800);
    ASSERT_NE(ctx, nullptr);
    ASSERT_EQ(aaruf_set_floppy_mappings(ctx, mac400k, 5), AARUF_STATUS_OK);
    for(uint64_t lba = 0; lba < 800; lba++)
        ASSERT_EQ(aaruf_write_sector_long(ctx, lba, false, disk.data() + lba * 524, SectorStatusDumped, 524),
                  AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    // Option B: by track, with the format byte
    const char *kByTrack = "test_track_layout_mac_b.aif";
    ctx                  = Create(kByTrack, AppleSonySS, 800);
    ASSERT_NE(ctx, nullptr);
    ASSERT_EQ(aaruf_set_floppy_mappings(ctx, mac400k, 5), AARUF_STATUS_OK);

    uint64_t lba = 0;
    for(uint16_t cylinder = 0; cylinder < 80; cylinder++)
    {
        const uint16_t                spt  = static_cast<uint16_t>(12 - cylinder / 16);
        const FloppyTrackInfo         info = Track(0, cylinder, kFloppyEncodingSonyGcr,
                                                   kFloppyTrackComplete | kFloppyTrackLogicalOrder, 0);
        std::vector<FloppySectorInfo> sectors;

        for(uint16_t s = 0; s < spt; s++)
        {
            FloppySectorInfo sector = Sector(cylinder, 0, s, 2, kFloppySectorNoSizeCode, SectorStatusDumped,
                                             s * 524u, 524);
            sector.idFormat         = 0x02;
            sectors.push_back(sector);
        }

        ASSERT_EQ(aaruf_write_floppy_track_long(ctx, &info, sectors.data(), sectors.size(), disk.data() + lba * 524,
                                                spt * 524u),
                  AARUF_STATUS_OK);
        lba += spt;
    }

    ASSERT_EQ(lba, 800u);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    void *a = aaruf_open(kByAddress, false, nullptr);
    void *b = aaruf_open(kByTrack, false, nullptr);
    ASSERT_NE(a, nullptr);
    ASSERT_NE(b, nullptr);

    for(uint64_t sector = 0; sector < 800; sector++)
    {
        std::vector<uint8_t> from_a(524);
        std::vector<uint8_t> from_b(524);
        uint32_t             length_a = 524;
        uint32_t             length_b = 524;
        uint8_t              status   = 0;
        ASSERT_EQ(aaruf_read_sector_long(a, sector, false, from_a.data(), &length_a, &status), AARUF_STATUS_OK);
        ASSERT_EQ(aaruf_read_sector_long(b, sector, false, from_b.data(), &length_b, &status), AARUF_STATUS_OK);
        EXPECT_EQ(from_a, from_b) << sector;
        EXPECT_EQ(std::vector<uint8_t>(disk.begin() + sector * 524, disk.begin() + (sector + 1) * 524), from_a)
            << sector;
    }

    // Generated records: IDs 0..spt-1 in order, LogicalOrder, at their mapped addresses
    FloppyTrackInfo info;
    const auto      generated = Layout(a, 0, 17, &info);
    ASSERT_EQ(generated.size(), 11u);
    EXPECT_EQ(info.flags, kFloppyTrackLogicalOrder | kFloppyTrackMapped);
    for(uint16_t s = 0; s < 11; s++)
    {
        EXPECT_EQ(generated[s].idSector, s);
        EXPECT_EQ(generated[s].sectorAddress, 192u + 11u + s);
    }

    // The track written physically keeps its format byte and its long sectors
    const auto physical = Layout(b, 0, 17, &info);
    ASSERT_EQ(physical.size(), 11u);
    EXPECT_EQ(physical[3].idFormat, 0x02);
    EXPECT_EQ(info.encoding, kFloppyEncodingSonyGcr);

    std::vector<uint8_t> long_sector(524);
    uint32_t             length = 524;
    FloppySectorInfo     sector;
    ASSERT_EQ(aaruf_read_floppy_sector_long(b, 0, 17, 0, 3, long_sector.data(), &length, &sector), AARUF_STATUS_OK);
    EXPECT_EQ(length, 524u);
    EXPECT_EQ(long_sector, std::vector<uint8_t>(disk.begin() + 206 * 524, disk.begin() + 207 * 524));

    EXPECT_EQ(aaruf_close(a), AARUF_STATUS_OK);
    EXPECT_EQ(aaruf_close(b), AARUF_STATUS_OK);
    remove(kByAddress);
    remove(kByTrack);
}

/// Writing by address where no mapping covers the sector creates no record; a track write replaces generated ones.
TEST_F(TrackLayoutFixture, GeneratedRecordsReplacedByTrackWrite)
{
    const char *kFilename = "test_track_layout_generated.aif";
    void       *ctx       = Create(kFilename, DOS_525_DS_DD_9, 720, 4);
    ASSERT_NE(ctx, nullptr);
    const TrackLayoutMapping user = Mapping(0, kFloppyMappingRegionUser, 0, 39, 0, 1, 9, 1);
    ASSERT_EQ(aaruf_set_floppy_mappings(ctx, &user, 1), AARUF_STATUS_OK);

    for(uint64_t lba = 0; lba < 18; lba++)
    {
        const auto data = Pattern(512, static_cast<uint8_t>(lba));
        ASSERT_EQ(aaruf_write_sector(ctx, lba, false, data.data(), SectorStatusDumped, 512), AARUF_STATUS_OK);
    }

    // The overflow area exists but no mapping covers it: no record
    const auto loose = Pattern(512, 0xAB);
    ASSERT_EQ(aaruf_write_sector(ctx, 720, false, loose.data(), SectorStatusDumped, 512), AARUF_STATUS_OK);

    size_t tracks = 0;
    ASSERT_EQ(aaruf_get_floppy_tracks(ctx, nullptr, &tracks), AARUF_ERROR_BUFFER_TOO_SMALL);
    EXPECT_EQ(tracks, 2u);

    // Track 0 head 1 written physically in another order replaces its generated records
    std::vector<FloppySectorInfo> sectors;
    std::vector<uint8_t>          data;
    const uint16_t                order[9] = {1, 6, 2, 7, 3, 8, 4, 9, 5};
    for(uint16_t r : order)
    {
        const auto bytes = Pattern(512, static_cast<uint8_t>(0x80 + r));
        sectors.push_back(Sector(0, 1, r, 2, 0, SectorStatusDumped, static_cast<uint32_t>(data.size()), 512));
        data.insert(data.end(), bytes.begin(), bytes.end());
    }

    const FloppyTrackInfo info = Track(1, 0);
    ASSERT_EQ(aaruf_write_floppy_track(ctx, &info, sectors.data(), sectors.size(), data.data(), data.size()),
              AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);

    FloppyTrackInfo track_info;
    const auto      head1 = Layout(ctx, 1, 0, &track_info);
    ASSERT_EQ(head1.size(), 9u);
    EXPECT_EQ(track_info.flags, kFloppyTrackComplete | kFloppyTrackMapped);
    for(size_t i = 0; i < 9; i++) EXPECT_EQ(head1[i].idSector, order[i]);

    const auto head0 = Layout(ctx, 0, 0, &track_info);
    ASSERT_EQ(head0.size(), 9u);
    EXPECT_EQ(track_info.flags, kFloppyTrackLogicalOrder | kFloppyTrackMapped);

    // Sector 6 of head 1 is at LBA 9 + 5 with the physical write's data
    uint8_t status = 0;
    int32_t res    = 0;
    EXPECT_EQ(ReadSector(ctx, 14, &status, &res), Pattern(512, 0x86));

    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// An image created with no sectors gets flux captures, then its geometry from the mappings, then its tracks.
TEST_F(TrackLayoutFixture, FluxFirstThenMappings)
{
    const char *kFilename = "test_track_layout_flux_first.aif";
    void       *ctx       = Create(kFilename, DOS_525_DS_DD_9, 0);
    ASSERT_NE(ctx, nullptr);

    const auto flux  = Pattern(4096, 0x11);
    const auto index = Pattern(16, 0x22);
    ASSERT_EQ(aaruf_write_flux_capture(ctx, 0, 0, 0, 0, 41619, 41619, flux.data(), static_cast<uint32_t>(flux.size()),
                                       index.data(), static_cast<uint32_t>(index.size())),
              AARUF_STATUS_OK);

    ASSERT_EQ(aaruf_set_floppy_mappings(ctx, kDos360, 2), AARUF_STATUS_OK);

    std::vector<FloppySectorInfo> sectors;
    std::vector<uint8_t>          data;
    for(uint16_t r = 1; r <= 9; r++)
    {
        const auto bytes = Pattern(512, static_cast<uint8_t>(r));
        sectors.push_back(Sector(0, 0, r, 2, 0, SectorStatusDumped, static_cast<uint32_t>(data.size()), 512));
        data.insert(data.end(), bytes.begin(), bytes.end());
    }

    const FloppyTrackInfo info = Track(0, 0);
    ASSERT_EQ(aaruf_write_floppy_track(ctx, &info, sectors.data(), sectors.size(), data.data(), data.size()),
              AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);

    ImageInfo image_info;
    ASSERT_EQ(aaruf_get_image_info(ctx, &image_info), AARUF_STATUS_OK);
    EXPECT_EQ(image_info.Sectors, 720u);

    uint8_t status = 0;
    int32_t res    = 0;
    EXPECT_EQ(ReadSector(ctx, 4, &status, &res), Pattern(512, 5));

    size_t captures = 0;
    EXPECT_EQ(aaruf_get_flux_captures(ctx, nullptr, &captures), AARUF_ERROR_BUFFER_TOO_SMALL);
    EXPECT_GT(captures, 0u);

    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// An image created with no sectors keeps the information of a track set before any sector, and stays without a
/// track layout when only a skew table was set.
TEST_F(TrackLayoutFixture, TrackInfoOnImageCreatedWithNoSectors)
{
    const char *kFilename = "test_track_layout_info_first.aif";
    void       *ctx       = Create(kFilename, DOS_525_DS_DD_9, 0);
    ASSERT_NE(ctx, nullptr);

    const auto flux  = Pattern(4096, 0x11);
    const auto index = Pattern(16, 0x22);
    ASSERT_EQ(aaruf_write_flux_capture(ctx, 0, 0, 0, 0, 41619, 41619, flux.data(), static_cast<uint32_t>(flux.size()),
                                       index.data(), static_cast<uint32_t>(index.size())),
              AARUF_STATUS_OK);

    const FloppyTrackInfo blank = Track(0, 5, kFloppyEncodingMfm, kFloppyTrackUnformatted);
    ASSERT_EQ(aaruf_set_floppy_track_info(ctx, &blank), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);

    FloppyTrackInfo tracks[2];
    size_t          count = 2;
    ASSERT_EQ(aaruf_get_floppy_tracks(ctx, tracks, &count), AARUF_STATUS_OK);
    ASSERT_EQ(count, 1u);
    EXPECT_EQ(tracks[0].track, 5);
    EXPECT_TRUE(tracks[0].flags & kFloppyTrackUnformatted);

    size_t captures = 0;
    EXPECT_EQ(aaruf_get_flux_captures(ctx, nullptr, &captures), AARUF_ERROR_BUFFER_TOO_SMALL);
    EXPECT_GT(captures, 0u);
    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);

    // Flux captures and a skew table only: no track layout, the image stays one of flux captures
    ctx = Create(kFilename, DOS_525_DS_DD_9, 0);
    ASSERT_NE(ctx, nullptr);
    ASSERT_EQ(aaruf_write_flux_capture(ctx, 0, 0, 0, 0, 41619, 41619, flux.data(), static_cast<uint32_t>(flux.size()),
                                       index.data(), static_cast<uint32_t>(index.size())),
              AARUF_STATUS_OK);
    const uint16_t skew[2] = {1, 0};
    ASSERT_EQ(aaruf_set_floppy_skew_table(ctx, 1, skew, 2), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    count = 2;
    EXPECT_EQ(aaruf_get_floppy_tracks(ctx, tracks, &count), AARUF_STATUS_OK);
    EXPECT_EQ(count, 0u);

    uint8_t  sector[512];
    uint32_t length = 512;
    uint8_t  status = 0;
    EXPECT_EQ(aaruf_read_sector(ctx, 0, false, sector, &length, &status), AARUF_ERROR_USER_DATA_NOT_PRESENT);
    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// Loose overflow addresses grow the DDT, across a checkpoint and a resume, without moving earlier sectors.
TEST_F(TrackLayoutFixture, OverflowGrowsAcrossCheckpointAndResume)
{
    const char *kFilename = "test_track_layout_growth.aif";
    void       *ctx       = Create(kFilename, DOS_525_DS_DD_9, 720);
    ASSERT_NE(ctx, nullptr);
    ASSERT_EQ(aaruf_set_floppy_mappings(ctx, kDos360, 2), AARUF_STATUS_OK);

    // Every track gets one sector no mapping covers
    auto write_track = [&](void *context, const uint16_t cylinder) {
        const auto             data      = Pattern(1024, static_cast<uint8_t>(cylinder));
        const FloppySectorInfo sectors[2] = {Sector(cylinder, 0, 1, 2, 0, SectorStatusDumped, 0, 512),
                                             Sector(cylinder, 0, 0x40, 2, 0, SectorStatusDumped, 512, 512)};
        const FloppyTrackInfo  info       = Track(0, cylinder);
        EXPECT_EQ(aaruf_write_floppy_track(context, &info, sectors, 2, data.data(), data.size()), AARUF_STATUS_OK);
    };

    for(uint16_t cylinder = 0; cylinder < 3; cylinder++) write_track(ctx, cylinder);
    ASSERT_EQ(aaruf_flush(ctx), AARUF_STATUS_OK);
    for(uint16_t cylinder = 3; cylinder < 5; cylinder++) write_track(ctx, cylinder);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, true, kOptions);
    ASSERT_NE(ctx, nullptr);
    for(uint16_t cylinder = 5; cylinder < 7; cylinder++) write_track(ctx, cylinder);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    EXPECT_EQ(aaruf_verify_image(ctx), AARUF_STATUS_OK);

    for(uint16_t cylinder = 0; cylinder < 7; cylinder++)
    {
        const auto layout = Layout(ctx, 0, cylinder, nullptr);
        ASSERT_EQ(layout.size(), 2u) << cylinder;

        // Loose addresses after the 18 the overflow mapping reserves, in the order the tracks were written
        EXPECT_EQ(layout[1].sectorAddress, 720u + 18u + cylinder) << cylinder;
        EXPECT_EQ(layout[1].addressKind, kFloppyAddressOverflow);

        const auto data   = Pattern(1024, static_cast<uint8_t>(cylinder));
        uint8_t    status = 0;
        int32_t    res    = 0;
        EXPECT_EQ(ReadSector(ctx, layout[1].sectorAddress, &status, &res),
                  std::vector<uint8_t>(data.begin() + 512, data.end()))
            << cylinder;
        EXPECT_EQ(ReadSector(ctx, cylinder * 18u, &status, &res), std::vector<uint8_t>(data.begin(), data.begin() + 512))
            << cylinder;
    }

    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// FM tracks of 26 sectors of 128 bytes, an unformatted track, and a cleared track.
TEST_F(TrackLayoutFixture, FmUnformattedAndCleared)
{
    const char *kFilename = "test_track_layout_fm.aif";
    void       *ctx       = aaruf_create(kFilename, IBM23FD, 128, 77 * 26, 0, 0, kOptions,
                                         reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);
    ASSERT_NE(ctx, nullptr);

    const TrackLayoutMapping ibm = Mapping(0, kFloppyMappingRegionUser, 0, 76, 0, 0, 26, 1, 128, 0);
    ASSERT_EQ(aaruf_set_floppy_mappings(ctx, &ibm, 1), AARUF_STATUS_OK);

    std::vector<FloppySectorInfo> sectors;
    std::vector<uint8_t>          data;
    for(uint16_t r = 1; r <= 26; r++)
    {
        const auto bytes = Pattern(128, static_cast<uint8_t>(r));
        sectors.push_back(Sector(1, 0, r, 0, 0, SectorStatusDumped, static_cast<uint32_t>(data.size()), 128));
        data.insert(data.end(), bytes.begin(), bytes.end());
    }

    FloppyTrackInfo info = Track(0, 1, kFloppyEncodingFm, kFloppyTrackComplete, 125);
    info.rpm             = 360;
    ASSERT_EQ(aaruf_write_floppy_track(ctx, &info, sectors.data(), sectors.size(), data.data(), data.size()),
              AARUF_STATUS_OK);

    // Track 2 is unformatted, track 3 written then cleared
    FloppyTrackInfo unformatted = Track(0, 2, kFloppyEncodingFm, kFloppyTrackComplete | kFloppyTrackUnformatted, 125);
    ASSERT_EQ(aaruf_set_floppy_track_info(ctx, &unformatted), AARUF_STATUS_OK);

    for(auto &sector : sectors) sector.idCylinder = 3;
    info.track = 3;
    ASSERT_EQ(aaruf_write_floppy_track(ctx, &info, sectors.data(), sectors.size(), data.data(), data.size()),
              AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_clear_floppy_track(ctx, 0, 3, 0), AARUF_STATUS_OK);

    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);

    FloppyTrackInfo track_info;
    const auto      fm = Layout(ctx, 0, 1, &track_info);
    ASSERT_EQ(fm.size(), 26u);
    EXPECT_EQ(track_info.encoding, kFloppyEncodingFm);
    EXPECT_EQ(track_info.dataRateKbps, 125);
    EXPECT_EQ(track_info.rpm, 360);
    EXPECT_EQ(fm[25].sectorAddress, 26u + 25u);
    EXPECT_EQ(fm[25].length, 128u);

    size_t count = 0;
    EXPECT_EQ(aaruf_get_floppy_track_layout(ctx, 0, 2, 0, &track_info, nullptr, &count), AARUF_STATUS_OK);
    EXPECT_EQ(count, 0u);
    EXPECT_EQ(track_info.flags, kFloppyTrackComplete | kFloppyTrackUnformatted);

    EXPECT_EQ(aaruf_get_floppy_track_layout(ctx, 0, 3, 0, &track_info, nullptr, &count), AARUF_ERROR_TRACK_NOT_FOUND);

    uint8_t status = 0;
    int32_t res    = 0;
    std::vector<uint8_t> sector(128);
    uint32_t             length = 128;
    EXPECT_EQ(aaruf_read_sector(ctx, 3 * 26, false, sector.data(), &length, &status), AARUF_STATUS_SECTOR_NOT_DUMPED);
    (void)res;

    size_t tracks = 0;
    ASSERT_EQ(aaruf_get_floppy_tracks(ctx, nullptr, &tracks), AARUF_ERROR_BUFFER_TOO_SMALL);
    std::vector<FloppyTrackInfo> list(tracks);
    ASSERT_EQ(aaruf_get_floppy_tracks(ctx, list.data(), &tracks), AARUF_STATUS_OK);
    ASSERT_EQ(tracks, 2u);
    EXPECT_EQ(list[0].track, 1u);
    EXPECT_EQ(list[1].track, 2u);

    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// Floppy tags of a sector, written by slot, follow it: twins included.
TEST_F(TrackLayoutFixture, TagsBySlot)
{
    const char *kFilename = "test_track_layout_tags.aif";
    void       *ctx       = Create(kFilename, DOS_525_DS_DD_9, 720);
    ASSERT_NE(ctx, nullptr);
    ASSERT_EQ(aaruf_set_floppy_mappings(ctx, kDos360, 2), AARUF_STATUS_OK);

    WriteProtectedTrack(ctx);

    const uint8_t first[10]{0xA1, 0xA1, 0xA1, 0xFE, 5, 0, 5, 2, 0x11, 0x22};
    const uint8_t second[10]{0xA1, 0xA1, 0xA1, 0xFE, 5, 0, 5, 2, 0x33, 0x44};
    ASSERT_EQ(aaruf_write_floppy_sector_tag(ctx, 0, 5, 0, 4, kSectorTagFloppyAddressMark, first, 10), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_write_floppy_sector_tag(ctx, 0, 5, 0, 5, kSectorTagFloppyAddressMark, second, 10),
              AARUF_STATUS_OK);
    EXPECT_EQ(aaruf_write_floppy_sector_tag(ctx, 0, 5, 0, 10, kSectorTagFloppyAddressMark, second, 10),
              AARUF_ERROR_SECTOR_NOT_FOUND);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);

    uint8_t  mark[16];
    uint32_t length = sizeof(mark);
    ASSERT_EQ(aaruf_read_floppy_sector_tag(ctx, 0, 5, 0, 4, kSectorTagFloppyAddressMark, mark, &length),
              AARUF_STATUS_OK);
    EXPECT_EQ(memcmp(mark, first, 10), 0);
    length = sizeof(mark);
    ASSERT_EQ(aaruf_read_floppy_sector_tag(ctx, 0, 5, 0, 5, kSectorTagFloppyAddressMark, mark, &length),
              AARUF_STATUS_OK);
    EXPECT_EQ(memcmp(mark, second, 10), 0);

    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// A damaged track layout block is recovered with erasure coding.
TEST_F(TrackLayoutFixture, ErasureCodingRecoversBlock)
{
    const char *kFilename = "test_track_layout_ec.aif";
    void       *ctx       = Create(kFilename, DOS_525_DS_DD_9, 720);
    ASSERT_NE(ctx, nullptr);
    ASSERT_EQ(aaruf_set_erasure_coding(ctx, 1, 4, 2), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_set_floppy_mappings(ctx, kDos360, 2), AARUF_STATUS_OK);
    WriteProtectedTrack(ctx);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    FILE *file = fopen(kFilename, "r+b");
    ASSERT_NE(file, nullptr);
    std::vector<uint8_t> bytes;
    fseek(file, 0, SEEK_END);
    bytes.resize(static_cast<size_t>(ftell(file)));
    fseek(file, 0, SEEK_SET);
    ASSERT_EQ(fread(bytes.data(), 1, bytes.size(), file), bytes.size());
    size_t position = 0;
    for(size_t i = 0; i + 4 <= bytes.size() && position == 0; i++)
        if(memcmp(bytes.data() + i, "TKLY", 4) == 0) position = i;
    ASSERT_NE(position, 0u);
    fseek(file, static_cast<long>(position + sizeof(TrackLayoutHeader) + 2), SEEK_SET);
    const uint8_t garbage = static_cast<uint8_t>(bytes[position + sizeof(TrackLayoutHeader) + 2] ^ 0xFF);
    fwrite(&garbage, 1, 1, file);
    fclose(file);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    EXPECT_EQ(Layout(ctx, 0, 5, nullptr).size(), 12u);
    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// Apple II DOS 3.3 numbers the sectors of a track in another order than their IDs: a skew table gives it.
TEST_F(TrackLayoutFixture, SkewTable)
{
    const char *kFilename = "test_track_layout_skew.aif";
    void       *ctx = aaruf_create(kFilename, Apple33SS, 256, 560, 0, 0, kOptions,
                                   reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);
    ASSERT_NE(ctx, nullptr);

    // Position in the track (logical sector) of each physical sector ID
    const uint16_t dos33[16] = {0, 7, 14, 6, 13, 5, 12, 4, 11, 3, 10, 2, 9, 1, 8, 15};
    const uint16_t repeated[3] = {0, 1, 1};

    EXPECT_EQ(aaruf_set_floppy_skew_table(ctx, 1, repeated, 3), AARUF_ERROR_INVALID_FLOPPY_MAPPING);
    EXPECT_EQ(aaruf_set_floppy_skew_table(ctx, 0, dos33, 16), AARUF_ERROR_INVALID_FLOPPY_MAPPING);
    ASSERT_EQ(aaruf_set_floppy_skew_table(ctx, 1, dos33, 16), AARUF_STATUS_OK);

    TrackLayoutMapping mapping = Mapping(0, kFloppyMappingRegionUser, 0, 34, 0, 0, 16, 0, 256, 1);
    mapping.skewTable          = 2;
    EXPECT_EQ(aaruf_set_floppy_mappings(ctx, &mapping, 1), AARUF_ERROR_INVALID_FLOPPY_MAPPING) << "table not set";
    mapping.skewTable       = 1;
    mapping.sectorsPerTrack = 13;
    mapping.lastCylinder    = 42;
    EXPECT_EQ(aaruf_set_floppy_mappings(ctx, &mapping, 1), AARUF_ERROR_INVALID_FLOPPY_MAPPING) << "wrong length";
    mapping.sectorsPerTrack = 16;
    mapping.lastCylinder    = 34;
    ASSERT_EQ(aaruf_set_floppy_mappings(ctx, &mapping, 1), AARUF_STATUS_OK);

    // Track 3, sectors in physical ID order
    std::vector<FloppySectorInfo> sectors;
    std::vector<uint8_t>          data;
    for(uint16_t id = 0; id < 16; id++)
    {
        const auto bytes = Pattern(256, static_cast<uint8_t>(id));
        sectors.push_back(Sector(3, 0, id, 1, 0, SectorStatusDumped, static_cast<uint32_t>(data.size()), 256));
        data.insert(data.end(), bytes.begin(), bytes.end());
    }

    const FloppyTrackInfo info = Track(0, 3, kFloppyEncodingAppleGcr62, kFloppyTrackComplete, 0);
    ASSERT_EQ(aaruf_write_floppy_track(ctx, &info, sectors.data(), sectors.size(), data.data(), data.size()),
              AARUF_STATUS_OK);

    // A sector written by address gets the ID its position has
    const auto by_address = Pattern(256, 0xEE);
    ASSERT_EQ(aaruf_write_sector(ctx, 4 * 16 + 7, false, by_address.data(), SectorStatusDumped, 256), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    EXPECT_EQ(aaruf_verify_image(ctx), AARUF_STATUS_OK);

    const auto layout = Layout(ctx, 0, 3, nullptr);
    ASSERT_EQ(layout.size(), 16u);

    for(uint16_t id = 0; id < 16; id++)
    {
        EXPECT_EQ(layout[id].sectorAddress, 3u * 16u + dos33[id]) << id;

        std::vector<uint8_t> sector(256);
        uint32_t             length = 256;
        uint8_t              status = 0;
        ASSERT_EQ(aaruf_read_sector(ctx, 3 * 16 + dos33[id], false, sector.data(), &length, &status), AARUF_STATUS_OK);
        EXPECT_EQ(sector, Pattern(256, static_cast<uint8_t>(id))) << id;
    }

    // Position 7 of track 4 is sector ID 1
    const auto generated = Layout(ctx, 0, 4, nullptr);
    ASSERT_EQ(generated.size(), 1u);
    EXPECT_EQ(generated[0].idSector, 1);

    uint16_t table[16];
    size_t   count = 16;
    ASSERT_EQ(aaruf_get_floppy_skew_table(ctx, 1, table, &count), AARUF_STATUS_OK);
    ASSERT_EQ(count, 16u);
    EXPECT_EQ(memcmp(table, dos33, sizeof(dos33)), 0);

    uint64_t address = 0;
    uint8_t  kind    = 0;
    ASSERT_EQ(aaruf_floppy_chs_to_address(ctx, 0, 10, 2, &address, &kind), AARUF_STATUS_OK);
    EXPECT_EQ(address, 10u * 16u + 14u);

    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}


/// Some systems record head 0 in the IDs of both sides: a mapping that does not check the ID head maps them.
TEST_F(TrackLayoutFixture, MappingFlagsSkipIdChecks)
{
    const char *kFilename = "test_track_layout_flags.aif";

    TrackLayoutMapping mapping = Mapping(0, kFloppyMappingRegionUser, 0, 39, 0, 1, 9, 1);
    mapping.flags              = 0x08;

    void *ctx = Create(kFilename, DOS_525_DS_DD_9, 720);
    ASSERT_NE(ctx, nullptr);
    EXPECT_EQ(aaruf_set_floppy_mappings(ctx, &mapping, 1), AARUF_ERROR_INVALID_FLOPPY_MAPPING) << "unknown flag";

    // Track 2 of side 1, its IDs saying head 0 and cylinder 7
    std::vector<FloppySectorInfo> sectors;
    std::vector<uint8_t>          data;
    for(uint16_t id = 1; id <= 9; id++)
    {
        const auto bytes = Pattern(512, static_cast<uint8_t>(id));
        sectors.push_back(Sector(7, 0, id, 2, 0, SectorStatusDumped, static_cast<uint32_t>(data.size()), 512));
        data.insert(data.end(), bytes.begin(), bytes.end());
    }
    const FloppyTrackInfo info = Track(1, 2);

    // Checking only the cylinder leaves them in the overflow area
    mapping.flags = kFloppyMappingAnyIdHead;
    ASSERT_EQ(aaruf_set_floppy_mappings(ctx, &mapping, 1), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_write_floppy_track(ctx, &info, sectors.data(), sectors.size(), data.data(), data.size()),
              AARUF_STATUS_OK);
    auto layout = Layout(ctx, 1, 2, nullptr);
    ASSERT_EQ(layout.size(), 9u);
    EXPECT_EQ(layout[0].addressKind, kFloppyAddressOverflow);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);

    ctx = Create(kFilename, DOS_525_DS_DD_9, 720);
    ASSERT_NE(ctx, nullptr);
    mapping.flags = kFloppyMappingAnyIdHead | kFloppyMappingAnyIdCylinder;
    ASSERT_EQ(aaruf_set_floppy_mappings(ctx, &mapping, 1), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_write_floppy_track(ctx, &info, sectors.data(), sectors.size(), data.data(), data.size()),
              AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    EXPECT_EQ(aaruf_verify_image(ctx), AARUF_STATUS_OK);

    TrackLayoutMapping stored[2];
    size_t             count = 2;
    ASSERT_EQ(aaruf_get_floppy_mappings(ctx, stored, &count), AARUF_STATUS_OK);
    ASSERT_EQ(count, 1u);
    EXPECT_EQ(stored[0].flags, kFloppyMappingAnyIdHead | kFloppyMappingAnyIdCylinder);

    FloppyTrackInfo stored_info;
    layout = Layout(ctx, 1, 2, &stored_info);
    ASSERT_EQ(layout.size(), 9u);
    EXPECT_TRUE(stored_info.flags & kFloppyTrackMapped);

    for(uint16_t id = 1; id <= 9; id++)
    {
        EXPECT_EQ(layout[id - 1].addressKind, kFloppyAddressUser) << id;
        EXPECT_EQ(layout[id - 1].sectorAddress, (2u * 2u + 1u) * 9u + id - 1u) << id;
        EXPECT_EQ(layout[id - 1].idHead, 0) << id;

        uint8_t status = 0;
        int32_t res    = 0;
        EXPECT_EQ(ReadSector(ctx, (2 * 2 + 1) * 9 + id - 1, &status, &res), Pattern(512, static_cast<uint8_t>(id)))
            << id;
    }

    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// Some formats leave gaps among their sector IDs, as IDs 1 to 4 and 9: a skew table with holes maps them.
TEST_F(TrackLayoutFixture, SkewTableWithHoles)
{
    const char     *kFilename = "test_track_layout_skew_holes.aif";
    const uint16_t  kHole     = AARUF_FLOPPY_SKEW_NO_SECTOR;
    void           *ctx       = aaruf_create(kFilename, DOS_525_DS_DD_9, 1024, 10, 0, 0, kOptions,
                                             reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);
    ASSERT_NE(ctx, nullptr);

    const uint16_t holes[9]       = {0, 1, 2, 3, kHole, kHole, kHole, kHole, 4};
    const uint16_t only_holes[2]  = {kHole, kHole};
    const uint16_t out_of_range[3] = {0, 2, kHole};

    EXPECT_EQ(aaruf_set_floppy_skew_table(ctx, 1, only_holes, 2), AARUF_ERROR_INVALID_FLOPPY_MAPPING);
    EXPECT_EQ(aaruf_set_floppy_skew_table(ctx, 1, out_of_range, 3), AARUF_ERROR_INVALID_FLOPPY_MAPPING);
    ASSERT_EQ(aaruf_set_floppy_skew_table(ctx, 1, holes, 9), AARUF_STATUS_OK);

    TrackLayoutMapping mapping = Mapping(0, kFloppyMappingRegionUser, 0, 1, 0, 0, 9, 1, 1024, 3);
    mapping.skewTable          = 1;
    EXPECT_EQ(aaruf_set_floppy_mappings(ctx, &mapping, 1), AARUF_ERROR_INVALID_FLOPPY_MAPPING)
        << "as many sectors as entries, not positions";
    mapping.sectorsPerTrack = 5;
    ASSERT_EQ(aaruf_set_floppy_mappings(ctx, &mapping, 1), AARUF_STATUS_OK);

    // Track 0: the five sectors, and a sector 5 the format does not have
    const uint16_t                ids[6] = {1, 2, 3, 4, 9, 5};
    std::vector<FloppySectorInfo> sectors;
    std::vector<uint8_t>          data;
    for(const uint16_t id : ids)
    {
        const auto bytes = Pattern(1024, static_cast<uint8_t>(id));
        sectors.push_back(Sector(0, 0, id, 3, 0, SectorStatusDumped, static_cast<uint32_t>(data.size()), 1024));
        data.insert(data.end(), bytes.begin(), bytes.end());
    }

    const FloppyTrackInfo info = Track(0, 0);
    ASSERT_EQ(aaruf_write_floppy_track(ctx, &info, sectors.data(), sectors.size(), data.data(), data.size()),
              AARUF_STATUS_OK);

    // Position 4 of track 1 is sector ID 9
    const auto by_address = Pattern(1024, 0xEE);
    ASSERT_EQ(aaruf_write_sector(ctx, 5 + 4, false, by_address.data(), SectorStatusDumped, 1024), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    EXPECT_EQ(aaruf_verify_image(ctx), AARUF_STATUS_OK);

    const auto layout = Layout(ctx, 0, 0, nullptr);
    ASSERT_EQ(layout.size(), 6u);

    for(size_t i = 0; i < 5; i++)
    {
        EXPECT_EQ(layout[i].addressKind, kFloppyAddressUser) << i;
        EXPECT_EQ(layout[i].sectorAddress, i) << i;

        std::vector<uint8_t> sector(1024);
        uint32_t             length = 1024;
        uint8_t              status = 0;
        ASSERT_EQ(aaruf_read_sector(ctx, i, false, sector.data(), &length, &status), AARUF_STATUS_OK);
        EXPECT_EQ(sector, Pattern(1024, static_cast<uint8_t>(ids[i]))) << i;
    }

    EXPECT_EQ(layout[5].addressKind, kFloppyAddressOverflow) << "sector 5 is a hole";

    const auto generated = Layout(ctx, 0, 1, nullptr);
    ASSERT_EQ(generated.size(), 1u);
    EXPECT_EQ(generated[0].idSector, 9);

    uint16_t table[9];
    size_t   count = 9;
    ASSERT_EQ(aaruf_get_floppy_skew_table(ctx, 1, table, &count), AARUF_STATUS_OK);
    ASSERT_EQ(count, 9u);
    EXPECT_EQ(memcmp(table, holes, sizeof(holes)), 0);

    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// A sector not dumped has the size of the mapping that covers it, not the image's largest one.
TEST_F(TrackLayoutFixture, NotDumpedSectorsHaveTheirMappingsSize)
{
    const char *kFilename = "test_track_layout_nominal.aif";
    void       *ctx       = aaruf_create(kFilename, DOS_525_DS_DD_9, 1024, 720, 0, 0, kOptions,
                                         reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);
    ASSERT_NE(ctx, nullptr);
    ASSERT_EQ(aaruf_set_floppy_mappings(ctx, kDos360, 2), AARUF_STATUS_OK);
    WriteProtectedTrack(ctx);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);

    uint32_t length = 0;
    uint8_t  status = 0;
    EXPECT_EQ(aaruf_read_sector(ctx, 98, false, nullptr, &length, &status), AARUF_STATUS_SECTOR_NOT_DUMPED);
    EXPECT_EQ(length, 512u) << "sector 9 of track 5, an ID with no data field, in the user mapping";

    length = 0;
    EXPECT_EQ(aaruf_read_sector(ctx, 720 + 5, false, nullptr, &length, &status), AARUF_STATUS_SECTOR_NOT_DUMPED);
    EXPECT_EQ(length, 512u) << "a sector of the overflow mapping";

    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// A data field running past the index keeps how many of its bytes are on the medium; more than its length is refused.
TEST_F(TrackLayoutFixture, DataOnMedium)
{
    const char *kFilename = "test_track_layout_data_on_medium.aif";
    void       *ctx       = Create(kFilename, DOS_525_DS_DD_9, 720);
    ASSERT_NE(ctx, nullptr);
    ASSERT_EQ(aaruf_set_floppy_mappings(ctx, kDos360, 2), AARUF_STATUS_OK);

    const auto            data = Pattern(512, 0x40);
    const FloppyTrackInfo info = Track(0, 3);
    FloppySectorInfo sector = Sector(3, 0, 1, 2, kFloppySectorDataWrapsIndex, SectorStatusErrored, 0, 512);

    sector.dataOnMedium = 513;
    EXPECT_EQ(aaruf_write_floppy_track(ctx, &info, &sector, 1, data.data(), data.size()),
              AARUF_ERROR_INCORRECT_DATA_SIZE);

    sector.dataOnMedium = 300;
    ASSERT_EQ(aaruf_write_floppy_track(ctx, &info, &sector, 1, data.data(), data.size()), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);

    const auto layout = Layout(ctx, 0, 3, nullptr);
    ASSERT_EQ(layout.size(), 1u);
    EXPECT_EQ(layout[0].dataOnMedium, 300u);
    EXPECT_EQ(layout[0].flags & kFloppySectorDataWrapsIndex, kFloppySectorDataWrapsIndex);

    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// Commodore drives number their tracks from 1: a mapping with IdCylinderFromOne covers sectors whose ID cylinder is
/// the physical track plus one.
TEST_F(TrackLayoutFixture, IdCylinderFromOneMapping)
{
    const char *kFilename = "test_track_layout_id_cylinder_from_one.aif";

    TrackLayoutMapping mapping = Mapping(0, kFloppyMappingRegionUser, 0, 39, 0, 0, 9, 1);
    mapping.flags              = kFloppyMappingIdCylinderFromOne;

    void *ctx = Create(kFilename, DOS_525_SS_DD_9, 360, 360);
    ASSERT_NE(ctx, nullptr);
    ASSERT_EQ(aaruf_set_floppy_mappings(ctx, &mapping, 1), AARUF_STATUS_OK);

    // Physical track 4 holds sectors whose IDs say cylinder 5
    std::vector<FloppySectorInfo> sectors;
    std::vector<uint8_t>          data;
    for(uint16_t id = 1; id <= 9; id++)
    {
        const auto bytes = Pattern(512, static_cast<uint8_t>(id));
        sectors.push_back(Sector(5, 0, id, 2, 0, SectorStatusDumped, static_cast<uint32_t>(data.size()), 512));
        data.insert(data.end(), bytes.begin(), bytes.end());
    }
    const FloppyTrackInfo info = Track(0, 4);
    ASSERT_EQ(aaruf_write_floppy_track(ctx, &info, sectors.data(), sectors.size(), data.data(), data.size()),
              AARUF_STATUS_OK);

    // Written by address, cylinder 7 goes to physical track 7 with its ID saying 8
    const auto by_address = Pattern(512, 0x77);
    ASSERT_EQ(aaruf_write_sector(ctx, 7 * 9, false, by_address.data(), SectorStatusDumped, 512), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    EXPECT_EQ(aaruf_verify_image(ctx), AARUF_STATUS_OK);

    auto layout = Layout(ctx, 0, 4, nullptr);
    ASSERT_EQ(layout.size(), 9u);
    for(uint16_t id = 1; id <= 9; id++)
    {
        EXPECT_EQ(layout[id - 1].addressKind, kFloppyAddressUser) << id;
        EXPECT_EQ(layout[id - 1].sectorAddress, 4u * 9u + id - 1u) << id;
    }

    layout = Layout(ctx, 0, 7, nullptr);
    ASSERT_EQ(layout.size(), 1u);
    EXPECT_EQ(layout[0].idCylinder, 8u);
    EXPECT_EQ(layout[0].sectorAddress, 7u * 9u);

    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// E-mu Emulator II disks number their tracks 2 × cylinder + head: a mapping with IdCylinderIsTrack covers sectors whose
/// ID cylinder is that logical track number, and not those whose ID cylinder is the physical track.
TEST_F(TrackLayoutFixture, IdCylinderIsTrackMapping)
{
    const char *kFilename = "test_track_layout_id_cylinder_is_track.aif";

    TrackLayoutMapping mapping = Mapping(0, kFloppyMappingRegionUser, 0, 79, 0, 1, 1, 1);
    mapping.flags              = kFloppyMappingIdCylinderIsTrack;

    void *ctx = Create(kFilename, DOS_35_DS_DD_9, 160, 160);
    ASSERT_NE(ctx, nullptr);
    ASSERT_EQ(aaruf_set_floppy_mappings(ctx, &mapping, 1), AARUF_STATUS_OK);

    // Physical track 40 of head 1 holds a sector whose ID says 81, then one whose ID says 40, as Emulator I's would
    std::vector<FloppySectorInfo> sectors;
    std::vector<uint8_t>          data;
    for(uint16_t cylinder : {81, 40})
    {
        const auto bytes = Pattern(512, static_cast<uint8_t>(cylinder));
        sectors.push_back(
            Sector(cylinder, 1, 1, 2, 0, SectorStatusDumped, static_cast<uint32_t>(data.size()), 512));
        data.insert(data.end(), bytes.begin(), bytes.end());
    }
    const FloppyTrackInfo info = Track(1, 40);
    ASSERT_EQ(aaruf_write_floppy_track(ctx, &info, sectors.data(), sectors.size(), data.data(), data.size()),
              AARUF_STATUS_OK);

    // Written by address, logical track 15 goes to physical track 7 of head 1 with its ID saying 15
    const auto by_address = Pattern(512, 0x77);
    ASSERT_EQ(aaruf_write_sector(ctx, 15, false, by_address.data(), SectorStatusDumped, 512), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    EXPECT_EQ(aaruf_verify_image(ctx), AARUF_STATUS_OK);

    auto layout = Layout(ctx, 1, 40, nullptr);
    ASSERT_EQ(layout.size(), 2u);
    EXPECT_EQ(layout[0].addressKind, kFloppyAddressUser);
    EXPECT_EQ(layout[0].sectorAddress, 81u);
    EXPECT_EQ(layout[1].addressKind, kFloppyAddressOverflow);

    layout = Layout(ctx, 1, 7, nullptr);
    ASSERT_EQ(layout.size(), 1u);
    EXPECT_EQ(layout[0].idCylinder, 15u);
    EXPECT_EQ(layout[0].sectorAddress, 15u);

    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// Arburg disks have one block a track with no ID field: a mapping with NoIdFields covers the sectors with no ID field,
/// numbered by their order on the track, and no sector with an ID field.
TEST_F(TrackLayoutFixture, NoIdFieldsMapping)
{
    const char *kFilename = "test_track_layout_no_id_fields.aif";

    TrackLayoutMapping mapping = Mapping(0, kFloppyMappingRegionUser, 0, 79, 0, 0, 1, 1);
    mapping.order              = kFloppyTrackOrderSidesSequential;
    mapping.flags              = kFloppyMappingNoIdFields;

    void *ctx = Create(kFilename, DOS_35_DS_DD_9, 80, 80);
    ASSERT_NE(ctx, nullptr);

    // Its sectors have no ID to check
    TrackLayoutMapping checked = mapping;
    checked.flags |= kFloppyMappingAnyIdHead;
    EXPECT_NE(aaruf_set_floppy_mappings(ctx, &checked, 1), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_set_floppy_mappings(ctx, &mapping, 1), AARUF_STATUS_OK);

    // Track 9 holds a sector with an ID field, then two with none: the first of these is the mapping's
    std::vector<FloppySectorInfo> sectors;
    std::vector<uint8_t>          data;
    const uint16_t                flags[] = {0, kFloppySectorNoIdField, kFloppySectorNoIdField};
    for(uint8_t i = 0; i < 3; i++)
    {
        const auto bytes = Pattern(512, static_cast<uint8_t>(0x10 + i));
        sectors.push_back(Sector(9, 0, 1, 2, flags[i], SectorStatusDumped, static_cast<uint32_t>(data.size()), 512));
        data.insert(data.end(), bytes.begin(), bytes.end());
    }
    const FloppyTrackInfo info = Track(0, 9);
    ASSERT_EQ(aaruf_write_floppy_track(ctx, &info, sectors.data(), sectors.size(), data.data(), data.size()),
              AARUF_STATUS_OK);

    // Written by address, track 7 gets a sector with no ID field
    const auto by_address = Pattern(512, 0x77);
    ASSERT_EQ(aaruf_write_sector(ctx, 7, false, by_address.data(), SectorStatusDumped, 512), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    EXPECT_EQ(aaruf_verify_image(ctx), AARUF_STATUS_OK);

    auto layout = Layout(ctx, 0, 9, nullptr);
    ASSERT_EQ(layout.size(), 3u);
    EXPECT_EQ(layout[0].addressKind, kFloppyAddressOverflow);
    EXPECT_EQ(layout[1].addressKind, kFloppyAddressUser);
    EXPECT_EQ(layout[1].sectorAddress, 9u);
    EXPECT_EQ(layout[2].addressKind, kFloppyAddressOverflow);

    uint8_t status = 0;
    int32_t res    = 0;
    EXPECT_EQ(ReadSector(ctx, 9, &status, &res), Pattern(512, 0x11));

    layout = Layout(ctx, 0, 7, nullptr);
    ASSERT_EQ(layout.size(), 1u);
    EXPECT_EQ(layout[0].flags & kFloppySectorNoIdField, kFloppySectorNoIdField);
    EXPECT_EQ(layout[0].sectorAddress, 7u);

    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// The mapping flags are 16 bits, where an 8-bit field and a reserved byte were: images written before, with that byte
/// 0, read the same, and a mapping with a flag of the high byte, none defined, is refused when set or read.
TEST_F(TrackLayoutFixture, SixteenBitMappingFlags)
{
    const char *kFilename = "test_track_layout_flags16.aif";

    EXPECT_EQ(offsetof(TrackLayoutMapping, flags), 26u);
    EXPECT_EQ(sizeof(TrackLayoutMapping::flags), 2u);
    EXPECT_EQ(offsetof(TrackLayoutMapping, streamBytes), 28u);

    void *ctx = Create(kFilename, DOS_525_DS_DD_9, 720);
    ASSERT_NE(ctx, nullptr);

    TrackLayoutMapping unknown = kDos360[0];
    unknown.flags              = 0x0100;
    EXPECT_EQ(aaruf_set_floppy_mappings(ctx, &unknown, 1), AARUF_ERROR_INVALID_FLOPPY_MAPPING);

    TrackLayoutMapping mappings[2] = {kDos360[0], kDos360[1]};
    mappings[0].flags              = kFloppyMappingAnyIdHead;
    ASSERT_EQ(aaruf_set_floppy_mappings(ctx, mappings, 2), AARUF_STATUS_OK);
    WriteProtectedTrack(ctx);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    // As written, the old reserved byte is 0 and the mappings read back
    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    TrackLayoutMapping stored[2];
    size_t             count = 2;
    ASSERT_EQ(aaruf_get_floppy_mappings(ctx, stored, &count), AARUF_STATUS_OK);
    EXPECT_EQ(count, 2u);
    EXPECT_EQ(stored[0].flags, kFloppyMappingAnyIdHead);
    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    // Set a flag of the high byte in the stored, uncompressed block, keeping its checksums right
    FILE *file = fopen(kFilename, "r+b");
    ASSERT_NE(file, nullptr);
    std::vector<uint8_t> bytes;
    fseek(file, 0, SEEK_END);
    bytes.resize(static_cast<size_t>(ftell(file)));
    fseek(file, 0, SEEK_SET);
    ASSERT_EQ(fread(bytes.data(), 1, bytes.size(), file), bytes.size());
    size_t position = 0;
    for(size_t i = 0; i + 4 <= bytes.size() && position == 0; i++)
        if(memcmp(bytes.data() + i, "TKLY", 4) == 0) position = i;
    ASSERT_NE(position, 0u);

    TrackLayoutHeader header;
    memcpy(&header, bytes.data() + position, sizeof(header));
    ASSERT_EQ(header.compression, 0);
    uint8_t *payload = bytes.data() + position + sizeof(header);
    EXPECT_EQ(payload[offsetof(TrackLayoutMapping, flags) + 1], 0);

    // The checksum is recomputed as the library computes it
    uint64_t   original = 0;
    crc64_ctx *crc      = aaruf_crc64_init();
    aaruf_crc64_update(crc, payload, static_cast<uint32_t>(header.length));
    aaruf_crc64_final(crc, &original);
    aaruf_crc64_free(crc);
    EXPECT_EQ(original, header.crc64);

    payload[offsetof(TrackLayoutMapping, flags) + 1] = 0x01;

    crc = aaruf_crc64_init();
    aaruf_crc64_update(crc, payload, static_cast<uint32_t>(header.length));
    aaruf_crc64_final(crc, &header.crc64);
    aaruf_crc64_free(crc);
    header.cmpCrc64 = header.crc64;
    memcpy(bytes.data() + position, &header, sizeof(header));
    fseek(file, 0, SEEK_SET);
    ASSERT_EQ(fwrite(bytes.data(), 1, bytes.size(), file), bytes.size());
    fclose(file);

    // The block is refused: the image opens without its layout
    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    count = 2;
    const int32_t res = aaruf_get_floppy_mappings(ctx, stored, &count);
    EXPECT_TRUE(res != AARUF_STATUS_OK || count == 0) << res;
    EXPECT_TRUE(Layout(ctx, 0, 5, nullptr).empty());
    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// A 40-track disk read in an 80-track drive: a double stepped mapping covers every other physical track, whose IDs
/// give half of it as their cylinder, and leaves the tracks in between to other mappings.
TEST_F(TrackLayoutFixture, DoubleStepMapping)
{
    const char *kFilename = "test_track_layout_double_step.aif";

    TrackLayoutMapping mapping = Mapping(0, kFloppyMappingRegionUser, 0, 79, 0, 0, 9, 1);
    mapping.flags              = kFloppyMappingDoubleStep;

    void *ctx = Create(kFilename, DOS_525_SS_DD_9, 360, 360);
    ASSERT_NE(ctx, nullptr);
    EXPECT_EQ(aaruf_set_floppy_mappings(ctx, &mapping, 1), AARUF_ERROR_INVALID_FLOPPY_MAPPING)
        << "last track off the step";

    // The tracks in between, double stepped too, can be mapped elsewhere
    const TrackLayoutMapping mappings[2] = {Mapping(0, kFloppyMappingRegionUser, 0, 78, 0, 0, 9, 1),
                                            Mapping(0, kFloppyMappingRegionOverflow, 1, 79, 0, 0, 9, 1)};
    TrackLayoutMapping       stepped[2]  = {mappings[0], mappings[1]};
    stepped[0].flags                     = kFloppyMappingDoubleStep;
    stepped[1].flags                     = kFloppyMappingDoubleStep;
    EXPECT_EQ(aaruf_set_floppy_mappings(ctx, mappings, 2), AARUF_ERROR_INVALID_FLOPPY_MAPPING)
        << "without the flag both cover tracks 1 to 78";
    ASSERT_EQ(aaruf_set_floppy_mappings(ctx, stepped, 2), AARUF_STATUS_OK);

    // Physical track 4 holds cylinder 2
    std::vector<FloppySectorInfo> sectors;
    std::vector<uint8_t>          data;
    for(uint16_t id = 1; id <= 9; id++)
    {
        const auto bytes = Pattern(512, static_cast<uint8_t>(id));
        sectors.push_back(Sector(2, 0, id, 2, 0, SectorStatusDumped, static_cast<uint32_t>(data.size()), 512));
        data.insert(data.end(), bytes.begin(), bytes.end());
    }
    const FloppyTrackInfo info = Track(0, 4);
    ASSERT_EQ(aaruf_write_floppy_track(ctx, &info, sectors.data(), sectors.size(), data.data(), data.size()),
              AARUF_STATUS_OK);

    // Written by address, cylinder 7 goes to physical track 14 with its ID saying 7
    const auto by_address = Pattern(512, 0x77);
    ASSERT_EQ(aaruf_write_sector(ctx, 7 * 9, false, by_address.data(), SectorStatusDumped, 512), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    EXPECT_EQ(aaruf_verify_image(ctx), AARUF_STATUS_OK);

    auto layout = Layout(ctx, 0, 4, nullptr);
    ASSERT_EQ(layout.size(), 9u);
    for(uint16_t id = 1; id <= 9; id++)
    {
        EXPECT_EQ(layout[id - 1].addressKind, kFloppyAddressUser) << id;
        EXPECT_EQ(layout[id - 1].sectorAddress, 2u * 9u + id - 1u) << id;
    }

    layout = Layout(ctx, 0, 14, nullptr);
    ASSERT_EQ(layout.size(), 1u);
    EXPECT_EQ(layout[0].idCylinder, 7u);
    EXPECT_EQ(layout[0].sectorAddress, 7u * 9u);

    uint8_t status = 0;
    int32_t res    = 0;
    EXPECT_EQ(ReadSector(ctx, 2 * 9 + 4, &status, &res), Pattern(512, 5));
    EXPECT_EQ(ReadSector(ctx, 7 * 9, &status, &res), by_address);

    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

namespace
{
TrackLayoutPiece SectorPiece(const uint8_t head, const uint16_t id, const uint8_t size_code,
                             const uint16_t first_position, const uint16_t count, const uint8_t skip = 0)
{
    TrackLayoutPiece piece;
    memset(&piece, 0, sizeof(piece));
    piece.kind          = kFloppyPieceSector;
    piece.head          = head;
    piece.sectorId      = id;
    piece.sizeCode      = size_code;
    piece.skip          = skip;
    piece.firstPosition = first_position;
    piece.count         = count;
    return piece;
}

TrackLayoutPiece AliasPiece(const uint16_t first_position, const uint16_t count, const uint16_t source)
{
    TrackLayoutPiece piece;
    memset(&piece, 0, sizeof(piece));
    piece.kind          = kFloppyPieceAlias;
    piece.firstPosition = first_position;
    piece.count         = count;
    piece.source        = source;
    return piece;
}

TrackLayoutMapping PiecesMapping(const uint64_t first_lba, const uint16_t first_cylinder, const uint16_t last_cylinder,
                                 const uint16_t sectors_per_track, const uint8_t table)
{
    TrackLayoutMapping mapping =
        Mapping(first_lba, kFloppyMappingRegionUser, first_cylinder, last_cylinder, 0, 1, sectors_per_track, 0, 512, 0);
    mapping.flags     = kFloppyMappingPieces;
    mapping.skewTable = table;
    return mapping;
}

/// IBM XDF 3.5" HD: cylinder 0 and cylinders 1 to 79, 46 logical sectors of 512 bytes per cylinder.
std::vector<TrackLayoutPiece> XdfCylinder0()
{
    std::vector<TrackLayoutPiece> pieces;
    for(uint16_t i = 0; i < 11; i++) pieces.push_back(SectorPiece(0, 0x81 + i, 2, i, 1));
    pieces.push_back(SectorPiece(1, 0x81, 2, 11, 1));
    pieces.push_back(AliasPiece(12, 11, 1));
    for(uint16_t i = 0; i < 14; i++) pieces.push_back(SectorPiece(1, 0x82 + i, 2, 23 + i, 1));
    for(uint16_t i = 0; i < 4; i++) pieces.push_back(SectorPiece(1, 0x90 + i, 2, 42 + i, 1));
    return pieces;
}

std::vector<TrackLayoutPiece> XdfCylinders()
{
    return {SectorPiece(0, 0x83, 3, 0, 2),  SectorPiece(0, 0x84, 4, 2, 4),  SectorPiece(1, 0x86, 6, 6, 16),
            SectorPiece(0, 0x82, 2, 22, 1), SectorPiece(1, 0x82, 2, 23, 1), SectorPiece(0, 0x86, 6, 24, 16),
            SectorPiece(1, 0x84, 4, 40, 4), SectorPiece(1, 0x83, 3, 44, 2)};
}

uint8_t XdfSeed(const uint16_t cylinder, const uint8_t head, const uint16_t id)
{
    return static_cast<uint8_t>(cylinder * 7 + head * 50 + id);
}

/// Writes both heads of an XDF cylinder from its piece table, each physical sector with its own data.
void WriteXdfCylinder(void *ctx, const uint16_t cylinder, const std::vector<TrackLayoutPiece> &pieces,
                      const bool extra_sector = false)
{
    for(uint8_t head = 0; head < 2; head++)
    {
        std::vector<FloppySectorInfo> sectors;
        std::vector<uint8_t>          data;

        for(const auto &piece : pieces)
        {
            if(piece.kind != kFloppyPieceSector || piece.head != head) continue;

            const uint32_t size  = 128u << piece.sizeCode;
            const auto     bytes = Pattern(size, XdfSeed(cylinder, head, piece.sectorId));
            sectors.push_back(Sector(cylinder, head, piece.sectorId, piece.sizeCode, 0, SectorStatusDumped,
                                     static_cast<uint32_t>(data.size()), size));
            data.insert(data.end(), bytes.begin(), bytes.end());
        }

        // A sector no piece names: cylinder 0 of XDF has a sector 1 on head 0
        if(extra_sector && head == 0)
        {
            const auto bytes = Pattern(512, 0xA5);
            sectors.push_back(
                Sector(cylinder, head, 1, 2, 0, SectorStatusDumped, static_cast<uint32_t>(data.size()), 512));
            data.insert(data.end(), bytes.begin(), bytes.end());
        }

        const FloppyTrackInfo info = Track(head, cylinder, kFloppyEncodingMfm, kFloppyTrackComplete, 500);
        ASSERT_EQ(aaruf_write_floppy_track(ctx, &info, sectors.data(), sectors.size(), data.data(), data.size()),
                  AARUF_STATUS_OK);
    }
}

/// The 512 bytes a logical sector of XDF has, from the piece table, or empty when no physical sector holds it.
std::vector<uint8_t> XdfExpected(const uint16_t cylinder, uint32_t position,
                                 const std::vector<TrackLayoutPiece> &pieces)
{
    for(int pass = 0; pass < 2; pass++)
        for(const auto &piece : pieces)
        {
            if(position < piece.firstPosition || position >= piece.firstPosition + piece.count) continue;

            if(piece.kind == kFloppyPieceAlias)
            {
                position = piece.source + position - piece.firstPosition;
                break;
            }

            const auto   bytes  = Pattern(128u << piece.sizeCode, XdfSeed(cylinder, piece.head, piece.sectorId));
            const size_t offset = (piece.skip + position - piece.firstPosition) * 512u;
            return {bytes.begin() + static_cast<long>(offset), bytes.begin() + static_cast<long>(offset + 512)};
        }

    return {};
}
}  // namespace

/// IBM XDF: sectors of several sizes, some holding logical sectors of the other head's logical track, an alias of
/// the first FAT, logical sectors no physical sector holds, and a sector no piece names.
TEST_F(TrackLayoutFixture, PieceTablesXdf)
{
    const char *kFilename = "test_track_layout_xdf.aif";
    void       *ctx       = aaruf_create(kFilename, XDF_35, 512, 3680, 0, 0, kOptions,
                                         reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);
    ASSERT_NE(ctx, nullptr);

    const auto cylinder0 = XdfCylinder0();
    const auto cylinders = XdfCylinders();

    ASSERT_EQ(aaruf_set_floppy_piece_table(ctx, 1, cylinder0.data(), cylinder0.size()), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_set_floppy_piece_table(ctx, 2, cylinders.data(), cylinders.size()), AARUF_STATUS_OK);

    const TrackLayoutMapping mappings[2] = {PiecesMapping(0, 0, 0, 23, 1), PiecesMapping(46, 1, 79, 23, 2)};
    ASSERT_EQ(aaruf_set_floppy_mappings(ctx, mappings, 2), AARUF_STATUS_OK);

    WriteXdfCylinder(ctx, 0, cylinder0, true);
    WriteXdfCylinder(ctx, 1, cylinders);
    WriteXdfCylinder(ctx, 2, cylinders);

    // An alias has no physical sector to write
    const auto by_address = Pattern(512, 0x11);
    EXPECT_EQ(aaruf_write_sector(ctx, 12, false, by_address.data(), SectorStatusDumped, 512),
              AARUF_ERROR_INVALID_FLOPPY_MAPPING);
    EXPECT_EQ(aaruf_write_sector_twin(ctx, 12, false, 1, by_address.data(), SectorStatusDumped, 512),
              AARUF_ERROR_INVALID_FLOPPY_MAPPING);

    // A sector of the wrong length for its piece
    FloppySectorInfo      wrong = Sector(3, 1, 0x86, 6, 0, SectorStatusDumped, 0, 512);
    const FloppyTrackInfo track = Track(1, 3);
    EXPECT_EQ(aaruf_write_floppy_track(ctx, &track, &wrong, 1, by_address.data(), 512),
              AARUF_ERROR_INCORRECT_DATA_SIZE);

    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    EXPECT_EQ(aaruf_verify_image(ctx), AARUF_STATUS_OK);

    // The tables come back
    std::vector<TrackLayoutPiece> table(64);
    size_t                        count = table.size();
    ASSERT_EQ(aaruf_get_floppy_piece_table(ctx, 1, table.data(), &count), AARUF_STATUS_OK);
    ASSERT_EQ(count, cylinder0.size());
    EXPECT_EQ(memcmp(table.data(), cylinder0.data(), count * sizeof(TrackLayoutPiece)), 0);
    count = 0;
    EXPECT_EQ(aaruf_get_floppy_piece_table(ctx, 2, nullptr, &count), AARUF_ERROR_BUFFER_TOO_SMALL);
    EXPECT_EQ(count, cylinders.size());

    // Every logical sector of the cylinders written: its piece of the physical sector, its alias' source, or nothing
    for(uint16_t cylinder = 0; cylinder < 3; cylinder++)
        for(uint32_t position = 0; position < 46; position++)
        {
            const auto expected = XdfExpected(cylinder, position, cylinder == 0 ? cylinder0 : cylinders);
            uint8_t    status   = 0;
            int32_t    res      = 0;
            const auto data     = ReadSector(ctx, cylinder * 46u + position, &status, &res);

            if(expected.empty())
            {
                EXPECT_EQ(res, AARUF_STATUS_SECTOR_NOT_DUMPED) << cylinder << " " << position;
                continue;
            }

            EXPECT_EQ(res, AARUF_STATUS_OK) << cylinder << " " << position;
            EXPECT_EQ(status, SectorStatusDumped) << cylinder << " " << position;
            EXPECT_EQ(data, expected) << cylinder << " " << position;
        }

    // The 8 KiB sector of head 1 starts in head 0's logical track: position 6 is its first 512 bytes
    uint8_t status = 0;
    int32_t res    = 0;
    const auto big = Pattern(8192, XdfSeed(1, 1, 0x86));
    EXPECT_EQ(ReadSector(ctx, 46 + 6, &status, &res), std::vector<uint8_t>(big.begin(), big.begin() + 512));

    // The alias reads its source: the second FAT is the first
    EXPECT_EQ(ReadSector(ctx, 12, &status, &res), ReadSector(ctx, 1, &status, &res));

    // The physical sectors read back whole
    FloppyTrackInfo info;
    auto            layout = Layout(ctx, 1, 1, &info);
    ASSERT_EQ(layout.size(), 4u);
    EXPECT_TRUE(info.flags & kFloppyTrackMapped);

    uint32_t slot = 0;
    ASSERT_EQ(aaruf_find_floppy_sector(ctx, 1, 1, 0, 0x86, 0, &slot), AARUF_STATUS_OK);
    EXPECT_EQ(layout[slot].sectorAddress, 46u + 6u);
    EXPECT_EQ(layout[slot].length, 8192u);
    EXPECT_EQ(layout[slot].status, SectorStatusDumped);

    std::vector<uint8_t> physical(8192);
    uint32_t             length = 8192;
    FloppySectorInfo     sector;
    ASSERT_EQ(aaruf_read_floppy_sector(ctx, 1, 1, 0, slot, physical.data(), &length, &sector), AARUF_STATUS_OK);
    EXPECT_EQ(physical, Pattern(8192, XdfSeed(1, 1, 0x86)));

    std::vector<uint8_t>          whole(32768);
    std::vector<FloppySectorInfo> records(8);
    size_t                        whole_length = whole.size();
    size_t                        record_count = records.size();
    ASSERT_EQ(aaruf_read_floppy_track(ctx, 0, 2, 0, whole.data(), &whole_length, records.data(), &record_count),
              AARUF_STATUS_OK);
    ASSERT_EQ(record_count, 4u);
    EXPECT_EQ(whole_length, 1024u + 2048u + 512u + 8192u);
    for(size_t i = 0; i < record_count; i++)
    {
        const auto expected = Pattern(128u << records[i].idSizeCode, XdfSeed(2, 0, records[i].idSector));
        EXPECT_EQ(memcmp(whole.data() + records[i].offset, expected.data(), expected.size()), 0) << i;
    }

    // Address to slot: inside a sector, through an alias, or nowhere
    uint32_t head     = 0;
    uint16_t cylinder = 0;
    uint8_t  subtrack = 0;
    ASSERT_EQ(aaruf_floppy_address_to_slot(ctx, 46 + 10, 0, 0, &head, &cylinder, &subtrack, &slot), AARUF_STATUS_OK);
    EXPECT_EQ(head, 1u);
    EXPECT_EQ(cylinder, 1u);
    EXPECT_EQ(layout[slot].idSector, 0x86);

    ASSERT_EQ(aaruf_floppy_address_to_slot(ctx, 15, 0, 0, &head, &cylinder, &subtrack, &slot), AARUF_STATUS_OK);
    const auto track0 = Layout(ctx, 0, 0, nullptr);
    EXPECT_EQ(head, 0u);
    EXPECT_EQ(track0[slot].idSector, 0x85) << "position 15 copies position 4";
    EXPECT_EQ(aaruf_floppy_address_to_slot(ctx, 38, 0, 0, &head, &cylinder, &subtrack, &slot),
              AARUF_ERROR_SECTOR_NOT_FOUND);

    uint64_t address = 0;
    ASSERT_EQ(aaruf_floppy_chs_to_address(ctx, 0, 5, 0x86, &address, nullptr), AARUF_STATUS_OK);
    EXPECT_EQ(address, 5u * 46u + 24u);

    // The sector no piece names is loose, in the overflow area
    ASSERT_EQ(track0.size(), 12u);
    EXPECT_EQ(track0[11].idSector, 1);
    EXPECT_EQ(track0[11].addressKind, kFloppyAddressOverflow);
    EXPECT_GE(track0[11].sectorAddress, 3680u);
    length = 512;
    std::vector<uint8_t> loose(512);
    ASSERT_EQ(aaruf_read_floppy_sector(ctx, 0, 0, 0, 11, loose.data(), &length, nullptr), AARUF_STATUS_OK);
    EXPECT_EQ(loose, Pattern(512, 0xA5));

    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// 2M: a 1 KiB sector whose first half stands for a logical sector an alias holds, skipped, and its second half the
/// next logical sector.
TEST_F(TrackLayoutFixture, PieceTableSkip)
{
    const char *kFilename = "test_track_layout_skip.aif";
    void       *ctx       = Create(kFilename, DOS_35_HD, 4);
    ASSERT_NE(ctx, nullptr);

    TrackLayoutPiece bad_alias = AliasPiece(1, 1, 0);
    bad_alias.skip             = 1;
    const TrackLayoutPiece with_bad_alias[2] = {SectorPiece(0, 1, 2, 0, 1), bad_alias};
    EXPECT_EQ(aaruf_set_floppy_piece_table(ctx, 1, with_bad_alias, 2), AARUF_ERROR_INVALID_FLOPPY_MAPPING)
        << "an alias skips nothing";

    const TrackLayoutPiece pieces[4] = {SectorPiece(0, 1, 2, 0, 1), AliasPiece(1, 1, 0), SectorPiece(1, 1, 3, 2, 1, 1),
                                        SectorPiece(1, 2, 2, 3, 1)};
    ASSERT_EQ(aaruf_set_floppy_piece_table(ctx, 1, pieces, 4), AARUF_STATUS_OK);

    const TrackLayoutMapping mapping = PiecesMapping(0, 0, 0, 2, 1);
    ASSERT_EQ(aaruf_set_floppy_mappings(ctx, &mapping, 1), AARUF_STATUS_OK);

    const auto head0 = Pattern(512, 0x10);
    const auto big   = Pattern(1024, 0x20);
    const auto small = Pattern(512, 0x30);

    FloppySectorInfo      sector0 = Sector(0, 0, 1, 2, 0, SectorStatusDumped, 0, 512);
    const FloppyTrackInfo track0  = Track(0, 0);
    ASSERT_EQ(aaruf_write_floppy_track(ctx, &track0, &sector0, 1, head0.data(), head0.size()), AARUF_STATUS_OK);

    const FloppySectorInfo sectors1[2] = {Sector(0, 1, 1, 3, 0, SectorStatusDumped, 0, 1024),
                                          Sector(0, 1, 2, 2, 0, SectorStatusDumped, 1024, 512)};
    const FloppyTrackInfo  track1      = Track(1, 0);

    // Written twice: the second time the filler takes the loose address the first one had
    const auto           first_try = Pattern(1024, 0x77);
    std::vector<uint8_t> data(first_try);
    data.insert(data.end(), small.begin(), small.end());
    ASSERT_EQ(aaruf_write_floppy_track(ctx, &track1, sectors1, 2, data.data(), data.size()), AARUF_STATUS_OK);

    data.assign(big.begin(), big.end());
    data.insert(data.end(), small.begin(), small.end());
    ASSERT_EQ(aaruf_write_floppy_track(ctx, &track1, sectors1, 2, data.data(), data.size()), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    EXPECT_EQ(aaruf_verify_image(ctx), AARUF_STATUS_OK);

    uint8_t status = 0;
    int32_t res    = 0;
    EXPECT_EQ(ReadSector(ctx, 0, &status, &res), head0);
    EXPECT_EQ(ReadSector(ctx, 1, &status, &res), head0) << "the alias";
    EXPECT_EQ(ReadSector(ctx, 2, &status, &res), std::vector<uint8_t>(big.begin() + 512, big.end()));
    EXPECT_EQ(ReadSector(ctx, 3, &status, &res), small);

    // The skipped half is kept, at a loose address of its own: the sector reads back as it was written
    std::vector<uint8_t> physical(1024);
    uint32_t             length = 1024;
    FloppySectorInfo     info;
    ASSERT_EQ(aaruf_read_floppy_sector(ctx, 1, 0, 0, 0, physical.data(), &length, &info), AARUF_STATUS_OK);
    EXPECT_EQ(length, 1024u);
    EXPECT_EQ(physical, big);
    EXPECT_EQ(info.sectorAddress, 2u);
    EXPECT_EQ(info.status, SectorStatusDumped);

    std::vector<uint8_t> filler(512);
    length = 512;
    ASSERT_EQ(aaruf_read_sector(ctx, 4, false, filler.data(), &length, &status), AARUF_STATUS_OK)
        << "the first loose address, reused by the rewrite";
    EXPECT_EQ(filler, std::vector<uint8_t>(big.begin(), big.begin() + 512));
    length = 0;
    EXPECT_EQ(aaruf_read_sector(ctx, 5, false, nullptr, &length, &status), AARUF_ERROR_SECTOR_OUT_OF_BOUNDS)
        << "no second loose address";

    std::vector<uint8_t>          whole(1536);
    std::vector<FloppySectorInfo> records(2);
    size_t                        whole_length = whole.size();
    size_t                        record_count = records.size();
    ASSERT_EQ(aaruf_read_floppy_track(ctx, 1, 0, 0, whole.data(), &whole_length, records.data(), &record_count),
              AARUF_STATUS_OK);
    EXPECT_EQ(whole, data);

    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// Every rule of the piece tables: on their own, and against the mappings that use them.
TEST_F(TrackLayoutFixture, PieceTableValidation)
{
    const char *kFilename = "test_track_layout_pieces_validation.aif";
    void       *ctx       = aaruf_create(kFilename, XDF_35, 512, 3680, 0, 0, kOptions,
                                         reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);
    ASSERT_NE(ctx, nullptr);

    const TrackLayoutPiece overlapping[2] = {SectorPiece(0, 0x83, 3, 0, 2), SectorPiece(0, 0x84, 2, 1, 1)};
    EXPECT_EQ(aaruf_set_floppy_piece_table(ctx, 1, overlapping, 2), AARUF_ERROR_INVALID_FLOPPY_MAPPING);

    const TrackLayoutPiece alias_to_alias[3] = {SectorPiece(0, 0x81, 2, 0, 1), AliasPiece(1, 1, 0),
                                                AliasPiece(2, 1, 1)};
    EXPECT_EQ(aaruf_set_floppy_piece_table(ctx, 1, alias_to_alias, 3), AARUF_ERROR_INVALID_FLOPPY_MAPPING);

    const TrackLayoutPiece alias_to_nothing[2] = {SectorPiece(0, 0x81, 2, 0, 1), AliasPiece(1, 1, 5)};
    EXPECT_EQ(aaruf_set_floppy_piece_table(ctx, 1, alias_to_nothing, 2), AARUF_ERROR_INVALID_FLOPPY_MAPPING);

    const TrackLayoutPiece same_sector[2] = {SectorPiece(0, 0x81, 2, 0, 1), SectorPiece(0, 0x81, 2, 1, 1)};
    EXPECT_EQ(aaruf_set_floppy_piece_table(ctx, 1, same_sector, 2), AARUF_ERROR_INVALID_FLOPPY_MAPPING);

    EXPECT_EQ(aaruf_set_floppy_piece_table(ctx, 0, same_sector, 1), AARUF_ERROR_INVALID_FLOPPY_MAPPING);

    // Valid on their own, but not for these mappings: a count that is not the sector's size, a position past the
    // cylinder, a head the mapping does not have
    const TrackLayoutPiece wrong_count[1] = {SectorPiece(0, 0x83, 3, 0, 1)};
    const TrackLayoutPiece far[1]         = {SectorPiece(0, 0x81, 2, 46, 1)};
    const TrackLayoutPiece third_head[1]  = {SectorPiece(2, 0x81, 2, 0, 1)};
    ASSERT_EQ(aaruf_set_floppy_piece_table(ctx, 1, wrong_count, 1), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_set_floppy_piece_table(ctx, 2, far, 1), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_set_floppy_piece_table(ctx, 3, third_head, 1), AARUF_STATUS_OK);

    TrackLayoutMapping mapping = PiecesMapping(0, 0, 79, 23, 1);
    EXPECT_EQ(aaruf_set_floppy_mappings(ctx, &mapping, 1), AARUF_ERROR_INVALID_FLOPPY_MAPPING) << "wrong count";
    mapping.skewTable = 2;
    EXPECT_EQ(aaruf_set_floppy_mappings(ctx, &mapping, 1), AARUF_ERROR_INVALID_FLOPPY_MAPPING) << "far position";
    mapping.skewTable = 3;
    EXPECT_EQ(aaruf_set_floppy_mappings(ctx, &mapping, 1), AARUF_ERROR_INVALID_FLOPPY_MAPPING) << "third head";
    mapping.skewTable = 0;
    EXPECT_EQ(aaruf_set_floppy_mappings(ctx, &mapping, 1), AARUF_ERROR_INVALID_FLOPPY_MAPPING) << "no table";
    mapping.skewTable = 4;
    EXPECT_EQ(aaruf_set_floppy_mappings(ctx, &mapping, 1), AARUF_ERROR_INVALID_FLOPPY_MAPPING) << "table not set";
    mapping.skewTable = 1;
    mapping.order     = kFloppyTrackOrderSidesSequential;
    EXPECT_EQ(aaruf_set_floppy_mappings(ctx, &mapping, 1), AARUF_ERROR_INVALID_FLOPPY_MAPPING) << "sides sequential";

    // A good table, then a replacement the mapping that uses it would refuse
    const auto cylinders = XdfCylinders();
    ASSERT_EQ(aaruf_set_floppy_piece_table(ctx, 1, cylinders.data(), cylinders.size()), AARUF_STATUS_OK);
    mapping       = PiecesMapping(0, 0, 79, 23, 1);
    mapping.sizeCode = 2;
    EXPECT_EQ(aaruf_set_floppy_mappings(ctx, &mapping, 1), AARUF_ERROR_INVALID_FLOPPY_MAPPING) << "size code";
    mapping.sizeCode = 0;
    ASSERT_EQ(aaruf_set_floppy_mappings(ctx, &mapping, 1), AARUF_STATUS_OK);
    EXPECT_EQ(aaruf_set_floppy_piece_table(ctx, 1, wrong_count, 1), AARUF_ERROR_INVALID_FLOPPY_MAPPING);

    // No other mapping on the tracks of a Pieces mapping, whatever the sector IDs
    const TrackLayoutMapping two[2] = {mapping, Mapping(0, kFloppyMappingRegionOverflow, 5, 5, 0, 0, 1, 1)};
    EXPECT_EQ(aaruf_set_floppy_mappings(ctx, two, 2), AARUF_ERROR_INVALID_FLOPPY_MAPPING);

    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// A logical sector written by address gives the physical sector holding it its record, once.
TEST_F(TrackLayoutFixture, PieceTableWriteByAddress)
{
    const char *kFilename = "test_track_layout_pieces_lba.aif";
    void       *ctx       = aaruf_create(kFilename, XDF_35, 512, 3680, 0, 0, kOptions,
                                         reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);
    ASSERT_NE(ctx, nullptr);

    const auto cylinder0 = XdfCylinder0();
    const auto cylinders = XdfCylinders();
    ASSERT_EQ(aaruf_set_floppy_piece_table(ctx, 1, cylinder0.data(), cylinder0.size()), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_set_floppy_piece_table(ctx, 2, cylinders.data(), cylinders.size()), AARUF_STATUS_OK);
    const TrackLayoutMapping mappings[2] = {PiecesMapping(0, 0, 0, 23, 1), PiecesMapping(46, 1, 79, 23, 2)};
    ASSERT_EQ(aaruf_set_floppy_mappings(ctx, mappings, 2), AARUF_STATUS_OK);

    // Positions 9 and 10 of cylinder 4 are in the 8 KiB sector 0x86 of head 1; 40 is not dumped, no sector holds it
    const auto first  = Pattern(512, 0x40);
    const auto second = Pattern(512, 0x41);
    ASSERT_EQ(aaruf_write_sector(ctx, 4 * 46 + 9, false, first.data(), SectorStatusDumped, 512), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_write_sector(ctx, 4 * 46 + 10, false, second.data(), SectorStatusDumped, 512), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_write_sector(ctx, 40, false, second.data(), SectorStatusDumped, 512), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    EXPECT_EQ(aaruf_verify_image(ctx), AARUF_STATUS_OK);

    FloppyTrackInfo info;
    const auto      layout = Layout(ctx, 1, 4, &info);
    ASSERT_EQ(layout.size(), 1u);
    EXPECT_TRUE(info.flags & kFloppyTrackLogicalOrder);
    EXPECT_EQ(layout[0].idSector, 0x86);
    EXPECT_EQ(layout[0].idSizeCode, 6);
    EXPECT_EQ(layout[0].idCylinder, 4);
    EXPECT_EQ(layout[0].idHead, 1);
    EXPECT_EQ(layout[0].sectorAddress, 4u * 46u + 6u);
    EXPECT_EQ(layout[0].length, 8192u);
    EXPECT_EQ(layout[0].status, SectorStatusErrored) << "some of its logical sectors are not dumped";

    std::vector<uint8_t> physical(8192);
    uint32_t             length = 8192;
    ASSERT_EQ(aaruf_read_floppy_sector(ctx, 1, 4, 0, 0, physical.data(), &length, nullptr), AARUF_STATUS_OK);
    EXPECT_EQ(memcmp(physical.data() + 3 * 512, first.data(), 512), 0);
    EXPECT_EQ(memcmp(physical.data() + 4 * 512, second.data(), 512), 0);
    EXPECT_EQ(physical[0], 0);

    size_t tracks = 0;
    ASSERT_EQ(aaruf_get_floppy_tracks(ctx, nullptr, &tracks), AARUF_ERROR_BUFFER_TOO_SMALL);
    EXPECT_EQ(tracks, 1u) << "position 40 of cylinder 0 has no sector";

    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

namespace
{
TrackLayoutMapping StreamMapping(const uint16_t first_cylinder, const uint16_t last_cylinder,
                                 const uint16_t stream_bytes)
{
    TrackLayoutMapping mapping =
        Mapping(0, kFloppyMappingRegionUser, first_cylinder, last_cylinder, 0, 1, 1, 0, 128, 7);
    mapping.flags       = kFloppyMappingStream;
    mapping.skewTable   = 1;
    mapping.streamBytes = stream_bytes;
    return mapping;
}
}  // namespace

/// 2MGUI: one big sector per track whose first bytes, track after track and across two zones, are a byte stream cut
/// into logical sectors of 128 bytes that cross tracks.
TEST_F(TrackLayoutFixture, ByteStream)
{
    const char *kFilename = "test_track_layout_stream.aif";

    // 4 tracks of 12313 bytes, then 2 of 9000: 67252 bytes, 525 whole logical sectors
    const TrackLayoutMapping zones[2] = {StreamMapping(0, 1, 12313), StreamMapping(2, 2, 9000)};
    void *ctx = aaruf_create(kFilename, DOS_35_HD, 128, 525, 0, 0, kOptions, reinterpret_cast<const uint8_t *>("gtest"),
                             5, 0, 0, false);
    ASSERT_NE(ctx, nullptr);

    // Validation: zones overlapping, at another address, taking more than the sector, or with pieces too
    TrackLayoutMapping bad[2] = {zones[0], StreamMapping(1, 2, 9000)};
    EXPECT_EQ(aaruf_set_floppy_mappings(ctx, bad, 2), AARUF_ERROR_INVALID_FLOPPY_MAPPING) << "overlapping zones";
    bad[1]          = zones[1];
    bad[1].firstLba = 525;
    EXPECT_EQ(aaruf_set_floppy_mappings(ctx, bad, 2), AARUF_ERROR_INVALID_FLOPPY_MAPPING) << "another address";
    bad[1]             = zones[1];
    bad[1].streamBytes = 16385;
    EXPECT_EQ(aaruf_set_floppy_mappings(ctx, bad, 2), AARUF_ERROR_INVALID_FLOPPY_MAPPING) << "more than the sector";
    bad[1] = zones[1];
    bad[1].flags |= kFloppyMappingPieces;
    EXPECT_EQ(aaruf_set_floppy_mappings(ctx, bad, 2), AARUF_ERROR_INVALID_FLOPPY_MAPPING) << "pieces too";
    bad[1]            = zones[1];
    bad[1].sectorSize = 256;
    EXPECT_EQ(aaruf_set_floppy_mappings(ctx, bad, 2), AARUF_ERROR_INVALID_FLOPPY_MAPPING) << "another sector size";
    ASSERT_EQ(aaruf_set_floppy_mappings(ctx, zones, 2), AARUF_STATUS_OK);

    // Every track but cylinder 0 head 1, each stream sector with a bad data CRC, as 2MGUI's always have
    std::vector<uint8_t> stream;
    for(uint16_t cylinder = 0; cylinder < 3; cylinder++)
        for(uint8_t head = 0; head < 2; head++)
        {
            const auto     bytes = Pattern(16384, static_cast<uint8_t>(cylinder * 2 + head + 1));
            const uint16_t taken = cylinder < 2 ? 12313 : 9000;
            stream.insert(stream.end(), bytes.begin(), bytes.begin() + taken);

            if(cylinder == 0 && head == 1) continue;

            const FloppySectorInfo sector =
                Sector(cylinder, head, 0, 7, kFloppySectorDataCrcError, SectorStatusErrored, 0, 16384);
            const FloppyTrackInfo info = Track(head, cylinder, kFloppyEncodingMfm, kFloppyTrackComplete, 500);
            ASSERT_EQ(aaruf_write_floppy_track(ctx, &info, &sector, 1, bytes.data(), bytes.size()), AARUF_STATUS_OK);
        }

    const auto by_address = Pattern(128, 0x55);
    EXPECT_EQ(aaruf_write_sector(ctx, 10, false, by_address.data(), SectorStatusDumped, 128),
              AARUF_ERROR_INVALID_FLOPPY_MAPPING);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    EXPECT_EQ(aaruf_verify_image(ctx), AARUF_STATUS_OK);

    auto read = [&](const uint64_t address, uint8_t *status, int32_t *res) {
        std::vector<uint8_t> data(128);
        uint32_t             length = 128;
        *res                        = aaruf_read_sector(ctx, address, false, data.data(), &length, status);
        EXPECT_EQ(length, 128u) << address;
        return data;
    };

    // The logical sectors touching the missing track are not dumped, and only them
    for(uint64_t address = 0; address < 525; address++)
    {
        uint8_t    status = 0;
        int32_t    res    = 0;
        const auto data   = read(address, &status, &res);

        if(address >= 96 && address <= 192)
        {
            EXPECT_EQ(res, AARUF_STATUS_SECTOR_NOT_DUMPED) << address;
            EXPECT_EQ(status, SectorStatusNotDumped) << address;
            continue;
        }

        ASSERT_EQ(res, AARUF_STATUS_OK) << address;
        EXPECT_EQ(status, SectorStatusErrored) << address;
        EXPECT_EQ(memcmp(data.data(), stream.data() + address * 128, 128), 0) << address;
    }

    // 288 crosses from cylinder 1 head 0 to head 1, 384 from the first zone to the second. The last partial logical
    // sector has no address: the next one is the first loose address, a whole stream sector
    uint8_t  status = 0;
    uint32_t length = 128;
    std::vector<uint8_t> data(128);
    EXPECT_EQ(aaruf_read_sector(ctx, 525, false, data.data(), &length, &status), AARUF_ERROR_BUFFER_TOO_SMALL);
    EXPECT_EQ(length, 16384u);

    // The stream sectors are whole, at loose addresses
    const auto layout = Layout(ctx, 0, 2, nullptr);
    ASSERT_EQ(layout.size(), 1u);
    EXPECT_EQ(layout[0].addressKind, kFloppyAddressOverflow);
    EXPECT_EQ(layout[0].length, 16384u);
    std::vector<uint8_t> physical(16384);
    length = 16384;
    ASSERT_EQ(aaruf_read_floppy_sector(ctx, 0, 2, 0, 0, physical.data(), &length, nullptr), AARUF_STATUS_OK);
    EXPECT_EQ(physical, Pattern(16384, 5));

    // Address to slot: the stream sector holding the first byte
    uint32_t head     = 0;
    uint16_t cylinder = 0;
    uint8_t  subtrack = 0;
    uint32_t slot     = 99;
    ASSERT_EQ(aaruf_floppy_address_to_slot(ctx, 288, 0, 0, &head, &cylinder, &subtrack, &slot), AARUF_STATUS_OK);
    EXPECT_EQ(head, 0u);
    EXPECT_EQ(cylinder, 1u);
    EXPECT_EQ(slot, 0u);
    ASSERT_EQ(aaruf_floppy_address_to_slot(ctx, 384, 0, 0, &head, &cylinder, &subtrack, &slot), AARUF_STATUS_OK);
    EXPECT_EQ(head, 1u);
    EXPECT_EQ(cylinder, 1u);
    EXPECT_EQ(aaruf_floppy_address_to_slot(ctx, 100, 0, 0, &head, &cylinder, &subtrack, &slot),
              AARUF_ERROR_SECTOR_NOT_FOUND)
        << "on the missing track";

    // A stream sector's address: the first logical sector that starts in it
    uint64_t address = 0;
    ASSERT_EQ(aaruf_floppy_chs_to_address(ctx, 1, 1, 0, &address, nullptr), AARUF_STATUS_OK);
    EXPECT_EQ(address, 289u);
    ASSERT_EQ(aaruf_floppy_chs_to_address(ctx, 0, 2, 0, &address, nullptr), AARUF_STATUS_OK);
    EXPECT_EQ(address, (4u * 12313u + 127u) / 128u);

    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// A skipping sector written by slot keeps its filler too, when appended and when replaced.
TEST_F(TrackLayoutFixture, PieceTableSkipBySlot)
{
    const char *kFilename = "test_track_layout_skip_slot.aif";
    void       *ctx       = Create(kFilename, DOS_35_HD, 4);
    ASSERT_NE(ctx, nullptr);

    const TrackLayoutPiece pieces[4] = {SectorPiece(0, 1, 2, 0, 1), AliasPiece(1, 1, 0), SectorPiece(1, 1, 3, 2, 1, 1),
                                        SectorPiece(1, 2, 2, 3, 1)};
    ASSERT_EQ(aaruf_set_floppy_piece_table(ctx, 1, pieces, 4), AARUF_STATUS_OK);
    const TrackLayoutMapping mapping = PiecesMapping(0, 0, 0, 2, 1);
    ASSERT_EQ(aaruf_set_floppy_mappings(ctx, &mapping, 1), AARUF_STATUS_OK);

    const FloppySectorInfo sector = Sector(0, 1, 1, 3, 0, SectorStatusDumped, 0, 1024);
    const auto             first  = Pattern(1024, 0x61);
    const auto             second = Pattern(1024, 0x62);
    ASSERT_EQ(aaruf_write_floppy_sector(ctx, 1, 0, 0, 0, &sector, first.data(), 1024), AARUF_STATUS_OK);
    EXPECT_EQ(aaruf_write_floppy_sector(ctx, 1, 0, 0, 0, &sector, first.data(), 512), AARUF_ERROR_INCORRECT_DATA_SIZE);
    ASSERT_EQ(aaruf_write_floppy_sector(ctx, 1, 0, 0, 0, &sector, second.data(), 1024), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    EXPECT_EQ(aaruf_verify_image(ctx), AARUF_STATUS_OK);

    std::vector<uint8_t> physical(1024);
    uint32_t             length = 1024;
    ASSERT_EQ(aaruf_read_floppy_sector(ctx, 1, 0, 0, 0, physical.data(), &length, nullptr), AARUF_STATUS_OK);
    EXPECT_EQ(physical, second);

    uint8_t status = 0;
    int32_t res    = 0;
    EXPECT_EQ(ReadSector(ctx, 2, &status, &res), std::vector<uint8_t>(second.begin() + 512, second.end()));

    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}
