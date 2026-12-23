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

#include <climits>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "../include/aaruformat.h"
#include "gtest/gtest.h"

namespace
{
constexpr uint32_t kFluxDataLen  = 4096;
constexpr uint32_t kFluxIndexLen = 64;

void fill_pattern(uint8_t *buf, size_t length, uint32_t seed);

/// Creates an image with the given number of sectors (none makes an image of flux captures only).
void *create_image(const char *path, uint64_t sectors)
{
    return aaruf_create(path, /*media_type=*/1, /*sector_size=*/512, sectors, /*negative=*/0, /*overflow=*/0,
                        "compress=false", reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, /*is_tape=*/false);
}

/// Adds a flux capture whose contents depend on its capture index.
int32_t write_capture(void *context, uint32_t capture_index)
{
    uint8_t data[kFluxDataLen];
    uint8_t index[kFluxIndexLen];
    fill_pattern(data, kFluxDataLen, 0xA5u + capture_index);
    fill_pattern(index, kFluxIndexLen, 0x5Au + capture_index);

    return aaruf_write_flux_capture(context, /*head=*/0, /*track=*/0, /*subtrack=*/0, capture_index, 25000000ULL,
                                    25000000ULL, data, kFluxDataLen, index, kFluxIndexLen);
}

/// Reads a flux capture back and compares it with what write_capture() stored.
void expect_capture(void *context, uint32_t capture_index)
{
    uint8_t data[kFluxDataLen];
    uint8_t index[kFluxIndexLen];
    fill_pattern(data, kFluxDataLen, 0xA5u + capture_index);
    fill_pattern(index, kFluxIndexLen, 0x5Au + capture_index);

    uint32_t read_index_len = kFluxIndexLen;
    uint32_t read_data_len  = kFluxDataLen;
    uint8_t  read_index[kFluxIndexLen];
    uint8_t  read_data[kFluxDataLen];

    ASSERT_EQ(aaruf_read_flux_capture(context, 0, 0, 0, capture_index, read_index, &read_index_len, read_data,
                                      &read_data_len),
              AARUF_STATUS_OK)
        << "Cannot read flux capture " << capture_index;
    EXPECT_EQ(read_data_len, kFluxDataLen);
    EXPECT_EQ(read_index_len, kFluxIndexLen);
    EXPECT_EQ(memcmp(read_data, data, kFluxDataLen), 0) << "Flux data mismatch in capture " << capture_index;
    EXPECT_EQ(memcmp(read_index, index, kFluxIndexLen), 0) << "Flux index mismatch in capture " << capture_index;
}

/// Number of flux captures the image lists.
size_t count_captures(void *context)
{
    size_t length = 0;
    if(aaruf_get_flux_captures(context, nullptr, &length) != AARUF_ERROR_BUFFER_TOO_SMALL) return 0;

    return length / sizeof(FluxCaptureMeta);
}

/// Reads the index of an image straight from the file.
std::vector<IndexEntry> read_index(const char *path)
{
    std::vector<IndexEntry> entries;
    FILE                   *f = fopen(path, "rb");
    if(f == nullptr) return entries;

    AaruHeaderV2 header;
    IndexHeader3 index_header;
    if(fread(&header, sizeof(header), 1, f) == 1 && fseek(f, static_cast<long>(header.indexOffset), SEEK_SET) == 0 &&
       fread(&index_header, sizeof(index_header), 1, f) == 1 && index_header.identifier == IndexBlock3)
    {
        entries.resize(index_header.entries);
        if(!entries.empty() && fread(entries.data(), sizeof(IndexEntry), entries.size(), f) != entries.size())
            entries.clear();
    }

    fclose(f);
    return entries;
}

/// Offset of the first block of a type in the image, 0 if it has none.
uint64_t find_block(const char *path, uint32_t block_type)
{
    for(const IndexEntry &entry : read_index(path))
        if(entry.blockType == block_type) return entry.offset;

    return 0;
}

/// Overwrites bytes of an image.
bool patch_file(const char *path, uint64_t offset, const void *bytes, size_t length)
{
    FILE *f = fopen(path, "r+b");
    if(f == nullptr) return false;

    const bool ok = fseek(f, static_cast<long>(offset), SEEK_SET) == 0 && fwrite(bytes, 1, length, f) == length;
    fclose(f);
    return ok;
}

/// Fill a buffer with a deterministic, easy-to-validate pattern.
void fill_pattern(uint8_t *buf, size_t length, uint32_t seed)
{
    for(size_t i = 0; i < length; ++i) buf[i] = static_cast<uint8_t>((seed + i * 7u) & 0xFF);
}
}  // namespace

