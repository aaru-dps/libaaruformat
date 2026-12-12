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

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "../include/aaruformat.h"
#include "gtest/gtest.h"

namespace
{
/// Creates an image with the given number of sectors (none makes an image without sectors).
void *create_image(const char *path, uint64_t sectors, const char *options = "compress=false")
{
    return aaruf_create(path, /*media_type=*/1, /*sector_size=*/512, sectors, /*negative=*/0, /*overflow=*/0,
                        options, reinterpret_cast<const uint8_t *>("gtest"), 5, 0, 0, /*is_tape=*/false);
}

/// What a test writes for a track, to compare with what is read back.
struct Track
{
    BitstreamInfo                 info{};
    std::vector<uint8_t>          bits;
    std::vector<uint32_t>         index;
    std::vector<uint8_t>          weak;
    std::vector<BitstreamCellRun> runs;
    std::vector<BitstreamSource>  sources;
    std::string                   provenance;
};

/// A track of bit_length cells whose content depends on seed. Unused bits of the last byte are left set, to check
/// they are stored as 0.
Track make_track(uint32_t head, uint16_t track, uint32_t bit_length, uint32_t seed, bool extras)
{
    Track t;
    t.info.head            = head;
    t.info.track           = track;
    t.info.subtrack        = 0;
    t.info.construction    = kBitstreamConstructionSingleRevolution;
    t.info.encoding        = 2;  // MFM
    t.info.bitLength       = bit_length;
    t.info.nominalCellTime = 2000000;  // 2 µs
    t.info.agreement       = 9876;

    t.bits.resize((bit_length + 7) / 8);
    for(size_t i = 0; i < t.bits.size(); i++) t.bits[i] = static_cast<uint8_t>(seed * 31u + i * 7u);
    t.bits.back() |= 0xFF;

    t.index.push_back(0);

    if(extras)
    {
        t.info.construction = kBitstreamConstructionComposite;
        t.info.flags        = kBitstreamHasWriteSplice;
        t.info.writeSplice  = bit_length - 100;
        t.index.push_back(bit_length / 2);  // a sector hole
        t.weak.resize(t.bits.size());
        for(size_t i = 0; i < t.weak.size(); i++) t.weak[i] = static_cast<uint8_t>(i % 97 == 0 ? 0x18 : 0);
        t.weak.back() |= 0xFF;
        t.runs    = {{0, 2000000}, {bit_length / 3, 1990000}};
        t.sources = {{0, 1, 0, bit_length / 2}, {1, 0, bit_length / 2 + 1, bit_length - 1}};
        t.provenance = R"({"decoder":"gtest","version":"1.0"})";
    }

    return t;
}

int32_t write_track(void *context, const Track &t)
{
    return aaruf_write_bitstream(context, &t.info, t.bits.data(), t.index.data(), t.index.size(),
                                 t.weak.empty() ? nullptr : t.weak.data(), t.runs.data(), t.runs.size(),
                                 t.sources.data(), t.sources.size(), t.provenance.empty() ? nullptr : t.provenance.c_str());
}

/// Bits past bit_length of a buffer, which are stored as 0.
std::vector<uint8_t> masked(std::vector<uint8_t> bytes, uint32_t bit_length)
{
    if(!bytes.empty() && bit_length % 8 != 0) bytes.back() &= static_cast<uint8_t>(0xFF << (8 - bit_length % 8));
    return bytes;
}

void expect_track(void *context, const Track &t)
{
    const uint32_t head  = t.info.head;
    const uint16_t track = t.info.track;

    size_t bits_len = 0, index_count = 0, weak_len = 0;
    ASSERT_EQ(aaruf_read_bitstream(context, head, track, 0, nullptr, nullptr, &bits_len, nullptr, &index_count, nullptr,
                                   &weak_len),
              AARUF_STATUS_OK);
    EXPECT_EQ(bits_len, t.bits.size());
    EXPECT_EQ(index_count, t.index.size());
    EXPECT_EQ(weak_len, t.weak.size());

    std::vector<uint8_t>  bits(bits_len), weak(weak_len);
    std::vector<uint32_t> index(index_count);
    BitstreamInfo         info{};
    ASSERT_EQ(aaruf_read_bitstream(context, head, track, 0, &info, bits.data(), &bits_len, index.data(), &index_count,
                                   weak.empty() ? nullptr : weak.data(), &weak_len),
              AARUF_STATUS_OK);

    EXPECT_EQ(bits, masked(t.bits, t.info.bitLength));
    EXPECT_EQ(index, t.index);
    EXPECT_EQ(weak, masked(t.weak, t.info.bitLength));
    EXPECT_EQ(info.bitLength, t.info.bitLength);
    EXPECT_EQ(info.construction, t.info.construction);
    EXPECT_EQ(info.encoding, t.info.encoding);
    EXPECT_EQ(info.nominalCellTime, t.info.nominalCellTime);
    EXPECT_EQ(info.agreement, t.info.agreement);
    EXPECT_EQ(info.indexCount, t.index.size());
    EXPECT_EQ(info.cellRunCount, t.runs.size());
    EXPECT_EQ(info.sourceCount, t.sources.size());
    EXPECT_EQ((info.flags & kBitstreamHasWeakMask) != 0, !t.weak.empty());
    EXPECT_EQ(info.flags & kBitstreamHasWriteSplice, t.info.flags & kBitstreamHasWriteSplice);
    if(info.flags & kBitstreamHasWriteSplice) EXPECT_EQ(info.writeSplice, t.info.writeSplice);

    size_t count = 0;
    if(t.runs.empty())
        EXPECT_EQ(aaruf_read_bitstream_cells(context, head, track, 0, nullptr, &count), AARUF_STATUS_OK);
    else
    {
        EXPECT_EQ(aaruf_read_bitstream_cells(context, head, track, 0, nullptr, &count), AARUF_ERROR_BUFFER_TOO_SMALL);
        std::vector<BitstreamCellRun> runs(count);
        ASSERT_EQ(aaruf_read_bitstream_cells(context, head, track, 0, runs.data(), &count), AARUF_STATUS_OK);
        ASSERT_EQ(runs.size(), t.runs.size());
        for(size_t i = 0; i < runs.size(); i++)
        {
            EXPECT_EQ(runs[i].firstCell, t.runs[i].firstCell);
            EXPECT_EQ(runs[i].cellTime, t.runs[i].cellTime);
        }
    }
    EXPECT_EQ(count, t.runs.size());

    count = 0;
    if(t.sources.empty())
        EXPECT_EQ(aaruf_read_bitstream_sources(context, head, track, 0, nullptr, &count), AARUF_STATUS_OK);
    else
    {
        std::vector<BitstreamSource> sources(t.sources.size());
        count = sources.size();
        ASSERT_EQ(aaruf_read_bitstream_sources(context, head, track, 0, sources.data(), &count), AARUF_STATUS_OK);
        EXPECT_EQ(memcmp(sources.data(), t.sources.data(), sources.size() * sizeof(BitstreamSource)), 0);
    }
    EXPECT_EQ(count, t.sources.size());

    size_t length = 0;
    if(t.provenance.empty())
    {
        EXPECT_EQ(aaruf_read_bitstream_provenance(context, head, track, 0, nullptr, &length), AARUF_STATUS_OK);
        EXPECT_EQ(length, 0u);
    }
    else
    {
        EXPECT_EQ(aaruf_read_bitstream_provenance(context, head, track, 0, nullptr, &length),
                  AARUF_ERROR_BUFFER_TOO_SMALL);
        std::vector<char> text(length);
        ASSERT_EQ(aaruf_read_bitstream_provenance(context, head, track, 0, text.data(), &length), AARUF_STATUS_OK);
        EXPECT_EQ(std::string(text.data()), t.provenance);
    }
}

size_t count_bitstreams(void *context)
{
    size_t count = 0;
    aaruf_get_bitstreams(context, nullptr, &count);
    return count;
}

/// Offset of the first block of a type in the image, 0 if it has none.
uint64_t find_block(const char *path, uint32_t block_type)
{
    FILE *f = fopen(path, "rb");
    if(f == nullptr) return 0;

    uint64_t     found = 0;
    AaruHeaderV2 header;
    IndexHeader3 index_header;
    if(fread(&header, sizeof(header), 1, f) == 1 && fseek(f, static_cast<long>(header.indexOffset), SEEK_SET) == 0 &&
       fread(&index_header, sizeof(index_header), 1, f) == 1 && index_header.identifier == IndexBlock3)
        for(uint64_t i = 0; i < index_header.entries && found == 0; i++)
        {
            IndexEntry entry;
            if(fread(&entry, sizeof(entry), 1, f) != 1) break;
            if(entry.blockType == block_type) found = entry.offset;
        }

    fclose(f);
    return found;
}

size_t count_blocks(const char *path, uint32_t block_type)
{
    FILE *f = fopen(path, "rb");
    if(f == nullptr) return 0;

    size_t       count = 0;
    AaruHeaderV2 header;
    IndexHeader3 index_header;
    if(fread(&header, sizeof(header), 1, f) == 1 && fseek(f, static_cast<long>(header.indexOffset), SEEK_SET) == 0 &&
       fread(&index_header, sizeof(index_header), 1, f) == 1 && index_header.identifier == IndexBlock3)
        for(uint64_t i = 0; i < index_header.entries; i++)
        {
            IndexEntry entry;
            if(fread(&entry, sizeof(entry), 1, f) != 1) break;
            if(entry.blockType == block_type) count++;
        }

    fclose(f);
    return count;
}
}  // namespace

