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
 * @file erasure.c
 * @brief Erasure coding setup, parity accumulation, and write-path integration.
 */

#include <stdlib.h>
#include <string.h>

#include "aaruformat.h"
#include "aaruformat/context.h"
#include "aaruformat/consts.h"
#include "aaruformat/enums.h"
#include "aaruformat/errors.h"
#include "aaruformat/structs/data.h"
#include "aaruformat/structs/ddt.h"
#include "aaruformat/structs/erasure.h"
#include "aaruformat/structs/index.h"
#include "internal.h"
#include "log.h"
#include "lib/gf256.h"
#include "lib/reed_solomon.h"

/* =========================================================================
 * Read-path structures (not in on-disk format, internal only)
 * ========================================================================= */

/** @brief In-memory representation of one data stripe (parsed from ECMB). */
typedef struct EcReadStripe
{
    uint16_t              actual_k;       ///< Number of data blocks in this stripe.
    StripeDataBlockEntry *data_entries;   ///< Array of actual_k entries.
    uint64_t             *parity_offsets; ///< Array of M parity block file offsets.
} EcReadStripe;

/** @brief Hash table entry mapping block file offset -> stripe index + position. */
typedef struct EcBlockLookupEntry
{
    uint64_t       block_offset;   ///< Key: file offset of the data block.
    uint32_t       stripe_index;   ///< Index into ec_read_stripes array.
    uint16_t       position;       ///< Position within the stripe (0..actual_k-1).
    UT_hash_handle hh;
} EcBlockLookupEntry;

/* UT_array icd for completed stripe descriptors.
 * Each descriptor is a variable-length blob serialized in-place. We store
 * them as flat byte buffers since the size per stripe depends on K and M. */
static UT_icd ec_stripe_icd = {sizeof(uint8_t), NULL, NULL, NULL};

/* Forward declarations */
void ec_flush_data_stripe(aaruformat_context *ctx, uint32_t slot);

/**
 * @brief Configure erasure coding for a newly created image.
 *
 * Must be called after aaruf_create() and before the first aaruf_write_sector().
 * Allocates K interleaved stripe slots, each with M parity buffers.
 *
 * @param context Opaque context from aaruf_create().
 * @param algorithm ErasureCodingAlgorithm (0=XOR, 1=RS).
 * @param K Data blocks per stripe (>= 1).
 * @param M Parity blocks per stripe (>= 1).
 * @return AARUF_STATUS_OK on success, error code otherwise.
 */
AARU_EXPORT int32_t AARU_CALL aaruf_set_erasure_coding(void *context, uint8_t algorithm, uint16_t K, uint16_t M)
{
    TRACE("Entering aaruf_set_erasure_coding(%p, %u, %u, %u)", context, algorithm, K, M);

    if(context == NULL) return AARUF_STATUS_INVALID_CONTEXT;

    aaruformat_context *ctx = (aaruformat_context *)context;
    if(ctx->magic != AARU_MAGIC) return AARUF_STATUS_INVALID_CONTEXT;
    if(!ctx->is_writing) return AARUF_READ_ONLY;

    /* Validate parameters */
    if(K == 0 || M == 0) return AARUF_ERROR_INCORRECT_DATA_SIZE;
    if((uint32_t)K + M > 255) return AARUF_ERROR_INCORRECT_DATA_SIZE;
    if(algorithm == kErasureCodingXor && M != 1) return AARUF_ERROR_INCORRECT_DATA_SIZE;

    /* Create RS codec */
    rs_context *rs = rs_create(K, M);
    if(!rs) return AARUF_ERROR_NOT_ENOUGH_MEMORY;

    /* Parity buffers are allocated lazily in ec_accumulate_data_block() when the
     * first block's actual on-disk size is known. This avoids allocating at the
     * theoretical maximum (which can be gigabytes with large dataShift values). */

    /* Allocate tracking arrays (K entries per slot × K slots) */
    uint64_t *offsets = (uint64_t *)calloc((size_t)K * K, sizeof(uint64_t));
    uint32_t *sizes   = (uint32_t *)calloc((size_t)K * K, sizeof(uint32_t));
    uint64_t *crcs    = (uint64_t *)calloc((size_t)K * K, sizeof(uint64_t));
    uint16_t *counts  = (uint16_t *)calloc(K, sizeof(uint16_t));

    if(!offsets || !sizes || !crcs || !counts)
    {
        free(offsets); free(sizes); free(crcs); free(counts);
        rs_free(rs);
        return AARUF_ERROR_NOT_ENOUGH_MEMORY;
    }

    /* Initialize completed stripes array */
    UT_array *stripes = NULL;
    utarray_new(stripes, &ec_stripe_icd);

    /* Store in context */
    ctx->ec_algorithm         = algorithm;
    ctx->ec_K                 = K;
    ctx->ec_M                 = M;
    ctx->ec_data_shard_size   = 0;  /* Will be set on first block */
    /* A resumed image may already have the codec created to read its erasure coding */
    if(ctx->ec_rs_ctx) rs_free((rs_context *)ctx->ec_rs_ctx);

    ctx->ec_rs_ctx            = rs;
    ctx->ec_data_parity       = NULL;  /* Allocated lazily */
    ctx->ec_data_block_offsets = offsets;
    ctx->ec_data_block_sizes  = sizes;
    ctx->ec_data_shard_crcs   = crcs;
    ctx->ec_data_stripe_counts = counts;
    ctx->ec_total_data_blocks = 0;
    ctx->ec_data_stripes      = stripes;
    ctx->ec_enabled           = true;

    /* Set feature flag so old readers know parity data exists */
    ctx->header.featureCompatibleRo |= AARU_FEATURE_ROCOMPAT_ERASURE;

    TRACE("Erasure coding configured: algorithm=%u K=%u M=%u (parity buffers deferred)", algorithm, K, M);
    TRACE("Exiting aaruf_set_erasure_coding() = 0");
    return AARUF_STATUS_OK;
}

/**
 * @brief Configure erasure coding from a desired recovery percentage.
 *
 * Computes K and M from the requested percentage of data that should be
 * recoverable. Higher recovery percentages produce higher M values
 * (more parity blocks = better burst-corruption tolerance).
 *
 * Strategy:
 *   M = max(2, min(8, round(20 * percent / 100)))
 *   K = M * 100 / percent
 *
 * This keeps K roughly constant (~16–40) while scaling M monotonically
 * with the requested recovery level:
 *
 *   1%   → RS(200, 2)   M=2, minimum burst tolerance
 *   5%   → RS(40,  2)   M=2
 *   10%  → RS(20,  2)   M=2
 *   15%  → RS(20,  3)   M=3, burst tolerance grows
 *   25%  → RS(20,  5)   M=5
 *   50%  → RS(16,  8)   M=8 (capped), strong burst tolerance
 *   100% → RS(8,   8)   M=8 (capped), maximum protection
 *
 * @param context Opaque context from aaruf_create().
 * @param recovery_percent Desired recoverable percentage (1..100).
 * @return AARUF_STATUS_OK on success, error code otherwise.
 */
AARU_EXPORT int32_t AARU_CALL aaruf_set_erasure_coding_auto(void *context, uint8_t recovery_percent)
{
    TRACE("Entering aaruf_set_erasure_coding_auto(%p, %u)", context, recovery_percent);

    if(recovery_percent == 0 || recovery_percent > 100)
        return AARUF_ERROR_INCORRECT_DATA_SIZE;

    /* M scales with recovery percentage: more recovery = more parity blocks.
     * Target K ≈ 20 (reasonable stripe size), so M ≈ 20 * percent / 100.
     * Clamp to [2, 8]: minimum M=2 for RS burst tolerance, max M=8 for memory. */
    uint16_t M = (uint16_t)((20 * (uint32_t)recovery_percent + 50) / 100);  /* rounded */
    if(M < 2) M = 2;
    if(M > 8) M = 8;

    uint16_t K = (uint16_t)(M * 100 / recovery_percent);
    if(K < 1) K = 1;
    if(K + M > 255) K = 255 - M;

    TRACE("Auto EC: recovery_percent=%u -> K=%u M=%u", recovery_percent, K, M);
    return aaruf_set_erasure_coding(context, kErasureCodingRsVandermonde, K, M);
}

/**
 * @brief Accumulate parity for a data block that was just written to disk.
 *
 * Called from aaruf_close_current_block() after writing BlockHeader + payload
 * to the file but before freeing the compressed data buffer.
 *
 * @param ctx Context with EC enabled.
 * @param block_header Pointer to the BlockHeader that was written.
 * @param lzma_props LZMA properties (may be NULL if not LZMA).
 * @param payload Compressed payload data (or uncompressed if no compression).
 * @param payload_size Size of the payload data.
 * @param file_offset File offset where the block was written.
 */
