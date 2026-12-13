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
 * @file dumphw_tracks.cpp
 * @brief Tests for the Dump Hardware Tracks block: storing it with the dump hardware, skipping it when it no longer
 *        matches the dump hardware entries, validating it, and keeping it on images without sectors.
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

static_assert(sizeof(DumpHardwareTracksHeader) == 18, "DumpHardwareTracksHeader must be 18 bytes");
static_assert(sizeof(DumpTrackExtent) == 14, "DumpTrackExtent must be 14 bytes");

void Append(std::vector<uint8_t> &buffer, const void *data, const size_t length)
{
    const auto *bytes = static_cast<const uint8_t *>(data);
    buffer.insert(buffer.end(), bytes, bytes + length);
}

/// Builds a serialized Dump Hardware block with @p entries entries, each with a manufacturer, a model and a software
/// name, NUL-terminated as aaruf_set_dumphw() expects them, and no extents.
std::vector<uint8_t> BuildDumpHw(const uint16_t entries)
{
    std::vector<uint8_t> payload;

    for(uint16_t e = 0; e < entries; e++)
    {
        const std::string manufacturer = "Maker" + std::to_string(e);
        const std::string model        = "Drive";
        const std::string software     = "gtest";

        DumpHardwareEntry entry{};
        entry.manufacturerLength = static_cast<uint32_t>(manufacturer.size() + 1);
        entry.modelLength        = static_cast<uint32_t>(model.size() + 1);
        entry.softwareNameLength = static_cast<uint32_t>(software.size() + 1);

        Append(payload, &entry, sizeof(entry));
        Append(payload, manufacturer.c_str(), manufacturer.size() + 1);
        Append(payload, model.c_str(), model.size() + 1);
        Append(payload, software.c_str(), software.size() + 1);
    }

    DumpHardwareHeader header{};
    header.identifier = DumpHardwareBlock;
    header.entries    = entries;
    header.length     = static_cast<uint32_t>(payload.size());
    header.crc64      = aaruf_crc64_data(payload.data(), static_cast<uint32_t>(payload.size()));

    std::vector<uint8_t> block;
    Append(block, &header, sizeof(header));
    block.insert(block.end(), payload.begin(), payload.end());

    return block;
}

/// Builds a serialized Dump Hardware Tracks block, one entry per element of @p entries, with the drive types in
/// @p types (unknown for those it does not have).
std::vector<uint8_t> BuildTracks(const std::vector<std::vector<DumpTrackExtent>> &entries,
                                 const std::vector<uint8_t>                       &types = {})
{
    std::vector<uint8_t> payload;

    for(size_t e = 0; e < entries.size(); e++)
    {
        const auto   &extents = entries[e];
        const uint8_t type    = e < types.size() ? types[e] : FloppyDriveTypeUnknown;
        Append(payload, &type, sizeof(type));

        const auto count = static_cast<uint32_t>(extents.size());
        Append(payload, &count, sizeof(count));
        if(!extents.empty()) Append(payload, extents.data(), extents.size() * sizeof(DumpTrackExtent));
    }

    DumpHardwareTracksHeader header{};
    header.identifier = DumpHardwareTracksBlock;
    header.entries    = static_cast<uint16_t>(entries.size());
    header.length     = static_cast<uint32_t>(payload.size());
    header.crc64      = aaruf_crc64_data(payload.data(), static_cast<uint32_t>(payload.size()));

    std::vector<uint8_t> block;
    Append(block, &header, sizeof(header));
    block.insert(block.end(), payload.begin(), payload.end());

    return block;
}

DumpTrackExtent MakeExtent(uint32_t start_head, uint32_t end_head, uint16_t start_cylinder, uint16_t end_cylinder,
                           uint8_t start_subtrack, uint8_t end_subtrack)
{
    DumpTrackExtent extent{};
    extent.startHead     = start_head;
    extent.endHead       = end_head;
    extent.startCylinder = start_cylinder;
    extent.endCylinder   = end_cylinder;
    extent.startSubtrack = start_subtrack;
    extent.endSubtrack   = end_subtrack;

    return extent;
}