class FluxOnlyImageFixture : public testing::Test
{
public:
    FluxOnlyImageFixture() = default;

protected:
    void SetUp() override {}
    void TearDown() override {}
};

/// Create a flux-only image (all sector counts zero), write a flux capture, close, reopen, verify
/// and read back the flux capture. Sector reads must be rejected with AARUF_ERROR_USER_DATA_NOT_PRESENT.
TEST_F(FluxOnlyImageFixture, create_open_read_verify_flux_only)
{
    constexpr const char *kPath = "test_flux_only.aif";

    // Flux-only intent: user_sectors=0, negative=0, overflow=0, is_tape=false.
    void *context = aaruf_create(kPath, /*media_type=*/1, /*sector_size=*/512, /*user_sectors=*/0, /*negative=*/0,
                                 /*overflow=*/0, "compress=false",
                                 reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, /*is_tape=*/false);
    ASSERT_NE(context, nullptr) << "Failed to create flux-only image";

    constexpr uint32_t kDataLen  = 4096;
    constexpr uint32_t kIndexLen = 64;
    uint8_t            data[kDataLen];
    uint8_t            index[kIndexLen];
    fill_pattern(data, kDataLen, 0xA5u);
    fill_pattern(index, kIndexLen, 0x5Au);

    int32_t flux_write = aaruf_write_flux_capture(context,
                                                  /*head=*/0, /*track=*/0, /*subtrack=*/0,
                                                  /*capture_index=*/0,
                                                  /*data_resolution=*/25000000ULL,
                                                  /*index_resolution=*/25000000ULL, data, kDataLen, index, kIndexLen);
    ASSERT_EQ(flux_write, AARUF_STATUS_OK) << "Failed to write flux capture";

    // Sector writes against a flux-only image must be rejected, not silently accepted.
    uint8_t       sector[512];
    fill_pattern(sector, sizeof(sector), 0u);
    const int32_t sector_write =
        aaruf_write_sector(context, /*sector_address=*/0, /*negative=*/false, sector, SectorStatusDumped, 512);
    EXPECT_EQ(sector_write, AARUF_ERROR_USER_DATA_NOT_PRESENT)
        << "Sector write to flux-only image should be rejected";

    int32_t close_result = aaruf_close(context);
    ASSERT_EQ(close_result, AARUF_STATUS_OK) << "Failed to close flux-only image";

    context = aaruf_open(kPath, /*resume=*/false, /*options=*/nullptr);
    ASSERT_NE(context, nullptr) << "Failed to reopen flux-only image";

    EXPECT_EQ(aaruf_verify_image(context), AARUF_STATUS_OK)
        << "Flux-only image should pass verification";

    uint32_t read_index_len = kIndexLen;
    uint32_t read_data_len  = kDataLen;
    uint8_t  read_index[kIndexLen];
    uint8_t  read_data[kDataLen];
    int32_t  flux_read = aaruf_read_flux_capture(context, /*head=*/0, /*track=*/0, /*subtrack=*/0,
                                                /*capture_index=*/0, read_index, &read_index_len, read_data,
                                                &read_data_len);
    ASSERT_EQ(flux_read, AARUF_STATUS_OK) << "Failed to read back flux capture";
    EXPECT_EQ(read_data_len, kDataLen) << "Unexpected flux data length";
    EXPECT_EQ(read_index_len, kIndexLen) << "Unexpected flux index length";
    EXPECT_EQ(memcmp(read_data, data, kDataLen), 0) << "Flux data round-trip mismatch";
    EXPECT_EQ(memcmp(read_index, index, kIndexLen), 0) << "Flux index round-trip mismatch";

    // Sector reads against a flux-only image must surface the dedicated error code.
    uint32_t sector_length = sizeof(sector);
    uint8_t  sector_status = 0;
    int32_t  sector_read =
        aaruf_read_sector(context, /*sector_address=*/0, /*negative=*/false, sector, &sector_length, &sector_status);
    EXPECT_EQ(sector_read, AARUF_ERROR_USER_DATA_NOT_PRESENT)
        << "Sector read on flux-only image must return AARUF_ERROR_USER_DATA_NOT_PRESENT";
    EXPECT_EQ(sector_status, SectorStatusNotDumped)
        << "Sector status should report not-dumped for flux-only images";

    sector_length = sizeof(sector);
    sector_status = 0;
    int32_t sector_long_read = aaruf_read_sector_long(context, /*sector_address=*/0, /*negative=*/false, sector,
                                                      &sector_length, &sector_status);
    EXPECT_EQ(sector_long_read, AARUF_ERROR_USER_DATA_NOT_PRESENT)
        << "Long sector read on flux-only image must return AARUF_ERROR_USER_DATA_NOT_PRESENT";

    uint32_t tag_length = sizeof(sector);
    int32_t  tag_read =
        aaruf_read_sector_tag(context, /*sector_address=*/0, /*negative=*/false, sector, &tag_length,
                              kSectorTagCdSubchannel);
    EXPECT_EQ(tag_read, AARUF_ERROR_USER_DATA_NOT_PRESENT)
        << "Sector tag read on flux-only image must return AARUF_ERROR_USER_DATA_NOT_PRESENT";

    close_result = aaruf_close(context);
    EXPECT_EQ(close_result, AARUF_STATUS_OK) << "Failed to close reopened flux-only image";

    std::remove(kPath);
}