void ec_accumulate_data_block(aaruformat_context *ctx, const BlockHeader *block_header, const uint8_t *lzma_props,
                              const uint8_t *payload, uint32_t payload_size, uint64_t file_offset)
{
    if(!ctx->ec_enabled) return;

    const uint16_t K     = ctx->ec_K;
    const uint16_t M     = ctx->ec_M;

    /* Consecutive stripe assignment: fill slot 0 completely before starting slot 1.
     * With interleaved assignment (slot = total % K), a small image with N < K*K blocks
     * produces K partial stripes, each requiring M parity blocks → overhead = M*K/N
     * instead of the intended M/K. Consecutive assignment produces at most 1 partial
     * stripe at the end, giving correct M/K overhead regardless of image size. */
    uint32_t slot = 0; /* Always use slot 0 for consecutive assignment */

    /* Position within this slot's stripe */
    uint16_t pos = ctx->ec_data_stripe_counts[slot];

    /* Compute actual on-disk size of this block */
    uint32_t actual_size = (uint32_t)sizeof(BlockHeader);
    if(block_header->compression == kCompressionLzma && lzma_props)
        actual_size += LZMA_PROPERTIES_LENGTH;
    actual_size += payload_size;

    /* Lazy allocation: allocate parity buffers on first use, or grow if this
     * block is larger than any previously seen. This avoids pre-allocating at
     * the theoretical maximum (which can be gigabytes with large dataShift). */
    if(ctx->ec_data_parity == NULL)
    {
        /* First block — allocate parity buffers at this block's size + 25% headroom */
        ctx->ec_data_shard_size = actual_size + actual_size / 4;
        ctx->ec_data_parity = (uint8_t **)calloc((size_t)K * M, sizeof(uint8_t *));
        if(!ctx->ec_data_parity) return;
        for(uint32_t i = 0; i < (uint32_t)K * M; i++)
        {
            ctx->ec_data_parity[i] = (uint8_t *)calloc(1, ctx->ec_data_shard_size);
            if(!ctx->ec_data_parity[i]) return;
        }
        TRACE("EC parity buffers allocated: %u × %u bytes", K * M, ctx->ec_data_shard_size);
    }
    else if(actual_size > ctx->ec_data_shard_size)
    {
        /* This block is larger than current shard size — grow all parity buffers.
         * Zero-extend the existing data (realloc + memset the new region). */
        uint32_t old_size = ctx->ec_data_shard_size;
        uint32_t new_size = actual_size + actual_size / 4;
        TRACE("EC parity buffers growing: %u → %u bytes", old_size, new_size);
        for(uint32_t i = 0; i < (uint32_t)K * M; i++)
        {
            uint8_t *grown = (uint8_t *)realloc(ctx->ec_data_parity[i], new_size);
            if(!grown) return;
            memset(grown + old_size, 0, new_size - old_size);
            ctx->ec_data_parity[i] = grown;
        }
        ctx->ec_data_shard_size = new_size;
    }

    const uint32_t shard = ctx->ec_data_shard_size;

    /* Build on-disk shard in a temp buffer */
    uint8_t *shard_buf = (uint8_t *)calloc(1, shard);
    if(!shard_buf) return; /* Best effort — if OOM, skip parity for this block */

    /* Copy BlockHeader */
    memcpy(shard_buf, block_header, sizeof(BlockHeader));
    uint32_t offset = sizeof(BlockHeader);

    /* Copy LZMA properties if applicable */
    if(block_header->compression == kCompressionLzma && lzma_props)
    {
        memcpy(shard_buf + offset, lzma_props, LZMA_PROPERTIES_LENGTH);
        offset += LZMA_PROPERTIES_LENGTH;
    }

    /* Copy payload */
    memcpy(shard_buf + offset, payload, payload_size);

    /* Compute CRC64 of the shard (only actual_size bytes matter — rest is zero) */
    uint64_t shard_crc = aaruf_crc64_data(shard_buf, actual_size);

    /* Record tracking info */
    size_t tracking_idx = (size_t)slot * K + pos;
    ctx->ec_data_block_offsets[tracking_idx] = file_offset;
    ctx->ec_data_block_sizes[tracking_idx]   = actual_size;
    ctx->ec_data_shard_crcs[tracking_idx]    = shard_crc;

    /* Accumulate into parity buffers for this slot.
     * Only process actual_size bytes — bytes beyond that are zero and
     * GF_mul(0, coeff) = 0, so they contribute nothing to parity. */
    for(uint16_t m = 0; m < M; m++)
    {
        uint8_t coeff = rs_get_coefficient((rs_context *)ctx->ec_rs_ctx, m, pos);
        size_t  parity_idx = (size_t)slot * M + m;
        rs_encode_incremental(coeff, shard_buf, ctx->ec_data_parity[parity_idx], actual_size);
    }

    free(shard_buf);

    ctx->ec_data_stripe_counts[slot]++;
    ctx->ec_total_data_blocks++;

    /* Check if this stripe slot is full → write parity blocks */
    if(ctx->ec_data_stripe_counts[slot] == K)
    {
        ec_flush_data_stripe(ctx, slot);
    }
}

/**
 * @brief Write M parity blocks for a completed data stripe slot and record the stripe descriptor.
 *
 * @param ctx Context with EC enabled.
 * @param slot Stripe slot index (0 .. K-1).
 */
void ec_flush_data_stripe(aaruformat_context *ctx, uint32_t slot)
{
    const uint16_t K     = ctx->ec_K;
    const uint16_t M     = ctx->ec_M;
    const uint32_t shard = ctx->ec_data_shard_size;
    uint16_t actual_k    = ctx->ec_data_stripe_counts[slot];

    if(actual_k == 0) return;

    /* Build and serialize stripe descriptor:
     * [actualK: uint16_t]
     * [actualK × StripeDataBlockEntry: offset(8) + onDiskSize(4) + shardCrc64(8) = 20 bytes each]
     * [M × StripeParityBlockEntry: offset(8) = 8 bytes each]
     */
    size_t desc_data_size = sizeof(uint16_t) + (size_t)actual_k * sizeof(StripeDataBlockEntry) +
                            (size_t)M * sizeof(StripeParityBlockEntry);
    uint8_t *desc = (uint8_t *)calloc(1, desc_data_size);
    if(!desc) return;

    uint8_t *p = desc;

    /* Write actualK */
    memcpy(p, &actual_k, sizeof(uint16_t)); p += sizeof(uint16_t);

    /* Write data block entries */
    for(uint16_t k = 0; k < actual_k; k++)
    {
        size_t idx = (size_t)slot * K + k;
        StripeDataBlockEntry entry;
        entry.offset     = ctx->ec_data_block_offsets[idx];
        entry.onDiskSize = ctx->ec_data_block_sizes[idx];
        entry.shardCrc64 = ctx->ec_data_shard_crcs[idx];
        memcpy(p, &entry, sizeof(StripeDataBlockEntry)); p += sizeof(StripeDataBlockEntry);
    }

    /* Write M parity blocks to disk. Only write up to max_block_size bytes
     * of parity — bytes beyond the largest actual block in this stripe are
     * guaranteed to be zero (RS of zero tails = zero).
     * This is the key optimization: parity size scales with actual compressed
     * block size, not with the theoretical maximum uncompressed block size. */
    uint32_t max_block_size = 0;
    for(uint16_t k = 0; k < actual_k; k++)
    {
        size_t idx = (size_t)slot * K + k;
        if(ctx->ec_data_block_sizes[idx] > max_block_size)
            max_block_size = ctx->ec_data_block_sizes[idx];
    }
    if(max_block_size == 0) max_block_size = shard; /* safety fallback */

    uint64_t alignment_mask = (1ULL << ctx->user_data_ddt_header.blockAlignmentShift) - 1;

    for(uint16_t m = 0; m < M; m++)
    {
        size_t parity_idx = (size_t)slot * M + m;
        uint8_t *parity_data = ctx->ec_data_parity[parity_idx];

        BlockHeader parity_header;
        memset(&parity_header, 0, sizeof(BlockHeader));
        parity_header.identifier  = DataBlock;
        parity_header.type        = kDataTypeErasureParity;
        parity_header.compression = kCompressionNone;
        parity_header.sectorSize  = 0;
        parity_header.length      = max_block_size;
        parity_header.cmpLength   = max_block_size;
        parity_header.crc64       = aaruf_crc64_data(parity_data, max_block_size);
        parity_header.cmpCrc64    = parity_header.crc64;

        aaruf_fseek(ctx->imageStream, 0, SEEK_END);
        uint64_t parity_offset = (uint64_t)aaruf_ftell(ctx->imageStream);
        parity_offset = (parity_offset + alignment_mask) & ~alignment_mask;
        aaruf_fseek(ctx->imageStream, (aaru_off_t)parity_offset, SEEK_SET);

        fwrite(&parity_header, sizeof(BlockHeader), 1, ctx->imageStream);
        fwrite(parity_data, max_block_size, 1, ctx->imageStream);

        /* Record parity offset in descriptor */
        StripeParityBlockEntry pentry;
        pentry.offset = parity_offset;
        memcpy(p, &pentry, sizeof(StripeParityBlockEntry)); p += sizeof(StripeParityBlockEntry);

        /* Add index entry */
        IndexEntry ie = {.blockType = DataBlock, .dataType = kDataTypeErasureParity, .offset = parity_offset};
        utarray_push_back(ctx->index_entries, &ie);
        ctx->dirty_index_block = true;

        /* Update next_block_position */
        uint64_t total = sizeof(BlockHeader) + parity_header.cmpLength;
        ctx->next_block_position = (parity_offset + total + alignment_mask) & ~alignment_mask;

        /* Reset parity buffer */
        memset(parity_data, 0, shard);
    }

    /* Store the completed stripe descriptor */
    for(size_t i = 0; i < desc_data_size; i++)
        utarray_push_back(ctx->ec_data_stripes, &desc[i]);

    free(desc);

    /* Reset stripe slot tracking */
    for(uint16_t k = 0; k < K; k++)
    {
        size_t idx = (size_t)slot * K + k;
        ctx->ec_data_block_offsets[idx] = 0;
        ctx->ec_data_block_sizes[idx]   = 0;
        ctx->ec_data_shard_crcs[idx]    = 0;
    }
    ctx->ec_data_stripe_counts[slot] = 0;
}

/**
 * @brief Compute and write batch parity for a set of blocks already on disk.
 *
 * Reads each block's on-disk bytes from file, computes RS parity, writes
 * M parity DLBKs, returns serialized stripe descriptor bytes.
 */
