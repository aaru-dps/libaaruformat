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
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "../include/aaruformat.h"
#include "gtest/gtest.h"
#include "test_paths.h"

class CreateImageFixture : public testing::Test
{
public:
    CreateImageFixture() = default;

protected:
    void SetUp() override
    {
        // Test data path will be set by CMake
    }

    void TearDown() override
    {
        // Cleanup if needed
    }
};

TEST_F(CreateImageFixture, create_image_uncompresed_duplicated)
{
    char path[PATH_MAX];
    char filename[PATH_MAX];

    aaru_test_data_dir(path, PATH_MAX);
    snprintf(filename, PATH_MAX, "%s/data/random", path);

    // Open random file
    FILE *f = fopen(filename, "rb");
    ASSERT_NE(f, nullptr) << "Failed to open random data file";

    uint8_t *buffer = static_cast<uint8_t *>(malloc(1048576));
    fread(buffer, 1, 1048576, f);
    fclose(f);

    constexpr size_t total_sectors = 128 * 1024 * 1024 / 512;  // 128 MiB / 512 bytes

    // Create image
    void *context = aaruf_create("test.aif", 1, 512, total_sectors, 0, 0, "deduplicate=false;compress=false",
                                 reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);

    // Verify that the file was successfully opened
    ASSERT_NE(context, nullptr) << "Failed to create test.aif";

    crc64_ctx *ctx           = aaruf_crc64_init();
    uint64_t   generated_crc = 0;

    // Write data in sectors of 512 bytes
    for(size_t sector = 0; sector < total_sectors; ++sector)
    {
        const size_t  buffer_offset = sector * 512 % 1048576;  // Roll back to start when reaching end
        const int32_t write_result =
            aaruf_write_sector(context, sector, false, buffer + buffer_offset, SectorStatusDumped, 512);
        ASSERT_EQ(write_result, AARUF_STATUS_OK) << "Failed to write sector " << sector;

        aaruf_crc64_update(ctx, buffer + buffer_offset, 512);
    }

    aaruf_crc64_final(ctx, &generated_crc);
    aaruf_crc64_free(ctx);

    // Close the image
    int32_t close_result = aaruf_close(context);
    ASSERT_EQ(close_result, AARUF_STATUS_OK) << "Failed to close image";
    free(buffer);

    // Reopen the image
    context = aaruf_open("test.aif", false, NULL);
    ASSERT_NE(context, nullptr) << "Failed to open test.aif";

    // Get image info to verify it's a valid image
    ImageInfo     image_info;
    const int32_t result = aaruf_get_image_info(context, &image_info);

    ASSERT_EQ(result, AARUF_STATUS_OK) << "Failed to get image info";

    // Basic sanity checks on the image info
    ASSERT_EQ(image_info.HasPartitions, false) << "Image should not have partitions";
    ASSERT_EQ(image_info.HasSessions, false) << "Image should not have sessions";
    ASSERT_EQ(image_info.Sectors, total_sectors) << "Unexpected number of sectors";
    ASSERT_EQ(image_info.SectorSize, 512) << "Unexpected sector size";
    ASSERT_STREQ(image_info.Version, "2.0") << "Unexpected image version";
    ASSERT_STREQ(image_info.Application, "gtest") << "Unexpected application name";
    ASSERT_STREQ(image_info.ApplicationVersion, "0.0") << "Unexpected application version";
    ASSERT_EQ(image_info.MediaType, 1) << "Unexpected media type";
    ASSERT_EQ(image_info.MetadataMediaType, 1) << "Unexpected metadata media type";

    ctx          = aaruf_crc64_init();
    uint64_t crc = 0;

    for(int i = 0; i < total_sectors; i++)
    {
        uint8_t  sector_buffer[512];
        uint32_t length        = sizeof(sector_buffer);
        uint8_t  sector_status = 0;

        const int32_t read_result = aaruf_read_sector(context, i, false, sector_buffer, &length, &sector_status);
        EXPECT_EQ(read_result, AARUF_STATUS_OK) << "Failed to read sector " << i;
        EXPECT_EQ(length, 512U) << "Unexpected length for sector " << i;
        aaruf_crc64_update(ctx, sector_buffer, 512);
    }

    aaruf_crc64_final(ctx, &crc);
    aaruf_crc64_free(ctx);

    ASSERT_EQ(crc, generated_crc) << "Unexpected CRC64 for image data";

    // Close the image
    close_result = aaruf_close(context);
    EXPECT_EQ(close_result, AARUF_STATUS_OK) << "Failed to close image";
}

TEST_F(CreateImageFixture, create_image_uncompresed_deduplicated)
{
    char path[PATH_MAX];
    char filename[PATH_MAX];

    aaru_test_data_dir(path, PATH_MAX);
    snprintf(filename, PATH_MAX, "%s/data/random", path);

    // Open random file
    FILE *f = fopen(filename, "rb");
    ASSERT_NE(f, nullptr) << "Failed to open random data file";

    uint8_t *buffer = static_cast<uint8_t *>(malloc(1048576));
    fread(buffer, 1, 1048576, f);
    fclose(f);

    constexpr size_t total_sectors = 128 * 1024 * 1024 / 512;  // 128 MiB / 512 bytes

    // Create image
    void *context = aaruf_create("test.aif", 1, 512, total_sectors, 0, 0, "deduplicate=true;compress=false",
                                 reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);

    // Verify that the file was successfully opened
    ASSERT_NE(context, nullptr) << "Failed to create test.aif";

    crc64_ctx *ctx           = aaruf_crc64_init();
    uint64_t   generated_crc = 0;

    // Write data in sectors of 512 bytes
    for(size_t sector = 0; sector < total_sectors; ++sector)
    {
        const size_t  buffer_offset = sector * 512 % 1048576;  // Roll back to start when reaching end
        const int32_t write_result =
            aaruf_write_sector(context, sector, false, buffer + buffer_offset, SectorStatusDumped, 512);
        ASSERT_EQ(write_result, AARUF_STATUS_OK) << "Failed to write sector " << sector;

        aaruf_crc64_update(ctx, buffer + buffer_offset, 512);
    }

    aaruf_crc64_final(ctx, &generated_crc);
    aaruf_crc64_free(ctx);

    // Close the image
    int32_t close_result = aaruf_close(context);
    ASSERT_EQ(close_result, AARUF_STATUS_OK) << "Failed to close image";
    free(buffer);

    // Reopen the image
    context = aaruf_open("test.aif", false, NULL);
    ASSERT_NE(context, nullptr) << "Failed to open test.aif";

    // Get image info to verify it's a valid image
    ImageInfo     image_info;
    const int32_t result = aaruf_get_image_info(context, &image_info);

    ASSERT_EQ(result, AARUF_STATUS_OK) << "Failed to get image info";

    // Basic sanity checks on the image info
    ASSERT_EQ(image_info.HasPartitions, false) << "Image should not have partitions";
    ASSERT_EQ(image_info.HasSessions, false) << "Image should not have sessions";
    ASSERT_EQ(image_info.Sectors, total_sectors) << "Unexpected number of sectors";
    ASSERT_EQ(image_info.SectorSize, 512) << "Unexpected sector size";
    ASSERT_STREQ(image_info.Version, "2.0") << "Unexpected image version";
    ASSERT_STREQ(image_info.Application, "gtest") << "Unexpected application name";
    ASSERT_STREQ(image_info.ApplicationVersion, "0.0") << "Unexpected application version";
    ASSERT_EQ(image_info.MediaType, 1) << "Unexpected media type";
    ASSERT_EQ(image_info.MetadataMediaType, 1) << "Unexpected metadata media type";

    ctx          = aaruf_crc64_init();
    uint64_t crc = 0;

    for(int i = 0; i < total_sectors; i++)
    {
        uint8_t  sector_buffer[512];
        uint32_t length        = sizeof(sector_buffer);
        uint8_t  sector_status = 0;

        const int32_t read_result = aaruf_read_sector(context, i, false, sector_buffer, &length, &sector_status);
        EXPECT_EQ(read_result, AARUF_STATUS_OK) << "Failed to read sector " << i;
        EXPECT_EQ(length, 512U) << "Unexpected length for sector " << i;
        aaruf_crc64_update(ctx, sector_buffer, 512);
    }

    aaruf_crc64_final(ctx, &crc);
    aaruf_crc64_free(ctx);

    ASSERT_EQ(crc, generated_crc) << "Unexpected CRC64 for image data";

    // Close the image
    close_result = aaruf_close(context);
    EXPECT_EQ(close_result, AARUF_STATUS_OK) << "Failed to close image";
}

TEST_F(CreateImageFixture, create_image_compresed_duplicated)
{
    char path[PATH_MAX];
    char filename[PATH_MAX];

    aaru_test_data_dir(path, PATH_MAX);
    snprintf(filename, PATH_MAX, "%s/data/random", path);

    // Open random file
    FILE *f = fopen(filename, "rb");
    ASSERT_NE(f, nullptr) << "Failed to open random data file";

    uint8_t *buffer = static_cast<uint8_t *>(malloc(1048576));
    fread(buffer, 1, 1048576, f);
    fclose(f);

    constexpr size_t total_sectors = 128 * 1024 * 1024 / 512;  // 128 MiB / 512 bytes

    // Create image
    void *context = aaruf_create("test.aif", 1, 512, total_sectors, 0, 0, "deduplicate=false;compress=true",
                                 reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);

    // Verify that the file was successfully opened
    ASSERT_NE(context, nullptr) << "Failed to create test.aif";

    crc64_ctx *ctx           = aaruf_crc64_init();
    uint64_t   generated_crc = 0;

    // Write data in sectors of 512 bytes
    for(size_t sector = 0; sector < total_sectors; ++sector)
    {
        const size_t  buffer_offset = sector * 512 % 1048576;  // Roll back to start when reaching end
        const int32_t write_result =
            aaruf_write_sector(context, sector, false, buffer + buffer_offset, SectorStatusDumped, 512);
        ASSERT_EQ(write_result, AARUF_STATUS_OK) << "Failed to write sector " << sector;

        aaruf_crc64_update(ctx, buffer + buffer_offset, 512);
    }

    aaruf_crc64_final(ctx, &generated_crc);
    aaruf_crc64_free(ctx);

    // Close the image
    int32_t close_result = aaruf_close(context);
    ASSERT_EQ(close_result, AARUF_STATUS_OK) << "Failed to close image";
    free(buffer);

    // Reopen the image
    context = aaruf_open("test.aif", false, NULL);
    ASSERT_NE(context, nullptr) << "Failed to open test.aif";

    // Get image info to verify it's a valid image
    ImageInfo     image_info;
    const int32_t result = aaruf_get_image_info(context, &image_info);

    ASSERT_EQ(result, AARUF_STATUS_OK) << "Failed to get image info";

    // Basic sanity checks on the image info
    ASSERT_EQ(image_info.HasPartitions, false) << "Image should not have partitions";
    ASSERT_EQ(image_info.HasSessions, false) << "Image should not have sessions";
    ASSERT_EQ(image_info.Sectors, total_sectors) << "Unexpected number of sectors";
    ASSERT_EQ(image_info.SectorSize, 512) << "Unexpected sector size";
    ASSERT_STREQ(image_info.Version, "2.0") << "Unexpected image version";
    ASSERT_STREQ(image_info.Application, "gtest") << "Unexpected application name";
    ASSERT_STREQ(image_info.ApplicationVersion, "0.0") << "Unexpected application version";
    ASSERT_EQ(image_info.MediaType, 1) << "Unexpected media type";
    ASSERT_EQ(image_info.MetadataMediaType, 1) << "Unexpected metadata media type";

    ctx          = aaruf_crc64_init();
    uint64_t crc = 0;

    for(int i = 0; i < total_sectors; i++)
    {
        uint8_t  sector_buffer[512];
        uint32_t length        = sizeof(sector_buffer);
        uint8_t  sector_status = 0;

        const int32_t read_result = aaruf_read_sector(context, i, false, sector_buffer, &length, &sector_status);
        EXPECT_EQ(read_result, AARUF_STATUS_OK) << "Failed to read sector " << i;
        EXPECT_EQ(length, 512U) << "Unexpected length for sector " << i;
        aaruf_crc64_update(ctx, sector_buffer, 512);
    }

    aaruf_crc64_final(ctx, &crc);
    aaruf_crc64_free(ctx);

    ASSERT_EQ(crc, generated_crc) << "Unexpected CRC64 for image data";

    // Close the image
    close_result = aaruf_close(context);
    EXPECT_EQ(close_result, AARUF_STATUS_OK) << "Failed to close image";
}

