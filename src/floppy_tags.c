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
 * @file floppy_tags.c
 * @brief Per-sector tags of floppy formats: address and data marks, data checksums, Amiga sector labels, Apple II
 *        volume numbers, Commodore disk IDs and weak bit masks.
 *
 * Each kind of tag is kept as one record per user and overflow sector, indexed by sector address like the Apple
 * tags, and written as one data block of its own data type whose sectorSize is the record width.
 *
 * Tags of a fixed size (Amiga sector label, Apple II volume, Commodore disk ID) are records of exactly that size, as
 * the Apple tags are. Tags whose length depends on the format (marks, checksums, weak bit masks) can differ between
 * sectors of one image, FM and MFM tracks for example: their records are a little-endian 16-bit length followed by the
 * tag, zero padded, all as wide as the longest tag written, and they are widened when a longer one arrives. A length of
 * 0 means the sector has no such tag.
 */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <aaruformat.h>
#include "internal.h"
#include "log.h"

/** One kind of floppy tag. */
typedef struct
{
    int32_t  tag;        ///< SectorTagType.
    uint16_t data_type;  ///< DataType of its block.
    uint32_t size;       ///< Fixed size in bytes, 0 for tags of variable length.
} FloppyTagKind;

static const FloppyTagKind floppy_tag_kinds[FLOPPY_TAG_KINDS] = {
    {kSectorTagFloppyAddressMark,  kDataTypeFloppyAddressMark,   0},
    {   kSectorTagFloppyDataMark,     kDataTypeFloppyDataMark,   0},
    {kSectorTagFloppyDataChecksum, kDataTypeFloppyDataChecksum,   0},
    {  kSectorTagAmigaSectorLabel,   kDataTypeAmigaSectorLabel,  16},
    {     kSectorTagAppleIIVolume,      kDataTypeAppleIIVolume,   1},
    {   kSectorTagCommodoreDiskId,    kDataTypeCommodoreDiskId,   2},
    {    kSectorTagFloppyWeakMask,     kDataTypeFloppyWeakMask,   0},
};

/** Kind of a sector tag, -1 if it is not a floppy tag. */
int floppy_tag_kind(const int32_t tag)
{
    for(int kind = 0; kind < FLOPPY_TAG_KINDS; kind++)
        if(floppy_tag_kinds[kind].tag == tag) return kind;

    return -1;
}

/** Kind of a block data type, -1 if it is not a floppy tag block. */
int floppy_tag_kind_from_data_type(const uint16_t data_type)
{
    for(int kind = 0; kind < FLOPPY_TAG_KINDS; kind++)
        if(floppy_tag_kinds[kind].data_type == data_type) return kind;

    return -1;
}

/** Data type of the block of a kind. */
uint16_t floppy_tag_data_type(const int kind) { return floppy_tag_kinds[kind].data_type; }

/** Sector tag of a kind. */
int32_t floppy_tag_sector_tag(const int kind) { return floppy_tag_kinds[kind].tag; }

/** Fixed size of a kind, 0 if its tags have variable length. */
uint32_t floppy_tag_fixed_size(const int kind) { return floppy_tag_kinds[kind].size; }

/** Number of records of every kind: one per user and overflow sector. */
uint64_t floppy_tag_records(const aaruformat_context *ctx)
{
    return ctx->image_info.Sectors + ctx->user_data_ddt_header.overflow;
}

/**
 * Makes the records of a kind at least width bytes wide, keeping every tag already stored, and creates them when they
 * do not exist yet. Fixed-size kinds always have records of their size.
 */
int32_t floppy_tag_ensure_width(aaruformat_context *ctx, const int kind, uint32_t width)
{
    if(floppy_tag_kinds[kind].size != 0) width = floppy_tag_kinds[kind].size;

    if(width > FLOPPY_TAG_MAX_RECORD) return AARUF_ERROR_INCORRECT_DATA_SIZE;

    if(ctx->floppy_tags[kind] != NULL && width <= ctx->floppy_tag_width[kind]) return AARUF_STATUS_OK;

    const uint64_t count   = floppy_tag_records(ctx);
    uint8_t       *records = calloc(count == 0 ? 1 : count, width);

    if(records == NULL) return AARUF_ERROR_NOT_ENOUGH_MEMORY;

    if(ctx->floppy_tags[kind] != NULL)
        for(uint64_t i = 0; i < count; i++)
            memcpy(records + i * width, ctx->floppy_tags[kind] + i * ctx->floppy_tag_width[kind],
                   ctx->floppy_tag_width[kind]);

    free(ctx->floppy_tags[kind]);
    ctx->floppy_tags[kind]      = records;
    ctx->floppy_tag_width[kind] = width;

    return AARUF_STATUS_OK;
}