static void ec_write_batch_parity(aaruformat_context *ctx,
                                  const uint64_t *offsets, const uint32_t *sizes,
                                  uint32_t block_count, uint8_t group_type,
                                  uint16_t parity_data_type,
                                  uint8_t **out_desc, size_t *out_desc_len,
                                  StripeGroupDescriptor *out_group)
{
    *out_desc = NULL;
    *out_desc_len = 0;
    if(block_count == 0) return;

    const uint16_t M = ctx->ec_M;

    /* A stripe holds at most 255 shards, parity included: GF(2^8) has no more evaluation points. A group with more
     * blocks than fit in one stripe is split in consecutive stripes of K blocks, the last one possibly partial.
     * All use the same RS(K, M) code: the positions a partial stripe does not use are all-zero shards. */
    const uint16_t K = (uint16_t)(block_count > (uint32_t)(255 - M) ? 255 - M : block_count);
    const uint32_t stripe_count = (block_count + K - 1) / K;

    uint32_t shard_size = 0;
    for(uint32_t i = 0; i < block_count; i++)
        if(sizes[i] > shard_size) shard_size = sizes[i];

    rs_context *rs = rs_create(K, M);
    if(!rs) return;

    uint8_t **parity = (uint8_t **)calloc(M, sizeof(uint8_t *));
    if(!parity) { rs_free(rs); return; }
    for(uint16_t m = 0; m < M; m++)
    {
        parity[m] = (uint8_t *)calloc(1, shard_size);
        if(!parity[m]) { for(uint16_t j = 0; j < m; j++) free(parity[j]); free(parity); rs_free(rs); return; }
    }

    size_t desc_size = (size_t)stripe_count * (sizeof(uint16_t) + (size_t)M * sizeof(StripeParityBlockEntry)) +
                       (size_t)block_count * sizeof(StripeDataBlockEntry);
    uint8_t *desc = (uint8_t *)calloc(1, desc_size);
    uint8_t *shard_buf = (uint8_t *)calloc(1, shard_size);
    if(!desc || !shard_buf)
    {
        free(desc); free(shard_buf);
        for(uint16_t m = 0; m < M; m++) free(parity[m]);
        free(parity); rs_free(rs);
        return;
    }

    uint8_t *dp = desc;
    uint64_t alignment_mask = (1ULL << ctx->user_data_ddt_header.blockAlignmentShift) - 1;

    for(uint32_t stripe = 0; stripe < stripe_count; stripe++)
    {
        const uint32_t first    = stripe * K;
        const uint16_t actual_k = (uint16_t)(block_count - first > K ? K : block_count - first);

        memcpy(dp, &actual_k, sizeof(uint16_t)); dp += sizeof(uint16_t);

        for(uint16_t m = 0; m < M; m++) memset(parity[m], 0, shard_size);

        /* Largest block of this stripe: parity beyond it is zero and is not written */
        uint32_t stripe_size = 0;

        for(uint16_t k = 0; k < actual_k; k++)
        {
            const uint32_t read_size = sizes[first + k];
            if(read_size > stripe_size) stripe_size = read_size;

            memset(shard_buf, 0, shard_size);
            aaruf_fseek(ctx->imageStream, (aaru_off_t)offsets[first + k], SEEK_SET);
            fread(shard_buf, read_size, 1, ctx->imageStream);

            /* Over the on-disk bytes of the block only, not over the zero padding of the shard */
            uint64_t shard_crc = aaruf_crc64_data(shard_buf, read_size);

            StripeDataBlockEntry entry;
            entry.offset = offsets[first + k]; entry.onDiskSize = sizes[first + k]; entry.shardCrc64 = shard_crc;
            memcpy(dp, &entry, sizeof(StripeDataBlockEntry)); dp += sizeof(StripeDataBlockEntry);

            for(uint16_t m = 0; m < M; m++)
            {
                uint8_t coeff = rs_get_coefficient(rs, m, k);
                rs_encode_incremental(coeff, shard_buf, parity[m], shard_size);
            }
        }

        for(uint16_t m = 0; m < M; m++)
        {
            BlockHeader ph;
            memset(&ph, 0, sizeof(ph));
            ph.identifier = DataBlock; ph.type = parity_data_type;
            ph.compression = kCompressionNone;
            ph.length = stripe_size; ph.cmpLength = stripe_size;
            ph.crc64 = aaruf_crc64_data(parity[m], stripe_size); ph.cmpCrc64 = ph.crc64;

            aaruf_fseek(ctx->imageStream, 0, SEEK_END);
            uint64_t po = ((uint64_t)aaruf_ftell(ctx->imageStream) + alignment_mask) & ~alignment_mask;
            aaruf_fseek(ctx->imageStream, (aaru_off_t)po, SEEK_SET);
            fwrite(&ph, sizeof(BlockHeader), 1, ctx->imageStream);
            fwrite(parity[m], stripe_size, 1, ctx->imageStream);

            StripeParityBlockEntry pe; pe.offset = po;
            memcpy(dp, &pe, sizeof(StripeParityBlockEntry)); dp += sizeof(StripeParityBlockEntry);

            IndexEntry ie = {.blockType = DataBlock, .dataType = parity_data_type, .offset = po};
            utarray_push_back(ctx->index_entries, &ie);
            ctx->dirty_index_block = true;
        }
    }

    free(shard_buf);
    for(uint16_t m = 0; m < M; m++) free(parity[m]);
    free(parity); rs_free(rs);

    memset(out_group, 0, sizeof(StripeGroupDescriptor));
    out_group->groupType = group_type; out_group->K = K; out_group->M = M;
    out_group->shardSize = shard_size; out_group->stripeCount = stripe_count; out_group->interleaveDepth = 1;
    *out_desc = desc; *out_desc_len = desc_size;
}

/**
 * @brief Collect file offsets and on-disk sizes for index entries matching a block type.
 */
static void ec_collect_blocks_by_type(aaruformat_context *ctx, uint32_t block_type,
                                      uint64_t **out_offsets, uint32_t **out_sizes, uint32_t *out_count)
{
    *out_offsets = NULL; *out_sizes = NULL; *out_count = 0;
    uint32_t n = (uint32_t)utarray_len(ctx->index_entries);
    if(n == 0) return;

    uint32_t count = 0;
    for(uint32_t i = 0; i < n; i++)
    {
        IndexEntry *ie = (IndexEntry *)utarray_eltptr(ctx->index_entries, i);
        if(ie->blockType == block_type) count++;
    }
    if(count == 0) return;

    uint64_t *offsets = (uint64_t *)malloc(count * sizeof(uint64_t));
    uint32_t *sizes   = (uint32_t *)malloc(count * sizeof(uint32_t));
    if(!offsets || !sizes) { free(offsets); free(sizes); return; }

    uint32_t idx = 0;
    for(uint32_t i = 0; i < n && idx < count; i++)
    {
        IndexEntry *ie = (IndexEntry *)utarray_eltptr(ctx->index_entries, i);
        if(ie->blockType != block_type) continue;
        offsets[idx] = ie->offset;
        aaruf_fseek(ctx->imageStream, (aaru_off_t)ie->offset, SEEK_SET);
        if(block_type == DeDuplicationTable2 || block_type == DeDuplicationTableSecondary)
        {
            DdtHeader2 ddt_hdr;
            if(fread(&ddt_hdr, sizeof(DdtHeader2), 1, ctx->imageStream) == 1)
                sizes[idx] = (uint32_t)(sizeof(DdtHeader2) + ddt_hdr.cmpLength);
            else sizes[idx] = sizeof(DdtHeader2);
        }
        else
        {
            BlockHeader blk_hdr;
            if(fread(&blk_hdr, sizeof(BlockHeader), 1, ctx->imageStream) == 1)
                sizes[idx] = (uint32_t)(sizeof(BlockHeader) + blk_hdr.cmpLength);
            else sizes[idx] = sizeof(BlockHeader);
        }
        idx++;
    }
    *out_offsets = offsets; *out_sizes = sizes; *out_count = idx;
}

/**
 * @brief Flush all partial data stripes and write parity for all groups + ECMB + recovery footer.
 */
