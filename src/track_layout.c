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
 * @file track_layout.c
 * @brief Floppy track layout: the physical tracks of a floppy, their sectors in physical order, and the address
 *        mappings that place them in the user data DDT.
 *
 * Every physical sector with a data field gets a DDT slot: the address a mapping gives it, a twin of that address
 * when its ID repeats on the track, or the next loose overflow address. Data, compression, deduplication, erasure
 * coding and checkpoints stay in the ordinary sector paths: this file only decides the addresses and keeps the
 * records, which are written as a single track layout block (TKLY) when the image is closed.
 */

#include <inttypes.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <aaruformat.h>
#include "erasure_internal.h"
#include "internal.h"
#include "log.h"
#include "uthash.h"

/* The structures are shared with other languages: their sizes and offsets are part of the API (C99 has no
 * static_assert, so a wrong size makes an array of negative size). */
#define TL_CHECK(name, condition) typedef char tl_check_##name[(condition) ? 1 : -1]

TL_CHECK(header_size, sizeof(TrackLayoutHeader) == 56);
TL_CHECK(mapping_size, sizeof(TrackLayoutMapping) == 32);
TL_CHECK(mapping_region, offsetof(TrackLayoutMapping, region) == 22);
TL_CHECK(mapping_skew_table, offsetof(TrackLayoutMapping, skewTable) == 25);
TL_CHECK(mapping_flags, offsetof(TrackLayoutMapping, flags) == 26);
TL_CHECK(mapping_stream_bytes, offsetof(TrackLayoutMapping, streamBytes) == 28);
TL_CHECK(skew_table_size, sizeof(TrackLayoutSkewTable) == 8);
TL_CHECK(track_size, sizeof(TrackLayoutTrack) == 32);
TL_CHECK(track_encoding, offsetof(TrackLayoutTrack, encoding) == 16);
TL_CHECK(sector_size, sizeof(TrackLayoutSector) == 32);
TL_CHECK(sector_encoding, offsetof(TrackLayoutSector, encoding) == 28);
TL_CHECK(track_info_size, sizeof(FloppyTrackInfo) == 24);
TL_CHECK(track_info_encoding, offsetof(FloppyTrackInfo, encoding) == 8);
TL_CHECK(sector_info_size, sizeof(FloppySectorInfo) == 48);
TL_CHECK(sector_info_id_cylinder, offsetof(FloppySectorInfo, idCylinder) == 28);
TL_CHECK(sector_info_address_kind, offsetof(FloppySectorInfo, addressKind) == 40);
TL_CHECK(sector_info_data_on_medium, offsetof(FloppySectorInfo, dataOnMedium) == 42);
TL_CHECK(sector_data_on_medium, offsetof(TrackLayoutSector, dataOnMedium) == 30);
TL_CHECK(header_piece_tables, offsetof(TrackLayoutHeader, pieceTables) == 12);
TL_CHECK(header_sectors, offsetof(TrackLayoutHeader, sectors) == 16);
TL_CHECK(piece_table_size, sizeof(TrackLayoutPieceTable) == 8);
TL_CHECK(piece_size, sizeof(TrackLayoutPiece) == 12);
TL_CHECK(piece_skip, offsetof(TrackLayoutPiece, skip) == 5);
TL_CHECK(piece_first_position, offsetof(TrackLayoutPiece, firstPosition) == 6);
TL_CHECK(piece_source, offsetof(TrackLayoutPiece, source) == 10);
TL_CHECK(header_filler_tables, offsetof(TrackLayoutHeader, fillerTables) == 13);
TL_CHECK(filler_table_size, sizeof(TrackLayoutFillerTable) == 8);
TL_CHECK(filler_size, sizeof(TrackLayoutFiller) == 16);

/* ------------------------------------------------------------------------------------------------------------------ */
/* In-memory store                                                                                                    */
/* ------------------------------------------------------------------------------------------------------------------ */

/** Hash key of a physical track. */
uint64_t track_layout_key(uint32_t head, uint16_t track, uint8_t subtrack)
{
    return (uint64_t)head << 24 | (uint64_t)track << 8 | subtrack;
}

/** Finds a physical track, or NULL. */
TrackLayoutTrackEntry *track_layout_find(const aaruformat_context *ctx, uint32_t head, uint16_t track,
                                         uint8_t subtrack)
{
    TrackLayoutTrackEntry *entry = NULL;
    uint64_t               key   = track_layout_key(head, track, subtrack);

    HASH_FIND(hh, ctx->track_layout, &key, sizeof(key), entry);

    return entry;
}

/** Finds a physical track, creating it empty when it does not exist. NULL only when out of memory. */
TrackLayoutTrackEntry *track_layout_get(aaruformat_context *ctx, uint32_t head, uint16_t track, uint8_t subtrack)
{
    TrackLayoutTrackEntry *entry = track_layout_find(ctx, head, track, subtrack);

    if(entry != NULL) return entry;

    entry = calloc(1, sizeof(TrackLayoutTrackEntry));

    if(entry == NULL) return NULL;

    entry->key           = track_layout_key(head, track, subtrack);
    entry->info.head     = head;
    entry->info.track    = track;
    entry->info.subtrack = subtrack;

    HASH_ADD(hh, ctx->track_layout, key, sizeof(entry->key), entry);

    return entry;
}

/** Makes room for at least count sectors in a track. */
bool track_layout_reserve(TrackLayoutTrackEntry *entry, uint32_t count)
{
    if(count <= entry->capacity) return true;

    uint32_t capacity = entry->capacity == 0 ? 16 : entry->capacity;

    while(capacity < count) capacity *= 2;

    TrackLayoutSector *sectors = realloc(entry->sectors, capacity * sizeof(TrackLayoutSector));

    if(sectors == NULL) return false;

    entry->sectors  = sectors;
    entry->capacity = capacity;

    return true;
}

static void track_layout_free_entry(TrackLayoutTrackEntry *entry)
{
    if(entry == NULL) return;

    free(entry->sectors);
    free(entry->loose);
    free(entry);
}

/** Frees a hash of filler links. */
static void tl_free_fillers(TrackLayoutFillerEntry **fillers)
{
    TrackLayoutFillerEntry *link = NULL;
    TrackLayoutFillerEntry *tmp  = NULL;

    HASH_ITER(hh, *fillers, link, tmp)
    {
        HASH_DEL(*fillers, link);
        free(link);
    }

    *fillers = NULL;
}

/** Internal DDT index of the loose address holding a sector's filler, by its record's index; UINT64_MAX if none. */
static uint64_t tl_filler_of(const aaruformat_context *ctx, const uint64_t sector)
{
    TrackLayoutFillerEntry *link = NULL;

    HASH_FIND(hh, ctx->floppy_fillers, &sector, sizeof(sector), link);

    return link == NULL ? UINT64_MAX : link->filler;
}

/** Links a sector, by its record's index, to the loose address holding its filler, replacing any earlier link. */
static bool tl_set_filler(aaruformat_context *ctx, const uint64_t sector, const uint64_t filler)
{
    TrackLayoutFillerEntry *link = NULL;

    HASH_FIND(hh, ctx->floppy_fillers, &sector, sizeof(sector), link);

    if(link == NULL)
    {
        link = calloc(1, sizeof(TrackLayoutFillerEntry));

        if(link == NULL) return false;

        link->sector = sector;
        HASH_ADD(hh, ctx->floppy_fillers, sector, sizeof(link->sector), link);
    }

    link->filler            = filler;
    ctx->dirty_track_layout = true;
    return true;
}

/** Frees the whole track layout and the mappings. */
void free_track_layout(aaruformat_context *ctx)
{
    if(ctx == NULL) return;

    tl_free_fillers(&ctx->floppy_fillers);

    TrackLayoutTrackEntry *entry = NULL;
    TrackLayoutTrackEntry *tmp   = NULL;

    HASH_ITER(hh, ctx->track_layout, entry, tmp)
    {
        HASH_DEL(ctx->track_layout, entry);
        track_layout_free_entry(entry);
    }

    ctx->track_layout = NULL;

    free(ctx->floppy_mappings);
    ctx->floppy_mappings        = NULL;
    ctx->floppy_mapping_count   = 0;
    ctx->floppy_mapped_overflow = 0;
    ctx->floppy_next_loose      = 0;

    for(int i = 0; i < 255; i++)
    {
        free(ctx->floppy_skew_tables[i]);
        ctx->floppy_skew_tables[i]  = NULL;
        ctx->floppy_skew_entries[i] = 0;
        free(ctx->floppy_piece_tables[i]);
        ctx->floppy_piece_tables[i]  = NULL;
        ctx->floppy_piece_entries[i] = 0;
    }
}

/* ------------------------------------------------------------------------------------------------------------------ */
/* Address mappings                                                                                                   */
/* ------------------------------------------------------------------------------------------------------------------ */

static int32_t tl_validate_context(void *context, const bool writing, aaruformat_context **out)
{
    if(context == NULL) return AARUF_ERROR_NOT_AARUFORMAT;

    aaruformat_context *ctx = context;

    if(ctx->magic != AARU_MAGIC) return AARUF_ERROR_NOT_AARUFORMAT;

    if(writing && !ctx->is_writing) return AARUF_READ_ONLY;

    if(ctx->is_tape) return AARUF_ERROR_INCORRECT_MEDIA_TYPE;

    *out = ctx;
    return AARUF_STATUS_OK;
}

/** Number of cylinders a mapping covers: every physical track of its range, or every other one, double stepped. */
static uint64_t tl_mapping_cylinders(const TrackLayoutMapping *mapping)
{
    const uint64_t span = (uint64_t)mapping->lastCylinder - mapping->firstCylinder;

    return (mapping->flags & kFloppyMappingDoubleStep ? span / 2 : span) + 1;
}

/** Whether a mapping covers a physical track: in its range, and on its step when double stepped. */
static bool tl_mapping_covers_track(const TrackLayoutMapping *mapping, const uint16_t track)
{
    if(track < mapping->firstCylinder || track > mapping->lastCylinder) return false;

    return !(mapping->flags & kFloppyMappingDoubleStep) || (track - mapping->firstCylinder) % 2 == 0;
}

/**
 * Cylinder the ID fields of a physical track and head a mapping covers give: the track, or half of it, double stepped;
 * the logical track number, 2 × cylinder + head, when the system numbers its tracks so (E-mu Emulator II); one more
 * when the system counts its tracks from 1.
 */
static uint16_t tl_mapping_id_cylinder(const TrackLayoutMapping *mapping, const uint16_t track, const uint32_t head)
{
    uint16_t cylinder = mapping->flags & kFloppyMappingDoubleStep ? (uint16_t)(track / 2) : track;

    if(mapping->flags & kFloppyMappingIdCylinderIsTrack) cylinder = (uint16_t)(cylinder * 2 + head);

    return mapping->flags & kFloppyMappingIdCylinderFromOne ? (uint16_t)(cylinder + 1) : cylinder;
}

/** Number of tracks a mapping covers. */
static uint64_t tl_mapping_tracks(const TrackLayoutMapping *mapping)
{
    return tl_mapping_cylinders(mapping) * (uint64_t)(mapping->lastHead - mapping->firstHead + 1);
}

/** Number of addresses a mapping produces. */
static uint64_t tl_mapping_sectors(const TrackLayoutMapping *mapping)
{
    return tl_mapping_tracks(mapping) * mapping->sectorsPerTrack;
}

/** True if a mapping places logical sectors through a piece table, which its skewTable names. */
static bool tl_mapping_pieces(const TrackLayoutMapping *mapping)
{
    return (mapping->flags & kFloppyMappingPieces) != 0;
}

/** True if a mapping cuts logical sectors from a byte stream, whose number its skewTable is. */
static bool tl_mapping_stream(const TrackLayoutMapping *mapping)
{
    return (mapping->flags & kFloppyMappingStream) != 0;
}

/** Bytes of its stream a Stream mapping holds: streamBytes of every track it covers. */
static uint64_t tl_stream_mapping_bytes(const TrackLayoutMapping *mapping)
{
    return tl_mapping_tracks(mapping) * mapping->streamBytes;
}

/** The Stream mappings of a stream number, in stream order (by first cylinder); returns how many there are. */
static uint32_t tl_stream_members(const TrackLayoutMapping *mappings, const size_t count, const uint8_t number,
                                  const TrackLayoutMapping **members)
{
    uint32_t found = 0;

    for(size_t i = 0; i < count && found < 255; i++)
    {
        if(!tl_mapping_stream(&mappings[i]) || mappings[i].skewTable != number) continue;

        uint32_t at = found++;

        while(at > 0 && members[at - 1]->firstCylinder > mappings[i].firstCylinder)
        {
            members[at] = members[at - 1];
            at--;
        }

        members[at] = &mappings[i];
    }

    return found;
}

/** Addresses of a stream: its whole logical sectors. */
static uint64_t tl_stream_addresses(const TrackLayoutMapping *const *members, const uint32_t count)
{
    uint64_t bytes = 0;

    for(uint32_t i = 0; i < count; i++) bytes += tl_stream_mapping_bytes(members[i]);

    return count == 0 || members[0]->sectorSize == 0 ? 0 : bytes / members[0]->sectorSize;
}

/**
 * Addresses a mapping adds to its region's run: those of its stream for the first mapping of a stream, none for the
 * others of it, and its sectors for any other mapping.
 */
static uint64_t tl_mapping_addresses(const TrackLayoutMapping *mappings, const size_t count,
                                     const TrackLayoutMapping *mapping)
{
    if(!tl_mapping_stream(mapping)) return tl_mapping_sectors(mapping);

    const TrackLayoutMapping *members[255];
    const uint32_t            found = tl_stream_members(mappings, count, mapping->skewTable, members);

    return found > 0 && members[0] == mapping ? tl_stream_addresses(members, found) : 0;
}

/** Logical sectors of each cylinder of a Pieces mapping: sectorsPerTrack for each of its heads. */
static uint64_t tl_mapping_positions(const TrackLayoutMapping *mapping)
{
    return (uint64_t)mapping->sectorsPerTrack * (uint64_t)(mapping->lastHead - mapping->firstHead + 1);
}

/**
 * Address a mapping gives to a sector, if it covers it. Only subtrack 0 is ever covered, and only when the ID's
 * cylinder and head are the physical ones, unless the mapping's flags say they are not checked: the caller checks.
 */
bool track_layout_mapping_address(const TrackLayoutMapping *mapping, const uint16_t *skew,
                                  const uint16_t skew_entries, const uint32_t head, const uint16_t track,
                                  const uint16_t id_sector, uint64_t *address)
{
    // Sector IDs a mapping covers: one per sector, or one per entry of its skew table, gaps included
    const uint32_t ids = skew != NULL ? skew_entries : mapping->sectorsPerTrack;

    // A Pieces mapping places its sectors through its piece table (see tl_canonical_address()), and the sectors of a
    // Stream mapping have loose addresses
    if(tl_mapping_pieces(mapping) || tl_mapping_stream(mapping)) return false;
    if(!tl_mapping_covers_track(mapping, track)) return false;
    if(head < mapping->firstHead || head > mapping->lastHead) return false;
    if(id_sector < mapping->firstSectorId || (uint32_t)id_sector - mapping->firstSectorId >= ids) return false;

    const uint64_t step      = mapping->flags & kFloppyMappingDoubleStep ? 2 : 1;
    const uint64_t cylinders = tl_mapping_cylinders(mapping);
    const uint64_t heads     = (uint64_t)mapping->lastHead - mapping->firstHead + 1;
    const uint64_t cylinder  = (track - mapping->firstCylinder) / step;
    const uint64_t side      = head - mapping->firstHead;
    uint64_t       ordinal;

    switch(mapping->order)
    {
        case kFloppyTrackOrderSidesSequential:
            ordinal = side * cylinders + cylinder;
            break;
        case kFloppyTrackOrderSidesSerpentine:
            ordinal = side * cylinders + (side % 2 == 1 ? cylinders - 1 - cylinder : cylinder);
            break;
        default:
            ordinal = cylinder * heads + side;
            break;
    }

    // A skew table gives the position in the track of each sector ID, if the format has it
    const uint32_t index    = id_sector - mapping->firstSectorId;
    const uint32_t position = skew != NULL ? skew[index] : index;

    if(position == AARUF_FLOPPY_SKEW_NO_SECTOR) return false;

    *address = mapping->firstLba + ordinal * mapping->sectorsPerTrack + position;
    return true;
}

/**
 * Inverse of track_layout_mapping_address(): the physical track and the sector ID a mapping gives an address. False
 * if the address is outside the mapping.
 */
bool track_layout_mapping_location(const TrackLayoutMapping *mapping, const uint16_t *skew,
                                   const uint16_t skew_entries, const uint64_t address, uint32_t *head,
                                   uint16_t *track, uint16_t *id_sector)
{
    if(tl_mapping_pieces(mapping) || tl_mapping_stream(mapping)) return false;
    if(address < mapping->firstLba || address >= mapping->firstLba + tl_mapping_sectors(mapping)) return false;

    const uint64_t step      = mapping->flags & kFloppyMappingDoubleStep ? 2 : 1;
    const uint64_t cylinders = tl_mapping_cylinders(mapping);
    const uint64_t heads     = (uint64_t)mapping->lastHead - mapping->firstHead + 1;
    const uint64_t relative  = address - mapping->firstLba;
    const uint64_t ordinal   = relative / mapping->sectorsPerTrack;
    uint64_t       cylinder;
    uint64_t       side;

    switch(mapping->order)
    {
        case kFloppyTrackOrderSidesSequential:
            side     = ordinal / cylinders;
            cylinder = ordinal % cylinders;
            break;
        case kFloppyTrackOrderSidesSerpentine:
            side     = ordinal / cylinders;
            cylinder = side % 2 == 1 ? cylinders - 1 - ordinal % cylinders : ordinal % cylinders;
            break;
        default:
            cylinder = ordinal / heads;
            side     = ordinal % heads;
            break;
    }

    *head      = (uint32_t)(mapping->firstHead + side);
    *track     = (uint16_t)(mapping->firstCylinder + cylinder * step);
    // With a skew table, the sector ID is the one whose position this is
    const uint32_t position = (uint32_t)(relative % mapping->sectorsPerTrack);
    uint32_t       index    = position;

    if(skew != NULL)
        for(uint32_t i = 0; i < skew_entries; i++)
            if(skew[i] == position)
            {
                index = i;
                break;
            }

    *id_sector = (uint16_t)(mapping->firstSectorId + index);
    return true;
}

/** Skew table of a mapping and its number of entries, NULL if it has none or the table is not set. */
const uint16_t *track_layout_mapping_skew(const aaruformat_context *ctx, const TrackLayoutMapping *mapping,
                                          uint16_t *entries)
{
    *entries = 0;

    if(mapping->skewTable == 0 || tl_mapping_pieces(mapping) || tl_mapping_stream(mapping)) return NULL;

    *entries = ctx->floppy_skew_entries[mapping->skewTable - 1];
    return ctx->floppy_skew_tables[mapping->skewTable - 1];
}

/**
 * Size of a sector at an address, for one that was not dumped: the sector size of the floppy mapping that covers it,
 * or the image's sector size when none does.
 */
uint32_t track_layout_nominal_size(const aaruformat_context *ctx, const uint64_t sector_address, const bool negative)
{
    if(negative) return ctx->image_info.SectorSize;

    const bool     overflow = sector_address >= ctx->image_info.Sectors;
    const uint64_t relative = overflow ? sector_address - ctx->image_info.Sectors : sector_address;

    for(uint8_t i = 0; i < ctx->floppy_mapping_count; i++)
    {
        const TrackLayoutMapping *mapping = &ctx->floppy_mappings[i];

        if((mapping->region == kFloppyMappingRegionOverflow) != overflow) continue;

        if(relative >= mapping->firstLba &&
           relative - mapping->firstLba <
               tl_mapping_addresses(ctx->floppy_mappings, ctx->floppy_mapping_count, mapping))
            return mapping->sectorSize;
    }

    return ctx->image_info.SectorSize;
}

/** Positions of a skew table: its entries that are not AARUF_FLOPPY_SKEW_NO_SECTOR. */
static uint32_t tl_skew_positions(const uint16_t *table, const uint16_t entries)
{
    uint32_t positions = 0;

    for(uint32_t i = 0; table != NULL && i < entries; i++)
        if(table[i] != AARUF_FLOPPY_SKEW_NO_SECTOR) positions++;

    return positions;
}

/**
 * True if a skew table is valid: at least one position, and its positions (the entries that are not
 * AARUF_FLOPPY_SKEW_NO_SECTOR) a permutation of 0..positions-1.
 */
static bool tl_valid_skew_table(const uint16_t *table, const uint16_t entries)
{
    const uint32_t positions = tl_skew_positions(table, entries);

    if(positions == 0) return false;

    uint8_t *seen = calloc(positions, 1);

    if(seen == NULL) return false;

    bool valid = true;

    for(uint32_t i = 0; i < entries && valid; i++)
    {
        if(table[i] == AARUF_FLOPPY_SKEW_NO_SECTOR) continue;

        if(table[i] >= positions || seen[table[i]])
            valid = false;
        else
            seen[table[i]] = 1;
    }

    free(seen);
    return valid;
}