TEST_F(CreateImageFixture, create_image_compresed_deduplicated)
{
    char path[PATH_MAX];
    char filename[PATH_MAX];

    aaru_test_data_dir(path, PATH_MAX);
    snprintf(filename, PATH_MAX, "%s/data/random", path);

    // Open random file
    FILE *f = fopen(filename, "rb");
    ASSERT_NE(f, nullptr) << "Failed to open random data file";

    uint8_t *buffer = static_cast<uint8_t *>(malloc(1048576));
    fread(buffer, 1, 1048576, f);
    fclose(f);

    constexpr size_t total_sectors = 128 * 1024 * 1024 / 512;  // 128 MiB / 512 bytes

    // Create image
    void *context = aaruf_create("test.aif", 1, 512, total_sectors, 0, 0, "deduplicate=true;compress=true",
                                 reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);

    // Verify that the file was successfully opened
    ASSERT_NE(context, nullptr) << "Failed to create test.aif";

    crc64_ctx *ctx           = aaruf_crc64_init();
    uint64_t   generated_crc = 0;

    // Write data in sectors of 512 bytes
    for(size_t sector = 0; sector < total_sectors; ++sector)
    {
        const size_t  buffer_offset = sector * 512 % 1048576;  // Roll back to start when reaching end
        const int32_t write_result =
            aaruf_write_sector(context, sector, false, buffer + buffer_offset, SectorStatusDumped, 512);
        ASSERT_EQ(write_result, AARUF_STATUS_OK) << "Failed to write sector " << sector;

        aaruf_crc64_update(ctx, buffer + buffer_offset, 512);
    }

    aaruf_crc64_final(ctx, &generated_crc);
    aaruf_crc64_free(ctx);

    // Close the image
    int32_t close_result = aaruf_close(context);
    ASSERT_EQ(close_result, AARUF_STATUS_OK) << "Failed to close image";
    free(buffer);

    // Reopen the image
    context = aaruf_open("test.aif", false, NULL);
    ASSERT_NE(context, nullptr) << "Failed to open test.aif";

    // Get image info to verify it's a valid image
    ImageInfo     image_info;
    const int32_t result = aaruf_get_image_info(context, &image_info);

    ASSERT_EQ(result, AARUF_STATUS_OK) << "Failed to get image info";

    // Basic sanity checks on the image info
    ASSERT_EQ(image_info.HasPartitions, false) << "Image should not have partitions";
    ASSERT_EQ(image_info.HasSessions, false) << "Image should not have sessions";
    ASSERT_EQ(image_info.Sectors, total_sectors) << "Unexpected number of sectors";
    ASSERT_EQ(image_info.SectorSize, 512) << "Unexpected sector size";
    ASSERT_STREQ(image_info.Version, "2.0") << "Unexpected image version";
    ASSERT_STREQ(image_info.Application, "gtest") << "Unexpected application name";
    ASSERT_STREQ(image_info.ApplicationVersion, "0.0") << "Unexpected application version";
    ASSERT_EQ(image_info.MediaType, 1) << "Unexpected media type";
    ASSERT_EQ(image_info.MetadataMediaType, 1) << "Unexpected metadata media type";

    ctx          = aaruf_crc64_init();
    uint64_t crc = 0;

    for(int i = 0; i < total_sectors; i++)
    {
        uint8_t  sector_buffer[512];
        uint32_t length        = sizeof(sector_buffer);
        uint8_t  sector_status = 0;

        const int32_t read_result = aaruf_read_sector(context, i, false, sector_buffer, &length, &sector_status);
        EXPECT_EQ(read_result, AARUF_STATUS_OK) << "Failed to read sector " << i;
        EXPECT_EQ(length, 512U) << "Unexpected length for sector " << i;
        aaruf_crc64_update(ctx, sector_buffer, 512);
    }

    aaruf_crc64_final(ctx, &crc);
    aaruf_crc64_free(ctx);

    ASSERT_EQ(crc, generated_crc) << "Unexpected CRC64 for image data";

    // Close the image
    close_result = aaruf_close(context);
    EXPECT_EQ(close_result, AARUF_STATUS_OK) << "Failed to close image";
}

TEST_F(CreateImageFixture, create_image_resume)
{
    char path[PATH_MAX];
    char filename[PATH_MAX];

    aaru_test_data_dir(path, PATH_MAX);
    snprintf(filename, PATH_MAX, "%s/data/random", path);

    // Open random file
    FILE *f = fopen(filename, "rb");
    ASSERT_NE(f, nullptr) << "Failed to open random data file";

    uint8_t *buffer = static_cast<uint8_t *>(malloc(1048576));
    fread(buffer, 1, 1048576, f);
    fclose(f);

    constexpr size_t total_sectors = 128 * 1024 * 1024 / 512;  // 128 MiB / 512 bytes

    // Create image
    void *context = aaruf_create("test.aif", 1, 512, total_sectors, 0, 0, "deduplicate=true;compress=true",
                                 reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);

    // Verify that the file was successfully opened
    ASSERT_NE(context, nullptr) << "Failed to create test.aif";

    crc64_ctx *ctx           = aaruf_crc64_init();
    uint64_t   generated_crc = 0;

    // Write data in sectors of 512 bytes
    for(size_t sector = 0; sector < total_sectors / 2; ++sector)
    {
        const size_t  buffer_offset = sector * 512 % 1048576;  // Roll back to start when reaching end
        const int32_t write_result =
            aaruf_write_sector(context, sector, false, buffer + buffer_offset, SectorStatusDumped, 512);
        ASSERT_EQ(write_result, AARUF_STATUS_OK) << "Failed to write sector " << sector;

        aaruf_crc64_update(ctx, buffer + buffer_offset, 512);
    }

    // Close the image
    int32_t close_result = aaruf_close(context);
    ASSERT_EQ(close_result, AARUF_STATUS_OK) << "Failed to close image";

    context = aaruf_open("test.aif", true, "deduplicate=true;compress=true");

    // Verify that the file was successfully opened
    ASSERT_NE(context, nullptr) << "Failed to re-open test.aif for resume";

    // Write data in sectors of 512 bytes
    for(size_t sector = total_sectors / 2; sector < total_sectors; ++sector)
    {
        const size_t  buffer_offset = sector * 512 % 1048576;  // Roll back to start when reaching end
        const int32_t write_result =
            aaruf_write_sector(context, sector, false, buffer + buffer_offset, SectorStatusDumped, 512);
        ASSERT_EQ(write_result, AARUF_STATUS_OK) << "Failed to write sector " << sector;

        aaruf_crc64_update(ctx, buffer + buffer_offset, 512);
    }

    aaruf_crc64_final(ctx, &generated_crc);
    aaruf_crc64_free(ctx);

    // Close the image
    close_result = aaruf_close(context);
    ASSERT_EQ(close_result, AARUF_STATUS_OK) << "Failed to close image";
    free(buffer);

    // Reopen the image
    context = aaruf_open("test.aif", false, NULL);
    ASSERT_NE(context, nullptr) << "Failed to open test.aif";

    // Get image info to verify it's a valid image
    ImageInfo     image_info;
    const int32_t result = aaruf_get_image_info(context, &image_info);

    ASSERT_EQ(result, AARUF_STATUS_OK) << "Failed to get image info";

    // Basic sanity checks on the image info
    ASSERT_EQ(image_info.HasPartitions, false) << "Image should not have partitions";
    ASSERT_EQ(image_info.HasSessions, false) << "Image should not have sessions";
    ASSERT_EQ(image_info.Sectors, total_sectors) << "Unexpected number of sectors";
    ASSERT_EQ(image_info.SectorSize, 512) << "Unexpected sector size";
    ASSERT_STREQ(image_info.Version, "2.0") << "Unexpected image version";
    ASSERT_STREQ(image_info.Application, "gtest") << "Unexpected application name";
    ASSERT_STREQ(image_info.ApplicationVersion, "0.0") << "Unexpected application version";
    ASSERT_EQ(image_info.MediaType, 1) << "Unexpected media type";
    ASSERT_EQ(image_info.MetadataMediaType, 1) << "Unexpected metadata media type";

    ctx          = aaruf_crc64_init();
    uint64_t crc = 0;

    for(int i = 0; i < total_sectors; i++)
    {
        uint8_t  sector_buffer[512];
        uint32_t length        = sizeof(sector_buffer);
        uint8_t  sector_status = 0;

        const int32_t read_result = aaruf_read_sector(context, i, false, sector_buffer, &length, &sector_status);
        EXPECT_EQ(read_result, AARUF_STATUS_OK) << "Failed to read sector " << i;
        EXPECT_EQ(length, 512U) << "Unexpected length for sector " << i;
        aaruf_crc64_update(ctx, sector_buffer, 512);
    }

    aaruf_crc64_final(ctx, &crc);
    aaruf_crc64_free(ctx);

    ASSERT_EQ(crc, generated_crc) << "Unexpected CRC64 for image data";

    // Close the image
    close_result = aaruf_close(context);
    EXPECT_EQ(close_result, AARUF_STATUS_OK) << "Failed to close image";
}

TEST_F(CreateImageFixture, create_image_table_shift_9)
{
    char path[PATH_MAX];
    char filename[PATH_MAX];

    aaru_test_data_dir(path, PATH_MAX);
    snprintf(filename, PATH_MAX, "%s/data/random", path);

    // Open random file
    FILE *f = fopen(filename, "rb");
    ASSERT_NE(f, nullptr) << "Failed to open random data file";

    uint8_t *buffer = static_cast<uint8_t *>(malloc(1048576));
    fread(buffer, 1, 1048576, f);
    fclose(f);

    constexpr size_t total_sectors = 128 * 1024 * 1024 / 512;  // 128 MiB / 512 bytes

    // Create image
    void *context = aaruf_create("test.aif", 1, 512, total_sectors, 0, 0, "table_shift=9",
                                 reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);

    // Verify that the file was successfully opened
    ASSERT_NE(context, nullptr) << "Failed to create test.aif";

    crc64_ctx *ctx           = aaruf_crc64_init();
    uint64_t   generated_crc = 0;

    // Write data in sectors of 512 bytes
    for(size_t sector = 0; sector < total_sectors; ++sector)
    {
        const size_t  buffer_offset = sector * 512 % 1048576;  // Roll back to start when reaching end
        const int32_t write_result =
            aaruf_write_sector(context, sector, false, buffer + buffer_offset, SectorStatusDumped, 512);
        ASSERT_EQ(write_result, AARUF_STATUS_OK) << "Failed to write sector " << sector;

        aaruf_crc64_update(ctx, buffer + buffer_offset, 512);
    }

    aaruf_crc64_final(ctx, &generated_crc);
    aaruf_crc64_free(ctx);

    // Close the image
    int32_t close_result = aaruf_close(context);
    ASSERT_EQ(close_result, AARUF_STATUS_OK) << "Failed to close image";
    free(buffer);

    // Reopen the image
    context = aaruf_open("test.aif", false, NULL);
    ASSERT_NE(context, nullptr) << "Failed to open test.aif";

    // Get image info to verify it's a valid image
    ImageInfo     image_info;
    const int32_t result = aaruf_get_image_info(context, &image_info);

    ASSERT_EQ(result, AARUF_STATUS_OK) << "Failed to get image info";

    // Basic sanity checks on the image info
    ASSERT_EQ(image_info.HasPartitions, false) << "Image should not have partitions";
    ASSERT_EQ(image_info.HasSessions, false) << "Image should not have sessions";
    ASSERT_EQ(image_info.Sectors, total_sectors) << "Unexpected number of sectors";
    ASSERT_EQ(image_info.SectorSize, 512) << "Unexpected sector size";
    ASSERT_STREQ(image_info.Version, "2.0") << "Unexpected image version";
    ASSERT_STREQ(image_info.Application, "gtest") << "Unexpected application name";
    ASSERT_STREQ(image_info.ApplicationVersion, "0.0") << "Unexpected application version";
    ASSERT_EQ(image_info.MediaType, 1) << "Unexpected media type";
    ASSERT_EQ(image_info.MetadataMediaType, 1) << "Unexpected metadata media type";

    ctx          = aaruf_crc64_init();
    uint64_t crc = 0;

    for(int i = 0; i < total_sectors; i++)
    {
        uint8_t  sector_buffer[512];
        uint32_t length        = sizeof(sector_buffer);
        uint8_t  sector_status = 0;

        const int32_t read_result = aaruf_read_sector(context, i, false, sector_buffer, &length, &sector_status);
        EXPECT_EQ(read_result, AARUF_STATUS_OK) << "Failed to read sector " << i;
        EXPECT_EQ(length, 512U) << "Unexpected length for sector " << i;
        aaruf_crc64_update(ctx, sector_buffer, 512);
    }

    aaruf_crc64_final(ctx, &crc);
    aaruf_crc64_free(ctx);

    ASSERT_EQ(crc, generated_crc) << "Unexpected CRC64 for image data";

    // Close the image
    close_result = aaruf_close(context);
    EXPECT_EQ(close_result, AARUF_STATUS_OK) << "Failed to close image";
}

