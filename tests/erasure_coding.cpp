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
 * @file erasure_coding.cpp
 * @brief Integration tests for erasure coding: create EC image from real test data,
 *        corrupt compressed blocks, and verify recovery via RS decoding.
 */

#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include <gtest/gtest.h>

#include "test_paths.h"

extern "C"
{
#include <aaruformat.h>
#include <aaruformat/errors.h>
}

class ErasureCodingTest : public ::testing::Test
{
  protected:
    /**
     * @brief Copy a file byte-for-byte.
     */
    static bool copy_file(const char *src, const char *dst)
    {
        FILE *in  = fopen(src, "rb");
        FILE *out = fopen(dst, "wb");
        if(!in || !out) { if(in) fclose(in); if(out) fclose(out); return false; }

        uint8_t buf[65536];
        size_t n;
        while((n = fread(buf, 1, sizeof(buf), in)) > 0)
            fwrite(buf, 1, n, out);

        fclose(in);
        fclose(out);
        return true;
    }

    /**
     * @brief Corrupt bytes at a specific offset in a file.
     */
    static void corrupt_file(const char *path, long offset, size_t len)
    {
        FILE *f = fopen(path, "r+b");
        ASSERT_NE(f, nullptr) << "Cannot open file for corruption: " << path;
        fseek(f, offset, SEEK_SET);
        for(size_t i = 0; i < len; i++)
            fputc((int)(0xDE ^ (i & 0xFF)), f);
        fclose(f);
    }

    /**
     * @brief Create a new image with EC from an existing test image.
     *
     * Opens source image, reads all sectors + computes golden CRC64,
     * creates new image with EC enabled, writes all sectors, closes.
     *
     * @param src_path  Path to source .aif image.
     * @param dst_path  Path for new EC-enabled image.
     * @param K         Data blocks per stripe.
     * @param M         Parity blocks per stripe.
     * @param golden_crc Output: CRC64 of all sectors.
     * @param options   Options for the new image.
     * @return true on success.
     */
    bool create_ec_image(const char *src_path, const char *dst_path,
                         uint16_t K, uint16_t M, uint64_t *golden_crc,
                         const char *options = "compress=true;deduplicate=false")
    {
        /* Open source image, a path relative to the directory holding the test data */
        char data_dir[PATH_MAX];
        char full_src_path[PATH_MAX];
        aaru_test_data_dir(data_dir, PATH_MAX);
        snprintf(full_src_path, PATH_MAX, "%s/%s", data_dir, src_path);

        void *src_ctx = aaruf_open(full_src_path, false, nullptr);
        if(!src_ctx) return false;

        ImageInfo info;
        if(aaruf_get_image_info(src_ctx, &info) != AARUF_STATUS_OK)
        { aaruf_close(src_ctx); return false; }

        /* Read all sectors and compute golden CRC64 */
        crc64_ctx *crc_ctx = aaruf_crc64_init();
        std::vector<uint8_t> sector_buf(info.SectorSize);

        for(uint64_t i = 0; i < info.Sectors; i++)
        {
            uint32_t len = info.SectorSize;
            uint8_t  status = 0;
            int32_t  rc = aaruf_read_sector(src_ctx, i, false, sector_buf.data(), &len, &status);
            if(rc != AARUF_STATUS_OK) { aaruf_crc64_free(crc_ctx); aaruf_close(src_ctx); return false; }
            aaruf_crc64_update(crc_ctx, sector_buf.data(), len);
        }
        aaruf_crc64_final(crc_ctx, golden_crc);
        aaruf_crc64_free(crc_ctx);

        /* Create new image with EC */
        void *dst_ctx = aaruf_create(dst_path, info.MediaType, info.SectorSize,
                                     info.Sectors, 0, 0, options,
                                     (const uint8_t *)"gtest_ec", 8, 0, 1, false);
        if(!dst_ctx) { aaruf_close(src_ctx); return false; }

        int32_t ec_rc = aaruf_set_erasure_coding(dst_ctx, 1 /* RS-Vandermonde */, K, M);
        if(ec_rc != AARUF_STATUS_OK) { aaruf_close(dst_ctx); aaruf_close(src_ctx); return false; }

        /* Write all sectors from source to destination */
        for(uint64_t i = 0; i < info.Sectors; i++)
        {
            uint32_t len = info.SectorSize;
            uint8_t  status = 0;
            aaruf_read_sector(src_ctx, i, false, sector_buf.data(), &len, &status);
            int32_t wrc = aaruf_write_sector(dst_ctx, i, false, sector_buf.data(), status, len);
            if(wrc != AARUF_STATUS_OK) { aaruf_close(dst_ctx); aaruf_close(src_ctx); return false; }
        }

        aaruf_close(src_ctx);
        int close_rc = aaruf_close(dst_ctx);
        return close_rc == AARUF_STATUS_OK;
    }

