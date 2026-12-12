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
 * @file bitstream.c
 * @brief The bitstream data block (BITS): one bitstream per head, track and subtrack.
 *
 * Reading: the block is read the first time a bitstream is asked for. Each bitstream's streams are in one
 * DataStreamPayloadBlock of data type BitstreamData, read when that bitstream is read.
 *
 * Writing: aaruf_write_bitstream() keeps the bitstream in memory, replacing any earlier one of the same track, whether
 * written in this session or already in the image. When the image is closed, write_bitstream_blocks() writes the
 * payloads of the new ones and a new block listing every bitstream. Bitstreams already in the image keep their
 * payloads where they are.
 */

#include <inttypes.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "aaruformat/context.h"
#include "aaruformat/errors.h"
#include "aaruformat/structs/index.h"
#include "consts.h"
#include "decls.h"
#include "erasure_internal.h"
#include "internal.h"
#include "log.h"
#include "utarray.h"

/** Size in bytes of one cell time run in the payload. */
#define BITSTREAM_RUN_SIZE 12u
/** Size in bytes of one source in the payload. */
#define BITSTREAM_SOURCE_SIZE 16u
/** Construction values defined by the specification. */
#define BITSTREAM_MAX_CONSTRUCTION kBitstreamConstructionJoint
/** Flags defined by the specification. */
#define BITSTREAM_KNOWN_FLAGS (kBitstreamHasWeakMask | kBitstreamHasWriteSplice)

static void bitstream_record_dtor(void *element)
{
    if(element == NULL) return;

    BitstreamRecord *record = element;
    free(record->payload);
    free(record->provenance);
    record->payload    = NULL;
    record->provenance = NULL;
}

static const UT_icd BITSTREAM_RECORD_ICD = {sizeof(BitstreamRecord), NULL, NULL, bitstream_record_dtor};

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void put_le64(uint8_t *p, uint64_t v)
{
    put_le32(p, (uint32_t)v);
    put_le32(p + 4, (uint32_t)(v >> 32));
}

static uint32_t get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t get_le64(const uint8_t *p) { return (uint64_t)get_le32(p) | (uint64_t)get_le32(p + 4) << 32; }

/** Lengths of the streams of a bitstream's payload, from its entry. */
typedef struct
{
    uint64_t cells;
    uint64_t index;
    uint64_t weak;
    uint64_t runs;
    uint64_t sources;
    uint64_t total;
} payload_layout;

static payload_layout layout_of(const BitstreamEntry *entry)
{
    payload_layout l;
    l.cells   = ((uint64_t)entry->bitLength + 7) / 8;
    l.index   = (uint64_t)entry->indexCount * 4;
    l.weak    = entry->flags & kBitstreamHasWeakMask ? l.cells : 0;
    l.runs    = (uint64_t)entry->cellRunCount * BITSTREAM_RUN_SIZE;
    l.sources = (uint64_t)entry->sourceCount * BITSTREAM_SOURCE_SIZE;
    l.total   = l.cells + l.index + l.weak + l.runs + l.sources;
    return l;
}

static bool same_track(const BitstreamEntry *entry, uint32_t head, uint16_t track, uint8_t subtrack)
{
    return entry->head == head && entry->track == track && entry->subtrack == subtrack;
}

/** Bitstream of this track written in this session, or NULL. */
static BitstreamRecord *find_record(const aaruformat_context *ctx, uint32_t head, uint16_t track, uint8_t subtrack)
{
    if(ctx->bitstream_records == NULL) return NULL;

    for(BitstreamRecord *record = (BitstreamRecord *)utarray_front(ctx->bitstream_records); record != NULL;
        record                  = (BitstreamRecord *)utarray_next(ctx->bitstream_records, record))
        if(same_track(&record->entry, head, track, subtrack)) return record;

    return NULL;
}

/** Bitstream of this track read from the image, or NULL. */
static const BitstreamEntry *find_stored(const aaruformat_context *ctx, uint32_t head, uint16_t track,
                                         uint8_t subtrack)
{
    if(ctx->bitstream_entries == NULL) return NULL;

    for(uint32_t i = 0; i < ctx->bitstream_header.entries; i++)
        if(same_track(&ctx->bitstream_entries[i], head, track, subtrack)) return &ctx->bitstream_entries[i];

    return NULL;
}

/** Provenance string of an entry read from the image, or NULL. */
static const char *stored_provenance(const aaruformat_context *ctx, const BitstreamEntry *entry)
{
    if(entry->provenance == BITSTREAM_NO_PROVENANCE || ctx->bitstream_provenance == NULL ||
       entry->provenance >= ctx->bitstream_header.provenanceLength)
        return NULL;

    return ctx->bitstream_provenance + entry->provenance;
}

static void free_stored_bitstreams(aaruformat_context *ctx)
{
    free(ctx->bitstream_entries);
    free(ctx->bitstream_provenance);
    ctx->bitstream_entries    = NULL;
    ctx->bitstream_provenance = NULL;
    memset(&ctx->bitstream_header, 0, sizeof(BitstreamHeader));
}

/**
 * @brief Frees every bitstream in memory, read or written. Used when the context is freed.
 * @internal
 */
void free_bitstreams(aaruformat_context *ctx)
{
    if(ctx == NULL) return;

    free_stored_bitstreams(ctx);

    if(ctx->bitstream_records != NULL)
    {
        utarray_free(ctx->bitstream_records);
        ctx->bitstream_records = NULL;
    }

    ctx->bitstreams_loaded     = false;
    ctx->dirty_bitstream_block = false;
}

/**
 * @brief Tells whether the index of the image names a bitstream data block.
 * @internal
 */
bool bitstream_block_is_indexed(const aaruformat_context *ctx)
{
    if(ctx == NULL || ctx->index_entries == NULL) return false;

    for(unsigned int i = 0; i < utarray_len(ctx->index_entries); i++)
    {
        const IndexEntry *entry = (const IndexEntry *)utarray_eltptr(ctx->index_entries, i);
        if(entry && entry->blockType == BitstreamDataBlock) return true;
    }

    return false;
}

/** Length of the image file, or 0 if it cannot be known. */
static uint64_t image_length(const aaruformat_context *ctx)
{
    if(aaruf_fseek(ctx->imageStream, 0, SEEK_END) < 0) return 0;
    const aaru_off_t length = aaruf_ftell(ctx->imageStream);
    return length < 0 ? 0 : (uint64_t)length;
}

/**
 * Reads a block as stored: its header of header_size bytes, then body_length(header) bytes. Caller frees *raw.
 * Nothing is checked but that the block is inside the file.
 */