/// A standard image (with sectors) that has no flux data should still respond to flux reads with
/// AARUF_ERROR_FLUX_DATA_NOT_FOUND. Regression check for the "DDT-present, flux-absent" path.
TEST_F(FluxOnlyImageFixture, regular_image_flux_read_returns_not_found)
{
    constexpr const char *kPath         = "test_regular_no_flux.aif";
    constexpr size_t      kTotalSectors = 16;

    void *context = aaruf_create(kPath, /*media_type=*/1, /*sector_size=*/512, kTotalSectors, /*negative=*/0,
                                 /*overflow=*/0, "compress=false",
                                 reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, /*is_tape=*/false);
    ASSERT_NE(context, nullptr) << "Failed to create regular image";

    uint8_t sector[512];
    fill_pattern(sector, sizeof(sector), 0x42u);
    for(size_t i = 0; i < kTotalSectors; ++i)
    {
        const int32_t write_result = aaruf_write_sector(context, i, false, sector, SectorStatusDumped, 512);
        ASSERT_EQ(write_result, AARUF_STATUS_OK) << "Failed to write sector " << i;
    }

    int32_t close_result = aaruf_close(context);
    ASSERT_EQ(close_result, AARUF_STATUS_OK) << "Failed to close regular image";

    context = aaruf_open(kPath, false, nullptr);
    ASSERT_NE(context, nullptr) << "Failed to reopen regular image";

    EXPECT_EQ(aaruf_verify_image(context), AARUF_STATUS_OK) << "Regular image should pass verification";

    uint8_t  read_data[16];
    uint8_t  read_index[16];
    uint32_t read_data_len  = sizeof(read_data);
    uint32_t read_index_len = sizeof(read_index);

    int32_t flux_read = aaruf_read_flux_capture(context, 0, 0, 0, 0, read_index, &read_index_len, read_data,
                                                &read_data_len);
    EXPECT_EQ(flux_read, AARUF_ERROR_FLUX_DATA_NOT_FOUND)
        << "Regular image without flux should return AARUF_ERROR_FLUX_DATA_NOT_FOUND";

    close_result = aaruf_close(context);
    EXPECT_EQ(close_result, AARUF_STATUS_OK) << "Failed to close reopened regular image";

    std::remove(kPath);
}

