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
 * @file sector_tags.cpp
 * @brief Round-trip tests for per-sector tags written and read through the sector tag API.
 */

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "../include/aaruformat.h"
#include "gtest/gtest.h"

class SectorTagsFixture : public testing::Test
{
};

/// Blu-ray sector EDC written as a sector tag can be read back as one, and is stored as a Blu-ray EDC block.
TEST_F(SectorTagsFixture, BlurayEdc)
{
    const char *kFilename = "test_sector_tags_bd_edc.aif";
    void       *ctx       = aaruf_create(kFilename, BDROM, 2048, 8, 0, 0, "deduplicate=false;compress=false",
                                         reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);
    ASSERT_NE(ctx, nullptr);

    uint8_t data[2048];
    for(uint64_t i = 0; i < 8; i++)
    {
        memset(data, static_cast<int>(i), sizeof(data));
        ASSERT_EQ(aaruf_write_sector(ctx, i, false, data, SectorStatusDumped, sizeof(data)), AARUF_STATUS_OK);

        const uint8_t edc[4] = {static_cast<uint8_t>(0xE0 + i), 0x11, 0x22, static_cast<uint8_t>(i)};
        ASSERT_EQ(aaruf_write_sector_tag(ctx, i, false, edc, sizeof(edc), kSectorTagBdSectorEdc), AARUF_STATUS_OK);
    }

    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);

    for(uint64_t i = 0; i < 8; i++)
    {
        uint8_t  edc[4] = {0};
        uint32_t length = sizeof(edc);
        ASSERT_EQ(aaruf_read_sector_tag(ctx, i, false, edc, &length, kSectorTagBdSectorEdc), AARUF_STATUS_OK) << i;
        EXPECT_EQ(edc[0], 0xE0 + i);
        EXPECT_EQ(edc[1], 0x11);
        EXPECT_EQ(edc[2], 0x22);
        EXPECT_EQ(edc[3], i);
    }

    // Blu-ray long sectors include it
    uint8_t  sector[2052];
    uint32_t length = sizeof(sector);
    uint8_t  status = 0;
    ASSERT_EQ(aaruf_read_sector_long(ctx, 3, false, sector, &length, &status), AARUF_STATUS_OK);
    EXPECT_EQ(length, 2052u);
    EXPECT_EQ(sector[2048], 0xE3);

    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

namespace
{
/// Writes 4 long sectors with tags of tag_size bytes to a new image of media_type, reopens it and returns the
/// readable sector tag flags.
std::vector<bool> ReadableTagsAfterLongWrite(const char *filename, const uint32_t media_type, const uint32_t tag_size)
{
    void *ctx = aaruf_create(filename, media_type, 512, 4, 0, 0, "deduplicate=false;compress=false",
                             reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);
    EXPECT_NE(ctx, nullptr);
    if(ctx == nullptr) return {};

    uint8_t sector[536];
    for(uint64_t i = 0; i < 4; i++)
    {
        memset(sector, static_cast<int>(i + 1), sizeof(sector));
        EXPECT_EQ(aaruf_write_sector_long(ctx, i, false, sector, SectorStatusDumped, 512 + tag_size), AARUF_STATUS_OK);
    }

    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(filename, false, nullptr);
    EXPECT_NE(ctx, nullptr);
    if(ctx == nullptr) return {};

    size_t length = 0;
    EXPECT_EQ(aaruf_get_readable_sector_tags(ctx, nullptr, &length), AARUF_ERROR_BUFFER_TOO_SMALL);
    std::vector<uint8_t> flags(length);
    EXPECT_EQ(aaruf_get_readable_sector_tags(ctx, flags.data(), &length), AARUF_STATUS_OK);
    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(filename);

    std::vector<bool> result(length / sizeof(bool));
    for(size_t i = 0; i < result.size(); i++) result[i] = reinterpret_cast<const bool *>(flags.data())[i];
    return result;
}
}  // namespace