static int32_t read_raw_block(const aaruformat_context *ctx, uint64_t offset, size_t header_size,
                              uint64_t (*body_length)(const uint8_t *header), uint8_t **raw, size_t *raw_length)
{
    const uint64_t file_length = image_length(ctx);
    uint8_t        header[64];

    if(header_size > sizeof(header) || offset + header_size > file_length ||
       aaruf_fseek(ctx->imageStream, (aaru_off_t)offset, SEEK_SET) < 0 ||
       fread(header, 1, header_size, ctx->imageStream) != header_size)
        return AARUF_ERROR_CANNOT_READ_BLOCK;

    const uint64_t length = header_size + body_length(header);
    if(length > UINT32_MAX || offset + length > file_length) return AARUF_ERROR_CANNOT_READ_BLOCK;

    uint8_t *data = malloc(length);
    if(data == NULL) return AARUF_ERROR_NOT_ENOUGH_MEMORY;

    memcpy(data, header, header_size);
    if(length > header_size &&
       fread(data + header_size, 1, length - header_size, ctx->imageStream) != length - header_size)
    {
        free(data);
        return AARUF_ERROR_CANNOT_READ_BLOCK;
    }

    *raw        = data;
    *raw_length = length;
    return AARUF_STATUS_OK;
}

/**
 * Reads a block, and when it cannot be read or parse() refuses it, gets it back from the erasure coding parity, as it
 * was written, and parses that. A recovered block may be followed by padding, so parse() must take the lengths from
 * the block's header.
 */
static int32_t load_block(aaruformat_context *ctx, uint64_t offset, size_t header_size,
                          uint64_t (*body_length)(const uint8_t *header),
                          int32_t (*parse)(aaruformat_context *ctx, const uint8_t *raw, size_t length, void *out),
                          void *out)
{
    uint8_t *raw    = NULL;
    size_t   length = 0;
    int32_t  res    = read_raw_block(ctx, offset, header_size, body_length, &raw, &length);

    if(res == AARUF_STATUS_OK) res = parse(ctx, raw, length, out);

    free(raw);

    if(res == AARUF_STATUS_OK || res == AARUF_ERROR_NOT_ENOUGH_MEMORY || !ctx->ec_recovery_available) return res;

    uint8_t *recovered      = NULL;
    uint32_t recovered_size = 0;

    if(ec_recover_meta_block(ctx, offset, &recovered, &recovered_size) != AARUF_STATUS_OK || recovered == NULL)
        return res;

    TRACE("EC recovery succeeded for the bitstream block at offset %" PRIu64, offset);

    res = parse(ctx, recovered, recovered_size, out);
    free(recovered);
    return res;
}

static uint64_t bitstream_block_body(const uint8_t *header)
{
    BitstreamHeader h;
    memcpy(&h, header, sizeof(h));
    return (uint64_t)h.entries * sizeof(BitstreamEntry) + h.provenanceLength;
}

/** Checks a bitstream data block as stored and makes it the context's. */
static int32_t parse_bitstream_block(aaruformat_context *ctx, const uint8_t *raw, size_t raw_length, void *unused)
{
    (void)unused;

    BitstreamHeader header;
    if(raw_length < sizeof(header)) return AARUF_ERROR_CANNOT_READ_BLOCK;
    memcpy(&header, raw, sizeof(header));

    if(header.identifier != BitstreamDataBlock)
    {
        FATAL("Incorrect identifier for bitstream data block");
        return AARUF_ERROR_CANNOT_READ_BLOCK;
    }

    const uint64_t entries_length = (uint64_t)header.entries * sizeof(BitstreamEntry);
    const uint64_t length         = entries_length + header.provenanceLength;
    if(length > UINT32_MAX || sizeof(header) + length > raw_length) return AARUF_ERROR_CANNOT_READ_BLOCK;

    const uint8_t *data  = raw + sizeof(header);
    const uint64_t crc64 = length != 0 ? aaruf_crc64_data(data, (uint32_t)length) : 0;
    if(crc64 != header.crc64)
    {
        FATAL("Incorrect CRC in bitstream data block: 0x%" PRIx64 " found, expected 0x%" PRIx64, crc64, header.crc64);
        return AARUF_ERROR_INVALID_BLOCK_CRC;
    }

    // Every provenance string must end before the block does
    if(header.provenanceLength != 0 && data[length - 1] != 0)
    {
        FATAL("Bitstream provenance strings are not terminated");
        return AARUF_ERROR_CANNOT_READ_BLOCK;
    }

    BitstreamEntry *entries    = NULL;
    char           *provenance = NULL;

    if(header.entries != 0)
    {
        entries = malloc(entries_length);
        if(entries == NULL) return AARUF_ERROR_NOT_ENOUGH_MEMORY;
        memcpy(entries, data, entries_length);
    }

    if(header.provenanceLength != 0)
    {
        provenance = malloc(header.provenanceLength);
        if(provenance == NULL)
        {
            free(entries);
            return AARUF_ERROR_NOT_ENOUGH_MEMORY;
        }
        memcpy(provenance, data + entries_length, header.provenanceLength);
    }

    free_stored_bitstreams(ctx);
    ctx->bitstream_header     = header;
    ctx->bitstream_entries    = entries;
    ctx->bitstream_provenance = provenance;

    TRACE("Found %u bitstreams", header.entries);
    return AARUF_STATUS_OK;
}

/** Reads the bitstream data block at the offset the index gives, recovering it when it is damaged. */
static int32_t read_bitstream_block(aaruformat_context *ctx, uint64_t offset)
{
    return load_block(ctx, offset, sizeof(BitstreamHeader), bitstream_block_body, parse_bitstream_block, NULL);
}

/**
 * @brief Reads the bitstream data block, the first time it is needed.
 *
 * @retval AARUF_STATUS_OK The block was read, or the image has none.
 * @retval other The index names a block that cannot be read.
 * @internal
 */
int32_t bitstream_ensure_loaded(aaruformat_context *ctx)
{
    if(ctx == NULL) return AARUF_ERROR_NOT_AARUFORMAT;
    if(ctx->bitstreams_loaded) return AARUF_STATUS_OK;

    const IndexEntry *found = NULL;
    if(ctx->index_entries != NULL)
        for(unsigned int i = 0; i < utarray_len(ctx->index_entries); i++)
        {
            const IndexEntry *entry = (const IndexEntry *)utarray_eltptr(ctx->index_entries, i);
            if(entry && entry->blockType == BitstreamDataBlock) found = entry;
        }

    if(found != NULL)
    {
        int32_t res = read_bitstream_block(ctx, found->offset);
        if(res != AARUF_STATUS_OK) return res;
    }

    ctx->bitstreams_loaded = true;
    return AARUF_STATUS_OK;
}

static int32_t check_context(void *context, aaruformat_context **out)
{
    if(context == NULL)
    {
        FATAL("Invalid context");
        return AARUF_ERROR_NOT_AARUFORMAT;
    }

    aaruformat_context *ctx = context;

    if(ctx->magic != AARU_MAGIC)
    {
        FATAL("Invalid context");
        return AARUF_ERROR_NOT_AARUFORMAT;
    }

    *out = ctx;
    return bitstream_ensure_loaded(ctx);
}