/// Every function that works with sectors must refuse an image of flux captures only, without touching the user
/// data DDT it does not have.
TEST_F(FluxOnlyImageFixture, sector_functions_refuse_flux_only_image)
{
    constexpr const char *kPath = "test_flux_only_sector_functions.aif";

    void *context = create_image(kPath, 0);
    ASSERT_NE(context, nullptr);
    ASSERT_EQ(write_capture(context, 0), AARUF_STATUS_OK);

    uint8_t sector[2352];
    fill_pattern(sector, sizeof(sector), 3u);

    EXPECT_EQ(aaruf_write_sector(context, 0, false, sector, SectorStatusDumped, 512), AARUF_ERROR_USER_DATA_NOT_PRESENT);
    EXPECT_EQ(aaruf_write_sector(context, 1000, false, sector, SectorStatusDumped, 512),
              AARUF_ERROR_USER_DATA_NOT_PRESENT);
    EXPECT_EQ(aaruf_write_sector(context, 0, true, sector, SectorStatusDumped, 512), AARUF_ERROR_USER_DATA_NOT_PRESENT);
    EXPECT_EQ(aaruf_write_sector_long(context, 0, false, sector, SectorStatusDumped, 2352),
              AARUF_ERROR_USER_DATA_NOT_PRESENT);
    EXPECT_EQ(aaruf_write_sector_tag(context, 0, false, sector, 96, kSectorTagCdSubchannel),
              AARUF_ERROR_USER_DATA_NOT_PRESENT);
    EXPECT_EQ(aaruf_write_sector_twin(context, 0, false, 1, sector, SectorStatusDumped, 512),
              AARUF_ERROR_USER_DATA_NOT_PRESENT);
    EXPECT_EQ(aaruf_write_sector_twin_long(context, 0, false, 1, sector, SectorStatusDumped, 2352),
              AARUF_ERROR_USER_DATA_NOT_PRESENT);
    EXPECT_EQ(aaruf_write_sector_twin_tag(context, 0, false, 1, sector, 96, kSectorTagCdSubchannel),
              AARUF_ERROR_USER_DATA_NOT_PRESENT);
    EXPECT_EQ(aaruf_clear_sector_twins(context, 0, false), AARUF_ERROR_USER_DATA_NOT_PRESENT);
    EXPECT_EQ(aaruf_flush(context), AARUF_ERROR_INCORRECT_MEDIA_TYPE);

    ASSERT_EQ(aaruf_close(context), AARUF_STATUS_OK);

    // The same when reading, and when the image is opened to go on writing
    for(const bool resume : {false, true})
    {
        context = aaruf_open(kPath, resume, nullptr);
        ASSERT_NE(context, nullptr) << "resume=" << resume;

        uint32_t length = sizeof(sector);
        uint8_t  status = 0;
        uint32_t twins  = 0;

        EXPECT_EQ(aaruf_read_sector(context, 0, false, sector, &length, &status), AARUF_ERROR_USER_DATA_NOT_PRESENT);
        length = sizeof(sector);
        EXPECT_EQ(aaruf_read_sector(context, 1000, false, sector, &length, &status),
                  AARUF_ERROR_USER_DATA_NOT_PRESENT);
        length = sizeof(sector);
        EXPECT_EQ(aaruf_read_sector(context, 0, true, sector, &length, &status), AARUF_ERROR_USER_DATA_NOT_PRESENT);
        length = sizeof(sector);
        EXPECT_EQ(aaruf_read_sector_long(context, 0, false, sector, &length, &status),
                  AARUF_ERROR_USER_DATA_NOT_PRESENT);
        length = sizeof(sector);
        EXPECT_EQ(aaruf_read_sector_tag(context, 0, false, sector, &length, kSectorTagCdSubchannel),
                  AARUF_ERROR_USER_DATA_NOT_PRESENT);
        length = sizeof(sector);
        EXPECT_NE(aaruf_read_track_sector(context, sector, 0, &length, 1, &status), AARUF_STATUS_OK);
        EXPECT_EQ(aaruf_get_sector_twin_count(context, 0, false, &twins), AARUF_ERROR_USER_DATA_NOT_PRESENT);
        length = sizeof(sector);
        EXPECT_EQ(aaruf_read_sector_twin(context, 0, false, 0, sector, &length, &status),
                  AARUF_ERROR_USER_DATA_NOT_PRESENT);
        length = sizeof(sector);
        EXPECT_EQ(aaruf_read_sector_twin(context, 0, false, 1, sector, &length, &status),
                  AARUF_ERROR_USER_DATA_NOT_PRESENT);
        length = sizeof(sector);
        EXPECT_EQ(aaruf_read_sector_twin_long(context, 0, false, 1, sector, &length, &status),
                  AARUF_ERROR_USER_DATA_NOT_PRESENT);
        length = sizeof(sector);
        EXPECT_EQ(aaruf_read_sector_twin_tag(context, 0, false, 1, sector, &length, kSectorTagCdSubchannel),
                  AARUF_ERROR_USER_DATA_NOT_PRESENT);

        if(resume)
        {
            EXPECT_EQ(aaruf_write_sector(context, 0, false, sector, SectorStatusDumped, 512),
                      AARUF_ERROR_USER_DATA_NOT_PRESENT);
            EXPECT_EQ(aaruf_write_sector_long(context, 0, false, sector, SectorStatusDumped, 2352),
                      AARUF_ERROR_USER_DATA_NOT_PRESENT);
            EXPECT_EQ(aaruf_write_sector_tag(context, 0, false, sector, 96, kSectorTagCdSubchannel),
                      AARUF_ERROR_USER_DATA_NOT_PRESENT);
        }

        expect_capture(context, 0);
        EXPECT_EQ(aaruf_close(context), AARUF_STATUS_OK);
    }

    std::remove(kPath);
}