/** Orders pieces by their first position. */
static int tl_compare_piece_positions(const void *a, const void *b)
{
    const TrackLayoutPiece *pa = a;
    const TrackLayoutPiece *pb = b;

    if(pa->firstPosition != pb->firstPosition) return pa->firstPosition < pb->firstPosition ? -1 : 1;

    return 0;
}

static int tl_compare_u32(const void *a, const void *b)
{
    const uint32_t ua = *(const uint32_t *)a;
    const uint32_t ub = *(const uint32_t *)b;

    return ua < ub ? -1 : ua > ub ? 1 : 0;
}

/** Piece of an array sorted by first position that covers a position, or NULL. */
static const TrackLayoutPiece *tl_sorted_piece_at(const TrackLayoutPiece *sorted, const uint32_t entries,
                                                  const uint32_t position)
{
    // The last piece starting at or before the position, which is the only one that can cover it: none overlap
    uint32_t low  = 0;
    uint32_t high = entries;

    while(low < high)
    {
        const uint32_t middle = low + (high - low) / 2;

        if(sorted[middle].firstPosition <= position)
            low = middle + 1;
        else
            high = middle;
    }

    if(low == 0) return NULL;

    const TrackLayoutPiece *piece = &sorted[low - 1];

    return position - piece->firstPosition < piece->count ? piece : NULL;
}

/**
 * True if a piece table is valid on its own, whatever mapping uses it: at least one piece, known kinds, the fields a
 * kind does not use 0 (an alias skips nothing), counts not 0, positions and sources that fit in 16 bits, size codes up
 * to 7, no position held by two pieces, no two Sector pieces of the same head and sector ID, and every position an
 * Alias reads held by a Sector piece.
 */
static bool tl_valid_piece_table(const TrackLayoutPiece *pieces, const uint32_t entries)
{
    if(pieces == NULL || entries == 0 || entries > UINT16_MAX) return false;

    for(uint32_t i = 0; i < entries; i++)
    {
        const TrackLayoutPiece *piece = &pieces[i];

        if(piece->count == 0) return false;
        if((uint32_t)piece->firstPosition + piece->count - 1 > 0xFFFF) return false;

        switch(piece->kind)
        {
            case kFloppyPieceSector:
                if(piece->sizeCode > 7 || piece->source != 0) return false;
                break;
            case kFloppyPieceAlias:
                if(piece->head != 0 || piece->sectorId != 0 || piece->sizeCode != 0 || piece->skip != 0) return false;
                if((uint32_t)piece->source + piece->count - 1 > 0xFFFF) return false;
                break;
            default:
                return false;
        }
    }

    TrackLayoutPiece *sorted = malloc(entries * sizeof(TrackLayoutPiece));
    uint32_t         *ids    = malloc(entries * sizeof(uint32_t));

    if(sorted == NULL || ids == NULL)
    {
        free(sorted);
        free(ids);
        return false;
    }

    memcpy(sorted, pieces, entries * sizeof(TrackLayoutPiece));
    qsort(sorted, entries, sizeof(TrackLayoutPiece), tl_compare_piece_positions);

    bool     valid      = true;
    uint32_t sector_ids = 0;

    // No position held by two pieces: each one starts after the one before ends
    for(uint32_t i = 1; i < entries && valid; i++)
        if((uint32_t)sorted[i - 1].firstPosition + sorted[i - 1].count > sorted[i].firstPosition) valid = false;

    // No physical sector named twice
    for(uint32_t i = 0; i < entries; i++)
        if(pieces[i].kind == kFloppyPieceSector)
            ids[sector_ids++] = (uint32_t)pieces[i].head << 16 | pieces[i].sectorId;

    qsort(ids, sector_ids, sizeof(uint32_t), tl_compare_u32);

    for(uint32_t i = 1; i < sector_ids && valid; i++)
        if(ids[i] == ids[i - 1]) valid = false;

    // An alias reads positions physical sectors hold: not other aliases, nor positions no piece covers
    for(uint32_t i = 0; i < entries && valid; i++)
    {
        if(pieces[i].kind != kFloppyPieceAlias) continue;

        uint32_t       position = pieces[i].source;
        const uint32_t end      = (uint32_t)pieces[i].source + pieces[i].count;

        while(position < end && valid)
        {
            const TrackLayoutPiece *source = tl_sorted_piece_at(sorted, entries, position);

            if(source == NULL || source->kind != kFloppyPieceSector)
                valid = false;
            else
                position = (uint32_t)source->firstPosition + source->count;
        }
    }

    free(sorted);
    free(ids);
    return valid;
}

/**
 * True if a piece table fits a Pieces mapping that names it: every position, its own and the ones an alias reads, in
 * a cylinder of the mapping; every head one of the mapping's; and every physical sector, of 128 << sizeCode bytes,
 * exactly as many logical sectors of the mapping as its skip and count together.
 */
static bool tl_pieces_fit_mapping(const TrackLayoutMapping *mapping, const TrackLayoutPiece *pieces,
                                  const uint32_t entries)
{
    const uint64_t positions = tl_mapping_positions(mapping);
    const uint32_t heads     = mapping->lastHead - mapping->firstHead + 1U;

    for(uint32_t i = 0; i < entries; i++)
    {
        const TrackLayoutPiece *piece = &pieces[i];

        if((uint64_t)piece->firstPosition + piece->count > positions) return false;

        if(piece->kind == kFloppyPieceAlias)
        {
            if((uint64_t)piece->source + piece->count > positions) return false;
            continue;
        }

        if(piece->head >= heads) return false;
        if(((uint64_t)piece->skip + piece->count) * mapping->sectorSize != 128ULL << piece->sizeCode) return false;
    }

    return true;
}

/** Checks one mapping on its own (rule 2 of the mapping validation). */
static bool tl_mapping_well_formed(const TrackLayoutMapping *mapping)
{
    if(mapping->firstCylinder > mapping->lastCylinder || mapping->firstHead > mapping->lastHead) return false;
    if(mapping->sectorsPerTrack == 0 || mapping->sectorSize == 0) return false;
    if((uint32_t)mapping->firstSectorId + mapping->sectorsPerTrack - 1 > 0xFFFF) return false;
    if(mapping->region > kFloppyMappingRegionOverflow) return false;
    if(mapping->order > kFloppyTrackOrderSidesSerpentine) return false;
    // A stream sector can be of 32 KiB, size code 8, as 2MGUI's on extra density disks
    if(mapping->sizeCode > (tl_mapping_stream(mapping) ? 8 : 7)) return false;

    if(mapping->flags & ~(kFloppyMappingAnyIdCylinder | kFloppyMappingAnyIdHead | kFloppyMappingDoubleStep |
                          kFloppyMappingPieces | kFloppyMappingStream | kFloppyMappingIdCylinderFromOne |
                          kFloppyMappingIdCylinderIsTrack | kFloppyMappingNoIdFields))
        return false;

    // The sectors of a NoIdFields mapping have no ID to check, nor pieces or a stream: it can only be double stepped
    if(mapping->flags & kFloppyMappingNoIdFields && mapping->flags & ~(kFloppyMappingNoIdFields | kFloppyMappingDoubleStep))
        return false;

    // A Stream mapping takes from each track's stream sector, one sector ID, at least a byte and at most all of it,
    // in cylinder order; its skewTable is its stream's number
    if(tl_mapping_stream(mapping))
    {
        if(tl_mapping_pieces(mapping) || mapping->order != kFloppyTrackOrderInterleaved ||
           mapping->sectorsPerTrack != 1 || mapping->skewTable == 0 || mapping->streamBytes == 0 ||
           mapping->streamBytes > 128U << mapping->sizeCode)
            return false;
    }
    else if(mapping->streamBytes != 0)
        return false;

    // A Pieces mapping numbers its cylinders one after the other, its piece table placing the logical sectors of
    // every head of one; the physical sectors take their IDs and sizes from the table
    if(tl_mapping_pieces(mapping) &&
       (mapping->order != kFloppyTrackOrderInterleaved || mapping->sizeCode != 0 || mapping->firstSectorId != 0 ||
        mapping->skewTable == 0))
        return false;

    // Double stepped, the last track is on the step of the first
    if(mapping->flags & kFloppyMappingDoubleStep && (mapping->lastCylinder - mapping->firstCylinder) % 2 != 0)
        return false;

    if(mapping->reserved0 != 0 || mapping->reserved1 != 0) return false;

    // The last address must not overflow 64 bits (a stream has fewer addresses than bytes)
    if(mapping->firstLba >
       UINT64_MAX - (tl_mapping_stream(mapping) ? tl_stream_mapping_bytes(mapping) : tl_mapping_sectors(mapping)))
        return false;

    return true;
}

/** True if two inclusive ranges overlap. */
static bool tl_ranges_overlap(const uint32_t first_a, const uint32_t last_a, const uint32_t first_b,
                              const uint32_t last_b)
{
    return first_a <= last_b && first_b <= last_a;
}

/** True if two mappings cover a physical track in common: double stepped ones cover every other track only. */
static bool tl_tracks_overlap(const TrackLayoutMapping *a, const TrackLayoutMapping *b)
{
    const uint32_t first = a->firstCylinder > b->firstCylinder ? a->firstCylinder : b->firstCylinder;
    const uint32_t last  = a->lastCylinder < b->lastCylinder ? a->lastCylinder : b->lastCylinder;

    // Two tracks of the common range are enough to find one each covers, whatever their steps
    for(uint32_t track = first; track <= last && track <= first + 1; track++)
        if(tl_mapping_covers_track(a, (uint16_t)track) && tl_mapping_covers_track(b, (uint16_t)track)) return true;

    return false;
}

/**
 * Validates a set of mappings (rules 1 to 6 of the mapping validation) and computes the user and overflow sizes it
 * needs: the end of the User run (0 if there is none) and the end of the Overflow run.
 */
static bool tl_validate_mappings(const TrackLayoutMapping *mappings, const size_t count,
                                 uint16_t *const *skew_tables, const uint16_t *skew_entries,
                                 TrackLayoutPiece *const *piece_tables, const uint16_t *piece_entries,
                                 uint64_t *user_end, uint64_t *overflow_end, bool *has_user)
{
    *user_end     = 0;
    *overflow_end = 0;
    *has_user     = false;

    if(count > 255) return false;

    for(size_t i = 0; i < count; i++)
    {
        if(!tl_mapping_well_formed(&mappings[i])) return false;

        // A piece table must exist and fit the mapping
        if(tl_mapping_pieces(&mappings[i]))
        {
            const TrackLayoutPiece *pieces  = piece_tables[mappings[i].skewTable - 1];
            const uint16_t          entries = piece_entries[mappings[i].skewTable - 1];

            if(pieces == NULL || entries == 0 || !tl_pieces_fit_mapping(&mappings[i], pieces, entries)) return false;
        }
        // The zones of a stream: same region, first address, logical sector size and heads, cylinders apart, and at
        // least one logical sector in all
        else if(tl_mapping_stream(&mappings[i]))
        {
            const TrackLayoutMapping *members[255];
            const uint32_t            found = tl_stream_members(mappings, count, mappings[i].skewTable, members);

            if(tl_stream_addresses(members, found) == 0) return false;

            for(uint32_t m = 1; m < found; m++)
            {
                const TrackLayoutMapping *first = members[0];
                const TrackLayoutMapping *zone  = members[m];

                if(zone->region != first->region || zone->firstLba != first->firstLba ||
                   zone->sectorSize != first->sectorSize || zone->firstHead != first->firstHead ||
                   zone->lastHead != first->lastHead || members[m - 1]->lastCylinder >= zone->firstCylinder)
                    return false;
            }

            if(members[0]->firstLba > UINT64_MAX - tl_stream_addresses(members, found)) return false;
        }
        // A skew table must exist, have a position for every sector of the mapping, and its last ID fit in 16 bits
        else if(mappings[i].skewTable != 0)
        {
            const uint16_t entries = skew_entries[mappings[i].skewTable - 1];

            if(tl_skew_positions(skew_tables[mappings[i].skewTable - 1], entries) != mappings[i].sectorsPerTrack)
                return false;

            if((uint32_t)mappings[i].firstSectorId + entries - 1 > 0xFFFF) return false;
        }

        // No (track, head, R) covered twice, whatever the regions
        for(size_t j = 0; j < i; j++)
        {
            const TrackLayoutMapping *a = &mappings[i];
            const TrackLayoutMapping *b = &mappings[j];

            // The sector IDs a mapping spans: its skew table's entries, gaps included; a Pieces mapping spans every
            // sector ID of its tracks and heads
            uint32_t first_a = a->firstSectorId;
            uint32_t first_b = b->firstSectorId;
            const bool skew_a = a->skewTable != 0 && !tl_mapping_pieces(a) && !tl_mapping_stream(a);
            const bool skew_b = b->skewTable != 0 && !tl_mapping_pieces(b) && !tl_mapping_stream(b);
            uint32_t   last_a = first_a + (skew_a ? skew_entries[a->skewTable - 1] : a->sectorsPerTrack) - 1;
            uint32_t   last_b = first_b + (skew_b ? skew_entries[b->skewTable - 1] : b->sectorsPerTrack) - 1;

            if(tl_mapping_pieces(a))
            {
                first_a = 0;
                last_a  = 0xFFFF;
            }

            if(tl_mapping_pieces(b))
            {
                first_b = 0;
                last_b  = 0xFFFF;
            }

            if(tl_tracks_overlap(a, b) &&
               tl_ranges_overlap(a->firstHead, a->lastHead, b->firstHead, b->lastHead) &&
               tl_ranges_overlap(first_a, last_a, first_b, last_b))
                return false;
        }
    }

    // Addresses each mapping adds to its region's run, a stream's counted once
    uint64_t addresses[255];

    for(size_t i = 0; i < count; i++) addresses[i] = tl_mapping_addresses(mappings, count, &mappings[i]);

    // Within each region the addresses form one run from 0, with no gap and no overlap: following the mappings by
    // their first address, each one must start where the previous one ends
    for(uint8_t region = kFloppyMappingRegionUser; region <= kFloppyMappingRegionOverflow; region++)
    {
        uint64_t end     = 0;
        size_t   reached = 0;

        for(;;)
        {
            const TrackLayoutMapping *next = NULL;

            // The zones of a stream after its first add no addresses: the first holds the stream's
            for(size_t i = 0; i < count; i++)
                if(mappings[i].region == region && mappings[i].firstLba == end && addresses[i] > 0)
                {
                    if(next != NULL) return false;  // Two mappings start at the same address

                    next = &mappings[i];
                }

            if(next == NULL) break;

            end += addresses[next - mappings];
            reached++;
        }

        // A mapping of this region the run from address 0 does not reach leaves a gap or overlaps another one
        size_t in_region = 0;

        for(size_t i = 0; i < count; i++)
            if(mappings[i].region == region && addresses[i] > 0) in_region++;

        if(reached != in_region) return false;

        if(region == kFloppyMappingRegionUser)
        {
            *user_end = end;
            *has_user = in_region > 0;
        }
        else
            *overflow_end = end;
    }

    return true;
}

/** True if no sector has been written to the image yet. */
static bool tl_nothing_written(const aaruformat_context *ctx)
{
    if(ctx->track_layout != NULL) return false;

    if(ctx->no_user_data_ddt) return true;

    // A multi-level DDT gets its secondary tables when sectors are written; a single-level one has only the table
    if(ctx->user_data_ddt_header.tableShift != 0 && ctx->write_secondary_ddts != NULL) return false;

    for(uint64_t i = 0; ctx->user_data_ddt2 != NULL && i < ctx->user_data_ddt_header.entries; i++)
        if(ctx->user_data_ddt2[i] != 0) return false;

    return true;
}

/** True if no sector has been written to the image yet, for functions outside the track layout. */
bool track_layout_nothing_written(const aaruformat_context *ctx) { return tl_nothing_written(ctx); }

/**
 * The user and overflow sizes the mappings set need: the end of their User run (0 if there is none) and the end of
 * their Overflow run. Both are 0 when no mappings are set.
 */
void track_layout_mapped_ends(const aaruformat_context *ctx, uint64_t *user_end, uint64_t *overflow_end)
{
    bool has_user = false;

    *user_end     = 0;
    *overflow_end = 0;

    if(ctx->floppy_mapping_count == 0) return;

    if(!tl_validate_mappings(ctx->floppy_mappings, ctx->floppy_mapping_count, ctx->floppy_skew_tables,
                             ctx->floppy_skew_entries, ctx->floppy_piece_tables, ctx->floppy_piece_entries, user_end,
                             overflow_end, &has_user))
    {
        *user_end     = 0;
        *overflow_end = ctx->floppy_mapped_overflow;
    }
}

/**
 * @brief Sets the address mappings of a floppy image.
 *
 * A mapping gives the sectors of a range of tracks and heads fixed addresses, among the user sectors or in the
 * overflow area. The set is validated as a whole, and rejected without changing anything, unless:
 * - it has at most 255 mappings (none clears them);
 * - every mapping is well formed: ranges in order, sizes not zero, the last sector ID fits in 16 bits, known region
 *   and order, a size code up to 7, known flags, reserved bytes 0, and addresses that fit in 64 bits;
 * - no (track, head, sector ID) is covered by two mappings, a Pieces mapping covering every sector ID of its tracks
 *   and heads;
 * - within each region the addresses form one run from 0, without gaps or overlaps;
 * - a mapping with a skew table names one that is set, with a position for each of its sectors per track;
 * - a Pieces mapping (kFloppyMappingPieces) is Interleaved, has sizeCode and firstSectorId 0, and names a piece table
 *   that is set and fits it (see aaruf_set_floppy_piece_table()).
 *
 * The mappings can only be set before any sector is written, as changing them would move sectors already written;
 * setting the same mappings again is accepted at any time. They set the number of user sectors to the end of the User
 * run (when there is one) and the overflow area to at least the end of the Overflow run. Sectors no mapping covers
 * take overflow addresses after that run, and the overflow area grows to hold them.
 *
 * @param context Image context, in write mode.
 * @param mappings The mappings; may be NULL when count is 0.
 * @param count Number of mappings.
 * @retval AARUF_STATUS_OK The mappings are set.
 * @retval AARUF_ERROR_INVALID_FLOPPY_MAPPING The mappings are invalid, or differ from the ones set and sectors have
 *         already been written.
 * @retval AARUF_ERROR_NOT_AARUFORMAT, AARUF_READ_ONLY, AARUF_ERROR_INCORRECT_MEDIA_TYPE Bad context.
 * @retval AARUF_ERROR_SECTOR_OUT_OF_BOUNDS The DDT is multi-level and would need another size.
 * @retval AARUF_ERROR_NOT_ENOUGH_MEMORY Out of memory.
 */
AARU_EXPORT int32_t AARU_CALL aaruf_set_floppy_mappings(void *context, const TrackLayoutMapping *mappings,
                                                        const size_t count)
{
    TRACE("Entering aaruf_set_floppy_mappings(%p, %p, %zu)", context, (const void *)mappings, count);

    aaruformat_context *ctx = NULL;
    int32_t             res = tl_validate_context(context, true, &ctx);

    if(res != AARUF_STATUS_OK) return res;

    if(count > 0 && mappings == NULL) return AARUF_ERROR_INVALID_FLOPPY_MAPPING;

    // The same mappings again change nothing, so they are accepted at any time (e.g. by a resumed writer)
    if(count == ctx->floppy_mapping_count &&
       (count == 0 || memcmp(mappings, ctx->floppy_mappings, count * sizeof(TrackLayoutMapping)) == 0))
        return AARUF_STATUS_OK;

    uint64_t user_end     = 0;
    uint64_t overflow_end = 0;
    bool     has_user     = false;

    if(!tl_validate_mappings(mappings, count, ctx->floppy_skew_tables, ctx->floppy_skew_entries,
                             ctx->floppy_piece_tables, ctx->floppy_piece_entries, &user_end, &overflow_end, &has_user))
    {
        FATAL("Invalid floppy address mappings");
        TRACE("Exiting aaruf_set_floppy_mappings() = AARUF_ERROR_INVALID_FLOPPY_MAPPING");
        return AARUF_ERROR_INVALID_FLOPPY_MAPPING;
    }

    if(!tl_nothing_written(ctx))
    {
        FATAL("Floppy address mappings cannot change once sectors have been written");
        TRACE("Exiting aaruf_set_floppy_mappings() = AARUF_ERROR_INVALID_FLOPPY_MAPPING");
        return AARUF_ERROR_INVALID_FLOPPY_MAPPING;
    }

    TrackLayoutMapping *copy = NULL;

    if(count > 0)
    {
        copy = malloc(count * sizeof(TrackLayoutMapping));

        if(copy == NULL) return AARUF_ERROR_NOT_ENOUGH_MEMORY;

        memcpy(copy, mappings, count * sizeof(TrackLayoutMapping));
    }

    // Size the image from the mappings: nothing has been written, so nothing moves
    if(count > 0)
    {
        const uint64_t user     = has_user ? user_end : ctx->no_user_data_ddt ? 0 : ctx->image_info.Sectors;
        const uint64_t current  = ctx->no_user_data_ddt ? 0 : ctx->user_data_ddt_header.overflow;
        const uint64_t overflow = overflow_end > current ? overflow_end : current;

        res = ddt_resize_v2(ctx, user, overflow);

        if(res != AARUF_STATUS_OK)
        {
            free(copy);
            TRACE("Exiting aaruf_set_floppy_mappings() = %d", res);
            return res;
        }
    }

    free(ctx->floppy_mappings);
    ctx->floppy_mappings        = copy;
    ctx->floppy_mapping_count   = (uint8_t)count;
    ctx->floppy_mapped_overflow = overflow_end;
    ctx->floppy_next_loose      = overflow_end;
    ctx->dirty_track_layout     = true;

    TRACE("Exiting aaruf_set_floppy_mappings() = AARUF_STATUS_OK");
    return AARUF_STATUS_OK;
}