    /**
     * @brief Read all sectors from an image and compute CRC64.
     */
    uint64_t compute_image_crc(const char *path, bool *success)
    {
        *success = false;
        void *ctx = aaruf_open(path, false, nullptr);
        if(!ctx) return 0;

        ImageInfo info;
        if(aaruf_get_image_info(ctx, &info) != AARUF_STATUS_OK) { aaruf_close(ctx); return 0; }

        crc64_ctx *crc_ctx = aaruf_crc64_init();
        std::vector<uint8_t> sector_buf(info.SectorSize);

        for(uint64_t i = 0; i < info.Sectors; i++)
        {
            uint32_t len = info.SectorSize;
            uint8_t  status = 0;
            int32_t  rc = aaruf_read_sector(ctx, i, false, sector_buf.data(), &len, &status);
            if(rc != AARUF_STATUS_OK)
            {
                aaruf_crc64_free(crc_ctx);
                aaruf_close(ctx);
                return 0;
            }
            aaruf_crc64_update(crc_ctx, sector_buf.data(), len);
        }

        uint64_t crc;
        aaruf_crc64_final(crc_ctx, &crc);
        aaruf_crc64_free(crc_ctx);
        aaruf_close(ctx);
        *success = true;
        return crc;
    }

    /**
     * @brief Find a data block offset in the file by scanning for DBLK identifiers.
     *
     * Skips past the header and finds the Nth data block (BlockHeader with identifier == DataBlock
     * and type == kDataTypeUserData).
     *
     * @param path File path.
     * @param skip_count Number of data blocks to skip (0 = first).
     * @return File offset of the block, or -1 if not found.
     */
    long find_data_block_offset(const char *path, int skip_count)
    {
        FILE *f = fopen(path, "rb");
        if(!f) return -1;

        /* Start after the header (128 bytes) */
        fseek(f, 128, SEEK_SET);

        uint8_t buf[4];
        int found = 0;
        long offset = -1;

        while(fread(buf, 1, 4, f) == 4)
        {
            /* Check for DataBlock identifier (0x4B4C4244 = "DBLK" LE) */
            uint32_t id = buf[0] | (buf[1] << 8) | (buf[2] << 16) | (buf[3] << 24);
            if(id == 0x4B4C4244)
            {
                /* Read type field (next 2 bytes) */
                uint16_t type;
                if(fread(&type, 2, 1, f) != 1) break;

                if(type == 1) /* kDataTypeUserData */
                {
                    if(found == skip_count)
                    {
                        offset = ftell(f) - 6; /* Back to start of BlockHeader */
                        break;
                    }
                    found++;
                }

                /* Skip past this block */
                fseek(f, -2, SEEK_CUR); /* back to after identifier */
                /* Read cmpLength to skip the rest */
                fseek(f, 4, SEEK_CUR); /* skip compression(2) + sectorSize(4) wait, no... */
            }

            /* Scan forward byte by byte (slow but reliable for testing) */
            fseek(f, -3, SEEK_CUR);
        }

        fclose(f);
        return offset;
    }

    void SetUp() override
    {
        /* Clean up any leftover temp files from previous runs */
        remove("ec_test_output.aif");
        remove("ec_test_corrupt.aif");
    }

    void TearDown() override
    {
        /* Clean up temp files */
        remove("ec_test_output.aif");
        remove("ec_test_corrupt.aif");
    }
};

/**
 * @test Create EC image from mf2hd.aif, verify uncorrupted reads match golden CRC.
 */
TEST_F(ErasureCodingTest, CreateAndVerifyUncorrupted)
{
    uint64_t golden_crc = 0;
    ASSERT_TRUE(create_ec_image("data/mf2hd.aif", "ec_test_output.aif", 4, 2, &golden_crc));

    bool success = false;
    uint64_t read_crc = compute_image_crc("ec_test_output.aif", &success);
    ASSERT_TRUE(success) << "Failed to read all sectors from EC image";
    EXPECT_EQ(read_crc, golden_crc) << "CRC mismatch on uncorrupted EC image";
}

/**
 * @test Create EC image, corrupt a data block, verify recovery produces correct data.
 */
TEST_F(ErasureCodingTest, RecoverCorruptedDataBlock)
{
    uint64_t golden_crc = 0;
    ASSERT_TRUE(create_ec_image("data/mf2hd.aif", "ec_test_output.aif", 4, 2, &golden_crc));

    /* Copy to corrupt version */
    ASSERT_TRUE(copy_file("ec_test_output.aif", "ec_test_corrupt.aif"));

    /* The first data block starts right after the 128-byte header, aligned.
     * With default blockAlignmentShift=9 (512 bytes), the first block starts at offset 512.
     * Corrupt 128 bytes at offset 550 (past BlockHeader, into compressed payload). */
    corrupt_file("ec_test_corrupt.aif", 550, 128);

    /* Read all sectors — should recover via EC */
    bool success = false;
    uint64_t read_crc = compute_image_crc("ec_test_corrupt.aif", &success);
    ASSERT_TRUE(success) << "EC recovery failed — could not read all sectors from corrupted image";
    EXPECT_EQ(read_crc, golden_crc) << "CRC mismatch after EC recovery";
}

/**
 * @test Create an uncompressed EC image, corrupt a data block, verify recovery produces correct data.
 *
 * Damage to an uncompressed block is not noticed by decompression: the block is checked against its CRC64.
 */
TEST_F(ErasureCodingTest, RecoverCorruptedUncompressedDataBlock)
{
    uint64_t golden_crc = 0;
    ASSERT_TRUE(create_ec_image("data/mf2hd.aif", "ec_test_output.aif", 4, 2, &golden_crc,
                                "compress=false;deduplicate=false"));

    ASSERT_TRUE(copy_file("ec_test_output.aif", "ec_test_corrupt.aif"));

    const long block = find_data_block_offset("ec_test_corrupt.aif", 0);
    ASSERT_GT(block, 0) << "No data block found";

    /* Corrupt 128 bytes of the uncompressed payload, past the BlockHeader */
    corrupt_file("ec_test_corrupt.aif", block + (long)sizeof(BlockHeader) + 100, 128);

    bool     success  = false;
    uint64_t read_crc = compute_image_crc("ec_test_corrupt.aif", &success);
    ASSERT_TRUE(success) << "EC recovery failed on a corrupted uncompressed block";
    EXPECT_EQ(read_crc, golden_crc) << "Recovered data does not match the original";
}