/// Flux captures added to a resumed image of flux captures only go after the ones it had.
TEST_F(FluxOnlyImageFixture, resume_flux_only_keeps_captures)
{
    constexpr const char *kPath = "test_flux_only_resume.aif";

    void *context = create_image(kPath, 0);
    ASSERT_NE(context, nullptr);
    ASSERT_EQ(write_capture(context, 0), AARUF_STATUS_OK);
    ASSERT_EQ(write_capture(context, 1), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(context), AARUF_STATUS_OK);

    // Twice, so captures written by a resumed image are kept too
    for(uint32_t round = 0; round < 2; round++)
    {
        context = aaruf_open(kPath, true, "compress=false");
        ASSERT_NE(context, nullptr);
        ASSERT_EQ(write_capture(context, 2 + round), AARUF_STATUS_OK);
        // The captures of the image can be read while more are being added
        EXPECT_EQ(count_captures(context), 3u + round);
        ASSERT_EQ(aaruf_close(context), AARUF_STATUS_OK);
    }

    // Resuming and adding nothing changes nothing
    context = aaruf_open(kPath, true, "compress=false");
    ASSERT_NE(context, nullptr);
    ASSERT_EQ(aaruf_close(context), AARUF_STATUS_OK);

    size_t flux_blocks = 0;
    for(const IndexEntry &entry : read_index(kPath))
        if(entry.blockType == FluxDataBlock) flux_blocks++;
    EXPECT_EQ(flux_blocks, 1u) << "The index must name one flux data block";

    context = aaruf_open(kPath, false, nullptr);
    ASSERT_NE(context, nullptr);
    EXPECT_EQ(aaruf_verify_image(context), AARUF_STATUS_OK);
    EXPECT_EQ(count_captures(context), 4u);
    for(uint32_t i = 0; i < 4; i++) expect_capture(context, i);
    EXPECT_EQ(aaruf_close(context), AARUF_STATUS_OK);

    std::remove(kPath);
}