static void info_from_entry(const BitstreamEntry *entry, BitstreamInfo *info)
{
    info->head            = entry->head;
    info->track           = entry->track;
    info->subtrack        = entry->subtrack;
    info->construction    = entry->construction;
    info->encoding        = entry->encoding;
    info->flags           = entry->flags;
    info->bitLength       = entry->bitLength;
    info->nominalCellTime = entry->nominalCellTime;
    info->writeSplice     = entry->writeSplice;
    info->indexCount      = entry->indexCount;
    info->agreement       = entry->agreement;
    info->cellRunCount    = entry->cellRunCount;
    info->sourceCount     = entry->sourceCount;
}

/**
 * @brief Lists the bitstreams of the image.
 *
 * Bitstreams read from the image come first, in their order there, then the ones written in this session; a track
 * written again in this session is listed once, with what was written last.
 *
 * @param context Image context.
 * @param buffer  Receives the bitstreams. May be NULL to ask how many there are.
 * @param count   In: how many BitstreamInfo fit in @p buffer. Out: how many there are.
 *
 * @retval AARUF_STATUS_OK The bitstreams were written to @p buffer.
 * @retval AARUF_ERROR_BITSTREAM_NOT_FOUND The image has no bitstreams. @p count is set to 0.
 * @retval AARUF_ERROR_BUFFER_TOO_SMALL @p buffer is NULL or too small. @p count is set to how many there are.
 * @retval AARUF_ERROR_NOT_AARUFORMAT The context is not valid.
 * @retval AARUF_ERROR_CANNOT_READ_BLOCK, AARUF_ERROR_INVALID_BLOCK_CRC The bitstream data block cannot be read.
 */
AARU_EXPORT int32_t AARU_CALL aaruf_get_bitstreams(void *context, BitstreamInfo *buffer, size_t *count)
{
    TRACE("Entering aaruf_get_bitstreams(%p, %p, %p)", context, buffer, count);

    aaruformat_context *ctx = NULL;
    int32_t             res = check_context(context, &ctx);
    if(res != AARUF_STATUS_OK) return res;

    if(count == NULL) return AARUF_ERROR_BUFFER_TOO_SMALL;

    size_t total = ctx->bitstream_records != NULL ? utarray_len(ctx->bitstream_records) : 0;
    for(uint32_t i = 0; i < ctx->bitstream_header.entries; i++)
    {
        const BitstreamEntry *entry = &ctx->bitstream_entries[i];
        if(find_record(ctx, entry->head, entry->track, entry->subtrack) == NULL) total++;
    }

    if(total == 0)
    {
        *count = 0;
        TRACE("Exiting aaruf_get_bitstreams() = AARUF_ERROR_BITSTREAM_NOT_FOUND");
        return AARUF_ERROR_BITSTREAM_NOT_FOUND;
    }

    if(buffer == NULL || *count < total)
    {
        *count = total;
        TRACE("Exiting aaruf_get_bitstreams() = AARUF_ERROR_BUFFER_TOO_SMALL (%zu needed)", total);
        return AARUF_ERROR_BUFFER_TOO_SMALL;
    }

    size_t n = 0;
    for(uint32_t i = 0; i < ctx->bitstream_header.entries; i++)
    {
        const BitstreamEntry *entry = &ctx->bitstream_entries[i];
        if(find_record(ctx, entry->head, entry->track, entry->subtrack) == NULL) info_from_entry(entry, &buffer[n++]);
    }

    if(ctx->bitstream_records != NULL)
        for(BitstreamRecord *record = (BitstreamRecord *)utarray_front(ctx->bitstream_records); record != NULL;
            record                  = (BitstreamRecord *)utarray_next(ctx->bitstream_records, record))
            info_from_entry(&record->entry, &buffer[n++]);

    *count = n;
    TRACE("Exiting aaruf_get_bitstreams() = AARUF_STATUS_OK (%zu bitstreams)", n);
    return AARUF_STATUS_OK;
}

/** A payload, decompressed and checked. */
typedef struct
{
    uint8_t *data;
    uint32_t length;
} parsed_payload;

static uint64_t payload_block_body(const uint8_t *header)
{
    DataStreamPayloadHeader h;
    memcpy(&h, header, sizeof(h));
    return h.cmpLength;
}

/** Checks a bitstream's data stream payload block as stored, and decompresses it. */
static int32_t parse_payload(aaruformat_context *ctx, const uint8_t *raw, size_t raw_length, void *out)
{
    (void)ctx;

    DataStreamPayloadHeader header;
    if(raw_length < sizeof(header)) return AARUF_ERROR_CANNOT_READ_BLOCK;
    memcpy(&header, raw, sizeof(header));

    if(header.identifier != DataStreamPayloadBlock || header.dataType != kDataTypeBitstreamData)
    {
        FATAL("Block is not a bitstream payload");
        return AARUF_ERROR_CANNOT_READ_BLOCK;
    }

    if(sizeof(header) + (uint64_t)header.cmpLength > raw_length) return AARUF_ERROR_CANNOT_READ_BLOCK;

    const uint8_t *cmp = raw + sizeof(header);

    if((header.cmpLength != 0 ? aaruf_crc64_data(cmp, header.cmpLength) : 0) != header.cmpCrc64)
    {
        FATAL("Bitstream payload compressed CRC mismatch");
        return AARUF_ERROR_INVALID_BLOCK_CRC;
    }

    uint8_t *data = NULL;
    if(header.length != 0)
    {
        data = malloc(header.length);
        if(data == NULL) return AARUF_ERROR_NOT_ENOUGH_MEMORY;
    }

    switch((CompressionType)header.compression)
    {
        case kCompressionNone:
            if(header.cmpLength != header.length)
            {
                free(data);
                return AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK;
            }
            if(header.length != 0) memcpy(data, cmp, header.length);
            break;
        case kCompressionLzma:
        {
            size_t dst_len = header.length;
            size_t src_len = header.cmpLength > LZMA_PROPERTIES_LENGTH ? header.cmpLength - LZMA_PROPERTIES_LENGTH : 0;
            if(src_len == 0 || header.length == 0 ||
               aaruf_lzma_decode_buffer(data, &dst_len, cmp + LZMA_PROPERTIES_LENGTH, &src_len, cmp,
                                        LZMA_PROPERTIES_LENGTH) != 0 ||
               dst_len != header.length)
            {
                free(data);
                FATAL("Could not decompress bitstream payload (LZMA)");
                return AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK;
            }
            break;
        }
        case kCompressionZstd:
            if(header.cmpLength == 0 || header.length == 0 ||
               aaruf_zstd_decode_buffer(data, header.length, cmp, header.cmpLength) != header.length)
            {
                free(data);
                FATAL("Could not decompress bitstream payload (zstd)");
                return AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK;
            }
            break;
        default:
            free(data);
            FATAL("Unsupported bitstream payload compression %u", header.compression);
            return AARUF_ERROR_UNSUPPORTED_COMPRESSION;
    }

    if((data != NULL ? aaruf_crc64_data(data, header.length) : 0) != header.crc64)
    {
        free(data);
        FATAL("Bitstream payload CRC mismatch");
        return AARUF_ERROR_INVALID_BLOCK_CRC;
    }

    parsed_payload *result = out;
    result->data           = data;
    result->length         = header.length;
    return AARUF_STATUS_OK;
}