/**
 * @brief Gets the address mappings of a floppy image.
 *
 * @param context Image context.
 * @param mappings Buffer for the mappings, or NULL to query how many there are.
 * @param count In: entries the buffer holds. Out: number of mappings.
 * @retval AARUF_STATUS_OK The mappings were copied (count 0 means there are none).
 * @retval AARUF_ERROR_BUFFER_TOO_SMALL The buffer is NULL or too small; count holds the number needed.
 * @retval AARUF_ERROR_NOT_AARUFORMAT Bad context.
 */
AARU_EXPORT int32_t AARU_CALL aaruf_get_floppy_mappings(const void *context, TrackLayoutMapping *mappings,
                                                        size_t *count)
{
    TRACE("Entering aaruf_get_floppy_mappings(%p, %p, %p)", context, (void *)mappings, (void *)count);

    if(count == NULL) return AARUF_ERROR_BUFFER_TOO_SMALL;

    aaruformat_context *ctx = NULL;
    int32_t             res = tl_validate_context((void *)context, false, &ctx);

    if(res != AARUF_STATUS_OK) return res;

    const size_t needed = ctx->floppy_mapping_count;

    if(needed == 0)
    {
        *count = 0;
        return AARUF_STATUS_OK;
    }

    if(mappings == NULL || *count < needed)
    {
        *count = needed;
        return AARUF_ERROR_BUFFER_TOO_SMALL;
    }

    memcpy(mappings, ctx->floppy_mappings, needed * sizeof(TrackLayoutMapping));
    *count = needed;

    return AARUF_STATUS_OK;
}

/**
 * @brief Sets a sector skew table, for mappings of soft-interleaved formats.
 *
 * Entry n is the position in its track of sector ID firstSectorId + n of the mappings that use the table
 * (TrackLayoutMapping.skewTable), so their addresses follow that order instead of the IDs': Apple II DOS 3.3 and
 * ProDOS, or CP/M, number the sectors of a track this way. An entry may be AARUF_FLOPPY_SKEW_NO_SECTOR for a sector ID
 * the format does not have, as formats that leave gaps among their IDs; the other entries, the table's positions,
 * must be a permutation of 0..positions-1, and a mapping that uses the table must have as many sectors per track as
 * the table has positions. Like the mappings, tables can only be set before any
 * sector is written, and setting the same table again is accepted at any time. Set the tables before the mappings that
 * use them.
 *
 * @param context Image context, in write mode.
 * @param table Table number, 1 to 255.
 * @param entries Positions, one per sector ID.
 * @param count Number of entries, 1 to 65535.
 * @retval AARUF_STATUS_OK The table is set.
 * @retval AARUF_ERROR_INVALID_FLOPPY_MAPPING The table is invalid, or differs from the one set and sectors have
 *         already been written.
 */
AARU_EXPORT int32_t AARU_CALL aaruf_set_floppy_skew_table(void *context, const uint8_t table, const uint16_t *entries,
                                                          const size_t count)
{
    aaruformat_context *ctx = NULL;
    int32_t             res = tl_validate_context(context, true, &ctx);

    if(res != AARUF_STATUS_OK) return res;

    if(table == 0 || entries == NULL || count == 0 || count > UINT16_MAX) return AARUF_ERROR_INVALID_FLOPPY_MAPPING;

    // The same table again changes nothing
    if(ctx->floppy_skew_entries[table - 1] == count &&
       memcmp(ctx->floppy_skew_tables[table - 1], entries, count * sizeof(uint16_t)) == 0)
        return AARUF_STATUS_OK;

    if(!tl_valid_skew_table(entries, (uint16_t)count) || !tl_nothing_written(ctx))
    {
        FATAL("Invalid floppy skew table, or sectors were already written");
        return AARUF_ERROR_INVALID_FLOPPY_MAPPING;
    }

    uint16_t *copy = malloc(count * sizeof(uint16_t));

    if(copy == NULL) return AARUF_ERROR_NOT_ENOUGH_MEMORY;

    memcpy(copy, entries, count * sizeof(uint16_t));
    free(ctx->floppy_skew_tables[table - 1]);
    ctx->floppy_skew_tables[table - 1]  = copy;
    ctx->floppy_skew_entries[table - 1] = (uint16_t)count;
    ctx->dirty_track_layout             = true;

    return AARUF_STATUS_OK;
}

/**
 * @brief Gets a sector skew table.
 *
 * @param context Image context.
 * @param table Table number, 1 to 255.
 * @param entries Buffer for the positions, or NULL to query how many there are.
 * @param count In: entries the buffer holds. Out: number of entries (0 if the table is not set).
 * @retval AARUF_STATUS_OK The table was copied (count 0 means it is not set).
 * @retval AARUF_ERROR_BUFFER_TOO_SMALL The buffer is NULL or too small; count holds the number needed.
 */
AARU_EXPORT int32_t AARU_CALL aaruf_get_floppy_skew_table(const void *context, const uint8_t table,
                                                          uint16_t *entries, size_t *count)
{
    if(count == NULL) return AARUF_ERROR_BUFFER_TOO_SMALL;

    aaruformat_context *ctx = NULL;
    int32_t             res = tl_validate_context((void *)context, false, &ctx);

    if(res != AARUF_STATUS_OK) return res;

    const size_t needed = table == 0 ? 0 : ctx->floppy_skew_entries[table - 1];

    if(needed == 0)
    {
        *count = 0;
        return AARUF_STATUS_OK;
    }

    if(entries == NULL || *count < needed)
    {
        *count = needed;
        return AARUF_ERROR_BUFFER_TOO_SMALL;
    }

    memcpy(entries, ctx->floppy_skew_tables[table - 1], needed * sizeof(uint16_t));
    *count = needed;

    return AARUF_STATUS_OK;
}

/**
 * @brief Sets a piece table, for mappings with the kFloppyMappingPieces flag.
 *
 * Formats such as IBM XDF or 2M put sectors of several sizes on a track, some of them holding logical sectors of the
 * other head's logical track, and their systems see the disk as a sequence of logical sectors (LBAs), each physical
 * sector holding several consecutive ones. A Pieces mapping gives addresses to those logical sectors, and its piece
 * table (TrackLayoutMapping.skewTable) says which physical sector of every cylinder holds each of them: a Sector
 * piece places a physical sector (head relative to the mapping's first, sector ID and size code) at count consecutive
 * positions of the cylinder; an Alias piece makes positions read the data of others of the same cylinder, as the
 * second FAT of XDF reads as the first; positions no piece covers have no physical sector.
 *
 * A Sector piece may skip logical sectors at the start of its physical sector, as 2M does where the position the
 * start of a sector would hold is an alias: those bytes, the filler, belong to no address of the mapping, and are kept
 * whole at a loose overflow address of the sector's track, which the track layout block's filler table links to the
 * sector, so the physical sector reads back as it was written.
 *
 * The table is rejected without changing anything unless every piece has a known kind, the fields its kind does not
 * use 0 (an alias skips nothing), a count not 0, positions and sources that fit in 16 bits and a size code up to 7; no
 * position is held by two pieces; no two Sector pieces name the same head and sector ID; and every position an alias
 * reads is held by a Sector piece. A mapping that names the table must also hold every position of it in a cylinder
 * (sectorsPerTrack times its heads), every head among its own, and a whole number of its logical sectors in each
 * physical sector, as many as the piece's skip and count together: replacing a table those mappings would refuse is
 * rejected too. Like the skew tables, piece tables can only be set before any sector is written, and setting the same
 * table again is accepted at any time. Set the tables before the mappings that use them.
 *
 * @param context Image context, in write mode.
 * @param table Table number, 1 to 255.
 * @param pieces The pieces, in any order.
 * @param count Number of pieces, 1 to 65535.
 * @retval AARUF_STATUS_OK The table is set.
 * @retval AARUF_ERROR_INVALID_FLOPPY_MAPPING The table is invalid, does not fit a mapping that uses it, or differs from
 *         the one set and sectors have already been written.
 * @retval AARUF_ERROR_NOT_AARUFORMAT, AARUF_READ_ONLY, AARUF_ERROR_INCORRECT_MEDIA_TYPE Bad context.
 * @retval AARUF_ERROR_NOT_ENOUGH_MEMORY Out of memory.
 */
AARU_EXPORT int32_t AARU_CALL aaruf_set_floppy_piece_table(void *context, const uint8_t table,
                                                           const TrackLayoutPiece *pieces, const size_t count)
{
    TRACE("Entering aaruf_set_floppy_piece_table(%p, %u, %p, %zu)", context, table, (const void *)pieces, count);

    aaruformat_context *ctx = NULL;
    int32_t             res = tl_validate_context(context, true, &ctx);

    if(res != AARUF_STATUS_OK) return res;

    if(table == 0 || pieces == NULL || count == 0 || count > UINT16_MAX) return AARUF_ERROR_INVALID_FLOPPY_MAPPING;

    // The same table again changes nothing
    if(ctx->floppy_piece_entries[table - 1] == count &&
       memcmp(ctx->floppy_piece_tables[table - 1], pieces, count * sizeof(TrackLayoutPiece)) == 0)
        return AARUF_STATUS_OK;

    if(!tl_valid_piece_table(pieces, (uint32_t)count) || !tl_nothing_written(ctx))
    {
        FATAL("Invalid floppy piece table, or sectors were already written");
        TRACE("Exiting aaruf_set_floppy_piece_table() = AARUF_ERROR_INVALID_FLOPPY_MAPPING");
        return AARUF_ERROR_INVALID_FLOPPY_MAPPING;
    }

    // The mappings already set that use the table must still be valid with it
    for(uint8_t i = 0; i < ctx->floppy_mapping_count; i++)
        if(tl_mapping_pieces(&ctx->floppy_mappings[i]) && ctx->floppy_mappings[i].skewTable == table &&
           !tl_pieces_fit_mapping(&ctx->floppy_mappings[i], pieces, (uint32_t)count))
        {
            FATAL("Floppy piece table %u does not fit a mapping that uses it", table);
            TRACE("Exiting aaruf_set_floppy_piece_table() = AARUF_ERROR_INVALID_FLOPPY_MAPPING");
            return AARUF_ERROR_INVALID_FLOPPY_MAPPING;
        }

    TrackLayoutPiece *copy = malloc(count * sizeof(TrackLayoutPiece));

    if(copy == NULL) return AARUF_ERROR_NOT_ENOUGH_MEMORY;

    memcpy(copy, pieces, count * sizeof(TrackLayoutPiece));
    free(ctx->floppy_piece_tables[table - 1]);
    ctx->floppy_piece_tables[table - 1]  = copy;
    ctx->floppy_piece_entries[table - 1] = (uint16_t)count;
    ctx->dirty_track_layout              = true;

    TRACE("Exiting aaruf_set_floppy_piece_table() = AARUF_STATUS_OK");
    return AARUF_STATUS_OK;
}

/**
 * @brief Gets a piece table.
 *
 * @param context Image context.
 * @param table Table number, 1 to 255.
 * @param pieces Buffer for the pieces, or NULL to query how many there are.
 * @param count In: entries the buffer holds. Out: number of pieces (0 if the table is not set).
 * @retval AARUF_STATUS_OK The table was copied (count 0 means it is not set).
 * @retval AARUF_ERROR_BUFFER_TOO_SMALL The buffer is NULL or too small; count holds the number needed.
 * @retval AARUF_ERROR_NOT_AARUFORMAT Bad context.
 */
AARU_EXPORT int32_t AARU_CALL aaruf_get_floppy_piece_table(const void *context, const uint8_t table,
                                                           TrackLayoutPiece *pieces, size_t *count)
{
    if(count == NULL) return AARUF_ERROR_BUFFER_TOO_SMALL;

    aaruformat_context *ctx = NULL;
    int32_t             res = tl_validate_context((void *)context, false, &ctx);

    if(res != AARUF_STATUS_OK) return res;

    const size_t needed = table == 0 ? 0 : ctx->floppy_piece_entries[table - 1];

    if(needed == 0)
    {
        *count = 0;
        return AARUF_STATUS_OK;
    }

    if(pieces == NULL || *count < needed)
    {
        *count = needed;
        return AARUF_ERROR_BUFFER_TOO_SMALL;
    }

    memcpy(pieces, ctx->floppy_piece_tables[table - 1], needed * sizeof(TrackLayoutPiece));
    *count = needed;

    return AARUF_STATUS_OK;
}

/* ------------------------------------------------------------------------------------------------------------------ */
/* Writing physical tracks                                                                                            */
/* ------------------------------------------------------------------------------------------------------------------ */

/** Ordinary API address (user LBA, or user sectors + overflow index) of an internal DDT index. */
static uint64_t tl_address_of_index(const aaruformat_context *ctx, const uint64_t ddt_index)
{
    return ddt_index - ctx->user_data_ddt_header.negative;
}

/** Internal DDT index of an ordinary API address. */
static uint64_t tl_index_of_address(const aaruformat_context *ctx, const uint64_t address)
{
    return address + ctx->user_data_ddt_header.negative;
}

/** Logical sectors a physical sector holds under a Pieces mapping. */
typedef struct
{
    uint32_t count;  ///< Logical sectors (consecutive addresses) it holds; 0 for a sector that is no piece's.
    uint32_t skip;   ///< Logical sectors of filler at the start of its data, kept at a loose address of their own.
    uint32_t size;   ///< Bytes of each logical sector.
} TlPieceSpan;

/** Bytes of data of a physical sector a piece table places: its filler and its logical sectors. */
static uint64_t tl_span_length(const TlPieceSpan *span) { return ((uint64_t)span->skip + span->count) * span->size; }

/** Where an address of the ordinary API is under a Pieces mapping. */
typedef struct
{
    const TrackLayoutMapping *mapping;   ///< The Pieces mapping that has the address.
    const TrackLayoutPiece   *pieces;    ///< Its piece table.
    uint16_t                  entries;   ///< Entries of the piece table.
    const TrackLayoutPiece   *piece;     ///< Piece covering the address, NULL if none does.
    uint64_t                  base;      ///< Address of position 0 of the cylinder.
    uint64_t                  cylinder;  ///< Index of the cylinder in the mapping.
    uint32_t                  position;  ///< Position of the address in its cylinder.
} TlPieceLocation;

/** Piece of a table that covers a position, or NULL. */
static const TrackLayoutPiece *tl_piece_at(const TrackLayoutPiece *pieces, const uint16_t entries,
                                           const uint32_t position)
{
    for(uint32_t i = 0; pieces != NULL && i < entries; i++)
        if(position >= pieces[i].firstPosition && position - pieces[i].firstPosition < pieces[i].count)
            return &pieces[i];

    return NULL;
}

/** Finds the Pieces mapping that has an address of the ordinary API, and the piece covering it; false if none has. */
static bool tl_piece_location(const aaruformat_context *ctx, const uint64_t address, TlPieceLocation *location)
{
    if(ctx->floppy_mapping_count == 0) return false;

    const bool     overflow = address >= ctx->image_info.Sectors;
    const uint64_t relative = overflow ? address - ctx->image_info.Sectors : address;

    for(uint8_t i = 0; i < ctx->floppy_mapping_count; i++)
    {
        const TrackLayoutMapping *mapping = &ctx->floppy_mappings[i];

        if(!tl_mapping_pieces(mapping) || (mapping->region == kFloppyMappingRegionOverflow) != overflow) continue;
        if(relative < mapping->firstLba || relative - mapping->firstLba >= tl_mapping_sectors(mapping)) continue;

        const uint64_t positions = tl_mapping_positions(mapping);
        const uint64_t offset    = relative - mapping->firstLba;

        location->mapping  = mapping;
        location->entries  = ctx->floppy_piece_entries[mapping->skewTable - 1];
        location->pieces   = ctx->floppy_piece_tables[mapping->skewTable - 1];
        location->cylinder = offset / positions;
        location->position = (uint32_t)(offset % positions);
        location->base     = address - location->position;
        location->piece    = tl_piece_at(location->pieces, location->entries, location->position);
        return true;
    }

    return false;
}

/**
 * Address an Alias of a piece table reads, if an address of the ordinary API is one: the source position of the same
 * cylinder. Reads by address follow it; writes by address are refused, as an alias has no physical sector.
 */
bool track_layout_alias_source(const aaruformat_context *ctx, const uint64_t sector_address, uint64_t *source)
{
    TlPieceLocation location;

    if(!tl_piece_location(ctx, sector_address, &location) || location.piece == NULL ||
       location.piece->kind != kFloppyPieceAlias)
        return false;

    *source = location.base + location.piece->source + (location.position - location.piece->firstPosition);
    return true;
}

/** Where an address of the ordinary API is in a byte stream. */
typedef struct
{
    const TrackLayoutMapping *members[255];  ///< The stream's mappings, in stream order.
    uint32_t                  count;         ///< Number of them.
    uint64_t                  sector;        ///< Logical sector of the stream the address is.
} TlStreamLocation;

/** Finds the byte stream that has an address of the ordinary API. False if no stream has it. */
static bool tl_stream_location(const aaruformat_context *ctx, const uint64_t address, TlStreamLocation *location)
{
    if(ctx->floppy_mapping_count == 0) return false;

    const bool     overflow = address >= ctx->image_info.Sectors;
    const uint64_t relative = overflow ? address - ctx->image_info.Sectors : address;

    for(uint8_t i = 0; i < ctx->floppy_mapping_count; i++)
    {
        const TrackLayoutMapping *mapping = &ctx->floppy_mappings[i];

        if(!tl_mapping_stream(mapping) || (mapping->region == kFloppyMappingRegionOverflow) != overflow) continue;
        if(relative < mapping->firstLba) continue;

        location->count = tl_stream_members(ctx->floppy_mappings, ctx->floppy_mapping_count, mapping->skewTable,
                                            location->members);

        // Each stream once, through its first zone
        if(location->members[0] != mapping) continue;

        if(relative - mapping->firstLba >= tl_stream_addresses(location->members, location->count)) continue;

        location->sector = relative - mapping->firstLba;
        return true;
    }

    return false;
}

/** The zone, physical track and head of a byte of a stream, and its offset in that track's stream sector. */
static bool tl_stream_byte(const TlStreamLocation *location, uint64_t byte, const TrackLayoutMapping **zone,
                           uint16_t *track, uint32_t *head, uint32_t *offset)
{
    for(uint32_t i = 0; i < location->count; i++)
    {
        const TrackLayoutMapping *mapping = location->members[i];
        const uint64_t            bytes   = tl_stream_mapping_bytes(mapping);

        if(byte >= bytes)
        {
            byte -= bytes;
            continue;
        }

        const uint64_t heads = (uint64_t)mapping->lastHead - mapping->firstHead + 1;
        const uint64_t step  = mapping->flags & kFloppyMappingDoubleStep ? 2 : 1;
        const uint64_t index = byte / mapping->streamBytes;

        *zone   = mapping;
        *track  = (uint16_t)(mapping->firstCylinder + index / heads * step);
        *head   = (uint32_t)(mapping->firstHead + index % heads);
        *offset = (uint32_t)(byte % mapping->streamBytes);
        return true;
    }

    return false;
}

/**
 * Slot of the stream sector of a track a Stream mapping covers: the first sector in physical order with a data field
 * whose ID has the mapping's sector ID and size code, and its cylinder and head unless the mapping does not check
 * them. False if the track has no layout or no such sector.
 */
static bool tl_stream_slot(const aaruformat_context *ctx, const TrackLayoutMapping *mapping, const uint32_t head,
                           const uint16_t track, uint32_t *slot)
{
    const TrackLayoutTrackEntry *entry = track_layout_find(ctx, head, track, 0);

    for(uint32_t i = 0; entry != NULL && i < entry->info.sectorCount; i++)
    {
        const TrackLayoutSector *record = &entry->sectors[i];

        if(record->ddtIndex == UINT64_MAX || record->flags & kFloppySectorNoIdField) continue;
        if(record->idSector != mapping->firstSectorId || record->idSizeCode != mapping->sizeCode) continue;
        if(!(mapping->flags & kFloppyMappingAnyIdCylinder) &&
           record->idCylinder != tl_mapping_id_cylinder(mapping, track, head))
            continue;
        if(!(mapping->flags & kFloppyMappingAnyIdHead) && record->idHead != head) continue;

        *slot = i;
        return true;
    }

    return false;
}

/**
 * Reads a logical sector of a byte stream, if an address of the ordinary API is one, from the stream sectors of the
 * tracks it crosses: not dumped if any of them is missing, not dumped, or shorter than the bytes the stream takes
 * from it; otherwise with their status when they all have the same one, or Errored when they differ. The long form of
 * such a logical sector is its data. False if the address is no stream's; true with result set otherwise, with the
 * contract of aaruf_read_sector().
 */
