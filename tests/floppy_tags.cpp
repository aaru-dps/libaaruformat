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
 * @file floppy_tags.cpp
 * @brief Floppy sector tags: address and data marks, data checksums, Amiga sector labels, Apple II volumes, Commodore
 *        disk IDs and weak bit masks, written and read through the sector tag and twin tag functions.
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
std::vector<uint8_t> Pattern(const size_t length, const uint8_t seed)
{
    std::vector<uint8_t> data(length);
    for(size_t i = 0; i < length; i++) data[i] = static_cast<uint8_t>(seed + i * 13);
    return data;
}

void *Create(const char *filename, const uint32_t media_type, const uint64_t sectors, const char *options)
{
    return aaruf_create(filename, media_type, 512, sectors, 0, 1, options, reinterpret_cast<const uint8_t *>("gtest"),
                        5, 0, 0, false);
}

void WriteSectors(void *ctx, const uint64_t count)
{
    for(uint64_t i = 0; i < count; i++)
    {
        const std::vector<uint8_t> data = Pattern(512, static_cast<uint8_t>(i));
        ASSERT_EQ(aaruf_write_sector(ctx, i, false, data.data(), SectorStatusDumped, 512), AARUF_STATUS_OK) << i;
    }
}

/// Reads a tag of variable length: asks its length first, then reads it.
int32_t ReadVariable(const void *ctx, const uint64_t sector, const int32_t tag, std::vector<uint8_t> &out,
                     const uint32_t twin = 0)
{
    uint32_t length = 0;
    int32_t  res    = twin == 0 ? aaruf_read_sector_tag(ctx, sector, false, nullptr, &length, tag)
                                : aaruf_read_sector_twin_tag(ctx, sector, false, twin, nullptr, &length, tag);

    if(res != AARUF_ERROR_INCORRECT_DATA_SIZE) return res;

    out.assign(length, 0);
    return twin == 0 ? aaruf_read_sector_tag(ctx, sector, false, out.data(), &length, tag)
                     : aaruf_read_sector_twin_tag(ctx, sector, false, twin, out.data(), &length, tag);
}
}  // namespace

class FloppyTagsFixture : public testing::TestWithParam<const char *>
{
};

/// Tags of fixed width keep exactly their size and refuse any other.
TEST_P(FloppyTagsFixture, FixedWidthTags)
{
    const char *kFilename = "test_floppy_tags_fixed.aif";
    void       *ctx       = Create(kFilename, CBM_AMIGA_35_DD, 8, GetParam());
    ASSERT_NE(ctx, nullptr);
    WriteSectors(ctx, 9);

    const std::vector<uint8_t> label = Pattern(16, 0x40);
    const uint8_t              volume[1]{254};
    const uint8_t              disk_id[2]{'3', 'A'};

    EXPECT_EQ(aaruf_write_sector_tag(ctx, 2, false, label.data(), 16, kSectorTagAmigaSectorLabel), AARUF_STATUS_OK);
    EXPECT_EQ(aaruf_write_sector_tag(ctx, 8, false, label.data(), 16, kSectorTagAmigaSectorLabel), AARUF_STATUS_OK);
    EXPECT_EQ(aaruf_write_sector_tag(ctx, 3, false, volume, 1, kSectorTagAppleIIVolume), AARUF_STATUS_OK);
    EXPECT_EQ(aaruf_write_sector_tag(ctx, 4, false, disk_id, 2, kSectorTagCommodoreDiskId), AARUF_STATUS_OK);

    // Another size, negative sectors and sectors past the end are refused
    EXPECT_EQ(aaruf_write_sector_tag(ctx, 2, false, label.data(), 15, kSectorTagAmigaSectorLabel),
              AARUF_ERROR_INCORRECT_DATA_SIZE);
    EXPECT_EQ(aaruf_write_sector_tag(ctx, 3, false, disk_id, 2, kSectorTagAppleIIVolume),
              AARUF_ERROR_INCORRECT_DATA_SIZE);
    EXPECT_EQ(aaruf_write_sector_tag(ctx, 1, true, volume, 1, kSectorTagAppleIIVolume),
              AARUF_ERROR_SECTOR_OUT_OF_BOUNDS);
    EXPECT_EQ(aaruf_write_sector_tag(ctx, 9, false, volume, 1, kSectorTagAppleIIVolume),
              AARUF_ERROR_SECTOR_OUT_OF_BOUNDS);

    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);

    uint8_t  buffer[16];
    uint32_t length = sizeof(buffer);
    ASSERT_EQ(aaruf_read_sector_tag(ctx, 2, false, buffer, &length, kSectorTagAmigaSectorLabel), AARUF_STATUS_OK);
    EXPECT_EQ(memcmp(buffer, label.data(), 16), 0);
    length = sizeof(buffer);
    ASSERT_EQ(aaruf_read_sector_tag(ctx, 8, false, buffer, &length, kSectorTagAmigaSectorLabel), AARUF_STATUS_OK);
    EXPECT_EQ(memcmp(buffer, label.data(), 16), 0);

    // A buffer of another size gets the tag's size back
    length = 8;
    EXPECT_EQ(aaruf_read_sector_tag(ctx, 2, false, buffer, &length, kSectorTagAmigaSectorLabel),
              AARUF_ERROR_INCORRECT_DATA_SIZE);
    EXPECT_EQ(length, 16u);

    length = 1;
    ASSERT_EQ(aaruf_read_sector_tag(ctx, 3, false, buffer, &length, kSectorTagAppleIIVolume), AARUF_STATUS_OK);
    EXPECT_EQ(buffer[0], 254);
    length = 2;
    ASSERT_EQ(aaruf_read_sector_tag(ctx, 4, false, buffer, &length, kSectorTagCommodoreDiskId), AARUF_STATUS_OK);
    EXPECT_EQ(memcmp(buffer, disk_id, 2), 0);

    // A kind of tag never written is not present
    length = 0;
    EXPECT_EQ(aaruf_read_sector_tag(ctx, 3, false, nullptr, &length, kSectorTagFloppyAddressMark),
              AARUF_ERROR_SECTOR_TAG_NOT_PRESENT);

    // The kinds stored are readable, the others are not
    size_t flags_length = 0;
    ASSERT_EQ(aaruf_get_readable_sector_tags(ctx, nullptr, &flags_length), AARUF_ERROR_BUFFER_TOO_SMALL);
    std::vector<uint8_t> flags(flags_length);
    ASSERT_EQ(aaruf_get_readable_sector_tags(ctx, flags.data(), &flags_length), AARUF_STATUS_OK);
    EXPECT_TRUE(flags[kSectorTagAmigaSectorLabel]);
    EXPECT_TRUE(flags[kSectorTagAppleIIVolume]);
    EXPECT_TRUE(flags[kSectorTagCommodoreDiskId]);
    EXPECT_FALSE(flags[kSectorTagFloppyAddressMark]);

    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// Tags of variable length keep their own length, as records grow to the longest one written.