/** Reads the payload of a bitstream stored in the image, recovering it when it is damaged. Caller frees *payload. */
static int32_t read_stored_payload(aaruformat_context *ctx, const BitstreamEntry *entry, uint8_t **payload,
                                   uint32_t *payload_length)
{
    const uint64_t offset = entry->payloadOffset << ctx->bitstream_header.blockAlignmentShift;
    parsed_payload result = {NULL, 0};

    const int32_t res =
        load_block(ctx, offset, sizeof(DataStreamPayloadHeader), payload_block_body, parse_payload, &result);
    if(res != AARUF_STATUS_OK) return res;

    *payload        = result.data;
    *payload_length = result.length;
    return AARUF_STATUS_OK;
}

/**
 * @brief Finds the bitstream of a track and gets its payload.
 *
 * @param[out] entry   The bitstream's entry.
 * @param[out] payload Its payload; *owned says whether the caller must free it.
 */
static int32_t get_bitstream(aaruformat_context *ctx, uint32_t head, uint16_t track, uint8_t subtrack,
                             BitstreamEntry *entry, const uint8_t **payload, bool *owned)
{
    const BitstreamRecord *record = find_record(ctx, head, track, subtrack);
    uint32_t               length = 0;

    if(record != NULL)
    {
        *entry   = record->entry;
        *payload = record->payload;
        *owned   = false;
        length   = record->payload_length;
    }
    else
    {
        const BitstreamEntry *stored = find_stored(ctx, head, track, subtrack);
        if(stored == NULL) return AARUF_ERROR_BITSTREAM_NOT_FOUND;

        if(ctx->imageStream == NULL) return AARUF_ERROR_NOT_AARUFORMAT;

        uint8_t *raw = NULL;
        int32_t  res = read_stored_payload(ctx, stored, &raw, &length);
        if(res != AARUF_STATUS_OK) return res;

        *entry   = *stored;
        *payload = raw;
        *owned   = true;
    }

    if(layout_of(entry).total != length)
    {
        if(*owned) free((void *)*payload);
        FATAL("Bitstream payload is %u bytes, its entry needs %" PRIu64, length, layout_of(entry).total);
        return AARUF_ERROR_INCORRECT_DATA_SIZE;
    }

    return AARUF_STATUS_OK;
}

/**
 * @brief Reads the bitstream of a track: its description, cells, index offsets and weak mask.
 *
 * Every output is optional and has its own capacity. When one that is not NULL is too small, the function sets all
 * the lengths to what is needed and returns AARUF_ERROR_BUFFER_TOO_SMALL; it can be called first with NULL buffers
 * to learn the lengths.
 *
 * @param context     Image context.
 * @param head        Head of the track.
 * @param track       Track.
 * @param subtrack    Substep of the track.
 * @param info        Receives the bitstream's description. May be NULL.
 * @param bits        Receives the cells, most significant bit first. May be NULL.
 * @param bits_len    In: capacity of @p bits in bytes. Out: ceil(bitLength / 8). May be NULL if @p bits is NULL.
 * @param index       Receives the index offsets, in cells. May be NULL.
 * @param index_count In: capacity of @p index in offsets. Out: the number of offsets. May be NULL if @p index is NULL.
 * @param weak        Receives the weak mask, one bit per cell. May be NULL.
 * @param weak_len    In: capacity of @p weak in bytes. Out: length of the mask, 0 when the bitstream has none. May be
 *                    NULL if @p weak is NULL.
 *
 * @retval AARUF_STATUS_OK The bitstream was read.
 * @retval AARUF_ERROR_BITSTREAM_NOT_FOUND The image has no bitstream for that track.
 * @retval AARUF_ERROR_BUFFER_TOO_SMALL A buffer given is too small; the lengths are set.
 * @retval AARUF_ERROR_NOT_AARUFORMAT The context is not valid.
 * @retval AARUF_ERROR_CANNOT_READ_BLOCK, AARUF_ERROR_INVALID_BLOCK_CRC, AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK,
 *         AARUF_ERROR_UNSUPPORTED_COMPRESSION, AARUF_ERROR_INCORRECT_DATA_SIZE The bitstream cannot be read.
 */
AARU_EXPORT int32_t AARU_CALL aaruf_read_bitstream(void *context, uint32_t head, uint16_t track, uint8_t subtrack,
                                                   BitstreamInfo *info, uint8_t *bits, size_t *bits_len,
                                                   uint32_t *index, size_t *index_count, uint8_t *weak,
                                                   size_t *weak_len)
{
    TRACE("Entering aaruf_read_bitstream(%p, %u, %u, %u)", context, head, track, subtrack);

    aaruformat_context *ctx = NULL;
    int32_t             res = check_context(context, &ctx);
    if(res != AARUF_STATUS_OK) return res;

    if((bits != NULL && bits_len == NULL) || (index != NULL && index_count == NULL) ||
       (weak != NULL && weak_len == NULL))
        return AARUF_ERROR_BUFFER_TOO_SMALL;

    BitstreamEntry entry;
    const uint8_t *payload = NULL;
    bool           owned   = false;
    res                    = get_bitstream(ctx, head, track, subtrack, &entry, &payload, &owned);
    if(res != AARUF_STATUS_OK)
    {
        TRACE("Exiting aaruf_read_bitstream() = %d", res);
        return res;
    }

    const payload_layout l = layout_of(&entry);

    const bool too_small = (bits != NULL && *bits_len < l.cells) || (index != NULL && *index_count < entry.indexCount) ||
                           (weak != NULL && *weak_len < l.weak);

    if(bits_len != NULL) *bits_len = (size_t)l.cells;
    if(index_count != NULL) *index_count = entry.indexCount;
    if(weak_len != NULL) *weak_len = (size_t)l.weak;
    if(info != NULL) info_from_entry(&entry, info);

    if(too_small)
    {
        if(owned) free((void *)payload);
        TRACE("Exiting aaruf_read_bitstream() = AARUF_ERROR_BUFFER_TOO_SMALL");
        return AARUF_ERROR_BUFFER_TOO_SMALL;
    }

    if(bits != NULL && l.cells != 0) memcpy(bits, payload, l.cells);
    if(index != NULL)
        for(uint32_t i = 0; i < entry.indexCount; i++) index[i] = get_le32(payload + l.cells + (uint64_t)i * 4);
    if(weak != NULL && l.weak != 0) memcpy(weak, payload + l.cells + l.index, l.weak);

    if(owned) free((void *)payload);

    TRACE("Exiting aaruf_read_bitstream() = AARUF_STATUS_OK");
    return AARUF_STATUS_OK;
}