void ec_finalize(aaruformat_context *ctx)
{
    if(!ctx->ec_enabled) return;

    const uint16_t K = ctx->ec_K;
    const uint16_t M = ctx->ec_M;

    /* --- Group 0: Data blocks (flush partial stripes) --- */
    for(uint16_t slot = 0; slot < K; slot++)
        if(ctx->ec_data_stripe_counts[slot] > 0)
            ec_flush_data_stripe(ctx, slot);

    uint32_t data_stripe_count = 0;
    {
        size_t total_bytes = utarray_len(ctx->ec_data_stripes);
        uint8_t *base = (uint8_t *)utarray_front(ctx->ec_data_stripes);
        size_t pos = 0;
        while(base && pos + sizeof(uint16_t) <= total_bytes)
        {
            uint16_t ak;
            memcpy(&ak, base + pos, sizeof(uint16_t));
            pos += sizeof(uint16_t) + (size_t)ak * sizeof(StripeDataBlockEntry) + (size_t)M * sizeof(StripeParityBlockEntry);
            data_stripe_count++;
        }
    }

    StripeGroupDescriptor data_group;
    memset(&data_group, 0, sizeof(data_group));
    data_group.groupType = kECGroupData; data_group.K = K; data_group.M = M;
    data_group.shardSize = ctx->ec_data_shard_size; data_group.stripeCount = data_stripe_count;
    data_group.interleaveDepth = K;
    size_t data_stripe_data_len = utarray_len(ctx->ec_data_stripes);

    /* --- Group 1: DDT secondary --- */
    uint8_t *ddt_sec_desc = NULL; size_t ddt_sec_desc_len = 0;
    StripeGroupDescriptor ddt_sec_group; memset(&ddt_sec_group, 0, sizeof(ddt_sec_group));
    {
        uint64_t *off; uint32_t *sz; uint32_t cnt;
        ec_collect_blocks_by_type(ctx, DeDuplicationTableSecondary, &off, &sz, &cnt);
        if(cnt > 0) { ec_write_batch_parity(ctx, off, sz, cnt, kECGroupDdtSecondary, kDataTypeErasureParityDdt, &ddt_sec_desc, &ddt_sec_desc_len, &ddt_sec_group); free(off); free(sz); }
    }

    /* --- Group 2: DDT primary --- */
    uint8_t *ddt_pri_desc = NULL; size_t ddt_pri_desc_len = 0;
    StripeGroupDescriptor ddt_pri_group; memset(&ddt_pri_group, 0, sizeof(ddt_pri_group));
    {
        uint64_t *off; uint32_t *sz; uint32_t cnt;
        ec_collect_blocks_by_type(ctx, DeDuplicationTable2, &off, &sz, &cnt);
        if(cnt > 0) { ec_write_batch_parity(ctx, off, sz, cnt, kECGroupDdtPrimary, kDataTypeErasureParityDdtPrimary, &ddt_pri_desc, &ddt_pri_desc_len, &ddt_pri_group); free(off); free(sz); }
    }

    /* --- Group 3: Metadata — all blocks that are not data/parity, DDT, or index.
     * These include TracksBlock, ChecksumBlock, GeometryBlock, MetadataBlock, DumpHardwareBlock,
     * DumpHardwareTracksBlock, CicmBlock, AaruMetadataJsonBlock, and DataBlock with non-UserData types (media tags,
     * sector prefix/suffix, subchannel, etc.).
     *
     * IMPORTANT: non-DataBlock types have different header layouts. We cannot read their
     * cmpLength via BlockHeader. Instead, compute on-disk size from index entry offsets:
     * sort by offset, then size[i] = offset[i+1] - offset[i]. For the last entry, read
     * from the block's header struct if it's a DataBlock, otherwise use a reasonable bound. */
    uint8_t *meta_desc = NULL; size_t meta_desc_len = 0;
    StripeGroupDescriptor meta_group; memset(&meta_group, 0, sizeof(meta_group));
    {
        uint32_t n = (uint32_t)utarray_len(ctx->index_entries);

        /* Collect metadata block offsets */
        uint32_t count = 0;
        for(uint32_t i = 0; i < n; i++)
        {
            IndexEntry *ie = (IndexEntry *)utarray_eltptr(ctx->index_entries, i);
            /* Skip user data blocks and parity blocks */
            if(ie->blockType == DataBlock && (ie->dataType == kDataTypeUserData ||
               (ie->dataType >= kDataTypeErasureParity && ie->dataType <= kDataTypeErasureParityIndex))) continue;
            /* Skip DDT blocks */
            if(ie->blockType == DeDuplicationTable2 || ie->blockType == DeDuplicationTableSecondary ||
               ie->blockType == DeDuplicationTable) continue;
            /* Skip index blocks */
            if(ie->blockType == IndexBlock || ie->blockType == IndexBlock2 || ie->blockType == IndexBlock3) continue;
            count++;
        }

        if(count > 0)
        {
            uint64_t *off = (uint64_t *)malloc(count * sizeof(uint64_t));
            uint32_t *sz  = (uint32_t *)calloc(count, sizeof(uint32_t));
            uint32_t *bt  = (uint32_t *)malloc(count * sizeof(uint32_t));
            if(off && sz && bt)
            {
                /* Collect offsets and block types */
                uint32_t idx = 0;
                for(uint32_t i = 0; i < n && idx < count; i++)
                {
                    IndexEntry *ie = (IndexEntry *)utarray_eltptr(ctx->index_entries, i);
                    if(ie->blockType == DataBlock && (ie->dataType == kDataTypeUserData ||
                       (ie->dataType >= kDataTypeErasureParity && ie->dataType <= kDataTypeErasureParityIndex))) continue;
                    if(ie->blockType == DeDuplicationTable2 || ie->blockType == DeDuplicationTableSecondary ||
                       ie->blockType == DeDuplicationTable) continue;
                    if(ie->blockType == IndexBlock || ie->blockType == IndexBlock2 || ie->blockType == IndexBlock3) continue;
                    off[idx] = ie->offset;
                    bt[idx]  = ie->blockType;
                    idx++;
                }

                /* Compute on-disk sizes. For DataBlock types, read cmpLength from header.
                 * For other block types (TracksBlock, ChecksumBlock, etc.), read their
                 * specific header to get the payload length. Use a generic approach:
                 * read the entire block up to the next block's offset. */
                for(uint32_t i = 0; i < idx; i++)
                {
                    if(bt[i] == DataBlock)
                    {
                        /* DataBlock: cmpLength at offset 12 in header */
                        aaruf_fseek(ctx->imageStream, (aaru_off_t)off[i], SEEK_SET);
                        BlockHeader bh;
                        if(fread(&bh, sizeof(BlockHeader), 1, ctx->imageStream) == 1)
                            sz[i] = (uint32_t)(sizeof(BlockHeader) + bh.cmpLength);
                        else
                            sz[i] = sizeof(BlockHeader);
                    }
                    else
                    {
                        /* Non-DataBlock: determine size by finding the next index entry
                         * at a higher offset. This gives the gap between this block and
                         * the next, which is the on-disk size (aligned). */
                        uint64_t next_offset = UINT64_MAX;
                        for(uint32_t j = 0; j < n; j++)
                        {
                            IndexEntry *je = (IndexEntry *)utarray_eltptr(ctx->index_entries, j);
                            if(je->offset > off[i] && je->offset < next_offset)
                                next_offset = je->offset;
                        }
                        if(next_offset != UINT64_MAX)
                            sz[i] = (uint32_t)(next_offset - off[i]);
                        else
                        {
                            /* Last block before index — use index offset as bound */
                            if(ctx->header.indexOffset > off[i])
                                sz[i] = (uint32_t)(ctx->header.indexOffset - off[i]);
                            else
                                sz[i] = 4096; /* safe fallback */
                        }
                    }
                }

                ec_write_batch_parity(ctx, off, sz, idx, kECGroupMetadata, kDataTypeErasureParityMeta,
                                      &meta_desc, &meta_desc_len, &meta_group);
            }
            free(off); free(sz); free(bt);
        }
    }

    /* --- Group 4: Index (K=1, M replicas) --- */
    uint8_t *idx_desc = NULL; size_t idx_desc_len = 0;
    StripeGroupDescriptor idx_group; memset(&idx_group, 0, sizeof(idx_group));
    if(ctx->header.indexOffset > 0)
    {
        uint64_t io = ctx->header.indexOffset;
        aaruf_fseek(ctx->imageStream, (aaru_off_t)io, SEEK_SET);
        IndexHeader3 ih;
        if(fread(&ih, sizeof(IndexHeader3), 1, ctx->imageStream) == 1)
        {
            uint32_t isz = (uint32_t)(sizeof(IndexHeader3) + ih.entries * sizeof(IndexEntry));
            ec_write_batch_parity(ctx, &io, &isz, 1, kECGroupIndex, kDataTypeErasureParityIndex, &idx_desc, &idx_desc_len, &idx_group);
        }
    }

    /* --- Build ECMB with all groups --- */
    uint8_t group_count = 1; /* data always present */
    if(ddt_sec_desc) group_count++;
    if(ddt_pri_desc) group_count++;
    if(meta_desc) group_count++;
    if(idx_desc) group_count++;

    size_t payload_len = sizeof(StripeGroupDescriptor) + data_stripe_data_len;
    if(ddt_sec_desc) payload_len += sizeof(StripeGroupDescriptor) + ddt_sec_desc_len;
    if(ddt_pri_desc) payload_len += sizeof(StripeGroupDescriptor) + ddt_pri_desc_len;
    if(meta_desc)    payload_len += sizeof(StripeGroupDescriptor) + meta_desc_len;
    if(idx_desc)     payload_len += sizeof(StripeGroupDescriptor) + idx_desc_len;

    uint8_t *payload = (uint8_t *)malloc(payload_len);
    if(!payload) { free(ddt_sec_desc); free(ddt_pri_desc); free(meta_desc); free(idx_desc); return; }

    uint8_t *wp = payload;
    /* Data group */
    memcpy(wp, &data_group, sizeof(StripeGroupDescriptor)); wp += sizeof(StripeGroupDescriptor);
    if(data_stripe_data_len > 0) { uint8_t *b = (uint8_t *)utarray_front(ctx->ec_data_stripes); if(b) { memcpy(wp, b, data_stripe_data_len); wp += data_stripe_data_len; } }

#define WRITE_GROUP(desc, desc_len, grp) \
    if(desc) { memcpy(wp, &(grp), sizeof(StripeGroupDescriptor)); wp += sizeof(StripeGroupDescriptor); \
               memcpy(wp, (desc), (desc_len)); wp += (desc_len); }

    WRITE_GROUP(ddt_sec_desc, ddt_sec_desc_len, ddt_sec_group)
    WRITE_GROUP(ddt_pri_desc, ddt_pri_desc_len, ddt_pri_group)
    WRITE_GROUP(meta_desc, meta_desc_len, meta_group)
    WRITE_GROUP(idx_desc, idx_desc_len, idx_group)
#undef WRITE_GROUP

    free(ddt_sec_desc); free(ddt_pri_desc); free(meta_desc); free(idx_desc);

    uint64_t payload_crc = aaruf_crc64_data(payload, (uint32_t)payload_len);

    ErasureCodingMapHeader ecmb;
    memset(&ecmb, 0, sizeof(ecmb));
    ecmb.identifier = ErasureCodingMapBlock; ecmb.algorithm = ctx->ec_algorithm;
    ecmb.stripeGroupCount = group_count; ecmb.compression = kCompressionNone;
    ecmb.length = payload_len; ecmb.cmpLength = payload_len;
    ecmb.crc64 = payload_crc; ecmb.cmpCrc64 = payload_crc;

    uint64_t alignment_mask = (1ULL << ctx->user_data_ddt_header.blockAlignmentShift) - 1;
    aaruf_fseek(ctx->imageStream, 0, SEEK_END);
    uint64_t ecmb_offset = ((uint64_t)aaruf_ftell(ctx->imageStream) + alignment_mask) & ~alignment_mask;
    aaruf_fseek(ctx->imageStream, (aaru_off_t)ecmb_offset, SEEK_SET);
    fwrite(&ecmb, sizeof(ErasureCodingMapHeader), 1, ctx->imageStream);
    fwrite(payload, payload_len, 1, ctx->imageStream);
    uint64_t ecmb_total = sizeof(ErasureCodingMapHeader) + payload_len;

    /* Duplicate ECMB */
    uint64_t ecmb2_offset = (ecmb_offset + ecmb_total + alignment_mask) & ~alignment_mask;
    aaruf_fseek(ctx->imageStream, (aaru_off_t)ecmb2_offset, SEEK_SET);
    fwrite(&ecmb, sizeof(ErasureCodingMapHeader), 1, ctx->imageStream);
    fwrite(payload, payload_len, 1, ctx->imageStream);
    free(payload);

    /* Recovery footer */
    AaruRecoveryFooter footer;
    memset(&footer, 0, sizeof(footer));
    footer.ecmbOffset = ecmb_offset; footer.ecmbLength = ecmb_total;
    footer.headerCrc64 = aaruf_crc64_data((const uint8_t *)&ctx->header, sizeof(AaruHeaderV2));
    memcpy(&footer.backupHeader, &ctx->header, sizeof(AaruHeaderV2));
    footer.footerMagic = AARU_RECOVERY_FOOTER_MAGIC;

    aaruf_fseek(ctx->imageStream, 0, SEEK_END);
    fwrite(&footer, sizeof(AaruRecoveryFooter), 1, ctx->imageStream);

    TRACE("Wrote ECMB at offset %" PRIu64 " (%u groups, %" PRIu64 " bytes), footer at EOF",
          ecmb_offset, group_count, ecmb_total);
}