TEST_F(CreateImageFixture, create_audio_image)
{
    char path[PATH_MAX];
    char filename[PATH_MAX];

    aaru_test_data_dir(path, PATH_MAX);
    snprintf(filename, PATH_MAX, "%s/data/audio.bin", path);

    // Open audio file
    FILE *f = fopen(filename, "rb");
    ASSERT_NE(f, nullptr) << "Failed to open audio.bin data file";

    // Get file size
    fseek(f, 0, SEEK_END);
    const long audio_size = ftell(f);
    fseek(f, 0, SEEK_SET);

    // Read entire audio file into buffer
    uint8_t *buffer = static_cast<uint8_t *>(malloc(audio_size));
    ASSERT_NE(buffer, nullptr) << "Failed to allocate memory for audio data";

    size_t bytes_read = fread(buffer, 1, audio_size, f);
    fclose(f);
    ASSERT_EQ(bytes_read, static_cast<size_t>(audio_size)) << "Failed to read complete audio data";

    // Calculate total size: three times the audio.bin size
    const size_t total_size = audio_size * 3;

    // Create image with default options (NULL for options means defaults)
    void *context = aaruf_create("test_audio.aif", 11, 2352, total_size / 2352, 0, 0, NULL,
                                 reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);

    // Verify that the file was successfully opened
    ASSERT_NE(context, nullptr) << "Failed to create test_audio.aif";

    // Set up a single audio track spanning the entire media
    TrackEntry track;
    memset(&track, 0, sizeof(TrackEntry));
    track.sequence = 1;                            // Track 1
    track.type     = kTrackTypeAudio;                        // Audio track type (0)
    track.start    = 0;                            // Start at sector 0
    track.end      = (audio_size * 3 / 2352) - 1;  // End at last sector (inclusive)
    track.pregap   = 0;                            // No pregap
    track.session  = 1;                            // Session 1
    memset(track.isrc, 0, 13);                     // No ISRC
    track.flags = 0;                               // No special flags

    int32_t track_result = aaruf_set_tracks(context, &track, 1);
    ASSERT_EQ(track_result, AARUF_STATUS_OK) << "Failed to set tracks";

    crc64_ctx *ctx           = aaruf_crc64_init();
    uint64_t   generated_crc = 0;

    // Write audio data three times using write_sector_long
    size_t total_sectors = total_size / 2352;

    for(size_t sector = 0; sector < total_sectors; ++sector)
    {
        // Calculate offset in the original audio buffer (wrap around after each iteration)
        const size_t  buffer_offset = (sector * 2352) % audio_size;
        const int32_t write_result =
            aaruf_write_sector_long(context, sector, false, buffer + buffer_offset, SectorStatusDumped, 2352);
        ASSERT_EQ(write_result, AARUF_STATUS_OK) << "Failed to write sector " << sector;

        aaruf_crc64_update(ctx, buffer + buffer_offset, 2352);
    }

    aaruf_crc64_final(ctx, &generated_crc);
    aaruf_crc64_free(ctx);

    // Close the image
    int32_t close_result = aaruf_close(context);
    ASSERT_EQ(close_result, AARUF_STATUS_OK) << "Failed to close image";
    free(buffer);

    // Reopen the image
    context = aaruf_open("test_audio.aif", false, NULL);
    ASSERT_NE(context, nullptr) << "Failed to open test_audio.aif";

    // Get image info to verify it's a valid image
    ImageInfo     image_info;
    const int32_t result = aaruf_get_image_info(context, &image_info);

    ASSERT_EQ(result, AARUF_STATUS_OK) << "Failed to get image info";

    // Basic sanity checks on the image info
    ASSERT_EQ(image_info.HasPartitions, true) << "Image should not have partitions";
    ASSERT_EQ(image_info.HasSessions, true) << "Image should not have sessions";
    ASSERT_EQ(image_info.Sectors, total_sectors) << "Unexpected number of sectors";
    ASSERT_EQ(image_info.SectorSize, 2352) << "Unexpected sector size";
    ASSERT_STREQ(image_info.Version, "2.0") << "Unexpected image version";
    ASSERT_STREQ(image_info.Application, "gtest") << "Unexpected application name";
    ASSERT_STREQ(image_info.ApplicationVersion, "0.0") << "Unexpected application version";
    ASSERT_EQ(image_info.MediaType, 11) << "Unexpected media type";
    ASSERT_EQ(image_info.MetadataMediaType, 0) << "Unexpected metadata media type";

    ctx          = aaruf_crc64_init();
    uint64_t crc = 0;

    for(size_t i = 0; i < total_sectors; i++)
    {
        uint8_t  sector_buffer[2352];
        uint32_t length        = sizeof(sector_buffer);
        uint8_t  sector_status = 0;

        const int32_t read_result = aaruf_read_sector_long(context, i, false, sector_buffer, &length, &sector_status);
        EXPECT_EQ(read_result, AARUF_STATUS_OK) << "Failed to read sector " << i;
        EXPECT_EQ(length, 2352U) << "Unexpected length for sector " << i;
        aaruf_crc64_update(ctx, sector_buffer, 2352);
    }

    aaruf_crc64_final(ctx, &crc);
    aaruf_crc64_free(ctx);

    ASSERT_EQ(crc, generated_crc) << "Unexpected CRC64 for image data";

    // Close the image
    close_result = aaruf_close(context);
    EXPECT_EQ(close_result, AARUF_STATUS_OK) << "Failed to close image";
}

// Lead-In (negative) and Lead-Out (overflow) sectors lie outside any track, they take the format of the track after
// and before them, as the Compact Disc specifications dictate
TEST_F(CreateImageFixture, create_cd_image_outside_tracks)
{
    char path[PATH_MAX];
    char filename[PATH_MAX];

    aaru_test_data_dir(path, PATH_MAX);
    snprintf(filename, PATH_MAX, "%s/data/random", path);

    // Open random file
    FILE *f = fopen(filename, "rb");
    ASSERT_NE(f, nullptr) << "Failed to open random data file";

    uint8_t *buffer = static_cast<uint8_t *>(malloc(1048576));
    ASSERT_NE(buffer, nullptr) << "Failed to allocate memory for random data";
    fread(buffer, 1, 1048576, f);
    fclose(f);

    constexpr uint64_t total_sectors    = 100;
    constexpr uint64_t negative_sectors = 150;  // More than the first track, by absolute value
    constexpr uint64_t overflow_sectors = 10;
    constexpr uint64_t raw_overflow     = total_sectors + overflow_sectors - 1;  // Stored raw, as older images do

    void *context = aaruf_create("test_cd_outside_tracks.aif", CDROM, 2352, total_sectors, negative_sectors,
                                 overflow_sectors, NULL, reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);
    ASSERT_NE(context, nullptr) << "Failed to create test_cd_outside_tracks.aif";

    // An audio track first, so the Lead-In is audio, and a data track last, so the Lead-Out is data
    TrackEntry tracks[2];
    memset(tracks, 0, sizeof(tracks));
    tracks[0].sequence = 1;
    tracks[0].type     = kTrackTypeAudio;
    tracks[0].start    = 0;
    tracks[0].end      = total_sectors / 2 - 1;
    tracks[0].session  = 1;
    tracks[1].sequence = 2;
    tracks[1].type     = kTrackTypeCdMode1;
    tracks[1].start    = total_sectors / 2;
    tracks[1].end      = total_sectors - 1;
    tracks[1].session  = 1;

    int32_t track_result = aaruf_set_tracks(context, tracks, 2);
    ASSERT_EQ(track_result, AARUF_STATUS_OK) << "Failed to set tracks";

    // Different data for every sector, so none is deduplicated
    auto sector_data = [=](const bool negative, const uint64_t sector) {
        return buffer + ((negative ? sector : negative_sectors + 1 + sector) * 2352) % (1048576 - 2352);
    };

    for(uint64_t sector = 1; sector <= negative_sectors; ++sector)
    {
        const int32_t write_result =
            aaruf_write_sector_long(context, sector, true, sector_data(true, sector), SectorStatusDumped, 2352);
        ASSERT_EQ(write_result, AARUF_STATUS_OK) << "Failed to write negative sector " << sector;
    }

    for(uint64_t sector = 0; sector < raw_overflow; ++sector)
    {
        const int32_t write_result =
            aaruf_write_sector_long(context, sector, false, sector_data(false, sector), SectorStatusDumped, 2352);
        ASSERT_EQ(write_result, AARUF_STATUS_OK) << "Failed to write sector " << sector;
    }

    int32_t write_result =
        aaruf_write_sector(context, raw_overflow, false, sector_data(false, raw_overflow), SectorStatusDumped, 2352);
    ASSERT_EQ(write_result, AARUF_STATUS_OK) << "Failed to write raw overflow sector";

    int32_t close_result = aaruf_close(context);
    ASSERT_EQ(close_result, AARUF_STATUS_OK) << "Failed to close image";

    // Reopen the image
    context = aaruf_open("test_cd_outside_tracks.aif", false, NULL);
    ASSERT_NE(context, nullptr) << "Failed to open test_cd_outside_tracks.aif";

    uint8_t  sector_buffer[2352];
    uint32_t length;
    uint8_t  sector_status;

    for(uint64_t sector = 1; sector <= negative_sectors; ++sector)
    {
        length = sizeof(sector_buffer);

        const int32_t read_result =
            aaruf_read_sector_long(context, sector, true, sector_buffer, &length, &sector_status);
        EXPECT_EQ(read_result, AARUF_STATUS_OK) << "Failed to read negative sector " << sector;
        EXPECT_EQ(length, 2352U) << "Unexpected length for negative sector " << sector;
        EXPECT_EQ(memcmp(sector_buffer, sector_data(true, sector), 2352), 0)
            << "Unexpected data for negative sector " << sector;
    }

    for(uint64_t sector = 0; sector < total_sectors + overflow_sectors; ++sector)
    {
        length = sizeof(sector_buffer);

        const int32_t read_result =
            aaruf_read_sector_long(context, sector, false, sector_buffer, &length, &sector_status);
        EXPECT_EQ(read_result, AARUF_STATUS_OK) << "Failed to read sector " << sector;
        EXPECT_EQ(length, 2352U) << "Unexpected length for sector " << sector;
        EXPECT_EQ(memcmp(sector_buffer, sector_data(false, sector), 2352), 0)
            << "Unexpected data for sector " << sector;
    }

    // The Lead-In takes the audio format of the first track, so it is stored raw
    length = sizeof(sector_buffer);
    EXPECT_EQ(aaruf_read_sector(context, negative_sectors, true, sector_buffer, &length, &sector_status),
              AARUF_STATUS_OK)
        << "Failed to read Lead-In sector user data";
    EXPECT_EQ(length, 2352U) << "Lead-In sector should take the audio format of the first track";

    // The Lead-Out takes the Mode 1 format of the last track, so only its user data is stored
    length = sizeof(sector_buffer);
    EXPECT_EQ(aaruf_read_sector(context, total_sectors, false, sector_buffer, &length, &sector_status),
              AARUF_STATUS_OK)
        << "Failed to read Lead-Out sector user data";
    EXPECT_EQ(length, 2048U) << "Lead-Out sector should take the Mode 1 format of the last track";

    close_result = aaruf_close(context);
    EXPECT_EQ(close_result, AARUF_STATUS_OK) << "Failed to close image";
    free(buffer);
}

TEST_F(CreateImageFixture, create_image_negative_sectors)
{
    char path[PATH_MAX];
    char filename[PATH_MAX];

    aaru_test_data_dir(path, PATH_MAX);
    snprintf(filename, PATH_MAX, "%s/data/random", path);

    // Open random file
    FILE *f = fopen(filename, "rb");
    ASSERT_NE(f, nullptr) << "Failed to open random data file";

    uint8_t *buffer = static_cast<uint8_t *>(malloc(1048576));
    fread(buffer, 1, 1048576, f);
    fclose(f);

    constexpr size_t total_sectors = 128 * 1024 * 1024 / 512;  // 128 MiB / 512 bytes

    // Create image
    void *context = aaruf_create("test.aif", 1, 512, total_sectors, 300, 0, "deduplicate=true;compress=true",
                                 reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);

    // Verify that the file was successfully opened
    ASSERT_NE(context, nullptr) << "Failed to create test.aif";

    crc64_ctx *ctx           = aaruf_crc64_init();
    uint64_t   generated_crc = 0;

    // Write data in sectors of 512 bytes
    for(size_t sector = 1; sector <= 150; ++sector)
    {
        const size_t  buffer_offset = sector * 512 % 1048576;  // Roll back to start when reaching end
        const int32_t write_result =
            aaruf_write_sector(context, sector, true, buffer + buffer_offset, SectorStatusDumped, 512);
        ASSERT_EQ(write_result, AARUF_STATUS_OK) << "Failed to write negative sector " << sector;

        aaruf_crc64_update(ctx, buffer + buffer_offset, 512);
    }

    // Write data in sectors of 512 bytes
    for(size_t sector = 0; sector < total_sectors; ++sector)
    {
        const size_t  buffer_offset = sector * 512 % 1048576;  // Roll back to start when reaching end
        const int32_t write_result =
            aaruf_write_sector(context, sector, false, buffer + buffer_offset, SectorStatusDumped, 512);
        ASSERT_EQ(write_result, AARUF_STATUS_OK) << "Failed to write sector " << sector;

        aaruf_crc64_update(ctx, buffer + buffer_offset, 512);
    }

    aaruf_crc64_final(ctx, &generated_crc);
    aaruf_crc64_free(ctx);

    // Close the image
    int32_t close_result = aaruf_close(context);
    ASSERT_EQ(close_result, AARUF_STATUS_OK) << "Failed to close image";
    free(buffer);

    // Reopen the image
    context = aaruf_open("test.aif", false, NULL);
    ASSERT_NE(context, nullptr) << "Failed to open test.aif";

    // Get image info to verify it's a valid image
    ImageInfo     image_info;
    const int32_t result = aaruf_get_image_info(context, &image_info);

    ASSERT_EQ(result, AARUF_STATUS_OK) << "Failed to get image info";

    // Basic sanity checks on the image info
    ASSERT_EQ(image_info.HasPartitions, false) << "Image should not have partitions";
    ASSERT_EQ(image_info.HasSessions, false) << "Image should not have sessions";
    ASSERT_EQ(image_info.Sectors, total_sectors) << "Unexpected number of sectors";
    ASSERT_EQ(image_info.SectorSize, 512) << "Unexpected sector size";
    ASSERT_STREQ(image_info.Version, "2.0") << "Unexpected image version";
    ASSERT_STREQ(image_info.Application, "gtest") << "Unexpected application name";
    ASSERT_STREQ(image_info.ApplicationVersion, "0.0") << "Unexpected application version";
    ASSERT_EQ(image_info.MediaType, 1) << "Unexpected media type";
    ASSERT_EQ(image_info.MetadataMediaType, 1) << "Unexpected metadata media type";

    ctx          = aaruf_crc64_init();
    uint64_t crc = 0;

    for(int i = 1; i <= 150; i++)
    {
        uint8_t  sector_buffer[512];
        uint32_t length        = sizeof(sector_buffer);
        uint8_t  sector_status = 0;

        const int32_t read_result = aaruf_read_sector(context, i, true, sector_buffer, &length, &sector_status);
        EXPECT_EQ(read_result, AARUF_STATUS_OK) << "Failed to read negative sector " << i;
        EXPECT_EQ(length, 512U) << "Unexpected length for negative sector " << i;
        aaruf_crc64_update(ctx, sector_buffer, 512);
    }

    for(int i = 0; i < total_sectors; i++)
    {
        uint8_t  sector_buffer[512];
        uint32_t length        = sizeof(sector_buffer);
        uint8_t  sector_status = 0;

        const int32_t read_result = aaruf_read_sector(context, i, false, sector_buffer, &length, &sector_status);
        EXPECT_EQ(read_result, AARUF_STATUS_OK) << "Failed to read sector " << i;
        EXPECT_EQ(length, 512U) << "Unexpected length for sector " << i;
        aaruf_crc64_update(ctx, sector_buffer, 512);
    }

    aaruf_crc64_final(ctx, &crc);
    aaruf_crc64_free(ctx);

    ASSERT_EQ(crc, generated_crc) << "Unexpected CRC64 for image data";

    // Close the image
    close_result = aaruf_close(context);
    EXPECT_EQ(close_result, AARUF_STATUS_OK) << "Failed to close image";
}