/// An image of bitstreams only: written, opened, verified and read back, every stream included.
TEST(Bitstream, image_of_bitstreams_only)
{
    constexpr const char *kPath = "test_bitstreams_only.aif";

    const Track plain  = make_track(0, 0, 100003, 1, false);
    const Track extras = make_track(1, 0, 99995, 2, true);

    void *context = create_image(kPath, 0);
    ASSERT_NE(context, nullptr);
    ASSERT_EQ(write_track(context, plain), AARUF_STATUS_OK);
    ASSERT_EQ(write_track(context, extras), AARUF_STATUS_OK);

    // Readable while writing
    EXPECT_EQ(count_bitstreams(context), 2u);
    expect_track(context, extras);
    ASSERT_EQ(aaruf_close(context), AARUF_STATUS_OK);

    context = aaruf_open(kPath, false, nullptr);
    ASSERT_NE(context, nullptr);
    EXPECT_EQ(aaruf_verify_image(context), AARUF_STATUS_OK);

    size_t count = count_bitstreams(context);
    ASSERT_EQ(count, 2u);
    std::vector<BitstreamInfo> list(count);
    ASSERT_EQ(aaruf_get_bitstreams(context, list.data(), &count), AARUF_STATUS_OK);
    EXPECT_EQ(list[0].head, 0u);
    EXPECT_EQ(list[1].head, 1u);

    expect_track(context, plain);
    expect_track(context, extras);

    // No such track, no sectors
    size_t bits_len = 0;
    EXPECT_EQ(aaruf_read_bitstream(context, 0, 1, 0, nullptr, nullptr, &bits_len, nullptr, nullptr, nullptr, nullptr),
              AARUF_ERROR_BITSTREAM_NOT_FOUND);
    uint8_t  sector[512];
    uint32_t length = sizeof(sector);
    uint8_t  status = 0;
    EXPECT_EQ(aaruf_read_sector(context, 0, false, sector, &length, &status), AARUF_ERROR_USER_DATA_NOT_PRESENT);

    // A buffer that is too small is refused, and the lengths are given
    std::vector<uint8_t> small(10);
    bits_len = small.size();
    EXPECT_EQ(aaruf_read_bitstream(context, 0, 0, 0, nullptr, small.data(), &bits_len, nullptr, nullptr, nullptr,
                                   nullptr),
              AARUF_ERROR_BUFFER_TOO_SMALL);
    EXPECT_EQ(bits_len, plain.bits.size());

    // Read-only
    EXPECT_EQ(write_track(context, plain), AARUF_READ_ONLY);
    EXPECT_EQ(aaruf_clear_bitstreams(context), AARUF_READ_ONLY);
    EXPECT_EQ(aaruf_close(context), AARUF_STATUS_OK);

    std::remove(kPath);
}