/**
 * @brief Reads the cell time runs of a track's bitstream.
 *
 * @param context  Image context.
 * @param head     Head of the track.
 * @param track    Track.
 * @param subtrack Substep of the track.
 * @param runs     Receives the runs. May be NULL to ask how many there are.
 * @param count    In: capacity of @p runs. Out: the number of runs.
 *
 * @retval AARUF_STATUS_OK The runs were read (there may be none).
 * @retval AARUF_ERROR_BUFFER_TOO_SMALL @p runs is NULL or too small, and the bitstream has runs; @p count is set.
 * @retval AARUF_ERROR_BITSTREAM_NOT_FOUND The image has no bitstream for that track.
 */
AARU_EXPORT int32_t AARU_CALL aaruf_read_bitstream_cells(void *context, uint32_t head, uint16_t track,
                                                         uint8_t subtrack, BitstreamCellRun *runs, size_t *count)
{
    TRACE("Entering aaruf_read_bitstream_cells(%p, %u, %u, %u)", context, head, track, subtrack);

    aaruformat_context *ctx = NULL;
    int32_t             res = check_context(context, &ctx);
    if(res != AARUF_STATUS_OK) return res;
    if(count == NULL) return AARUF_ERROR_BUFFER_TOO_SMALL;

    BitstreamEntry entry;
    const uint8_t *payload = NULL;
    bool           owned   = false;
    res                    = get_bitstream(ctx, head, track, subtrack, &entry, &payload, &owned);
    if(res != AARUF_STATUS_OK) return res;

    const payload_layout l        = layout_of(&entry);
    const size_t         capacity = *count;
    *count                        = entry.cellRunCount;

    if(entry.cellRunCount != 0 && (runs == NULL || capacity < entry.cellRunCount))
    {
        if(owned) free((void *)payload);
        return AARUF_ERROR_BUFFER_TOO_SMALL;
    }

    const uint8_t *p = payload + l.cells + l.index + l.weak;
    for(uint32_t i = 0; i < entry.cellRunCount; i++, p += BITSTREAM_RUN_SIZE)
    {
        runs[i].firstCell = get_le32(p);
        runs[i].cellTime  = get_le64(p + 4);
    }

    if(owned) free((void *)payload);
    return AARUF_STATUS_OK;
}

/**
 * @brief Reads the sources of a track's bitstream: which revolution of which flux capture gave each part of it.
 *
 * @param context  Image context.
 * @param head     Head of the track.
 * @param track    Track.
 * @param subtrack Substep of the track.
 * @param sources  Receives the sources. May be NULL to ask how many there are.
 * @param count    In: capacity of @p sources. Out: the number of sources.
 *
 * @retval AARUF_STATUS_OK The sources were read (there may be none).
 * @retval AARUF_ERROR_BUFFER_TOO_SMALL @p sources is NULL or too small, and the bitstream has sources; @p count is set.
 * @retval AARUF_ERROR_BITSTREAM_NOT_FOUND The image has no bitstream for that track.
 */
AARU_EXPORT int32_t AARU_CALL aaruf_read_bitstream_sources(void *context, uint32_t head, uint16_t track,
                                                           uint8_t subtrack, BitstreamSource *sources, size_t *count)
{
    TRACE("Entering aaruf_read_bitstream_sources(%p, %u, %u, %u)", context, head, track, subtrack);

    aaruformat_context *ctx = NULL;
    int32_t             res = check_context(context, &ctx);
    if(res != AARUF_STATUS_OK) return res;
    if(count == NULL) return AARUF_ERROR_BUFFER_TOO_SMALL;

    BitstreamEntry entry;
    const uint8_t *payload = NULL;
    bool           owned   = false;
    res                    = get_bitstream(ctx, head, track, subtrack, &entry, &payload, &owned);
    if(res != AARUF_STATUS_OK) return res;

    const payload_layout l        = layout_of(&entry);
    const size_t         capacity = *count;
    *count                        = entry.sourceCount;

    if(entry.sourceCount != 0 && (sources == NULL || capacity < entry.sourceCount))
    {
        if(owned) free((void *)payload);
        return AARUF_ERROR_BUFFER_TOO_SMALL;
    }

    const uint8_t *p = payload + l.cells + l.index + l.weak + l.runs;
    for(uint32_t i = 0; i < entry.sourceCount; i++, p += BITSTREAM_SOURCE_SIZE)
    {
        sources[i].captureIndex = get_le32(p);
        sources[i].revolution   = get_le32(p + 4);
        sources[i].firstCell    = get_le32(p + 8);
        sources[i].lastCell     = get_le32(p + 12);
    }

    if(owned) free((void *)payload);
    return AARUF_STATUS_OK;
}

/**
 * @brief Reads the provenance string of a track's bitstream: how it was made, as a JSON object.
 *
 * @param context    Image context.
 * @param head       Head of the track.
 * @param track      Track.
 * @param subtrack   Substep of the track.
 * @param provenance Receives the string, NUL included. May be NULL to ask its length.
 * @param length     In: capacity of @p provenance. Out: length of the string with its NUL, 0 when there is none.
 *
 * @retval AARUF_STATUS_OK The string was read, or there is none (@p length is 0).
 * @retval AARUF_ERROR_BUFFER_TOO_SMALL @p provenance is NULL or too small; @p length is set.
 * @retval AARUF_ERROR_BITSTREAM_NOT_FOUND The image has no bitstream for that track.
 */
AARU_EXPORT int32_t AARU_CALL aaruf_read_bitstream_provenance(void *context, uint32_t head, uint16_t track,
                                                              uint8_t subtrack, char *provenance, size_t *length)
{
    TRACE("Entering aaruf_read_bitstream_provenance(%p, %u, %u, %u)", context, head, track, subtrack);

    aaruformat_context *ctx = NULL;
    int32_t             res = check_context(context, &ctx);
    if(res != AARUF_STATUS_OK) return res;
    if(length == NULL) return AARUF_ERROR_BUFFER_TOO_SMALL;

    const char            *string = NULL;
    const BitstreamRecord *record = find_record(ctx, head, track, subtrack);

    if(record != NULL)
        string = record->provenance;
    else
    {
        const BitstreamEntry *stored = find_stored(ctx, head, track, subtrack);
        if(stored == NULL) return AARUF_ERROR_BITSTREAM_NOT_FOUND;
        string = stored_provenance(ctx, stored);
    }

    const size_t capacity = *length;
    *length               = string != NULL ? strlen(string) + 1 : 0;

    if(*length == 0) return AARUF_STATUS_OK;
    if(provenance == NULL || capacity < *length) return AARUF_ERROR_BUFFER_TOO_SMALL;

    memcpy(provenance, string, *length);
    return AARUF_STATUS_OK;
}