TEST_F(CreateImageFixture, create_subchannel_uncompressed_image)
{
    char path[PATH_MAX];
    char filename[PATH_MAX];

    aaru_test_data_dir(path, PATH_MAX);
    snprintf(filename, PATH_MAX, "%s/data/audio.bin", path);

    // Open audio file
    FILE *f = fopen(filename, "rb");
    ASSERT_NE(f, nullptr) << "Failed to open audio.bin data file";

    // Get file size
    fseek(f, 0, SEEK_END);
    const long audio_size = ftell(f);
    fseek(f, 0, SEEK_SET);

    // Read entire audio file into buffer
    uint8_t *buffer = static_cast<uint8_t *>(malloc(audio_size));
    ASSERT_NE(buffer, nullptr) << "Failed to allocate memory for audio data";

    size_t bytes_read = fread(buffer, 1, audio_size, f);
    fclose(f);
    ASSERT_EQ(bytes_read, static_cast<size_t>(audio_size)) << "Failed to read complete audio data";

    // Calculate total size: three times the audio.bin size
    const size_t total_size = audio_size * 3;

    // Create image with default options (NULL for options means defaults)
    void *context = aaruf_create("test_audio.aif", 11, 2352, total_size / 2352, 0, 0, "compress=false",
                                 reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);

    // Verify that the file was successfully opened
    ASSERT_NE(context, nullptr) << "Failed to create test_audio.aif";

    // Set up a single audio track spanning the entire media
    TrackEntry track;
    memset(&track, 0, sizeof(TrackEntry));
    track.sequence = 1;                            // Track 1
    track.type     = kTrackTypeAudio;                        // Audio track type (0)
    track.start    = 0;                            // Start at sector 0
    track.end      = (audio_size * 3 / 2352) - 1;  // End at last sector (inclusive)
    track.pregap   = 0;                            // No pregap
    track.session  = 1;                            // Session 1
    memset(track.isrc, 0, 13);                     // No ISRC
    track.flags = 0;                               // No special flags

    int32_t track_result = aaruf_set_tracks(context, &track, 1);
    ASSERT_EQ(track_result, AARUF_STATUS_OK) << "Failed to set tracks";

    crc64_ctx *ctx           = aaruf_crc64_init();
    uint64_t   generated_crc = 0;

    // Write audio data three times using write_sector_long
    size_t total_sectors = total_size / 2352;

    for(size_t sector = 0; sector < total_sectors; ++sector)
    {
        // Calculate offset in the original audio buffer (wrap around after each iteration)
        const size_t  buffer_offset = (sector * 2352) % audio_size;
        const int32_t write_result =
            aaruf_write_sector_long(context, sector, false, buffer + buffer_offset, SectorStatusDumped, 2352);
        ASSERT_EQ(write_result, AARUF_STATUS_OK) << "Failed to write sector " << sector;

        aaruf_crc64_update(ctx, buffer + buffer_offset, 2352);
    }

    aaruf_crc64_final(ctx, &generated_crc);
    aaruf_crc64_free(ctx);

    // Write subchannel data for each sector and calculate CRC64
    crc64_ctx *subchannel_ctx           = aaruf_crc64_init();
    uint64_t   generated_subchannel_crc = 0;
    uint8_t    subchannel_data[96];

    for(size_t sector = 0; sector < total_sectors; ++sector)
    {
        // Generate subchannel pattern based on sector number (96 bytes per sector)
        for(size_t i = 0; i < 96; ++i) { subchannel_data[i] = static_cast<uint8_t>((sector * 96 + i) & 0xFF); }

        const int32_t subchannel_result =
            aaruf_write_sector_tag(context, sector, false, subchannel_data, 96, kSectorTagCdSubchannel);
        ASSERT_EQ(subchannel_result, AARUF_STATUS_OK) << "Failed to write subchannel for sector " << sector;

        // Update CRC64 with the subchannel data we just wrote
        aaruf_crc64_update(subchannel_ctx, subchannel_data, 96);
    }

    aaruf_crc64_final(subchannel_ctx, &generated_subchannel_crc);
    aaruf_crc64_free(subchannel_ctx);

    // Close the image
    int32_t close_result = aaruf_close(context);
    ASSERT_EQ(close_result, AARUF_STATUS_OK) << "Failed to close image";
    free(buffer);

    // Reopen the image
    context = aaruf_open("test_audio.aif", false, NULL);
    ASSERT_NE(context, nullptr) << "Failed to open test_audio.aif";

    // Get image info to verify it's a valid image
    ImageInfo     image_info;
    const int32_t result = aaruf_get_image_info(context, &image_info);

    ASSERT_EQ(result, AARUF_STATUS_OK) << "Failed to get image info";

    // Basic sanity checks on the image info
    ASSERT_EQ(image_info.HasPartitions, true) << "Image should not have partitions";
    ASSERT_EQ(image_info.HasSessions, true) << "Image should not have sessions";
    ASSERT_EQ(image_info.Sectors, total_sectors) << "Unexpected number of sectors";
    ASSERT_EQ(image_info.SectorSize, 2352) << "Unexpected sector size";
    ASSERT_STREQ(image_info.Version, "2.0") << "Unexpected image version";
    ASSERT_STREQ(image_info.Application, "gtest") << "Unexpected application name";
    ASSERT_STREQ(image_info.ApplicationVersion, "0.0") << "Unexpected application version";
    ASSERT_EQ(image_info.MediaType, 11) << "Unexpected media type";
    ASSERT_EQ(image_info.MetadataMediaType, 0) << "Unexpected metadata media type";

    ctx          = aaruf_crc64_init();
    uint64_t crc = 0;

    for(size_t i = 0; i < total_sectors; i++)
    {
        uint8_t  sector_buffer[2352];
        uint32_t length        = sizeof(sector_buffer);
        uint8_t  sector_status = 0;

        const int32_t read_result = aaruf_read_sector_long(context, i, false, sector_buffer, &length, &sector_status);
        EXPECT_EQ(read_result, AARUF_STATUS_OK) << "Failed to read sector " << i;
        EXPECT_EQ(length, 2352U) << "Unexpected length for sector " << i;
        aaruf_crc64_update(ctx, sector_buffer, 2352);
    }

    aaruf_crc64_final(ctx, &crc);
    aaruf_crc64_free(ctx);

    ASSERT_EQ(crc, generated_crc) << "Unexpected CRC64 for image data";

    // Read back and verify subchannel data
    crc64_ctx *subchannel_read_ctx = aaruf_crc64_init();
    uint64_t   read_subchannel_crc = 0;

    for(size_t i = 0; i < total_sectors; i++)
    {
        uint8_t  subchannel_buffer[96];
        uint32_t subchannel_length = sizeof(subchannel_buffer);

        const int32_t subchannel_read_result =
            aaruf_read_sector_tag(context, i, false, subchannel_buffer, &subchannel_length, kSectorTagCdSubchannel);
        EXPECT_EQ(subchannel_read_result, AARUF_STATUS_OK) << "Failed to read subchannel for sector " << i;
        EXPECT_EQ(subchannel_length, 96U) << "Unexpected subchannel length for sector " << i;
        aaruf_crc64_update(subchannel_read_ctx, subchannel_buffer, 96);
    }

    aaruf_crc64_final(subchannel_read_ctx, &read_subchannel_crc);
    aaruf_crc64_free(subchannel_read_ctx);

    ASSERT_EQ(read_subchannel_crc, generated_subchannel_crc) << "Unexpected CRC64 for subchannel data";

    // Close the image
    close_result = aaruf_close(context);
    EXPECT_EQ(close_result, AARUF_STATUS_OK) << "Failed to close image";
}