/// Compressed payloads read back the same, with LZMA and with zstd.
TEST(Bitstream, compressed_payloads)
{
    constexpr const char *kPath = "test_bitstreams_compressed.aif";

    for(const char *options : {"compress=true", "compress=true;zstd=true"})
    {
        // Repetitive content, so compression is used
        Track t = make_track(0, 5, 400000, 3, true);
        for(size_t i = 0; i < t.bits.size(); i++) t.bits[i] = static_cast<uint8_t>(i % 3 == 0 ? 0x92 : 0x49);

        void *context = create_image(kPath, 0, options);
        ASSERT_NE(context, nullptr);
        ASSERT_EQ(write_track(context, t), AARUF_STATUS_OK);
        ASSERT_EQ(aaruf_close(context), AARUF_STATUS_OK);

        context = aaruf_open(kPath, false, nullptr);
        ASSERT_NE(context, nullptr) << options;
        EXPECT_EQ(aaruf_verify_image(context), AARUF_STATUS_OK) << options;
        expect_track(context, t);
        EXPECT_EQ(aaruf_close(context), AARUF_STATUS_OK);
    }

    std::remove(kPath);
}

/// A track has one bitstream: writing it again replaces it, in the same session and when resuming.
TEST(Bitstream, writing_a_track_again_replaces_it)
{
    constexpr const char *kPath = "test_bitstreams_replace.aif";

    const Track first  = make_track(0, 0, 50000, 1, true);
    const Track second = make_track(0, 0, 50001, 2, false);
    const Track other  = make_track(0, 1, 50002, 3, true);
    const Track third  = make_track(0, 0, 49999, 4, true);
    const Track added  = make_track(1, 1, 50003, 5, false);

    void *context = create_image(kPath, 0);
    ASSERT_NE(context, nullptr);
    ASSERT_EQ(write_track(context, first), AARUF_STATUS_OK);
    ASSERT_EQ(write_track(context, other), AARUF_STATUS_OK);
    ASSERT_EQ(write_track(context, second), AARUF_STATUS_OK);
    EXPECT_EQ(count_bitstreams(context), 2u);
    expect_track(context, second);
    ASSERT_EQ(aaruf_close(context), AARUF_STATUS_OK);

    // Resumed: one track replaced, one added, one kept with its payload where it was
    context = aaruf_open(kPath, true, "compress=false");
    ASSERT_NE(context, nullptr);
    ASSERT_EQ(write_track(context, third), AARUF_STATUS_OK);
    ASSERT_EQ(write_track(context, added), AARUF_STATUS_OK);
    EXPECT_EQ(count_bitstreams(context), 3u);
    expect_track(context, other);
    ASSERT_EQ(aaruf_close(context), AARUF_STATUS_OK);

    // Resuming and writing nothing changes nothing
    context = aaruf_open(kPath, true, "compress=false");
    ASSERT_NE(context, nullptr);
    ASSERT_EQ(aaruf_close(context), AARUF_STATUS_OK);

    EXPECT_EQ(count_blocks(kPath, BitstreamDataBlock), 1u) << "The index must name one bitstream data block";

    context = aaruf_open(kPath, false, nullptr);
    ASSERT_NE(context, nullptr);
    EXPECT_EQ(aaruf_verify_image(context), AARUF_STATUS_OK);
    EXPECT_EQ(count_bitstreams(context), 3u);
    expect_track(context, third);
    expect_track(context, other);
    expect_track(context, added);
    EXPECT_EQ(aaruf_close(context), AARUF_STATUS_OK);

    std::remove(kPath);
}

