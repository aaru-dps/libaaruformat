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

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <aaruformat.h>
#include "internal.h"
#include "log.h"
#include "uthash.h"

/* The structures are shared with other languages: their sizes and offsets are part of the API (C99 has no
 * static_assert, so a wrong size makes an array of negative size). */
#define TL_CHECK(name, condition) typedef char tl_check_##name[(condition) ? 1 : -1]

TL_CHECK(header_size, sizeof(TrackLayoutHeader) == 56);
TL_CHECK(mapping_size, sizeof(TrackLayoutMapping) == 32);
TL_CHECK(mapping_region, offsetof(TrackLayoutMapping, region) == 22);
TL_CHECK(track_size, sizeof(TrackLayoutTrack) == 32);
TL_CHECK(track_encoding, offsetof(TrackLayoutTrack, encoding) == 16);
TL_CHECK(sector_size, sizeof(TrackLayoutSector) == 32);
TL_CHECK(sector_encoding, offsetof(TrackLayoutSector, encoding) == 28);
TL_CHECK(track_info_size, sizeof(FloppyTrackInfo) == 24);
TL_CHECK(track_info_encoding, offsetof(FloppyTrackInfo, encoding) == 8);
TL_CHECK(sector_info_size, sizeof(FloppySectorInfo) == 48);
TL_CHECK(sector_info_id_cylinder, offsetof(FloppySectorInfo, idCylinder) == 28);
TL_CHECK(sector_info_address_kind, offsetof(FloppySectorInfo, addressKind) == 40);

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

/** Number of tracks a mapping covers. */
static uint64_t tl_mapping_tracks(const TrackLayoutMapping *mapping)
{
    return (uint64_t)(mapping->lastCylinder - mapping->firstCylinder + 1) *
           (uint64_t)(mapping->lastHead - mapping->firstHead + 1);
}

/** Number of addresses a mapping produces. */
static uint64_t tl_mapping_sectors(const TrackLayoutMapping *mapping)
{
    return tl_mapping_tracks(mapping) * mapping->sectorsPerTrack;
}

/**
 * Address a mapping gives to a sector, if it covers it. Only subtrack 0 is ever covered, and only when the ID's
 * cylinder and head are the physical ones: the caller checks both.
 */
bool track_layout_mapping_address(const TrackLayoutMapping *mapping, const uint32_t head, const uint16_t track,
                                  const uint16_t id_sector, uint64_t *address)
{
    if(track < mapping->firstCylinder || track > mapping->lastCylinder) return false;
    if(head < mapping->firstHead || head > mapping->lastHead) return false;
    if(id_sector < mapping->firstSectorId ||
       (uint32_t)id_sector > (uint32_t)mapping->firstSectorId + mapping->sectorsPerTrack - 1)
        return false;

    const uint64_t cylinders = (uint64_t)mapping->lastCylinder - mapping->firstCylinder + 1;
    const uint64_t heads     = (uint64_t)mapping->lastHead - mapping->firstHead + 1;
    const uint64_t cylinder  = track - mapping->firstCylinder;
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

    *address = mapping->firstLba + ordinal * mapping->sectorsPerTrack + (id_sector - mapping->firstSectorId);
    return true;
}

/**
 * Inverse of track_layout_mapping_address(): the physical track and the sector ID a mapping gives an address. False
 * if the address is outside the mapping.
 */
bool track_layout_mapping_location(const TrackLayoutMapping *mapping, const uint64_t address, uint32_t *head,
                                   uint16_t *track, uint16_t *id_sector)
{
    if(address < mapping->firstLba || address >= mapping->firstLba + tl_mapping_sectors(mapping)) return false;

    const uint64_t cylinders = (uint64_t)mapping->lastCylinder - mapping->firstCylinder + 1;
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
    *track     = (uint16_t)(mapping->firstCylinder + cylinder);
    *id_sector = (uint16_t)(mapping->firstSectorId + relative % mapping->sectorsPerTrack);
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
    if(mapping->sizeCode > 7) return false;

    for(int i = 0; i < 7; i++)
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

/**
 * Validates a set of mappings (rules 1 to 6 of the mapping validation) and computes the user and overflow sizes it
 * needs: the end of the User run (0 if there is none) and the end of the Overflow run.
 */
static bool tl_validate_mappings(const TrackLayoutMapping *mappings, const size_t count, uint64_t *user_end,
                                 uint64_t *overflow_end, bool *has_user)
{
    *user_end     = 0;
    *overflow_end = 0;
    *has_user     = false;

    if(count > 255) return false;

    for(size_t i = 0; i < count; i++)
    {
        if(!tl_mapping_well_formed(&mappings[i])) return false;

        // No (track, head, R) covered twice, whatever the regions
        for(size_t j = 0; j < i; j++)
        {
            const TrackLayoutMapping *a = &mappings[i];
            const TrackLayoutMapping *b = &mappings[j];

            if(tl_ranges_overlap(a->firstCylinder, a->lastCylinder, b->firstCylinder, b->lastCylinder) &&
               tl_ranges_overlap(a->firstHead, a->lastHead, b->firstHead, b->lastHead) &&
               tl_ranges_overlap(a->firstSectorId, (uint32_t)a->firstSectorId + a->sectorsPerTrack - 1,
                                 b->firstSectorId, (uint32_t)b->firstSectorId + b->sectorsPerTrack - 1))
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
 *   and order, a size code up to 7, reserved bytes 0, and addresses that fit in 64 bits;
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

    if(!tl_validate_mappings(mappings, count, &user_end, &overflow_end, &has_user))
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
