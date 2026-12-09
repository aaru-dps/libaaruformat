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
 * @file resume_changes.cpp
 * @brief Changes made to an image opened in resume mode must be stored when it is closed.
 *
 * A new image writes every block when closed. A resumed image only writes the blocks that changed, so everything
 * that changes one has to say so.
 */

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "../include/aaruformat.h"
#include "gtest/gtest.h"

namespace
{
constexpr uint32_t kMediaTypeDvdRom   = 40;
constexpr uint32_t kMediaTypeBdRom    = 60;
constexpr uint32_t kMediaTypeGeneric  = 1;
constexpr uint32_t kDvdLongSectorSize = 2064;
constexpr uint32_t kBdLongSectorSize  = 2052;

void FillLongSector(uint8_t *sector, const uint32_t size, const uint64_t address)
{
    for(uint32_t i = 0; i < size; i++) sector[i] = static_cast<uint8_t>(i * 31 + address * 17 + 5);
}

/// Writes the first half of the long sectors, closes, resumes, writes the second half and checks them all.
void LongSectorsSurviveResume(const char *filename, const uint32_t media_type, const uint32_t long_size)
{
    constexpr uint64_t kSectors = 8;
    uint8_t            sector[kDvdLongSectorSize];
    uint8_t            read_back[kDvdLongSectorSize];

    void *ctx = aaruf_create(filename, media_type, 2048, kSectors, 0, 0, "deduplicate=false;compress=false",
                             reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);
    ASSERT_NE(ctx, nullptr);

    for(uint64_t i = 0; i < kSectors / 2; i++)
    {
        FillLongSector(sector, long_size, i);
        ASSERT_EQ(aaruf_write_sector_long(ctx, i, false, sector, SectorStatusDumped, long_size), AARUF_STATUS_OK);
    }

    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(filename, true, "deduplicate=false;compress=false");
    ASSERT_NE(ctx, nullptr);

    for(uint64_t i = kSectors / 2; i < kSectors; i++)
    {
        FillLongSector(sector, long_size, i);
        ASSERT_EQ(aaruf_write_sector_long(ctx, i, false, sector, SectorStatusDumped, long_size), AARUF_STATUS_OK);
    }

    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(filename, false, nullptr);
    ASSERT_NE(ctx, nullptr);

    for(uint64_t i = 0; i < kSectors; i++)
    {
        uint32_t length = sizeof(read_back);
        uint8_t  status = 0;

        FillLongSector(sector, long_size, i);
        memset(read_back, 0xEE, sizeof(read_back));
        ASSERT_EQ(aaruf_read_sector_long(ctx, i, false, read_back, &length, &status), AARUF_STATUS_OK) << i;
        ASSERT_EQ(length, long_size);
        EXPECT_EQ(memcmp(read_back, sector, long_size), 0) << "Long sector " << i << " differs";
    }

    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(filename);
}
}  // namespace

TEST(ResumeChanges, DvdLongSectorsWrittenAfterResumeAreStored)
{
    LongSectorsSurviveResume("test_resume_dvd_long.aif", kMediaTypeDvdRom, kDvdLongSectorSize);
}

TEST(ResumeChanges, BlurayLongSectorsWrittenAfterResumeAreStored)
{
    LongSectorsSurviveResume("test_resume_bd_long.aif", kMediaTypeBdRom, kBdLongSectorSize);
}

TEST(ResumeChanges, MetadataSetAndClearedAfterResumeIsStored)
{
    const char   *kFilename   = "test_resume_metadata.aif";
    const uint8_t kCreatorA[] = {'A', 0, 'n', 0, 'a', 0};
    const uint8_t kCreatorB[] = {'B', 0, 'e', 0, 'r', 0, 't', 0, 'a', 0};
    const uint8_t kTitle[]    = {'T', 0, 'i', 0};
    uint8_t       buffer[64];
    int32_t       length = 0;

    void *ctx = aaruf_create(kFilename, kMediaTypeGeneric, 512, 4, 0, 0, "deduplicate=false;compress=false",
                             reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);
    ASSERT_NE(ctx, nullptr);
    ASSERT_EQ(aaruf_set_creator(ctx, kCreatorA, sizeof(kCreatorA)), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_set_media_title(ctx, kTitle, sizeof(kTitle)), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, true, nullptr);
    ASSERT_NE(ctx, nullptr);
    ASSERT_EQ(aaruf_set_creator(ctx, kCreatorB, sizeof(kCreatorB)), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_clear_media_title(ctx), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);

    length = sizeof(buffer);
    ASSERT_EQ(aaruf_get_creator(ctx, buffer, &length), AARUF_STATUS_OK);
    ASSERT_EQ(length, static_cast<int32_t>(sizeof(kCreatorB)));
    EXPECT_EQ(memcmp(buffer, kCreatorB, sizeof(kCreatorB)), 0);

    length = sizeof(buffer);
    EXPECT_NE(aaruf_get_media_title(ctx, buffer, &length), AARUF_STATUS_OK) << "The cleared title is still there";
    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    // Clearing the only field left removes the whole block
    ctx = aaruf_open(kFilename, true, nullptr);
    ASSERT_NE(ctx, nullptr);
    ASSERT_EQ(aaruf_clear_creator(ctx), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    length = sizeof(buffer);
    EXPECT_NE(aaruf_get_creator(ctx, buffer, &length), AARUF_STATUS_OK) << "The cleared creator is still there";
    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    remove(kFilename);
}

TEST(ResumeChanges, ChecksumsAreDroppedOnlyWhenUserSectorsChange)
{
    const char        *kFilename = "test_resume_checksums.aif";
    constexpr uint64_t kSectors  = 16;
    uint8_t            sector[512];

    void *ctx = aaruf_create(kFilename, kMediaTypeGeneric, 512, kSectors, 2, 0,
                             "deduplicate=false;compress=false;md5=true;sha1=true",
                             reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);
    ASSERT_NE(ctx, nullptr);

    for(uint64_t i = 0; i < kSectors; i++)
    {
        memset(sector, static_cast<int>(i + 1), sizeof(sector));
        ASSERT_EQ(aaruf_write_sector(ctx, i, false, sector, SectorStatusDumped, sizeof(sector)), AARUF_STATUS_OK);
    }

    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    // Negative sectors are not part of the checksums: writing one keeps them
    ctx = aaruf_open(kFilename, true, "deduplicate=false;compress=false");
    ASSERT_NE(ctx, nullptr);
    memset(sector, 0x77, sizeof(sector));
    ASSERT_EQ(aaruf_write_sector(ctx, 1, true, sector, SectorStatusDumped, sizeof(sector)), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    EXPECT_TRUE(static_cast<aaruformat_context *>(ctx)->checksums.hasMd5);
    EXPECT_TRUE(static_cast<aaruformat_context *>(ctx)->checksums.hasSha1);
    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    // A user sector changes: the checksums are no longer those of the image
    ctx = aaruf_open(kFilename, true, "deduplicate=false;compress=false");
    ASSERT_NE(ctx, nullptr);
    memset(sector, 0x99, sizeof(sector));
    ASSERT_EQ(aaruf_write_sector(ctx, 3, false, sector, SectorStatusDumped, sizeof(sector)), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    EXPECT_FALSE(static_cast<aaruformat_context *>(ctx)->checksums.hasMd5);
    EXPECT_FALSE(static_cast<aaruformat_context *>(ctx)->checksums.hasSha1);
    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    remove(kFilename);
}
