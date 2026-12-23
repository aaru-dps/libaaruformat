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
 * @file track_layout_teledisk.cpp
 * @brief Floppy track layouts of real disks: TeleDisk images of 2M, XDF, 2MGUI and over-formatted DOS disks are
 *        written track by track, and their layout, data and addresses read back after reopening the image.
 *
 * The addresses are checked against an independent implementation of the rules: a mapping's formula for sectors
 * whose ID it covers, the next twin for repeated IDs, and loose overflow addresses in the order they are written.
 */

#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <tuple>
#include <vector>

#include "../include/aaruformat.h"
#include "gtest/gtest.h"
#include "teledisk_reader.h"
#include "test_paths.h"

namespace
{
TrackLayoutMapping Mapping(const uint64_t first_lba, const uint8_t region, const uint16_t first_cylinder,
                           const uint16_t last_cylinder, const uint8_t first_head, const uint8_t last_head,
                           const uint16_t sectors_per_track, const uint16_t first_sector_id, const uint8_t size_code)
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
    mapping.sectorSize      = 128u << size_code;
    mapping.sizeCode        = size_code;
    return mapping;
}

constexpr uint8_t kUser     = kFloppyMappingRegionUser;
constexpr uint8_t kOverflow = kFloppyMappingRegionOverflow;

struct Fixture
{
    const char                     *file;
    uint32_t                        media_type;
    std::vector<TrackLayoutMapping> mappings;
    uint64_t                        user_sectors;  ///< End of the user mappings
};

std::string DataPath(const char *file)
{
    char path[PATH_MAX];
    return std::string(aaru_test_data_dir(path, sizeof(path))) + "/data/" + file;
}

/// Reference of the address rules, independent of the library's: the expected address and twin of every sector.
struct Expected
{
    uint64_t address;  ///< UINT64_MAX when the sector has no data field
    uint32_t twin;
};

std::vector<std::vector<Expected>> ExpectedAddresses(const Fixture &fixture, const teledisk::Image &image)
{
    uint64_t mapped_overflow = 0;
    for(const auto &m : fixture.mappings)
        if(m.region == kOverflow)
        {
            const uint64_t end = m.firstLba + static_cast<uint64_t>(m.lastCylinder - m.firstCylinder + 1) *
                                                  (m.lastHead - m.firstHead + 1) * m.sectorsPerTrack;
            if(end > mapped_overflow) mapped_overflow = end;
        }

    uint64_t                           next_loose = mapped_overflow;
    std::vector<std::vector<Expected>> result;

    for(const auto &track : image.tracks)
    {
        std::vector<Expected>       expected;
        std::map<uint64_t, uint32_t> seen;

        for(const auto &sector : track.sectors)
        {
            if(sector.flags & teledisk::kFlagNoData)
            {
                expected.push_back({UINT64_MAX, 0});
                continue;
            }

            bool     mapped  = false;
            uint64_t address = 0;

            if(!(sector.flags & teledisk::kFlagNoId) && sector.cylinder == track.cylinder && sector.head == track.head)
                for(const auto &m : fixture.mappings)
                {
                    if(track.cylinder < m.firstCylinder || track.cylinder > m.lastCylinder) continue;
                    if(track.head < m.firstHead || track.head > m.lastHead) continue;
                    if(sector.number < m.firstSectorId || sector.number >= m.firstSectorId + m.sectorsPerTrack)
                        continue;

                    const uint64_t heads   = m.lastHead - m.firstHead + 1;
                    const uint64_t ordinal = (track.cylinder - m.firstCylinder) * heads + (track.head - m.firstHead);
                    address = m.firstLba + ordinal * m.sectorsPerTrack + (sector.number - m.firstSectorId);
                    if(m.region == kOverflow) address += fixture.user_sectors;
                    mapped = true;
                    break;
                }

            if(!mapped)
            {
                expected.push_back({fixture.user_sectors + next_loose++, 0});
                continue;
            }

            expected.push_back({address, seen[address]++});
        }

        result.push_back(expected);
    }

    return result;
}

FloppySectorInfo ToSectorInfo(const teledisk::Track &track, const teledisk::Sector &sector, const uint32_t offset)
{
    FloppySectorInfo info;
    memset(&info, 0, sizeof(info));
    info.idCylinder = sector.cylinder;
    info.idHead     = sector.head;
    info.idSector   = sector.number;
    info.idSizeCode = sector.size_code;
    info.status     = SectorStatusDumped;
    info.offset     = offset;
    info.length     = static_cast<uint32_t>(sector.data.size());

    if(sector.flags & teledisk::kFlagDeleted) info.flags |= kFloppySectorDeletedMark;
    if(sector.flags & teledisk::kFlagNoId) info.flags |= kFloppySectorNoIdField;
    if(sector.cylinder != track.cylinder || sector.head != track.head) info.flags |= kFloppySectorIdMismatch;

    if(sector.flags & teledisk::kFlagNoData)
    {
        info.flags |= kFloppySectorNoDataField;
        info.status = SectorStatusNotDumped;
    }
    else if(sector.flags & teledisk::kFlagSkipped)
        info.status = SectorStatusNotDumped;
    else if(sector.flags & teledisk::kFlagCrcError)
    {
        info.flags |= kFloppySectorDataCrcError;
        info.status = SectorStatusErrored;
    }

    return info;
}