TEST_P(FloppyTagsFixture, VariableWidthTags)
{
    const char *kFilename = "test_floppy_tags_variable.aif";
    void       *ctx       = Create(kFilename, DOS_35_HD, 8, GetParam());
    ASSERT_NE(ctx, nullptr);
    WriteSectors(ctx, 9);

    // An FM ID field, then a longer MFM one: the records are widened and keep the first
    const uint8_t fm_id[7]{0xFE, 0, 0, 1, 1, 0x12, 0x34};
    const uint8_t mfm_id[10]{0xA1, 0xA1, 0xA1, 0xFE, 0, 0, 2, 2, 0x56, 0x78};
    const uint8_t data_mark[4]{0xA1, 0xA1, 0xA1, 0xF8};
    const uint8_t checksum[2]{0xBE, 0xEF};

    ASSERT_EQ(aaruf_write_sector_tag(ctx, 0, false, fm_id, 7, kSectorTagFloppyAddressMark), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_write_sector_tag(ctx, 1, false, mfm_id, 10, kSectorTagFloppyAddressMark), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_write_sector_tag(ctx, 8, false, fm_id, 7, kSectorTagFloppyAddressMark), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_write_sector_tag(ctx, 1, false, data_mark, 4, kSectorTagFloppyDataMark), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_write_sector_tag(ctx, 1, false, checksum, 2, kSectorTagFloppyDataChecksum), AARUF_STATUS_OK);

    // A weak bit mask as long as the sector
    std::vector<uint8_t> mask(512, 0);
    mask[100] = 0xF0;
    mask[511] = 0x01;
    ASSERT_EQ(aaruf_write_sector_tag(ctx, 5, false, mask.data(), 512, kSectorTagFloppyWeakMask), AARUF_STATUS_OK);

    // Empty tags and negative sectors are refused
    EXPECT_EQ(aaruf_write_sector_tag(ctx, 2, false, fm_id, 0, kSectorTagFloppyAddressMark),
              AARUF_ERROR_INCORRECT_DATA_SIZE);
    EXPECT_EQ(aaruf_write_sector_tag(ctx, 1, true, fm_id, 7, kSectorTagFloppyAddressMark),
              AARUF_ERROR_SECTOR_OUT_OF_BOUNDS);

    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);

    std::vector<uint8_t> tag;
    ASSERT_EQ(ReadVariable(ctx, 0, kSectorTagFloppyAddressMark, tag), AARUF_STATUS_OK);
    EXPECT_EQ(tag, std::vector<uint8_t>(fm_id, fm_id + 7));
    ASSERT_EQ(ReadVariable(ctx, 1, kSectorTagFloppyAddressMark, tag), AARUF_STATUS_OK);
    EXPECT_EQ(tag, std::vector<uint8_t>(mfm_id, mfm_id + 10));
    ASSERT_EQ(ReadVariable(ctx, 8, kSectorTagFloppyAddressMark, tag), AARUF_STATUS_OK);
    EXPECT_EQ(tag, std::vector<uint8_t>(fm_id, fm_id + 7));
    ASSERT_EQ(ReadVariable(ctx, 1, kSectorTagFloppyDataMark, tag), AARUF_STATUS_OK);
    EXPECT_EQ(tag, std::vector<uint8_t>(data_mark, data_mark + 4));
    ASSERT_EQ(ReadVariable(ctx, 1, kSectorTagFloppyDataChecksum, tag), AARUF_STATUS_OK);
    EXPECT_EQ(tag, std::vector<uint8_t>(checksum, checksum + 2));
    ASSERT_EQ(ReadVariable(ctx, 5, kSectorTagFloppyWeakMask, tag), AARUF_STATUS_OK);
    EXPECT_EQ(tag, mask);

    // A larger buffer is fine and gets the real length; sectors without the tag have none
    uint8_t  big[32];
    uint32_t length = sizeof(big);
    ASSERT_EQ(aaruf_read_sector_tag(ctx, 0, false, big, &length, kSectorTagFloppyAddressMark), AARUF_STATUS_OK);
    EXPECT_EQ(length, 7u);
    EXPECT_EQ(ReadVariable(ctx, 2, kSectorTagFloppyAddressMark, tag), AARUF_ERROR_SECTOR_TAG_NOT_PRESENT);
    EXPECT_EQ(ReadVariable(ctx, 0, kSectorTagFloppyWeakMask, tag), AARUF_ERROR_SECTOR_TAG_NOT_PRESENT);

    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// Each physical instance of a repeated sector keeps its own tags, longer ones included.
