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
 * @file bitstream.h
 * @brief Data structures of the bitstream data block (BITS).
 *
 * A bitstream is the sequence of cells recorded on a track: every clock and data cell of its encoding. An image has
 * one bitstream per (head, track, subtrack), listed in one BitstreamDataBlock. The streams of each bitstream (cells,
 * index offsets, weak mask, cell time runs and sources) are stored together in one DataStreamPayloadBlock of data
 * type BitstreamData. See docs/spec/blocks/bitstream.adoc.
 *
 * @note All structures use packed alignment (#pragma pack(push, 1)): they are the on-disk layout, and the public ones
 *       are what callers pass across the C ABI.
 */

#ifndef LIBAARUFORMAT_BITSTREAM_H
#define LIBAARUFORMAT_BITSTREAM_H

#include <stdint.h>

#pragma pack(push, 1)

/** Provenance offset of an entry with no provenance string. */
#define BITSTREAM_NO_PROVENANCE 0xFFFFFFFFu

/** Agreement of a bitstream whose agreement is not known. */
#define BITSTREAM_UNKNOWN_AGREEMENT 0xFFFFu

/**
 * @struct BitstreamHeader
 * @brief Header of the BitstreamDataBlock: followed by the entries and the provenance strings.
 */
typedef struct BitstreamHeader
{
    uint32_t identifier;          ///< Block identifier, BlockType::BitstreamDataBlock (0x53544942, "BITS").
    uint32_t entries;             ///< Number of BitstreamEntry records following this header.
    uint8_t  blockAlignmentShift; ///< 2^blockAlignmentShift is the alignment the payload offsets are divided by.
    uint32_t provenanceLength;    ///< Length in bytes of the provenance strings following the entries.
    uint64_t crc64;               ///< CRC64-ECMA of the entries and the provenance strings (header excluded).
} BitstreamHeader;

/**
 * @struct BitstreamEntry
 * @brief One bitstream, as stored in the BitstreamDataBlock.
 */
typedef struct BitstreamEntry
{
    uint32_t head;            ///< Head the bitstream corresponds to.
    uint16_t track;           ///< Track the bitstream corresponds to.
    uint8_t  subtrack;        ///< Substep of the track the bitstream corresponds to.
    uint8_t  construction;    ///< How the bitstream was built (\ref BitstreamConstruction).
    uint16_t encoding;        ///< Encoding of the track (\ref FloppyEncoding).
    uint16_t flags;           ///< Bitstream flags (\ref BitstreamFlags).
    uint32_t bitLength;       ///< Number of cells in the bitstream.
    uint64_t nominalCellTime; ///< Nominal duration of a cell, in picoseconds. 0 if unknown.
    uint32_t writeSplice;     ///< Cell where the track's write starts and ends. Valid with kBitstreamHasWriteSplice.
    uint16_t indexCount;      ///< Number of index offsets.
    uint16_t agreement;       ///< Cells identical across the revolutions used, per 10 000. 0xFFFF if unknown.
    uint32_t cellRunCount;    ///< Number of cell time runs.
    uint32_t sourceCount;     ///< Number of sources.
    uint32_t provenance;      ///< Byte offset of the provenance string, BITSTREAM_NO_PROVENANCE if none.
    uint64_t payloadOffset;   ///< Offset of the DataStreamPayloadBlock, divided by (1 << blockAlignmentShift).
} BitstreamEntry;

/**
 * @struct BitstreamInfo
 * @brief Public description of a bitstream: the entry without its storage fields.
 *
 * Returned by aaruf_get_bitstreams() and aaruf_read_bitstream(). aaruf_write_bitstream() takes one: there,
 * indexCount, cellRunCount and sourceCount are ignored (the counts of the arrays passed are used), and
 * kBitstreamHasWeakMask is set or cleared by whether a weak mask is passed.
 */
typedef struct BitstreamInfo
{
    uint32_t head;            ///< Head the bitstream corresponds to.
    uint16_t track;           ///< Track the bitstream corresponds to.
    uint8_t  subtrack;        ///< Substep of the track the bitstream corresponds to.
    uint8_t  construction;    ///< How the bitstream was built (\ref BitstreamConstruction).
    uint16_t encoding;        ///< Encoding of the track (\ref FloppyEncoding).
    uint16_t flags;           ///< Bitstream flags (\ref BitstreamFlags).
    uint32_t bitLength;       ///< Number of cells in the bitstream.
    uint64_t nominalCellTime; ///< Nominal duration of a cell, in picoseconds. 0 if unknown.
    uint32_t writeSplice;     ///< Cell where the track's write starts and ends. Valid with kBitstreamHasWriteSplice.
    uint16_t indexCount;      ///< Number of index offsets.
    uint16_t agreement;       ///< Cells identical across the revolutions used, per 10 000. 0xFFFF if unknown.
    uint32_t cellRunCount;    ///< Number of cell time runs.
    uint32_t sourceCount;     ///< Number of sources.
} BitstreamInfo;

/**
 * @struct BitstreamCellRun
 * @brief From firstCell on, cells last cellTime picoseconds. Runs are in increasing order of firstCell.
 */
typedef struct BitstreamCellRun
{
    uint32_t firstCell; ///< First cell of the run.
    uint64_t cellTime;  ///< Duration of each cell of the run, in picoseconds.
} BitstreamCellRun;

/**
 * @struct BitstreamSource
 * @brief The cells from firstCell to lastCell came from that revolution of that flux capture of the same track.
 */
typedef struct BitstreamSource
{
    uint32_t captureIndex; ///< Flux capture of the same head, track and subtrack.
    uint32_t revolution;   ///< Revolution of that capture, counted from 0.
    uint32_t firstCell;    ///< First cell taken from it.
    uint32_t lastCell;     ///< Last cell taken from it.
} BitstreamSource;

/**
 * @struct BitstreamRecord
 * @brief A bitstream written in this session, kept in memory until the image is closed.
 * @internal
 */
typedef struct BitstreamRecord
{
    BitstreamEntry entry;          ///< Entry; payloadOffset and provenance are set when the image is closed.
    uint8_t       *payload;        ///< Serialized streams, as stored in the DataStreamPayloadBlock. Owned.
    uint32_t       payload_length; ///< Length of payload in bytes.
    char          *provenance;     ///< Provenance string, or NULL. Owned.
} BitstreamRecord;

#pragma pack(pop)

#endif  // LIBAARUFORMAT_BITSTREAM_H
