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
 * @file track_layout.h
 * @brief On-disk structures of the floppy track layout block (TKLY) and the public records of its API.
 *
 * The user data DDT addresses sectors linearly. A floppy is addressed by physical track, head and subtrack, and each
 * track holds whatever sector IDs were formatted on it. The track layout records, for every track, its sectors in
 * physical order: the ID field as recorded, the per-sector flags and where the sector's data lives in the DDT.
 *
 * A small table of address mappings gives sectors fixed addresses ("these tracks, heads and sector IDs map to this run
 * of addresses"), either among the user sectors or in the overflow area. Sectors no mapping covers get the next free
 * overflow address, and repeated IDs are twins of the first occurrence.
 *
 * Payload layout (compressed as a whole):
 * @code
 *   TrackLayoutMapping mappings[header.mappings];
 *   TrackLayoutTrack   tracks[header.tracks];     // sorted by head, track and subtrack
 *   TrackLayoutSector  sectors[header.sectors];   // each track's sectors, in physical order
 *   then header.skewTables times:
 *     TrackLayoutSkewTable table;
 *     uint16_t             positions[table.entries];   // zero padded to a multiple of 4 entries
 *   then header.pieceTables times:
 *     TrackLayoutPieceTable table;
 *     TrackLayoutPiece      pieces[table.entries];     // zero padded to a multiple of 2 entries
 *   then header.fillerTables (0 or 1) times:
 *     TrackLayoutFillerTable table;
 *     TrackLayoutFiller      fillers[table.entries];
 * @endcode
 *
 * Every structure is packed and has its fields at naturally aligned offsets, and its size is a multiple of 8, so
 * arrays of them are aligned too; TrackLayoutPiece is 12 bytes, and its tables are padded to keep the next aligned.
 */

#ifndef LIBAARUFORMAT_TRACK_LAYOUT_H
#define LIBAARUFORMAT_TRACK_LAYOUT_H

#include <stdint.h>

#pragma pack(push, 1)

/**
 * @struct TrackLayoutHeader
 * @brief Header of the track layout block (`TKLY`). 56 bytes.
 */
typedef struct TrackLayoutHeader
{
    uint32_t identifier;   ///< BlockType::TrackLayoutBlock ("TKLY").
    uint16_t compression;  ///< CompressionType of the payload (None, Lzma or Zstd).
    uint8_t  mappings;     ///< Number of TrackLayoutMapping entries.
    uint8_t  skewTables;   ///< Number of sector skew tables, after the sectors.
    uint32_t tracks;       ///< Number of TrackLayoutTrack entries.
    uint8_t  pieceTables;  ///< Number of piece tables, after the skew tables.
    uint8_t  fillerTables; ///< 1 if a filler table follows the piece tables, else 0.
    uint16_t reserved3;    ///< Must be 0.
    uint64_t sectors;      ///< Number of TrackLayoutSector entries.
    uint64_t cmpLength;    ///< Compressed payload length (includes LZMA properties when Lzma).
    uint64_t length;       ///< Uncompressed payload length.
    uint64_t cmpCrc64;     ///< CRC64-ECMA of the compressed payload.
    uint64_t crc64;        ///< CRC64-ECMA of the uncompressed payload.
} TrackLayoutHeader;

/**
 * @struct TrackLayoutMapping
 * @brief An address mapping: gives the sectors of a range of tracks and heads fixed addresses. 32 bytes.
 *
 * Also the public type taken and returned by aaruf_set_floppy_mappings() and aaruf_get_floppy_mappings().
 * @code
 *   ordinal = order == Interleaved     ? (track - firstCylinder) * heads + (head - firstHead)
 *           : order == SidesSequential ? (head - firstHead) * cylinders + (track - firstCylinder)
 *           : as SidesSequential (SidesSerpentine), but odd heads count from lastCylinder down
 *   address = firstLba + ordinal * sectorsPerTrack + position(idSector - firstSectorId)
 * @endcode
 * position(n) is n, or entry n of the mapping's skew table: soft-interleaved formats (Apple II DOS 3.3 and ProDOS,
 * CP/M) number the sectors of a track in an order that is not their ID order, and some formats leave gaps among their
 * sector IDs.
 * In the User region the address is the LBA. In the Overflow region it is relative to the overflow area, and the
 * ordinary API reads it as LBA (user sectors + address).
 *
 * A mapping with the kFloppyMappingPieces flag gives addresses to logical sectors instead, of sectorSize bytes each:
 * a cylinder has sectorsPerTrack times its heads of them, the logical sector at position p of a cylinder having
 * address firstLba + cylinder * sectorsPerTrack * heads + p, and its piece table says which physical sector holds each
 * one (see TrackLayoutPiece). Such a mapping is Interleaved, and its sizeCode and firstSectorId are 0.
 *
 * A mapping with the kFloppyMappingStream flag cuts logical sectors of sectorSize bytes from a byte stream instead, as
 * 2MGUI does: each track it covers has one stream sector, of ID firstSectorId and size code sizeCode (up to 8), whose
 * first streamBytes bytes are the track's part of the stream, in cylinder order, every head of a cylinder before the
 * next (Interleaved); sectorsPerTrack is 1. Its skewTable is the stream's number: the Stream mappings of one number,
 * by their first cylinder, are zones of one stream, with the same region, firstLba, sectorSize and heads, and
 * cylinders apart. The stream's addresses start at firstLba and count its whole logical sectors; a logical sector can
 * cross tracks and zones, and a last partial one has no address. The stream sectors themselves are stored whole at
 * loose overflow addresses, and the logical sectors are read from them; they cannot be written by address.
 */
typedef struct TrackLayoutMapping
{
    uint64_t firstLba;         ///< First address, relative to the mapping's region.
    uint32_t sectorSize;       ///< Bytes of user data of each sector, without tags.
    uint16_t firstCylinder;    ///< First physical track covered.
    uint16_t lastCylinder;     ///< Last physical track covered.
    uint8_t  firstHead;        ///< First head covered.
    uint8_t  lastHead;         ///< Last head covered.
    uint16_t sectorsPerTrack;  ///< Sector IDs per track the mapping covers.
    uint16_t firstSectorId;    ///< Sector ID of the first sector: 1 for IBM, 0 for Apple and Amiga, or any other.
    uint8_t  region;           ///< FloppyMappingRegion.
    uint8_t  order;            ///< FloppyTrackOrder.
    uint8_t  sizeCode;         ///< Expected N (size code) of the sectors.
    uint8_t  skewTable;        ///< Sector skew table (1-based), 0 for none: see TrackLayoutSkewTable. Piece table
                               ///< (1-based, not 0) when flags has kFloppyMappingPieces: see TrackLayoutPiece.
                               ///< Stream number (1-based, not 0) when flags has kFloppyMappingStream.
    uint8_t  flags;            ///< FloppyMappingFlags.
    uint8_t  reserved0;        ///< Must be 0.
    uint16_t streamBytes;      ///< Stream mapping: bytes of each track's stream sector in the stream; else 0.
    uint16_t reserved1;        ///< Must be 0.
} TrackLayoutMapping;

/**
 * @struct TrackLayoutSkewTable
 * @brief Header of a sector skew table: the position in its track of each sector ID of a mapping. 8 bytes.
 *
 * Followed by `entries` uint16_t positions (entry n for sector ID firstSectorId + n), zero padded to a multiple of 4
 * entries. An entry may be AARUF_FLOPPY_SKEW_NO_SECTOR, for a sector ID the format does not have (as IDs 1 to 4 and 9
 * of five sectors): the other entries are a permutation of 0..positions-1. A mapping that uses a table has as many
 * sectors per track as the table has positions, and covers the sector IDs of the entries that are not
 * AARUF_FLOPPY_SKEW_NO_SECTOR.
 */
/** Entry of a sector skew table for a sector ID the format does not have. */
#define AARUF_FLOPPY_SKEW_NO_SECTOR 0xFFFF

typedef struct TrackLayoutSkewTable
{
    uint16_t entries;    ///< Number of positions.
    uint16_t reserved0;  ///< Must be 0.
    uint32_t reserved1;  ///< Must be 0.
} TrackLayoutSkewTable;

/**
 * @struct TrackLayoutPieceTable
 * @brief Header of a piece table: where the physical sectors of a Pieces mapping put their logical sectors. 8 bytes.
 *
 * Followed by `entries` TrackLayoutPiece, zero padded to a multiple of 2 entries. A mapping with the
 * kFloppyMappingPieces flag names its table in TrackLayoutMapping.skewTable.
 */
typedef struct TrackLayoutPieceTable
{
    uint16_t entries;    ///< Number of pieces; 0 for a table number not used.
    uint16_t reserved0;  ///< Must be 0.
    uint32_t reserved1;  ///< Must be 0.
} TrackLayoutPieceTable;

/**
 * @struct TrackLayoutPiece
 * @brief One entry of a piece table. 12 bytes.
 *
 * Also the public type taken and returned by aaruf_set_floppy_piece_table() and aaruf_get_floppy_piece_table().
 * Positions count the logical sectors of a cylinder of the mapping, sectorsPerTrack times its number of heads.
 * A Sector piece says that the physical sector of ID sectorId and size code sizeCode, on physical head
 * firstHead + head of every cylinder the mapping covers, holds the logical sectors at positions firstPosition to
 * firstPosition + count - 1. Its size divided by the mapping's sectorSize is skip + count: the first skip logical
 * sectors of its data belong to no position (filler, as the half of a 2M sector that an alias position stands for),
 * and are kept whole at a loose overflow address the filler table links to the sector (see TrackLayoutFiller); the
 * next count are the positions'. An Alias piece says that the
 * positions firstPosition to firstPosition + count - 1 read the data of the positions source to source + count - 1 of
 * the same cylinder, which Sector pieces hold; they have no physical sector. Positions no piece covers are logical
 * sectors no physical sector holds.
 */
typedef struct TrackLayoutPiece
{
    uint8_t  kind;           ///< FloppyPieceKind.
    uint8_t  head;           ///< Sector: physical head, relative to the mapping's firstHead. Alias: 0.
    uint16_t sectorId;       ///< Sector: sector number (R) of the ID. Alias: 0.
    uint8_t  sizeCode;       ///< Sector: size code (N) of the ID. Alias: 0.
    uint8_t  skip;           ///< Sector: logical sectors at the start of its data that belong to no position. Alias: 0.
    uint16_t firstPosition;  ///< First position, in the cylinder, of the logical sectors.
    uint16_t count;          ///< Number of logical sectors.
    uint16_t source;         ///< Alias: first position it reads. Sector: 0.
} TrackLayoutPiece;

/**
 * @struct TrackLayoutFillerTable
 * @brief Header of the filler table. 8 bytes.
 *
 * Followed by `entries` TrackLayoutFiller. Present only when an image has sectors whose piece skips logical sectors.
 */
typedef struct TrackLayoutFillerTable
{
    uint32_t entries;   ///< Number of fillers.
    uint32_t reserved;  ///< Must be 0.
} TrackLayoutFillerTable;

/**
 * @struct TrackLayoutFiller
 * @brief Where the filler of a sector is: the bytes of a Sector piece's data before its logical sectors. 16 bytes.
 *
 * The filler is stored as a sector of its own, with the sector's status, at a loose overflow address that no record
 * lists and that belongs to the sector's track.
 */
typedef struct TrackLayoutFiller
{
    uint64_t sector;  ///< Internal DDT index of the sector's record (its first logical sector).
    uint64_t filler;  ///< Internal DDT index of the loose overflow address holding the filler.
} TrackLayoutFiller;

/**
 * @struct TrackLayoutTrack
 * @brief One physical track. 32 bytes.
 */
typedef struct TrackLayoutTrack
{
    uint64_t firstSector;   ///< Index of the track's first TrackLayoutSector.
    uint32_t head;          ///< Physical head.
    uint16_t track;         ///< Physical track (cylinder, or whole step).
    uint8_t  subtrack;      ///< Quarter or half step, 0 normally.
    uint8_t  reserved0;     ///< Must be 0.
    uint16_t encoding;      ///< FloppyEncoding.
    uint16_t flags;         ///< FloppyTrackFlags.
    uint16_t sectorCount;   ///< Number of TrackLayoutSector entries of the track.
    uint16_t dataRateKbps;  ///< Controller data rate in kbit/s (FM SD 125, MFM DD 250, HD 500…); 0 = unknown.
    uint16_t rpm;           ///< Rotation speed; 0 = unknown.
    uint16_t reserved1;     ///< Must be 0.
    uint32_t reserved2;     ///< Must be 0.
} TrackLayoutTrack;

/**
 * @struct TrackLayoutSector
 * @brief One physical sector of a track, in physical order. 32 bytes.
 */
typedef struct TrackLayoutSector
{
    uint64_t ddtIndex;       ///< Internal DDT index (negative offset applied); UINT64_MAX = no data field.
    uint32_t bitOffset;      ///< ID field, in cells from the index in the track's bitstream; 0 = unknown.
    uint32_t dataBitOffset;  ///< Data field, same reference; 0 = unknown.
    uint16_t idCylinder;     ///< Cylinder of the ID field as recorded.
    uint16_t idSector;       ///< Sector number (R) of the ID field.
    uint16_t twinIndex;      ///< 0 = the DDT entry itself, n = twin #n.
    uint16_t flags;          ///< FloppySectorFlags.
    uint8_t  idHead;         ///< Head of the ID field as recorded.
    uint8_t  idSizeCode;     ///< Size code (N) of the ID field as recorded.
    uint8_t  idFormat;       ///< Extra ID byte of the encoding (Sony GCR format byte, Amiga format byte), else 0.
    uint8_t  reserved0;      ///< Must be 0.
    uint16_t encoding;       ///< FloppyEncoding of the sector; 0 = the track's. Set only on Mixed tracks.
    uint16_t dataOnMedium;   ///< Bytes of the data, from its start, on the medium; 0 = all of them.
} TrackLayoutSector;

/**
 * @struct FloppyTrackInfo
 * @brief A physical track as the API takes and returns it. 24 bytes.
 */
typedef struct FloppyTrackInfo
{
    uint32_t head;          ///< Physical head.
    uint16_t track;         ///< Physical track.
    uint8_t  subtrack;      ///< Quarter or half step, 0 normally.
    uint8_t  reserved0;     ///< Must be 0.
    uint16_t encoding;      ///< FloppyEncoding.
    uint16_t flags;         ///< FloppyTrackFlags.
    uint16_t sectorCount;   ///< Number of sectors; output only, writes take the count as a parameter.
    uint16_t dataRateKbps;  ///< Controller data rate in kbit/s; 0 = unknown.
    uint16_t rpm;           ///< Rotation speed; 0 = unknown.
    uint16_t reserved1;     ///< Must be 0.
    uint32_t reserved2;     ///< Must be 0.
} FloppyTrackInfo;

/**
 * @struct FloppySectorInfo
 * @brief A physical sector as the API takes and returns it. 48 bytes.
 */
typedef struct FloppySectorInfo
{
    uint64_t sectorAddress;  ///< Address for the ordinary API, overflow ones included; output only.
    uint32_t length;         ///< Bytes of data (long length for the _long functions); 0 = no data.
    uint32_t offset;         ///< Offset of the sector's data in the track buffer (whole-track functions only).
    uint32_t bitOffset;      ///< ID field, in cells from the index; 0 = unknown.
    uint32_t dataBitOffset;  ///< Data field, in cells from the index; 0 = unknown.
    uint32_t twinIndex;      ///< 0 = the DDT entry itself, n = twin #n; output only.
    uint16_t idCylinder;     ///< Cylinder of the ID field as recorded.
    uint16_t idSector;       ///< Sector number (R) of the ID field.
    uint16_t flags;          ///< FloppySectorFlags.
    uint16_t encoding;       ///< FloppyEncoding of the sector; 0 = the track's.
    uint8_t  idHead;         ///< Head of the ID field as recorded.
    uint8_t  idSizeCode;     ///< Size code (N) of the ID field as recorded.
    uint8_t  idFormat;       ///< Extra ID byte of the encoding, else 0.
    uint8_t  status;         ///< SectorStatus (twin #0's real one, never SectorStatusTwin).
    uint8_t  addressKind;    ///< FloppyAddressKind; output only.
    uint8_t  reserved0;      ///< Must be 0.
    uint16_t dataOnMedium;   ///< Bytes of the data, from its start, on the medium; 0 = all of them.
    uint8_t  reserved[4];    ///< Must be 0.
} FloppySectorInfo;

#pragma pack(pop)

#endif  // LIBAARUFORMAT_TRACK_LAYOUT_H