class TeleDiskLayoutFixture : public testing::TestWithParam<Fixture>
{
};
}  // namespace

/// Every track of a TeleDisk image, written as a physical layout, reads back the same after reopening.
TEST_P(TeleDiskLayoutFixture, RoundTrip)
{
    const Fixture &fixture = GetParam();

    teledisk::Image image;
    ASSERT_TRUE(teledisk::Read(DataPath(fixture.file), image)) << fixture.file;
    ASSERT_FALSE(image.tracks.empty());

    const std::string filename = std::string("test_track_layout_") + fixture.file + ".aif";
    void *ctx = aaruf_create(filename.c_str(), fixture.media_type, 512, 1, 0, 0, "deduplicate=false;compress=false",
                             reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);
    ASSERT_NE(ctx, nullptr);
    ASSERT_EQ(aaruf_set_floppy_mappings(ctx, fixture.mappings.data(), fixture.mappings.size()), AARUF_STATUS_OK);

    const uint16_t rates[3] = {250, 300, 500};

    for(const auto &track : image.tracks)
    {
        std::vector<FloppySectorInfo> sectors;
        std::vector<uint8_t>          data;

        for(const auto &sector : track.sectors)
        {
            sectors.push_back(ToSectorInfo(track, sector, static_cast<uint32_t>(data.size())));
            data.insert(data.end(), sector.data.begin(), sector.data.end());
        }

        FloppyTrackInfo info;
        memset(&info, 0, sizeof(info));
        info.head         = track.head;
        info.track        = track.cylinder;
        info.encoding     = track.fm ? kFloppyEncodingFm : kFloppyEncodingMfm;
        info.flags        = kFloppyTrackComplete;
        info.dataRateKbps = static_cast<uint16_t>(image.data_rate < 3 ? rates[image.data_rate] / (track.fm ? 2 : 1)
                                                                       : 0);

        ASSERT_EQ(aaruf_write_floppy_track(ctx, &info, sectors.data(), sectors.size(), data.data(), data.size()),
                  AARUF_STATUS_OK)
            << "track " << +track.cylinder << " head " << +track.head;
    }

    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(filename.c_str(), false, nullptr);
    ASSERT_NE(ctx, nullptr);
    EXPECT_EQ(aaruf_verify_image(ctx), AARUF_STATUS_OK);

    ImageInfo image_info;
    ASSERT_EQ(aaruf_get_image_info(ctx, &image_info), AARUF_STATUS_OK);
    EXPECT_EQ(image_info.Sectors, fixture.user_sectors);

    size_t track_count = 0;
    ASSERT_EQ(aaruf_get_floppy_tracks(ctx, nullptr, &track_count), AARUF_ERROR_BUFFER_TOO_SMALL);
    EXPECT_EQ(track_count, image.tracks.size());

    const auto expected = ExpectedAddresses(fixture, image);

    for(size_t t = 0; t < image.tracks.size(); t++)
    {
        const teledisk::Track &track = image.tracks[t];
        SCOPED_TRACE("track " + std::to_string(track.cylinder) + " head " + std::to_string(track.head));

        size_t length = 0;
        size_t count  = 0;
        ASSERT_EQ(aaruf_read_floppy_track(ctx, track.head, track.cylinder, 0, nullptr, &length, nullptr, &count),
                  AARUF_ERROR_BUFFER_TOO_SMALL);
        ASSERT_EQ(count, track.sectors.size());

        std::vector<uint8_t>          data(length);
        std::vector<FloppySectorInfo> sectors(count);
        ASSERT_EQ(aaruf_read_floppy_track(ctx, track.head, track.cylinder, 0, data.data(), &length, sectors.data(),
                                          &count),
                  AARUF_STATUS_OK);

        for(size_t s = 0; s < count; s++)
        {
            const teledisk::Sector &sector = track.sectors[s];
            const FloppySectorInfo  want   = ToSectorInfo(track, sector, 0);
            SCOPED_TRACE("slot " + std::to_string(s) + " sector " + std::to_string(sector.number));

            EXPECT_EQ(sectors[s].idCylinder, sector.cylinder);
            EXPECT_EQ(sectors[s].idHead, sector.head);
            EXPECT_EQ(sectors[s].idSector, sector.number);
            EXPECT_EQ(sectors[s].idSizeCode, sector.size_code);
            EXPECT_EQ(sectors[s].flags, want.flags);
            EXPECT_EQ(sectors[s].status, want.status);
            EXPECT_EQ(sectors[s].twinIndex, expected[t][s].twin);

            if(expected[t][s].address == UINT64_MAX)
                EXPECT_EQ(sectors[s].addressKind, kFloppyAddressNone);
            else
                EXPECT_EQ(sectors[s].sectorAddress, expected[t][s].address);

            // Sectors not imaged have no data
            const bool has_data = !(sector.flags & (teledisk::kFlagSkipped | teledisk::kFlagNoData));
            ASSERT_EQ(sectors[s].length, has_data ? sector.data.size() : 0u);
            EXPECT_TRUE(std::equal(sector.data.begin(), sector.data.end(), data.begin() + sectors[s].offset));

            // The ordinary API reads the first instance of each address
            if(has_data && expected[t][s].twin == 0)
            {
                std::vector<uint8_t> by_address(sector.data.size());
                uint32_t             sector_length = static_cast<uint32_t>(by_address.size());
                uint8_t              status        = 0;
                ASSERT_EQ(aaruf_read_sector(ctx, expected[t][s].address, false, by_address.data(), &sector_length,
                                            &status),
                          AARUF_STATUS_OK);
                EXPECT_EQ(by_address, sector.data);
                EXPECT_EQ(status, want.status);
            }
        }
    }

    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(filename.c_str());
}