/** Checks a bitstream to write against the rules of the specification. */
static bool valid_bitstream(const BitstreamInfo *info, const uint8_t *bits, const uint32_t *index, size_t index_count,
                            const BitstreamCellRun *runs, size_t run_count, const BitstreamSource *sources,
                            size_t source_count)
{
    if(info->bitLength == 0 || bits == NULL) return false;
    if(info->construction > BITSTREAM_MAX_CONSTRUCTION) return false;
    if((info->flags & ~BITSTREAM_KNOWN_FLAGS) != 0) return false;
    if((info->flags & kBitstreamHasWriteSplice) != 0 && info->writeSplice >= info->bitLength) return false;
    if(index_count > UINT16_MAX || (index_count != 0 && index == NULL)) return false;
    if(run_count > UINT32_MAX || (run_count != 0 && runs == NULL)) return false;
    if(source_count > UINT32_MAX || (source_count != 0 && sources == NULL)) return false;

    for(size_t i = 0; i < index_count; i++)
        if(index[i] >= info->bitLength || (i > 0 && index[i] <= index[i - 1])) return false;

    for(size_t i = 0; i < run_count; i++)
        if(runs[i].firstCell >= info->bitLength || (i > 0 && runs[i].firstCell <= runs[i - 1].firstCell)) return false;

    for(size_t i = 0; i < source_count; i++)
        if(sources[i].firstCell > sources[i].lastCell || sources[i].lastCell >= info->bitLength) return false;

    return true;
}

/**
 * @brief Writes the bitstream of a track.
 *
 * The bitstream replaces any earlier one of the same head, track and subtrack, written in this session or already in
 * the image: an image has one bitstream per track. It is kept in memory and written when the image is closed.
 *
 * @param context         Image context, opened for writing.
 * @param info            The bitstream's description. indexCount, cellRunCount and sourceCount are ignored, and
 *                        kBitstreamHasWeakMask is set by whether @p weak is given.
 * @param bits            The cells, ceil(bitLength / 8) bytes, most significant bit first. Unused bits of the last
 *                        byte are stored as 0.
 * @param index           Index offsets in cells, increasing, each less than bitLength. May be NULL if none.
 * @param index_count     Number of index offsets, at most 65535.
 * @param weak            Weak mask, ceil(bitLength / 8) bytes, or NULL.
 * @param runs            Cell time runs, by increasing firstCell, or NULL.
 * @param run_count       Number of runs.
 * @param sources         Sources, or NULL.
 * @param source_count    Number of sources.
 * @param provenance_json How the bitstream was made, as a JSON object, or NULL.
 *
 * @retval AARUF_STATUS_OK The bitstream was kept, to be written on close.
 * @retval AARUF_READ_ONLY The image is not open for writing.
 * @retval AARUF_ERROR_INVALID_BITSTREAM The bitstream breaks a rule: no cells, an offset or a run out of order or past
 *         the end, a source out of the bitstream, unknown flags or construction.
 * @retval AARUF_ERROR_INCORRECT_DATA_SIZE The payload would pass 4 GiB.
 * @retval AARUF_ERROR_NOT_ENOUGH_MEMORY Memory could not be allocated.
 * @retval AARUF_ERROR_CANNOT_READ_BLOCK The bitstreams already in the image cannot be read, so they would be lost.
 */
AARU_EXPORT int32_t AARU_CALL aaruf_write_bitstream(void *context, const BitstreamInfo *info, const uint8_t *bits,
                                                    const uint32_t *index, size_t index_count, const uint8_t *weak,
                                                    const BitstreamCellRun *runs, size_t run_count,
                                                    const BitstreamSource *sources, size_t source_count,
                                                    const char *provenance_json)
{
    TRACE("Entering aaruf_write_bitstream(%p, %p)", context, info);

    if(context == NULL || ((aaruformat_context *)context)->magic != AARU_MAGIC)
    {
        FATAL("Invalid context");
        return AARUF_ERROR_NOT_AARUFORMAT;
    }

    aaruformat_context *ctx = context;

    if(!ctx->is_writing)
    {
        FATAL("Bitstreams can only be written when writing");
        return AARUF_READ_ONLY;
    }

    // The bitstreams the image has must be known, or the new block would drop them
    if(bitstream_ensure_loaded(ctx) != AARUF_STATUS_OK)
    {
        FATAL("Could not read the bitstreams already in the image");
        return AARUF_ERROR_CANNOT_READ_BLOCK;
    }

    if(info == NULL || !valid_bitstream(info, bits, index, index_count, runs, run_count, sources, source_count))
    {
        FATAL("Invalid bitstream");
        return AARUF_ERROR_INVALID_BITSTREAM;
    }

    BitstreamEntry entry  = {0};
    entry.head            = info->head;
    entry.track           = info->track;
    entry.subtrack        = info->subtrack;
    entry.construction    = info->construction;
    entry.encoding        = info->encoding;
    entry.flags           = (uint16_t)(weak != NULL ? info->flags | kBitstreamHasWeakMask
                                                    : info->flags & ~kBitstreamHasWeakMask);
    entry.bitLength       = info->bitLength;
    entry.nominalCellTime = info->nominalCellTime;
    entry.writeSplice     = entry.flags & kBitstreamHasWriteSplice ? info->writeSplice : 0;
    entry.indexCount      = (uint16_t)index_count;
    entry.agreement       = info->agreement;
    entry.cellRunCount    = (uint32_t)run_count;
    entry.sourceCount     = (uint32_t)source_count;
    entry.provenance      = BITSTREAM_NO_PROVENANCE;

    const payload_layout l = layout_of(&entry);
    if(l.total > UINT32_MAX)
    {
        FATAL("Bitstream payload too large (%" PRIu64 " bytes)", l.total);
        return AARUF_ERROR_INCORRECT_DATA_SIZE;
    }

    uint8_t *payload = malloc(l.total);
    char    *prov    = NULL;
    if(payload == NULL) return AARUF_ERROR_NOT_ENOUGH_MEMORY;

    if(provenance_json != NULL)
    {
        const size_t len = strlen(provenance_json) + 1;
        prov             = malloc(len);
        if(prov == NULL)
        {
            free(payload);
            return AARUF_ERROR_NOT_ENOUGH_MEMORY;
        }
        memcpy(prov, provenance_json, len);
    }

    uint8_t *p = payload;
    memcpy(p, bits, l.cells);
    // Bits past the last cell are stored as 0
    if(entry.bitLength % 8 != 0) p[l.cells - 1] &= (uint8_t)(0xFF << (8 - entry.bitLength % 8));
    p += l.cells;

    for(size_t i = 0; i < index_count; i++, p += 4) put_le32(p, index[i]);

    if(l.weak != 0)
    {
        memcpy(p, weak, l.weak);
        if(entry.bitLength % 8 != 0) p[l.weak - 1] &= (uint8_t)(0xFF << (8 - entry.bitLength % 8));
        p += l.weak;
    }

    for(size_t i = 0; i < run_count; i++, p += BITSTREAM_RUN_SIZE)
    {
        put_le32(p, runs[i].firstCell);
        put_le64(p + 4, runs[i].cellTime);
    }

    for(size_t i = 0; i < source_count; i++, p += BITSTREAM_SOURCE_SIZE)
    {
        put_le32(p, sources[i].captureIndex);
        put_le32(p + 4, sources[i].revolution);
        put_le32(p + 8, sources[i].firstCell);
        put_le32(p + 12, sources[i].lastCell);
    }

    if(ctx->bitstream_records == NULL)
    {
        utarray_new(ctx->bitstream_records, &BITSTREAM_RECORD_ICD);
        if(ctx->bitstream_records == NULL)
        {
            free(payload);
            free(prov);
            return AARUF_ERROR_NOT_ENOUGH_MEMORY;
        }
    }

    BitstreamRecord *existing = find_record(ctx, entry.head, entry.track, entry.subtrack);
    if(existing != NULL)
    {
        bitstream_record_dtor(existing);
        existing->entry          = entry;
        existing->payload        = payload;
        existing->payload_length = (uint32_t)l.total;
        existing->provenance     = prov;
    }
    else
    {
        BitstreamRecord record = {entry, payload, (uint32_t)l.total, prov};
        utarray_push_back(ctx->bitstream_records, &record);
    }

    ctx->dirty_bitstream_block = true;

    TRACE("Exiting aaruf_write_bitstream() = AARUF_STATUS_OK");
    return AARUF_STATUS_OK;
}