TEST_F(CreateImageFixture, create_subchannel_compressed_image)
{
    char path[PATH_MAX];
    char filename[PATH_MAX];

    aaru_test_data_dir(path, PATH_MAX);
    snprintf(filename, PATH_MAX, "%s/data/audio.bin", path);

    // Open audio file
    FILE *f = fopen(filename, "rb");
    ASSERT_NE(f, nullptr) << "Failed to open audio.bin data file";

    // Get file size
    fseek(f, 0, SEEK_END);
    const long audio_size = ftell(f);
    fseek(f, 0, SEEK_SET);

    // Read entire audio file into buffer
    uint8_t *buffer = static_cast<uint8_t *>(malloc(audio_size));
    ASSERT_NE(buffer, nullptr) << "Failed to allocate memory for audio data";

    size_t bytes_read = fread(buffer, 1, audio_size, f);
    fclose(f);
    ASSERT_EQ(bytes_read, static_cast<size_t>(audio_size)) << "Failed to read complete audio data";

    // Calculate total size: three times the audio.bin size
    const size_t total_size = audio_size * 3;

    // Create image with default options (NULL for options means defaults)
    void *context = aaruf_create("test_audio.aif", 11, 2352, total_size / 2352, 0, 0, "compress=true",
                                 reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);

    // Verify that the file was successfully opened
    ASSERT_NE(context, nullptr) << "Failed to create test_audio.aif";

    // Set up a single audio track spanning the entire media
    TrackEntry track;
    memset(&track, 0, sizeof(TrackEntry));
    track.sequence = 1;                            // Track 1
    track.type     = kTrackTypeAudio;                        // Audio track type (0)
    track.start    = 0;                            // Start at sector 0
    track.end      = (audio_size * 3 / 2352) - 1;  // End at last sector (inclusive)
    track.pregap   = 0;                            // No pregap
    track.session  = 1;                            // Session 1
    memset(track.isrc, 0, 13);                     // No ISRC
    track.flags = 0;                               // No special flags

    int32_t track_result = aaruf_set_tracks(context, &track, 1);
    ASSERT_EQ(track_result, AARUF_STATUS_OK) << "Failed to set tracks";

    crc64_ctx *ctx           = aaruf_crc64_init();
    uint64_t   generated_crc = 0;

    // Write audio data three times using write_sector_long
    size_t total_sectors = total_size / 2352;

    for(size_t sector = 0; sector < total_sectors; ++sector)
    {
        // Calculate offset in the original audio buffer (wrap around after each iteration)
        const size_t  buffer_offset = (sector * 2352) % audio_size;
        const int32_t write_result =
            aaruf_write_sector_long(context, sector, false, buffer + buffer_offset, SectorStatusDumped, 2352);
        ASSERT_EQ(write_result, AARUF_STATUS_OK) << "Failed to write sector " << sector;

        aaruf_crc64_update(ctx, buffer + buffer_offset, 2352);
    }

    aaruf_crc64_final(ctx, &generated_crc);
    aaruf_crc64_free(ctx);

    // Write subchannel data for each sector and calculate CRC64
    crc64_ctx *subchannel_ctx           = aaruf_crc64_init();
    uint64_t   generated_subchannel_crc = 0;
    uint8_t    subchannel_data[96];

    for(size_t sector = 0; sector < total_sectors; ++sector)
    {
        // Generate subchannel pattern based on sector number (96 bytes per sector)
        for(size_t i = 0; i < 96; ++i) { subchannel_data[i] = static_cast<uint8_t>((sector * 96 + i) & 0xFF); }

        const int32_t subchannel_result =
            aaruf_write_sector_tag(context, sector, false, subchannel_data, 96, kSectorTagCdSubchannel);
        ASSERT_EQ(subchannel_result, AARUF_STATUS_OK) << "Failed to write subchannel for sector " << sector;

        // Update CRC64 with the subchannel data we just wrote
        aaruf_crc64_update(subchannel_ctx, subchannel_data, 96);
    }

    aaruf_crc64_final(subchannel_ctx, &generated_subchannel_crc);
    aaruf_crc64_free(subchannel_ctx);

    // Close the image
    int32_t close_result = aaruf_close(context);
    ASSERT_EQ(close_result, AARUF_STATUS_OK) << "Failed to close image";
    free(buffer);

    // Reopen the image
    context = aaruf_open("test_audio.aif", false, NULL);
    ASSERT_NE(context, nullptr) << "Failed to open test_audio.aif";

    // Get image info to verify it's a valid image
    ImageInfo     image_info;
    const int32_t result = aaruf_get_image_info(context, &image_info);

    ASSERT_EQ(result, AARUF_STATUS_OK) << "Failed to get image info";

    // Basic sanity checks on the image info
    ASSERT_EQ(image_info.HasPartitions, true) << "Image should not have partitions";
    ASSERT_EQ(image_info.HasSessions, true) << "Image should not have sessions";
    ASSERT_EQ(image_info.Sectors, total_sectors) << "Unexpected number of sectors";
    ASSERT_EQ(image_info.SectorSize, 2352) << "Unexpected sector size";
    ASSERT_STREQ(image_info.Version, "2.0") << "Unexpected image version";
    ASSERT_STREQ(image_info.Application, "gtest") << "Unexpected application name";
    ASSERT_STREQ(image_info.ApplicationVersion, "0.0") << "Unexpected application version";
    ASSERT_EQ(image_info.MediaType, 11) << "Unexpected media type";
    ASSERT_EQ(image_info.MetadataMediaType, 0) << "Unexpected metadata media type";

    ctx          = aaruf_crc64_init();
    uint64_t crc = 0;

    for(size_t i = 0; i < total_sectors; i++)
    {
        uint8_t  sector_buffer[2352];
        uint32_t length        = sizeof(sector_buffer);
        uint8_t  sector_status = 0;

        const int32_t read_result = aaruf_read_sector_long(context, i, false, sector_buffer, &length, &sector_status);
        EXPECT_EQ(read_result, AARUF_STATUS_OK) << "Failed to read sector " << i;
        EXPECT_EQ(length, 2352U) << "Unexpected length for sector " << i;
        aaruf_crc64_update(ctx, sector_buffer, 2352);
    }

    aaruf_crc64_final(ctx, &crc);
    aaruf_crc64_free(ctx);

    ASSERT_EQ(crc, generated_crc) << "Unexpected CRC64 for image data";

    // Read back and verify subchannel data
    crc64_ctx *subchannel_read_ctx = aaruf_crc64_init();
    uint64_t   read_subchannel_crc = 0;

    for(size_t i = 0; i < total_sectors; i++)
    {
        uint8_t  subchannel_buffer[96];
        uint32_t subchannel_length = sizeof(subchannel_buffer);

        const int32_t subchannel_read_result =
            aaruf_read_sector_tag(context, i, false, subchannel_buffer, &subchannel_length, kSectorTagCdSubchannel);
        EXPECT_EQ(subchannel_read_result, AARUF_STATUS_OK) << "Failed to read subchannel for sector " << i;
        EXPECT_EQ(subchannel_length, 96U) << "Unexpected subchannel length for sector " << i;
        aaruf_crc64_update(subchannel_read_ctx, subchannel_buffer, 96);
    }

    aaruf_crc64_final(subchannel_read_ctx, &read_subchannel_crc);
    aaruf_crc64_free(subchannel_read_ctx);

    ASSERT_EQ(read_subchannel_crc, generated_subchannel_crc) << "Unexpected CRC64 for subchannel data";

    // Close the image
    close_result = aaruf_close(context);
    EXPECT_EQ(close_result, AARUF_STATUS_OK) << "Failed to close image";
}
TEST_F(CreateImageFixture, create_image_zstd_compresed_deduplicated)
{
    char path[PATH_MAX];
    char filename[PATH_MAX];

    aaru_test_data_dir(path, PATH_MAX);
    snprintf(filename, PATH_MAX, "%s/data/random", path);

    FILE *f = fopen(filename, "rb");
    ASSERT_NE(f, nullptr) << "Failed to open random data file";

    uint8_t *buffer = static_cast<uint8_t *>(malloc(1048576));
    fread(buffer, 1, 1048576, f);
    fclose(f);

    constexpr size_t total_sectors = 128 * 1024 * 1024 / 512;

    void *context =
        aaruf_create("test_zstd.aif", 1, 512, total_sectors, 0, 0,
                     "deduplicate=true;compress=true;zstd=true;zstd_level=19",
                     reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);

    ASSERT_NE(context, nullptr) << "Failed to create test_zstd.aif";

    crc64_ctx *ctx           = aaruf_crc64_init();
    uint64_t   generated_crc = 0;

    for(size_t sector = 0; sector < total_sectors; ++sector)
    {
        const size_t  buffer_offset = sector * 512 % 1048576;
        const int32_t write_result =
            aaruf_write_sector(context, sector, false, buffer + buffer_offset, SectorStatusDumped, 512);
        ASSERT_EQ(write_result, AARUF_STATUS_OK) << "Failed to write sector " << sector;
        aaruf_crc64_update(ctx, buffer + buffer_offset, 512);
    }

    aaruf_crc64_final(ctx, &generated_crc);
    aaruf_crc64_free(ctx);

    int32_t close_result = aaruf_close(context);
    ASSERT_EQ(close_result, AARUF_STATUS_OK) << "Failed to close image";
    free(buffer);

    context = aaruf_open("test_zstd.aif", false, NULL);
    ASSERT_NE(context, nullptr) << "Failed to open test_zstd.aif";

    ImageInfo     image_info;
    const int32_t result = aaruf_get_image_info(context, &image_info);
    ASSERT_EQ(result, AARUF_STATUS_OK) << "Failed to get image info";
    ASSERT_EQ(image_info.Sectors, total_sectors) << "Unexpected number of sectors";
    ASSERT_EQ(image_info.SectorSize, 512) << "Unexpected sector size";

    ctx          = aaruf_crc64_init();
    uint64_t crc = 0;

    for(int i = 0; i < total_sectors; i++)
    {
        uint8_t  sector_buffer[512];
        uint32_t length        = sizeof(sector_buffer);
        uint8_t  sector_status = 0;

        const int32_t read_result = aaruf_read_sector(context, i, false, sector_buffer, &length, &sector_status);
        EXPECT_EQ(read_result, AARUF_STATUS_OK) << "Failed to read sector " << i;
        EXPECT_EQ(length, 512U) << "Unexpected length for sector " << i;
        aaruf_crc64_update(ctx, sector_buffer, 512);
    }

    aaruf_crc64_final(ctx, &crc);
    aaruf_crc64_free(ctx);
    ASSERT_EQ(crc, generated_crc) << "Unexpected CRC64 for image data";

    close_result = aaruf_close(context);
    EXPECT_EQ(close_result, AARUF_STATUS_OK) << "Failed to close image";
}

TEST_F(CreateImageFixture, create_image_zstd_negative_sectors)
{
    char path[PATH_MAX];
    char filename[PATH_MAX];

    aaru_test_data_dir(path, PATH_MAX);
    snprintf(filename, PATH_MAX, "%s/data/random", path);

    FILE *f = fopen(filename, "rb");
    ASSERT_NE(f, nullptr) << "Failed to open random data file";

    uint8_t *buffer = static_cast<uint8_t *>(malloc(1048576));
    fread(buffer, 1, 1048576, f);
    fclose(f);

    constexpr size_t total_sectors = 128 * 1024 * 1024 / 512;

    void *context =
        aaruf_create("test_zstd.aif", 1, 512, total_sectors, 300, 0,
                     "deduplicate=true;compress=true;zstd=true;zstd_level=19",
                     reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);

    ASSERT_NE(context, nullptr) << "Failed to create test_zstd.aif";

    crc64_ctx *ctx           = aaruf_crc64_init();
    uint64_t   generated_crc = 0;

    for(size_t sector = 1; sector <= 150; ++sector)
    {
        const size_t  buffer_offset = sector * 512 % 1048576;
        const int32_t write_result =
            aaruf_write_sector(context, sector, true, buffer + buffer_offset, SectorStatusDumped, 512);
        ASSERT_EQ(write_result, AARUF_STATUS_OK) << "Failed to write negative sector " << sector;
        aaruf_crc64_update(ctx, buffer + buffer_offset, 512);
    }

    for(size_t sector = 0; sector < total_sectors; ++sector)
    {
        const size_t  buffer_offset = sector * 512 % 1048576;
        const int32_t write_result =
            aaruf_write_sector(context, sector, false, buffer + buffer_offset, SectorStatusDumped, 512);
        ASSERT_EQ(write_result, AARUF_STATUS_OK) << "Failed to write sector " << sector;
        aaruf_crc64_update(ctx, buffer + buffer_offset, 512);
    }

    aaruf_crc64_final(ctx, &generated_crc);
    aaruf_crc64_free(ctx);

    int32_t close_result = aaruf_close(context);
    ASSERT_EQ(close_result, AARUF_STATUS_OK) << "Failed to close image";
    free(buffer);

    context = aaruf_open("test_zstd.aif", false, NULL);
    ASSERT_NE(context, nullptr) << "Failed to open test_zstd.aif";

    ImageInfo     image_info;
    const int32_t result = aaruf_get_image_info(context, &image_info);
    ASSERT_EQ(result, AARUF_STATUS_OK) << "Failed to get image info";
    ASSERT_EQ(image_info.Sectors, total_sectors) << "Unexpected number of sectors";

    ctx          = aaruf_crc64_init();
    uint64_t crc = 0;

    for(int i = 1; i <= 150; i++)
    {
        uint8_t  sector_buffer[512];
        uint32_t length        = sizeof(sector_buffer);
        uint8_t  sector_status = 0;

        const int32_t read_result = aaruf_read_sector(context, i, true, sector_buffer, &length, &sector_status);
        EXPECT_EQ(read_result, AARUF_STATUS_OK) << "Failed to read negative sector " << i;
        EXPECT_EQ(length, 512U) << "Unexpected length for negative sector " << i;
        aaruf_crc64_update(ctx, sector_buffer, 512);
    }

    for(int i = 0; i < total_sectors; i++)
    {
        uint8_t  sector_buffer[512];
        uint32_t length        = sizeof(sector_buffer);
        uint8_t  sector_status = 0;

        const int32_t read_result = aaruf_read_sector(context, i, false, sector_buffer, &length, &sector_status);
        EXPECT_EQ(read_result, AARUF_STATUS_OK) << "Failed to read sector " << i;
        EXPECT_EQ(length, 512U) << "Unexpected length for sector " << i;
        aaruf_crc64_update(ctx, sector_buffer, 512);
    }

    aaruf_crc64_final(ctx, &crc);
    aaruf_crc64_free(ctx);
    ASSERT_EQ(crc, generated_crc) << "Unexpected CRC64 for image data";

    close_result = aaruf_close(context);
    EXPECT_EQ(close_result, AARUF_STATUS_OK) << "Failed to close image";
}