/// Two entries: the first read nothing as tracks, the second read two ranges.
std::vector<uint8_t> TwoEntryTracks()
{
    return BuildTracks({{}, {MakeExtent(0, 1, 0, 39, 0, 0), MakeExtent(0, 0, 40, 79, 0, 3)}},
                       {FloppyDriveTypeUnknown, FloppyDriveTypeThreeAndHalf});
}

/// Creates a Mode 1 CD image with all its sectors written, leaving it open for writing.
void *CreateImage(const char *filename, const bool erasure_coding = false)
{
    void *ctx = aaruf_create(filename, kMediaTypeCdRom, kSectorSizeMode1, kSectors, 0, 0,
                             "deduplicate=false;compress=false", reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0,
                             false);
    if(ctx == nullptr) return nullptr;

    if(erasure_coding && aaruf_set_erasure_coding(ctx, 1 /* RS-Vandermonde */, 4, 2) != AARUF_STATUS_OK)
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

/// Gets the dump hardware tracks block of an image, empty if it has none.
std::vector<uint8_t> GetTracks(void *ctx)
{
    size_t length = 0;

    if(aaruf_get_dumphw_tracks(ctx, nullptr, &length) != AARUF_ERROR_BUFFER_TOO_SMALL) return {};

    std::vector<uint8_t> block(length);

    if(aaruf_get_dumphw_tracks(ctx, block.data(), &length) != AARUF_STATUS_OK) return {};

    return block;
}

/// Gets the dump hardware block of an image, empty if it has none.
std::vector<uint8_t> GetDumpHw(void *ctx)
{
    size_t length = 0;

    if(aaruf_get_dumphw(ctx, nullptr, &length) != AARUF_ERROR_BUFFER_TOO_SMALL) return {};

    std::vector<uint8_t> block(length);

    if(aaruf_get_dumphw(ctx, block.data(), &length) != AARUF_STATUS_OK) return {};

    return block;
}

/// Counts the index entries of an opened image with the given block type, and returns the offset of the last one.
size_t CountIndexEntries(void *context, const uint32_t block_type, uint64_t *offset = nullptr)
{
    const auto *ctx   = static_cast<aaruformat_context *>(context);
    size_t      count = 0;

    for(unsigned int i = 0; i < utarray_len(ctx->index_entries); i++)
    {
        const auto *entry = static_cast<IndexEntry *>(utarray_eltptr(ctx->index_entries, i));

        if(entry->blockType != block_type) continue;

        count++;
        if(offset != nullptr) *offset = entry->offset;
    }

    return count;
}

}  // namespace