/**
 * @test Create EC image, corrupt the BlockHeader of a data block.
 */
TEST_F(ErasureCodingTest, RecoverCorruptedBlockHeader)
{
    uint64_t golden_crc = 0;
    ASSERT_TRUE(create_ec_image("data/mf2hd.aif", "ec_test_output.aif", 4, 2, &golden_crc));

    ASSERT_TRUE(copy_file("ec_test_output.aif", "ec_test_corrupt.aif"));

    /* Corrupt the first block's header at offset 512 (after alignment).
     * Corrupt 32 bytes = entire BlockHeader, making identifier/compression/sectorSize garbage. */
    corrupt_file("ec_test_corrupt.aif", 512, 32);

    bool success = false;
    uint64_t read_crc = compute_image_crc("ec_test_corrupt.aif", &success);
    ASSERT_TRUE(success) << "EC recovery failed on corrupted BlockHeader";
    EXPECT_EQ(read_crc, golden_crc);
}

/**
 * @test Verify that corrupting a parity block doesn't affect normal reads.
 */
TEST_F(ErasureCodingTest, ParityCorruptionDoesNotAffectReads)
{
    uint64_t golden_crc = 0;
    ASSERT_TRUE(create_ec_image("data/mf2hd.aif", "ec_test_output.aif", 4, 1, &golden_crc));

    ASSERT_TRUE(copy_file("ec_test_output.aif", "ec_test_corrupt.aif"));

    /* Find a parity block (DataType == kDataTypeErasureParity = 104) by scanning */
    FILE *f = fopen("ec_test_corrupt.aif", "r+b");
    ASSERT_NE(f, nullptr);
    fseek(f, 0, SEEK_END);
    long file_size = ftell(f);

    /* Scan from offset 128 for parity block identifier */
    bool found_parity = false;
    for(long pos = 128; pos < file_size - 6; pos++)
    {
        fseek(f, pos, SEEK_SET);
        uint32_t id;
        uint16_t type;
        if(fread(&id, 4, 1, f) != 1) break;
        if(fread(&type, 2, 1, f) != 1) break;

        if(id == 0x4B4C4244 && type == 104) /* DataBlock + kDataTypeErasureParity */
        {
            /* Corrupt 32 bytes of parity payload */
            fseek(f, pos + 40, SEEK_SET);
            for(int i = 0; i < 32; i++) fputc(0xFF, f);
            found_parity = true;
            break;
        }
    }
    fclose(f);

    if(!found_parity) { GTEST_SKIP() << "No parity block found in image"; }

    /* Data should still read fine — parity is only needed during recovery */
    bool success = false;
    uint64_t read_crc = compute_image_crc("ec_test_corrupt.aif", &success);
    ASSERT_TRUE(success);
    EXPECT_EQ(read_crc, golden_crc);
}

/**
 * @test Create EC image with XOR (M=1), corrupt one block, verify recovery.
 */
TEST_F(ErasureCodingTest, RecoverWithXOR_M1)
{
    uint64_t golden_crc = 0;
    ASSERT_TRUE(create_ec_image("data/mf2hd.aif", "ec_test_output.aif", 4, 1, &golden_crc));

    ASSERT_TRUE(copy_file("ec_test_output.aif", "ec_test_corrupt.aif"));

    long block_offset = find_data_block_offset("ec_test_corrupt.aif", 0);
    ASSERT_GT(block_offset, 0);

    corrupt_file("ec_test_corrupt.aif", block_offset + 40, 64);

    bool success = false;
    uint64_t read_crc = compute_image_crc("ec_test_corrupt.aif", &success);
    ASSERT_TRUE(success) << "XOR recovery failed";
    EXPECT_EQ(read_crc, golden_crc);
}

/**
 * @test Corrupt the primary header (first 128 bytes), verify backup header from recovery footer is used.
 */
TEST_F(ErasureCodingTest, BackupHeaderRecovery)
{
    uint64_t golden_crc = 0;
    ASSERT_TRUE(create_ec_image("data/mf2hd.aif", "ec_test_output.aif", 4, 2, &golden_crc));

    ASSERT_TRUE(copy_file("ec_test_output.aif", "ec_test_corrupt.aif"));

    /* Corrupt the first 64 bytes of the file (part of AaruHeaderV2, including the magic) */
    corrupt_file("ec_test_corrupt.aif", 0, 64);

    /* Open should succeed using the backup header from the recovery footer */
    bool success = false;
    uint64_t read_crc = compute_image_crc("ec_test_corrupt.aif", &success);
    ASSERT_TRUE(success) << "Backup header recovery failed — could not open/read corrupted image";
    EXPECT_EQ(read_crc, golden_crc) << "CRC mismatch after backup header recovery";
}

/**
 * @test Create EC image from a CD image (2048-byte sectors) to exercise non-512 sector sizes.
 * This catches the shard_size miscalculation that used current_block_header.sectorSize (0)
 * instead of image_info.SectorSize, causing heap buffer overflow on CD images.
 */