bool track_layout_stream_read(aaruformat_context *ctx, const uint64_t sector_address, uint8_t *data,
                              uint32_t *length, uint8_t *sector_status, int32_t *result)
{
    TlStreamLocation location;

    if(!tl_stream_location(ctx, sector_address, &location)) return false;

    const uint32_t size     = location.members[0]->sectorSize;
    uint8_t       *logical  = malloc(size);
    uint8_t       *physical = NULL;
    uint64_t       byte     = location.sector * size;
    uint32_t       done     = 0;
    bool           dumped   = true;
    bool           differ   = false;
    uint8_t        first    = SectorStatusNotDumped;
    int32_t        res      = logical == NULL ? AARUF_ERROR_NOT_ENOUGH_MEMORY : AARUF_STATUS_OK;

    while(res == AARUF_STATUS_OK && dumped && done < size)
    {
        const TrackLayoutMapping *zone   = NULL;
        uint16_t                  track  = 0;
        uint32_t                  head   = 0;
        uint32_t                  offset = 0;
        uint32_t                  slot   = 0;

        if(!tl_stream_byte(&location, byte, &zone, &track, &head, &offset) ||
           !tl_stream_slot(ctx, zone, head, track, &slot))
        {
            dumped = false;
            break;
        }

        const uint32_t chunk   = size - done < zone->streamBytes - offset ? size - done : zone->streamBytes - offset;
        const TrackLayoutTrackEntry *entry   = track_layout_find(ctx, head, track, 0);
        const uint64_t               address = tl_address_of_index(ctx, entry->sectors[slot].ddtIndex);
        uint32_t                     sector_length = 0;
        uint8_t                      status        = SectorStatusNotDumped;

        res = aaruf_read_sector(ctx, address, false, NULL, &sector_length, &status);

        if(res == AARUF_STATUS_SECTOR_NOT_DUMPED || sector_length < offset + chunk)
        {
            res    = AARUF_STATUS_OK;
            dumped = false;
            break;
        }

        if(res != AARUF_ERROR_BUFFER_TOO_SMALL && res != AARUF_STATUS_OK) break;

        uint8_t *grown = realloc(physical, sector_length);

        if(grown == NULL)
        {
            res = AARUF_ERROR_NOT_ENOUGH_MEMORY;
            break;
        }

        physical = grown;
        res      = aaruf_read_sector(ctx, address, false, physical, &sector_length, &status);

        if(res != AARUF_STATUS_OK) break;

        memcpy(logical + done, physical + offset, chunk);

        if(done == 0)
            first = status;
        else if(status != first)
            differ = true;

        done += chunk;
        byte += chunk;
    }

    free(physical);

    if(res != AARUF_STATUS_OK)
        *result = res;
    else if(!dumped)
    {
        *sector_status = SectorStatusNotDumped;
        *length        = size;
        *result        = AARUF_STATUS_SECTOR_NOT_DUMPED;
    }
    else
    {
        *sector_status = differ ? SectorStatusErrored : first;

        if(data == NULL || *length < size)
            *result = AARUF_ERROR_BUFFER_TOO_SMALL;
        else
        {
            memcpy(data, logical, size);
            *result = AARUF_STATUS_OK;
        }

        *length = size;
    }

    free(logical);
    return true;
}

/**
 * True if an address of the ordinary API cannot be written by address: an alias of a piece table, or a logical
 * sector of a byte stream, have no physical sector of their own.
 */
bool track_layout_unwritable(const aaruformat_context *ctx, const uint64_t sector_address)
{
    uint64_t         source;
    TlStreamLocation location;

    return track_layout_alias_source(ctx, sector_address, &source) ||
           tl_stream_location(ctx, sector_address, &location);
}

/**
 * The Sector piece a record of a track on a physical head is, and the logical sectors it holds: a record at the
 * first address of a Sector piece of that head, not a twin. False for any other record, which has one address.
 */
static bool tl_record_span(const aaruformat_context *ctx, const uint32_t head, const TrackLayoutSector *record,
                           TlPieceSpan *span)
{
    TlPieceLocation location;

    memset(span, 0, sizeof(TlPieceSpan));

    if(record->ddtIndex == UINT64_MAX || record->twinIndex != 0) return false;

    if(!tl_piece_location(ctx, tl_address_of_index(ctx, record->ddtIndex), &location) || location.piece == NULL)
        return false;

    const TrackLayoutPiece *piece = location.piece;

    if(piece->kind != kFloppyPieceSector || piece->firstPosition != location.position ||
       (uint32_t)location.mapping->firstHead + piece->head != head)
        return false;

    span->count = piece->count;
    span->skip  = piece->skip;
    span->size  = location.mapping->sectorSize;
    return true;
}

/**
 * Canonical address a mapping gives a sector (rule 3 of the address assignment), in the ordinary API's terms.
 * A sector with no ID field is covered only by a NoIdFields mapping, as the sector numbered firstSectorId plus its
 * position among the sectors with no ID field of its track (no_id_position). False if no mapping covers it.
 */
static bool tl_canonical_address(const aaruformat_context *ctx, const uint32_t head, const uint16_t track,
                                 const uint8_t subtrack, const FloppySectorInfo *sector, const uint32_t no_id_position,
                                 const bool any_size, uint64_t *address, TlPieceSpan *span)
{
    memset(span, 0, sizeof(TlPieceSpan));

    if(subtrack != 0) return false;

    const bool no_id = (sector->flags & kFloppySectorNoIdField) != 0;

    for(uint8_t i = 0; i < ctx->floppy_mapping_count; i++)
    {
        const TrackLayoutMapping *mapping = &ctx->floppy_mappings[i];
        uint64_t                  relative;

        if(no_id != ((mapping->flags & kFloppyMappingNoIdFields) != 0)) continue;

        if(no_id)
        {
            uint16_t        entries;
            const uint16_t *skew = track_layout_mapping_skew(ctx, mapping, &entries);

            if(no_id_position > UINT16_MAX - mapping->firstSectorId ||
               !track_layout_mapping_address(mapping, skew, entries, head, track,
                                             (uint16_t)(mapping->firstSectorId + no_id_position), &relative))
                continue;

            *address = mapping->region == kFloppyMappingRegionOverflow ? ctx->image_info.Sectors + relative : relative;
            return true;
        }

        // The ID's cylinder and head must be the physical ones, unless the mapping does not check them
        if(!(mapping->flags & kFloppyMappingAnyIdCylinder) &&
           sector->idCylinder != tl_mapping_id_cylinder(mapping, track, head))
            continue;
        if(!(mapping->flags & kFloppyMappingAnyIdHead) && sector->idHead != head) continue;

        // Under a Pieces mapping, the Sector piece of the sector's head, ID and size code gives the address of the
        // first logical sector it holds
        if(tl_mapping_pieces(mapping))
        {
            if(!tl_mapping_covers_track(mapping, track) || head < mapping->firstHead || head > mapping->lastHead)
                continue;

            const uint16_t          entries = ctx->floppy_piece_entries[mapping->skewTable - 1];
            const TrackLayoutPiece *pieces  = ctx->floppy_piece_tables[mapping->skewTable - 1];
            const TrackLayoutPiece *piece   = NULL;

            for(uint32_t p = 0; pieces != NULL && p < entries && piece == NULL; p++)
                if(pieces[p].kind == kFloppyPieceSector && pieces[p].head == head - mapping->firstHead &&
                   pieces[p].sectorId == sector->idSector && (any_size || pieces[p].sizeCode == sector->idSizeCode))
                    piece = &pieces[p];

            if(piece == NULL) continue;

            const uint64_t step     = mapping->flags & kFloppyMappingDoubleStep ? 2 : 1;
            const uint64_t cylinder = (track - mapping->firstCylinder) / step;

            relative    = mapping->firstLba + cylinder * tl_mapping_positions(mapping) + piece->firstPosition;
            span->count = piece->count;
            span->skip  = piece->skip;
            span->size  = mapping->sectorSize;
            *address = mapping->region == kFloppyMappingRegionOverflow ? ctx->image_info.Sectors + relative : relative;
            return true;
        }

        uint16_t        entries;
        const uint16_t *skew = track_layout_mapping_skew(ctx, mapping, &entries);

        if(!track_layout_mapping_address(mapping, skew, entries, head, track, sector->idSector, &relative))
            continue;

        *address = mapping->region == kFloppyMappingRegionOverflow ? ctx->image_info.Sectors + relative : relative;
        return true;
    }

    return false;
}

/** Appends a loose overflow address to the list a track owns. */
static bool tl_own_loose(TrackLayoutTrackEntry *entry, const uint64_t address)
{
    if(entry->loose_count == entry->loose_capacity)
    {
        const uint32_t capacity = entry->loose_capacity == 0 ? 4 : entry->loose_capacity * 2;
        uint64_t      *loose    = realloc(entry->loose, capacity * sizeof(uint64_t));

        if(loose == NULL) return false;

        entry->loose          = loose;
        entry->loose_capacity = capacity;
    }

    entry->loose[entry->loose_count++] = address;
    return true;
}

/** Takes a new loose overflow address for a track, growing the overflow area; returns it as an ordinary API one. */
static int32_t tl_new_loose(aaruformat_context *ctx, TrackLayoutTrackEntry *entry, uint64_t *address)
{
    const uint64_t overflow = ctx->no_user_data_ddt ? 0 : ctx->user_data_ddt_header.overflow;
    const uint64_t next     = ctx->floppy_next_loose > ctx->floppy_mapped_overflow ? ctx->floppy_next_loose
                                                                                    : ctx->floppy_mapped_overflow;

    if(ctx->no_user_data_ddt || next + 1 > overflow)
    {
        const int32_t res = ddt_resize_v2(ctx, ctx->no_user_data_ddt ? 0 : ctx->image_info.Sectors, next + 1);

        if(res != AARUF_STATUS_OK) return res;
    }

    if(!tl_own_loose(entry, next)) return AARUF_ERROR_NOT_ENOUGH_MEMORY;

    *address               = ctx->image_info.Sectors + next;
    ctx->floppy_next_loose = next + 1;
    return AARUF_STATUS_OK;
}

/**
 * Releases what the sectors of a track hold in the DDT before the track is replaced or cleared: twins are cleared,
 * and the addresses go back to not dumped with their floppy tags erased, so a sector the new layout no longer has does
 * not keep reading its old data. The loose overflow addresses stay owned by the track, to be reused.
 */
static int32_t tl_release_track(aaruformat_context *ctx, TrackLayoutTrackEntry *entry)
{
    for(uint32_t i = 0; i < entry->info.sectorCount; i++)
    {
        const TrackLayoutSector *sector = &entry->sectors[i];

        if(sector->ddtIndex == UINT64_MAX || sector->twinIndex != 0) continue;

        // A sector a piece table places holds several addresses, and its filler one more, which stays the track's
        TlPieceSpan    span;
        const uint32_t addresses = tl_record_span(ctx, entry->info.head, sector, &span) ? span.count : 1;
        const uint64_t filler    = tl_filler_of(ctx, sector->ddtIndex);

        if(filler != UINT64_MAX)
        {
            TrackLayoutFillerEntry *link  = NULL;
            uint64_t                empty = 0;

            HASH_FIND(hh, ctx->floppy_fillers, &sector->ddtIndex, sizeof(uint64_t), link);
            HASH_DEL(ctx->floppy_fillers, link);
            free(link);

            if(!set_ddt_entry_v2(ctx, tl_address_of_index(ctx, filler), false, 0, 0, SectorStatusNotDumped, &empty))
                return AARUF_ERROR_CANNOT_SET_DDT_ENTRY;
        }

        for(uint32_t k = 0; k < addresses; k++)
        {
            const uint64_t address = tl_address_of_index(ctx, sector->ddtIndex) + k;
            int32_t        res     = aaruf_clear_sector_twins(ctx, address, false);

            if(res != AARUF_STATUS_OK) return res;

            uint64_t empty = 0;
            if(!set_ddt_entry_v2(ctx, address, false, 0, 0, SectorStatusNotDumped, &empty))
                return AARUF_ERROR_CANNOT_SET_DDT_ENTRY;

            for(int kind = 0; kind < FLOPPY_TAG_KINDS; kind++)
            {
                uint8_t *slot = floppy_tag_slot(ctx, kind, address);
                if(slot != NULL) memset(slot, 0, ctx->floppy_tag_width[kind]);
            }
        }
    }

    entry->info.sectorCount = 0;
    ctx->dirty_floppy_tags  = true;

    return AARUF_STATUS_OK;
}

/** Writes the data of one physical sector to its address and twin index. */
static int32_t tl_write_sector_data(aaruformat_context *ctx, const uint64_t address, const uint32_t twin,
                                    const bool long_sector, const uint8_t *data, const uint8_t status,
                                    const uint32_t length)
{
    int32_t res = AARUF_ERROR_INCORRECT_MEDIA_TYPE;

    // The track layout keeps its own records: the sector writes must not add any
    ctx->track_layout_writing = true;

    if(long_sector)
        res = twin == 0 ? aaruf_write_sector_long(ctx, address, false, data, status, length)
                        : aaruf_write_sector_twin_long(ctx, address, false, twin, data, status, length);

    // Media with no long form of their sectors take the long variants as the plain ones
    if(res == AARUF_ERROR_INCORRECT_MEDIA_TYPE)
        res = twin == 0 ? aaruf_write_sector(ctx, address, false, data, status, length)
                        : aaruf_write_sector_twin(ctx, address, false, twin, data, status, length);

    ctx->track_layout_writing = false;

    return res;
}

/**
 * Writes the data of a physical sector a piece table places: each of its logical sectors to its address, and the
 * filler it skips, if any, to the loose address filler (an ordinary API address), linked to the sector; all with the
 * sector's status. Long writes take it the same way: the long form of such a sector is its data, anything else of it
 * (address marks, CRCs) being floppy tags of its first address.
 */
static int32_t tl_write_pieces(aaruformat_context *ctx, const uint64_t address, const TlPieceSpan *span,
                               const uint64_t filler, const uint8_t *data, const uint8_t status)
{
    int32_t res = AARUF_STATUS_OK;

    if(span->skip > 0)
    {
        if(filler == UINT64_MAX) return AARUF_ERROR_REACHED_UNREACHABLE_CODE;

        res = tl_write_sector_data(ctx, filler, 0, false, data, status, span->skip * span->size);

        if(res == AARUF_STATUS_OK &&
           !tl_set_filler(ctx, tl_index_of_address(ctx, address), tl_index_of_address(ctx, filler)))
            res = AARUF_ERROR_NOT_ENOUGH_MEMORY;
    }

    for(uint32_t k = 0; k < span->count && res == AARUF_STATUS_OK; k++)
        res = tl_write_sector_data(ctx, address + k, 0, false, data + ((uint64_t)span->skip + k) * span->size, status,
                                   span->size);

    return res;
}

/**
 * Writes a repeated sector that was not imaged as a not dumped twin, so the twins after it keep their place: there
 * are no holes among the twins of an address. Twin #0 needs nothing, its entry is not dumped until written.
 */
static int32_t tl_write_missing_twin(aaruformat_context *ctx, const uint64_t address, const uint32_t twin)
{
    if(twin == 0) return AARUF_STATUS_OK;

    const uint32_t size  = track_layout_nominal_size(ctx, address, false);
    uint8_t       *empty = calloc(size == 0 ? 1 : size, 1);

    if(empty == NULL) return AARUF_ERROR_NOT_ENOUGH_MEMORY;

    ctx->track_layout_writing = true;
    const int32_t res         = aaruf_write_sector_twin(ctx, address, false, twin, empty, SectorStatusNotDumped, size);
    ctx->track_layout_writing = false;

    free(empty);
    return res;
}

/** Checks the records of a track given to a write. */
static bool tl_valid_sectors(const FloppySectorInfo *sectors, const size_t count, const size_t length)
{
    if(count > UINT16_MAX || (count > 0 && sectors == NULL)) return false;

    for(size_t i = 0; i < count; i++)
    {
        const FloppySectorInfo *sector = &sectors[i];

        if(sector->status > SectorStatusUnrecorded || sector->status == SectorStatusTwin) return false;

        // A sector with no data field has no data; any other has data, unless it was not imaged
        if(sector->flags & kFloppySectorNoDataField)
        {
            if(sector->length != 0) return false;
        }
        else if(sector->length == 0)
        {
            if(sector->status != SectorStatusNotDumped) return false;
        }
        else if((uint64_t)sector->offset + sector->length > length)
            return false;

        // Part of the data on the medium, never more than there is of it
        if(sector->dataOnMedium > sector->length) return false;
    }

    return true;
}

/**
 * Replaces a whole track: assigns every sector its address, writes their data and keeps the records.
 *
 * Addresses, in physical order: a sector with no data field gets none; one with no ID field gets the address a
 * NoIdFields mapping gives it by its order among the track's sectors with no ID field, else the next loose overflow
 * address; one a mapping covers gets the mapping's address, or the next twin of it when an earlier sector
 * of the track already has it; any other gets the next loose overflow address. Loose addresses the track owned are
 * reused before new ones are taken, and the overflow area grows to hold them.
 */
static int32_t tl_write_track(aaruformat_context *ctx, const FloppyTrackInfo *info, const FloppySectorInfo *sectors,
                              const size_t count, const uint8_t *data, const size_t length, const bool long_sectors)
{
    if(info == NULL || (length > 0 && data == NULL) || !tl_valid_sectors(sectors, count, length))
        return AARUF_ERROR_INCORRECT_DATA_SIZE;

    TrackLayoutTrackEntry *entry = track_layout_get(ctx, info->head, info->track, info->subtrack);

    if(entry == NULL || !track_layout_reserve(entry, (uint32_t)count)) return AARUF_ERROR_NOT_ENOUGH_MEMORY;

    int32_t res = AARUF_STATUS_OK;

    // First pass: canonical addresses, and how many loose ones are needed
    uint64_t    *addresses = calloc(count == 0 ? 1 : count, sizeof(uint64_t));
    uint32_t    *twins     = calloc(count == 0 ? 1 : count, sizeof(uint32_t));
    bool        *loose     = calloc(count == 0 ? 1 : count, sizeof(bool));
    TlPieceSpan *spans     = calloc(count == 0 ? 1 : count, sizeof(TlPieceSpan));

    if(addresses == NULL || twins == NULL || loose == NULL || spans == NULL)
    {
        free(addresses);
        free(twins);
        free(loose);
        free(spans);
        return AARUF_ERROR_NOT_ENOUGH_MEMORY;
    }

    uint64_t *fillers = malloc((count == 0 ? 1 : count) * sizeof(uint64_t));

    if(fillers == NULL)
    {
        free(addresses);
        free(twins);
        free(loose);
        free(spans);
        return AARUF_ERROR_NOT_ENOUGH_MEMORY;
    }

    for(size_t i = 0; i < count; i++) fillers[i] = UINT64_MAX;

    uint32_t loose_needed = 0;
    bool     mapped       = true;
    uint32_t no_ids       = 0;

    for(size_t i = 0; i < count && res == AARUF_STATUS_OK; i++)
    {
        if(sectors[i].flags & kFloppySectorNoDataField)
        {
            addresses[i] = UINT64_MAX;
            continue;
        }

        // Sectors with no ID field are numbered by their order among the track's others with none
        const uint32_t no_id_position = sectors[i].flags & kFloppySectorNoIdField ? no_ids++ : 0;

        bool canonical = tl_canonical_address(ctx, info->head, info->track, info->subtrack, &sectors[i],
                                              no_id_position, false, &addresses[i], &spans[i]);

        // A repeated ID is the next twin of the first sector with that address; but a sector a piece table places
        // has no twins, its repeats are loose
        for(size_t j = 0; canonical && j < i; j++)
            if(!loose[j] && addresses[j] == addresses[i]) twins[i]++;

        if(canonical && spans[i].count > 0 && twins[i] > 0)
        {
            canonical = false;
            twins[i]  = 0;
            memset(&spans[i], 0, sizeof(TlPieceSpan));
        }

        if(!canonical)
        {
            loose[i] = true;
            loose_needed++;
            mapped = false;
            continue;
        }

        if(twins[i] > 0) mapped = false;

        // The data of a sector a piece table places is all of its logical sectors, and its filler, which takes a
        // loose address of its own
        if(spans[i].count > 0 && sectors[i].length != 0 && sectors[i].length != tl_span_length(&spans[i]))
            res = AARUF_ERROR_INCORRECT_DATA_SIZE;
        else if(spans[i].skip > 0 && sectors[i].length != 0)
        {
            fillers[i] = 0;
            loose_needed++;
        }
    }

    // Nothing has changed yet: the track's sectors are released only once the new ones are known to be right
    if(res == AARUF_STATUS_OK && !ctx->no_user_data_ddt) res = tl_release_track(ctx, entry);

    if(res != AARUF_STATUS_OK)
    {
        free(addresses);
        free(twins);
        free(loose);
        free(spans);
        free(fillers);
        return res;
    }

    // Loose addresses: the ones the track owned first, then new ones at the end of the overflow area
    const uint32_t reused   = loose_needed < entry->loose_count ? loose_needed : entry->loose_count;
    const uint64_t fresh    = loose_needed - reused;
    const uint64_t overflow = ctx->no_user_data_ddt ? 0 : ctx->user_data_ddt_header.overflow;
    uint64_t       next     = ctx->floppy_next_loose > ctx->floppy_mapped_overflow ? ctx->floppy_next_loose
                                                                                    : ctx->floppy_mapped_overflow;

    if(ctx->no_user_data_ddt || next + fresh > overflow)
    {
        const uint64_t user = ctx->no_user_data_ddt ? 0 : ctx->image_info.Sectors;
        const uint64_t need = next + fresh > overflow ? next + fresh : overflow;

        res = ddt_resize_v2(ctx, user, need);
    }

    if(res == AARUF_STATUS_OK)
    {
        uint32_t taken = 0;

        for(size_t i = 0; i < count; i++)
        {
            if(!loose[i] && fillers[i] == UINT64_MAX) continue;

            const uint64_t index = taken < reused ? entry->loose[taken] : next++;

            if(loose[i])
                addresses[i] = ctx->image_info.Sectors + index;
            else
                fillers[i] = ctx->image_info.Sectors + index;

            if(taken >= reused && !tl_own_loose(entry, index))
            {
                res = AARUF_ERROR_NOT_ENOUGH_MEMORY;
                break;
            }

            taken++;
        }

        if(next > ctx->floppy_next_loose) ctx->floppy_next_loose = next;
    }

    // Second pass: the data, then the records
    for(size_t i = 0; res == AARUF_STATUS_OK && i < count; i++)
    {
        const FloppySectorInfo *sector = &sectors[i];

        if(addresses[i] == UINT64_MAX) continue;

        if(sector->length == 0)
        {
            res = tl_write_missing_twin(ctx, addresses[i], twins[i]);
            continue;
        }

        if(spans[i].count > 0)
            res = tl_write_pieces(ctx, addresses[i], &spans[i], fillers[i], data + sector->offset, sector->status);
        else
            res = tl_write_sector_data(ctx, addresses[i], twins[i], long_sectors, data + sector->offset,
                                       sector->status, sector->length);
    }

    if(res == AARUF_STATUS_OK)
    {
        for(size_t i = 0; i < count; i++)
        {
            const FloppySectorInfo *sector = &sectors[i];
            TrackLayoutSector      *record = &entry->sectors[i];

            memset(record, 0, sizeof(TrackLayoutSector));
            record->ddtIndex      = addresses[i] == UINT64_MAX ? UINT64_MAX : tl_index_of_address(ctx, addresses[i]);
            record->twinIndex     = (uint16_t)twins[i];
            record->bitOffset     = sector->bitOffset;
            record->dataBitOffset = sector->dataBitOffset;
            record->idCylinder    = sector->idCylinder;
            record->idSector      = sector->idSector;
            record->flags         = sector->flags;
            record->idHead        = sector->idHead;
            record->idSizeCode    = sector->idSizeCode;
            record->idFormat      = sector->idFormat;
            record->encoding      = sector->encoding;
            record->dataOnMedium  = sector->dataOnMedium;
        }

        entry->info.encoding     = info->encoding;
        entry->info.dataRateKbps = info->dataRateKbps;
        entry->info.rpm          = info->rpm;
        entry->info.sectorCount  = (uint16_t)count;

        // Mapped and Unformatted are the library's to say: every sector at its canonical address, no twin, nothing
        // loose; and no sectors at all
        entry->info.flags = (uint16_t)(info->flags & ~(kFloppyTrackMapped | kFloppyTrackUnformatted));
        if(mapped && count > 0) entry->info.flags |= kFloppyTrackMapped;
        if(count == 0) entry->info.flags |= kFloppyTrackUnformatted;
    }

    ctx->dirty_track_layout = true;

    free(addresses);
    free(twins);
    free(loose);
    free(spans);
    free(fillers);

    return res;
}