/// Sectors, flux captures and bitstreams together, the bitstreams added when resuming.
TEST(Bitstream, image_with_sectors_flux_and_bitstreams)
{
    constexpr const char *kPath = "test_bitstreams_all_layers.aif";

    void *context = create_image(kPath, 16);
    ASSERT_NE(context, nullptr);
    uint8_t sector[512];
    memset(sector, 0x5A, sizeof(sector));
    ASSERT_EQ(aaruf_write_sector(context, 3, false, sector, SectorStatusDumped, sizeof(sector)), AARUF_STATUS_OK);
    uint8_t flux[256], flux_index[16];
    memset(flux, 0x30, sizeof(flux));
    memset(flux_index, 0, sizeof(flux_index));
    ASSERT_EQ(aaruf_write_flux_capture(context, 0, 0, 0, 0, 41619, 41619, flux, sizeof(flux), flux_index,
                                       sizeof(flux_index)),
              AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(context), AARUF_STATUS_OK);

    const Track t = make_track(0, 0, 100000, 6, true);
    context       = aaruf_open(kPath, true, "compress=false");
    ASSERT_NE(context, nullptr);
    ASSERT_EQ(write_track(context, t), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(context), AARUF_STATUS_OK);

    context = aaruf_open(kPath, false, nullptr);
    ASSERT_NE(context, nullptr);
    EXPECT_EQ(aaruf_verify_image(context), AARUF_STATUS_OK);
    expect_track(context, t);

    uint8_t  read[512];
    uint32_t length = sizeof(read);
    uint8_t  status = 0;
    ASSERT_EQ(aaruf_read_sector(context, 3, false, read, &length, &status), AARUF_STATUS_OK);
    EXPECT_EQ(memcmp(read, sector, sizeof(sector)), 0);

    size_t flux_length = 0;
    EXPECT_EQ(aaruf_get_flux_captures(context, nullptr, &flux_length), AARUF_ERROR_BUFFER_TOO_SMALL);
    EXPECT_EQ(flux_length, sizeof(FluxCaptureMeta));
    EXPECT_EQ(aaruf_close(context), AARUF_STATUS_OK);

    std::remove(kPath);
}