TEST_P(FloppyTagsFixture, TwinsKeepTheirTags)
{
    const char *kFilename = "test_floppy_tags_twins.aif";
    void       *ctx       = Create(kFilename, DOS_35_HD, 8, GetParam());
    ASSERT_NE(ctx, nullptr);
    WriteSectors(ctx, 8);

    const uint8_t short_id[7]{0xFE, 0, 0, 3, 2, 0xAA, 0xBB};
    const uint8_t long_id[12]{0, 0, 0xA1, 0xA1, 0xA1, 0xFE, 0, 0, 3, 2, 0xCC, 0xDD};
    const uint8_t label_a[16]{1};
    const uint8_t label_b[16]{2};

    ASSERT_EQ(aaruf_write_sector_tag(ctx, 3, false, short_id, 7, kSectorTagFloppyAddressMark), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_write_sector_tag(ctx, 3, false, label_a, 16, kSectorTagAmigaSectorLabel), AARUF_STATUS_OK);

    // Twin #1: other data, a longer address mark (widens every record), its own label and a weak mask
    const std::vector<uint8_t> twin_data = Pattern(512, 0x77);
    std::vector<uint8_t>       mask(512, 0);
    mask[0] = 0xFF;
    ASSERT_EQ(aaruf_write_sector_twin(ctx, 3, false, 1, twin_data.data(), SectorStatusErrored, 512), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_write_sector_twin_tag(ctx, 3, false, 1, long_id, 12, kSectorTagFloppyAddressMark),
              AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_write_sector_twin_tag(ctx, 3, false, 1, label_b, 16, kSectorTagAmigaSectorLabel),
              AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_write_sector_twin_tag(ctx, 3, false, 1, mask.data(), 512, kSectorTagFloppyWeakMask),
              AARUF_STATUS_OK);

    // Twin #2: data only
    ASSERT_EQ(aaruf_write_sector_twin(ctx, 3, false, 2, twin_data.data(), SectorStatusDumped, 512), AARUF_STATUS_OK);

    // Replacing twin #1's address mark keeps the rest of it
    uint8_t replaced[12];
    memcpy(replaced, long_id, 12);
    replaced[11] = 0xEE;
    ASSERT_EQ(aaruf_write_sector_twin_tag(ctx, 3, false, 1, replaced, 12, kSectorTagFloppyAddressMark),
              AARUF_STATUS_OK);

    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);

    std::vector<uint8_t> tag;
    ASSERT_EQ(ReadVariable(ctx, 3, kSectorTagFloppyAddressMark, tag), AARUF_STATUS_OK);
    EXPECT_EQ(tag, std::vector<uint8_t>(short_id, short_id + 7));
    ASSERT_EQ(ReadVariable(ctx, 3, kSectorTagFloppyAddressMark, tag, 1), AARUF_STATUS_OK);
    EXPECT_EQ(tag, std::vector<uint8_t>(replaced, replaced + 12));
    ASSERT_EQ(ReadVariable(ctx, 3, kSectorTagFloppyWeakMask, tag, 1), AARUF_STATUS_OK);
    EXPECT_EQ(tag, mask);
    EXPECT_EQ(ReadVariable(ctx, 3, kSectorTagFloppyWeakMask, tag), AARUF_ERROR_SECTOR_TAG_NOT_PRESENT);
    EXPECT_EQ(ReadVariable(ctx, 3, kSectorTagFloppyAddressMark, tag, 2), AARUF_ERROR_SECTOR_TAG_NOT_PRESENT);

    uint8_t  label[16];
    uint32_t length = 16;
    ASSERT_EQ(aaruf_read_sector_tag(ctx, 3, false, label, &length, kSectorTagAmigaSectorLabel), AARUF_STATUS_OK);
    EXPECT_EQ(memcmp(label, label_a, 16), 0);
    length = 16;
    ASSERT_EQ(aaruf_read_sector_twin_tag(ctx, 3, false, 1, label, &length, kSectorTagAmigaSectorLabel),
              AARUF_STATUS_OK);
    EXPECT_EQ(memcmp(label, label_b, 16), 0);

    // Reading a twin leaves twin #0's tags in place
    ASSERT_EQ(ReadVariable(ctx, 3, kSectorTagFloppyAddressMark, tag), AARUF_STATUS_OK);
    EXPECT_EQ(tag, std::vector<uint8_t>(short_id, short_id + 7));

    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// A resumed image keeps its tags and takes new ones.