/* =========================================================================
 * Generic block recovery (any group)
 * ========================================================================= */

int32_t ec_recover_raw_block(aaruformat_context *ctx, uint64_t block_offset,
                             uint8_t **recovered_data, uint32_t *recovered_size,
                             void *stripes_ptr, uint32_t stripe_count, void *lookup_ptr,
                             uint16_t group_K, uint16_t group_M, uint32_t group_shard_size)
{
    *recovered_data = NULL;
    *recovered_size = 0;

    if(!ctx->ec_recovery_available || ctx->ec_recovery_in_progress) return AARUF_ERROR_CANNOT_READ_BLOCK;

    EcBlockLookupEntry *le = NULL;
    HASH_FIND(hh, (EcBlockLookupEntry *)lookup_ptr, &block_offset, sizeof(uint64_t), le);
    if(!le) return AARUF_ERROR_CANNOT_READ_BLOCK;

    ctx->ec_recovery_in_progress = true;

    EcReadStripe *stripes = (EcReadStripe *)stripes_ptr;
    EcReadStripe *stripe  = &stripes[le->stripe_index];
    uint16_t total_shards = group_K + group_M;

    uint8_t **shards  = (uint8_t **)calloc(total_shards, sizeof(uint8_t *));
    uint8_t  *present = (uint8_t *)calloc(total_shards, 1);
    if(!shards || !present) { free(shards); free(present); ctx->ec_recovery_in_progress = false; return AARUF_ERROR_NOT_ENOUGH_MEMORY; }

    for(uint16_t i = 0; i < total_shards; i++)
    {
        shards[i] = (uint8_t *)calloc(1, group_shard_size);
        if(!shards[i]) { for(uint16_t j = 0; j < i; j++) free(shards[j]); free(shards); free(present); ctx->ec_recovery_in_progress = false; return AARUF_ERROR_NOT_ENOUGH_MEMORY; }
    }

    /* Read data shards, verify CRC */
    for(uint16_t k = 0; k < stripe->actual_k; k++)
    {
        StripeDataBlockEntry *de = &stripe->data_entries[k];
        uint32_t read_size = de->onDiskSize > group_shard_size ? group_shard_size : de->onDiskSize;
        aaruf_fseek(ctx->imageStream, (aaru_off_t)de->offset, SEEK_SET);
        if(fread(shards[k], read_size, 1, ctx->imageStream) != 1) { present[k] = 0; continue; }
        present[k] = aaruf_crc64_data(shards[k], read_size) == de->shardCrc64 ? 1 : 0;

        /* Images written before version 1.0 calculated the CRC of these groups over the whole zero-padded shard */
        if(!present[k] && read_size < group_shard_size)
            present[k] = aaruf_crc64_data(shards[k], group_shard_size) == de->shardCrc64 ? 1 : 0;
    }

    for(uint16_t k = stripe->actual_k; k < group_K; k++)
        present[k] = 1;

    /* Read parity shards */
    for(uint16_t m = 0; m < group_M; m++)
    {
        uint16_t si = group_K + m;
        aaruf_fseek(ctx->imageStream, (aaru_off_t)stripe->parity_offsets[m], SEEK_SET);
        BlockHeader ph;
        if(fread(&ph, sizeof(BlockHeader), 1, ctx->imageStream) != 1) { present[si] = 0; continue; }
        uint32_t to_read = ph.length > group_shard_size ? group_shard_size : ph.length;
        if(fread(shards[si], to_read, 1, ctx->imageStream) != 1) { present[si] = 0; continue; }
        present[si] = 1;
    }

    rs_context *rs = rs_create(group_K, group_M);
    if(!rs) { for(uint16_t i = 0; i < total_shards; i++) free(shards[i]); free(shards); free(present); ctx->ec_recovery_in_progress = false; return AARUF_ERROR_NOT_ENOUGH_MEMORY; }

    int rc = rs_decode(rs, shards, present, group_shard_size);
    rs_free(rs);

    int32_t result = AARUF_ERROR_CANNOT_READ_BLOCK;
    if(rc == 0)
    {
        uint16_t pos = le->position;
        uint32_t sz = stripe->data_entries[pos].onDiskSize;
        *recovered_data = (uint8_t *)malloc(sz);
        if(*recovered_data)
        {
            memcpy(*recovered_data, shards[pos], sz);
            *recovered_size = sz;
            result = AARUF_STATUS_OK;
        }
    }

    for(uint16_t i = 0; i < total_shards; i++) free(shards[i]);
    free(shards); free(present);
    ctx->ec_recovery_in_progress = false;
    return result;
}

/**
 * Reads a protected block of a group and checks it against the CRC kept in the erasure coding map. A block that
 * does not match is rebuilt from the other blocks and the parity of its stripe.
 *
 * @return AARUF_STATUS_OK with the on-disk bytes of the block as they were written, to be freed by the caller. An
 *         error when the block is not in the group or cannot be rebuilt.
 */
static int32_t ec_read_verified_block(aaruformat_context *ctx, uint64_t block_offset, uint8_t **data, uint32_t *size,
                                      void *stripes_ptr, uint32_t stripe_count, void *lookup_ptr, uint16_t group_K,
                                      uint16_t group_M, uint32_t group_shard_size)
{
    *data = NULL;
    *size = 0;

    if(!stripes_ptr || stripe_count == 0) return AARUF_ERROR_CANNOT_READ_BLOCK;

    EcBlockLookupEntry *le = NULL;
    HASH_FIND(hh, (EcBlockLookupEntry *)lookup_ptr, &block_offset, sizeof(uint64_t), le);
    if(!le || le->stripe_index >= stripe_count) return AARUF_ERROR_CANNOT_READ_BLOCK;

    const EcReadStripe         *stripe = &((EcReadStripe *)stripes_ptr)[le->stripe_index];
    const StripeDataBlockEntry *de     = &stripe->data_entries[le->position];

    if(de->onDiskSize > 0 && de->onDiskSize <= group_shard_size)
    {
        /* As big as the shard, zero padded: images written before version 1.0 calculated the CRC over all of it */
        uint8_t *block = (uint8_t *)calloc(1, group_shard_size);
        if(!block) return AARUF_ERROR_NOT_ENOUGH_MEMORY;

        if(aaruf_fseek(ctx->imageStream, (aaru_off_t)de->offset, SEEK_SET) == 0 &&
           fread(block, de->onDiskSize, 1, ctx->imageStream) == 1 &&
           (aaruf_crc64_data(block, de->onDiskSize) == de->shardCrc64 ||
            aaruf_crc64_data(block, group_shard_size) == de->shardCrc64))
        {
            *data = block;
            *size = de->onDiskSize;
            return AARUF_STATUS_OK;
        }

        free(block);
    }

    TRACE("Block at offset %" PRIu64 " is damaged, recovering it with erasure coding", block_offset);
    return ec_recover_raw_block(ctx, block_offset, data, size, stripes_ptr, stripe_count, lookup_ptr, group_K,
                                group_M, group_shard_size);
}