TEST_F(ErasureCodingTest, CDSectorSizeImage)
{
    uint64_t golden_crc = 0;
    ASSERT_TRUE(create_ec_image("data/cdmode1.aif", "ec_test_output.aif", 4, 2, &golden_crc));

    bool success = false;
    uint64_t read_crc = compute_image_crc("ec_test_output.aif", &success);
    ASSERT_TRUE(success) << "Failed to read all sectors from CD EC image";
    EXPECT_EQ(read_crc, golden_crc) << "CRC mismatch on CD EC image";
}

/**
 * @test Damage the tracks block of an erasure coded CD image: opening it must recover the tracks, which needs the
 * erasure coding map loaded before the indexed blocks are processed.
 */
TEST_F(ErasureCodingTest, RecoverCorruptedTracksBlockOnOpen)
{
    const char *kFilename = "ec_tracks_output.aif";

    void *ctx = aaruf_create(kFilename, 15 /* CD-ROM */, 2048, 64, 0, 0, "deduplicate=false;compress=false",
                             (const uint8_t *)"gtest_ec", 8, 0, 1, false);
    ASSERT_NE(ctx, nullptr);
    ASSERT_EQ(aaruf_set_erasure_coding(ctx, 1 /* RS-Vandermonde */, 4, 2), AARUF_STATUS_OK);

    TrackEntry track{};
    track.sequence = 1;
    track.type     = kTrackTypeCdMode1;
    track.start    = 0;
    track.end      = 63;
    track.session  = 1;
    track.flags    = 0x04;
    ASSERT_EQ(aaruf_set_tracks(ctx, &track, 1), AARUF_STATUS_OK);

    uint8_t sector[2048];

    for(uint64_t i = 0; i < 64; i++)
    {
        memset(sector, (int)i, sizeof(sector));
        ASSERT_EQ(aaruf_write_sector(ctx, i, false, sector, SectorStatusDumped, sizeof(sector)), AARUF_STATUS_OK);
    }

    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    // Find the tracks block
    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    uint64_t offset = 0;
    {
        const auto *actx = static_cast<aaruformat_context *>(ctx);

        for(unsigned int i = 0; i < utarray_len(actx->index_entries); i++)
        {
            const auto *entry = static_cast<IndexEntry *>(utarray_eltptr(actx->index_entries, i));
            if(entry->blockType == TracksBlock) offset = entry->offset;
        }
    }
    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    ASSERT_NE(offset, 0U);

    // Damage a track entry, so its CRC fails
    FILE *file = fopen(kFilename, "r+b");
    ASSERT_NE(file, nullptr);
    ASSERT_EQ(fseek(file, (long)(offset + sizeof(TracksHeader) + 2), SEEK_SET), 0);
    const int byte = fgetc(file);
    ASSERT_NE(byte, EOF);
    ASSERT_EQ(fseek(file, (long)(offset + sizeof(TracksHeader) + 2), SEEK_SET), 0);
    fputc(byte ^ 0xFF, file);
    fclose(file);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);

    TrackEntry read_track{};
    size_t     length = sizeof(read_track);
    EXPECT_EQ(aaruf_get_tracks(ctx, (uint8_t *)&read_track, &length), AARUF_STATUS_OK);
    EXPECT_EQ(length, sizeof(TrackEntry));
    EXPECT_EQ(memcmp(&read_track, &track, sizeof(TrackEntry)), 0) << "the tracks must be recovered on open";

    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

namespace
{
/// Offsets of the blocks in the index of an image that match a block type (and a data type, unless it is negative).
std::vector<uint64_t> IndexedBlockOffsets(const char *path, const uint32_t block_type, const int32_t data_type)
{
    std::vector<uint64_t> offsets;
    void                 *ctx = aaruf_open(path, false, nullptr);
    if(ctx == nullptr) return offsets;

    const auto *actx = static_cast<aaruformat_context *>(ctx);
    for(unsigned i = 0; i < utarray_len(actx->index_entries); i++)
    {
        const auto *entry = static_cast<IndexEntry *>(utarray_eltptr(actx->index_entries, i));
        if(entry->blockType == block_type && (data_type < 0 || entry->dataType == data_type))
        {
            // Copied first: push_back() takes a reference, and the field of a packed struct is not aligned
            const uint64_t offset = entry->offset;
            offsets.push_back(offset);
        }
    }

    aaruf_close(ctx);
    return offsets;
}

/// Inverts bytes of a file.
void FlipBytes(const char *path, const uint64_t offset, const size_t count)
{
    FILE *file = fopen(path, "r+b");
    ASSERT_NE(file, nullptr);
    for(size_t i = 0; i < count; i++)
    {
        ASSERT_EQ(fseek(file, static_cast<long>(offset + i), SEEK_SET), 0);
        const int byte = fgetc(file);
        ASSERT_NE(byte, EOF);
        ASSERT_EQ(fseek(file, static_cast<long>(offset + i), SEEK_SET), 0);
        fputc(byte ^ 0xFF, file);
    }
    fclose(file);
}

void FillTag(std::vector<uint8_t> &tag, const int32_t type)
{
    uint32_t state = static_cast<uint32_t>(type) * 2654435761U + 7;
    for(uint8_t &byte : tag)
    {
        state = state * 1103515245U + 12345U;
        byte  = static_cast<uint8_t>(state >> 16);
    }
}
}  // namespace