TEST_F(CreateImageFixture, create_subchannel_zstd_compressed_image)
{
    char path[PATH_MAX];
    char filename[PATH_MAX];

    aaru_test_data_dir(path, PATH_MAX);
    snprintf(filename, PATH_MAX, "%s/data/audio.bin", path);

    FILE *f = fopen(filename, "rb");
    ASSERT_NE(f, nullptr) << "Failed to open audio.bin data file";

    fseek(f, 0, SEEK_END);
    const long audio_size = ftell(f);
    fseek(f, 0, SEEK_SET);

    uint8_t *buffer = static_cast<uint8_t *>(malloc(audio_size));
    ASSERT_NE(buffer, nullptr) << "Failed to allocate memory for audio data";

    size_t bytes_read = fread(buffer, 1, audio_size, f);
    fclose(f);
    ASSERT_EQ(bytes_read, static_cast<size_t>(audio_size)) << "Failed to read complete audio data";

    const size_t total_size = audio_size * 3;

    void *context =
        aaruf_create("test_audio_zstd.aif", 11, 2352, total_size / 2352, 0, 0,
                     "compress=true;zstd=true;zstd_level=19",
                     reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);

    ASSERT_NE(context, nullptr) << "Failed to create test_audio_zstd.aif";

    TrackEntry track;
    memset(&track, 0, sizeof(TrackEntry));
    track.sequence = 1;
    track.type     = kTrackTypeAudio;
    track.start    = 0;
    track.end      = (audio_size * 3 / 2352) - 1;
    track.pregap   = 0;
    track.session  = 1;
    memset(track.isrc, 0, 13);
    track.flags = 0;

    int32_t track_result = aaruf_set_tracks(context, &track, 1);
    ASSERT_EQ(track_result, AARUF_STATUS_OK) << "Failed to set tracks";

    crc64_ctx *ctx           = aaruf_crc64_init();
    uint64_t   generated_crc = 0;

    size_t total_sectors = total_size / 2352;

    for(size_t sector = 0; sector < total_sectors; ++sector)
    {
        const size_t  buffer_offset = (sector * 2352) % audio_size;
        const int32_t write_result =
            aaruf_write_sector_long(context, sector, false, buffer + buffer_offset, SectorStatusDumped, 2352);
        ASSERT_EQ(write_result, AARUF_STATUS_OK) << "Failed to write sector " << sector;
        aaruf_crc64_update(ctx, buffer + buffer_offset, 2352);
    }

    aaruf_crc64_final(ctx, &generated_crc);
    aaruf_crc64_free(ctx);

    crc64_ctx *subchannel_ctx           = aaruf_crc64_init();
    uint64_t   generated_subchannel_crc = 0;
    uint8_t    subchannel_data[96];

    for(size_t sector = 0; sector < total_sectors; ++sector)
    {
        for(size_t i = 0; i < 96; ++i) { subchannel_data[i] = static_cast<uint8_t>((sector * 96 + i) & 0xFF); }

        const int32_t subchannel_result =
            aaruf_write_sector_tag(context, sector, false, subchannel_data, 96, kSectorTagCdSubchannel);
        ASSERT_EQ(subchannel_result, AARUF_STATUS_OK) << "Failed to write subchannel for sector " << sector;
        aaruf_crc64_update(subchannel_ctx, subchannel_data, 96);
    }

    aaruf_crc64_final(subchannel_ctx, &generated_subchannel_crc);
    aaruf_crc64_free(subchannel_ctx);

    int32_t close_result = aaruf_close(context);
    ASSERT_EQ(close_result, AARUF_STATUS_OK) << "Failed to close image";
    free(buffer);

    context = aaruf_open("test_audio_zstd.aif", false, NULL);
    ASSERT_NE(context, nullptr) << "Failed to open test_audio_zstd.aif";

    ImageInfo     image_info;
    const int32_t result = aaruf_get_image_info(context, &image_info);
    ASSERT_EQ(result, AARUF_STATUS_OK) << "Failed to get image info";
    ASSERT_EQ(image_info.Sectors, total_sectors) << "Unexpected number of sectors";
    ASSERT_EQ(image_info.SectorSize, 2352) << "Unexpected sector size";

    ctx          = aaruf_crc64_init();
    uint64_t crc = 0;

    for(size_t i = 0; i < total_sectors; i++)
    {
        uint8_t  sector_buffer[2352];
        uint32_t length        = sizeof(sector_buffer);
        uint8_t  sector_status = 0;

        const int32_t read_result = aaruf_read_sector_long(context, i, false, sector_buffer, &length, &sector_status);
        EXPECT_EQ(read_result, AARUF_STATUS_OK) << "Failed to read sector " << i;
        EXPECT_EQ(length, 2352U) << "Unexpected length for sector " << i;
        aaruf_crc64_update(ctx, sector_buffer, 2352);
    }

    aaruf_crc64_final(ctx, &crc);
    aaruf_crc64_free(ctx);
    ASSERT_EQ(crc, generated_crc) << "Unexpected CRC64 for image data";

    crc64_ctx *subchannel_read_ctx = aaruf_crc64_init();
    uint64_t   read_subchannel_crc = 0;

    for(size_t i = 0; i < total_sectors; i++)
    {
        uint8_t  subchannel_buffer[96];
        uint32_t subchannel_length = sizeof(subchannel_buffer);

        const int32_t subchannel_read_result =
            aaruf_read_sector_tag(context, i, false, subchannel_buffer, &subchannel_length, kSectorTagCdSubchannel);
        EXPECT_EQ(subchannel_read_result, AARUF_STATUS_OK) << "Failed to read subchannel for sector " << i;
        EXPECT_EQ(subchannel_length, 96U) << "Unexpected subchannel length for sector " << i;
        aaruf_crc64_update(subchannel_read_ctx, subchannel_buffer, 96);
    }

    aaruf_crc64_final(subchannel_read_ctx, &read_subchannel_crc);
    aaruf_crc64_free(subchannel_read_ctx);
    ASSERT_EQ(read_subchannel_crc, generated_subchannel_crc) << "Unexpected CRC64 for subchannel data";

    close_result = aaruf_close(context);
    EXPECT_EQ(close_result, AARUF_STATUS_OK) << "Failed to close image";
}

TEST_F(CreateImageFixture, create_image_zstd_flag_uncompressed_no_feature_bit)
{
    char path[PATH_MAX];
    char filename[PATH_MAX];

    aaru_test_data_dir(path, PATH_MAX);
    snprintf(filename, PATH_MAX, "%s/data/random", path);

    FILE *f = fopen(filename, "rb");
    ASSERT_NE(f, nullptr) << "Failed to open random data file";

    uint8_t *buffer = static_cast<uint8_t *>(malloc(1048576));
    fread(buffer, 1, 1048576, f);
    fclose(f);

    constexpr size_t total_sectors = 128 * 1024 * 1024 / 512;

    // zstd=true but compress=false: no zstd blocks should be emitted,
    // featureIncompatible must NOT contain the zstd bit.
    void *context =
        aaruf_create("test_zstd_nocompress.aif", 1, 512, total_sectors, 0, 0,
                     "deduplicate=true;compress=false;zstd=true",
                     reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);

    ASSERT_NE(context, nullptr) << "Failed to create test_zstd_nocompress.aif";

    for(size_t sector = 0; sector < total_sectors; ++sector)
    {
        const size_t  buffer_offset = sector * 512 % 1048576;
        const int32_t write_result =
            aaruf_write_sector(context, sector, false, buffer + buffer_offset, SectorStatusDumped, 512);
        ASSERT_EQ(write_result, AARUF_STATUS_OK) << "Failed to write sector " << sector;
    }

    int32_t close_result = aaruf_close(context);
    ASSERT_EQ(close_result, AARUF_STATUS_OK) << "Failed to close image";
    free(buffer);

    // The image must open without being rejected for featureIncompatible.
    // If has_zstd_blocks is incorrectly set, the header would carry the zstd
    // incompatible bit and a reader without zstd support would reject it.
    context = aaruf_open("test_zstd_nocompress.aif", false, NULL);
    ASSERT_NE(context, nullptr) << "Failed to open test_zstd_nocompress.aif";

    ImageInfo     image_info;
    const int32_t result = aaruf_get_image_info(context, &image_info);
    ASSERT_EQ(result, AARUF_STATUS_OK) << "Failed to get image info";
    ASSERT_EQ(image_info.Sectors, total_sectors) << "Unexpected number of sectors";

    close_result = aaruf_close(context);
    EXPECT_EQ(close_result, AARUF_STATUS_OK) << "Failed to close image";
}

TEST_F(CreateImageFixture, create_image_utf8_filename)
{
    // "test_ñ_日本.aif" as UTF-8, the encoding Aaru marshals paths with
    const char filename[] = "test_\xc3\xb1_\xe6\x97\xa5\xe6\x9c\xac.aif";

    uint8_t sector[512];
    for(size_t i = 0; i < sizeof(sector); i++) sector[i] = static_cast<uint8_t>(i);

    void *context = aaruf_create(filename, 1, 512, 16, 0, 0, NULL, reinterpret_cast<const uint8_t *>("gtest"), 5,
                                 0, 0, false);
    ASSERT_NE(context, nullptr) << "Failed to create image with UTF-8 filename";

    ASSERT_EQ(aaruf_write_sector(context, 0, false, sector, SectorStatusDumped, sizeof(sector)), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(context), AARUF_STATUS_OK) << "Failed to close image";

    // The file must exist under the real Unicode name, not a code page mangled one
#ifdef _WIN32
    FILE *f = _wfopen(L"test_\u00f1_\u65e5\u672c.aif", L"rb");
#else
    FILE *f = fopen(filename, "rb");
#endif
    ASSERT_NE(f, nullptr) << "Image was not created with the expected filename";
    fclose(f);

    EXPECT_EQ(aaruf_identify(filename), 100);

    context = aaruf_open(filename, false, NULL);
    ASSERT_NE(context, nullptr) << "Failed to open image with UTF-8 filename";

    uint8_t  read_buffer[512];
    uint32_t length        = sizeof(read_buffer);
    uint8_t  sector_status = 0;

    EXPECT_EQ(aaruf_read_sector(context, 0, false, read_buffer, &length, &sector_status), AARUF_STATUS_OK);
    EXPECT_EQ(length, 512U);
    EXPECT_EQ(memcmp(read_buffer, sector, sizeof(sector)), 0) << "Sector data mismatch";

    EXPECT_EQ(aaruf_close(context), AARUF_STATUS_OK) << "Failed to close image";

#ifdef _WIN32
    _wremove(L"test_ñ_日本.aif");
#else
    remove(filename);
#endif
}