INSTANTIATE_TEST_SUITE_P(
    Fixtures, TeleDiskLayoutFixture,
    testing::Values(
        // 2M: track 0 side 0 with 19 sectors of 512 bytes, every other track 11 sectors of 1024 bytes
        Fixture{"mf2hd_2m.td0", DOS_35_HD,
                {Mapping(0, kUser, 0, 0, 0, 0, 19, 1, 2), Mapping(19, kUser, 0, 0, 1, 1, 11, 1, 3),
                 Mapping(30, kUser, 1, 81, 0, 1, 11, 1, 3)},
                30 + 81 * 2 * 11},
        // 5.25" XDF: track 0 with IDs 1-8 and 0x81-0x88 on side 0, 0x81-0x90 on side 1; then sectors 0x82, 0x83 and
        // 0x86 of 512, 1024 and 8192 bytes, and a sector 0 of 128 bytes no mapping covers
        Fixture{"md2hd_xdf.td0", DOS_525_HD,
                {Mapping(0, kUser, 0, 0, 0, 0, 8, 1, 2), Mapping(8, kUser, 0, 0, 0, 0, 8, 0x81, 2),
                 Mapping(16, kUser, 0, 0, 1, 1, 16, 0x81, 2), Mapping(32, kUser, 1, 79, 0, 1, 5, 0x82, 2)},
                32 + 79 * 2 * 5},
        // 3.5" XDF: track 0 with IDs 1-8 and 0x81-0x8B on side 0, 0x81-0x93 on side 1; then sectors 0x82, 0x83,
        // 0x84 and 0x86 of 512 to 8192 bytes; and a cylinder 80 with one 2048-byte sector per side
        Fixture{"mf2hd_xdf.td0", DOS_35_HD,
                {Mapping(0, kUser, 0, 0, 0, 0, 8, 1, 2), Mapping(8, kUser, 0, 0, 0, 0, 11, 0x81, 2),
                 Mapping(19, kUser, 0, 0, 1, 1, 19, 0x81, 2), Mapping(38, kUser, 1, 79, 0, 1, 5, 0x82, 2),
                 Mapping(0, kOverflow, 80, 80, 0, 1, 1, 1, 4)},
                38 + 79 * 2 * 5},
        // DOS 1.44M with a cylinder 80 of one 2048-byte sector per side, in the overflow area
        Fixture{"mf2hd_alt.td0", DOS_35_HD,
                {Mapping(0, kUser, 0, 79, 0, 1, 18, 1, 2), Mapping(0, kOverflow, 80, 80, 0, 1, 1, 1, 4)}, 2880},
        // DOS 1.44M imaged with only the sectors the FAT allocates: the rest exist but were not imaged
        Fixture{"mf2hd_alt_dos.td0", DOS_35_HD, {Mapping(0, kUser, 0, 79, 0, 1, 18, 1, 2)}, 2880},
        // 2MGUI: one 16 KiB sector per track, longer than the track, with a CRC error
        Fixture{"mf2hd_2mgui.td0", DOS_35_HD, {Mapping(0, kUser, 0, 81, 0, 1, 1, 0, 7)}, 82 * 2}),
    [](const testing::TestParamInfo<Fixture> &info) {
        std::string name = info.param.file;
        for(char &c : name)
            if(c == '.') c = '_';
        return name;
    });