int32_t ec_read_index_block(aaruformat_context *ctx, uint64_t block_offset, uint8_t **data, uint32_t *size)
{
    return ec_read_verified_block(ctx, block_offset, data, size, ctx->ec_index_stripes, ctx->ec_index_stripe_count,
                                  ctx->ec_index_block_lookup, ctx->ec_index_K, ctx->ec_index_M,
                                  ctx->ec_index_shard_size);
}

int32_t ec_read_ddt_primary_block(aaruformat_context *ctx, uint64_t block_offset, uint8_t **data, uint32_t *size)
{
    return ec_read_verified_block(ctx, block_offset, data, size, ctx->ec_ddtp_stripes, ctx->ec_ddtp_stripe_count,
                                  ctx->ec_ddtp_block_lookup, ctx->ec_ddtp_K, ctx->ec_ddtp_M, ctx->ec_ddtp_shard_size);
}

int32_t ec_recover_meta_block(aaruformat_context *ctx, uint64_t block_offset,
                              uint8_t **recovered_data, uint32_t *recovered_size)
{
    if(!ctx->ec_meta_stripes || ctx->ec_meta_stripe_count == 0) return AARUF_ERROR_CANNOT_READ_BLOCK;
    return ec_recover_raw_block(ctx, block_offset, recovered_data, recovered_size,
                                ctx->ec_meta_stripes, ctx->ec_meta_stripe_count, ctx->ec_meta_block_lookup,
                                ctx->ec_meta_K, ctx->ec_meta_M, ctx->ec_meta_shard_size);
}

int32_t ec_recover_ddt_block(aaruformat_context *ctx, uint64_t block_offset,
                             uint8_t **recovered_data, uint32_t *recovered_size)
{
    if(!ctx->ec_ddt_stripes || ctx->ec_ddt_stripe_count == 0) return AARUF_ERROR_CANNOT_READ_BLOCK;
    return ec_recover_raw_block(ctx, block_offset, recovered_data, recovered_size,
                                ctx->ec_ddt_stripes, ctx->ec_ddt_stripe_count, ctx->ec_ddt_block_lookup,
                                ctx->ec_ddt_K, ctx->ec_ddt_M, ctx->ec_ddt_shard_size);
}

/** Frees the stripes and the block lookup of a group read from the erasure coding map. */
static void ec_free_read_group(void **stripes_field, uint32_t *count_field, void **lookup_field)
{
    if(*stripes_field)
    {
        EcReadStripe *stripes = (EcReadStripe *)*stripes_field;
        for(uint32_t i = 0; i < *count_field; i++)
        {
            free(stripes[i].data_entries);
            free(stripes[i].parity_offsets);
        }
        free(stripes);
        *stripes_field = NULL;
    }
    *count_field = 0;

    if(*lookup_field)
    {
        EcBlockLookupEntry *root = (EcBlockLookupEntry *)*lookup_field;
        EcBlockLookupEntry *entry, *tmp;
        HASH_ITER(hh, root, entry, tmp) { HASH_DEL(root, entry); free(entry); }
        *lookup_field = NULL;
    }
}

/**
 * @brief Free all erasure coding state from the context.
 *
 * Called from aaruf_close().
 *
 * @param ctx Context.
 */
void ec_free(aaruformat_context *ctx)
{
    /* The Reed-Solomon context is used by both the write and the read paths */
    if(ctx->ec_rs_ctx)
    {
        rs_free((rs_context *)ctx->ec_rs_ctx);
        ctx->ec_rs_ctx = NULL;
    }

    /* Free write-path state, only present when erasure coding was enabled for writing */
    if(ctx->ec_enabled)
    {
        if(ctx->ec_data_parity)
        {
            for(uint32_t i = 0; i < (uint32_t)ctx->ec_K * ctx->ec_M; i++)
                free(ctx->ec_data_parity[i]);
            free(ctx->ec_data_parity);
            ctx->ec_data_parity = NULL;
        }

        free(ctx->ec_data_block_offsets);  ctx->ec_data_block_offsets = NULL;
        free(ctx->ec_data_block_sizes);    ctx->ec_data_block_sizes = NULL;
        free(ctx->ec_data_shard_crcs);     ctx->ec_data_shard_crcs = NULL;
        free(ctx->ec_data_stripe_counts);  ctx->ec_data_stripe_counts = NULL;

        if(ctx->ec_data_stripes)
        {
            utarray_free(ctx->ec_data_stripes);
            ctx->ec_data_stripes = NULL;
        }

        ctx->ec_enabled = false;
    }

    /* Free read-path state */
    if(ctx->ec_read_stripes)
    {
        EcReadStripe *stripes = (EcReadStripe *)ctx->ec_read_stripes;
        for(uint32_t i = 0; i < ctx->ec_read_stripe_count; i++)
        {
            free(stripes[i].data_entries);
            free(stripes[i].parity_offsets);
        }
        free(stripes);
        ctx->ec_read_stripes = NULL;
    }
    ctx->ec_read_stripe_count = 0;

    /* Free block lookup hashmap */
    if(ctx->ec_block_lookup)
    {
        EcBlockLookupEntry *root = (EcBlockLookupEntry *)ctx->ec_block_lookup;
        EcBlockLookupEntry *entry, *tmp;
        HASH_ITER(hh, root, entry, tmp)
        {
            HASH_DEL(root, entry);
            free(entry);
        }
        ctx->ec_block_lookup = NULL;
    }

    /* Free metadata group read-path state */
    if(ctx->ec_meta_stripes)
    {
        EcReadStripe *stripes = (EcReadStripe *)ctx->ec_meta_stripes;
        for(uint32_t i = 0; i < ctx->ec_meta_stripe_count; i++)
        {
            free(stripes[i].data_entries);
            free(stripes[i].parity_offsets);
        }
        free(stripes);
        ctx->ec_meta_stripes = NULL;
    }
    ctx->ec_meta_stripe_count = 0;

    if(ctx->ec_meta_block_lookup)
    {
        EcBlockLookupEntry *root = (EcBlockLookupEntry *)ctx->ec_meta_block_lookup;
        EcBlockLookupEntry *entry, *tmp;
        HASH_ITER(hh, root, entry, tmp) { HASH_DEL(root, entry); free(entry); }
        ctx->ec_meta_block_lookup = NULL;
    }

    /* Free DDT-secondary group read-path state */
    if(ctx->ec_ddt_stripes)
    {
        EcReadStripe *stripes = (EcReadStripe *)ctx->ec_ddt_stripes;
        for(uint32_t i = 0; i < ctx->ec_ddt_stripe_count; i++)
        {
            free(stripes[i].data_entries);
            free(stripes[i].parity_offsets);
        }
        free(stripes);
        ctx->ec_ddt_stripes = NULL;
    }
    ctx->ec_ddt_stripe_count = 0;

    if(ctx->ec_ddt_block_lookup)
    {
        EcBlockLookupEntry *root = (EcBlockLookupEntry *)ctx->ec_ddt_block_lookup;
        EcBlockLookupEntry *entry, *tmp;
        HASH_ITER(hh, root, entry, tmp) { HASH_DEL(root, entry); free(entry); }
        ctx->ec_ddt_block_lookup = NULL;
    }

    ec_free_read_group(&ctx->ec_ddtp_stripes, &ctx->ec_ddtp_stripe_count, &ctx->ec_ddtp_block_lookup);
    ec_free_read_group(&ctx->ec_index_stripes, &ctx->ec_index_stripe_count, &ctx->ec_index_block_lookup);

    ctx->ec_recovery_available = false;
}

/* =========================================================================
 * ECMB loading (read path)
 * ========================================================================= */