/**
 * @test Media tags of different sizes share one erasure coding group. Damaging any one of them, in its header or in
 * its data, compressed or not, must leave them all readable: the other blocks of the group, shorter than the shard,
 * must still be recognised as healthy.
 */
TEST_F(ErasureCodingTest, RecoverCorruptedMediaTagAmongDifferentSizes)
{
    const char             *kFilename = "ec_tags_output.aif";
    const char             *kDamaged  = "ec_tags_damaged.aif";
    constexpr int32_t       kTypes[]  = {1, 2, 3, 4, 5};
    constexpr uint32_t      kSizes[]  = {96, 4000, 700, 2048, 33};
    constexpr size_t        kTags     = sizeof(kTypes) / sizeof(kTypes[0]);

    for(const char *options : {"deduplicate=false;compress=false", "deduplicate=false;compress=true",
                               "deduplicate=false;compress=true;zstd=true"})
    {
        SCOPED_TRACE(options);

        void *ctx = aaruf_create(kFilename, 1, 512, 64, 0, 0, options, (const uint8_t *)"gtest_ec", 8, 0, 1, false);
        ASSERT_NE(ctx, nullptr);
        ASSERT_EQ(aaruf_set_erasure_coding(ctx, 1 /* RS-Vandermonde */, 4, 1), AARUF_STATUS_OK);

        uint8_t sector[512];
        for(uint64_t i = 0; i < 64; i++)
        {
            memset(sector, static_cast<int>(i + 1), sizeof(sector));
            ASSERT_EQ(aaruf_write_sector(ctx, i, false, sector, SectorStatusDumped, sizeof(sector)), AARUF_STATUS_OK);
        }

        for(size_t t = 0; t < kTags; t++)
        {
            std::vector<uint8_t> tag(kSizes[t]);
            FillTag(tag, kTypes[t]);
            // Half of each tag repeats, so compression makes their sizes on disk differ too
            for(size_t b = tag.size() / 2; b < tag.size(); b++) tag[b] = static_cast<uint8_t>(kTypes[t]);
            ASSERT_EQ(aaruf_write_media_tag(ctx, tag.data(), kTypes[t], kSizes[t]), AARUF_STATUS_OK);
        }

        ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

        std::vector<uint64_t> offsets;
        for(const uint64_t offset : IndexedBlockOffsets(kFilename, DataBlock, -1))
        {
            // Only the media tags: not user data, not parity
            FILE *file = fopen(kFilename, "rb");
            ASSERT_NE(file, nullptr);
            BlockHeader header{};
            ASSERT_EQ(fseek(file, static_cast<long>(offset), SEEK_SET), 0);
            ASSERT_EQ(fread(&header, sizeof(header), 1, file), 1U);
            fclose(file);
            if(header.type != kDataTypeUserData && (header.type < 104 || header.type > 108)) offsets.push_back(offset);
        }
        ASSERT_EQ(offsets.size(), kTags);

        for(size_t damaged = 0; damaged < offsets.size() * 2; damaged++)
        {
            SCOPED_TRACE(damaged);
            ASSERT_TRUE(copy_file(kFilename, kDamaged));

            // First the data of each tag, then the header of each tag
            if(damaged < offsets.size())
                FlipBytes(kDamaged, offsets[damaged] + sizeof(BlockHeader) + 8, 4);
            else
                FlipBytes(kDamaged, offsets[damaged - offsets.size()], sizeof(BlockHeader));

            ctx = aaruf_open(kDamaged, false, nullptr);
            ASSERT_NE(ctx, nullptr);

            for(size_t t = 0; t < kTags; t++)
            {
                std::vector<uint8_t> expected(kSizes[t]);
                FillTag(expected, kTypes[t]);
                for(size_t b = expected.size() / 2; b < expected.size(); b++)
                    expected[b] = static_cast<uint8_t>(kTypes[t]);

                std::vector<uint8_t> actual(kSizes[t]);
                uint32_t             length = kSizes[t];
                ASSERT_EQ(aaruf_read_media_tag(ctx, actual.data(), kTypes[t], &length), AARUF_STATUS_OK)
                    << "media tag " << kTypes[t] << " was not recovered";
                ASSERT_EQ(length, kSizes[t]);
                EXPECT_EQ(actual, expected) << "media tag " << kTypes[t];
            }

            EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
        }
    }

    remove(kFilename);
    remove(kDamaged);
}

/**
 * @test A data block with a damaged header is recovered also when the caller asks for the size of the sector first,
 * with no buffer, as aaruf_read_sector_long() does.
 */
TEST_F(ErasureCodingTest, RecoverCorruptedBlockHeaderAskingForSize)
{
    uint64_t golden_crc = 0;
    ASSERT_TRUE(create_ec_image("data/mf2hd.aif", "ec_test_output.aif", 4, 2, &golden_crc));
    ASSERT_TRUE(copy_file("ec_test_output.aif", "ec_test_corrupt.aif"));

    const long block = find_data_block_offset("ec_test_corrupt.aif", 0);
    ASSERT_GT(block, 0);
    corrupt_file("ec_test_corrupt.aif", block, sizeof(BlockHeader));

    void *ctx = aaruf_open("ec_test_corrupt.aif", false, nullptr);
    ASSERT_NE(ctx, nullptr);

    uint32_t length = 0;
    uint8_t  status = 0;
    ASSERT_EQ(aaruf_read_sector(ctx, 0, false, nullptr, &length, &status), AARUF_ERROR_BUFFER_TOO_SMALL);
    ASSERT_EQ(length, 512U);

    uint8_t small[16];
    length = sizeof(small);
    ASSERT_EQ(aaruf_read_sector(ctx, 0, false, small, &length, &status), AARUF_ERROR_BUFFER_TOO_SMALL);
    ASSERT_EQ(length, 512U);
    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    bool           success  = false;
    const uint64_t read_crc = compute_image_crc("ec_test_corrupt.aif", &success);
    ASSERT_TRUE(success);
    EXPECT_EQ(read_crc, golden_crc);
}