/// An image with sectors gets its first flux captures, and then more, when resumed. Sectors and captures stay.
TEST_F(FluxOnlyImageFixture, resume_sector_image_adds_flux)
{
    constexpr const char *kPath         = "test_sectors_resume_flux.aif";
    constexpr uint64_t    kTotalSectors = 16;

    void *context = create_image(kPath, kTotalSectors);
    ASSERT_NE(context, nullptr);

    uint8_t sector[512];
    for(uint64_t i = 0; i < kTotalSectors / 2; i++)
    {
        fill_pattern(sector, sizeof(sector), static_cast<uint32_t>(i));
        ASSERT_EQ(aaruf_write_sector(context, i, false, sector, SectorStatusDumped, 512), AARUF_STATUS_OK);
    }
    ASSERT_EQ(aaruf_close(context), AARUF_STATUS_OK);

    context = aaruf_open(kPath, true, "compress=false");
    ASSERT_NE(context, nullptr);
    ASSERT_EQ(write_capture(context, 0), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(context), AARUF_STATUS_OK);

    context = aaruf_open(kPath, true, "compress=false");
    ASSERT_NE(context, nullptr);
    for(uint64_t i = kTotalSectors / 2; i < kTotalSectors; i++)
    {
        fill_pattern(sector, sizeof(sector), static_cast<uint32_t>(i));
        ASSERT_EQ(aaruf_write_sector(context, i, false, sector, SectorStatusDumped, 512), AARUF_STATUS_OK);
    }
    ASSERT_EQ(write_capture(context, 1), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(context), AARUF_STATUS_OK);

    context = aaruf_open(kPath, false, nullptr);
    ASSERT_NE(context, nullptr);
    EXPECT_EQ(aaruf_verify_image(context), AARUF_STATUS_OK);
    EXPECT_EQ(count_captures(context), 2u);
    expect_capture(context, 0);
    expect_capture(context, 1);

    for(uint64_t i = 0; i < kTotalSectors; i++)
    {
        uint8_t  expected[512];
        uint32_t length = sizeof(sector);
        uint8_t  status = 0;
        fill_pattern(expected, sizeof(expected), static_cast<uint32_t>(i));
        ASSERT_EQ(aaruf_read_sector(context, i, false, sector, &length, &status), AARUF_STATUS_OK) << "sector " << i;
        EXPECT_EQ(memcmp(sector, expected, sizeof(expected)), 0) << "sector " << i;
    }
    EXPECT_EQ(aaruf_close(context), AARUF_STATUS_OK);

    std::remove(kPath);
}