/// Bitstreams that break the rules of the specification are refused.
TEST(Bitstream, invalid_bitstreams_are_refused)
{
    constexpr const char *kPath = "test_bitstreams_invalid.aif";

    void *context = create_image(kPath, 0);
    ASSERT_NE(context, nullptr);

    const Track good = make_track(0, 0, 1000, 1, true);

    Track t = good;
    t.info.bitLength = 0;
    EXPECT_EQ(write_track(context, t), AARUF_ERROR_INVALID_BITSTREAM) << "no cells";

    t       = good;
    t.index = {500, 10};
    EXPECT_EQ(write_track(context, t), AARUF_ERROR_INVALID_BITSTREAM) << "index out of order";

    t       = good;
    t.index = {1000};
    EXPECT_EQ(write_track(context, t), AARUF_ERROR_INVALID_BITSTREAM) << "index past the end";

    t      = good;
    t.runs = {{10, 2000000}, {10, 1000000}};
    EXPECT_EQ(write_track(context, t), AARUF_ERROR_INVALID_BITSTREAM) << "runs out of order";

    t                  = good;
    t.sources[0].lastCell = 1000;
    EXPECT_EQ(write_track(context, t), AARUF_ERROR_INVALID_BITSTREAM) << "source past the end";

    t            = good;
    t.info.flags = 0x0004;
    EXPECT_EQ(write_track(context, t), AARUF_ERROR_INVALID_BITSTREAM) << "unknown flag";

    t                   = good;
    t.info.construction = 6;
    EXPECT_EQ(write_track(context, t), AARUF_ERROR_INVALID_BITSTREAM) << "unknown construction";

    t                  = good;
    t.info.writeSplice = 1000;
    EXPECT_EQ(write_track(context, t), AARUF_ERROR_INVALID_BITSTREAM) << "write splice past the end";

    EXPECT_EQ(write_track(context, good), AARUF_STATUS_OK);
    EXPECT_EQ(count_bitstreams(context), 1u);
    EXPECT_EQ(aaruf_close(context), AARUF_STATUS_OK);

    std::remove(kPath);
}

/// An image whose bitstreams were all cleared has no content, as one with nothing written: it is invalid. Clearing
/// the bitstreams of an image that has sectors removes its bitstream block.
TEST(Bitstream, clearing_bitstreams)
{
    constexpr const char *kPath = "test_bitstreams_clear.aif";

    void *context = create_image(kPath, 0);
    ASSERT_NE(context, nullptr);
    ASSERT_EQ(write_track(context, make_track(0, 0, 1000, 1, false)), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_clear_bitstreams(context), AARUF_STATUS_OK);
    EXPECT_EQ(count_bitstreams(context), 0u);
    EXPECT_EQ(aaruf_close(context), AARUF_ERROR_FLUX_DATA_NOT_FOUND);
    EXPECT_EQ(aaruf_open(kPath, false, nullptr), nullptr);

    context = create_image(kPath, 16);
    ASSERT_NE(context, nullptr);
    ASSERT_EQ(write_track(context, make_track(0, 0, 1000, 1, false)), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(context), AARUF_STATUS_OK);
    EXPECT_EQ(count_blocks(kPath, BitstreamDataBlock), 1u);

    context = aaruf_open(kPath, true, "compress=false");
    ASSERT_NE(context, nullptr);
    ASSERT_EQ(aaruf_clear_bitstreams(context), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(context), AARUF_STATUS_OK);
    EXPECT_EQ(count_blocks(kPath, BitstreamDataBlock), 0u);

    context = aaruf_open(kPath, false, nullptr);
    ASSERT_NE(context, nullptr);
    EXPECT_EQ(count_bitstreams(context), 0u);
    EXPECT_EQ(aaruf_close(context), AARUF_STATUS_OK);

    std::remove(kPath);
}

