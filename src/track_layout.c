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
}