/**
 * @brief Writes a whole physical floppy track, replacing what it had.
 *
 * sectors lists the track's sectors in physical order: their ID fields as recorded, flags, encoding (0 = the
 * track's), bit offsets, status, and where their data is in data (offset and length). A sector with the NoDataField
 * flag has no data and no address; a sector with status SectorStatusNotDumped and length 0 exists but was not imaged.
 * The library assigns the addresses (see tl_write_track()) and writes the data through aaruf_write_sector(), or
 * aaruf_write_sector_twin() for repeated IDs.
 *
 * @param context Image context, in write mode.
 * @param info The track: head, track, subtrack, encoding, flags, data rate and rpm (sectorCount is ignored).
 * @param sectors The sectors, in physical order.
 * @param count Number of sectors (elements).
 * @param data Data of every sector.
 * @param length Bytes in data.
 * @retval AARUF_STATUS_OK The track was written.
 * @retval AARUF_ERROR_INCORRECT_DATA_SIZE A sector's data is outside data, or a record is inconsistent.
 * @return Any error of aaruf_write_sector() or aaruf_write_sector_twin().
 */
AARU_EXPORT int32_t AARU_CALL aaruf_write_floppy_track(void *context, const FloppyTrackInfo *info,
                                                       const FloppySectorInfo *sectors, const size_t count,
                                                       const uint8_t *data, const size_t length)
{
    TRACE("Entering aaruf_write_floppy_track(%p, %p, %p, %zu, %p, %zu)", context, (const void *)info,
          (const void *)sectors, count, (const void *)data, length);

    aaruformat_context *ctx = NULL;
    int32_t             res = tl_validate_context(context, true, &ctx);

    if(res != AARUF_STATUS_OK) return res;

    res = tl_write_track(ctx, info, sectors, count, data, length, false);

    TRACE("Exiting aaruf_write_floppy_track() = %d", res);
    return res;
}

/**
 * @brief Writes a whole physical floppy track of long sectors, replacing what it had.
 *
 * As aaruf_write_floppy_track(), with each sector's data in the layout of aaruf_write_sector_long(): data and tag for
 * Apple media. On media with no long form of their sectors it is aaruf_write_floppy_track().
 */
AARU_EXPORT int32_t AARU_CALL aaruf_write_floppy_track_long(void *context, const FloppyTrackInfo *info,
                                                            const FloppySectorInfo *sectors, const size_t count,
                                                            const uint8_t *data, const size_t length)
{
    TRACE("Entering aaruf_write_floppy_track_long(%p, %p, %p, %zu, %p, %zu)", context, (const void *)info,
          (const void *)sectors, count, (const void *)data, length);

    aaruformat_context *ctx = NULL;
    int32_t             res = tl_validate_context(context, true, &ctx);

    if(res != AARUF_STATUS_OK) return res;

    res = tl_write_track(ctx, info, sectors, count, data, length, true);

    TRACE("Exiting aaruf_write_floppy_track_long() = %d", res);
    return res;
}

/** True if every sector of a track is at its canonical address: none is a twin or has a loose address. */
static bool tl_track_mapped(const aaruformat_context *ctx, const TrackLayoutTrackEntry *entry)
{
    if(entry->info.sectorCount == 0) return false;

    for(uint32_t i = 0; i < entry->info.sectorCount; i++)
    {
        const TrackLayoutSector *record = &entry->sectors[i];

        if(record->ddtIndex == UINT64_MAX) continue;
        if(record->twinIndex != 0) return false;

        const uint64_t address = tl_address_of_index(ctx, record->ddtIndex);

        for(uint32_t l = 0; l < entry->loose_count; l++)
            if(ctx->image_info.Sectors + entry->loose[l] == address) return false;
    }

    return true;
}

/** Writes one sector of a track: appends it (slot == sector count) or replaces the data and state of that slot. */
static int32_t tl_write_sector(aaruformat_context *ctx, const uint32_t head, const uint16_t track,
                               const uint8_t subtrack, const uint32_t slot, const FloppySectorInfo *info,
                               const uint8_t *data, const uint32_t length, const bool long_sector)
{
    if(info == NULL || (length > 0 && data == NULL)) return AARUF_ERROR_INCORRECT_DATA_SIZE;

    FloppySectorInfo sector = *info;
    sector.offset           = 0;
    sector.length           = length;

    if(!tl_valid_sectors(&sector, 1, length)) return AARUF_ERROR_INCORRECT_DATA_SIZE;

    TrackLayoutTrackEntry *entry = track_layout_find(ctx, head, track, subtrack);
    const uint32_t         count = entry == NULL ? 0 : entry->info.sectorCount;

    if(slot > count || slot >= UINT16_MAX) return AARUF_ERROR_SECTOR_OUT_OF_BOUNDS;

    // Replacing: the ID must stay, so does the address; only the data and the sector's state change
    if(slot < count)
    {
        TrackLayoutSector *record    = &entry->sectors[slot];
        const uint16_t     identity  = kFloppySectorNoDataField | kFloppySectorNoIdField;
        const bool         same_id   = record->idCylinder == sector.idCylinder && record->idHead == sector.idHead &&
                                       record->idSector == sector.idSector &&
                                       (record->flags & identity) == (sector.flags & identity);

        if(!same_id) return AARUF_ERROR_INCORRECT_DATA_SIZE;

        TlPieceSpan span;
        const bool  pieces = tl_record_span(ctx, head, record, &span);

        if(pieces && length > 0 && length != tl_span_length(&span)) return AARUF_ERROR_INCORRECT_DATA_SIZE;

        if(record->ddtIndex != UINT64_MAX && length > 0)
        {
            const uint64_t address = tl_address_of_index(ctx, record->ddtIndex);
            uint64_t       filler  = tl_filler_of(ctx, record->ddtIndex);
            int32_t        res     = AARUF_STATUS_OK;

            // A sector written by address has no filler yet
            if(filler != UINT64_MAX)
                filler = tl_address_of_index(ctx, filler);
            else if(pieces && span.skip > 0)
                res = tl_new_loose(ctx, entry, &filler);

            if(res == AARUF_STATUS_OK)
                res = pieces ? tl_write_pieces(ctx, address, &span, filler, data, sector.status)
                             : tl_write_sector_data(ctx, address, record->twinIndex, long_sector, data, sector.status,
                                                    length);

            if(res != AARUF_STATUS_OK) return res;
        }

        record->flags         = sector.flags;
        record->idSizeCode    = sector.idSizeCode;
        record->idFormat      = sector.idFormat;
        record->encoding      = sector.encoding;
        record->bitOffset     = sector.bitOffset;
        record->dataBitOffset = sector.dataBitOffset;
        record->dataOnMedium  = sector.dataOnMedium;

        ctx->dirty_track_layout = true;
        return AARUF_STATUS_OK;
    }

    // Appending: the address assignment of a whole track, for one more sector
    if(entry == NULL)
    {
        entry = track_layout_get(ctx, head, track, subtrack);
        if(entry == NULL) return AARUF_ERROR_NOT_ENOUGH_MEMORY;
    }

    if(!track_layout_reserve(entry, count + 1)) return AARUF_ERROR_NOT_ENOUGH_MEMORY;

    uint64_t    address = UINT64_MAX;
    uint32_t    twin    = 0;
    int32_t     res     = AARUF_STATUS_OK;
    TlPieceSpan span;

    memset(&span, 0, sizeof(span));

    if(!(sector.flags & kFloppySectorNoDataField))
    {
        // A sector with no ID field is numbered by its order among the track's others with none
        uint32_t no_id_position = 0;

        for(uint32_t i = 0; sector.flags & kFloppySectorNoIdField && i < count; i++)
            if((entry->sectors[i].flags & (kFloppySectorNoIdField | kFloppySectorNoDataField)) ==
               kFloppySectorNoIdField)
                no_id_position++;

        bool canonical =
            tl_canonical_address(ctx, head, track, subtrack, &sector, no_id_position, false, &address, &span);

        if(canonical)
        {
            for(uint32_t i = 0; i < count; i++)
                if(entry->sectors[i].ddtIndex == tl_index_of_address(ctx, address)) twin++;

            // A sector a piece table places has no twins: a repeat of it is loose
            if(span.count > 0 && twin > 0)
            {
                canonical = false;
                twin      = 0;
                memset(&span, 0, sizeof(span));
            }
            else if(span.count > 0 && length > 0 && length != tl_span_length(&span))
                return AARUF_ERROR_INCORRECT_DATA_SIZE;
        }

        if(!canonical)
        {
            res = tl_new_loose(ctx, entry, &address);

            if(res != AARUF_STATUS_OK) return res;
        }

        // The filler of a sector a piece table places takes a loose address of its own
        uint64_t filler = UINT64_MAX;

        if(length > 0 && span.skip > 0)
        {
            res = tl_new_loose(ctx, entry, &filler);

            if(res != AARUF_STATUS_OK) return res;
        }

        if(length > 0 && span.count > 0)
            res = tl_write_pieces(ctx, address, &span, filler, data, sector.status);
        else if(length > 0)
            res = tl_write_sector_data(ctx, address, twin, long_sector, data, sector.status, length);
        else
            res = tl_write_missing_twin(ctx, address, twin);

        if(res != AARUF_STATUS_OK) return res;
    }

    TrackLayoutSector *record = &entry->sectors[count];
    memset(record, 0, sizeof(TrackLayoutSector));
    record->ddtIndex      = address == UINT64_MAX ? UINT64_MAX : tl_index_of_address(ctx, address);
    record->twinIndex     = (uint16_t)twin;
    record->bitOffset     = sector.bitOffset;
    record->dataBitOffset = sector.dataBitOffset;
    record->idCylinder    = sector.idCylinder;
    record->idSector      = sector.idSector;
    record->flags         = sector.flags;
    record->idHead        = sector.idHead;
    record->idSizeCode    = sector.idSizeCode;
    record->idFormat      = sector.idFormat;
    record->encoding      = sector.encoding;
    record->dataOnMedium  = sector.dataOnMedium;

    entry->info.sectorCount = (uint16_t)(count + 1);
    entry->info.flags &= (uint16_t)~(kFloppyTrackUnformatted | kFloppyTrackMapped);
    if(tl_track_mapped(ctx, entry)) entry->info.flags |= kFloppyTrackMapped;

    ctx->dirty_track_layout = true;
    return AARUF_STATUS_OK;
}

/**
 * @brief Writes one physical sector of a floppy track.
 *
 * slot equal to the track's number of sectors appends the sector, getting its address as a whole-track write would
 * (creating the track if it has none). A lower slot replaces that sector's data, flags and state; its ID field must
 * stay the same, as it decides the address: to change IDs, rewrite the track.
 *
 * @param context Image context, in write mode.
 * @param head Physical head.
 * @param track Physical track.
 * @param subtrack Quarter or half step, 0 normally.
 * @param slot Position of the sector in the track, in physical order.
 * @param info The sector: ID field, flags, encoding, bit offsets and status (offset and length are ignored).
 * @param data The sector's data, or NULL with length 0.
 * @param length Bytes in data.
 * @retval AARUF_STATUS_OK The sector was written.
 * @retval AARUF_ERROR_SECTOR_OUT_OF_BOUNDS The slot is past the end of the track.
 * @retval AARUF_ERROR_INCORRECT_DATA_SIZE The record is inconsistent, or a replacement changes the ID field.
 */
AARU_EXPORT int32_t AARU_CALL aaruf_write_floppy_sector(void *context, const uint32_t head, const uint16_t track,
                                                        const uint8_t subtrack, const uint32_t slot,
                                                        const FloppySectorInfo *info, const uint8_t *data,
                                                        const uint32_t length)
{
    aaruformat_context *ctx = NULL;
    int32_t             res = tl_validate_context(context, true, &ctx);

    if(res != AARUF_STATUS_OK) return res;

    return tl_write_sector(ctx, head, track, subtrack, slot, info, data, length, false);
}

/**
 * @brief Writes one physical long sector of a floppy track. As aaruf_write_floppy_sector(), with the data in the
 * layout of aaruf_write_sector_long().
 */
AARU_EXPORT int32_t AARU_CALL aaruf_write_floppy_sector_long(void *context, const uint32_t head, const uint16_t track,
                                                             const uint8_t subtrack, const uint32_t slot,
                                                             const FloppySectorInfo *info, const uint8_t *data,
                                                             const uint32_t length)
{
    aaruformat_context *ctx = NULL;
    int32_t             res = tl_validate_context(context, true, &ctx);

    if(res != AARUF_STATUS_OK) return res;

    return tl_write_sector(ctx, head, track, subtrack, slot, info, data, length, true);
}

/** Address and twin index of a slot, or an error if the slot does not exist or has no data field. */
static int32_t tl_slot_location(const aaruformat_context *ctx, const uint32_t head, const uint16_t track,
                                const uint8_t subtrack, const uint32_t slot, const TrackLayoutTrackEntry **entry,
                                uint64_t *address, uint32_t *twin)
{
    *entry = track_layout_find(ctx, head, track, subtrack);

    if(*entry == NULL) return AARUF_ERROR_TRACK_NOT_FOUND;

    if(slot >= (*entry)->info.sectorCount) return AARUF_ERROR_SECTOR_NOT_FOUND;

    const TrackLayoutSector *record = &(*entry)->sectors[slot];

    if(record->ddtIndex == UINT64_MAX)
    {
        *address = UINT64_MAX;
        *twin    = 0;
        return AARUF_STATUS_OK;
    }

    *address = tl_address_of_index(ctx, record->ddtIndex);
    *twin    = record->twinIndex;
    return AARUF_STATUS_OK;
}

/**
 * @brief Writes a sector tag of one physical sector of a floppy track.
 *
 * The tag goes to the sector's address, or to its twin instance for a repeated ID, through
 * aaruf_write_sector_twin_tag(). A sector with no data field has no address, so it cannot carry tags.
 *
 * @retval AARUF_ERROR_TRACK_NOT_FOUND The track has no layout.
 * @retval AARUF_ERROR_SECTOR_NOT_FOUND The slot does not exist, or the sector has no data field.
 * @return Any error of aaruf_write_sector_twin_tag().
 */
AARU_EXPORT int32_t AARU_CALL aaruf_write_floppy_sector_tag(void *context, const uint32_t head, const uint16_t track,
                                                            const uint8_t subtrack, const uint32_t slot,
                                                            const int32_t tag, const uint8_t *data,
                                                            const uint32_t length)
{
    aaruformat_context *ctx = NULL;
    int32_t             res = tl_validate_context(context, true, &ctx);

    if(res != AARUF_STATUS_OK) return res;

    const TrackLayoutTrackEntry *entry   = NULL;
    uint64_t                     address = 0;
    uint32_t                     twin    = 0;

    res = tl_slot_location(ctx, head, track, subtrack, slot, &entry, &address, &twin);

    if(res != AARUF_STATUS_OK) return res;

    if(address == UINT64_MAX) return AARUF_ERROR_SECTOR_NOT_FOUND;

    ctx->track_layout_writing = true;
    res                       = aaruf_write_sector_twin_tag(ctx, address, false, twin, data, length, tag);
    ctx->track_layout_writing = false;

    return res;
}

/**
 * @brief Sets the encoding, flags, data rate and rpm of a floppy track, creating it with no sectors if it has no
 * layout (an unformatted track, for example). The Mapped flag stays the library's. As writing a track does, it gives
 * an image created with no sectors its DDT.
 */
AARU_EXPORT int32_t AARU_CALL aaruf_set_floppy_track_info(void *context, const FloppyTrackInfo *info)
{
    aaruformat_context *ctx = NULL;
    int32_t             res = tl_validate_context(context, true, &ctx);

    if(res != AARUF_STATUS_OK) return res;

    if(info == NULL) return AARUF_ERROR_INCORRECT_DATA_SIZE;

    // An image created with no sectors gets its DDT with its first track, as when a track is written: an image of
    // flux captures only has no track layout
    if(ctx->no_user_data_ddt)
    {
        res = ddt_resize_v2(ctx, 0, 0);

        if(res != AARUF_STATUS_OK) return res;
    }

    TrackLayoutTrackEntry *entry = track_layout_get(ctx, info->head, info->track, info->subtrack);

    if(entry == NULL) return AARUF_ERROR_NOT_ENOUGH_MEMORY;

    const uint16_t mapped    = entry->info.flags & kFloppyTrackMapped;
    entry->info.encoding     = info->encoding;
    entry->info.dataRateKbps = info->dataRateKbps;
    entry->info.rpm          = info->rpm;
    entry->info.flags        = (uint16_t)(info->flags & ~kFloppyTrackMapped) | mapped;

    ctx->dirty_track_layout = true;
    return AARUF_STATUS_OK;
}

/**
 * @brief Removes the layout of a floppy track. Its sectors' addresses go back to not dumped, and the loose overflow
 * addresses it owned stay unused.
 */
AARU_EXPORT int32_t AARU_CALL aaruf_clear_floppy_track(void *context, const uint32_t head, const uint16_t track,
                                                       const uint8_t subtrack)
{
    aaruformat_context *ctx = NULL;
    int32_t             res = tl_validate_context(context, true, &ctx);

    if(res != AARUF_STATUS_OK) return res;

    TrackLayoutTrackEntry *entry = track_layout_find(ctx, head, track, subtrack);

    if(entry == NULL) return AARUF_STATUS_OK;

    if(!ctx->no_user_data_ddt)
    {
        res = tl_release_track(ctx, entry);
        if(res != AARUF_STATUS_OK) return res;
    }

    HASH_DEL(ctx->track_layout, entry);
    track_layout_free_entry(entry);

    ctx->dirty_track_layout = true;
    return AARUF_STATUS_OK;
}