/// An image created without sectors that gets no flux capture has nothing: closing it says so, and it does not open.
TEST_F(FluxOnlyImageFixture, image_with_neither_is_invalid)
{
    constexpr const char *kPath = "test_neither.aif";

    void *context = create_image(kPath, 0);
    ASSERT_NE(context, nullptr);
    EXPECT_EQ(aaruf_close(context), AARUF_ERROR_FLUX_DATA_NOT_FOUND);

    EXPECT_EQ(aaruf_open(kPath, false, nullptr), nullptr);
    EXPECT_EQ(aaruf_open(kPath, true, nullptr), nullptr);

    // The same when the captures added were dropped before closing
    context = create_image(kPath, 0);
    ASSERT_NE(context, nullptr);
    ASSERT_EQ(write_capture(context, 0), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_clear_flux_captures(context), AARUF_STATUS_OK);
    EXPECT_EQ(aaruf_close(context), AARUF_ERROR_FLUX_DATA_NOT_FOUND);
    EXPECT_EQ(aaruf_open(kPath, false, nullptr), nullptr);

    // An image with sectors is valid even when none was written
    context = create_image(kPath, 16);
    ASSERT_NE(context, nullptr);
    EXPECT_EQ(aaruf_close(context), AARUF_STATUS_OK);
    context = aaruf_open(kPath, false, nullptr);
    ASSERT_NE(context, nullptr);
    EXPECT_EQ(aaruf_close(context), AARUF_STATUS_OK);

    std::remove(kPath);
}

/// An image of flux captures only whose flux data block cannot be read has nothing left, so it does not open.
TEST_F(FluxOnlyImageFixture, flux_only_with_damaged_flux_block_does_not_open)
{
    constexpr const char *kPath = "test_flux_only_damaged.aif";

    void *context = create_image(kPath, 0);
    ASSERT_NE(context, nullptr);
    ASSERT_EQ(write_capture(context, 0), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(context), AARUF_STATUS_OK);

    const uint64_t flux_offset = find_block(kPath, FluxDataBlock);
    ASSERT_NE(flux_offset, 0u);

    // Damage an entry, so the CRC of the block does not match
    const uint8_t garbage[4] = {0xDE, 0xAD, 0xBE, 0xEF};
    ASSERT_TRUE(patch_file(kPath, flux_offset + sizeof(FluxHeader), garbage, sizeof(garbage)));
    EXPECT_EQ(aaruf_open(kPath, false, nullptr), nullptr);
    EXPECT_EQ(aaruf_open(kPath, true, nullptr), nullptr);

    // Damage the identifier of the block
    ASSERT_TRUE(patch_file(kPath, flux_offset, garbage, sizeof(garbage)));
    EXPECT_EQ(aaruf_open(kPath, false, nullptr), nullptr);

    std::remove(kPath);
}

/// An image whose index names a user data DDT that cannot be loaded has sectors that cannot be read. It must not open
/// as an image of flux captures only, even when it has flux captures.
TEST_F(FluxOnlyImageFixture, unreadable_user_data_ddt_is_not_flux_only)
{
    constexpr const char *kPath = "test_sectors_flux_damaged_ddt.aif";

    void *context = create_image(kPath, 16);
    ASSERT_NE(context, nullptr);

    uint8_t sector[512];
    fill_pattern(sector, sizeof(sector), 9u);
    ASSERT_EQ(aaruf_write_sector(context, 0, false, sector, SectorStatusDumped, 512), AARUF_STATUS_OK);
    ASSERT_EQ(write_capture(context, 0), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(context), AARUF_STATUS_OK);

    context = aaruf_open(kPath, false, nullptr);
    ASSERT_NE(context, nullptr);
    EXPECT_EQ(aaruf_close(context), AARUF_STATUS_OK);

    const uint64_t ddt_offset = find_block(kPath, DeDuplicationTable2);
    ASSERT_NE(ddt_offset, 0u);

    // A compression this library does not know: the table is skipped, it is not a fatal error by itself
    const uint16_t unknown_compression = 0x7FFF;
    ASSERT_TRUE(patch_file(kPath, ddt_offset + offsetof(DdtHeader2, compression), &unknown_compression,
                           sizeof(unknown_compression)));

    EXPECT_EQ(aaruf_open(kPath, false, nullptr), nullptr);
    EXPECT_EQ(aaruf_open(kPath, true, nullptr), nullptr);

    std::remove(kPath);
}