/**
 * @test The whole header is damaged, not only its first bytes: every field must come from the backup header.
 */
TEST_F(ErasureCodingTest, BackupHeaderRecoveryOfWholeHeader)
{
    uint64_t golden_crc = 0;
    ASSERT_TRUE(create_ec_image("data/mf2hd.aif", "ec_test_output.aif", 4, 2, &golden_crc));
    ASSERT_TRUE(copy_file("ec_test_output.aif", "ec_test_corrupt.aif"));

    corrupt_file("ec_test_corrupt.aif", 0, sizeof(AaruHeaderV2));

    bool           success  = false;
    const uint64_t read_crc = compute_image_crc("ec_test_corrupt.aif", &success);
    ASSERT_TRUE(success) << "The image could not be opened and read with its whole header damaged";
    EXPECT_EQ(read_crc, golden_crc);
}

/**
 * @test Secondary DDT tables of different sizes on disk share an erasure coding group: damaging any one of them must
 * leave every sector readable.
 */
TEST_F(ErasureCodingTest, RecoverCorruptedSecondaryDdtAmongDifferentSizes)
{
    const char        *kFilename = "ec_ddt_output.aif";
    const char        *kDamaged  = "ec_ddt_damaged.aif";
    constexpr uint64_t kSectors  = 2048;

    auto fill = [](uint8_t *sector, const uint64_t address)
    {
        uint32_t state = static_cast<uint32_t>(address) * 2654435761U + 3;
        for(size_t i = 0; i < 512; i++)
        {
            state     = state * 1103515245U + 12345U;
            sector[i] = static_cast<uint8_t>(state >> 16);
        }
    };

    // Sectors left unwritten make the tables compress to different sizes
    auto written = [](const uint64_t address) { return address % 256 <= address / 256 * 30 + 20; };

    void *ctx = aaruf_create(kFilename, 1, 512, kSectors, 0, 0, "deduplicate=false;compress=true;table_shift=8",
                             (const uint8_t *)"gtest_ec", 8, 0, 1, false);
    ASSERT_NE(ctx, nullptr);
    ASSERT_EQ(aaruf_set_erasure_coding(ctx, 1 /* RS-Vandermonde */, 4, 1), AARUF_STATUS_OK);

    uint8_t sector[512];
    for(uint64_t i = 0; i < kSectors; i++)
    {
        if(!written(i)) continue;
        fill(sector, i);
        ASSERT_EQ(aaruf_write_sector(ctx, i, false, sector, SectorStatusDumped, sizeof(sector)), AARUF_STATUS_OK);
    }

    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    const std::vector<uint64_t> offsets = IndexedBlockOffsets(kFilename, DeDuplicationTableSecondary, -1);
    ASSERT_GE(offsets.size(), 4U);

    for(size_t damaged = 0; damaged < offsets.size(); damaged++)
    {
        SCOPED_TRACE(damaged);
        ASSERT_TRUE(copy_file(kFilename, kDamaged));
        FlipBytes(kDamaged, offsets[damaged] + sizeof(DdtHeader2) + 6, 4);

        ctx = aaruf_open(kDamaged, false, nullptr);
        ASSERT_NE(ctx, nullptr);

        for(uint64_t i = 0; i < kSectors; i++)
        {
            uint8_t  actual[512];
            uint32_t length = sizeof(actual);
            uint8_t  status = 0xFF;
            const int32_t res = aaruf_read_sector(ctx, i, false, actual, &length, &status);

            if(!written(i))
            {
                ASSERT_EQ(res, AARUF_STATUS_SECTOR_NOT_DUMPED) << "sector " << i;
                ASSERT_EQ(status, SectorStatusNotDumped) << "sector " << i;
                continue;
            }

            fill(sector, i);
            ASSERT_EQ(res, AARUF_STATUS_OK) << "sector " << i;
            ASSERT_EQ(status, SectorStatusDumped) << "sector " << i;
            ASSERT_EQ(memcmp(actual, sector, sizeof(sector)), 0) << "sector " << i;
        }

        EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    }

    remove(kFilename);
    remove(kDamaged);
}

/**
 * @test A stripe holds at most 255 shards. An image with more secondary DDT tables than fit in one stripe protects
 * them in several: a damaged table of any stripe is recovered, and so is one damaged table in each stripe at once.
 */