/// Apple Sony and Priam DataTower tags are reported as readable under their own tag type.
TEST_F(SectorTagsFixture, AppleSonyAndPriamReadableTags)
{
    const auto sony = ReadableTagsAfterLongWrite("test_sector_tags_sony.aif", AppleSonySS, 12);
    ASSERT_GT(sony.size(), static_cast<size_t>(kSectorTagPriamDataTower));
    EXPECT_TRUE(sony[kSectorTagAppleSony]);
    EXPECT_FALSE(sony[kSectorTagPriamDataTower]);
    EXPECT_FALSE(sony[kSectorTagAppleProfile]);

    const auto priam = ReadableTagsAfterLongWrite("test_sector_tags_priam.aif", PriamDataTower, 24);
    ASSERT_GT(priam.size(), static_cast<size_t>(kSectorTagPriamDataTower));
    EXPECT_TRUE(priam[kSectorTagPriamDataTower]);
    EXPECT_FALSE(priam[kSectorTagAppleSony]);
    EXPECT_FALSE(priam[kSectorTagAppleProfile]);
}

/// Apple tags are stored by sector address over the user area and overflow: long writes, tag writes, long reads and
/// tag reads agree even when the image has negative sectors, which cannot carry tags.
TEST_F(SectorTagsFixture, AppleTagsWithNegativeSectors)
{
    const char *kFilename = "test_sector_tags_apple_negative.aif";
    void       *ctx       = aaruf_create(kFilename, AppleSonySS, 512, 8, 2, 1, "deduplicate=false;compress=false",
                                         reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);
    ASSERT_NE(ctx, nullptr);

    uint8_t sector[524];

    // Even sectors written long, odd ones as data plus tag; sector 8 is the overflow sector
    for(uint64_t i = 0; i < 9; i++)
    {
        for(int b = 0; b < 524; b++) sector[b] = static_cast<uint8_t>(i * 7 + b);

        if(i % 2 == 0)
            ASSERT_EQ(aaruf_write_sector_long(ctx, i, false, sector, SectorStatusDumped, 524), AARUF_STATUS_OK) << i;
        else
        {
            ASSERT_EQ(aaruf_write_sector(ctx, i, false, sector, SectorStatusDumped, 512), AARUF_STATUS_OK) << i;
            ASSERT_EQ(aaruf_write_sector_tag(ctx, i, false, sector + 512, 12, kSectorTagAppleSony), AARUF_STATUS_OK)
                << i;
        }
    }

    // Negative sectors keep their data but cannot carry tags
    memset(sector, 0x5A, sizeof(sector));
    EXPECT_EQ(aaruf_write_sector(ctx, 1, true, sector, SectorStatusDumped, 512), AARUF_STATUS_OK);
    EXPECT_EQ(aaruf_write_sector_tag(ctx, 1, true, sector + 512, 12, kSectorTagAppleSony),
              AARUF_ERROR_SECTOR_OUT_OF_BOUNDS);
    EXPECT_EQ(aaruf_write_sector_long(ctx, 2, true, sector, SectorStatusDumped, 524), AARUF_ERROR_SECTOR_OUT_OF_BOUNDS);

    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);

    for(uint64_t i = 0; i < 9; i++)
    {
        uint8_t expected[524];
        for(int b = 0; b < 524; b++) expected[b] = static_cast<uint8_t>(i * 7 + b);

        uint8_t  buffer[524];
        uint32_t length = sizeof(buffer);
        uint8_t  status = 0;
        ASSERT_EQ(aaruf_read_sector_long(ctx, i, false, buffer, &length, &status), AARUF_STATUS_OK) << i;
        EXPECT_EQ(length, 524u) << i;
        EXPECT_EQ(memcmp(buffer, expected, 524), 0) << i;

        uint8_t tag[12];
        length = sizeof(tag);
        ASSERT_EQ(aaruf_read_sector_tag(ctx, i, false, tag, &length, kSectorTagAppleSony), AARUF_STATUS_OK) << i;
        EXPECT_EQ(memcmp(tag, expected + 512, 12), 0) << i;
    }

    // Negative sector: plain data on long reads, no tag
    uint8_t  buffer[524];
    uint32_t length = sizeof(buffer);
    uint8_t  status = 0;
    EXPECT_EQ(aaruf_read_sector_long(ctx, 1, true, buffer, &length, &status), AARUF_STATUS_OK);
    EXPECT_EQ(length, 512u);
    uint8_t tag[12];
    length = sizeof(tag);
    EXPECT_EQ(aaruf_read_sector_tag(ctx, 1, true, tag, &length, kSectorTagAppleSony),
              AARUF_ERROR_SECTOR_TAG_NOT_PRESENT);

    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// Twiggy (FileWare) diskettes carry the Sony 12-byte tag: the image keeps it as one, valid bit included, and reports