/* ------------------------------------------------------------------------------------------------------------------ */
/* Records of sectors written by address                                                                              */
/* ------------------------------------------------------------------------------------------------------------------ */

/**
 * Adds the record of a sector written by address to its track, unless a record of that DDT index exists: in ID order
 * in a track the library generated (LogicalOrder), or at the end of a track written physically, which then no longer
 * lists all its sectors as written.
 */
static void tl_add_generated_record(aaruformat_context *ctx, const uint32_t head, const uint16_t track,
                                    const uint64_t index, const uint16_t id_cylinder, const uint16_t id_sector,
                                    const uint8_t size_code, const uint16_t flags)
{
    TrackLayoutTrackEntry *entry = track_layout_find(ctx, head, track, 0);

    if(entry != NULL)
        for(uint32_t i = 0; i < entry->info.sectorCount; i++)
            if(entry->sectors[i].ddtIndex == index) return;

    bool created = false;

    if(entry == NULL)
    {
        entry = track_layout_get(ctx, head, track, 0);
        if(entry == NULL) return;

        entry->info.flags = kFloppyTrackLogicalOrder;
        created           = true;
    }

    if(entry->info.sectorCount == UINT16_MAX || !track_layout_reserve(entry, entry->info.sectorCount + 1U))
    {
        FATAL("Could not add the record of a sector written by address to the track layout");
        if(created)
        {
            HASH_DEL(ctx->track_layout, entry);
            track_layout_free_entry(entry);
        }
        return;
    }

    // In ID order in a generated track; at the end of a physical one
    uint32_t position = entry->info.sectorCount;

    if(entry->info.flags & kFloppyTrackLogicalOrder)
        while(position > 0 && entry->sectors[position - 1].idSector > id_sector) position--;
    else
        entry->info.flags &= (uint16_t)~kFloppyTrackComplete;

    memmove(&entry->sectors[position + 1], &entry->sectors[position],
            (entry->info.sectorCount - position) * sizeof(TrackLayoutSector));

    TrackLayoutSector *record = &entry->sectors[position];
    memset(record, 0, sizeof(TrackLayoutSector));
    record->ddtIndex   = index;
    record->idCylinder = id_cylinder;
    record->idHead     = (uint8_t)head;
    record->idSector   = id_sector;
    record->idSizeCode = size_code;
    record->flags      = flags;

    entry->info.sectorCount++;
    entry->info.flags &= (uint16_t)~(kFloppyTrackUnformatted | kFloppyTrackMapped);
    if(tl_track_mapped(ctx, entry)) entry->info.flags |= kFloppyTrackMapped;

    ctx->dirty_track_layout = true;
}

/**
 * Gives a sector written by address its record in the track layout, when a mapping covers the address and the sector
 * has none yet. The record has the ID the mapping inverts to (see tl_add_generated_record()). Under a Pieces mapping,
 * an address a Sector piece holds gives the record of that whole physical sector, at its first address, once; an
 * address no physical sector holds gives none. Writes made by the track layout itself and twin writes add nothing.
 */
void track_layout_note_lba_write(aaruformat_context *ctx, const uint64_t sector_address)
{
    if(ctx->floppy_mapping_count == 0 || ctx->track_layout_writing || ctx->twin_write_active) return;

    TlPieceLocation location;

    if(tl_piece_location(ctx, sector_address, &location))
    {
        const TrackLayoutPiece   *piece   = location.piece;
        const TrackLayoutMapping *mapping = location.mapping;

        if(piece == NULL || piece->kind != kFloppyPieceSector) return;

        const uint64_t step  = mapping->flags & kFloppyMappingDoubleStep ? 2 : 1;
        const uint16_t track = (uint16_t)(mapping->firstCylinder + location.cylinder * step);

        tl_add_generated_record(ctx, (uint32_t)mapping->firstHead + piece->head, track,
                                tl_index_of_address(ctx, location.base + piece->firstPosition),
                                tl_mapping_id_cylinder(mapping, track, (uint32_t)mapping->firstHead + piece->head),
                                piece->sectorId, piece->sizeCode, 0);
        return;
    }

    const bool     overflow = sector_address >= ctx->image_info.Sectors;
    const uint64_t relative = overflow ? sector_address - ctx->image_info.Sectors : sector_address;

    for(uint8_t m = 0; m < ctx->floppy_mapping_count; m++)
    {
        const TrackLayoutMapping *mapping = &ctx->floppy_mappings[m];
        uint32_t                  head;
        uint16_t                  track;
        uint16_t                  id_sector;

        if((mapping->region == kFloppyMappingRegionOverflow) != overflow) continue;
        uint16_t        entries;
        const uint16_t *skew = track_layout_mapping_skew(ctx, mapping, &entries);

        if(!track_layout_mapping_location(mapping, skew, entries, relative, &head, &track, &id_sector))
            continue;

        tl_add_generated_record(ctx, head, track, tl_index_of_address(ctx, sector_address),
                                tl_mapping_id_cylinder(mapping, track, head), id_sector, mapping->sizeCode,
                                mapping->flags & kFloppyMappingNoIdFields ? kFloppySectorNoIdField : 0);
        return;
    }
}

/* ------------------------------------------------------------------------------------------------------------------ */
/* Reading                                                                                                            */
/* ------------------------------------------------------------------------------------------------------------------ */

/** Reads the data of one physical sector; long reads fall back to plain ones on media with no long sectors. */
static int32_t tl_read_sector_data(aaruformat_context *ctx, const uint64_t address, const uint32_t twin,
                                   const bool long_sector, uint8_t *data, uint32_t *length, uint8_t *status)
{
    int32_t res = AARUF_ERROR_INCORRECT_MEDIA_TYPE;

    if(long_sector)
        res = twin == 0 ? aaruf_read_sector_long(ctx, address, false, data, length, status)
                        : aaruf_read_sector_twin_long(ctx, address, false, twin, data, length, status);

    if(res == AARUF_ERROR_INCORRECT_MEDIA_TYPE)
        res = twin == 0 ? aaruf_read_sector(ctx, address, false, data, length, status)
                        : aaruf_read_sector_twin(ctx, address, false, twin, data, length, status);

    return res;
}

/**
 * Length and status of a physical sector a piece table places, from its logical sectors: not dumped, with length 0,
 * when none of them is dumped; otherwise all of its data, filler included, with their status when they all have the
 * same one, or Errored when they differ (as when some were written by address and others not).
 */
static int32_t tl_pieces_info(aaruformat_context *ctx, const uint64_t address, const TlPieceSpan *span,
                              FloppySectorInfo *info)
{
    bool    dumped = false;
    bool    differ = false;
    uint8_t first  = SectorStatusNotDumped;

    for(uint32_t k = 0; k < span->count; k++)
    {
        uint32_t      length = 0;
        uint8_t       status = SectorStatusNotDumped;
        const int32_t res    = aaruf_read_sector(ctx, address + k, false, NULL, &length, &status);

        if(res != AARUF_STATUS_OK && res != AARUF_ERROR_BUFFER_TOO_SMALL && res != AARUF_STATUS_SECTOR_NOT_DUMPED)
            return res;

        if(res == AARUF_STATUS_SECTOR_NOT_DUMPED) status = SectorStatusNotDumped;
        if(status != SectorStatusNotDumped) dumped = true;
        if(k == 0)
            first = status;
        else if(status != first)
            differ = true;
    }

    if(!dumped) return AARUF_STATUS_OK;

    info->status = differ ? SectorStatusErrored : first;
    info->length = (uint32_t)tl_span_length(span);
    return AARUF_STATUS_OK;
}

/**
 * Reads the data of a physical sector a piece table places: its filler, from the loose address linked to it, then its
 * logical sectors. What was not dumped reads as zeros: so does the filler of a sector only written by address, which
 * never had one.
 */
static int32_t tl_read_pieces(aaruformat_context *ctx, const uint64_t address, const TlPieceSpan *span, uint8_t *data)
{
    const uint64_t filler = tl_filler_of(ctx, tl_index_of_address(ctx, address));
    const uint32_t skip   = span->skip * span->size;

    memset(data, 0, skip);

    if(skip > 0 && filler != UINT64_MAX)
    {
        uint32_t      length = skip;
        uint8_t       status = SectorStatusNotDumped;
        const int32_t res    = aaruf_read_sector(ctx, tl_address_of_index(ctx, filler), false, data, &length, &status);

        if(res == AARUF_STATUS_SECTOR_NOT_DUMPED)
            memset(data, 0, skip);
        else if(res != AARUF_STATUS_OK)
            return res;
        else if(length != skip)
            return AARUF_ERROR_INCORRECT_DATA_SIZE;
    }

    for(uint32_t k = 0; k < span->count; k++)
    {
        uint8_t       *piece  = data + ((uint64_t)span->skip + k) * span->size;
        uint32_t       length = span->size;
        uint8_t        status = SectorStatusNotDumped;
        const int32_t  res    = aaruf_read_sector(ctx, address + k, false, piece, &length, &status);

        if(res == AARUF_STATUS_SECTOR_NOT_DUMPED)
        {
            memset(piece, 0, span->size);
            continue;
        }

        if(res != AARUF_STATUS_OK) return res;
        if(length != span->size) return AARUF_ERROR_INCORRECT_DATA_SIZE;
    }

    return AARUF_STATUS_OK;
}

/**
 * Reads the data of the sector of a slot whose record tl_sector_info() filled. The long form of a sector a piece
 * table places is its data.
 */
static int32_t tl_read_slot_data(aaruformat_context *ctx, const TrackLayoutTrackEntry *entry, const uint32_t slot,
                                 const FloppySectorInfo *info, const bool long_sector, uint8_t *data,
                                 uint32_t *length)
{
    TlPieceSpan span;
    uint8_t     status = SectorStatusNotDumped;

    if(tl_record_span(ctx, entry->info.head, &entry->sectors[slot], &span))
    {
        const int32_t res = tl_read_pieces(ctx, info->sectorAddress, &span, data);

        if(res == AARUF_STATUS_OK) *length = (uint32_t)tl_span_length(&span);

        return res;
    }

    return tl_read_sector_data(ctx, info->sectorAddress, info->twinIndex, long_sector, data, length, &status);
}

/**
 * Fills the public record of a slot, with its data length and status. A sector with no data field, or one not
 * dumped, has length 0.
 */
static int32_t tl_sector_info(aaruformat_context *ctx, const TrackLayoutTrackEntry *entry, const uint32_t slot,
                              const bool long_sector, FloppySectorInfo *info)
{
    const TrackLayoutSector *record = &entry->sectors[slot];

    memset(info, 0, sizeof(FloppySectorInfo));
    info->bitOffset     = record->bitOffset;
    info->dataBitOffset = record->dataBitOffset;
    info->twinIndex     = record->twinIndex;
    info->idCylinder    = record->idCylinder;
    info->idSector      = record->idSector;
    info->flags         = record->flags;
    info->encoding      = record->encoding;
    info->idHead        = record->idHead;
    info->idSizeCode    = record->idSizeCode;
    info->idFormat      = record->idFormat;
    info->dataOnMedium  = record->dataOnMedium;
    info->status        = SectorStatusNotDumped;

    if(record->ddtIndex == UINT64_MAX)
    {
        info->addressKind = kFloppyAddressNone;
        return AARUF_STATUS_OK;
    }

    info->sectorAddress = tl_address_of_index(ctx, record->ddtIndex);
    info->addressKind   = info->sectorAddress >= ctx->image_info.Sectors ? kFloppyAddressOverflow : kFloppyAddressUser;

    TlPieceSpan span;

    if(tl_record_span(ctx, entry->info.head, record, &span))
        return tl_pieces_info(ctx, info->sectorAddress, &span, info);

    uint32_t length = 0;
    uint8_t  status = SectorStatusNotDumped;
    int32_t  res    = tl_read_sector_data(ctx, info->sectorAddress, record->twinIndex, long_sector, NULL, &length,
                                          &status);

    info->status = status;

    if(res == AARUF_STATUS_SECTOR_NOT_DUMPED || status == SectorStatusNotDumped) return AARUF_STATUS_OK;

    if(res != AARUF_ERROR_BUFFER_TOO_SMALL && res != AARUF_STATUS_OK) return res;

    info->length = length;
    return AARUF_STATUS_OK;
}

static int tl_compare_tracks(const void *a, const void *b)
{
    const TrackLayoutTrackEntry *ta = *(TrackLayoutTrackEntry *const *)a;
    const TrackLayoutTrackEntry *tb = *(TrackLayoutTrackEntry *const *)b;

    if(ta->info.head != tb->info.head) return ta->info.head < tb->info.head ? -1 : 1;
    if(ta->info.track != tb->info.track) return ta->info.track < tb->info.track ? -1 : 1;
    if(ta->info.subtrack != tb->info.subtrack) return ta->info.subtrack < tb->info.subtrack ? -1 : 1;

    return 0;
}

/** Tracks sorted by head, track and subtrack (caller frees the array, not the tracks); NULL if there are none. */
TrackLayoutTrackEntry **track_layout_sorted(const aaruformat_context *ctx, uint32_t *count)
{
    *count = HASH_COUNT(ctx->track_layout);

    if(*count == 0) return NULL;

    TrackLayoutTrackEntry **sorted = malloc(*count * sizeof(TrackLayoutTrackEntry *));

    if(sorted == NULL)
    {
        *count = 0;
        return NULL;
    }

    uint32_t               i     = 0;
    TrackLayoutTrackEntry *entry = NULL;
    TrackLayoutTrackEntry *tmp   = NULL;

    HASH_ITER(hh, ctx->track_layout, entry, tmp) sorted[i++] = entry;

    qsort(sorted, *count, sizeof(TrackLayoutTrackEntry *), tl_compare_tracks);

    return sorted;
}

/**
 * @brief Lists the tracks that have a layout, sorted by head, track and subtrack.
 *
 * A track missing from the list was not decoded; an unformatted track is listed with the Unformatted flag.
 *
 * @param context Image context.
 * @param tracks Buffer for the tracks, or NULL to query how many there are.
 * @param count In: entries the buffer holds. Out: number of tracks.
 * @retval AARUF_STATUS_OK The tracks were copied (count 0 means there are none).
 * @retval AARUF_ERROR_BUFFER_TOO_SMALL The buffer is NULL or too small; count holds the number needed.
 */
AARU_EXPORT int32_t AARU_CALL aaruf_get_floppy_tracks(const void *context, FloppyTrackInfo *tracks, size_t *count)
{
    if(count == NULL) return AARUF_ERROR_BUFFER_TOO_SMALL;

    aaruformat_context *ctx = NULL;
    int32_t             res = tl_validate_context((void *)context, false, &ctx);

    if(res != AARUF_STATUS_OK) return res;

    uint32_t                needed = 0;
    TrackLayoutTrackEntry **sorted = track_layout_sorted(ctx, &needed);

    if(needed == 0)
    {
        *count = 0;
        return sorted == NULL && HASH_COUNT(ctx->track_layout) > 0 ? AARUF_ERROR_NOT_ENOUGH_MEMORY : AARUF_STATUS_OK;
    }

    if(tracks == NULL || *count < needed)
    {
        free(sorted);
        *count = needed;
        return AARUF_ERROR_BUFFER_TOO_SMALL;
    }

    for(uint32_t i = 0; i < needed; i++) tracks[i] = sorted[i]->info;

    free(sorted);
    *count = needed;
    return AARUF_STATUS_OK;
}

/**
 * @brief Gets the layout of a physical track: the track and its sectors in physical order, with their addresses,
 * statuses and data lengths.
 *
 * @param context Image context.
 * @param head Physical head.
 * @param track Physical track.
 * @param subtrack Quarter or half step, 0 normally.
 * @param info Receives the track; may be NULL.
 * @param sectors Buffer for the sectors, or NULL to query how many there are.
 * @param count In: entries the buffer holds. Out: number of sectors.
 * @retval AARUF_STATUS_OK The layout was copied.
 * @retval AARUF_ERROR_BUFFER_TOO_SMALL The buffer is NULL or too small; count holds the number needed (info is set).
 * @retval AARUF_ERROR_TRACK_NOT_FOUND The track has no layout.
 */
AARU_EXPORT int32_t AARU_CALL aaruf_get_floppy_track_layout(const void *context, const uint32_t head,
                                                            const uint16_t track, const uint8_t subtrack,
                                                            FloppyTrackInfo *info, FloppySectorInfo *sectors,
                                                            size_t *count)
{
    if(count == NULL) return AARUF_ERROR_BUFFER_TOO_SMALL;

    aaruformat_context *ctx = NULL;
    int32_t             res = tl_validate_context((void *)context, false, &ctx);

    if(res != AARUF_STATUS_OK) return res;

    const TrackLayoutTrackEntry *entry = track_layout_find(ctx, head, track, subtrack);

    if(entry == NULL) return AARUF_ERROR_TRACK_NOT_FOUND;

    if(info != NULL) *info = entry->info;

    if(entry->info.sectorCount > 0 && (sectors == NULL || *count < entry->info.sectorCount))
    {
        *count = entry->info.sectorCount;
        return AARUF_ERROR_BUFFER_TOO_SMALL;
    }

    for(uint32_t i = 0; i < entry->info.sectorCount; i++)
    {
        res = tl_sector_info(ctx, entry, i, false, &sectors[i]);
        if(res != AARUF_STATUS_OK) return res;
    }

    *count = entry->info.sectorCount;
    return AARUF_STATUS_OK;
}

/**
 * @brief Finds the slot of a sector of a track by its ID's sector number.
 *
 * @param occurrence 0 for the first sector with that number in physical order, 1 for the second, and so on.
 * @retval AARUF_STATUS_OK slot is set.
 * @retval AARUF_ERROR_TRACK_NOT_FOUND The track has no layout.
 * @retval AARUF_ERROR_SECTOR_NOT_FOUND The track has no such sector (on a Complete track, it does not exist).
 */
AARU_EXPORT int32_t AARU_CALL aaruf_find_floppy_sector(const void *context, const uint32_t head, const uint16_t track,
                                                       const uint8_t subtrack, const uint16_t id_sector,
                                                       const uint32_t occurrence, uint32_t *slot)
{
    if(slot == NULL) return AARUF_ERROR_INCORRECT_DATA_SIZE;

    aaruformat_context *ctx = NULL;
    int32_t             res = tl_validate_context((void *)context, false, &ctx);

    if(res != AARUF_STATUS_OK) return res;

    const TrackLayoutTrackEntry *entry = track_layout_find(ctx, head, track, subtrack);

    if(entry == NULL) return AARUF_ERROR_TRACK_NOT_FOUND;

    uint32_t seen = 0;

    for(uint32_t i = 0; i < entry->info.sectorCount; i++)
    {
        if(entry->sectors[i].flags & kFloppySectorNoIdField || entry->sectors[i].idSector != id_sector) continue;

        if(seen++ == occurrence)
        {
            *slot = i;
            return AARUF_STATUS_OK;
        }
    }

    return AARUF_ERROR_SECTOR_NOT_FOUND;
}

/** Reads one slot: its data and, if info is not NULL, its record. */
static int32_t tl_read_sector(void *context, const uint32_t head, const uint16_t track, const uint8_t subtrack,
                              const uint32_t slot, uint8_t *data, uint32_t *length, FloppySectorInfo *info,
                              const bool long_sector)
{
    if(length == NULL) return AARUF_ERROR_INCORRECT_DATA_SIZE;

    aaruformat_context *ctx = NULL;
    int32_t             res = tl_validate_context(context, false, &ctx);

    if(res != AARUF_STATUS_OK) return res;

    const TrackLayoutTrackEntry *entry = track_layout_find(ctx, head, track, subtrack);

    if(entry == NULL) return AARUF_ERROR_TRACK_NOT_FOUND;
    if(slot >= entry->info.sectorCount) return AARUF_ERROR_SECTOR_NOT_FOUND;

    FloppySectorInfo sector;
    res = tl_sector_info(ctx, entry, slot, long_sector, &sector);

    if(res != AARUF_STATUS_OK) return res;

    if(info != NULL) *info = sector;

    // No data field, or not dumped: nothing to read
    if(sector.length == 0)
    {
        *length = 0;
        return AARUF_STATUS_SECTOR_NOT_DUMPED;
    }

    if(data == NULL || *length < sector.length)
    {
        *length = sector.length;
        return AARUF_ERROR_BUFFER_TOO_SMALL;
    }

    return tl_read_slot_data(ctx, entry, slot, &sector, long_sector, data, length);
}

/**
 * @brief Reads one physical sector of a floppy track, by slot.
 *
 * @param data Buffer for the data, or NULL to query its length.
 * @param length In: bytes the buffer holds. Out: bytes of data.
 * @param info Receives the sector's record, address and status; may be NULL.
 * @retval AARUF_STATUS_OK The data was read.
 * @retval AARUF_STATUS_SECTOR_NOT_DUMPED The sector has no data field or was not imaged (length 0, info set).
 * @retval AARUF_ERROR_BUFFER_TOO_SMALL The buffer is NULL or too small; length holds the size needed.
 * @retval AARUF_ERROR_TRACK_NOT_FOUND, AARUF_ERROR_SECTOR_NOT_FOUND No such track or slot.
 */