/// Flux blocks are protected by erasure coding: a damaged flux data block, or a damaged flux payload, in its header or
/// in its data, is read back from the parity, in images with and without sectors.
TEST_F(FluxOnlyImageFixture, damaged_flux_blocks_are_recovered_by_erasure_coding)
{
    constexpr const char *kPath = "test_flux_ec.aif";

    for(uint64_t sectors : {16ull, 0ull})
        for(const char *options : {"compress=false", "compress=true"})
            for(int target = 0; target < 4; target++)
            {
                SCOPED_TRACE(testing::Message() << "sectors=" << sectors << " options=" << options
                                                << " target=" << target);

                void *context = aaruf_create(kPath, 1, 512, sectors, 0, 0, options,
                                             reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);
                ASSERT_NE(context, nullptr);
                ASSERT_EQ(aaruf_set_erasure_coding(context, 1 /* RS-Vandermonde */, 4, 2), AARUF_STATUS_OK);
                if(sectors != 0)
                {
                    uint8_t sector[512];
                    fill_pattern(sector, sizeof(sector), 3u);
                    for(uint64_t i = 0; i < sectors; i++)
                        ASSERT_EQ(aaruf_write_sector(context, i, false, sector, SectorStatusDumped, sizeof(sector)),
                                  AARUF_STATUS_OK);
                }
                ASSERT_EQ(write_capture(context, 0), AARUF_STATUS_OK);
                ASSERT_EQ(write_capture(context, 1), AARUF_STATUS_OK);
                ASSERT_EQ(aaruf_close(context), AARUF_STATUS_OK);

                uint64_t offset = 0;
                if(target < 2)
                {
                    // The flux data block: its header, or its entries
                    offset = find_block(kPath, FluxDataBlock);
                    ASSERT_NE(offset, 0u);
                    if(target == 1) offset += sizeof(FluxHeader) + 4;
                }
                else
                {
                    // The first flux payload: its header, or its data
                    for(const IndexEntry &entry : read_index(kPath))
                        if(entry.blockType == DataStreamPayloadBlock && entry.dataType == kDataTypeFluxData)
                        {
                            offset = entry.offset;
                            break;
                        }
                    ASSERT_NE(offset, 0u);
                    if(target == 3) offset += sizeof(DataStreamPayloadHeader) + 100;
                }

                const uint8_t garbage[8] = {0xDE, 0xAD, 0xBE, 0xEF, 0xDE, 0xAD, 0xBE, 0xEF};
                ASSERT_TRUE(patch_file(kPath, offset, garbage, sizeof(garbage)));

                context = aaruf_open(kPath, false, nullptr);
                ASSERT_NE(context, nullptr);
                EXPECT_EQ(count_captures(context), 2u);
                expect_capture(context, 0);
                expect_capture(context, 1);
                EXPECT_EQ(aaruf_close(context), AARUF_STATUS_OK);
            }

    std::remove(kPath);
}

/// The media type of a flux image is known after it is dumped: it can be changed before closing, and is kept.
TEST_F(FluxOnlyImageFixture, media_type_changed_after_create_is_kept)
{
    constexpr const char *kPath = "test_flux_media_type.aif";

    void *context = create_image(kPath, /*sectors=*/0);
    ASSERT_NE(context, nullptr) << "Cannot create flux-only image";
    ASSERT_EQ(write_capture(context, 0), AARUF_STATUS_OK);

    // DOS_35_HD
    ASSERT_EQ(aaruf_set_media_type(context, 199), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(context), AARUF_STATUS_OK);

    context = aaruf_open(kPath, /*resume=*/false, /*options=*/nullptr);
    ASSERT_NE(context, nullptr) << "Cannot open flux-only image";

    ImageInfo info{};
    ASSERT_EQ(aaruf_get_image_info(context, &info), AARUF_STATUS_OK);
    EXPECT_EQ(info.MediaType, 199u);

    // Not when reading
    EXPECT_EQ(aaruf_set_media_type(context, 1), AARUF_READ_ONLY);
    EXPECT_EQ(aaruf_close(context), AARUF_STATUS_OK);
    remove(kPath);
}