/// Sony tags as readable.
TEST_F(SectorTagsFixture, TwiggyKeepsSonyTags)
{
    const char *kFilename = "test_sector_tags_twiggy.aif";
    void       *ctx       = aaruf_create(kFilename, AppleFileWare, 512, 8, 0, 0, "deduplicate=false;compress=false",
                                         reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);
    ASSERT_NE(ctx, nullptr);

    uint8_t sector[524];

    for(uint64_t i = 0; i < 8; i++)
    {
        memset(sector, static_cast<int>(i), 512);
        // version 0, kind 1, file 0xBBBB, page i, next block with its valid bit, previous block
        const uint8_t tag[12] = {0x00, 0x00, 0x00, 0x01,
                                 0xBB, 0xBB, 0x00, static_cast<uint8_t>(i),
                                 0x87, 0xFF, 0x07, static_cast<uint8_t>(i)};
        memcpy(sector + 512, tag, 12);

        if(i % 2 == 0)
            ASSERT_EQ(aaruf_write_sector_long(ctx, i, false, sector, SectorStatusDumped, 524), AARUF_STATUS_OK) << i;
        else
        {
            ASSERT_EQ(aaruf_write_sector(ctx, i, false, sector, SectorStatusDumped, 512), AARUF_STATUS_OK) << i;
            ASSERT_EQ(aaruf_write_sector_tag(ctx, i, false, tag, 12, kSectorTagAppleSony), AARUF_STATUS_OK) << i;
        }
    }

    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);

    uint8_t tags[MaxSectorTag + 1];
    size_t  tags_length = sizeof(tags);
    ASSERT_EQ(aaruf_get_readable_sector_tags(ctx, tags, &tags_length), AARUF_STATUS_OK);
    EXPECT_TRUE(tags[kSectorTagAppleSony]);
    EXPECT_FALSE(tags[kSectorTagAppleProfile]);

    for(uint64_t i = 0; i < 8; i++)
    {
        const uint8_t expected[12] = {0x00, 0x00, 0x00, 0x01,
                                      0xBB, 0xBB, 0x00, static_cast<uint8_t>(i),
                                      0x87, 0xFF, 0x07, static_cast<uint8_t>(i)};
        uint8_t       tag[12];
        uint32_t      length = sizeof(tag);
        ASSERT_EQ(aaruf_read_sector_tag(ctx, i, false, tag, &length, kSectorTagAppleSony), AARUF_STATUS_OK) << i;
        EXPECT_EQ(memcmp(tag, expected, 12), 0) << i;

        uint8_t buffer[532];
        uint8_t status = 0;
        length         = sizeof(buffer);
        ASSERT_EQ(aaruf_read_sector_long(ctx, i, false, buffer, &length, &status), AARUF_STATUS_OK) << i;
        EXPECT_EQ(length, 524u) << i;
        EXPECT_EQ(memcmp(buffer + 512, expected, 12), 0) << i;
    }

    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// A tag asked for in another format than the media's is converted: Sony tags of a ProFile or Widget, Profile tags of