void ec_load_ecmb(aaruformat_context *ctx)
{
    TRACE("Entering ec_load_ecmb(%p)", (void *)ctx);

    /* Read recovery footer from last sizeof(AaruRecoveryFooter) bytes of file */
    aaruf_fseek(ctx->imageStream, 0, SEEK_END);
    int64_t file_size = aaruf_ftell(ctx->imageStream);
    if(file_size < (int64_t)sizeof(AaruRecoveryFooter))
    {
        TRACE("File too small for recovery footer");
        return;
    }

    aaruf_fseek(ctx->imageStream, (aaru_off_t)(file_size - (int64_t)sizeof(AaruRecoveryFooter)), SEEK_SET);

    AaruRecoveryFooter footer;
    if(fread(&footer, sizeof(AaruRecoveryFooter), 1, ctx->imageStream) != 1)
    {
        TRACE("Cannot read recovery footer");
        return;
    }

    if(footer.footerMagic != AARU_RECOVERY_FOOTER_MAGIC)
    {
        TRACE("Recovery footer magic mismatch: 0x%016" PRIx64, footer.footerMagic);
        return;
    }

    /* Read ECMB header */
    aaruf_fseek(ctx->imageStream, (aaru_off_t)footer.ecmbOffset, SEEK_SET);

    ErasureCodingMapHeader ecmb;
    if(fread(&ecmb, sizeof(ErasureCodingMapHeader), 1, ctx->imageStream) != 1)
    {
        TRACE("Cannot read ECMB header");
        return;
    }

    if(ecmb.identifier != ErasureCodingMapBlock)
    {
        TRACE("ECMB identifier mismatch");
        return;
    }

    /* Read payload (uncompressed only for now) */
    if(ecmb.length == 0 || ecmb.length > 256 * 1024 * 1024) return;  /* sanity limit */

    uint8_t *payload = (uint8_t *)malloc((size_t)ecmb.length);
    if(!payload) return;

    if(ecmb.compression == kCompressionNone)
    {
        if(fread(payload, (size_t)ecmb.cmpLength, 1, ctx->imageStream) != 1)
        {
            free(payload);
            return;
        }
    }
    else
    {
        /* Compressed ECMB payload — read compressed, decompress */
        uint8_t *cmp = (uint8_t *)malloc((size_t)ecmb.cmpLength);
        if(!cmp) { free(payload); return; }
        if(fread(cmp, (size_t)ecmb.cmpLength, 1, ctx->imageStream) != 1) { free(cmp); free(payload); return; }

        if(ecmb.compression == kCompressionLzma)
        {
            size_t out_size = (size_t)ecmb.length;
            size_t lzma_src_size = (size_t)ecmb.cmpLength - LZMA_PROPERTIES_LENGTH;
            aaruf_lzma_decode_buffer(payload, &out_size, cmp + LZMA_PROPERTIES_LENGTH,
                                     &lzma_src_size, cmp, LZMA_PROPERTIES_LENGTH);
        }
        else if(ecmb.compression == kCompressionZstd)
        {
            aaruf_zstd_decode_buffer(payload, (size_t)ecmb.length, cmp, (size_t)ecmb.cmpLength);
        }
        free(cmp);
    }

    /* Verify CRC64 */
    uint64_t computed_crc = aaruf_crc64_data(payload, (uint32_t)ecmb.length);
    if(computed_crc != ecmb.crc64)
    {
        TRACE("ECMB payload CRC64 mismatch");
        free(payload);
        return;
    }

    ctx->ec_algorithm = ecmb.algorithm;

    /* Parse all stripe groups */
    uint8_t *p = payload;
    size_t   remaining = (size_t)ecmb.length;

    EcBlockLookupEntry *lookup_root = NULL;
    EcReadStripe *data_stripes = NULL;
    uint32_t      data_stripe_count = 0;

    for(uint8_t g = 0; g < ecmb.stripeGroupCount && remaining >= sizeof(StripeGroupDescriptor); g++)
    {
        StripeGroupDescriptor group;
        memcpy(&group, p, sizeof(StripeGroupDescriptor));
        p += sizeof(StripeGroupDescriptor);
        remaining -= sizeof(StripeGroupDescriptor);

        /* Parse stripes for this group */
        EcReadStripe *grp_stripes = NULL;
        if(group.stripeCount > 0)
        {
            grp_stripes = (EcReadStripe *)calloc(group.stripeCount, sizeof(EcReadStripe));
            if(!grp_stripes) break;
        }

        for(uint32_t s = 0; s < group.stripeCount; s++)
        {
            if(remaining < sizeof(uint16_t)) break;
            uint16_t ak;
            memcpy(&ak, p, sizeof(uint16_t)); p += sizeof(uint16_t); remaining -= sizeof(uint16_t);
            if(grp_stripes) grp_stripes[s].actual_k = ak;

            size_t data_bytes   = (size_t)ak * sizeof(StripeDataBlockEntry);
            size_t parity_bytes = (size_t)group.M * sizeof(StripeParityBlockEntry);
            if(remaining < data_bytes + parity_bytes) break;

            if(grp_stripes)
            {
                grp_stripes[s].data_entries = (StripeDataBlockEntry *)malloc(data_bytes);
                if(grp_stripes[s].data_entries)
                    memcpy(grp_stripes[s].data_entries, p, data_bytes);

                grp_stripes[s].parity_offsets = (uint64_t *)malloc((size_t)group.M * sizeof(uint64_t));
            }

            p += data_bytes; remaining -= data_bytes;

            for(uint16_t m = 0; m < group.M; m++)
            {
                StripeParityBlockEntry pe;
                memcpy(&pe, p, sizeof(StripeParityBlockEntry));
                p += sizeof(StripeParityBlockEntry); remaining -= sizeof(StripeParityBlockEntry);
                if(grp_stripes && grp_stripes[s].parity_offsets)
                    grp_stripes[s].parity_offsets[m] = pe.offset;
            }

            /* Build lookup hashmap for data group blocks */
            if(group.groupType == kECGroupData && grp_stripes && grp_stripes[s].data_entries)
            {
                for(uint16_t k = 0; k < ak; k++)
                {
                    EcBlockLookupEntry *le = (EcBlockLookupEntry *)calloc(1, sizeof(EcBlockLookupEntry));
                    if(!le) break;
                    le->block_offset = grp_stripes[s].data_entries[k].offset;
                    le->stripe_index = s;
                    le->position     = k;
                    HASH_ADD(hh, lookup_root, block_offset, sizeof(uint64_t), le);
                }
            }
        }

        /* Store parsed data based on group type */
        if(group.groupType == kECGroupData)
        {
            ctx->ec_K               = group.K;
            ctx->ec_M               = group.M;
            ctx->ec_data_shard_size = group.shardSize;
            data_stripes            = grp_stripes;
            data_stripe_count       = group.stripeCount;
        }
        else if(group.groupType == kECGroupDdtSecondary || group.groupType == kECGroupMetadata ||
                group.groupType == kECGroupDdtPrimary || group.groupType == kECGroupIndex)
        {
            /* Keep the group to recover its blocks: secondary DDT tables, metadata blocks (media tags, tracks,
             * checksums, etc.), DDT blocks named by the index, or the index itself */
            void    **stripes_field;
            void    **lookup_field;
            uint32_t *count_field, *shard_field;
            uint16_t *k_field, *m_field;

            if(group.groupType == kECGroupDdtSecondary)
            {
                stripes_field = &ctx->ec_ddt_stripes; lookup_field = &ctx->ec_ddt_block_lookup;
                count_field = &ctx->ec_ddt_stripe_count; shard_field = &ctx->ec_ddt_shard_size;
                k_field = &ctx->ec_ddt_K; m_field = &ctx->ec_ddt_M;
            }
            else if(group.groupType == kECGroupMetadata)
            {
                stripes_field = &ctx->ec_meta_stripes; lookup_field = &ctx->ec_meta_block_lookup;
                count_field = &ctx->ec_meta_stripe_count; shard_field = &ctx->ec_meta_shard_size;
                k_field = &ctx->ec_meta_K; m_field = &ctx->ec_meta_M;
            }
            else if(group.groupType == kECGroupDdtPrimary)
            {
                stripes_field = &ctx->ec_ddtp_stripes; lookup_field = &ctx->ec_ddtp_block_lookup;
                count_field = &ctx->ec_ddtp_stripe_count; shard_field = &ctx->ec_ddtp_shard_size;
                k_field = &ctx->ec_ddtp_K; m_field = &ctx->ec_ddtp_M;
            }
            else
            {
                stripes_field = &ctx->ec_index_stripes; lookup_field = &ctx->ec_index_block_lookup;
                count_field = &ctx->ec_index_stripe_count; shard_field = &ctx->ec_index_shard_size;
                k_field = &ctx->ec_index_K; m_field = &ctx->ec_index_M;
            }

            if(*stripes_field != NULL)
            {
                /* A group type must appear once: ignore a second one */
                if(grp_stripes)
                {
                    for(uint32_t s = 0; s < group.stripeCount; s++)
                    {
                        free(grp_stripes[s].data_entries);
                        free(grp_stripes[s].parity_offsets);
                    }
                    free(grp_stripes);
                }
                continue;
            }

            EcBlockLookupEntry *group_lookup_root = NULL;
            if(grp_stripes)
            {
                for(uint32_t s = 0; s < group.stripeCount; s++)
                {
                    if(!grp_stripes[s].data_entries) continue;
                    for(uint16_t k = 0; k < grp_stripes[s].actual_k; k++)
                    {
                        EcBlockLookupEntry *le = (EcBlockLookupEntry *)calloc(1, sizeof(EcBlockLookupEntry));
                        if(!le) break;
                        le->block_offset = grp_stripes[s].data_entries[k].offset;
                        le->stripe_index = s;
                        le->position     = k;
                        HASH_ADD(hh, group_lookup_root, block_offset, sizeof(uint64_t), le);
                    }
                }
            }

            *stripes_field = grp_stripes;
            *count_field   = group.stripeCount;
            *k_field       = group.K;
            *m_field       = group.M;
            *shard_field   = group.shardSize;
            *lookup_field  = group_lookup_root;
        }
        else
        {
            /* Unknown group type */
            if(grp_stripes)
            {
                for(uint32_t s = 0; s < group.stripeCount; s++)
                {
                    free(grp_stripes[s].data_entries);
                    free(grp_stripes[s].parity_offsets);
                }
                free(grp_stripes);
            }
        }
    }

    free(payload);

    ctx->ec_read_stripes       = data_stripes;
    ctx->ec_read_stripe_count  = data_stripe_count;
    ctx->ec_block_lookup       = lookup_root;
    ctx->ec_recovery_available = (data_stripes != NULL && data_stripe_count > 0) ||
                                 (ctx->ec_meta_stripes != NULL && ctx->ec_meta_stripe_count > 0) ||
                                 (ctx->ec_ddt_stripes != NULL && ctx->ec_ddt_stripe_count > 0) ||
                                 (ctx->ec_ddtp_stripes != NULL && ctx->ec_ddtp_stripe_count > 0) ||
                                 (ctx->ec_index_stripes != NULL && ctx->ec_index_stripe_count > 0);

    /* Create RS codec for decoding */
    if(ctx->ec_recovery_available && !ctx->ec_rs_ctx)
        ctx->ec_rs_ctx = rs_create(ctx->ec_K, ctx->ec_M);

    TRACE("ECMB loaded: %u groups, K=%u M=%u shard_size=%u data_stripes=%u",
          ecmb.stripeGroupCount, ctx->ec_K, ctx->ec_M, ctx->ec_data_shard_size, data_stripe_count);
}