TEST(DumpHardwareTracks, RoundTripsWithDumpHardware)
{
    const char                *kFilename = "test_dumphw_tracks_roundtrip.aif";
    const std::vector<uint8_t> dumphw    = BuildDumpHw(2);
    const std::vector<uint8_t> tracks    = TwoEntryTracks();

    void *ctx = CreateImage(kFilename);
    ASSERT_NE(ctx, nullptr);

    size_t length = 1234;
    EXPECT_EQ(aaruf_get_dumphw_tracks(ctx, nullptr, &length), AARUF_ERROR_CANNOT_READ_BLOCK);

    ASSERT_EQ(aaruf_set_dumphw(ctx, const_cast<uint8_t *>(dumphw.data()), dumphw.size()), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_set_dumphw_tracks(ctx, const_cast<uint8_t *>(tracks.data()), tracks.size()), AARUF_STATUS_OK);
    EXPECT_EQ(GetTracks(ctx), tracks) << "The block must be readable while writing";

    // Size query protocol
    length = 0;
    EXPECT_EQ(aaruf_get_dumphw_tracks(ctx, nullptr, &length), AARUF_ERROR_BUFFER_TOO_SMALL);
    EXPECT_EQ(length, tracks.size());
    std::vector<uint8_t> small(tracks.size() - 1);
    length = small.size();
    EXPECT_EQ(aaruf_get_dumphw_tracks(ctx, small.data(), &length), AARUF_ERROR_BUFFER_TOO_SMALL);
    EXPECT_EQ(length, tracks.size());

    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    EXPECT_EQ(GetTracks(ctx), tracks);
    EXPECT_EQ(GetDumpHw(ctx), dumphw) << "The dump hardware block must be unchanged";
    EXPECT_EQ(CountIndexEntries(ctx, DumpHardwareTracksBlock), 1U);
    EXPECT_EQ(aaruf_verify_image(ctx), AARUF_STATUS_OK);
    EXPECT_EQ(aaruf_set_dumphw_tracks(ctx, const_cast<uint8_t *>(tracks.data()), tracks.size()), AARUF_READ_ONLY);
    EXPECT_EQ(aaruf_clear_dumphw_tracks(ctx), AARUF_READ_ONLY);
    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    // Resumed without changes, the block is kept as it was
    ctx = aaruf_open(kFilename, true, "compress=false");
    ASSERT_NE(ctx, nullptr);
    EXPECT_EQ(GetTracks(ctx), tracks);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    EXPECT_EQ(GetTracks(ctx), tracks);
    EXPECT_EQ(CountIndexEntries(ctx, DumpHardwareTracksBlock), 1U);
    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    // Resumed and cleared, the block is removed and the dump hardware kept
    ctx = aaruf_open(kFilename, true, "compress=false");
    ASSERT_NE(ctx, nullptr);
    ASSERT_EQ(aaruf_clear_dumphw_tracks(ctx), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    EXPECT_TRUE(GetTracks(ctx).empty());
    EXPECT_EQ(CountIndexEntries(ctx, DumpHardwareTracksBlock), 0U);
    EXPECT_EQ(GetDumpHw(ctx), dumphw);
    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    remove(kFilename);
}

TEST(DumpHardwareTracks, StaleCountIsSkippedOnClose)
{
    const char                *kFilename = "test_dumphw_tracks_stale.aif";
    const std::vector<uint8_t> dumphw2   = BuildDumpHw(2);
    const std::vector<uint8_t> dumphw3   = BuildDumpHw(3);
    const std::vector<uint8_t> tracks    = TwoEntryTracks();

    // Dump hardware replaced with a different number of entries after setting the tracks
    void *ctx = CreateImage(kFilename);
    ASSERT_NE(ctx, nullptr);
    ASSERT_EQ(aaruf_set_dumphw(ctx, const_cast<uint8_t *>(dumphw2.data()), dumphw2.size()), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_set_dumphw_tracks(ctx, const_cast<uint8_t *>(tracks.data()), tracks.size()), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_set_dumphw(ctx, const_cast<uint8_t *>(dumphw3.data()), dumphw3.size()), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    size_t length = 0;
    EXPECT_EQ(aaruf_get_dumphw_tracks(ctx, nullptr, &length), AARUF_ERROR_CANNOT_READ_BLOCK);
    EXPECT_EQ(CountIndexEntries(ctx, DumpHardwareTracksBlock), 0U);
    EXPECT_EQ(GetDumpHw(ctx), dumphw3);
    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);

    // Tracks without any dump hardware
    ctx = CreateImage(kFilename);
    ASSERT_NE(ctx, nullptr);
    ASSERT_EQ(aaruf_set_dumphw_tracks(ctx, const_cast<uint8_t *>(tracks.data()), tracks.size()), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    EXPECT_TRUE(GetTracks(ctx).empty());
    EXPECT_EQ(CountIndexEntries(ctx, DumpHardwareTracksBlock), 0U);
    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);

    // Matching block written, then the dump hardware replaced on resume with a different number of entries
    ctx = CreateImage(kFilename);
    ASSERT_NE(ctx, nullptr);
    ASSERT_EQ(aaruf_set_dumphw(ctx, const_cast<uint8_t *>(dumphw2.data()), dumphw2.size()), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_set_dumphw_tracks(ctx, const_cast<uint8_t *>(tracks.data()), tracks.size()), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, true, "compress=false");
    ASSERT_NE(ctx, nullptr);
    ASSERT_EQ(aaruf_set_dumphw(ctx, const_cast<uint8_t *>(dumphw3.data()), dumphw3.size()), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    EXPECT_TRUE(GetTracks(ctx).empty());
    EXPECT_EQ(CountIndexEntries(ctx, DumpHardwareTracksBlock), 0U);
    EXPECT_EQ(GetDumpHw(ctx), dumphw3);
    EXPECT_EQ(aaruf_verify_image(ctx), AARUF_STATUS_OK);
    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

TEST(DumpHardwareTracks, SetRejectsInvalidBlocks)
{
    const char *kFilename = "test_dumphw_tracks_invalid.aif";

    void *ctx = CreateImage(kFilename);
    ASSERT_NE(ctx, nullptr);

    // Bad CRC
    std::vector<uint8_t> block = TwoEntryTracks();
    block[sizeof(DumpHardwareTracksHeader) + 10]++;
    EXPECT_EQ(aaruf_set_dumphw_tracks(ctx, block.data(), block.size()), AARUF_ERROR_INVALID_BLOCK_CRC);

    // Length not matching the header
    block = TwoEntryTracks();
    EXPECT_EQ(aaruf_set_dumphw_tracks(ctx, block.data(), block.size() - 1), AARUF_ERROR_INCORRECT_DATA_SIZE);

    // Wrong identifier
    block = TwoEntryTracks();
    reinterpret_cast<DumpHardwareTracksHeader *>(block.data())->identifier = DumpHardwareBlock;
    EXPECT_EQ(aaruf_set_dumphw_tracks(ctx, block.data(), block.size()), AARUF_ERROR_CANNOT_READ_BLOCK);

    // More entries than the payload holds
    block = TwoEntryTracks();
    reinterpret_cast<DumpHardwareTracksHeader *>(block.data())->entries++;
    EXPECT_EQ(aaruf_set_dumphw_tracks(ctx, block.data(), block.size()), AARUF_ERROR_INCORRECT_DATA_SIZE);

    // Fewer entries than the payload holds (trailing data)
    block = TwoEntryTracks();
    reinterpret_cast<DumpHardwareTracksHeader *>(block.data())->entries--;
    EXPECT_EQ(aaruf_set_dumphw_tracks(ctx, block.data(), block.size()), AARUF_ERROR_INCORRECT_DATA_SIZE);

    // An extent count beyond the payload, with a valid CRC
    {
        std::vector<uint8_t> payload;
        const uint8_t        type   = FloppyDriveTypeEightInch;
        const uint32_t       count  = 1000;
        const auto           extent = MakeExtent(0, 0, 0, 0, 0, 0);
        Append(payload, &type, sizeof(type));
        Append(payload, &count, sizeof(count));
        Append(payload, &extent, sizeof(extent));

        DumpHardwareTracksHeader header{};
        header.identifier = DumpHardwareTracksBlock;
        header.entries    = 1;
        header.length     = static_cast<uint32_t>(payload.size());
        header.crc64      = aaruf_crc64_data(payload.data(), static_cast<uint32_t>(payload.size()));

        block.clear();
        Append(block, &header, sizeof(header));
        block.insert(block.end(), payload.begin(), payload.end());
        EXPECT_EQ(aaruf_set_dumphw_tracks(ctx, block.data(), block.size()), AARUF_ERROR_INCORRECT_DATA_SIZE);
    }

    EXPECT_EQ(aaruf_set_dumphw_tracks(ctx, block.data(), 4), AARUF_ERROR_INCORRECT_DATA_SIZE);
    EXPECT_EQ(aaruf_set_dumphw_tracks(ctx, nullptr, 0), AARUF_ERROR_INCORRECT_DATA_SIZE);
    EXPECT_EQ(aaruf_set_dumphw_tracks(nullptr, block.data(), block.size()), AARUF_ERROR_NOT_AARUFORMAT);

    size_t length = 0;
    EXPECT_EQ(aaruf_get_dumphw_tracks(ctx, nullptr, &length), AARUF_ERROR_CANNOT_READ_BLOCK);
    EXPECT_EQ(aaruf_get_dumphw_tracks(ctx, nullptr, nullptr), AARUF_ERROR_INCORRECT_DATA_SIZE);

    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);
    remove(kFilename);
}

TEST(DumpHardwareTracks, KeptOnImageWithoutSectors)
{
    const char                *kFilename = "test_dumphw_tracks_flux_only.aif";
    const std::vector<uint8_t> dumphw    = BuildDumpHw(2);
    const std::vector<uint8_t> tracks    = TwoEntryTracks();

    uint8_t flux[512], flux_index[16];
    memset(flux, 0x30, sizeof(flux));
    memset(flux_index, 0, sizeof(flux_index));

    void *ctx = aaruf_create(kFilename, /*media_type=*/1, /*sector_size=*/512, /*sectors=*/0, 0, 0, "compress=false",
                             reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, false);
    ASSERT_NE(ctx, nullptr);
    ASSERT_EQ(aaruf_write_flux_capture(ctx, 0, 0, 0, 0, 41619, 41619, flux, sizeof(flux), flux_index,
                                       sizeof(flux_index)),
              AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_set_dumphw(ctx, const_cast<uint8_t *>(dumphw.data()), dumphw.size()), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_set_dumphw_tracks(ctx, const_cast<uint8_t *>(tracks.data()), tracks.size()), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    EXPECT_EQ(GetTracks(ctx), tracks);
    EXPECT_EQ(GetDumpHw(ctx), dumphw);
    EXPECT_EQ(CountIndexEntries(ctx, DumpHardwareTracksBlock), 1U);
    EXPECT_EQ(aaruf_verify_image(ctx), AARUF_STATUS_OK);
    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    // Resumed: a capture more, the block is kept
    ctx = aaruf_open(kFilename, true, "compress=false");
    ASSERT_NE(ctx, nullptr);
    ASSERT_EQ(aaruf_write_flux_capture(ctx, 1, 0, 0, 0, 41619, 41619, flux, sizeof(flux), flux_index,
                                       sizeof(flux_index)),
              AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    ctx = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    EXPECT_EQ(GetTracks(ctx), tracks);
    EXPECT_EQ(CountIndexEntries(ctx, DumpHardwareTracksBlock), 1U);
    EXPECT_EQ(aaruf_verify_image(ctx), AARUF_STATUS_OK);
    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    remove(kFilename);
}

TEST(DumpHardwareTracks, ErasureCodingRecoversCorruptedBlock)
{
    const char                *kFilename = "test_dumphw_tracks_erasure.aif";
    const std::vector<uint8_t> dumphw    = BuildDumpHw(2);
    const std::vector<uint8_t> tracks    = TwoEntryTracks();

    void *ctx = CreateImage(kFilename, true);
    ASSERT_NE(ctx, nullptr);
    ASSERT_EQ(aaruf_set_dumphw(ctx, const_cast<uint8_t *>(dumphw.data()), dumphw.size()), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_set_dumphw_tracks(ctx, const_cast<uint8_t *>(tracks.data()), tracks.size()), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    uint64_t offset = 0;
    ctx             = aaruf_open(kFilename, false, nullptr);
    ASSERT_NE(ctx, nullptr);
    ASSERT_EQ(CountIndexEntries(ctx, DumpHardwareTracksBlock, &offset), 1U);
    EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

    // Damage the payload (an extent of the second entry), and separately the header (its length)
    for(const uint64_t damage : {offset + sizeof(DumpHardwareTracksHeader) + 12, offset + 6})
    {
        FILE *file = fopen(kFilename, "r+b");
        ASSERT_NE(file, nullptr);
        ASSERT_EQ(fseek(file, static_cast<long>(damage), SEEK_SET), 0);
        const int byte = fgetc(file);
        ASSERT_NE(byte, EOF);
        ASSERT_EQ(fseek(file, static_cast<long>(damage), SEEK_SET), 0);
        fputc(byte ^ 0xFF, file);
        fclose(file);

        ctx = aaruf_open(kFilename, false, nullptr);
        ASSERT_NE(ctx, nullptr);
        EXPECT_EQ(GetTracks(ctx), tracks) << "The block must be recovered from the erasure coding parity";
        EXPECT_EQ(aaruf_close(ctx), AARUF_STATUS_OK);

        // Undo the damage before the next one
        file = fopen(kFilename, "r+b");
        ASSERT_NE(file, nullptr);
        ASSERT_EQ(fseek(file, static_cast<long>(damage), SEEK_SET), 0);
        fputc(byte, file);
        fclose(file);
    }

    remove(kFilename);
}