AARU_EXPORT int32_t AARU_CALL aaruf_read_floppy_sector(void *context, const uint32_t head, const uint16_t track,
                                                       const uint8_t subtrack, const uint32_t slot, uint8_t *data,
                                                       uint32_t *length, FloppySectorInfo *info)
{
    return tl_read_sector(context, head, track, subtrack, slot, data, length, info, false);
}

/**
 * @brief Reads one physical long sector of a floppy track, by slot. As aaruf_read_floppy_sector(), with the data in
 * the layout of aaruf_read_sector_long().
 */
AARU_EXPORT int32_t AARU_CALL aaruf_read_floppy_sector_long(void *context, const uint32_t head, const uint16_t track,
                                                            const uint8_t subtrack, const uint32_t slot, uint8_t *data,
                                                            uint32_t *length, FloppySectorInfo *info)
{
    return tl_read_sector(context, head, track, subtrack, slot, data, length, info, true);
}

/**
 * @brief Reads a sector tag of one physical sector of a floppy track, by slot, as aaruf_read_sector_twin_tag() does.
 *
 * @retval AARUF_ERROR_SECTOR_NOT_FOUND The slot does not exist, or the sector has no data field.
 */
AARU_EXPORT int32_t AARU_CALL aaruf_read_floppy_sector_tag(void *context, const uint32_t head, const uint16_t track,
                                                           const uint8_t subtrack, const uint32_t slot,
                                                           const int32_t tag, uint8_t *data, uint32_t *length)
{
    aaruformat_context *ctx = NULL;
    int32_t             res = tl_validate_context(context, false, &ctx);

    if(res != AARUF_STATUS_OK) return res;

    const TrackLayoutTrackEntry *entry   = NULL;
    uint64_t                     address = 0;
    uint32_t                     twin    = 0;

    res = tl_slot_location(ctx, head, track, subtrack, slot, &entry, &address, &twin);

    if(res != AARUF_STATUS_OK) return res;

    if(address == UINT64_MAX) return AARUF_ERROR_SECTOR_NOT_FOUND;

    return aaruf_read_sector_twin_tag(ctx, address, false, twin, data, length, tag);
}

/** Reads a whole track: the data of every slot concatenated in physical order, and their records. */
static int32_t tl_read_track(void *context, const uint32_t head, const uint16_t track, const uint8_t subtrack,
                             uint8_t *data, size_t *length, FloppySectorInfo *sectors, size_t *count,
                             const bool long_sectors)
{
    if(length == NULL || count == NULL) return AARUF_ERROR_BUFFER_TOO_SMALL;

    aaruformat_context *ctx = NULL;
    int32_t             res = tl_validate_context(context, false, &ctx);

    if(res != AARUF_STATUS_OK) return res;

    const TrackLayoutTrackEntry *entry = track_layout_find(ctx, head, track, subtrack);

    if(entry == NULL) return AARUF_ERROR_TRACK_NOT_FOUND;

    const uint32_t    sector_count = entry->info.sectorCount;
    FloppySectorInfo *infos        = calloc(sector_count == 0 ? 1 : sector_count, sizeof(FloppySectorInfo));

    if(infos == NULL) return AARUF_ERROR_NOT_ENOUGH_MEMORY;

    size_t total = 0;

    for(uint32_t i = 0; res == AARUF_STATUS_OK && i < sector_count; i++)
    {
        res             = tl_sector_info(ctx, entry, i, long_sectors, &infos[i]);
        infos[i].offset = (uint32_t)total;
        total += infos[i].length;
    }

    if(res != AARUF_STATUS_OK)
    {
        free(infos);
        return res;
    }

    // Both lengths are given back on a size query
    if((total > 0 && (data == NULL || *length < total)) || (sector_count > 0 && (sectors == NULL || *count < sector_count)))
    {
        *length = total;
        *count  = sector_count;
        free(infos);
        return AARUF_ERROR_BUFFER_TOO_SMALL;
    }

    for(uint32_t i = 0; res == AARUF_STATUS_OK && i < sector_count; i++)
    {
        if(infos[i].length == 0) continue;

        uint32_t sector_length = infos[i].length;

        res = tl_read_slot_data(ctx, entry, i, &infos[i], long_sectors, data + infos[i].offset, &sector_length);
    }

    if(res == AARUF_STATUS_OK)
    {
        if(sector_count > 0) memcpy(sectors, infos, sector_count * sizeof(FloppySectorInfo));
        *length = total;
        *count  = sector_count;
    }

    free(infos);
    return res;
}

/**
 * @brief Reads a whole physical floppy track: the data of every sector concatenated in physical order, and their
 * records, whose offset and length locate each sector's data.
 *
 * @param data Buffer for the data, or NULL to query its length.
 * @param length In: bytes the buffer holds. Out: bytes of data.
 * @param sectors Buffer for the records, or NULL to query how many there are.
 * @param count In: entries the buffer holds. Out: number of sectors.
 * @retval AARUF_STATUS_OK The track was read.
 * @retval AARUF_ERROR_BUFFER_TOO_SMALL Either buffer is NULL or too small; length and count hold what is needed.
 * @retval AARUF_ERROR_TRACK_NOT_FOUND The track has no layout.
 */
AARU_EXPORT int32_t AARU_CALL aaruf_read_floppy_track(void *context, const uint32_t head, const uint16_t track,
                                                      const uint8_t subtrack, uint8_t *data, size_t *length,
                                                      FloppySectorInfo *sectors, size_t *count)
{
    return tl_read_track(context, head, track, subtrack, data, length, sectors, count, false);
}

/**
 * @brief Reads a whole physical floppy track of long sectors. As aaruf_read_floppy_track(), with each sector's data
 * in the layout of aaruf_read_sector_long().
 */
AARU_EXPORT int32_t AARU_CALL aaruf_read_floppy_track_long(void *context, const uint32_t head, const uint16_t track,
                                                           const uint8_t subtrack, uint8_t *data, size_t *length,
                                                           FloppySectorInfo *sectors, size_t *count)
{
    return tl_read_track(context, head, track, subtrack, data, length, sectors, count, true);
}

/**
 * @brief Gets the address a mapping gives a sector ID of a physical track (subtrack 0).
 *
 * Under a Pieces mapping, it is the address of the first logical sector the physical sector holds; the sector ID is
 * enough to find it, whatever its size code. For the stream sector of a Stream mapping, which has a loose address, it
 * is the address of the first logical sector that starts in it (not found if none does).
 *
 * @param address Receives the address for the ordinary API (overflow ones are after the user sectors).
 * @param address_kind Receives the FloppyAddressKind (User or Overflow); may be NULL.
 * @retval AARUF_STATUS_OK The address was found.
 * @retval AARUF_ERROR_SECTOR_NOT_FOUND No mapping covers the sector.
 */
AARU_EXPORT int32_t AARU_CALL aaruf_floppy_chs_to_address(const void *context, const uint32_t head,
                                                          const uint16_t track, const uint16_t id_sector,
                                                          uint64_t *address, uint8_t *address_kind)
{
    if(address == NULL) return AARUF_ERROR_INCORRECT_DATA_SIZE;

    aaruformat_context *ctx = NULL;
    int32_t             res = tl_validate_context((void *)context, false, &ctx);

    if(res != AARUF_STATUS_OK) return res;

    FloppySectorInfo sector;
    memset(&sector, 0, sizeof(sector));
    sector.idCylinder = track;
    sector.idHead     = (uint8_t)head;
    sector.idSector   = id_sector;

    // The stream sector of a Stream mapping: the first logical sector that starts in it
    for(uint8_t i = 0; head <= UINT8_MAX && i < ctx->floppy_mapping_count; i++)
    {
        const TrackLayoutMapping *mapping = &ctx->floppy_mappings[i];

        if(!tl_mapping_stream(mapping) || !tl_mapping_covers_track(mapping, track) || head < mapping->firstHead ||
           head > mapping->lastHead || id_sector != mapping->firstSectorId)
            continue;

        const TrackLayoutMapping *members[255];
        const uint32_t found = tl_stream_members(ctx->floppy_mappings, ctx->floppy_mapping_count, mapping->skewTable,
                                                 members);
        const uint64_t step  = mapping->flags & kFloppyMappingDoubleStep ? 2 : 1;
        const uint64_t heads = (uint64_t)mapping->lastHead - mapping->firstHead + 1;
        uint64_t       start = ((track - mapping->firstCylinder) / step * heads + head - mapping->firstHead) *
                         mapping->streamBytes;

        for(uint32_t m = 0; m < found && members[m] != mapping; m++) start += tl_stream_mapping_bytes(members[m]);

        const uint32_t size   = members[0]->sectorSize;
        const uint64_t sector = (start + size - 1) / size;

        if(sector * size >= start + mapping->streamBytes || sector >= tl_stream_addresses(members, found))
            return AARUF_ERROR_SECTOR_NOT_FOUND;

        *address = members[0]->firstLba + sector;
        if(members[0]->region == kFloppyMappingRegionOverflow) *address += ctx->image_info.Sectors;

        if(address_kind != NULL)
            *address_kind = *address >= ctx->image_info.Sectors ? kFloppyAddressOverflow : kFloppyAddressUser;

        return AARUF_STATUS_OK;
    }

    // Under a Pieces mapping the sector ID names one sector of the head, whatever its size
    TlPieceSpan span;

    if(head > UINT8_MAX || !tl_canonical_address(ctx, head, track, 0, &sector, 0, true, address, &span))
        return AARUF_ERROR_SECTOR_NOT_FOUND;

    if(address_kind != NULL)
        *address_kind = *address >= ctx->image_info.Sectors ? kFloppyAddressOverflow : kFloppyAddressUser;

    return AARUF_STATUS_OK;
}

/**
 * @brief Finds the physical sector that an address (and twin instance) of the ordinary API holds.
 *
 * Under a Pieces mapping, an address a Sector piece holds is in that physical sector, at the logical sector its
 * position less the piece's first one; an Alias address is in the sector its source is in; an address no piece holds
 * is in none. A logical sector of a byte stream is in the stream sector holding its first byte.
 *
 * @retval AARUF_STATUS_OK head, track, subtrack and slot are set.
 * @retval AARUF_ERROR_SECTOR_NOT_FOUND No track layout record has that address and twin.
 */
AARU_EXPORT int32_t AARU_CALL aaruf_floppy_address_to_slot(const void *context, const uint64_t address,
                                                           const uint8_t negative, const uint32_t twin_index,
                                                           uint32_t *head, uint16_t *track, uint8_t *subtrack,
                                                           uint32_t *slot)
{
    if(head == NULL || track == NULL || subtrack == NULL || slot == NULL) return AARUF_ERROR_INCORRECT_DATA_SIZE;

    aaruformat_context *ctx = NULL;
    int32_t             res = tl_validate_context((void *)context, false, &ctx);

    if(res != AARUF_STATUS_OK) return res;

    // Negative sectors are never part of a track layout
    if(negative || ctx->no_user_data_ddt) return AARUF_ERROR_SECTOR_NOT_FOUND;

    // Under a Pieces mapping, a logical sector is in the physical sector holding it, or in the one its alias reads:
    // the record of that sector is at the address of its first logical sector
    uint64_t        target = address;
    TlPieceLocation location;

    // A logical sector of a byte stream is in the stream sector holding its first byte
    TlStreamLocation stream;

    if(twin_index == 0 && tl_stream_location(ctx, address, &stream))
    {
        const TrackLayoutMapping *zone        = NULL;
        uint16_t                  stream_track = 0;
        uint32_t                  stream_head  = 0;
        uint32_t                  offset       = 0;

        if(!tl_stream_byte(&stream, stream.sector * stream.members[0]->sectorSize, &zone, &stream_track, &stream_head,
                           &offset) ||
           !tl_stream_slot(ctx, zone, stream_head, stream_track, slot))
            return AARUF_ERROR_SECTOR_NOT_FOUND;

        *head     = stream_head;
        *track    = stream_track;
        *subtrack = 0;
        return AARUF_STATUS_OK;
    }

    if(twin_index == 0 && tl_piece_location(ctx, address, &location))
    {
        const TrackLayoutPiece *piece    = location.piece;
        uint32_t                position = location.position;

        if(piece != NULL && piece->kind == kFloppyPieceAlias)
        {
            position = piece->source + (position - piece->firstPosition);
            piece    = tl_piece_at(location.pieces, location.entries, position);
        }

        if(piece == NULL || piece->kind != kFloppyPieceSector) return AARUF_ERROR_SECTOR_NOT_FOUND;

        target = location.base + piece->firstPosition;
    }

    const uint64_t         index = tl_index_of_address(ctx, target);
    TrackLayoutTrackEntry *entry = NULL;
    TrackLayoutTrackEntry *tmp   = NULL;

    HASH_ITER(hh, ctx->track_layout, entry, tmp)
    for(uint32_t i = 0; i < entry->info.sectorCount; i++)
        if(entry->sectors[i].ddtIndex == index && entry->sectors[i].twinIndex == twin_index)
        {
            *head     = entry->info.head;
            *track    = entry->info.track;
            *subtrack = entry->info.subtrack;
            *slot     = i;
            return AARUF_STATUS_OK;
        }

    return AARUF_ERROR_SECTOR_NOT_FOUND;
}

/* ------------------------------------------------------------------------------------------------------------------ */
/* On disk: the track layout block (TKLY)                                                                             */
/* ------------------------------------------------------------------------------------------------------------------ */

/**
 * @brief Writes the track layout block when the image is closed, replacing any earlier one in the index.
 *
 * The payload is the mappings, the tracks sorted by head, track and subtrack, every track's sectors in physical
 * order, the skew tables and the piece tables, compressed as a whole. An image with neither mappings nor tracks gets
 * no block, and loses the feature bit.
 */
int32_t write_track_layout(aaruformat_context *ctx)
{
    TRACE("Entering write_track_layout(%p)", ctx);

    for(int k = (int)utarray_len(ctx->index_entries) - 1; k >= 0; k--)
    {
        const IndexEntry *entry = (IndexEntry *)utarray_eltptr(ctx->index_entries, k);
        if(entry && entry->blockType == TrackLayoutBlock) utarray_erase(ctx->index_entries, k, 1);
    }

    ctx->dirty_index_block = true;

    uint32_t                track_count = 0;
    TrackLayoutTrackEntry **sorted      = track_layout_sorted(ctx, &track_count);

    if(track_count > 0 && sorted == NULL) return AARUF_ERROR_NOT_ENOUGH_MEMORY;

    // Skew tables: a header and the positions, padded to a multiple of 4 entries
    uint8_t skew_tables = 0;
    size_t  skew_size   = 0;

    for(int i = 0; i < 255; i++)
        if(ctx->floppy_skew_entries[i] > 0)
        {
            skew_tables = (uint8_t)(i + 1);
            skew_size += sizeof(TrackLayoutSkewTable) + ((ctx->floppy_skew_entries[i] + 3u) & ~3u) * sizeof(uint16_t);
        }

    // Tables are stored by number, so the unset ones below the last set one take an empty header
    for(int i = 0; i < skew_tables; i++)
        if(ctx->floppy_skew_entries[i] == 0) skew_size += sizeof(TrackLayoutSkewTable);

    // Piece tables, after them: a header and the pieces, padded to a multiple of 2 entries
    uint8_t piece_tables = 0;

    for(int i = 0; i < 255; i++)
        if(ctx->floppy_piece_entries[i] > 0) piece_tables = (uint8_t)(i + 1);

    for(int i = 0; i < piece_tables; i++)
        skew_size += sizeof(TrackLayoutPieceTable) +
                     ((ctx->floppy_piece_entries[i] + 1u) & ~1u) * sizeof(TrackLayoutPiece);

    // The filler table, after them, only when there are fillers: blocks without them stay as they were
    const uint32_t filler_count = HASH_COUNT(ctx->floppy_fillers);

    if(filler_count > 0) skew_size += sizeof(TrackLayoutFillerTable) + filler_count * sizeof(TrackLayoutFiller);

    if(track_count == 0 && ctx->floppy_mapping_count == 0)
    {
        ctx->header.featureCompatibleRo &= ~(uint64_t)AARU_FEATURE_ROCOMPAT_TRACK_LAYOUT;
        ctx->dirty_track_layout = false;
        TRACE("Exiting write_track_layout() = AARUF_STATUS_OK (no track layout)");
        return AARUF_STATUS_OK;
    }

    uint64_t sector_count = 0;
    for(uint32_t t = 0; t < track_count; t++) sector_count += sorted[t]->info.sectorCount;

    const size_t mappings_size = ctx->floppy_mapping_count * sizeof(TrackLayoutMapping);
    const size_t tracks_size   = track_count * sizeof(TrackLayoutTrack);
    const size_t sectors_size  = (size_t)sector_count * sizeof(TrackLayoutSector);
    const size_t payload_size  = mappings_size + tracks_size + sectors_size + skew_size;
    uint8_t     *payload       = calloc(1, payload_size);

    if(payload == NULL)
    {
        free(sorted);
        return AARUF_ERROR_NOT_ENOUGH_MEMORY;
    }

    if(mappings_size > 0) memcpy(payload, ctx->floppy_mappings, mappings_size);

    uint64_t first = 0;

    for(uint32_t t = 0; t < track_count; t++)
    {
        const TrackLayoutTrackEntry *entry = sorted[t];
        TrackLayoutTrack             track;

        memset(&track, 0, sizeof(TrackLayoutTrack));
        track.firstSector  = first;
        track.head         = entry->info.head;
        track.track        = entry->info.track;
        track.subtrack     = entry->info.subtrack;
        track.encoding     = entry->info.encoding;
        track.flags        = entry->info.flags;
        track.sectorCount  = entry->info.sectorCount;
        track.dataRateKbps = entry->info.dataRateKbps;
        track.rpm          = entry->info.rpm;

        memcpy(payload + mappings_size + t * sizeof(TrackLayoutTrack), &track, sizeof(TrackLayoutTrack));

        if(entry->info.sectorCount > 0)
            memcpy(payload + mappings_size + tracks_size + first * sizeof(TrackLayoutSector), entry->sectors,
                   entry->info.sectorCount * sizeof(TrackLayoutSector));

        first += entry->info.sectorCount;
    }

    free(sorted);

    uint8_t *skew = payload + mappings_size + tracks_size + sectors_size;

    for(int i = 0; i < skew_tables; i++)
    {
        TrackLayoutSkewTable table;
        memset(&table, 0, sizeof(table));
        table.entries = ctx->floppy_skew_entries[i];
        memcpy(skew, &table, sizeof(table));
        skew += sizeof(table);

        if(table.entries == 0) continue;

        memcpy(skew, ctx->floppy_skew_tables[i], table.entries * sizeof(uint16_t));
        skew += ((table.entries + 3u) & ~3u) * sizeof(uint16_t);
    }

    for(int i = 0; i < piece_tables; i++)
    {
        TrackLayoutPieceTable table;
        memset(&table, 0, sizeof(table));
        table.entries = ctx->floppy_piece_entries[i];
        memcpy(skew, &table, sizeof(table));
        skew += sizeof(table);

        if(table.entries == 0) continue;

        memcpy(skew, ctx->floppy_piece_tables[i], table.entries * sizeof(TrackLayoutPiece));
        skew += ((table.entries + 1u) & ~1u) * sizeof(TrackLayoutPiece);
    }

    if(filler_count > 0)
    {
        TrackLayoutFillerTable table;
        memset(&table, 0, sizeof(table));
        table.entries = filler_count;
        memcpy(skew, &table, sizeof(table));
        skew += sizeof(table);

        TrackLayoutFillerEntry *link = NULL;
        TrackLayoutFillerEntry *tmp  = NULL;

        HASH_ITER(hh, ctx->floppy_fillers, link, tmp)
        {
            TrackLayoutFiller filler;
            filler.sector = link->sector;
            filler.filler = link->filler;
            memcpy(skew, &filler, sizeof(filler));
            skew += sizeof(filler);
        }
    }

    TrackLayoutHeader header;
    memset(&header, 0, sizeof(TrackLayoutHeader));
    header.identifier = TrackLayoutBlock;
    header.mappings   = ctx->floppy_mapping_count;
    header.skewTables  = skew_tables;
    header.pieceTables  = piece_tables;
    header.fillerTables = filler_count > 0 ? 1 : 0;
    header.tracks     = track_count;
    header.sectors    = sector_count;
    header.length     = payload_size;
    header.crc64      = aaruf_crc64_data(payload, payload_size);
    header.compression =
        ctx->compression_enabled ? (ctx->use_zstd ? kCompressionZstd : kCompressionLzma) : kCompressionNone;

    uint8_t *buffer                                  = payload;
    size_t   cmp_size                                = payload_size;
    uint8_t  lzma_properties[LZMA_PROPERTIES_LENGTH] = {0};

    if(header.compression != kCompressionNone)
    {
        buffer = calloc(1, payload_size * 2 + 1024);

        if(buffer == NULL)
        {
            buffer             = payload;
            header.compression = kCompressionNone;
        }
        else if(header.compression == kCompressionZstd)
        {
            cmp_size = aaruf_zstd_encode_buffer(buffer, payload_size * 2 + 1024, payload, payload_size, ctx->zstd_level,
                                                ctx->num_threads);
            if(cmp_size == 0) cmp_size = payload_size;
        }
        else
        {
            cmp_size          = payload_size * 2 + 1024;
            size_t props_size = LZMA_PROPERTIES_LENGTH;
            if(aaruf_lzma_encode_buffer(buffer, &cmp_size, payload, payload_size, lzma_properties, &props_size, 9,
                                        ctx->lzma_dict_size, 4, 0, 2, 273, LZMA_THREADS(ctx)) != 0)
                cmp_size = payload_size;
        }

        if(header.compression != kCompressionNone && cmp_size >= payload_size)
        {
            free(buffer);
            buffer             = payload;
            cmp_size           = payload_size;
            header.compression = kCompressionNone;
        }
    }

    header.cmpCrc64  = header.compression == kCompressionNone ? header.crc64 : aaruf_crc64_data(buffer, cmp_size);
    header.cmpLength = cmp_size + (header.compression == kCompressionLzma ? LZMA_PROPERTIES_LENGTH : 0);

    if(header.compression == kCompressionZstd) ctx->has_zstd_blocks = true;

    aaruf_fseek(ctx->imageStream, 0, SEEK_END);
    aaru_off_t     position       = aaruf_ftell(ctx->imageStream);
    const uint64_t alignment_mask = (1ULL << ctx->user_data_ddt_header.blockAlignmentShift) - 1;

    if(position & alignment_mask)
    {
        position = (aaru_off_t)((uint64_t)position + alignment_mask & ~alignment_mask);
        aaruf_fseek(ctx->imageStream, position, SEEK_SET);
    }

    bool ok = fwrite(&header, sizeof(TrackLayoutHeader), 1, ctx->imageStream) == 1;
    if(ok && header.compression == kCompressionLzma)
        ok = fwrite(lzma_properties, LZMA_PROPERTIES_LENGTH, 1, ctx->imageStream) == 1;
    if(ok && cmp_size > 0) ok = fwrite(buffer, cmp_size, 1, ctx->imageStream) == 1;

    if(buffer != payload) free(buffer);
    free(payload);

    if(!ok)
    {
        FATAL("Could not write the track layout block");
        return AARUF_ERROR_CANNOT_WRITE_BLOCK_DATA;
    }

    IndexEntry index_entry;
    index_entry.blockType = TrackLayoutBlock;
    index_entry.dataType  = kDataTypeUserData;
    index_entry.offset    = (uint64_t)position;
    utarray_push_back(ctx->index_entries, &index_entry);

    ctx->header.featureCompatibleRo |= AARU_FEATURE_ROCOMPAT_TRACK_LAYOUT;
    ctx->dirty_track_layout = false;

    TRACE("Exiting write_track_layout() = AARUF_STATUS_OK (%u tracks, %" PRIu64 " sectors at %" PRIu64 ")",
          track_count, sector_count, (uint64_t)position);
    return AARUF_STATUS_OK;
}