/* =========================================================================
 * Data block recovery (read path)
 * ========================================================================= */

/**
 * @brief Recovers a damaged data block from its stripe and places it, with its header, in the block caches.
 *
 * The caller then reads the sector from the caches as it does for any other block.
 */
int32_t ec_recover_data_block(aaruformat_context *ctx, uint64_t block_offset)
{
    if(!ctx->ec_recovery_available || ctx->ec_recovery_in_progress) return AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK;

    ctx->ec_recovery_in_progress = true;

    /* Look up which stripe this block belongs to */
    EcBlockLookupEntry *le = NULL;
    HASH_FIND(hh, (EcBlockLookupEntry *)ctx->ec_block_lookup, &block_offset, sizeof(uint64_t), le);
    if(!le) { ctx->ec_recovery_in_progress = false; return AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK; }

    uint32_t si  = le->stripe_index;
    EcReadStripe *stripes = (EcReadStripe *)ctx->ec_read_stripes;
    EcReadStripe *stripe  = &stripes[si];
    uint16_t K = ctx->ec_K;
    uint16_t M = ctx->ec_M;
    uint32_t shard_size = ctx->ec_data_shard_size;

    /* Always use K+M shards for RS. For partial stripes (actual_k < K),
     * positions actual_k..K-1 are all-zero (calloc'd) and marked present.
     * This works because the encoding used the K-size generator matrix
     * and zero-contributions for unused positions. */
    uint16_t total_shards = K + M;

    /* Allocate shard pointers and present flags */
    uint8_t **shards  = (uint8_t **)calloc(total_shards, sizeof(uint8_t *));
    uint8_t  *present = (uint8_t *)calloc(total_shards, 1);
    if(!shards || !present) { free(shards); free(present); ctx->ec_recovery_in_progress = false; return AARUF_ERROR_NOT_ENOUGH_MEMORY; }

    for(uint16_t i = 0; i < total_shards; i++)
    {
        shards[i] = (uint8_t *)calloc(1, shard_size);
        if(!shards[i])
        {
            for(uint16_t j = 0; j < i; j++) free(shards[j]);
            free(shards); free(present);
            ctx->ec_recovery_in_progress = false;
            return AARUF_ERROR_NOT_ENOUGH_MEMORY;
        }
    }

    /* Read data shards from file and verify each one's CRC64 against ECMB */
    for(uint16_t k = 0; k < stripe->actual_k; k++)
    {
        StripeDataBlockEntry *de = &stripe->data_entries[k];
        uint32_t read_size = de->onDiskSize;
        if(read_size > shard_size) read_size = shard_size;

        aaruf_fseek(ctx->imageStream, (aaru_off_t)de->offset, SEEK_SET);
        if(fread(shards[k], read_size, 1, ctx->imageStream) != 1)
        {
            present[k] = 0;
            continue;
        }

        /* Verify CRC64 over actual on-disk size (not shard_size) */
        uint64_t crc = aaruf_crc64_data(shards[k], de->onDiskSize);
        present[k] = (crc == de->shardCrc64) ? 1 : 0;
    }

    /* Positions actual_k..K-1 are all-zero and present (unused stripe positions) */
    for(uint16_t k = stripe->actual_k; k < K; k++)
        present[k] = 1; /* All-zero shards, implicitly correct */

    /* Read parity shards */
    for(uint16_t m = 0; m < M; m++)
    {
        uint16_t shard_idx = K + m;
        uint64_t parity_offset = stripe->parity_offsets[m];

        aaruf_fseek(ctx->imageStream, (aaru_off_t)parity_offset, SEEK_SET);

        /* Read parity block header */
        BlockHeader parity_header;
        if(fread(&parity_header, sizeof(BlockHeader), 1, ctx->imageStream) != 1)
        {
            present[shard_idx] = 0;
            continue;
        }

        /* Read and decompress parity payload */
        if(parity_header.compression == kCompressionNone)
        {
            uint32_t to_read = parity_header.length;
            if(to_read > shard_size) to_read = shard_size;
            if(fread(shards[shard_idx], to_read, 1, ctx->imageStream) != 1)
            {
                present[shard_idx] = 0;
                continue;
            }
        }
        else if(parity_header.compression == kCompressionLzma)
        {
            uint32_t cmp_data_len = parity_header.cmpLength - LZMA_PROPERTIES_LENGTH;
            uint8_t lzma_props[LZMA_PROPERTIES_LENGTH];
            if(fread(lzma_props, LZMA_PROPERTIES_LENGTH, 1, ctx->imageStream) != 1 )
            {
                present[shard_idx] = 0;
                continue;
            }
            uint8_t *cmp = (uint8_t *)malloc(cmp_data_len);
            if(!cmp) { present[shard_idx] = 0; continue; }
            if(fread(cmp, cmp_data_len, 1, ctx->imageStream) != 1) { free(cmp); present[shard_idx] = 0; continue; }

            size_t out_size = shard_size;
            size_t lzma_src = (size_t)cmp_data_len;
            aaruf_lzma_decode_buffer(shards[shard_idx], &out_size, cmp, &lzma_src, lzma_props, LZMA_PROPERTIES_LENGTH);
            free(cmp);
        }
        else if(parity_header.compression == kCompressionZstd)
        {
            uint8_t *cmp = (uint8_t *)malloc(parity_header.cmpLength);
            if(!cmp) { present[shard_idx] = 0; continue; }
            if(fread(cmp, parity_header.cmpLength, 1, ctx->imageStream) != 1) { free(cmp); present[shard_idx] = 0; continue; }

            aaruf_zstd_decode_buffer(shards[shard_idx], shard_size, cmp, parity_header.cmpLength);
            free(cmp);
        }
        else
        {
            present[shard_idx] = 0;
            continue;
        }
        present[shard_idx] = 1;
    }

    /* Always use the original RS(K,M) codec — partial stripes have zero-padded unused positions */
    rs_context *rs = (rs_context *)ctx->ec_rs_ctx;
    if(!rs)
    {
        for(uint16_t i = 0; i < total_shards; i++) free(shards[i]);
        free(shards); free(present);
        ctx->ec_recovery_in_progress = false;
        return AARUF_ERROR_NOT_ENOUGH_MEMORY;
    }

    /* RS decode */
    int rc = rs_decode(rs, shards, present, shard_size);

    if(rc != 0)
    {
        for(uint16_t i = 0; i < total_shards; i++) free(shards[i]);
        free(shards); free(present);
        ctx->ec_recovery_in_progress = false;
        return AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK;
    }

    /* Find the shard corresponding to our corrupted block */
    uint16_t our_pos = le->position;
    uint8_t *recovered_shard = shards[our_pos];

    /* Parse the recovered BlockHeader */
    BlockHeader recovered_header;
    memcpy(&recovered_header, recovered_shard, sizeof(BlockHeader));

    /* Decompress the recovered payload */
    uint32_t hdr_size = sizeof(BlockHeader);
    uint8_t *recovered_payload = recovered_shard + hdr_size;
    uint32_t payload_len = recovered_header.cmpLength;

    uint8_t *block = NULL;

    if(recovered_header.compression == kCompressionNone)
    {
        block = (uint8_t *)malloc(recovered_header.length);
        if(block) memcpy(block, recovered_payload, recovered_header.length);
    }
    else if(recovered_header.compression == kCompressionLzma)
    {
        uint8_t *lzma_props = recovered_payload;
        uint8_t *lzma_data  = recovered_payload + LZMA_PROPERTIES_LENGTH;
        uint32_t lzma_data_len = payload_len - LZMA_PROPERTIES_LENGTH;

        block = (uint8_t *)malloc(recovered_header.length);
        if(block)
        {
            size_t out_size = recovered_header.length;
            size_t lzma_src2 = (size_t)lzma_data_len;
            aaruf_lzma_decode_buffer(block, &out_size, lzma_data, &lzma_src2, lzma_props, LZMA_PROPERTIES_LENGTH);
        }
    }
    else if(recovered_header.compression == kCompressionZstd)
    {
        block = (uint8_t *)malloc(recovered_header.length);
        if(block)
            aaruf_zstd_decode_buffer(block, recovered_header.length, recovered_payload, payload_len);
    }
    else if(recovered_header.compression == kCompressionFlac)
    {
        block = (uint8_t *)malloc(recovered_header.length);
        if(block)
            aaruf_flac_decode_redbook_buffer(block, recovered_header.length, recovered_payload, payload_len);
    }

    int32_t result = AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK;

    if(block)
    {
        /* Verify recovered uncompressed data CRC64 */
        uint64_t block_crc = aaruf_crc64_data(block, recovered_header.length);
        BlockHeader *cached_hdr = block_crc == recovered_header.crc64 ? (BlockHeader *)malloc(sizeof(BlockHeader)) : NULL;

        if(cached_hdr)
        {
            /* Cache the recovered block and its header: the caller reads the sector from them as from any other
             * block, and later reads of the same block do not trigger recovery again. */
            memcpy(cached_hdr, &recovered_header, sizeof(BlockHeader));
            add_to_cache_uint64(&ctx->block_cache, block_offset, block, recovered_header.length);
            add_to_cache_uint64(&ctx->block_header_cache, block_offset, cached_hdr, sizeof(BlockHeader));

            block  = NULL; /* Ownership transferred to cache — don't free */
            result = AARUF_STATUS_OK;
        }

        free(block); /* Only frees if not transferred to cache */
    }

    for(uint16_t i = 0; i < total_shards; i++) free(shards[i]);
    free(shards);
    free(present);

    ctx->ec_recovery_in_progress = false;
    return result;
}
