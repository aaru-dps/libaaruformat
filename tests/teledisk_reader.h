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
 * @file teledisk_reader.h
 * @brief Minimal Sydex TeleDisk (TD0) reader for the tests: tracks and sectors in the order they are stored, with
 *        their ID fields, flags and data. Images with advanced (LZHUF) compression are not supported.
 */

#ifndef LIBAARUFORMAT_TESTS_TELEDISK_READER_H
#define LIBAARUFORMAT_TESTS_TELEDISK_READER_H

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace teledisk
{
constexpr uint8_t kFlagDuplicate = 0x01;  ///< Sector repeated within the track.
constexpr uint8_t kFlagCrcError  = 0x02;  ///< Data CRC error.
constexpr uint8_t kFlagDeleted   = 0x04;  ///< Deleted data address mark.
constexpr uint8_t kFlagSkipped   = 0x10;  ///< Not imaged (DOS-unallocated).
constexpr uint8_t kFlagNoData    = 0x20;  ///< ID field with no data field.
constexpr uint8_t kFlagNoId      = 0x40;  ///< Data field with no ID field.

struct Sector
{
    uint8_t              cylinder;
    uint8_t              head;
    uint8_t              number;
    uint8_t              size_code;
    uint8_t              flags;
    std::vector<uint8_t> data;  ///< Empty when the sector has no stored data.
};

struct Track
{
    uint8_t             cylinder;
    uint8_t             head;  ///< Physical head, without the FM bit.
    bool                fm;
    std::vector<Sector> sectors;
};

struct Image
{
    uint8_t            data_rate;  ///< 0 = 250, 1 = 300, 2 = 500 kbit/s.
    bool               fm;         ///< Whole image recorded in FM.
    std::vector<Track> tracks;
};

/// Decodes a sector's data block: raw, repeated 2-byte patterns, or run-length encoded.
inline bool DecodeData(const uint8_t encoding, const uint8_t *in, const size_t in_length, std::vector<uint8_t> &out)
{
    size_t ins = 0;

    switch(encoding)
    {
        case 0:
            if(in_length < out.size()) return false;
            std::copy(in, in + out.size(), out.begin());
            return true;
        case 1:
        {
            size_t outs = 0;
            while(ins + 4 <= in_length)
            {
                const size_t repeat = static_cast<size_t>(in[ins] | in[ins + 1] << 8);
                for(size_t r = 0; r < repeat; r++)
                {
                    if(outs + 2 > out.size()) return false;
                    out[outs++] = in[ins + 2];
                    out[outs++] = in[ins + 3];
                }
                ins += 4;
            }
            return ins == in_length;
        }
        case 2:
        {
            size_t outs = 0;
            while(ins + 2 <= in_length)
            {
                const uint8_t type = in[ins];
                if(type == 0)
                {
                    const size_t length = in[ins + 1];
                    if(ins + 2 + length > in_length || outs + length > out.size()) return false;
                    std::copy(in + ins + 2, in + ins + 2 + length, out.begin() + outs);
                    ins += 2 + length;
                    outs += length;
                }
                else
                {
                    const size_t length = type * 2u;
                    const size_t run    = in[ins + 1];
                    if(ins + 2 + length > in_length || outs + length * run > out.size()) return false;
                    for(size_t r = 0; r < run; r++)
                    {
                        std::copy(in + ins + 2, in + ins + 2 + length, out.begin() + outs);
                        outs += length;
                    }
                    ins += 2 + length;
                }
            }
            return ins == in_length;
        }
        default:
            return false;
    }
}

/// Reads a TeleDisk image. False if the file cannot be read, uses advanced compression, or is malformed.
inline bool Read(const std::string &path, Image &image)
{
    FILE *file = fopen(path.c_str(), "rb");
    if(file == nullptr) return false;

    std::vector<uint8_t> bytes;
    fseek(file, 0, SEEK_END);
    bytes.resize(static_cast<size_t>(ftell(file)));
    fseek(file, 0, SEEK_SET);
    const size_t read = fread(bytes.data(), 1, bytes.size(), file);
    fclose(file);

    if(read != bytes.size() || bytes.size() < 12 || bytes[0] != 'T' || bytes[1] != 'D') return false;

    image.data_rate = bytes[5] & 0x7F;
    image.fm        = (bytes[5] & 0x80) != 0;
    image.tracks.clear();

    size_t position = 12;

    // Comment block: CRC, length, date and time, then the text
    if(bytes[7] & 0x80)
    {
        if(position + 10 > bytes.size()) return false;
        position += 10 + static_cast<size_t>(bytes[position + 2] | bytes[position + 3] << 8);
    }

    while(position + 4 <= bytes.size())
    {
        const uint8_t sector_count = bytes[position];
        if(sector_count == 0xFF) return true;

        Track track;
        track.cylinder = bytes[position + 1];
        track.head     = bytes[position + 2] & 0x7F;
        track.fm       = image.fm || (bytes[position + 2] & 0x80) != 0;
        position += 4;

        for(uint8_t s = 0; s < sector_count; s++)
        {
            if(position + 6 > bytes.size()) return false;

            Sector sector;
            sector.cylinder  = bytes[position];
            sector.head      = bytes[position + 1];
            sector.number    = bytes[position + 2];
            sector.size_code = bytes[position + 3];
            sector.flags     = bytes[position + 4];
            position += 6;

            if(sector.flags & (kFlagSkipped | kFlagNoData))
            {
                track.sectors.push_back(sector);
                continue;
            }

            if(position + 3 > bytes.size() || sector.size_code > 7) return false;

            const size_t block = static_cast<size_t>(bytes[position] | bytes[position + 1] << 8);
            const uint8_t encoding = bytes[position + 2];

            if(block == 0 || position + 2 + block > bytes.size()) return false;

            sector.data.resize(128u << sector.size_code);
            if(!DecodeData(encoding, bytes.data() + position + 3, block - 1, sector.data)) return false;

            position += 2 + block;
            track.sectors.push_back(sector);
        }

        image.tracks.push_back(track);
    }

    return false;
}
}  // namespace teledisk

#endif  // LIBAARUFORMAT_TESTS_TELEDISK_READER_H