/** Track layout parsed from a block, before it replaces the context's. */
typedef struct
{
    TrackLayoutMapping    *mappings;
    uint8_t                mapping_count;
    uint64_t               mapped_overflow;
    uint64_t               next_loose;
    TrackLayoutTrackEntry *tracks;
    uint16_t              *skew_tables[255];
    uint16_t               skew_entries[255];
    TrackLayoutPiece      *piece_tables[255];
    uint16_t               piece_entries[255];
    TrackLayoutFillerEntry *fillers;
} TrackLayoutLoaded;

static void tl_free_loaded(TrackLayoutLoaded *loaded)
{
    TrackLayoutTrackEntry *entry = NULL;
    TrackLayoutTrackEntry *tmp   = NULL;

    HASH_ITER(hh, loaded->tracks, entry, tmp)
    {
        HASH_DEL(loaded->tracks, entry);
        track_layout_free_entry(entry);
    }

    free(loaded->mappings);
    tl_free_fillers(&loaded->fillers);

    for(int i = 0; i < 255; i++)
    {
        free(loaded->skew_tables[i]);
        free(loaded->piece_tables[i]);
    }

    memset(loaded, 0, sizeof(TrackLayoutLoaded));
}

/** Reads the block at offset as it is on disk: header and compressed payload. */
static int32_t tl_read_raw_block(aaruformat_context *ctx, const uint64_t offset, uint8_t **raw, size_t *raw_length)
{
    TrackLayoutHeader header;

    *raw        = NULL;
    *raw_length = 0;

    if(aaruf_fseek(ctx->imageStream, (aaru_off_t)offset, SEEK_SET) != 0 ||
       fread(&header, 1, sizeof(TrackLayoutHeader), ctx->imageStream) != sizeof(TrackLayoutHeader))
        return AARUF_ERROR_CANNOT_READ_BLOCK;

    if(header.identifier != TrackLayoutBlock || header.cmpLength > UINT32_MAX) return AARUF_ERROR_CANNOT_READ_BLOCK;

    const size_t length = sizeof(TrackLayoutHeader) + (size_t)header.cmpLength;
    uint8_t     *buffer = malloc(length);
    if(buffer == NULL) return AARUF_ERROR_NOT_ENOUGH_MEMORY;

    memcpy(buffer, &header, sizeof(TrackLayoutHeader));

    if(header.cmpLength > 0 &&
       fread(buffer + sizeof(TrackLayoutHeader), 1, (size_t)header.cmpLength, ctx->imageStream) != header.cmpLength)
    {
        free(buffer);
        return AARUF_ERROR_CANNOT_READ_BLOCK;
    }

    *raw        = buffer;
    *raw_length = length;
    return AARUF_STATUS_OK;
}

/** Decompresses and checks a block, and builds its tracks. */
static int32_t tl_parse_block(const aaruformat_context *ctx, const uint8_t *raw, const size_t raw_length,
                              TrackLayoutLoaded *loaded)
{
    TrackLayoutHeader header;

    memset(loaded, 0, sizeof(TrackLayoutLoaded));

    if(raw_length < sizeof(TrackLayoutHeader)) return AARUF_ERROR_CANNOT_READ_BLOCK;

    memcpy(&header, raw, sizeof(TrackLayoutHeader));

    if(header.identifier != TrackLayoutBlock || header.cmpLength > raw_length - sizeof(TrackLayoutHeader) ||
       header.length > UINT32_MAX || header.tracks > UINT32_MAX / sizeof(TrackLayoutTrack))
        return AARUF_ERROR_CANNOT_READ_BLOCK;

    const uint64_t expected = (uint64_t)header.mappings * sizeof(TrackLayoutMapping) +
                              (uint64_t)header.tracks * sizeof(TrackLayoutTrack) +
                              header.sectors * sizeof(TrackLayoutSector);

    // The skew tables follow, so the payload is at least this long
    if(header.sectors > UINT32_MAX || expected > header.length) return AARUF_ERROR_CANNOT_READ_BLOCK;

    const uint8_t *cmp        = raw + sizeof(TrackLayoutHeader);
    size_t         cmp_length = (size_t)header.cmpLength;
    const uint8_t *props      = NULL;

    if(header.compression == kCompressionLzma)
    {
        if(cmp_length <= LZMA_PROPERTIES_LENGTH) return AARUF_ERROR_CANNOT_READ_BLOCK;

        props = cmp;
        cmp += LZMA_PROPERTIES_LENGTH;
        cmp_length -= LZMA_PROPERTIES_LENGTH;
    }

    if(aaruf_crc64_data(cmp, cmp_length) != header.cmpCrc64) return AARUF_ERROR_INVALID_BLOCK_CRC;

    uint8_t *payload = malloc(header.length == 0 ? 1 : (size_t)header.length);
    if(payload == NULL) return AARUF_ERROR_NOT_ENOUGH_MEMORY;

    int32_t res = AARUF_STATUS_OK;

    switch(header.compression)
    {
        case kCompressionNone:
            if(cmp_length != header.length)
                res = AARUF_ERROR_CANNOT_READ_BLOCK;
            else if(cmp_length > 0)
                memcpy(payload, cmp, cmp_length);
            break;
        case kCompressionLzma:
        {
            size_t dst_size = (size_t)header.length;
            size_t src_size = cmp_length;
            if(aaruf_lzma_decode_buffer(payload, &dst_size, cmp, &src_size, props, LZMA_PROPERTIES_LENGTH) != 0 ||
               dst_size != header.length)
                res = AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK;
            break;
        }
        case kCompressionZstd:
            if(aaruf_zstd_decode_buffer(payload, (size_t)header.length, cmp, cmp_length) != header.length)
                res = AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK;
            break;
        default:
            res = AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK;
            break;
    }

    if(res == AARUF_STATUS_OK && aaruf_crc64_data(payload, (size_t)header.length) != header.crc64)
        res = AARUF_ERROR_INVALID_BLOCK_CRC;

    const size_t mappings_size = header.mappings * sizeof(TrackLayoutMapping);
    const size_t tracks_size   = (size_t)header.tracks * sizeof(TrackLayoutTrack);

    // Skew tables, which the mappings refer to
    size_t skew_offset = (size_t)expected;

    for(int i = 0; res == AARUF_STATUS_OK && i < header.skewTables; i++)
    {
        TrackLayoutSkewTable table;

        if(skew_offset + sizeof(table) > header.length)
        {
            res = AARUF_ERROR_CANNOT_READ_BLOCK;
            break;
        }

        memcpy(&table, payload + skew_offset, sizeof(table));
        skew_offset += sizeof(table);

        if(table.entries == 0) continue;

        const size_t padded = ((table.entries + 3u) & ~3u) * sizeof(uint16_t);

        if(skew_offset + padded > header.length)
        {
            res = AARUF_ERROR_CANNOT_READ_BLOCK;
            break;
        }

        loaded->skew_tables[i] = malloc(table.entries * sizeof(uint16_t));

        if(loaded->skew_tables[i] == NULL)
        {
            res = AARUF_ERROR_NOT_ENOUGH_MEMORY;
            break;
        }

        memcpy(loaded->skew_tables[i], payload + skew_offset, table.entries * sizeof(uint16_t));
        loaded->skew_entries[i] = table.entries;
        skew_offset += padded;

        // Its positions a permutation of 0..positions-1
        if(!tl_valid_skew_table(loaded->skew_tables[i], table.entries)) res = AARUF_ERROR_CANNOT_READ_BLOCK;
    }

    // Piece tables, after the skew tables
    for(int i = 0; res == AARUF_STATUS_OK && i < header.pieceTables; i++)
    {
        TrackLayoutPieceTable table;

        if(skew_offset + sizeof(table) > header.length)
        {
            res = AARUF_ERROR_CANNOT_READ_BLOCK;
            break;
        }

        memcpy(&table, payload + skew_offset, sizeof(table));
        skew_offset += sizeof(table);

        if(table.entries == 0) continue;

        const size_t padded = ((table.entries + 1u) & ~1u) * sizeof(TrackLayoutPiece);

        if(skew_offset + padded > header.length)
        {
            res = AARUF_ERROR_CANNOT_READ_BLOCK;
            break;
        }

        loaded->piece_tables[i] = malloc(table.entries * sizeof(TrackLayoutPiece));

        if(loaded->piece_tables[i] == NULL)
        {
            res = AARUF_ERROR_NOT_ENOUGH_MEMORY;
            break;
        }

        memcpy(loaded->piece_tables[i], payload + skew_offset, table.entries * sizeof(TrackLayoutPiece));
        loaded->piece_entries[i] = table.entries;
        skew_offset += padded;

        if(!tl_valid_piece_table(loaded->piece_tables[i], table.entries)) res = AARUF_ERROR_CANNOT_READ_BLOCK;
    }

    // The filler table, after the piece tables: each sector once
    uint64_t filler_count = 0;

    if(res == AARUF_STATUS_OK && header.fillerTables > 1) res = AARUF_ERROR_CANNOT_READ_BLOCK;

    if(res == AARUF_STATUS_OK && header.fillerTables == 1)
    {
        TrackLayoutFillerTable table;

        if(skew_offset + sizeof(table) > header.length) res = AARUF_ERROR_CANNOT_READ_BLOCK;

        if(res == AARUF_STATUS_OK)
        {
            memcpy(&table, payload + skew_offset, sizeof(table));
            skew_offset += sizeof(table);

            if(table.entries > header.sectors ||
               skew_offset + (uint64_t)table.entries * sizeof(TrackLayoutFiller) > header.length)
                res = AARUF_ERROR_CANNOT_READ_BLOCK;
            else
                filler_count = table.entries;
        }

        for(uint64_t i = 0; res == AARUF_STATUS_OK && i < filler_count; i++)
        {
            TrackLayoutFiller       filler;
            TrackLayoutFillerEntry *link = NULL;

            memcpy(&filler, payload + skew_offset, sizeof(filler));
            skew_offset += sizeof(filler);

            HASH_FIND(hh, loaded->fillers, &filler.sector, sizeof(uint64_t), link);

            if(link != NULL)
            {
                res = AARUF_ERROR_CANNOT_READ_BLOCK;
                break;
            }

            link = calloc(1, sizeof(TrackLayoutFillerEntry));

            if(link == NULL)
            {
                res = AARUF_ERROR_NOT_ENOUGH_MEMORY;
                break;
            }

            link->sector = filler.sector;
            link->filler = filler.filler;
            HASH_ADD(hh, loaded->fillers, sector, sizeof(link->sector), link);
        }
    }

    if(res == AARUF_STATUS_OK && skew_offset != header.length) res = AARUF_ERROR_CANNOT_READ_BLOCK;

    // The mappings must be a valid set, as aaruf_set_floppy_mappings() would take it
    uint64_t user_end = 0;
    bool     has_user = false;

    if(res == AARUF_STATUS_OK && header.mappings > 0)
    {
        loaded->mappings = malloc(mappings_size);

        if(loaded->mappings == NULL)
            res = AARUF_ERROR_NOT_ENOUGH_MEMORY;
        else
        {
            memcpy(loaded->mappings, payload, mappings_size);
            loaded->mapping_count = header.mappings;

            if(!tl_validate_mappings(loaded->mappings, header.mappings, loaded->skew_tables, loaded->skew_entries,
                                     loaded->piece_tables, loaded->piece_entries, &user_end,
                                     &loaded->mapped_overflow, &has_user))
                res = AARUF_ERROR_CANNOT_READ_BLOCK;
        }
    }

    loaded->next_loose = loaded->mapped_overflow;

    const uint64_t total = ctx->no_user_data_ddt ? 0
                                                 : ctx->user_data_ddt_header.negative + ctx->image_info.Sectors +
                                                       ctx->user_data_ddt_header.overflow;
    const uint64_t overflow_start = ctx->user_data_ddt_header.negative + ctx->image_info.Sectors;

    uint64_t linked = 0;

    for(uint32_t t = 0; res == AARUF_STATUS_OK && t < header.tracks; t++)
    {
        TrackLayoutTrack track;
        memcpy(&track, payload + mappings_size + t * sizeof(TrackLayoutTrack), sizeof(TrackLayoutTrack));

        if(track.firstSector + track.sectorCount > header.sectors)
        {
            res = AARUF_ERROR_CANNOT_READ_BLOCK;
            break;
        }

        TrackLayoutTrackEntry *entry = calloc(1, sizeof(TrackLayoutTrackEntry));

        if(entry == NULL || !track_layout_reserve(entry, track.sectorCount))
        {
            free(entry);
            res = AARUF_ERROR_NOT_ENOUGH_MEMORY;
            break;
        }

        entry->key               = track_layout_key(track.head, track.track, track.subtrack);
        entry->info.head         = track.head;
        entry->info.track        = track.track;
        entry->info.subtrack     = track.subtrack;
        entry->info.encoding     = track.encoding;
        entry->info.flags        = track.flags;
        entry->info.sectorCount  = track.sectorCount;
        entry->info.dataRateKbps = track.dataRateKbps;
        entry->info.rpm          = track.rpm;

        TrackLayoutTrackEntry *duplicate = NULL;
        HASH_FIND(hh, loaded->tracks, &entry->key, sizeof(entry->key), duplicate);

        if(duplicate != NULL)
        {
            track_layout_free_entry(entry);
            res = AARUF_ERROR_CANNOT_READ_BLOCK;
            break;
        }

        HASH_ADD(hh, loaded->tracks, key, sizeof(entry->key), entry);

        if(track.sectorCount > 0)
            memcpy(entry->sectors,
                   payload + mappings_size + tracks_size + track.firstSector * sizeof(TrackLayoutSector),
                   track.sectorCount * sizeof(TrackLayoutSector));

        for(uint32_t i = 0; i < track.sectorCount; i++)
        {
            const TrackLayoutSector *sector = &entry->sectors[i];

            if(sector->ddtIndex == UINT64_MAX) continue;

            // Every address must be inside the DDT
            if(sector->ddtIndex >= total)
            {
                res = AARUF_ERROR_CANNOT_READ_BLOCK;
                break;
            }

            // A filler is at a loose address of the sector's track
            TrackLayoutFillerEntry *link = NULL;

            if(sector->twinIndex == 0) HASH_FIND(hh, loaded->fillers, &sector->ddtIndex, sizeof(uint64_t), link);

            if(link != NULL)
            {
                if(link->filler >= total || link->filler < overflow_start ||
                   link->filler - overflow_start < loaded->mapped_overflow)
                {
                    res = AARUF_ERROR_CANNOT_READ_BLOCK;
                    break;
                }

                const uint64_t loose = link->filler - overflow_start;

                if(!tl_own_loose(entry, loose))
                {
                    res = AARUF_ERROR_NOT_ENOUGH_MEMORY;
                    break;
                }

                if(loose + 1 > loaded->next_loose) loaded->next_loose = loose + 1;

                linked++;
            }

            // Overflow addresses past the ones the mappings reserve are the track's own loose addresses
            if(sector->twinIndex == 0 && sector->ddtIndex >= overflow_start &&
               sector->ddtIndex - overflow_start >= loaded->mapped_overflow)
            {
                const uint64_t loose = sector->ddtIndex - overflow_start;

                if(!tl_own_loose(entry, loose))
                {
                    res = AARUF_ERROR_NOT_ENOUGH_MEMORY;
                    break;
                }

                if(loose + 1 > loaded->next_loose) loaded->next_loose = loose + 1;
            }
        }
    }

    // Every filler belongs to a sector of a track
    if(res == AARUF_STATUS_OK && linked != filler_count) res = AARUF_ERROR_CANNOT_READ_BLOCK;

    free(payload);

    if(res != AARUF_STATUS_OK) tl_free_loaded(loaded);

    return res;
}

/** Loads the block at offset, trying erasure coding recovery when it is damaged. */
static int32_t tl_load(aaruformat_context *ctx, const uint64_t offset, TrackLayoutLoaded *loaded)
{
    uint8_t *raw        = NULL;
    size_t   raw_length = 0;
    int32_t  res        = tl_read_raw_block(ctx, offset, &raw, &raw_length);

    if(res == AARUF_STATUS_OK) res = tl_parse_block(ctx, raw, raw_length, loaded);

    free(raw);

    if(res == AARUF_STATUS_OK || !ctx->ec_recovery_available) return res;

    uint8_t *recovered      = NULL;
    uint32_t recovered_size = 0;

    if(ec_recover_meta_block(ctx, offset, &recovered, &recovered_size) != AARUF_STATUS_OK || recovered == NULL)
        return res;

    TRACE("EC recovery succeeded for the track layout block at offset %" PRIu64, offset);

    res = tl_parse_block(ctx, recovered, recovered_size, loaded);
    free(recovered);
    return res;
}

/**
 * @brief Loads the track layout block indexed by entry into the context.
 *
 * A damaged block is not fatal: every sector stays readable by address, so the image is opened without its layout.
 */
void process_track_layout(aaruformat_context *ctx, const IndexEntry *entry)
{
    TRACE("Entering process_track_layout(%p, %" PRIu64 ")", ctx, entry->offset);

    TrackLayoutLoaded loaded;
    const int32_t     res = tl_load(ctx, entry->offset, &loaded);

    if(res != AARUF_STATUS_OK)
    {
        FATAL("Could not load the track layout at %" PRIu64 " (%d), opening without it", entry->offset, res);
        return;
    }

    free_track_layout(ctx);
    ctx->track_layout           = loaded.tracks;
    ctx->floppy_mappings        = loaded.mappings;
    ctx->floppy_mapping_count   = loaded.mapping_count;
    ctx->floppy_mapped_overflow = loaded.mapped_overflow;
    ctx->floppy_next_loose      = loaded.next_loose;
    ctx->dirty_track_layout     = false;

    // The context takes the tables
    memcpy(ctx->floppy_skew_tables, loaded.skew_tables, sizeof(loaded.skew_tables));
    memcpy(ctx->floppy_skew_entries, loaded.skew_entries, sizeof(loaded.skew_entries));
    memcpy(ctx->floppy_piece_tables, loaded.piece_tables, sizeof(loaded.piece_tables));
    memcpy(ctx->floppy_piece_entries, loaded.piece_entries, sizeof(loaded.piece_entries));
    ctx->floppy_fillers = loaded.fillers;

    TRACE("Exiting process_track_layout(): %u tracks", HASH_COUNT(ctx->track_layout));
}

/** @brief Verifies the track layout block at offset: CRCs, structure, mappings and addresses. */
int32_t verify_track_layout(aaruformat_context *ctx, const uint64_t offset)
{
    TrackLayoutLoaded loaded;
    const int32_t     res = tl_load(ctx, offset, &loaded);

    if(res == AARUF_STATUS_OK) tl_free_loaded(&loaded);

    return res;
}