/**
 * @brief Removes every bitstream: the ones written in this session and, when the image is closed, the ones it had.
 *
 * @param context Image context, opened for writing.
 *
 * @retval AARUF_STATUS_OK The image will have no bitstreams.
 * @retval AARUF_READ_ONLY The image is not open for writing.
 * @retval AARUF_ERROR_NOT_AARUFORMAT The context is not valid.
 */
AARU_EXPORT int32_t AARU_CALL aaruf_clear_bitstreams(void *context)
{
    TRACE("Entering aaruf_clear_bitstreams(%p)", context);

    if(context == NULL || ((aaruformat_context *)context)->magic != AARU_MAGIC)
    {
        FATAL("Invalid context");
        return AARUF_ERROR_NOT_AARUFORMAT;
    }

    aaruformat_context *ctx = context;

    if(!ctx->is_writing) return AARUF_READ_ONLY;

    free_bitstreams(ctx);

    // Nothing left to read: the block the image had is dropped when it is closed
    ctx->bitstreams_loaded     = true;
    ctx->dirty_bitstream_block = bitstream_block_is_indexed(ctx);

    TRACE("Exiting aaruf_clear_bitstreams() = AARUF_STATUS_OK");
    return AARUF_STATUS_OK;
}

/** Compresses (when enabled and worth it) and writes one payload; returns where it starts. */
static int32_t write_payload(aaruformat_context *ctx, const uint8_t *raw, uint32_t raw_length, uint8_t alignment_shift,
                             uint64_t *position)
{
    const uint64_t raw_crc = raw_length != 0 ? aaruf_crc64_data(raw, raw_length) : 0;

    CompressionType compression =
        ctx->compression_enabled && raw_length != 0 ? (ctx->use_zstd ? kCompressionZstd : kCompressionLzma)
                                                    : kCompressionNone;

    uint8_t *cmp        = NULL;
    uint32_t cmp_length = 0;

    if(compression == kCompressionLzma)
    {
        const size_t capacity = (size_t)raw_length * 2 + 65536;
        cmp                   = malloc(capacity + LZMA_PROPERTIES_LENGTH);
        if(cmp == NULL) return AARUF_ERROR_NOT_ENOUGH_MEMORY;

        size_t  dst_size   = capacity;
        size_t  props_size = LZMA_PROPERTIES_LENGTH;
        int32_t err = aaruf_lzma_encode_buffer(cmp + LZMA_PROPERTIES_LENGTH, &dst_size, raw, raw_length, cmp,
                                               &props_size, 9, ctx->lzma_dict_size, 4, 0, 2, 273, LZMA_THREADS(ctx));

        if(err != 0 || props_size != LZMA_PROPERTIES_LENGTH || dst_size + LZMA_PROPERTIES_LENGTH >= raw_length)
        {
            free(cmp);
            cmp         = NULL;
            compression = kCompressionNone;
        }
        else
            cmp_length = (uint32_t)(dst_size + LZMA_PROPERTIES_LENGTH);
    }
    else if(compression == kCompressionZstd)
    {
        const size_t capacity = (size_t)raw_length * 2 + 65536;
        cmp                   = malloc(capacity);
        if(cmp == NULL) return AARUF_ERROR_NOT_ENOUGH_MEMORY;

        const size_t dst_size =
            aaruf_zstd_encode_buffer(cmp, capacity, raw, raw_length, ctx->zstd_level, ctx->num_threads);

        if(dst_size == 0 || dst_size >= raw_length)
        {
            free(cmp);
            cmp         = NULL;
            compression = kCompressionNone;
        }
        else
        {
            cmp_length           = (uint32_t)dst_size;
            ctx->has_zstd_blocks = true;
        }
    }

    const uint8_t *stored        = compression == kCompressionNone ? raw : cmp;
    const uint32_t stored_length = compression == kCompressionNone ? raw_length : cmp_length;

    aaruf_fseek(ctx->imageStream, 0, SEEK_END);
    uint64_t       pos  = (uint64_t)aaruf_ftell(ctx->imageStream);
    const uint64_t mask = (1ULL << alignment_shift) - 1;
    if(pos & mask)
    {
        pos = pos + mask & ~mask;
        aaruf_fseek(ctx->imageStream, (aaru_off_t)pos, SEEK_SET);
    }

    DataStreamPayloadHeader header = {0};
    header.identifier              = DataStreamPayloadBlock;
    header.dataType                = kDataTypeBitstreamData;
    header.compression             = (uint16_t)compression;
    header.cmpLength               = stored_length;
    header.length                  = raw_length;
    header.cmpCrc64                = stored_length != 0 ? aaruf_crc64_data(stored, stored_length) : 0;
    header.crc64                   = raw_crc;

    if(fwrite(&header, sizeof(DataStreamPayloadHeader), 1, ctx->imageStream) != 1)
    {
        free(cmp);
        FATAL("Could not write bitstream payload header");
        return AARUF_ERROR_CANNOT_WRITE_BLOCK_HEADER;
    }

    if(stored_length != 0 && fwrite(stored, stored_length, 1, ctx->imageStream) != 1)
    {
        free(cmp);
        FATAL("Could not write bitstream payload");
        return AARUF_ERROR_CANNOT_WRITE_BLOCK_DATA;
    }

    free(cmp);

    IndexEntry index_entry;
    index_entry.blockType = DataStreamPayloadBlock;
    index_entry.dataType  = kDataTypeBitstreamData;
    index_entry.offset    = pos;
    utarray_push_back(ctx->index_entries, &index_entry);

    *position = pos;
    return AARUF_STATUS_OK;
}