/// Writing negative sectors, which are not part of the image checksums, must not count as rewinding and drop them.
TEST(CreateImageChecksums, NegativeSectorsKeepChecksums)
{
    const char        *kFilename = "test_negative_checksums.aif";
    constexpr uint64_t kSectors  = 32;
    void *ctx = aaruf_create(kFilename, 1, 512, kSectors, 4, 0, "deduplicate=false;compress=false;md5=true",
                             reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);
    ASSERT_NE(ctx, nullptr);

    uint8_t sector[512];
    md5_ctx md5;
    aaruf_md5_init(&md5);

    for(uint64_t i = 4; i >= 1; i--)
    {
        memset(sector, static_cast<int>(0xF0 + i), sizeof(sector));
        ASSERT_EQ(aaruf_write_sector(ctx, i, true, sector, SectorStatusDumped, sizeof(sector)), AARUF_STATUS_OK);
    }

    for(uint64_t i = 0; i < kSectors; i++)
    {
        memset(sector, static_cast<int>(i), sizeof(sector));
        aaruf_md5_update(&md5, sector, sizeof(sector));
        ASSERT_EQ(aaruf_write_sector(ctx, i, false, sector, SectorStatusDumped, sizeof(sector)), AARUF_STATUS_OK);
    }

    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    unsigned char expected[16];
    aaruf_md5_final(&md5, expected);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    const auto *actx = static_cast<aaruformat_context *>(ctx);
    ASSERT_TRUE(actx->checksums.hasMd5);
    EXPECT_EQ(memcmp(actx->checksums.md5, expected, sizeof(expected)), 0);
    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// Overflow sectors are not part of the image checksums: the first one must not be hashed after the last user sector.
TEST(CreateImageChecksums, OverflowSectorsAreNotChecksummed)
{
    const char        *kFilename = "test_overflow_checksums.aif";
    constexpr uint64_t kSectors  = 32;
    constexpr uint64_t kOverflow = 3;
    void *ctx = aaruf_create(kFilename, 1, 512, kSectors, 0, kOverflow, "deduplicate=false;compress=false;md5=true",
                             reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);
    ASSERT_NE(ctx, nullptr);

    uint8_t sector[512];
    md5_ctx md5;
    aaruf_md5_init(&md5);

    for(uint64_t i = 0; i < kSectors + kOverflow; i++)
    {
        memset(sector, static_cast<int>(i + 1), sizeof(sector));
        if(i < kSectors) aaruf_md5_update(&md5, sector, sizeof(sector));
        ASSERT_EQ(aaruf_write_sector(ctx, i, false, sector, SectorStatusDumped, sizeof(sector)), AARUF_STATUS_OK);
    }

    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    unsigned char expected[16];
    aaruf_md5_final(&md5, expected);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    const auto *actx = static_cast<aaruformat_context *>(ctx);
    ASSERT_TRUE(actx->checksums.hasMd5);
    EXPECT_EQ(memcmp(actx->checksums.md5, expected, sizeof(expected)), 0);
    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// Long CD sectors written in order must keep the image checksums, calculated over the long user sectors only.
TEST(CreateImageChecksums, LongCdSectorsKeepChecksums)
{
    const char        *kFilename = "test_long_cd_checksums.aif";
    constexpr uint64_t kSectors  = 16;
    constexpr uint64_t kOverflow = 2;
    void *ctx = aaruf_create(kFilename, 11 /* CDDA */, 2352, kSectors, 0, kOverflow,
                             "deduplicate=false;compress=false;md5=true;sha1=true",
                             reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);
    ASSERT_NE(ctx, nullptr);

    TrackEntry track{};
    track.sequence = 1;
    track.type     = kTrackTypeAudio;
    track.start    = 0;
    track.end      = static_cast<int64_t>(kSectors) - 1;
    track.session  = 1;
    ASSERT_EQ(aaruf_set_tracks(ctx, &track, 1), AARUF_STATUS_OK);

    uint8_t sector[2352];
    md5_ctx md5;
    aaruf_md5_init(&md5);

    for(uint64_t i = 0; i < kSectors + kOverflow; i++)
    {
        for(size_t b = 0; b < sizeof(sector); b++) sector[b] = static_cast<uint8_t>(b * 7 + i * 13 + 1);
        if(i < kSectors) aaruf_md5_update(&md5, sector, sizeof(sector));
        ASSERT_EQ(aaruf_write_sector_long(ctx, i, false, sector, SectorStatusDumped, sizeof(sector)), AARUF_STATUS_OK);
    }

    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    unsigned char expected[16];
    aaruf_md5_final(&md5, expected);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    const auto *actx = static_cast<aaruformat_context *>(ctx);
    ASSERT_TRUE(actx->checksums.hasMd5);
    EXPECT_TRUE(actx->checksums.hasSha1);
    EXPECT_EQ(memcmp(actx->checksums.md5, expected, sizeof(expected)), 0);
    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// A BLAKE3 checksum stored in an image is there when the image is opened again.
TEST(CreateImageChecksums, Blake3IsReadBack)
{
    const char        *kFilename = "test_blake3_checksum.aif";
    constexpr uint64_t kSectors  = 16;
    void *ctx = aaruf_create(kFilename, 1, 512, kSectors, 0, 0, "deduplicate=false;compress=false;blake3=true",
                             reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);
    ASSERT_NE(ctx, nullptr);

    uint8_t sector[512];
    for(uint64_t i = 0; i < kSectors; i++)
    {
        memset(sector, static_cast<int>(i + 1), sizeof(sector));
        ASSERT_EQ(aaruf_write_sector(ctx, i, false, sector, SectorStatusDumped, sizeof(sector)), AARUF_STATUS_OK);
    }

    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    const auto *actx = static_cast<aaruformat_context *>(ctx);
    ASSERT_TRUE(actx->checksums.hasBlake3);

    const uint8_t zeroes[sizeof(actx->checksums.blake3)] = {0};
    EXPECT_NE(memcmp(actx->checksums.blake3, zeroes, sizeof(zeroes)), 0);
    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    // The same sectors give the same checksum
    uint8_t first[sizeof(zeroes)];
    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    memcpy(first, static_cast<aaruformat_context *>(ctx)->checksums.blake3, sizeof(first));
    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_create(kFilename, 1, 512, kSectors, 0, 0, "deduplicate=true;compress=true;blake3=true",
                       reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);
    ASSERT_NE(ctx, nullptr);
    for(uint64_t i = 0; i < kSectors; i++)
    {
        memset(sector, static_cast<int>(i + 1), sizeof(sector));
        ASSERT_EQ(aaruf_write_sector(ctx, i, false, sector, SectorStatusDumped, sizeof(sector)), AARUF_STATUS_OK);
    }
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    ASSERT_TRUE(static_cast<aaruformat_context *>(ctx)->checksums.hasBlake3);
    EXPECT_EQ(memcmp(static_cast<aaruformat_context *>(ctx)->checksums.blake3, first, sizeof(first)), 0);
    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// Asking for the size of the JSON metadata with no buffer gives the size, whatever length is passed.
TEST(CreateImageMetadata, JsonSizeQueryWithoutBuffer)
{
    const char *kFilename = "test_json_size.aif";
    void       *ctx       = aaruf_create(kFilename, 1, 512, 4, 0, 0, "deduplicate=false;compress=false",
                                         reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);
    ASSERT_NE(ctx, nullptr);

    uint8_t json[] = "{\"a\":1}";
    ASSERT_EQ(aaruf_set_aaru_json_metadata(ctx, json, sizeof(json) - 1), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);

    size_t length = 1024;
    EXPECT_EQ(aaruf_get_aaru_json_metadata(ctx, nullptr, &length), AARUF_ERROR_BUFFER_TOO_SMALL);
    EXPECT_EQ(length, sizeof(json) - 1);

    uint8_t buffer[64];
    length = sizeof(buffer);
    ASSERT_EQ(aaruf_get_aaru_json_metadata(ctx, buffer, &length), AARUF_STATUS_OK);
    ASSERT_EQ(length, sizeof(json) - 1);
    EXPECT_EQ(memcmp(buffer, json, length), 0);

    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// A sector with no data cannot be stored: writing one is refused.
TEST(CreateImageSectors, ZeroLengthSectorIsRefused)
{
    const char *kFilename = "test_zero_length.aif";
    void       *ctx       = aaruf_create(kFilename, 1, 512, 4, 0, 0, "deduplicate=false;compress=false",
                                         reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);
    ASSERT_NE(ctx, nullptr);

    uint8_t sector[512] = {0};
    EXPECT_EQ(aaruf_write_sector(ctx, 0, false, sector, SectorStatusDumped, 0), AARUF_ERROR_INVALID_SECTOR_LENGTH);
    EXPECT_EQ(aaruf_write_sector(ctx, 0, false, sector, SectorStatusDumped, sizeof(sector)), AARUF_STATUS_OK);
    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// The number of blocks of a tape is an estimate when the image is created: more can be written.
TEST(CreateImageTape, BlocksBeyondTheEstimateAreWritten)
{
    const char        *kFilename = "test_tape_beyond_estimate.aif";
    constexpr uint64_t kEstimate = 4;
    constexpr uint64_t kBlocks   = 12;
    void *ctx = aaruf_create(kFilename, 6 /* UnknownTape */, 512, kEstimate, 0, 0, "deduplicate=false;compress=false",
                             reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, true);
    ASSERT_NE(ctx, nullptr);

    uint8_t block[512];
    uint8_t read_back[512];

    for(uint64_t i = 0; i < kBlocks; i++)
    {
        memset(block, static_cast<int>(i + 1), sizeof(block));
        ASSERT_EQ(aaruf_write_sector(ctx, i, false, block, SectorStatusDumped, sizeof(block)), AARUF_STATUS_OK) << i;
    }

    // Also readable while the image is being written
    uint32_t length = sizeof(read_back);
    uint8_t  status = 0;
    ASSERT_EQ(aaruf_read_sector(ctx, kBlocks - 1, false, read_back, &length, &status), AARUF_STATUS_OK);
    EXPECT_EQ(read_back[0], kBlocks);

    uint64_t sectors = 0;
    ASSERT_EQ(aaruf_get_user_sectors(ctx, &sectors), AARUF_STATUS_OK);
    EXPECT_EQ(sectors, kBlocks);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    ASSERT_EQ(aaruf_get_user_sectors(ctx, &sectors), AARUF_STATUS_OK);
    EXPECT_EQ(sectors, kBlocks);

    for(uint64_t i = 0; i < kBlocks; i++)
    {
        length = sizeof(read_back);
        ASSERT_EQ(aaruf_read_sector(ctx, i, false, read_back, &length, &status), AARUF_STATUS_OK) << i;
        memset(block, static_cast<int>(i + 1), sizeof(block));
        EXPECT_EQ(memcmp(read_back, block, sizeof(block)), 0) << i;
    }

    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// The checksums of an image of long sectors cover the long sectors: a user sector written without its long form
/// leaves the image without checksums, not with checksums that miss it.
TEST(CreateImageChecksums, ShortSectorAmongLongOnesDropsChecksums)
{
    const char        *kFilename = "test_long_short_checksums.aif";
    constexpr uint64_t kSectors  = 8;
    void *ctx = aaruf_create(kFilename, 11 /* CDDA */, 2352, kSectors, 0, 0, "deduplicate=false;compress=false;md5=true",
                             reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);
    ASSERT_NE(ctx, nullptr);

    TrackEntry track{};
    track.sequence = 1;
    track.type     = kTrackTypeAudio;
    track.start    = 0;
    track.end      = static_cast<int64_t>(kSectors) - 1;
    track.session  = 1;
    ASSERT_EQ(aaruf_set_tracks(ctx, &track, 1), AARUF_STATUS_OK);

    uint8_t sector[2352];
    for(uint64_t i = 0; i < kSectors - 1; i++)
    {
        memset(sector, static_cast<int>(i + 1), sizeof(sector));
        ASSERT_EQ(aaruf_write_sector_long(ctx, i, false, sector, SectorStatusDumped, sizeof(sector)), AARUF_STATUS_OK);
    }

    memset(sector, 0x7F, sizeof(sector));
    ASSERT_EQ(aaruf_write_sector(ctx, kSectors - 1, false, sector, SectorStatusDumped, sizeof(sector)), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    EXPECT_FALSE(static_cast<aaruformat_context *>(ctx)->checksums.hasMd5);
    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// Very small blocks do not compress: LZMA makes them bigger, which must not write past the buffer given to it.
TEST(CreateImageSectors, TinyBlocksWithLzma)
{
    const char *kFilename = "test_tiny_lzma.aif";
    void       *ctx       = aaruf_create(kFilename, 60 /* BD-ROM */, 2048, 1, 0, 0, "deduplicate=false;compress=true",
                                         reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);
    ASSERT_NE(ctx, nullptr);

    uint8_t sector[2052];
    for(size_t i = 0; i < sizeof(sector); i++) sector[i] = static_cast<uint8_t>(i * 151 + 3);
    ASSERT_EQ(aaruf_write_sector_long(ctx, 0, false, sector, SectorStatusDumped, sizeof(sector)), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);

    uint8_t  read_back[2052];
    uint32_t length = sizeof(read_back);
    uint8_t  status = 0;
    ASSERT_EQ(aaruf_read_sector_long(ctx, 0, false, read_back, &length, &status), AARUF_STATUS_OK);
    ASSERT_EQ(length, sizeof(sector));
    EXPECT_EQ(memcmp(read_back, sector, sizeof(sector)), 0);
    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// The header of a secondary DDT table gives the number of blocks of the media, as the primary one does.
TEST(CreateImageDdt, SecondaryTableHeaderHasMediaBlocks)
{
    const char        *kFilename = "test_secondary_ddt_header.aif";
    constexpr uint64_t kSectors  = 100;
    void *ctx = aaruf_create(kFilename, 1, 512, kSectors, 3, 5, "deduplicate=false;compress=false;table_shift=4",
                             reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);
    ASSERT_NE(ctx, nullptr);

    uint8_t sector[512];
    for(uint64_t i = 0; i < kSectors; i++)
    {
        memset(sector, static_cast<int>(i + 1), sizeof(sector));
        ASSERT_EQ(aaruf_write_sector(ctx, i, false, sector, SectorStatusDumped, sizeof(sector)), AARUF_STATUS_OK);
    }

    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);

    const auto           *actx = static_cast<aaruformat_context *>(ctx);
    std::vector<uint64_t> offsets;
    for(unsigned i = 0; i < utarray_len(actx->index_entries); i++)
    {
        const auto *entry = static_cast<IndexEntry *>(utarray_eltptr(actx->index_entries, i));
        // Copied first: push_back() takes a reference, and the field of a packed struct is not aligned
        const uint64_t offset = entry->offset;
        if(entry->blockType == DeDuplicationTableSecondary) offsets.push_back(offset);
    }
    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    ASSERT_FALSE(offsets.empty());

    FILE *file = fopen(kFilename, "rb");
    ASSERT_NE(file, nullptr);
    for(const uint64_t offset : offsets)
    {
        DdtHeader2 header{};
        ASSERT_EQ(fseek(file, static_cast<long>(offset), SEEK_SET), 0);
        ASSERT_EQ(fread(&header, sizeof(header), 1, file), 1U);
        const uint64_t blocks = header.blocks;  // Copied, as gtest takes a reference to a packed field
        EXPECT_EQ(blocks, kSectors + 3 + 5);
    }
    fclose(file);
    remove(kFilename);
}

/// The user sector count does not include negative nor overflow sectors, while writing and after reopening.
TEST(CreateImageSectorCount, UserSectorsExcludeNegativeAndOverflow)
{
    const char *kFilename = "test_user_sectors.aif";
    void       *ctx       = aaruf_create(kFilename, 1, 512, 100, 15, 7, "deduplicate=false;compress=false",
                                         reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);
    ASSERT_NE(ctx, nullptr);

    uint64_t sectors = 0;
    ASSERT_EQ(aaruf_get_user_sectors(ctx, &sectors), AARUF_STATUS_OK);
    EXPECT_EQ(sectors, 100U);

    uint8_t sector[512];
    memset(sector, 0x5A, sizeof(sector));
    ASSERT_EQ(aaruf_write_sector(ctx, 0, false, sector, SectorStatusDumped, sizeof(sector)), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    sectors = 0;
    ASSERT_EQ(aaruf_get_user_sectors(ctx, &sectors), AARUF_STATUS_OK);
    EXPECT_EQ(sectors, 100U);
    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/// A tape block with the same data as an earlier one is deduplicated, but keeps its own status.
TEST(CreateImageTape, DeduplicatedBlockKeepsItsStatus)
{
    const char *kFilename = "test_tape_dedup_status.aif";
    void       *ctx       = aaruf_create(kFilename, 6 /* UnknownTape */, 512, 4, 0, 0, "deduplicate=true;compress=false",
                                         reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, true);
    ASSERT_NE(ctx, nullptr);

    uint8_t block[512];
    memset(block, 0xA5, sizeof(block));
    ASSERT_EQ(aaruf_write_sector(ctx, 0, false, block, SectorStatusDumped, sizeof(block)), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_write_sector(ctx, 1, false, block, SectorStatusErrored, sizeof(block)), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_write_sector(ctx, 2, false, block, SectorStatusDumped, sizeof(block)), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);

    const uint8_t expected[] = {SectorStatusDumped, SectorStatusErrored, SectorStatusDumped};
    for(uint64_t i = 0; i < 3; i++)
    {
        uint8_t  read_back[512];
        uint32_t length = sizeof(read_back);
        uint8_t  status = 0xFF;
        ASSERT_EQ(aaruf_read_sector(ctx, i, false, read_back, &length, &status), AARUF_STATUS_OK) << i;
        EXPECT_EQ(status, expected[i]) << "Block " << i;
        EXPECT_EQ(memcmp(read_back, block, sizeof(block)), 0) << "Block " << i;
    }

    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/*
 * Sectors are not limited to 64 KiB. Variable-sized tape blocks larger than that (QIC-150 dumps reach 256 KiB) must
 * read back correctly, both while the image is being written and after reopening it, and the header must record the
 * biggest one as a power-of-two shift.
 */
TEST(CreateImageLargeSectors, VariableBlocksOver64KiBReadBack)
{
    const char        *kFilename     = "test_large_sectors.aif";
    constexpr uint32_t kBlockSizes[] = {512,    167424, 262144, 262144, 262144, 262144,
                                        204800, 262144, 262144, 262144, 131072, 73728};
    constexpr uint64_t kBlocks       = sizeof(kBlockSizes) / sizeof(kBlockSizes[0]);
    constexpr uint32_t kMaxBlockSize = 262144;

    auto fill_block = [](uint8_t *buffer, const uint64_t block, const uint32_t size)
    {
        uint32_t state = static_cast<uint32_t>(block) * 2654435761U + 1;
        for(uint32_t i = 0; i < size; i++)
        {
            state     = state * 1103515245U + 12345U;
            buffer[i] = static_cast<uint8_t>(i % 7 == 0 ? state >> 16 : block);
        }
    };

    for(const char *options : {"deduplicate=false;compress=false", "deduplicate=true;compress=true"})
    {
        SCOPED_TRACE(options);

        void *ctx = aaruf_create(kFilename, 6 /* UnknownTape */, kMaxBlockSize, kBlocks, 0, 0, options,
                                 reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);
        ASSERT_NE(ctx, nullptr) << "Failed to create " << kFilename;

        auto *expected = static_cast<uint8_t *>(malloc(kMaxBlockSize));
        auto *actual   = static_cast<uint8_t *>(malloc(kMaxBlockSize));
        ASSERT_NE(expected, nullptr);
        ASSERT_NE(actual, nullptr);

        for(uint64_t block = 0; block < kBlocks; block++)
        {
            fill_block(expected, block, kBlockSizes[block]);
            ASSERT_EQ(aaruf_write_sector(ctx, block, false, expected, SectorStatusDumped, kBlockSizes[block]),
                      AARUF_STATUS_OK)
                << "Failed to write block " << block;

            // Read the block back while it is still in the data block being written
            uint32_t length = kMaxBlockSize;
            uint8_t  status = 0;
            ASSERT_EQ(aaruf_read_sector(ctx, block, false, actual, &length, &status), AARUF_STATUS_OK)
                << "Failed to read block " << block << " while writing";
            ASSERT_EQ(length, kBlockSizes[block]);
            EXPECT_EQ(memcmp(actual, expected, length), 0) << "Block " << block << " differs while writing";
        }

        ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

        ctx = aaruf_open(kFilename, false, nullptr);
        ASSERT_NE(ctx, nullptr) << "Failed to open " << kFilename;

        const auto *actx = static_cast<aaruformat_context *>(ctx);
        EXPECT_NE(actx->header.featureIncompatible & AARU_FEATURE_INCOMPAT_SECTOR_SIZE_SHIFT, 0U);
        EXPECT_EQ(actx->header.biggestSectorSize, 18U) << "262144 bytes is 1 << 18";

        ImageInfo image_info;
        ASSERT_EQ(aaruf_get_image_info(ctx, &image_info), AARUF_STATUS_OK);
        EXPECT_EQ(image_info.SectorSize, kMaxBlockSize);

        for(uint64_t block = 0; block < kBlocks; block++)
        {
            // Size probe, as callers that do not know the block size do
            uint32_t length = 0;
            uint8_t  status = 0;
            ASSERT_EQ(aaruf_read_sector(ctx, block, false, nullptr, &length, &status), AARUF_ERROR_BUFFER_TOO_SMALL)
                << "Unexpected size probe result for block " << block;
            ASSERT_EQ(length, kBlockSizes[block]);

            fill_block(expected, block, kBlockSizes[block]);
            ASSERT_EQ(aaruf_read_sector(ctx, block, false, actual, &length, &status), AARUF_STATUS_OK)
                << "Failed to read block " << block;
            ASSERT_EQ(length, kBlockSizes[block]);
            EXPECT_EQ(memcmp(actual, expected, length), 0) << "Block " << block << " differs after reopening";
        }

        EXPECT_EQ(aaruf_verify_image(ctx), AARUF_STATUS_OK);
        EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
        free(expected);
        free(actual);
        remove(kFilename);
    }
}

/*
 * The biggest sector size only needs a shift when it does not fit in 16 bits. A size that does is stored as it is,
 * and one that is not a power of two is rounded up.
 */
TEST(CreateImageLargeSectors, HeaderBiggestSectorSizeEncoding)
{
    const char *kFilename = "test_sector_size_encoding.aif";

    struct
    {
        uint32_t size;
        uint16_t header_value;
        bool     shift;
        uint32_t sector_size;
    } constexpr kCases[] = {{65535, 65535, false, 65535},
                            {65536, 16, true, 65536},
                            {200000, 18, true, 262144},
                            {AARUF_MAX_SECTOR_SIZE, 24, true, AARUF_MAX_SECTOR_SIZE}};

    for(const auto &test : kCases)
    {
        SCOPED_TRACE(test.size);

        void *ctx = aaruf_create(kFilename, 6 /* UnknownTape */, test.size, 1, 0, 0,
                                 "deduplicate=false;compress=false", reinterpret_cast<const uint8_t *>("gtest"), 5, 0,
                                 0, false);
        ASSERT_NE(ctx, nullptr);

        auto *data = static_cast<uint8_t *>(calloc(1, test.size));
        ASSERT_NE(data, nullptr);
        data[test.size - 1] = 0xA5;
        ASSERT_EQ(aaruf_write_sector(ctx, 0, false, data, SectorStatusDumped, test.size), AARUF_STATUS_OK);
        ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

        ctx = aaruf_open(kFilename, false, nullptr);
        ASSERT_NE(ctx, nullptr);

        const auto *actx = static_cast<aaruformat_context *>(ctx);
        EXPECT_EQ(actx->header.biggestSectorSize, test.header_value);
        EXPECT_EQ((actx->header.featureIncompatible & AARU_FEATURE_INCOMPAT_SECTOR_SIZE_SHIFT) != 0, test.shift);
        EXPECT_EQ(actx->image_info.SectorSize, test.sector_size);

        uint32_t length = test.size;
        uint8_t  status = 0;
        auto    *read   = static_cast<uint8_t *>(malloc(test.size));
        ASSERT_NE(read, nullptr);
        ASSERT_EQ(aaruf_read_sector(ctx, 0, false, read, &length, &status), AARUF_STATUS_OK);
        EXPECT_EQ(length, test.size);
        EXPECT_EQ(memcmp(read, data, test.size), 0);

        EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
        free(data);
        free(read);
        remove(kFilename);
    }

    void *ctx = aaruf_create(kFilename, 6 /* UnknownTape */, 512, 1, 0, 0, "deduplicate=false;compress=false",
                             reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);
    ASSERT_NE(ctx, nullptr);
    auto *data = static_cast<uint8_t *>(calloc(1, AARUF_MAX_SECTOR_SIZE + 1));
    ASSERT_NE(data, nullptr);
    EXPECT_EQ(aaruf_write_sector(ctx, 0, false, data, SectorStatusDumped, AARUF_MAX_SECTOR_SIZE + 1),
              AARUF_ERROR_INVALID_SECTOR_LENGTH);
    free(data);
    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

/*
 * Blocks of sectors bigger than 64 KiB are capped to AARUF_MAX_LARGE_SECTOR_BLOCK_SIZE bytes, so a run of them spans
 * several data blocks that must all read back.
 */
TEST(CreateImageLargeSectors, RunCrossesBlockCap)
{
    const char        *kFilename   = "test_large_sector_run.aif";
    constexpr uint32_t kSectorSize = 262144;
    constexpr uint64_t kSectors    = AARUF_MAX_LARGE_SECTOR_BLOCK_SIZE / kSectorSize * 2 + 3;

    void *ctx = aaruf_create(kFilename, 6 /* UnknownTape */, kSectorSize, kSectors, 0, 0,
                             "deduplicate=false;compress=false", reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0,
                             false);
    ASSERT_NE(ctx, nullptr);

    auto *data = static_cast<uint8_t *>(malloc(kSectorSize));
    ASSERT_NE(data, nullptr);

    for(uint64_t sector = 0; sector < kSectors; sector++)
    {
        memset(data, static_cast<int>(sector), kSectorSize);
        ASSERT_EQ(aaruf_write_sector(ctx, sector, false, data, SectorStatusDumped, kSectorSize), AARUF_STATUS_OK)
            << "Failed to write sector " << sector;
    }

    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);

    for(uint64_t sector = 0; sector < kSectors; sector++)
    {
        uint32_t length = kSectorSize;
        uint8_t  status = 0;
        ASSERT_EQ(aaruf_read_sector(ctx, sector, false, data, &length, &status), AARUF_STATUS_OK)
            << "Failed to read sector " << sector;
        ASSERT_EQ(length, kSectorSize);
        EXPECT_EQ(data[0], static_cast<uint8_t>(sector));
        EXPECT_EQ(data[kSectorSize - 1], static_cast<uint8_t>(sector));
    }

    EXPECT_EQ(aaruf_verify_image(ctx), AARUF_STATUS_OK);
    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    free(data);
    remove(kFilename);
}

/*
 * Tape images, created as Aaru does (no sector size nor count, is_tape set), keep their DDT in a hash table while
 * written. Variable-sized blocks, over 64 KiB too, must read back both while writing and after reopening, with the
 * tape files and partitions.
 */
TEST(CreateImageTape, VariableBlocksReadBack)
{
    const char        *kFilename     = "test_tape_blocks.aif";
    constexpr uint32_t kBlockSizes[] = {512,    167424, 262144, 262144, 262144, 262144,
                                        204800, 262144, 262144, 262144, 131072, 73728};
    constexpr uint64_t kBlocks       = sizeof(kBlockSizes) / sizeof(kBlockSizes[0]);
    constexpr uint32_t kMaxBlockSize = 262144;

    auto fill_block = [](uint8_t *buffer, const uint64_t block, const uint32_t size)
    {
        uint32_t state = static_cast<uint32_t>(block) * 2654435761U + 1;
        for(uint32_t i = 0; i < size; i++)
        {
            state     = state * 1103515245U + 12345U;
            buffer[i] = static_cast<uint8_t>(i % 7 == 0 ? state >> 16 : block);
        }
    };

    for(const char *options : {"deduplicate=false;compress=false", "deduplicate=true;compress=true"})
    {
        SCOPED_TRACE(options);

        void *ctx = aaruf_create(kFilename, 6 /* UnknownTape */, 0, 0, 0, 0, options,
                                 reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, true);
        ASSERT_NE(ctx, nullptr) << "Failed to create " << kFilename;

        auto *expected = static_cast<uint8_t *>(malloc(kMaxBlockSize));
        auto *actual   = static_cast<uint8_t *>(malloc(kMaxBlockSize));
        ASSERT_NE(expected, nullptr);
        ASSERT_NE(actual, nullptr);

        for(uint64_t block = 0; block < kBlocks; block++)
        {
            fill_block(expected, block, kBlockSizes[block]);
            ASSERT_EQ(aaruf_write_sector(ctx, block, false, expected, SectorStatusDumped, kBlockSizes[block]),
                      AARUF_STATUS_OK)
                << "Failed to write block " << block;
        }

        // Read every block back before closing, from the blocks already written and the one being filled
        for(uint64_t block = 0; block < kBlocks; block++)
        {
            fill_block(expected, block, kBlockSizes[block]);
            uint32_t length = kMaxBlockSize;
            uint8_t  status = 0;
            ASSERT_EQ(aaruf_read_sector(ctx, block, false, actual, &length, &status), AARUF_STATUS_OK)
                << "Failed to read block " << block << " while writing";
            ASSERT_EQ(length, kBlockSizes[block]);
            EXPECT_EQ(memcmp(actual, expected, length), 0) << "Block " << block << " differs while writing";
        }

        ASSERT_EQ(aaruf_set_tape_file(ctx, 0, 0, 0, 0), AARUF_STATUS_OK);
        ASSERT_EQ(aaruf_set_tape_file(ctx, 0, 1, 1, kBlocks - 1), AARUF_STATUS_OK);
        ASSERT_EQ(aaruf_set_tape_partition(ctx, 0, 0, kBlocks - 1), AARUF_STATUS_OK);
        ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

        ctx = aaruf_open(kFilename, false, nullptr);
        ASSERT_NE(ctx, nullptr) << "Failed to open " << kFilename;

        ImageInfo image_info;
        ASSERT_EQ(aaruf_get_image_info(ctx, &image_info), AARUF_STATUS_OK);
        EXPECT_EQ(image_info.Sectors, kBlocks);
        EXPECT_EQ(image_info.SectorSize, kMaxBlockSize);

        uint64_t first = 0, last = 0;
        EXPECT_EQ(aaruf_get_tape_file(ctx, 0, 1, &first, &last), AARUF_STATUS_OK);
        EXPECT_EQ(first, 1U);
        EXPECT_EQ(last, kBlocks - 1);
        EXPECT_EQ(aaruf_get_tape_partition(ctx, 0, &first, &last), AARUF_STATUS_OK);
        EXPECT_EQ(first, 0U);
        EXPECT_EQ(last, kBlocks - 1);

        for(uint64_t block = 0; block < kBlocks; block++)
        {
            fill_block(expected, block, kBlockSizes[block]);
            uint32_t length = kMaxBlockSize;
            uint8_t  status = 0;
            ASSERT_EQ(aaruf_read_sector(ctx, block, false, actual, &length, &status), AARUF_STATUS_OK)
                << "Failed to read block " << block;
            ASSERT_EQ(length, kBlockSizes[block]);
            EXPECT_EQ(memcmp(actual, expected, length), 0) << "Block " << block << " differs after reopening";
        }

        EXPECT_EQ(aaruf_verify_image(ctx), AARUF_STATUS_OK);
        EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
        free(expected);
        free(actual);
        remove(kFilename);
    }
}