/// An image of bitstreams only whose bitstream block cannot be read has nothing left, so it does not open.
TEST(Bitstream, damaged_block_of_image_without_sectors_does_not_open)
{
    constexpr const char *kPath = "test_bitstreams_damaged.aif";

    void *context = create_image(kPath, 0);
    ASSERT_NE(context, nullptr);
    ASSERT_EQ(write_track(context, make_track(0, 0, 1000, 1, true)), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(context), AARUF_STATUS_OK);

    const uint64_t offset = find_block(kPath, BitstreamDataBlock);
    ASSERT_NE(offset, 0u);

    FILE *f = fopen(kPath, "r+b");
    ASSERT_NE(f, nullptr);
    const uint8_t garbage[4] = {0xDE, 0xAD, 0xBE, 0xEF};
    ASSERT_EQ(fseek(f, static_cast<long>(offset + sizeof(BitstreamHeader)), SEEK_SET), 0);
    ASSERT_EQ(fwrite(garbage, 1, sizeof(garbage), f), sizeof(garbage));
    fclose(f);

    EXPECT_EQ(aaruf_open(kPath, false, nullptr), nullptr);
    EXPECT_EQ(aaruf_open(kPath, true, nullptr), nullptr);

    std::remove(kPath);
}

namespace
{
/// Offset of the first block of a type and data type in the image, 0 if it has none.
uint64_t find_block_of_data_type(const char *path, uint32_t block_type, uint16_t data_type)
{
    FILE *f = fopen(path, "rb");
    if(f == nullptr) return 0;

    uint64_t     found = 0;
    AaruHeaderV2 header;
    IndexHeader3 index_header;
    if(fread(&header, sizeof(header), 1, f) == 1 && fseek(f, static_cast<long>(header.indexOffset), SEEK_SET) == 0 &&
       fread(&index_header, sizeof(index_header), 1, f) == 1 && index_header.identifier == IndexBlock3)
        for(uint64_t i = 0; i < index_header.entries && found == 0; i++)
        {
            IndexEntry entry;
            if(fread(&entry, sizeof(entry), 1, f) != 1) break;
            if(entry.blockType == block_type && entry.dataType == data_type) found = entry.offset;
        }

    fclose(f);
    return found;
}

bool damage(const char *path, uint64_t offset)
{
    FILE *f = fopen(path, "r+b");
    if(f == nullptr) return false;

    const uint8_t garbage[8] = {0xDE, 0xAD, 0xBE, 0xEF, 0xDE, 0xAD, 0xBE, 0xEF};
    const bool    ok         = fseek(f, static_cast<long>(offset), SEEK_SET) == 0 &&
                    fwrite(garbage, 1, sizeof(garbage), f) == sizeof(garbage);
    fclose(f);
    return ok;
}
}  // namespace

/// Bitstream blocks are protected by erasure coding: a damaged bitstream data block, or a damaged payload, in its
/// header or in its data, is read back from the parity, in images with and without sectors.
TEST(Bitstream, damaged_blocks_are_recovered_by_erasure_coding)
{
    constexpr const char *kPath = "test_bitstreams_ec.aif";

    for(uint64_t sectors : {16ull, 0ull})
        for(const char *options : {"compress=false", "compress=true"})
            for(int target = 0; target < 4; target++)
            {
                SCOPED_TRACE(testing::Message() << "sectors=" << sectors << " options=" << options
                                                << " target=" << target);

                const Track a = make_track(0, 0, 100000, 1, true);
                const Track b = make_track(1, 0, 100008, 2, false);

                void *context = create_image(kPath, sectors, options);
                ASSERT_NE(context, nullptr);
                ASSERT_EQ(aaruf_set_erasure_coding(context, 1 /* RS-Vandermonde */, 4, 2), AARUF_STATUS_OK);
                if(sectors != 0)
                {
                    uint8_t sector[512];
                    memset(sector, 0x11, sizeof(sector));
                    for(uint64_t i = 0; i < sectors; i++)
                        ASSERT_EQ(aaruf_write_sector(context, i, false, sector, SectorStatusDumped, sizeof(sector)),
                                  AARUF_STATUS_OK);
                }
                ASSERT_EQ(write_track(context, a), AARUF_STATUS_OK);
                ASSERT_EQ(write_track(context, b), AARUF_STATUS_OK);
                ASSERT_EQ(aaruf_close(context), AARUF_STATUS_OK);

                uint64_t offset = 0;
                switch(target)
                {
                    case 0:  // bitstream data block header
                        offset = find_block(kPath, BitstreamDataBlock);
                        break;
                    case 1:  // its entries
                        offset = find_block(kPath, BitstreamDataBlock) + sizeof(BitstreamHeader) + 4;
                        break;
                    case 2:  // a payload's header
                        offset = find_block_of_data_type(kPath, DataStreamPayloadBlock, kDataTypeBitstreamData);
                        break;
                    default:  // a payload's data
                        offset = find_block_of_data_type(kPath, DataStreamPayloadBlock, kDataTypeBitstreamData) +
                                 sizeof(DataStreamPayloadHeader) + 100;
                        break;
                }
                ASSERT_GT(offset, 64u);
                ASSERT_TRUE(damage(kPath, offset));

                context = aaruf_open(kPath, false, nullptr);
                ASSERT_NE(context, nullptr);
                EXPECT_EQ(count_bitstreams(context), 2u);
                expect_track(context, a);
                expect_track(context, b);
                EXPECT_EQ(aaruf_close(context), AARUF_STATUS_OK);
            }

    std::remove(kPath);
}