TEST_P(FloppyTagsFixture, Resume)
{
    const char *kFilename = "test_floppy_tags_resume.aif";
    void       *ctx       = Create(kFilename, DOS_35_HD, 8, GetParam());
    ASSERT_NE(ctx, nullptr);
    WriteSectors(ctx, 8);

    const uint8_t first[7]{0xFE, 0, 0, 1, 2, 3, 4};
    const uint8_t second[9]{0xA1, 0xA1, 0xA1, 0xFE, 0, 0, 5, 2, 6};
    ASSERT_EQ(aaruf_write_sector_tag(ctx, 0, false, first, 7, kSectorTagFloppyAddressMark), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, true, GetParam());
    ASSERT_NE(ctx, nullptr);
    ASSERT_EQ(aaruf_write_sector_tag(ctx, 4, false, second, 9, kSectorTagFloppyAddressMark), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);

    std::vector<uint8_t> tag;
    ASSERT_EQ(ReadVariable(ctx, 0, kSectorTagFloppyAddressMark, tag), AARUF_STATUS_OK);
    EXPECT_EQ(tag, std::vector<uint8_t>(first, first + 7));
    ASSERT_EQ(ReadVariable(ctx, 4, kSectorTagFloppyAddressMark, tag), AARUF_STATUS_OK);
    EXPECT_EQ(tag, std::vector<uint8_t>(second, second + 9));

    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// Floppy tags belong to block media.
TEST_P(FloppyTagsFixture, OnlyBlockMedia)
{
    const char *kFilename = "test_floppy_tags_optical.aif";
    void       *ctx = aaruf_create(kFilename, DVDROM, 2048, 8, 0, 0, GetParam(),
                                   reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);
    ASSERT_NE(ctx, nullptr);

    const uint8_t mark[4]{0xA1, 0xA1, 0xA1, 0xFB};
    EXPECT_EQ(aaruf_write_sector_tag(ctx, 0, false, mark, 4, kSectorTagFloppyDataMark),
              AARUF_ERROR_INCORRECT_MEDIA_TYPE);

    uint32_t length = 0;
    EXPECT_EQ(aaruf_read_sector_tag(ctx, 0, false, nullptr, &length, kSectorTagFloppyDataMark),
              AARUF_ERROR_INCORRECT_MEDIA_TYPE);

    aaruf_close(ctx);
    remove(kFilename);
}

INSTANTIATE_TEST_SUITE_P(Options, FloppyTagsFixture,
                         testing::Values("deduplicate=false;compress=false", "deduplicate=true;compress=true",
                                         "deduplicate=true;compress=true;zstd=true"));