/** Appends a provenance string to the table, or finds it there; returns its offset. */
static int32_t add_provenance(char **table, uint32_t *length, const char *string, uint32_t *offset)
{
    if(string == NULL)
    {
        *offset = BITSTREAM_NO_PROVENANCE;
        return AARUF_STATUS_OK;
    }

    for(uint32_t pos = 0; pos < *length; pos += (uint32_t)strlen(*table + pos) + 1)
        if(strcmp(*table + pos, string) == 0)
        {
            *offset = pos;
            return AARUF_STATUS_OK;
        }

    const size_t len = strlen(string) + 1;
    if((uint64_t)*length + len >= BITSTREAM_NO_PROVENANCE) return AARUF_ERROR_INCORRECT_DATA_SIZE;

    char *grown = realloc(*table, *length + len);
    if(grown == NULL) return AARUF_ERROR_NOT_ENOUGH_MEMORY;

    memcpy(grown + *length, string, len);
    *table  = grown;
    *offset = *length;
    *length += (uint32_t)len;
    return AARUF_STATUS_OK;
}

/**
 * @brief Writes the bitstreams on close: the payloads of the new ones, then a block listing every bitstream.
 *
 * The bitstreams already in the image, unless replaced, keep their payloads where they are. The new block replaces
 * the one the image had in the index. When there are no bitstreams left, the image gets no block.
 *
 * @internal
 */
int32_t write_bitstream_blocks(aaruformat_context *ctx)
{
    TRACE("Entering write_bitstream_blocks(%p)", ctx);

    if(ctx == NULL || ctx->imageStream == NULL) return AARUF_ERROR_NOT_AARUFORMAT;
    if(!ctx->dirty_bitstream_block) return AARUF_STATUS_OK;

    const size_t new_count = ctx->bitstream_records != NULL ? utarray_len(ctx->bitstream_records) : 0;
    size_t       kept      = 0;
    for(uint32_t i = 0; i < ctx->bitstream_header.entries; i++)
    {
        const BitstreamEntry *e = &ctx->bitstream_entries[i];
        if(find_record(ctx, e->head, e->track, e->subtrack) == NULL) kept++;
    }

    const size_t total = kept + new_count;
    if(total > UINT32_MAX / sizeof(BitstreamEntry)) return AARUF_ERROR_INCORRECT_DATA_SIZE;

    // Offsets kept are in units of the alignment of the block they come from, so new ones use the same
    const uint8_t alignment_shift = kept != 0 ? ctx->bitstream_header.blockAlignmentShift
                                              : ctx->user_data_ddt_header.blockAlignmentShift;

    BitstreamEntry *entries    = total != 0 ? malloc(total * sizeof(BitstreamEntry)) : NULL;
    char           *table      = NULL;
    uint32_t        table_len  = 0;
    int32_t         res        = AARUF_STATUS_OK;
    size_t          n          = 0;

    if(total != 0 && entries == NULL) return AARUF_ERROR_NOT_ENOUGH_MEMORY;

    for(uint32_t i = 0; i < ctx->bitstream_header.entries && res == AARUF_STATUS_OK; i++)
    {
        const BitstreamEntry *e = &ctx->bitstream_entries[i];
        if(find_record(ctx, e->head, e->track, e->subtrack) != NULL) continue;

        entries[n] = *e;
        res        = add_provenance(&table, &table_len, stored_provenance(ctx, e), &entries[n].provenance);
        n++;
    }

    if(ctx->bitstream_records != NULL)
        for(BitstreamRecord *record = (BitstreamRecord *)utarray_front(ctx->bitstream_records);
            record != NULL && res == AARUF_STATUS_OK;
            record = (BitstreamRecord *)utarray_next(ctx->bitstream_records, record))
        {
            uint64_t position = 0;
            res = write_payload(ctx, record->payload, record->payload_length, alignment_shift, &position);
            if(res != AARUF_STATUS_OK) break;

            entries[n]               = record->entry;
            entries[n].payloadOffset = position >> alignment_shift;
            res = add_provenance(&table, &table_len, record->provenance, &entries[n].provenance);
            n++;
        }

    if(res != AARUF_STATUS_OK)
    {
        free(entries);
        free(table);
        return res;
    }

    // The new block lists every bitstream, so it replaces the one the image had
    for(int k = (int)utarray_len(ctx->index_entries) - 1; k >= 0; k--)
    {
        const IndexEntry *entry = (IndexEntry *)utarray_eltptr(ctx->index_entries, k);
        if(entry && entry->blockType == BitstreamDataBlock) utarray_erase(ctx->index_entries, k, 1);
    }
    ctx->dirty_index_block = true;

    BitstreamHeader header     = {0};
    header.identifier          = BitstreamDataBlock;
    header.entries             = (uint32_t)total;
    header.blockAlignmentShift = alignment_shift;
    header.provenanceLength    = table_len;

    if(total != 0)
    {
        const uint64_t entries_length = (uint64_t)total * sizeof(BitstreamEntry);
        const uint64_t data_length    = entries_length + table_len;
        if(data_length > UINT32_MAX)
        {
            free(entries);
            free(table);
            return AARUF_ERROR_INCORRECT_DATA_SIZE;
        }

        header.crc64 = aaruf_crc64_data((const uint8_t *)entries, (uint32_t)entries_length);
        if(table_len != 0)
        {
            uint64_t crc = 0;
            uint8_t *all = malloc(data_length);
            if(all == NULL)
            {
                free(entries);
                free(table);
                return AARUF_ERROR_NOT_ENOUGH_MEMORY;
            }
            memcpy(all, entries, entries_length);
            memcpy(all + entries_length, table, table_len);
            crc = aaruf_crc64_data(all, (uint32_t)data_length);
            free(all);
            header.crc64 = crc;
        }

        aaruf_fseek(ctx->imageStream, 0, SEEK_END);
        uint64_t       pos  = (uint64_t)aaruf_ftell(ctx->imageStream);
        const uint64_t mask = (1ULL << alignment_shift) - 1;
        if(pos & mask)
        {
            pos = pos + mask & ~mask;
            aaruf_fseek(ctx->imageStream, (aaru_off_t)pos, SEEK_SET);
        }

        if(fwrite(&header, sizeof(BitstreamHeader), 1, ctx->imageStream) != 1 ||
           fwrite(entries, sizeof(BitstreamEntry), total, ctx->imageStream) != total ||
           (table_len != 0 && fwrite(table, table_len, 1, ctx->imageStream) != 1))
        {
            free(entries);
            free(table);
            FATAL("Could not write the bitstream data block");
            return AARUF_ERROR_CANNOT_WRITE_BLOCK_DATA;
        }

        IndexEntry index_entry;
        index_entry.blockType = BitstreamDataBlock;
        index_entry.dataType  = 0;
        index_entry.offset    = pos;
        utarray_push_back(ctx->index_entries, &index_entry);
    }

    // What was written is now what the image has
    free_stored_bitstreams(ctx);
    if(ctx->bitstream_records != NULL)
    {
        utarray_free(ctx->bitstream_records);
        ctx->bitstream_records = NULL;
    }

    ctx->bitstream_header      = header;
    ctx->bitstream_entries     = entries;
    ctx->bitstream_provenance  = table;
    ctx->bitstreams_loaded     = true;
    ctx->dirty_bitstream_block = false;

    TRACE("Wrote %zu bitstreams", total);
    return AARUF_STATUS_OK;
}