/// Flux captures and bitstreams with no sectors: an image without sectors may hold both, also when resumed, and
/// either one alone keeps it valid.
TEST(Bitstream, image_of_flux_and_bitstreams_without_sectors)
{
    constexpr const char *kPath = "test_bitstreams_flux_no_sectors.aif";

    uint8_t flux[512], flux_index[16];
    memset(flux, 0x30, sizeof(flux));
    memset(flux_index, 0, sizeof(flux_index));

    const Track t     = make_track(0, 0, 100000, 7, true);
    const Track added = make_track(1, 0, 100000, 8, false);

    void *context = create_image(kPath, 0);
    ASSERT_NE(context, nullptr);
    ASSERT_EQ(aaruf_write_flux_capture(context, 0, 0, 0, 0, 41619, 41619, flux, sizeof(flux), flux_index,
                                       sizeof(flux_index)),
              AARUF_STATUS_OK);
    ASSERT_EQ(write_track(context, t), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(context), AARUF_STATUS_OK);

    // Resumed: a bitstream and a capture more
    context = aaruf_open(kPath, true, "compress=false");
    ASSERT_NE(context, nullptr);
    ASSERT_EQ(write_track(context, added), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_write_flux_capture(context, 1, 0, 0, 0, 41619, 41619, flux, sizeof(flux), flux_index,
                                       sizeof(flux_index)),
              AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(context), AARUF_STATUS_OK);

    context = aaruf_open(kPath, false, nullptr);
    ASSERT_NE(context, nullptr);
    EXPECT_EQ(aaruf_verify_image(context), AARUF_STATUS_OK);
    expect_track(context, t);
    expect_track(context, added);

    size_t flux_length = 0;
    EXPECT_EQ(aaruf_get_flux_captures(context, nullptr, &flux_length), AARUF_ERROR_BUFFER_TOO_SMALL);
    EXPECT_EQ(flux_length, 2 * sizeof(FluxCaptureMeta));

    uint8_t  sector[512];
    uint32_t length = sizeof(sector);
    uint8_t  status = 0;
    EXPECT_EQ(aaruf_read_sector(context, 0, false, sector, &length, &status), AARUF_ERROR_USER_DATA_NOT_PRESENT);
    EXPECT_EQ(aaruf_close(context), AARUF_STATUS_OK);

    // Clearing the bitstreams leaves an image of flux captures only, still valid
    context = aaruf_open(kPath, true, "compress=false");
    ASSERT_NE(context, nullptr);
    ASSERT_EQ(aaruf_clear_bitstreams(context), AARUF_STATUS_OK);
    ASSERT_EQ(aaruf_close(context), AARUF_STATUS_OK);

    context = aaruf_open(kPath, false, nullptr);
    ASSERT_NE(context, nullptr);
    EXPECT_EQ(count_bitstreams(context), 0u);
    flux_length = 0;
    EXPECT_EQ(aaruf_get_flux_captures(context, nullptr, &flux_length), AARUF_ERROR_BUFFER_TOO_SMALL);
    EXPECT_EQ(flux_length, 2 * sizeof(FluxCaptureMeta));
    EXPECT_EQ(aaruf_close(context), AARUF_STATUS_OK);

    std::remove(kPath);
}