/** Record of a kind for a sector address (user or overflow), NULL if there are none or it is outside them. */
uint8_t *floppy_tag_slot(const aaruformat_context *ctx, const int kind, const uint64_t sector_address)
{
    if(ctx->floppy_tags[kind] == NULL || sector_address >= floppy_tag_records(ctx)) return NULL;

    return ctx->floppy_tags[kind] + sector_address * ctx->floppy_tag_width[kind];
}

/** Stores a tag of a kind for a sector address (user or overflow). */
int32_t floppy_tag_write(aaruformat_context *ctx, const int kind, const uint64_t sector_address, const uint8_t *data,
                         const uint32_t length)
{
    const uint32_t fixed = floppy_tag_kinds[kind].size;

    if(fixed != 0 ? length != fixed : length == 0 || length > UINT16_MAX) return AARUF_ERROR_INCORRECT_DATA_SIZE;

    if(sector_address >= floppy_tag_records(ctx)) return AARUF_ERROR_SECTOR_OUT_OF_BOUNDS;

    const int32_t res = floppy_tag_ensure_width(ctx, kind, fixed != 0 ? fixed : length + 2);

    if(res != AARUF_STATUS_OK) return res;

    uint8_t *slot = floppy_tag_slot(ctx, kind, sector_address);

    if(fixed != 0)
        memcpy(slot, data, fixed);
    else
    {
        memset(slot, 0, ctx->floppy_tag_width[kind]);
        slot[0] = (uint8_t)(length & 0xFF);
        slot[1] = (uint8_t)(length >> 8);
        memcpy(slot + 2, data, length);
    }

    ctx->dirty_floppy_tags = true;

    return AARUF_STATUS_OK;
}

/**
 * Reads a tag of a kind for a sector address (user or overflow). As for the other tags, a NULL buffer or one of
 * another size returns AARUF_ERROR_INCORRECT_DATA_SIZE with the tag's size in *length; tags of variable length accept
 * any buffer large enough and set *length to their length.
 */
int32_t floppy_tag_read(const aaruformat_context *ctx, const int kind, const uint64_t sector_address, uint8_t *buffer,
                        uint32_t *length)
{
    const uint32_t fixed = floppy_tag_kinds[kind].size;
    const uint8_t *slot  = floppy_tag_slot(ctx, kind, sector_address);

    if(fixed != 0)
    {
        if(*length != fixed || buffer == NULL)
        {
            *length = fixed;
            return AARUF_ERROR_INCORRECT_DATA_SIZE;
        }

        if(slot == NULL) return AARUF_ERROR_SECTOR_TAG_NOT_PRESENT;

        memcpy(buffer, slot, fixed);
        return AARUF_STATUS_OK;
    }

    if(slot == NULL) return AARUF_ERROR_SECTOR_TAG_NOT_PRESENT;

    const uint32_t tag_length = (uint32_t)slot[0] | (uint32_t)slot[1] << 8;

    if(tag_length == 0 || tag_length + 2 > ctx->floppy_tag_width[kind]) return AARUF_ERROR_SECTOR_TAG_NOT_PRESENT;

    if(buffer == NULL || *length < tag_length)
    {
        *length = tag_length;
        return AARUF_ERROR_INCORRECT_DATA_SIZE;
    }

    memcpy(buffer, slot + 2, tag_length);
    *length = tag_length;

    return AARUF_STATUS_OK;
}

/**
 * Takes the decompressed payload of a floppy tag block when opening an image. Returns false, without taking it, if
 * the block does not fit the image.
 */
bool floppy_tag_load(aaruformat_context *ctx, const int kind, const BlockHeader *header, uint8_t *data)
{
    const uint32_t width = header->sectorSize;
    const uint32_t fixed = floppy_tag_kinds[kind].size;

    if(fixed != 0 ? width != fixed : width < 3 || width > FLOPPY_TAG_MAX_RECORD) return false;

    if((uint64_t)header->length != floppy_tag_records(ctx) * width) return false;

    free(ctx->floppy_tags[kind]);
    ctx->floppy_tags[kind]                              = data;
    ctx->floppy_tag_width[kind]                         = width;
    ctx->readableSectorTags[floppy_tag_kinds[kind].tag] = true;

    return true;
}

/** Frees every floppy tag. */
void free_floppy_tags(aaruformat_context *ctx)
{
    for(int kind = 0; kind < FLOPPY_TAG_KINDS; kind++)
    {
        free(ctx->floppy_tags[kind]);
        ctx->floppy_tags[kind]      = NULL;
        ctx->floppy_tag_width[kind] = 0;
    }
}