/// a Twiggy.
TEST_F(SectorTagsFixture, AppleTagsConvertedOnRequest)
{
    const char *kFilename = "test_sector_tags_convert.aif";

    for(const uint32_t media : {static_cast<uint32_t>(AppleProfile), static_cast<uint32_t>(AppleWidget)})
    {
        void *ctx = aaruf_create(kFilename, media, 512, 4, 0, 0, "deduplicate=false;compress=false",
                                 reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);
        ASSERT_NE(ctx, nullptr);

        uint8_t       data[512]   = {0};
        // file 0x1234, page 5, first and last block of the file
        const uint8_t profile[20] = {0x00, 0x00, 0x40, 0x00, 0x12, 0x34, 0x00, 0x00, 0x00, 0x00,
                                     0x00, 0x00, 0x00, 0x05, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
        ASSERT_EQ(aaruf_write_sector(ctx, 2, false, data, SectorStatusDumped, 512), AARUF_STATUS_OK);
        ASSERT_EQ(aaruf_write_sector_tag(ctx, 2, false, profile, 20, kSectorTagAppleProfile), AARUF_STATUS_OK);
        ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

        ctx = aaruf_open(kFilename, false, nullptr);
        ASSERT_NE(ctx, nullptr);

        uint8_t  tag[20];
        uint32_t length = 20;
        ASSERT_EQ(aaruf_read_sector_tag(ctx, 2, false, tag, &length, kSectorTagAppleProfile), AARUF_STATUS_OK);
        EXPECT_EQ(memcmp(tag, profile, 20), 0) << media;

        const uint8_t sony[12] = {0x00, 0x00, 0x40, 0x00, 0x12, 0x34, 0x00, 0x05, 0x07, 0xFF, 0x07, 0xFF};
        length                 = 12;
        ASSERT_EQ(aaruf_read_sector_tag(ctx, 2, false, tag, &length, kSectorTagAppleSony), AARUF_STATUS_OK);
        EXPECT_EQ(memcmp(tag, sony, 12), 0) << media;

        EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
        remove(kFilename);
    }

    void *ctx = aaruf_create(kFilename, AppleFileWare, 512, 4, 0, 0, "deduplicate=false;compress=false",
                             reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);
    ASSERT_NE(ctx, nullptr);

    uint8_t       data[512] = {0};
    const uint8_t sony[12]  = {0x00, 0x00, 0x40, 0x00, 0x12, 0x34, 0x00, 0x05, 0x07, 0xFF, 0x07, 0xFF};
    ASSERT_EQ(aaruf_write_sector(ctx, 1, false, data, SectorStatusDumped, 512), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_write_sector_tag(ctx, 1, false, sony, 12, kSectorTagAppleSony), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);

    const uint8_t profile[20] = {0x00, 0x00, 0x40, 0x00, 0x12, 0x34, 0x00, 0x00, 0x00, 0x00,
                                 0x00, 0x00, 0x00, 0x05, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    uint8_t       tag[20];
    uint32_t      length = 20;
    ASSERT_EQ(aaruf_read_sector_tag(ctx, 1, false, tag, &length, kSectorTagAppleProfile), AARUF_STATUS_OK);
    EXPECT_EQ(memcmp(tag, profile, 20), 0);

    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// Widget headers are reported as readable under their own tag type, not as Profile tags.
TEST_F(SectorTagsFixture, AppleWidgetReadableTags)
{
    const auto widget = ReadableTagsAfterLongWrite("test_sector_tags_widget.aif", AppleWidget, 20);
    ASSERT_GT(widget.size(), static_cast<size_t>(kSectorTagAppleWidget));
    EXPECT_TRUE(widget[kSectorTagAppleWidget]);
    EXPECT_FALSE(widget[kSectorTagAppleProfile]);
    EXPECT_FALSE(widget[kSectorTagAppleSony]);

    const auto profile = ReadableTagsAfterLongWrite("test_sector_tags_profile.aif", AppleProfile, 20);
    ASSERT_GT(profile.size(), static_cast<size_t>(kSectorTagAppleWidget));
    EXPECT_TRUE(profile[kSectorTagAppleProfile]);
    EXPECT_FALSE(profile[kSectorTagAppleWidget]);
}

/// A Widget keeps the header the Lisa OS writes after the data (flags and version, file ID, used bytes, 3-byte
/// absolute page, relative page, next and previous blocks, volume and checksum): it is kept as written and converted
/// to the Profile and Sony layouts on request, and a Profile tag written to a Widget is kept as a Widget header.
TEST_F(SectorTagsFixture, AppleWidgetHeaderConverted)
{
    const char *kFilename = "test_sector_tags_widget_convert.aif";

    void *ctx = aaruf_create(kFilename, AppleWidget, 512, 4, 0, 0, "deduplicate=false;compress=false",
                             reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);
    ASSERT_NE(ctx, nullptr);

    // Boot loader block of a Lisa Office System 3.0 Widget: file 0xBBBB, page 1, volume 0x24
    const uint8_t widget[20]  = {0x00, 0x00, 0xBB, 0xBB, 0x82, 0x00, 0xFF, 0xFF, 0xFF, 0x00,
                                 0x00, 0x01, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x24, 0x68};
    const uint8_t profile[20] = {0x00, 0x00, 0x00, 0x24, 0xBB, 0xBB, 0x82, 0x00, 0xFF, 0xFF,
                                 0xFF, 0x68, 0x00, 0x01, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    const uint8_t sony[12]    = {0x00, 0x00, 0x00, 0x24, 0xBB, 0xBB, 0x00, 0x01, 0x07, 0xFF, 0x07, 0xFF};
    uint8_t       sector[532] = {0};
    memcpy(sector + 512, widget, 20);

    ASSERT_EQ(aaruf_write_sector_long(ctx, 1, false, sector, SectorStatusDumped, 532), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_write_sector(ctx, 2, false, sector, SectorStatusDumped, 512), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_write_sector_tag(ctx, 2, false, profile, 20, kSectorTagAppleProfile), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);

    for(const uint64_t sector_address : {1ULL, 2ULL})
    {
        uint8_t  tag[20];
        uint32_t length = 20;
        ASSERT_EQ(aaruf_read_sector_tag(ctx, sector_address, false, tag, &length, kSectorTagAppleWidget),
                  AARUF_STATUS_OK);
        EXPECT_EQ(memcmp(tag, widget, 20), 0) << sector_address;

        length = 20;
        ASSERT_EQ(aaruf_read_sector_tag(ctx, sector_address, false, tag, &length, kSectorTagAppleProfile),
                  AARUF_STATUS_OK);
        EXPECT_EQ(memcmp(tag, profile, 20), 0) << sector_address;

        length = 12;
        ASSERT_EQ(aaruf_read_sector_tag(ctx, sector_address, false, tag, &length, kSectorTagAppleSony),
                  AARUF_STATUS_OK);
        EXPECT_EQ(memcmp(tag, sony, 12), 0) << sector_address;

        uint8_t long_sector[532];
        uint8_t status = 0;
        length         = sizeof(long_sector);
        ASSERT_EQ(aaruf_read_sector_long(ctx, sector_address, false, long_sector, &length, &status), AARUF_STATUS_OK);
        EXPECT_EQ(length, 532U);
        EXPECT_EQ(memcmp(long_sector + 512, widget, 20), 0) << sector_address;
    }

    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// MODE 2 subheaders can be written and read as sector tags, and are reported as readable.
TEST_F(SectorTagsFixture, CdMode2Subheader)
{
    const char *kFilename = "test_sector_tags_subheader.aif";
    void       *ctx       = aaruf_create(kFilename, CDROMXA, 2048, 8, 0, 0, "deduplicate=false;compress=false",
                                         reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);
    ASSERT_NE(ctx, nullptr);

    TrackEntry track{};
    track.sequence = 1;
    track.type     = kTrackTypeCdMode2Formless;
    track.start    = 0;
    track.end      = 7;
    track.session  = 1;
    ASSERT_EQ(aaruf_set_tracks(ctx, &track, 1), AARUF_STATUS_OK);

    static const uint8_t kSync[12] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
    uint8_t              sector[2352];

    for(uint64_t i = 0; i < 7; i++)
    {
        memset(sector, static_cast<int>(i), sizeof(sector));
        memcpy(sector, kSync, sizeof(kSync));
        sector[12] = 0x00;
        sector[13] = 0x02;
        sector[14] = static_cast<uint8_t>(i);
        sector[15] = 0x02;
        for(int b = 0; b < 8; b++) sector[16 + b] = static_cast<uint8_t>(0x10 * i + b);
        sector[18] = sector[22] = 0x08;  // Form 1
        ASSERT_EQ(aaruf_write_sector_long(ctx, i, false, sector, SectorStatusDumped, sizeof(sector)), AARUF_STATUS_OK)
            << i;
    }

    // Sector 7: user data plus a subheader written as a tag
    memset(sector, 0x77, 2048);
    ASSERT_EQ(aaruf_write_sector(ctx, 7, false, sector, SectorStatusDumped, 2048), AARUF_STATUS_OK);
    const uint8_t subheader7[8] = {1, 2, 0x20, 4, 1, 2, 0x20, 4};
    ASSERT_EQ(aaruf_write_sector_tag(ctx, 7, false, subheader7, 8, kSectorTagCdSubHeader), AARUF_STATUS_OK);

    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);

    for(uint64_t i = 0; i < 7; i++)
    {
        uint8_t  subheader[8];
        uint32_t length = sizeof(subheader);
        ASSERT_EQ(aaruf_read_sector_tag(ctx, i, false, subheader, &length, kSectorTagCdSubHeader), AARUF_STATUS_OK)
            << i;
        for(int b = 0; b < 8; b++)
            EXPECT_EQ(subheader[b], b == 2 || b == 6 ? 0x08 : static_cast<uint8_t>(0x10 * i + b)) << i << " " << b;
    }

    uint8_t  subheader[8];
    uint32_t length = sizeof(subheader);
    ASSERT_EQ(aaruf_read_sector_tag(ctx, 7, false, subheader, &length, kSectorTagCdSubHeader), AARUF_STATUS_OK);
    EXPECT_EQ(memcmp(subheader, subheader7, 8), 0);

    size_t flags_length = 0;
    ASSERT_EQ(aaruf_get_readable_sector_tags(ctx, nullptr, &flags_length), AARUF_ERROR_BUFFER_TOO_SMALL);
    std::vector<uint8_t> flags(flags_length);
    ASSERT_EQ(aaruf_get_readable_sector_tags(ctx, flags.data(), &flags_length), AARUF_STATUS_OK);
    EXPECT_TRUE(reinterpret_cast<const bool *>(flags.data())[kSectorTagCdSubHeader]);

    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// Asking a long sector's length gives its status, and a sector not dumped answers as such, as plain reads do.
TEST_F(SectorTagsFixture, LongSizeQueryStatus)
{
    struct Case
    {
        const char *filename;
        uint32_t    media_type;
        uint32_t    sector_size;
        uint32_t    long_size;
    };

    for(const Case &test : {Case{"test_sector_tags_long_query_apple.aif", AppleSonySS, 512, 524},
                            Case{"test_sector_tags_long_query_dvd.aif", DVDROM, 2048, 2064}})
    {
        void *ctx = aaruf_create(test.filename, test.media_type, test.sector_size, 4, 0, 0,
                                 "deduplicate=false;compress=false", reinterpret_cast<const uint8_t *>("gtest"), 5,
                                 0, 0, false);
        ASSERT_NE(ctx, nullptr) << test.filename;

        std::vector<uint8_t> sector(test.long_size);
        for(size_t b = 0; b < sector.size(); b++) sector[b] = static_cast<uint8_t>(b);

        ASSERT_EQ(aaruf_write_sector_long(ctx, 0, false, sector.data(), SectorStatusDumped, test.long_size),
                  AARUF_STATUS_OK)
            << test.filename;
        ASSERT_EQ(aaruf_write_sector_long(ctx, 1, false, sector.data(), SectorStatusErrored, test.long_size),
                  AARUF_STATUS_OK)
            << test.filename;
        ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK) << test.filename;

        ctx = aaruf_open(test.filename, false, nullptr);
        ASSERT_NE(ctx, nullptr) << test.filename;

        uint32_t length = 0;
        uint8_t  status = 0xFF;
        EXPECT_EQ(aaruf_read_sector_long(ctx, 0, false, nullptr, &length, &status), AARUF_ERROR_BUFFER_TOO_SMALL)
            << test.filename;
        EXPECT_EQ(length, test.long_size) << test.filename;
        EXPECT_EQ(status, SectorStatusDumped) << test.filename;

        length = 0;
        status = 0xFF;
        EXPECT_EQ(aaruf_read_sector_long(ctx, 1, false, nullptr, &length, &status), AARUF_ERROR_BUFFER_TOO_SMALL)
            << test.filename;
        EXPECT_EQ(status, SectorStatusErrored) << test.filename;

        // Sector 2 was never written
        length = 0;
        status = 0xFF;
        EXPECT_EQ(aaruf_read_sector_long(ctx, 2, false, nullptr, &length, &status), AARUF_STATUS_SECTOR_NOT_DUMPED)
            << test.filename;
        EXPECT_EQ(status, SectorStatusNotDumped) << test.filename;

        EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK) << test.filename;
        remove(test.filename);
    }
}