TEST_F(ErasureCodingTest, RecoverSecondaryDdtBeyondOneStripe)
{
    const char        *kFilename = "ec_ddt_many_output.aif";
    const char        *kDamaged  = "ec_ddt_many_damaged.aif";
    constexpr uint64_t kSectors  = 6000;  // 375 tables of 16 sectors: one full stripe of 254 and a partial one

    auto fill = [](uint8_t *sector, const uint64_t address)
    {
        uint32_t state = static_cast<uint32_t>(address) * 2654435761U + 11;
        for(size_t i = 0; i < 512; i++)
        {
            state     = state * 1103515245U + 12345U;
            sector[i] = static_cast<uint8_t>(state >> 16);
        }
    };

    void *ctx = aaruf_create(kFilename, 1, 512, kSectors, 0, 0, "deduplicate=false;compress=true;table_shift=4",
                             (const uint8_t *)"gtest_ec", 8, 0, 1, false);
    ASSERT_NE(ctx, nullptr);
    ASSERT_EQ(aaruf_set_erasure_coding(ctx, 1 /* RS-Vandermonde */, 4, 1), AARUF_STATUS_OK);

    uint8_t sector[512];
    for(uint64_t i = 0; i < kSectors; i++)
    {
        fill(sector, i);
        ASSERT_EQ(aaruf_write_sector(ctx, i, false, sector, SectorStatusDumped, sizeof(sector)), AARUF_STATUS_OK);
    }

    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    const std::vector<uint64_t> offsets = IndexedBlockOffsets(kFilename, DeDuplicationTableSecondary, -1);
    ASSERT_EQ(offsets.size(), kSectors / 16);

    auto expect_all_sectors = [&](const char *path)
    {
        void *image = aaruf_open(path, false, nullptr);
        ASSERT_NE(image, nullptr);

        for(uint64_t i = 0; i < kSectors; i++)
        {
            uint8_t  actual[512];
            uint8_t  expected[512];
            uint32_t length = sizeof(actual);
            uint8_t  status = 0xFF;

            fill(expected, i);
            ASSERT_EQ(aaruf_read_sector(image, i, false, actual, &length, &status), AARUF_STATUS_OK) << "sector " << i;
            ASSERT_EQ(memcmp(actual, expected, sizeof(expected)), 0) << "sector " << i;
        }

        EXPECT_EQ(aaruf_close(image), AARUF_STATUS_OK);
    };

    // The first and last table of each stripe, and one in the middle of each
    for(const size_t damaged : {size_t{0}, size_t{100}, size_t{253}, size_t{254}, size_t{300}, offsets.size() - 1})
    {
        SCOPED_TRACE(damaged);
        ASSERT_TRUE(copy_file(kFilename, kDamaged));
        FlipBytes(kDamaged, offsets[damaged] + sizeof(DdtHeader2) + 6, 4);
        expect_all_sectors(kDamaged);
    }

    // One table of each stripe at once: each stripe has its own parity
    ASSERT_TRUE(copy_file(kFilename, kDamaged));
    FlipBytes(kDamaged, offsets[7] + sizeof(DdtHeader2) + 6, 4);
    FlipBytes(kDamaged, offsets[330] + sizeof(DdtHeader2) + 6, 4);
    expect_all_sectors(kDamaged);

    remove(kFilename);
    remove(kDamaged);
}

/**
 * @test The index of an erasure coded image is damaged, in its header or in its entries: it is rebuilt from its
 * parity and the image opens and reads as before.
 */
TEST_F(ErasureCodingTest, RecoverCorruptedIndex)
{
    uint64_t golden_crc = 0;
    ASSERT_TRUE(create_ec_image("data/mf2hd.aif", "ec_test_output.aif", 4, 2, &golden_crc));

    void *ctx = aaruf_open("ec_test_output.aif", false, nullptr);
    ASSERT_NE(ctx, nullptr);
    const uint64_t index_offset = static_cast<aaruformat_context *>(ctx)->header.indexOffset;
    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    ASSERT_NE(index_offset, 0U);

    // The identifier, the whole header, one entry, and several entries
    const struct
    {
        uint64_t offset;
        size_t   count;
    } damages[] = {{index_offset, 4},
                   {index_offset, sizeof(IndexHeader3)},
                   {index_offset + sizeof(IndexHeader3) + 6, 8},
                   {index_offset + sizeof(IndexHeader3), 3 * sizeof(IndexEntry)}};

    for(const auto &damage : damages)
    {
        SCOPED_TRACE(damage.offset);
        SCOPED_TRACE(damage.count);
        ASSERT_TRUE(copy_file("ec_test_output.aif", "ec_test_corrupt.aif"));
        FlipBytes("ec_test_corrupt.aif", damage.offset, damage.count);

        bool           success  = false;
        const uint64_t read_crc = compute_image_crc("ec_test_corrupt.aif", &success);
        ASSERT_TRUE(success) << "The image with a damaged index could not be opened and read";
        EXPECT_EQ(read_crc, golden_crc);
    }
}

/**
 * @test The header and the index are both damaged: the backup header gives the place of the index, and the index
 * is rebuilt from its parity.
 */
TEST_F(ErasureCodingTest, RecoverCorruptedHeaderAndIndex)
{
    uint64_t golden_crc = 0;
    ASSERT_TRUE(create_ec_image("data/mf2hd.aif", "ec_test_output.aif", 4, 2, &golden_crc));

    void *ctx = aaruf_open("ec_test_output.aif", false, nullptr);
    ASSERT_NE(ctx, nullptr);
    const uint64_t index_offset = static_cast<aaruformat_context *>(ctx)->header.indexOffset;
    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ASSERT_TRUE(copy_file("ec_test_output.aif", "ec_test_corrupt.aif"));
    corrupt_file("ec_test_corrupt.aif", 0, sizeof(AaruHeaderV2));
    FlipBytes("ec_test_corrupt.aif", index_offset, sizeof(IndexHeader3) + sizeof(IndexEntry));

    bool           success  = false;
    const uint64_t read_crc = compute_image_crc("ec_test_corrupt.aif", &success);
    ASSERT_TRUE(success);
    EXPECT_EQ(read_crc, golden_crc);
}

