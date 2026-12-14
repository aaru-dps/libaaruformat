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

/** Frees the whole track layout and the mappings. */
void free_track_layout(aaruformat_context *ctx)
{
    if(ctx == NULL) return;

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

/** Cylinder the ID fields of a physical track a mapping covers give: the track, or half of it, double stepped. */
static uint16_t tl_mapping_id_cylinder(const TrackLayoutMapping *mapping, const uint16_t track)
{
    return mapping->flags & kFloppyMappingDoubleStep ? (uint16_t)(track / 2) : track;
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

    if(mapping->skewTable == 0) return NULL;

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

        if(relative >= mapping->firstLba && relative - mapping->firstLba < tl_mapping_sectors(mapping))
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

/** Checks one mapping on its own (rule 2 of the mapping validation). */
static bool tl_mapping_well_formed(const TrackLayoutMapping *mapping)
{
    if(mapping->firstCylinder > mapping->lastCylinder || mapping->firstHead > mapping->lastHead) return false;
    if(mapping->sectorsPerTrack == 0 || mapping->sectorSize == 0) return false;
    if((uint32_t)mapping->firstSectorId + mapping->sectorsPerTrack - 1 > 0xFFFF) return false;
    if(mapping->region > kFloppyMappingRegionOverflow) return false;
    if(mapping->order > kFloppyTrackOrderSidesSerpentine) return false;
    if(mapping->sizeCode > 7) return false;

    if(mapping->flags & ~(kFloppyMappingAnyIdCylinder | kFloppyMappingAnyIdHead | kFloppyMappingDoubleStep))
        return false;

    // Double stepped, the last track is on the step of the first
    if(mapping->flags & kFloppyMappingDoubleStep && (mapping->lastCylinder - mapping->firstCylinder) % 2 != 0)
        return false;

    for(int i = 0; i < 5; i++)
        if(mapping->reserved[i] != 0) return false;

    // The last address must not overflow 64 bits
    if(mapping->firstLba > UINT64_MAX - tl_mapping_sectors(mapping)) return false;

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
                                 uint16_t *const *skew_tables, const uint16_t *skew_entries, uint64_t *user_end,
                                 uint64_t *overflow_end, bool *has_user)
{
    *user_end     = 0;
    *overflow_end = 0;
    *has_user     = false;

    if(count > 255) return false;

    for(size_t i = 0; i < count; i++)
    {
        if(!tl_mapping_well_formed(&mappings[i])) return false;

        // A skew table must exist, have a position for every sector of the mapping, and its last ID fit in 16 bits
        if(mappings[i].skewTable != 0)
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

            // The sector IDs a mapping spans: its skew table's entries, gaps included
            const uint32_t ids_a = a->skewTable != 0 ? skew_entries[a->skewTable - 1] : a->sectorsPerTrack;
            const uint32_t ids_b = b->skewTable != 0 ? skew_entries[b->skewTable - 1] : b->sectorsPerTrack;

            if(tl_tracks_overlap(a, b) &&
               tl_ranges_overlap(a->firstHead, a->lastHead, b->firstHead, b->lastHead) &&
               tl_ranges_overlap(a->firstSectorId, (uint32_t)a->firstSectorId + ids_a - 1, b->firstSectorId,
                                 (uint32_t)b->firstSectorId + ids_b - 1))
                return false;
        }
    }

    // Within each region the addresses form one run from 0, with no gap and no overlap: following the mappings by
    // their first address, each one must start where the previous one ends
    for(uint8_t region = kFloppyMappingRegionUser; region <= kFloppyMappingRegionOverflow; region++)
    {
        uint64_t end     = 0;
        size_t   reached = 0;

        for(;;)
        {
            const TrackLayoutMapping *next = NULL;

            for(size_t i = 0; i < count; i++)
                if(mappings[i].region == region && mappings[i].firstLba == end)
                {
                    if(next != NULL) return false;  // Two mappings start at the same address

                    next = &mappings[i];
                }

            if(next == NULL) break;

            end += tl_mapping_sectors(next);
            reached++;
        }

        // A mapping of this region the run from address 0 does not reach leaves a gap or overlaps another one
        size_t in_region = 0;

        for(size_t i = 0; i < count; i++)
            if(mappings[i].region == region) in_region++;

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

/**
 * @brief Sets the address mappings of a floppy image.
 *
 * A mapping gives the sectors of a range of tracks and heads fixed addresses, among the user sectors or in the
 * overflow area. The set is validated as a whole, and rejected without changing anything, unless:
 * - it has at most 255 mappings (none clears them);
 * - every mapping is well formed: ranges in order, sizes not zero, the last sector ID fits in 16 bits, known region
 *   and order, a size code up to 7, known flags, reserved bytes 0, and addresses that fit in 64 bits;
 * - no (track, head, sector ID) is covered by two mappings;
 * - within each region the addresses form one run from 0, without gaps or overlaps.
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

    if(!tl_validate_mappings(mappings, count, ctx->floppy_skew_tables, ctx->floppy_skew_entries, &user_end,
                             &overflow_end, &has_user))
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

/**
 * Canonical address a mapping gives a sector (rule 3 of the address assignment), in the ordinary API's terms.
 * False if no mapping covers it.
 */
static bool tl_canonical_address(const aaruformat_context *ctx, const uint32_t head, const uint16_t track,
                                 const uint8_t subtrack, const FloppySectorInfo *sector, uint64_t *address)
{
    if(subtrack != 0 || sector->flags & kFloppySectorNoIdField) return false;

    for(uint8_t i = 0; i < ctx->floppy_mapping_count; i++)
    {
        const TrackLayoutMapping *mapping = &ctx->floppy_mappings[i];
        uint64_t                  relative;

        // The ID's cylinder and head must be the physical ones, unless the mapping does not check them
        if(!(mapping->flags & kFloppyMappingAnyIdCylinder) &&
           sector->idCylinder != tl_mapping_id_cylinder(mapping, track))
            continue;
        if(!(mapping->flags & kFloppyMappingAnyIdHead) && sector->idHead != head) continue;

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

        const uint64_t address = tl_address_of_index(ctx, sector->ddtIndex);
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
 * Addresses, in physical order: a sector with no data field gets none; one with no ID field gets the next loose
 * overflow address; one a mapping covers gets the mapping's address, or the next twin of it when an earlier sector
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

    if(!ctx->no_user_data_ddt) res = tl_release_track(ctx, entry);

    if(res != AARUF_STATUS_OK) return res;

    // First pass: canonical addresses, and how many loose ones are needed
    uint64_t *addresses = calloc(count == 0 ? 1 : count, sizeof(uint64_t));
    uint32_t *twins     = calloc(count == 0 ? 1 : count, sizeof(uint32_t));
    bool     *loose     = calloc(count == 0 ? 1 : count, sizeof(bool));

    if(addresses == NULL || twins == NULL || loose == NULL)
    {
        free(addresses);
        free(twins);
        free(loose);
        return AARUF_ERROR_NOT_ENOUGH_MEMORY;
    }

    uint32_t loose_needed = 0;
    bool     mapped       = true;

    for(size_t i = 0; i < count; i++)
    {
        if(sectors[i].flags & kFloppySectorNoDataField)
        {
            addresses[i] = UINT64_MAX;
            continue;
        }

        if(!tl_canonical_address(ctx, info->head, info->track, info->subtrack, &sectors[i], &addresses[i]))
        {
            loose[i] = true;
            loose_needed++;
            mapped = false;
            continue;
        }

        // A repeated ID is the next twin of the first sector with that address
        for(size_t j = 0; j < i; j++)
            if(!loose[j] && addresses[j] == addresses[i]) twins[i]++;

        if(twins[i] > 0) mapped = false;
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
            if(!loose[i]) continue;

            const uint64_t index = taken < reused ? entry->loose[taken] : next++;

            addresses[i] = ctx->image_info.Sectors + index;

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

        res = tl_write_sector_data(ctx, addresses[i], twins[i], long_sectors, data + sector->offset, sector->status,
                                   sector->length);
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

        if(record->ddtIndex != UINT64_MAX && length > 0)
        {
            const int32_t res = tl_write_sector_data(ctx, tl_address_of_index(ctx, record->ddtIndex),
                                                     record->twinIndex, long_sector, data, sector.status, length);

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

    uint64_t address = UINT64_MAX;
    uint32_t twin    = 0;
    int32_t  res     = AARUF_STATUS_OK;

    if(!(sector.flags & kFloppySectorNoDataField))
    {
        if(tl_canonical_address(ctx, head, track, subtrack, &sector, &address))
        {
            for(uint32_t i = 0; i < count; i++)
                if(entry->sectors[i].ddtIndex == tl_index_of_address(ctx, address)) twin++;
        }
        else
        {
            res = tl_new_loose(ctx, entry, &address);

            if(res != AARUF_STATUS_OK) return res;
        }

        if(length > 0)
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
                                    const uint8_t size_code)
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

    entry->info.sectorCount++;
    entry->info.flags &= (uint16_t)~(kFloppyTrackUnformatted | kFloppyTrackMapped);
    if(tl_track_mapped(ctx, entry)) entry->info.flags |= kFloppyTrackMapped;

    ctx->dirty_track_layout = true;
}

/**
 * Gives a sector written by address its record in the track layout, when a mapping covers the address and the sector
 * has none yet. The record has the ID the mapping inverts to (see tl_add_generated_record()). Writes made by the track
 * layout itself and twin writes add nothing.
 */
void track_layout_note_lba_write(aaruformat_context *ctx, const uint64_t sector_address)
{
    if(ctx->floppy_mapping_count == 0 || ctx->track_layout_writing || ctx->twin_write_active) return;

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
                                tl_mapping_id_cylinder(mapping, track), id_sector, mapping->sizeCode);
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

    uint8_t status = SectorStatusNotDumped;
    res = tl_read_sector_data(ctx, sector.sectorAddress, sector.twinIndex, long_sector, data, length, &status);

    return res;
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
        uint8_t  status        = SectorStatusNotDumped;

        res = tl_read_sector_data(ctx, infos[i].sectorAddress, infos[i].twinIndex, long_sectors,
                                  data + infos[i].offset, &sector_length, &status);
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

    if(head > UINT8_MAX || !tl_canonical_address(ctx, head, track, 0, &sector, address))
        return AARUF_ERROR_SECTOR_NOT_FOUND;

    if(address_kind != NULL)
        *address_kind = *address >= ctx->image_info.Sectors ? kFloppyAddressOverflow : kFloppyAddressUser;

    return AARUF_STATUS_OK;
}

/**
 * @brief Finds the physical sector that an address (and twin instance) of the ordinary API holds.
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

    const uint64_t         index = tl_index_of_address(ctx, address);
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
 * The payload is the mappings, the tracks sorted by head, track and subtrack, and every track's sectors in physical
 * order, compressed as a whole. An image with neither mappings nor tracks gets no block, and loses the feature bit.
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

    TrackLayoutHeader header;
    memset(&header, 0, sizeof(TrackLayoutHeader));
    header.identifier = TrackLayoutBlock;
    header.mappings   = ctx->floppy_mapping_count;
    header.skewTables = skew_tables;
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

    for(int i = 0; i < 255; i++) free(loaded->skew_tables[i]);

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
                                     &user_end,
                                     &loaded->mapped_overflow, &has_user))
                res = AARUF_ERROR_CANNOT_READ_BLOCK;
        }
    }

    loaded->next_loose = loaded->mapped_overflow;

    const uint64_t total = ctx->no_user_data_ddt ? 0
                                                 : ctx->user_data_ddt_header.negative + ctx->image_info.Sectors +
                                                       ctx->user_data_ddt_header.overflow;
    const uint64_t overflow_start = ctx->user_data_ddt_header.negative + ctx->image_info.Sectors;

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