/**
 * @test The user data DDT named by the index is damaged, in its header or in its table, in a single-level DDT and in
 * the primary table of a multi-level one, compressed or not: it is rebuilt from its parity.
 */
TEST_F(ErasureCodingTest, RecoverCorruptedPrimaryDdt)
{
    for(const char *options : {"compress=true;deduplicate=false;table_shift=0",
                               "compress=false;deduplicate=false;table_shift=0",
                               "compress=true;zstd=true;deduplicate=true;table_shift=0",
                               "compress=true;deduplicate=false;table_shift=5",
                               "compress=false;deduplicate=true;table_shift=5"})
    {
        SCOPED_TRACE(options);

        uint64_t golden_crc = 0;
        ASSERT_TRUE(create_ec_image("data/mf2hd.aif", "ec_test_output.aif", 4, 2, &golden_crc, options));

        const std::vector<uint64_t> offsets =
            IndexedBlockOffsets("ec_test_output.aif", DeDuplicationTable2, kDataTypeUserData);
        ASSERT_EQ(offsets.size(), 1U);

        // The identifier, the whole header, and the table
        const struct
        {
            uint64_t offset;
            size_t   count;
        } damages[] = {{offsets[0], 4}, {offsets[0], sizeof(DdtHeader2)}, {offsets[0] + sizeof(DdtHeader2) + 9, 6}};

        for(const auto &damage : damages)
        {
            SCOPED_TRACE(damage.offset);
            SCOPED_TRACE(damage.count);
            ASSERT_TRUE(copy_file("ec_test_output.aif", "ec_test_corrupt.aif"));
            FlipBytes("ec_test_corrupt.aif", damage.offset, damage.count);

            bool           success  = false;
            const uint64_t read_crc = compute_image_crc("ec_test_corrupt.aif", &success);
            ASSERT_TRUE(success) << "The image with a damaged DDT could not be opened and read";
            EXPECT_EQ(read_crc, golden_crc);
        }
    }
}

/**
 * @test The CD sector prefix and suffix DDTs are protected with the user data one: damaging any of the three leaves
 * the long sectors readable.
 */
TEST_F(ErasureCodingTest, RecoverCorruptedCdPrefixSuffixDdt)
{
    const char        *kFilename = "ec_cd_ddt_output.aif";
    const char        *kDamaged  = "ec_cd_ddt_damaged.aif";
    constexpr uint64_t kSectors  = 32;

    // Mode 1 sectors with a wrong sync and a wrong ECC, so prefixes and suffixes are stored
    auto fill = [](uint8_t *sector, const uint64_t address)
    {
        for(size_t i = 0; i < 2352; i++) sector[i] = static_cast<uint8_t>(i * 13 + address * 7 + 1);
    };

    void *ctx = aaruf_create(kFilename, 15 /* CD-ROM */, 2048, kSectors, 0, 0, "deduplicate=false;compress=false",
                             (const uint8_t *)"gtest_ec", 8, 0, 1, false);
    ASSERT_NE(ctx, nullptr);
    ASSERT_EQ(aaruf_set_erasure_coding(ctx, 1 /* RS-Vandermonde */, 4, 2), AARUF_STATUS_OK);

    TrackEntry track{};
    track.sequence = 1;
    track.type     = kTrackTypeCdMode1;
    track.start    = 0;
    track.end      = static_cast<int64_t>(kSectors) - 1;
    track.session  = 1;
    track.flags    = 0x04;
    ASSERT_EQ(aaruf_set_tracks(ctx, &track, 1), AARUF_STATUS_OK);

    uint8_t sector[2352];
    for(uint64_t i = 0; i < kSectors; i++)
    {
        fill(sector, i);
        ASSERT_EQ(aaruf_write_sector_long(ctx, i, false, sector, SectorStatusDumped, sizeof(sector)), AARUF_STATUS_OK);
    }

    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    const std::vector<uint64_t> offsets = IndexedBlockOffsets(kFilename, DeDuplicationTable2, -1);
    ASSERT_EQ(offsets.size(), 3U) << "user data, prefix and suffix DDTs";

    for(size_t damaged = 0; damaged < offsets.size() * 2; damaged++)
    {
        SCOPED_TRACE(damaged);
        ASSERT_TRUE(copy_file(kFilename, kDamaged));

        // First the table of each DDT, then the header of each
        if(damaged < offsets.size())
            FlipBytes(kDamaged, offsets[damaged] + sizeof(DdtHeader2) + 8, 8);
        else
            FlipBytes(kDamaged, offsets[damaged - offsets.size()], sizeof(DdtHeader2));

        ctx = aaruf_open(kDamaged, false, nullptr);
        ASSERT_NE(ctx, nullptr);

        for(uint64_t i = 0; i < kSectors; i++)
        {
            uint8_t  actual[2352];
            uint32_t length = sizeof(actual);
            uint8_t  status = 0;

            fill(sector, i);
            ASSERT_EQ(aaruf_read_sector_long(ctx, i, false, actual, &length, &status), AARUF_STATUS_OK) << i;
            ASSERT_EQ(length, 2352U);
            ASSERT_EQ(memcmp(actual, sector, sizeof(sector)), 0) << "long sector " << i;
        }

        EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    }

    remove(kFilename);
    remove(kDamaged);
}
