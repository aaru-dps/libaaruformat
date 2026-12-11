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

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "aaruformat.h"
#include "erasure_internal.h"
#include "internal.h"
#include "log.h"

/** Where a DDT block is read from: the image, or a copy of the block in memory. */
typedef struct
{
    FILE          *stream;    ///< Image stream, positioned at the block. Used when memory is NULL.
    const uint8_t *memory;    ///< On-disk bytes of the block, or NULL.
    size_t         length;    ///< Size of memory.
    size_t         position;  ///< Next byte of memory to read.
} DdtSource;

/** Reads from a DDT source as fread() does with elements of one byte: returns the number of bytes read. */
static size_t ddt_source_read(DdtSource *source, void *buffer, size_t count)
{
    if(source->memory == NULL) return fread(buffer, 1, count, source->stream);

    const size_t available = source->length - source->position;
    if(count > available) count = available;

    memcpy(buffer, source->memory + source->position, count);
    source->position += count;
    return count;
}

/** Reads and processes a DDT block from a source positioned at its header. See process_ddt_v2(). */
static int32_t process_ddt_v2_source(aaruformat_context *ctx, IndexEntry *entry, bool *found_user_data_ddt,
                                     DdtSource source)
{
    size_t     read_bytes = 0;
    DdtHeader2 ddt_header;
    uint8_t   *cmp_data = NULL;
    uint8_t    lzma_properties[LZMA_PROPERTIES_LENGTH];
    size_t     lzma_size     = 0;
    int        error_no      = 0;
    crc64_ctx *crc64_context = NULL;
    uint64_t   crc64         = 0;
    uint8_t   *buffer        = NULL;


    // Even if those two checks shall have been done before
    TRACE("Reading DDT block header at position %" PRIu64, entry->offset);
    read_bytes = ddt_source_read(&source, &ddt_header, sizeof(DdtHeader2));

    if(read_bytes != sizeof(DdtHeader2))
    {
        FATAL("Could not read block header at %" PRIu64 "", entry->offset);

        TRACE("Exiting process_ddt_v2() = AARUF_ERROR_CANNOT_READ_BLOCK");
        return AARUF_ERROR_CANNOT_READ_BLOCK;
    }

    ctx->image_info.ImageSize += ddt_header.cmpLength;

    if(entry->dataType == kDataTypeUserData)
    {
        // User area sectors is blocks stored in DDT minus the negative and overflow displacement blocks
        ctx->image_info.Sectors   = ddt_header.blocks - ddt_header.negative - ddt_header.overflow;
        // We need the header later for the shift calculations
        ctx->user_data_ddt_header = ddt_header;
        ctx->ddt_version          = 2;
        // Store the primary DDT table's file offset for secondary table references
        ctx->primary_ddt_offset   = entry->offset;

        // Check for DDT compression
        switch(ddt_header.compression)
        {
            case kCompressionLzma:
                if(ddt_header.cmpLength <= LZMA_PROPERTIES_LENGTH)
                {
                    FATAL("Compressed DDT payload too small (%" PRIu64 ") for LZMA properties.", ddt_header.cmpLength);
                    TRACE("Exiting process_ddt_v2() = AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK");
                    return AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK;
                }

                lzma_size = (size_t)(ddt_header.cmpLength - LZMA_PROPERTIES_LENGTH);

                cmp_data = (uint8_t *)malloc(lzma_size);
                if(cmp_data == NULL)
                {
                    TRACE("Cannot allocate memory for DDT, continuing...");
                    break;
                }

                buffer = malloc(ddt_header.length);
                if(buffer == NULL)
                {
                    TRACE("Cannot allocate memory for DDT, continuing...");
                    free(cmp_data);
                    break;
                }

                read_bytes = ddt_source_read(&source, lzma_properties, LZMA_PROPERTIES_LENGTH);
                if(read_bytes != LZMA_PROPERTIES_LENGTH)
                {
                    TRACE("Could not read LZMA properties, continuing...");
                    free(cmp_data);
                    free(buffer);
                    break;
                }

                read_bytes = ddt_source_read(&source, cmp_data, lzma_size);
                if(read_bytes != lzma_size)
                {
                    TRACE("Could not read compressed block, continuing...");
                    free(cmp_data);
                    free(buffer);
                    break;
                }

                read_bytes = ddt_header.length;
                TRACE("Decompressing block of size %zu bytes", ddt_header.length);
                error_no = aaruf_lzma_decode_buffer(buffer, &read_bytes, cmp_data, &lzma_size, lzma_properties,
                                                    LZMA_PROPERTIES_LENGTH);

                if(error_no != 0)
                {
                    FATAL("Got error %d from LZMA, stopping...", error_no);
                    free(cmp_data);
                    free(buffer);
                    TRACE("Exiting process_ddt_v2() = AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK");
                    return AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK;
                }

                if(read_bytes != ddt_header.length)
                {
                    FATAL("Error decompressing block, should be {0} bytes but got {1} bytes., stopping...");
                    free(cmp_data);
                    free(buffer);
                    TRACE("Exiting process_ddt_v2() = AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK");
                    return AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK;
                }

                free(cmp_data);

                crc64_context = aaruf_crc64_init();

                if(crc64_context == NULL)
                {
                    FATAL("Could not initialize CRC64.");
                    free(buffer);

                    TRACE("Exiting process_ddt_v2() = AARUF_ERROR_CANNOT_READ_BLOCK");
                    return AARUF_ERROR_CANNOT_READ_BLOCK;
                }

                aaruf_crc64_update(crc64_context, buffer, read_bytes);
                aaruf_crc64_final(crc64_context, &crc64);
                aaruf_crc64_free(crc64_context);

                if(crc64 != ddt_header.crc64)
                {
                    FATAL("Expected DDT CRC 0x%16lX but got 0x%16lX.", ddt_header.crc64, crc64);
                    free(buffer);
                    TRACE("Exiting process_ddt_v2() = AARUF_ERROR_INVALID_BLOCK_CRC");
                    return AARUF_ERROR_INVALID_BLOCK_CRC;
                }

                ctx->user_data_ddt2 = (uint64_t *)buffer;

                ctx->in_memory_ddt   = true;
                *found_user_data_ddt = true;

                break;
            case kCompressionZstd:
                if(ddt_header.cmpLength == 0)
                {
                    FATAL("Compressed DDT payload has zero length for zstd.");
                    TRACE("Exiting process_ddt_v2() = AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK");
                    return AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK;
                }

                cmp_data = (uint8_t *)malloc(ddt_header.cmpLength);
                if(cmp_data == NULL)
                {
                    TRACE("Cannot allocate memory for DDT, continuing...");
                    break;
                }

                buffer = malloc(ddt_header.length);
                if(buffer == NULL)
                {
                    TRACE("Cannot allocate memory for DDT, continuing...");
                    free(cmp_data);
                    break;
                }

                read_bytes = ddt_source_read(&source, cmp_data, ddt_header.cmpLength);
                if(read_bytes != ddt_header.cmpLength)
                {
                    TRACE("Could not read compressed block, continuing...");
                    free(cmp_data);
                    free(buffer);
                    break;
                }

                read_bytes =
                    aaruf_zstd_decode_buffer(buffer, ddt_header.length, cmp_data, ddt_header.cmpLength);

                if(read_bytes != ddt_header.length)
                {
                    FATAL("Error decompressing zstd DDT, expected %zu got %zu", ddt_header.length, read_bytes);
                    free(cmp_data);
                    free(buffer);
                    TRACE("Exiting process_ddt_v2() = AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK");
                    return AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK;
                }

                free(cmp_data);

                crc64_context = aaruf_crc64_init();

                if(crc64_context == NULL)
                {
                    FATAL("Could not initialize CRC64.");
                    free(buffer);
                    TRACE("Exiting process_ddt_v2() = AARUF_ERROR_CANNOT_READ_BLOCK");
                    return AARUF_ERROR_CANNOT_READ_BLOCK;
                }

                aaruf_crc64_update(crc64_context, buffer, read_bytes);
                aaruf_crc64_final(crc64_context, &crc64);
                aaruf_crc64_free(crc64_context);

                if(crc64 != ddt_header.crc64)
                {
                    FATAL("Expected DDT CRC 0x%16lX but got 0x%16lX.", ddt_header.crc64, crc64);
                    free(buffer);
                    TRACE("Exiting process_ddt_v2() = AARUF_ERROR_INVALID_BLOCK_CRC");
                    return AARUF_ERROR_INVALID_BLOCK_CRC;
                }

                ctx->user_data_ddt2 = (uint64_t *)buffer;

                ctx->in_memory_ddt   = true;
                *found_user_data_ddt = true;

                break;
            case kCompressionNone:
                buffer = malloc(ddt_header.length);

                if(buffer == NULL)
                {
                    TRACE("Cannot allocate memory for DDT, continuing...");
                    break;
                }

                TRACE("Reading DDT of length %zu bytes", ddt_header.length);
                read_bytes = ddt_source_read(&source, buffer, ddt_header.length);

                if(read_bytes != ddt_header.length)
                {
                    free(buffer);
                    FATAL("Could not read deduplication table, continuing...");
                    break;
                }

                crc64_context = aaruf_crc64_init();

                if(crc64_context == NULL)
                {
                    FATAL("Could not initialize CRC64.");
                    free(buffer);
                    TRACE("Exiting process_ddt_v2() = AARUF_ERROR_CANNOT_READ_BLOCK");
                    return AARUF_ERROR_CANNOT_READ_BLOCK;
                }

                aaruf_crc64_update(crc64_context, buffer, read_bytes);
                aaruf_crc64_final(crc64_context, &crc64);
                aaruf_crc64_free(crc64_context);

                if(crc64 != ddt_header.crc64)
                {
                    FATAL("Expected DDT CRC 0x%16lX but got 0x%16lX.", ddt_header.crc64, crc64);
                    free(buffer);
                    TRACE("Exiting process_ddt_v2() = AARUF_ERROR_INVALID_BLOCK_CRC");
                    return AARUF_ERROR_INVALID_BLOCK_CRC;
                }

                ctx->user_data_ddt2 = (uint64_t *)buffer;

                ctx->in_memory_ddt   = true;
                *found_user_data_ddt = true;

                break;
            default:
                TRACE("Found unknown compression type %d, continuing...", ddt_header.compression);
                *found_user_data_ddt = false;
                break;
        }
    }
    else if(entry->dataType == kDataTypeCdSectorPrefix || entry->dataType == kDataTypeCdSectorSuffix)
        switch(ddt_header.compression)
        {
            case kCompressionLzma:
                if(ddt_header.cmpLength <= LZMA_PROPERTIES_LENGTH)
                {
                    FATAL("Compressed DDT payload too small (%" PRIu64 ") for LZMA properties.", ddt_header.cmpLength);
                    TRACE("Exiting process_ddt_v2() = AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK");
                    return AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK;
                }

                lzma_size = (size_t)(ddt_header.cmpLength - LZMA_PROPERTIES_LENGTH);

                cmp_data = (uint8_t *)malloc(lzma_size);
                if(cmp_data == NULL)
                {
                    TRACE("Cannot allocate memory for DDT, continuing...");
                    break;
                }

                buffer = malloc(ddt_header.length);
                if(buffer == NULL)
                {
                    TRACE("Cannot allocate memory for DDT, continuing...");
                    free(cmp_data);
                    break;
                }

                read_bytes = ddt_source_read(&source, lzma_properties, LZMA_PROPERTIES_LENGTH);
                if(read_bytes != LZMA_PROPERTIES_LENGTH)
                {
                    TRACE("Could not read LZMA properties, continuing...");
                    free(cmp_data);
                    free(buffer);
                    break;
                }

                read_bytes = ddt_source_read(&source, cmp_data, lzma_size);
                if(read_bytes != lzma_size)
                {
                    TRACE("Could not read compressed block, continuing...");
                    free(cmp_data);
                    free(buffer);
                    break;
                }

                read_bytes = ddt_header.length;
                TRACE("Decompressing block of size %zu bytes", ddt_header.length);
                error_no = aaruf_lzma_decode_buffer(buffer, &read_bytes, cmp_data, &lzma_size, lzma_properties,
                                                    LZMA_PROPERTIES_LENGTH);

                if(error_no != 0)
                {
                    FATAL("Got error %d from LZMA, stopping...", error_no);
                    free(cmp_data);
                    free(buffer);
                    TRACE("Exiting process_ddt_v2() = AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK");
                    return AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK;
                }

                if(read_bytes != ddt_header.length)
                {
                    FATAL("Error decompressing block, should be {0} bytes but got {1} bytes., stopping...");
                    free(cmp_data);
                    free(buffer);
                    TRACE("Exiting process_ddt_v2() = AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK");
                    return AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK;
                }

                free(cmp_data);
                cmp_data = NULL;

                crc64_context = aaruf_crc64_init();

                if(crc64_context == NULL)
                {
                    FATAL("Could not initialize CRC64.");
                    free(buffer);
                    TRACE("Exiting process_ddt_v2() = AARUF_ERROR_CANNOT_READ_BLOCK");
                    return AARUF_ERROR_CANNOT_READ_BLOCK;
                }

                aaruf_crc64_update(crc64_context, buffer, read_bytes);
                aaruf_crc64_final(crc64_context, &crc64);
                aaruf_crc64_free(crc64_context);

                if(crc64 != ddt_header.crc64)
                {
                    FATAL("Expected DDT CRC 0x%16lX but got 0x%16lX.", ddt_header.crc64, crc64);
                    free(buffer);
                    TRACE("Exiting process_ddt_v2() = AARUF_ERROR_INVALID_BLOCK_CRC");
                    return AARUF_ERROR_INVALID_BLOCK_CRC;
                }

                if(entry->dataType == kDataTypeCdSectorPrefix)
                    ctx->sector_prefix_ddt2 = (uint64_t *)buffer;
                else if(entry->dataType == kDataTypeCdSectorSuffix)
                    ctx->sector_suffix_ddt2 = (uint64_t *)buffer;
                else
                    free(buffer);

                break;
            case kCompressionZstd:
                if(ddt_header.cmpLength == 0)
                {
                    FATAL("Compressed DDT payload has zero length for zstd.");
                    TRACE("Exiting process_ddt_v2() = AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK");
                    return AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK;
                }

                cmp_data = (uint8_t *)malloc(ddt_header.cmpLength);
                if(cmp_data == NULL)
                {
                    TRACE("Cannot allocate memory for DDT, continuing...");
                    break;
                }

                buffer = malloc(ddt_header.length);
                if(buffer == NULL)
                {
                    TRACE("Cannot allocate memory for DDT, continuing...");
                    free(cmp_data);
                    break;
                }

                read_bytes = ddt_source_read(&source, cmp_data, ddt_header.cmpLength);
                if(read_bytes != ddt_header.cmpLength)
                {
                    TRACE("Could not read compressed block, continuing...");
                    free(cmp_data);
                    free(buffer);
                    break;
                }

                read_bytes =
                    aaruf_zstd_decode_buffer(buffer, ddt_header.length, cmp_data, ddt_header.cmpLength);

                if(read_bytes != ddt_header.length)
                {
                    FATAL("Error decompressing zstd DDT, expected %zu got %zu", ddt_header.length, read_bytes);
                    free(cmp_data);
                    free(buffer);
                    TRACE("Exiting process_ddt_v2() = AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK");
                    return AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK;
                }

                free(cmp_data);
                cmp_data = NULL;

                crc64_context = aaruf_crc64_init();

                if(crc64_context == NULL)
                {
                    FATAL("Could not initialize CRC64.");
                    free(buffer);
                    TRACE("Exiting process_ddt_v2() = AARUF_ERROR_CANNOT_READ_BLOCK");
                    return AARUF_ERROR_CANNOT_READ_BLOCK;
                }

                aaruf_crc64_update(crc64_context, buffer, read_bytes);
                aaruf_crc64_final(crc64_context, &crc64);
                aaruf_crc64_free(crc64_context);

                if(crc64 != ddt_header.crc64)
                {
                    FATAL("Expected DDT CRC 0x%16lX but got 0x%16lX.", ddt_header.crc64, crc64);
                    free(buffer);
                    TRACE("Exiting process_ddt_v2() = AARUF_ERROR_INVALID_BLOCK_CRC");
                    return AARUF_ERROR_INVALID_BLOCK_CRC;
                }

                if(entry->dataType == kDataTypeCdSectorPrefix)
                    ctx->sector_prefix_ddt2 = (uint64_t *)buffer;
                else if(entry->dataType == kDataTypeCdSectorSuffix)
                    ctx->sector_suffix_ddt2 = (uint64_t *)buffer;
                else
                    free(buffer);

                break;

            case kCompressionNone:
                buffer = malloc(ddt_header.length);

                if(buffer == NULL)
                {
                    TRACE("Cannot allocate memory for deduplication table.");
                    break;
                }

                read_bytes = ddt_source_read(&source, buffer, ddt_header.length);

                if(read_bytes != ddt_header.length)
                {
                    free(buffer);
                    FATAL("Could not read deduplication table, continuing...");
                    break;
                }

                crc64_context = aaruf_crc64_init();

                if(crc64_context == NULL)
                {
                    FATAL("Could not initialize CRC64.");
                    free(buffer);
                    TRACE("Exiting process_ddt_v2() = AARUF_ERROR_CANNOT_READ_BLOCK");
                    return AARUF_ERROR_CANNOT_READ_BLOCK;
                }

                aaruf_crc64_update(crc64_context, buffer, read_bytes);
                aaruf_crc64_final(crc64_context, &crc64);
                aaruf_crc64_free(crc64_context);

                if(crc64 != ddt_header.crc64)
                {
                    FATAL("Expected DDT CRC 0x%16lX but got 0x%16lX.", ddt_header.crc64, crc64);
                    free(buffer);
                    TRACE("Exiting process_ddt_v2() = AARUF_ERROR_INVALID_BLOCK_CRC");
                    return AARUF_ERROR_INVALID_BLOCK_CRC;
                }

                if(entry->dataType == kDataTypeCdSectorPrefix)
                    ctx->sector_prefix_ddt2 = (uint64_t *)buffer;
                else if(entry->dataType == kDataTypeCdSectorSuffix)
                    ctx->sector_suffix_ddt2 = (uint64_t *)buffer;
                else
                    free(buffer);

                break;
            default:
                TRACE("Found unknown compression type %d, continuing...", ddt_header.compression);
                break;
        }

    TRACE("Exiting process_ddt_v2() = AARUF_STATUS_OK");
    return AARUF_STATUS_OK;
}

/**
 * @brief Processes a DDT v2 block from the image stream.
 *
 * Reads and decompresses (if needed) a DDT v2 block, verifies its CRC, and loads it into memory.
 * This function handles both user data DDT blocks and CD sector prefix/suffix corrected DDT blocks,
 * supporting both LZMA compression and uncompressed formats. It performs CRC64 validation and
 * stores the processed DDT data in the appropriate context fields based on size type (small/big).
 *
 * @param ctx Pointer to the aaruformat context.
 * @param entry Pointer to the index entry describing the DDT block.
 * @param found_user_data_ddt Pointer to a boolean that will be set to true if a user data DDT was found and loaded.
 *
 * @return Returns one of the following status codes:
 * @retval AARUF_STATUS_OK (0) Successfully processed the DDT block. This is returned when:
 *         - The DDT block is successfully read, decompressed (if needed), and loaded into memory
 *         - CRC64 validation passes for the DDT data
 *         - User data DDT blocks are processed and context is properly updated
 *         - CD sector prefix/suffix corrected DDT blocks are processed successfully
 *         - Memory allocation failures occur for non-critical operations (processing continues)
 *         - File reading errors occur for compressed data or LZMA properties (processing continues)
 *         - Unknown compression types are encountered (block is skipped)
 *
 * @retval AARUF_ERROR_NOT_AARUFORMAT (-1) The context or image stream is invalid (NULL pointers).
 *
 * @retval AARUF_ERROR_CANNOT_READ_BLOCK (-7) Failed to access the DDT block in the image stream. This occurs when:
 *         - aaruf_fseek() fails to position at the DDT block offset
 *         - The file position doesn't match the expected offset after seeking
 *         - Failed to read the DDT header from the image stream
 *         - The number of bytes read for the DDT header is insufficient
 *         - CRC64 context initialization fails (internal error)
 *
 * @retval AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK (-17) LZMA decompression failed. This can happen when:
 *         - The LZMA decoder returns a non-zero error code during decompression
 *         - The decompressed data size doesn't match the expected DDT block length
 *         - This error causes immediate function termination and memory cleanup
 *
 * @retval AARUF_ERROR_INVALID_BLOCK_CRC (-18) CRC64 validation failed. This occurs when:
 *         - Calculated CRC64 doesn't match the expected CRC64 in the DDT header
 *         - Data corruption is detected in the DDT block
 *         - This applies to both compressed and uncompressed DDT blocks
 *
 * @note Error Handling Strategy:
 *       - Critical errors (seek failures, header read failures, decompression failures, CRC failures) cause immediate
 * return
 *       - Non-critical errors (memory allocation failures, unknown compression types) allow processing to continue
 *       - The found_user_data_ddt flag is updated to reflect the success of user data DDT loading
 *
 * @note DDT v2 Features:
 *       - Handles multi-level DDT hierarchies with tableShift parameter
 *       - Updates context with sector counts, DDT version, and primary DDT offset
 *       - Stores DDT data in size-appropriate context fields (userDataDdtMini/Big, sectorPrefixDdt, etc.)
 *
 * @note Memory Management:
 *       - Allocated DDT data is stored in the context and becomes part of the context lifecycle
 *       - Memory is automatically cleaned up on decompression or CRC validation errors
 *       - Buffer memory is reused for the final DDT data storage (no double allocation)
 *
 * @note CRC Validation:
 *       - All DDT blocks undergo CRC64 validation regardless of compression type
 *       - CRC is calculated on the final decompressed data
 *       - Uses standard CRC64 calculation (no version-specific endianness conversion like v1)
 *
 * @warning The function modifies context state including sector count, DDT version, and primary DDT offset.
 *          Ensure proper context cleanup when the function completes.
 *
 * @warning Memory allocated for DDT data becomes part of the context and should not be freed separately.
 *          The context cleanup functions will handle DDT memory deallocation.
 */
int32_t process_ddt_v2(aaruformat_context *ctx, IndexEntry *entry, bool *found_user_data_ddt)
{
    TRACE("Entering process_ddt_v2(%p, %p, %d)", ctx, entry, *found_user_data_ddt);

    int pos = 0;

    // Check if the context and image stream are valid
    if(ctx == NULL || ctx->imageStream == NULL)
    {
        FATAL("Invalid context or image stream.");

        TRACE("Exiting process_ddt_v2() = AARUF_ERROR_NOT_AARUFORMAT");
        return AARUF_ERROR_NOT_AARUFORMAT;
    }

    // A table protected by erasure coding is read whole, checked against the CRC in the erasure coding map and
    // rebuilt from its parity if it is damaged: the table is then read from memory, not from the file
    uint8_t  *protected_block = NULL;
    uint32_t  protected_size  = 0;
    DdtSource source          = {ctx->imageStream, NULL, 0, 0};

    if(ctx->ec_recovery_available &&
       ec_read_ddt_primary_block(ctx, entry->offset, &protected_block, &protected_size) == AARUF_STATUS_OK)
    {
        source.memory = protected_block;
        source.length = protected_size;

        const int32_t res = process_ddt_v2_source(ctx, entry, found_user_data_ddt, source);
        free(protected_block);

        TRACE("Exiting process_ddt_v2() = %d", res);
        return res;
    }

    // Seek to block
    pos = aaruf_fseek(ctx->imageStream, (aaru_off_t)entry->offset, SEEK_SET);
    if(pos < 0 || aaruf_ftell(ctx->imageStream) != (aaru_off_t)entry->offset)
    {
        FATAL("Could not seek to %" PRIu64 " as indicated by index entry...", entry->offset);

        TRACE("Exiting process_ddt_v2() = AARUF_ERROR_CANNOT_READ_BLOCK");
        return AARUF_ERROR_CANNOT_READ_BLOCK;
    }

    const int32_t res = process_ddt_v2_source(ctx, entry, found_user_data_ddt, source);

    TRACE("Exiting process_ddt_v2() = %d", res);
    return res;
}

/**
 * @brief Decodes a DDT v2 entry for a given sector address.
 *
 * Determines the offset and block offset for a sector using the DDT v2 table(s). This function acts
 * as a dispatcher that automatically selects between single-level and multi-level DDT decoding based
 * on the tableShift parameter in the DDT header. It provides a unified interface for DDT v2 entry
 * decoding regardless of the underlying table structure complexity.
 *
 * @param ctx Pointer to the aaruformat context containing the loaded DDT structures.
 * @param sector_address Logical sector address to decode (will be adjusted for negative sectors).
 * @param negative Indicates if the sector address is negative.
 * @param offset Pointer to store the resulting sector offset within the block.
 * @param block_offset Pointer to store the resulting block offset in the image.
 * @param sector_status Pointer to store the sector status (dumped, not dumped, etc.).
 *
 * @return Returns one of the following status codes:
 * @retval AARUF_STATUS_OK (0) Successfully decoded the DDT entry. This is always returned when:
 *         - The context and image stream are valid
 *         - The appropriate decoding function (single-level or multi-level) completes successfully
 *         - All output parameters are properly populated with decoded values
 *
 * @retval AARUF_ERROR_NOT_AARUFORMAT (-1) The context or image stream is invalid (NULL pointers).
 *         This is the only error condition that can occur at this dispatcher level.
 *
 * @retval Other error codes may be returned by the underlying decoding functions:
 *         - From decode_ddt_single_level_v2(): AARUF_ERROR_CANNOT_READ_BLOCK (-7)
 *         - From decode_ddt_multi_level_v2(): AARUF_ERROR_CANNOT_READ_BLOCK (-7),
 *           AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK (-17), AARUF_ERROR_INVALID_BLOCK_CRC (-18)
 *
 * @note Function Selection:
 *       - If tableShift > 0: Uses multi-level DDT decoding (decode_ddt_multi_level_v2)
 *       - If tableShift = 0: Uses single-level DDT decoding (decode_ddt_single_level_v2)
 *       - The tableShift parameter is read from ctx->userDataDdtHeader.tableShift
 *
 * @note This function performs minimal validation and primarily acts as a dispatcher.
 *       Most error conditions and complex logic are handled by the underlying functions.
 *
 * @warning The function assumes the DDT has been properly loaded by process_ddt_v2().
 *          Calling this function with an uninitialized or corrupted DDT will result in
 *          undefined behavior from the underlying decoding functions.
 *
 * @warning All output parameters must be valid pointers. No bounds checking is performed
 *          on the sector_address parameter at this level.
 */
int32_t decode_ddt_entry_v2(aaruformat_context *ctx, const uint64_t sector_address, bool negative, uint64_t *offset,
                            uint64_t *block_offset, uint8_t *sector_status)
{
    TRACE("Entering decode_ddt_entry_v2(%p, %" PRIu64 ", %d, %llu, %llu, %d)", ctx, sector_address, negative, *offset,
          *block_offset, *sector_status);
    // Check if the context and image stream are valid
    if(ctx == NULL || ctx->imageStream == NULL)
    {
        FATAL("Invalid context or image stream.");

        TRACE("Exiting decode_ddt_entry_v2() = AARUF_ERROR_NOT_AARUFORMAT");
        return AARUF_ERROR_NOT_AARUFORMAT;
    }

    // Tapes being written have no DDT table until they are closed
    if(ctx->is_tape) return decode_ddt_tape(ctx, sector_address, offset, block_offset, sector_status);

    if(ctx->user_data_ddt_header.tableShift > 0)
    {
        int32_t result = decode_ddt_multi_level_v2(ctx, sector_address, negative, offset, block_offset, sector_status);

        /* If secondary DDT load failed, attempt EC recovery */
        if(result != AARUF_STATUS_OK && ctx->ec_recovery_available && !ctx->ec_recovery_in_progress)
        {
            /* Compute which secondary DDT failed */
            uint64_t sa = negative ? ctx->user_data_ddt_header.negative - sector_address
                                   : sector_address + ctx->user_data_ddt_header.negative;
            int items = 1 << ctx->user_data_ddt_header.tableShift;
            uint64_t pos = sa / items;
            uint64_t ddt_off = ctx->user_data_ddt2[pos];
            ddt_off *= 1 << ctx->user_data_ddt_header.blockAlignmentShift;

            TRACE("Attempting EC recovery for DDT secondary at offset %" PRIu64, ddt_off);
            uint8_t *recovered = NULL;
            uint32_t rec_size = 0;
            if(ec_recover_ddt_block(ctx, ddt_off, &recovered, &rec_size) == AARUF_STATUS_OK && recovered)
            {
                /* Parse DdtHeader2 from recovered bytes, decompress, load into cache */
                if(rec_size >= sizeof(DdtHeader2))
                {
                    DdtHeader2 rec_hdr;
                    memcpy(&rec_hdr, recovered, sizeof(DdtHeader2));

                    uint8_t *payload = recovered + sizeof(DdtHeader2);
                    uint32_t payload_size = rec_size - sizeof(DdtHeader2);
                    uint8_t *ddt_data = NULL;

                    if(rec_hdr.compression == kCompressionNone && payload_size >= rec_hdr.length)
                    {
                        ddt_data = (uint8_t *)malloc((size_t)rec_hdr.length);
                        if(ddt_data) memcpy(ddt_data, payload, (size_t)rec_hdr.length);
                    }
                    else if(rec_hdr.compression == kCompressionLzma && payload_size > LZMA_PROPERTIES_LENGTH)
                    {
                        ddt_data = (uint8_t *)malloc((size_t)rec_hdr.length);
                        if(ddt_data)
                        {
                            size_t out_sz = (size_t)rec_hdr.length;
                            size_t src_sz = payload_size - LZMA_PROPERTIES_LENGTH;
                            aaruf_lzma_decode_buffer(ddt_data, &out_sz, payload + LZMA_PROPERTIES_LENGTH,
                                                     &src_sz, payload, LZMA_PROPERTIES_LENGTH);
                        }
                    }
                    else if(rec_hdr.compression == kCompressionZstd && payload_size > 0)
                    {
                        ddt_data = (uint8_t *)malloc((size_t)rec_hdr.length);
                        if(ddt_data)
                            aaruf_zstd_decode_buffer(ddt_data, (size_t)rec_hdr.length, payload, payload_size);
                    }

                    if(ddt_data)
                    {
                        TRACE("EC recovery succeeded for DDT secondary, loading into cache");
                        free(ctx->cached_secondary_ddt2);
                        ctx->cached_secondary_ddt2 = (uint64_t *)ddt_data;
                        ctx->cached_ddt_offset     = ddt_off;
                        ctx->cached_ddt_position   = pos;
                        /* Retry the decode */
                        result = decode_ddt_multi_level_v2(ctx, sector_address, negative,
                                                          offset, block_offset, sector_status);
                    }
                }
                free(recovered);
            }
        }

        return result;
    }

    return decode_ddt_single_level_v2(ctx, sector_address, negative, offset, block_offset, sector_status);
}

/**
 * @brief Decodes a single-level DDT v2 entry for a given sector address.
 *
 * Used when the DDT table does not use multi-level indirection (tableShift = 0). This function
 * performs direct lookup in the primary DDT table to extract sector offset, block offset, and
 * sector status information. It performs bit manipulation to decode the packed DDT entry values.
 *
 * @param ctx Pointer to the aaruformat context containing the loaded DDT table.
 * @param sector_address Logical sector address to decode (adjusted for negative sectors).
 * @param negative Indicates if the sector address is negative.
 * @param offset Pointer to store the resulting sector offset within the block.
 * @param block_offset Pointer to store the resulting block offset in the image.
 * @param sector_status Pointer to store the sector status (dumped, not dumped, etc.).
 *
 * @return Returns one of the following status codes:
 * @retval AARUF_STATUS_OK (0) Successfully decoded the DDT entry. This is always returned when:
 *         - The context and image stream are valid
 *         - The tableShift validation passes (must be 0)
 *         - The DDT size type is recognized (SmallDdtSizeType or BigDdtSizeType)
 *         - The DDT entry is successfully extracted and decoded
 *         - All output parameters are properly populated with decoded values
 *         - Zero DDT entries are handled (indicates sector not dumped)
 *
 * @retval AARUF_ERROR_NOT_AARUFORMAT (-1) The context or image stream is invalid (NULL pointers).
 *
 * @retval AARUF_ERROR_CANNOT_READ_BLOCK (-7) Configuration or validation errors. This occurs when:
 *         - The tableShift is not zero (should use multi-level decoding instead)
 *         - The DDT size type is unknown/unsupported (not SmallDdtSizeType or BigDdtSizeType)
 *         - Internal consistency checks fail
 *
 * @note DDT Entry Decoding
 *       - Bits 63-61: Sector status (4 bits)
 *       - Bits 60-0: Combined offset and block index (60 bits)
 *       - Offset mask: Derived from dataShift parameter
 *       - Block offset: Calculated using blockAlignmentShift parameter
 *
 * @note Negative Sector Handling:
 *       - Sector address is automatically adjusted by adding ctx->userDataDdtHeader.negative
 *       - This allows proper indexing into the DDT table for negative sector addresses
 *
 * @note Zero Entry Handling:
 *       - A zero DDT entry indicates the sector was not dumped
 *       - Sets sector_status to SectorStatusNotDumped and zeros offset/block_offset
 *       - This is a normal condition and not an error
 *
 * @warning The function assumes the DDT table has been properly loaded and is accessible
 *          via ctx->userDataDdtMini or ctx->userDataDdtBig depending on size type.
 *
 * @warning No bounds checking is performed on sector_address. Accessing beyond the DDT
 *          table boundaries will result in undefined behavior.
 *
 * @warning This function should only be called when tableShift is 0. Calling it with
 *          tableShift > 0 will result in AARUF_ERROR_CANNOT_READ_BLOCK.
 */
int32_t decode_ddt_single_level_v2(aaruformat_context *ctx, uint64_t sector_address, bool negative, uint64_t *offset,
                                   uint64_t *block_offset, uint8_t *sector_status)
{
    TRACE("Entering decode_ddt_single_level_v2(%p, %" PRIu64 ", %d, %llu, %llu, %d)", ctx, sector_address, negative,
          *offset, *block_offset, *sector_status);

    uint64_t ddt_entry = 0;

    // Check if the context and image stream are valid
    if(ctx == NULL || ctx->imageStream == NULL)
    {
        FATAL("Invalid context or image stream.");

        TRACE("Exiting decode_ddt_single_level_v2() = AARUF_ERROR_NOT_AARUFORMAT");
        return AARUF_ERROR_NOT_AARUFORMAT;
    }

    // Should not really be here
    if(ctx->user_data_ddt_header.tableShift != 0)
    {
        FATAL("DDT table shift is not zero, but we are in single-level DDT decoding.");
        TRACE("Exiting decode_ddt_single_level_v2() = AARUF_ERROR_CANNOT_READ_BLOCK");
        return AARUF_ERROR_CANNOT_READ_BLOCK;
    }

    // Calculate positive or negative sector
    if(negative)
        sector_address = ctx->user_data_ddt_header.negative - sector_address;
    else
        sector_address += ctx->user_data_ddt_header.negative;

    ddt_entry = ctx->user_data_ddt2[sector_address];

    if(ddt_entry == 0)
    {
        *sector_status = SectorStatusNotDumped;
        *offset        = 0;
        *block_offset  = 0;
        TRACE("Exiting decode_ddt_single_level_v2(%p, %" PRIu64 ", %llu, %llu, %d) = AARUF_STATUS_OK", ctx,
              sector_address, *offset, *block_offset, *sector_status);
        return AARUF_STATUS_OK;
    }

    *sector_status = ddt_entry >> 60;
    ddt_entry &= 0xFFFFFFFFFFFFFFF;

    const uint64_t offset_mask = (uint64_t)((1 << ctx->user_data_ddt_header.dataShift) - 1);
    *offset                    = ddt_entry & offset_mask;
    *block_offset =
        (ddt_entry >> ctx->user_data_ddt_header.dataShift) * (1 << ctx->user_data_ddt_header.blockAlignmentShift);

    TRACE("Exiting decode_ddt_single_level_v2(%p, %" PRIu64 ", %d, %llu, %llu, %d) = AARUF_STATUS_OK", ctx,
          sector_address, negative, *offset, *block_offset, *sector_status);
    return AARUF_STATUS_OK;
}

/**
 * @brief Decodes a multi-level DDT v2 entry for a given sector address.
 *
 * Used when the DDT table uses multi-level indirection (tableShift > 0). This function handles
 * the complex process of navigating a hierarchical DDT structure where the primary table points
 * to secondary tables that contain the actual sector mappings. It includes caching mechanisms
 * for secondary tables, supports both compressed and uncompressed secondary tables, and performs
 * comprehensive validation including CRC verification.
 *
 * @param ctx Pointer to the aaruformat context containing the loaded primary DDT table.
 * @param sector_address Logical sector address to decode (adjusted for negative sectors).
 * @param negative Indicates if the sector address is negative.
 * @param offset Pointer to store the resulting sector offset within the block.
 * @param block_offset Pointer to store the resulting block offset in the image.
 * @param sector_status Pointer to store the sector status (dumped, not dumped, etc.).
 *
 * @return Returns one of the following status codes:
 * @retval AARUF_STATUS_OK (0) Successfully decoded the DDT entry. This is returned when:
 *         - The context and image stream are valid
 *         - The tableShift validation passes (must be > 0)
 *         - The DDT size type is recognized (SmallDdtSizeType or BigDdtSizeType)
 *         - Secondary DDT table is successfully loaded (from cache or file)
 *         - Secondary DDT decompression succeeds (if needed)
 *         - Secondary DDT CRC validation passes
 *         - The DDT entry is successfully extracted and decoded
 *         - All output parameters are properly populated with decoded values
 *         - Zero DDT entries are handled (indicates sector not dumped)
 *
 * @retval AARUF_ERROR_NOT_AARUFORMAT (-1) The context or image stream is invalid (NULL pointers).
 *
 * @retval AARUF_ERROR_CANNOT_READ_BLOCK (-7) Configuration, validation, or file access errors. This occurs when:
 *         - The tableShift is zero (should use single-level decoding instead)
 *         - The DDT size type is unknown/unsupported (not SmallDdtSizeType or BigDdtSizeType)
 *         - Cannot read the secondary DDT header from the image stream
 *         - Secondary DDT header validation fails (wrong identifier or type)
 *         - Cannot read uncompressed secondary DDT data from the image stream
 *         - CRC64 context initialization fails (internal error)
 *         - Memory allocation fails for secondary DDT data (critical failure)
 *         - Unknown compression type encountered in secondary DDT
 *
 * @retval AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK (-17) LZMA decompression failed for secondary DDT. This occurs when:
 *         - Memory allocation fails for compressed data or decompression buffer
 *         - Cannot read LZMA properties from the image stream
 *         - Cannot read compressed secondary DDT data from the image stream
 *         - The LZMA decoder returns a non-zero error code during decompression
 *         - The decompressed data size doesn't match the expected secondary DDT length
 *
 * @retval AARUF_ERROR_INVALID_BLOCK_CRC (-18) CRC64 validation failed for secondary DDT. This occurs when:
 *         - Calculated CRC64 doesn't match the expected CRC64 in the secondary DDT header
 *         - Data corruption is detected in the secondary DDT data
 *         - This applies to both compressed and uncompressed secondary DDT blocks
 *
 * @note Multi-level DDT Navigation:
 *       - Uses tableShift to calculate items per DDT entry (2^tableShift)
 *       - Calculates DDT position by dividing sector address by items per entry
 *       - Retrieves secondary DDT offset from primary table at calculated position
 *       - Converts block offset to file offset using blockAlignmentShift
 *
 * @note Secondary DDT Caching:
 *       - Maintains a single cached secondary DDT in memory (ctx->cachedSecondaryDdtSmall/Big)
 *       - Compares requested offset with cached offset (ctx->cachedDdtOffset)
 *       - Only loads from disk if the requested secondary DDT is not currently cached
 *       - Caching improves performance for sequential sector access patterns
 *
 * @note Secondary DDT Processing:
 *       - Supports both LZMA compression and uncompressed formats
 *       - Performs full CRC64 validation of secondary DDT data
 *       - Same bit manipulation as single-level DDT for final entry decoding
 *
 * @note Error Handling Strategy:
 *       - Memory allocation failures for secondary DDT loading are treated as critical errors
 *       - File I/O errors and validation failures cause immediate function termination
 *       - Unknown compression types are treated as errors (unlike the processing functions)
 *       - All allocated memory is cleaned up on error conditions
 *
 * @warning This function should only be called when tableShift > 0. Calling it with
 *          tableShift = 0 will result in AARUF_ERROR_CANNOT_READ_BLOCK.
 *
 * @warning The function assumes the primary DDT table has been properly loaded and is accessible
 *          via ctx->userDataDdtMini or ctx->userDataDdtBig depending on size type.
 *
 * @warning Secondary DDT caching means that memory usage can increase during operation.
 *          The cached secondary DDT is replaced when a different secondary table is needed.
 *
 * @warning No bounds checking is performed on sector_address or calculated DDT positions.
 *          Accessing beyond table boundaries will result in undefined behavior.
 */
int32_t decode_ddt_multi_level_v2(aaruformat_context *ctx, uint64_t sector_address, bool negative, uint64_t *offset,
                                  uint64_t *block_offset, uint8_t *sector_status)
{
    TRACE("Entering decode_ddt_multi_level_v2(%p, %" PRIu64 ", %d, %llu, %llu, %d)", ctx, sector_address, negative,
          *offset, *block_offset, *sector_status);

    uint64_t   ddt_entry = 0;
    uint8_t    lzma_properties[LZMA_PROPERTIES_LENGTH];
    size_t     lzma_size            = 0;
    uint8_t   *cmp_data             = NULL;
    uint8_t   *buffer               = NULL;
    crc64_ctx *crc64_context        = NULL;
    uint64_t   crc64                = 0;
    int        items_per_ddt_entry  = 0;
    uint64_t   ddt_position         = 0;
    uint64_t   secondary_ddt_offset = 0;

    // Check if the context and image stream are valid
    if(ctx == NULL || ctx->imageStream == NULL)
    {
        FATAL("Invalid context or image stream.");

        TRACE("Exiting decode_ddt_multi_level_v2() = AARUF_ERROR_NOT_AARUFORMAT");
        return AARUF_ERROR_NOT_AARUFORMAT;
    }

    // Should not really be here
    if(ctx->user_data_ddt_header.tableShift == 0)
    {
        FATAL("DDT table shift is zero, but we are in multi-level DDT decoding.");
        TRACE("Exiting decode_ddt_multi_level_v2() = AARUF_ERROR_CANNOT_READ_BLOCK");
        return AARUF_ERROR_CANNOT_READ_BLOCK;
    }

    // Calculate positive or negative sector
    if(negative)
        sector_address = ctx->user_data_ddt_header.negative - sector_address;
    else
        sector_address += ctx->user_data_ddt_header.negative;

    items_per_ddt_entry  = 1 << ctx->user_data_ddt_header.tableShift;
    ddt_position         = sector_address / items_per_ddt_entry;
    secondary_ddt_offset = ctx->user_data_ddt2[ddt_position];

    // Position in file of the child DDT table
    secondary_ddt_offset *= 1 << ctx->user_data_ddt_header.blockAlignmentShift;

    // While writing, the tables in memory may hold entries not yet written: read through them
    if(ctx->is_writing)
    {
        SecondaryDdtEntry *secondary = NULL;

        // A table not in memory yet is loaded once, so later reads and writes to it do not decode it again
        int32_t res = get_write_secondary_ddt_v2(ctx, ddt_position, false, &secondary);

        if(res != AARUF_STATUS_OK)
        {
            TRACE("Exiting decode_ddt_multi_level_v2() = %d", res);
            return res;
        }

        if(secondary != NULL) ddt_entry = secondary->table[sector_address % items_per_ddt_entry];

        if(ddt_entry == 0)
        {
            *sector_status = SectorStatusNotDumped;
            *offset        = 0;
            *block_offset  = 0;
            return AARUF_STATUS_OK;
        }

        *sector_status = ddt_entry >> 60;
        ddt_entry &= 0x0FFFFFFFFFFFFFFF;
        *offset       = ddt_entry & (1ULL << ctx->user_data_ddt_header.dataShift) - 1;
        *block_offset = (ddt_entry >> ctx->user_data_ddt_header.dataShift)
                        << ctx->user_data_ddt_header.blockAlignmentShift;
        return AARUF_STATUS_OK;
    }

    // A part of the image never written has no secondary table
    if(secondary_ddt_offset == 0)
    {
        *sector_status = SectorStatusNotDumped;
        *offset        = 0;
        *block_offset  = 0;
        TRACE("Exiting decode_ddt_multi_level_v2() = AARUF_STATUS_OK (no secondary table)");
        return AARUF_STATUS_OK;
    }

    // Is the one we have cached the same as the one we need to read?
    if(ctx->cached_ddt_offset != secondary_ddt_offset)
    {
        int32_t error_no = 0;
        aaruf_fseek(ctx->imageStream, (aaru_off_t)secondary_ddt_offset, SEEK_SET);
        DdtHeader2 ddt_header;
        size_t     read_bytes = fread(&ddt_header, 1, sizeof(DdtHeader2), ctx->imageStream);

        if(read_bytes != sizeof(DdtHeader2))
        {
            FATAL("Could not read block header at %" PRIu64 "", secondary_ddt_offset);
            TRACE("Exiting decode_ddt_multi_level_v2() = AARUF_ERROR_CANNOT_READ_BLOCK");
            return AARUF_ERROR_CANNOT_READ_BLOCK;
        }

        if((ddt_header.identifier != DeDuplicationTableSecondary &&
            ddt_header.identifier != DeDuplicationTableSAlpha) ||
           ddt_header.type != kDataTypeUserData)
        {
            FATAL("Invalid block header at %" PRIu64 "", secondary_ddt_offset);
            TRACE("Exiting decode_ddt_multi_level_v2() = AARUF_ERROR_CANNOT_READ_BLOCK");
            return AARUF_ERROR_CANNOT_READ_BLOCK;
        }

        // Check for DDT compression
        switch(ddt_header.compression)
        {
            case kCompressionLzma:
                if(ddt_header.cmpLength <= LZMA_PROPERTIES_LENGTH)
                {
                    FATAL("Compressed DDT payload too small (%" PRIu64 ") for LZMA properties.", ddt_header.cmpLength);
                    TRACE("Exiting decode_ddt_multi_level_v2() = AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK");
                    return AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK;
                }

                lzma_size = (size_t)(ddt_header.cmpLength - LZMA_PROPERTIES_LENGTH);

                cmp_data = (uint8_t *)malloc(lzma_size);
                if(cmp_data == NULL)
                {
                    FATAL("Cannot allocate memory for DDT, stopping...");
                    TRACE("Exiting decode_ddt_multi_level_v2() = AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK");
                    return AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK;
                }

                buffer = malloc(ddt_header.length);
                if(buffer == NULL)
                {
                    FATAL("Cannot allocate memory for DDT, stopping...");
                    free(cmp_data);
                    return AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK;
                }

                read_bytes = fread(lzma_properties, 1, LZMA_PROPERTIES_LENGTH, ctx->imageStream);
                if(read_bytes != LZMA_PROPERTIES_LENGTH)
                {
                    FATAL("Could not read LZMA properties, stopping...");
                    free(cmp_data);
                    free(buffer);
                    TRACE("Exiting decode_ddt_multi_level_v2() = AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK");
                    return AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK;
                }

                read_bytes = fread(cmp_data, 1, lzma_size, ctx->imageStream);
                if(read_bytes != lzma_size)
                {
                    FATAL("Could not read compressed block, stopping...");
                    free(cmp_data);
                    free(buffer);
                    TRACE("Exiting decode_ddt_multi_level_v2() = AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK");
                    return AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK;
                }

                TRACE("Decompressing block of size %zu bytes", ddt_header.length);
                read_bytes = ddt_header.length;
                error_no   = aaruf_lzma_decode_buffer(buffer, &read_bytes, cmp_data, &lzma_size, lzma_properties,
                                                      LZMA_PROPERTIES_LENGTH);

                if(error_no != 0)
                {
                    FATAL("Got error %d from LZMA, stopping...", error_no);
                    free(cmp_data);
                    free(buffer);
                    TRACE("Exiting decode_ddt_multi_level_v2() = AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK");
                    return AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK;
                }

                if(read_bytes != ddt_header.length)
                {
                    FATAL("Error decompressing block, should be {0} bytes but got {1} bytes., stopping...");
                    free(cmp_data);
                    free(buffer);
                    TRACE("Exiting decode_ddt_multi_level_v2() = AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK");
                    return AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK;
                }

                free(cmp_data);

                crc64_context = aaruf_crc64_init();

                if(crc64_context == NULL)
                {
                    FATAL("Could not initialize CRC64.");
                    free(buffer);
                    TRACE("Exiting decode_ddt_multi_level_v2() = AARUF_ERROR_CANNOT_READ_BLOCK");
                    return AARUF_ERROR_CANNOT_READ_BLOCK;
                }

                aaruf_crc64_update(crc64_context, buffer, read_bytes);
                aaruf_crc64_final(crc64_context, &crc64);
                aaruf_crc64_free(crc64_context);

                if(crc64 != ddt_header.crc64)
                {
                    FATAL("Expected DDT CRC 0x%16lX but got 0x%16lX.", ddt_header.crc64, crc64);
                    free(buffer);
                    TRACE("Exiting decode_ddt_multi_level_v2() = AARUF_ERROR_INVALID_BLOCK_CRC");
                    return AARUF_ERROR_INVALID_BLOCK_CRC;
                }

                // Free old cached DDT before replacing it
                free(ctx->cached_secondary_ddt2);

                ctx->cached_secondary_ddt2 = (uint64_t *)buffer;

                ctx->cached_ddt_offset   = secondary_ddt_offset;
                ctx->cached_ddt_position = ddt_position;

                break;
            case kCompressionZstd:
                if(ddt_header.cmpLength == 0)
                {
                    FATAL("Compressed DDT payload has zero length for zstd.");
                    TRACE("Exiting decode_ddt_multi_level_v2() = AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK");
                    return AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK;
                }

                cmp_data = (uint8_t *)malloc(ddt_header.cmpLength);
                if(cmp_data == NULL)
                {
                    FATAL("Cannot allocate memory for DDT, stopping...");
                    TRACE("Exiting decode_ddt_multi_level_v2() = AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK");
                    return AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK;
                }

                buffer = malloc(ddt_header.length);
                if(buffer == NULL)
                {
                    FATAL("Cannot allocate memory for DDT, stopping...");
                    free(cmp_data);
                    return AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK;
                }

                read_bytes = fread(cmp_data, 1, ddt_header.cmpLength, ctx->imageStream);
                if(read_bytes != ddt_header.cmpLength)
                {
                    FATAL("Could not read compressed block, stopping...");
                    free(cmp_data);
                    free(buffer);
                    TRACE("Exiting decode_ddt_multi_level_v2() = AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK");
                    return AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK;
                }

                TRACE("Decompressing block of size %zu bytes", ddt_header.length);
                read_bytes =
                    aaruf_zstd_decode_buffer(buffer, ddt_header.length, cmp_data, ddt_header.cmpLength);

                if(read_bytes != ddt_header.length)
                {
                    FATAL("Error decompressing zstd DDT, expected %zu got %zu", ddt_header.length, read_bytes);
                    free(cmp_data);
                    free(buffer);
                    TRACE("Exiting decode_ddt_multi_level_v2() = AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK");
                    return AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK;
                }

                free(cmp_data);

                crc64_context = aaruf_crc64_init();

                if(crc64_context == NULL)
                {
                    FATAL("Could not initialize CRC64.");
                    free(buffer);
                    TRACE("Exiting decode_ddt_multi_level_v2() = AARUF_ERROR_CANNOT_READ_BLOCK");
                    return AARUF_ERROR_CANNOT_READ_BLOCK;
                }

                aaruf_crc64_update(crc64_context, buffer, read_bytes);
                aaruf_crc64_final(crc64_context, &crc64);
                aaruf_crc64_free(crc64_context);

                if(crc64 != ddt_header.crc64)
                {
                    FATAL("Expected DDT CRC 0x%16lX but got 0x%16lX.", ddt_header.crc64, crc64);
                    free(buffer);
                    TRACE("Exiting decode_ddt_multi_level_v2() = AARUF_ERROR_INVALID_BLOCK_CRC");
                    return AARUF_ERROR_INVALID_BLOCK_CRC;
                }

                // Free old cached DDT before replacing it
                free(ctx->cached_secondary_ddt2);

                ctx->cached_secondary_ddt2 = (uint64_t *)buffer;

                ctx->cached_ddt_offset   = secondary_ddt_offset;
                ctx->cached_ddt_position = ddt_position;

                break;
            case kCompressionNone:
                buffer = malloc(ddt_header.length);

                if(buffer == NULL)
                {
                    FATAL("Cannot allocate memory for DDT, stopping...");
                    TRACE("Exiting decode_ddt_multi_level_v2() = AARUF_ERROR_CANNOT_READ_BLOCK");
                    return AARUF_ERROR_CANNOT_READ_BLOCK;
                }

                read_bytes = fread(buffer, 1, ddt_header.length, ctx->imageStream);

                if(read_bytes != ddt_header.length)
                {
                    free(buffer);
                    FATAL("Could not read deduplication table, stopping...");
                    TRACE("Exiting decode_ddt_multi_level_v2() = AARUF_ERROR_CANNOT_READ_BLOCK");
                    return AARUF_ERROR_CANNOT_READ_BLOCK;
                }

                crc64_context = aaruf_crc64_init();

                if(crc64_context == NULL)
                {
                    FATAL("Could not initialize CRC64.");
                    free(buffer);
                    TRACE("Exiting decode_ddt_multi_level_v2() = AARUF_ERROR_CANNOT_READ_BLOCK");
                    return AARUF_ERROR_CANNOT_READ_BLOCK;
                }

                aaruf_crc64_update(crc64_context, buffer, read_bytes);
                aaruf_crc64_final(crc64_context, &crc64);
                aaruf_crc64_free(crc64_context);

                if(crc64 != ddt_header.crc64)
                {
                    FATAL("Expected DDT CRC 0x%16lX but got 0x%16lX.", ddt_header.crc64, crc64);
                    free(buffer);
                    TRACE("Exiting decode_ddt_multi_level_v2() = AARUF_ERROR_INVALID_BLOCK_CRC");
                    return AARUF_ERROR_INVALID_BLOCK_CRC;
                }

                // Free old cached DDT before replacing it
                free(ctx->cached_secondary_ddt2);

                ctx->cached_secondary_ddt2 = (uint64_t *)buffer;

                ctx->cached_ddt_offset   = secondary_ddt_offset;
                ctx->cached_ddt_position = ddt_position;

                break;
            default:
                FATAL("Found unknown compression type %d, stopping...", ddt_header.compression);
                TRACE("Exiting decode_ddt_multi_level_v2() = AARUF_ERROR_CANNOT_READ_BLOCK");
                return AARUF_ERROR_CANNOT_READ_BLOCK;
        }
    }

    ddt_entry = ctx->cached_secondary_ddt2[sector_address % items_per_ddt_entry];

    if(ddt_entry == 0)
    {
        *sector_status = SectorStatusNotDumped;
        *offset        = 0;
        *block_offset  = 0;

        TRACE("Exiting decode_ddt_multi_level_v2(%p, %" PRIu64 ", %llu, %llu, %d) = AARUF_STATUS_OK", ctx,
              sector_address, *offset, *block_offset, *sector_status);
        return AARUF_STATUS_OK;
    }

    *sector_status = ddt_entry >> 60;
    ddt_entry &= 0x0FFFFFFFFFFFFFFF;

    const uint64_t offset_mask = (uint64_t)((1 << ctx->user_data_ddt_header.dataShift) - 1);
    *offset                    = ddt_entry & offset_mask;
    *block_offset =
        (ddt_entry >> ctx->user_data_ddt_header.dataShift) * (1 << ctx->user_data_ddt_header.blockAlignmentShift);

    TRACE("Exiting decode_ddt_multi_level_v2(%p, %" PRIu64 ", %d, %llu, %llu, %d) = AARUF_STATUS_OK", ctx,
          sector_address, negative, *offset, *block_offset, *sector_status);
    return AARUF_STATUS_OK;
}

/**
 * @brief Sets a DDT v2 entry for a given sector address.
 *
 * Updates the DDT v2 table(s) with the specified offset, block offset, and sector status for a sector.
 *
 * @param ctx Pointer to the aaruformat context.
 * @param sector_address Logical sector address to set.
 * @param negative Indicates if the sector address is negative.
 * @param offset Offset to set for the sector.
 * @param block_offset Block offset to set for the sector.
 * @param sector_status Status to set for the sector.
 * @param ddt_entry Existing DDT entry or 0 to create a new one. If 0, a new entry is returned.
 *
 * @return Returns one of the following status codes:
 * @retval true if the entry was set successfully, false otherwise.
 */
bool set_ddt_entry_v2(aaruformat_context *ctx, const uint64_t sector_address, const bool negative,
                      const uint64_t offset, const uint64_t block_offset, const uint8_t sector_status,
                      uint64_t *ddt_entry)
{
    TRACE("Entering set_ddt_entry_v2(%p, %" PRIu64 ", %d, %llu, %llu, %d)", ctx, sector_address, negative, offset,
          block_offset, sector_status);

    // Check if the context and image stream are valid
    if(ctx == NULL || ctx->imageStream == NULL)
    {
        FATAL("Invalid context or image stream.");
        return false;
    }

    // Something changed that the next aaruf_flush() has to write
    ctx->dirty_since_flush = true;

    // Tapes being written keep their entries in a hash table, made into a single-level DDT when closing
    if(ctx->is_tape) return set_ddt_tape(ctx, sector_address, offset, block_offset, sector_status, ddt_entry);

    if(ctx->user_data_ddt_header.tableShift > 0)
        return set_ddt_multi_level_v2(ctx, sector_address, negative, offset, block_offset, sector_status, ddt_entry);

    return set_ddt_single_level_v2(ctx, sector_address, negative, offset, block_offset, sector_status, ddt_entry);
}

/**
 * @brief Sets a single-level DDT v2 entry for a given sector address.
 *
 * Used when the DDT table does not use multi-level indirection.
 *
 * @param ctx Pointer to the aaruformat context.
 * @param sector_address Logical sector address to set.
 * @param negative Indicates if the sector address is negative.
 * @param offset Offset to set for the sector.
 * @param block_offset Block offset to set for the sector.
 * @param sector_status Status to set for the sector.
 * @param ddt_entry Existing DDT entry or 0 to create a new one. If 0, a new entry is returned.
 *
 * @return Returns one of the following status codes:
 * @retval true if the entry was set successfully, false otherwise.
 */
bool set_ddt_single_level_v2(aaruformat_context *ctx, uint64_t sector_address, const bool negative,
                             const uint64_t offset, const uint64_t block_offset, const uint8_t sector_status,
                             uint64_t *ddt_entry)
{
    TRACE("Entering set_ddt_single_level_v2(%p, %" PRIu64 ", %d, %llu, %llu, %d)", ctx, sector_address, negative,
          offset, block_offset, sector_status);

    // Check if the context and image stream are valid
    if(ctx == NULL || ctx->imageStream == NULL)
    {
        FATAL("Invalid context or image stream.");
        TRACE("Exiting set_ddt_single_level_v2() = false");
        return false;
    }

    // Should not really be here
    if(ctx->user_data_ddt_header.tableShift != 0)
    {
        FATAL("DDT table shift is not zero, but we are in single-level DDT setting.");
        TRACE("Exiting set_ddt_single_level_v2() = false");
        return false;
    }

    // Calculate positive or negative sector
    if(negative)
        sector_address = ctx->user_data_ddt_header.negative - sector_address;
    else
        sector_address += ctx->user_data_ddt_header.negative;

    if(*ddt_entry == 0)
    {
        const uint64_t block_index = block_offset >> ctx->user_data_ddt_header.blockAlignmentShift;
        *ddt_entry                 = offset & (1ULL << ctx->user_data_ddt_header.dataShift) - 1 |
                     block_index << ctx->user_data_ddt_header.dataShift;

        // Overflow detection for DDT entry
        if(*ddt_entry > 0xFFFFFFFFFFFFFFF)
        {
            FATAL("DDT overflow: media does not fit in big DDT");
            TRACE("Exiting set_ddt_single_level_v2() = false");
            return false;
        }
    }

    // Sector status can be different from previous deduplicated sector
    *ddt_entry &= 0x0FFFFFFFFFFFFFFF;
    *ddt_entry |= (uint64_t)sector_status << 60;

    TRACE("Setting big single-level DDT entry %d to %ull", sector_address, (uint64_t)*ddt_entry);
    ctx->user_data_ddt2[sector_address] = *ddt_entry;
    ctx->dirty_single_level_ddt         = true;  // Mark single-level DDT as dirty

    TRACE("Exiting set_ddt_single_level_v2() = true");
    return true;
}

/**
 * @brief Sets a multi-level DDT v2 entry for a given sector address.
 *
 * Used when the DDT table uses multi-level indirection (tableShift > 0).
 *
 * @param ctx Pointer to the aaruformat context.
 * @param sector_address Logical sector address to set.
 * @param negative Indicates if the sector address is negative.
 * @param offset Offset to set for the sector.
 * @param block_offset Block offset to set for the sector.
 * @param sector_status Status to set for the sector.
 * @param ddt_entry Existing DDT entry or 0 to create a new one. If 0, a new entry is returned.
 *
 * @return Returns one of the following status codes:
 * @retval true if the entry was set successfully, false otherwise.
 */
bool set_ddt_multi_level_v2(aaruformat_context *ctx, uint64_t sector_address, bool negative, uint64_t offset,
                            uint64_t block_offset, uint8_t sector_status, uint64_t *ddt_entry)
{
    TRACE("Entering set_ddt_multi_level_v2(%p, %" PRIu64 ", %d, %" PRIu64 ", %" PRIu64 ", %d)", ctx, sector_address,
          negative, offset, block_offset, sector_status);

    // Check if the context and image stream are valid
    if(ctx == NULL || ctx->imageStream == NULL)
    {
        FATAL("Invalid context or image stream.");
        TRACE("Exiting set_ddt_multi_level_v2() = false");
        return false;
    }

    // Should not really be here
    if(ctx->user_data_ddt_header.tableShift == 0)
    {
        FATAL("DDT table shift is zero, but we are in multi-level DDT setting.");
        TRACE("Exiting set_ddt_multi_level_v2() = false");
        return false;
    }

    // Calculate positive or negative sector
    if(negative)
        sector_address = ctx->user_data_ddt_header.negative - sector_address;
    else
        sector_address += ctx->user_data_ddt_header.negative;

    // Step 1: Calculate the corresponding secondary level table
    const uint64_t items_per_ddt_entry = 1ULL << ctx->user_data_ddt_header.tableShift;
    const uint64_t ddt_position        = sector_address / items_per_ddt_entry;

    if(ddt_position >= ctx->user_data_ddt_header.entries)
    {
        FATAL("Sector %" PRIu64 " is outside the primary DDT", sector_address);
        TRACE("Exiting set_ddt_multi_level_v2() = false");
        return false;
    }

    // Step 2: Get the secondary table of the sector, loading or creating it in memory
    SecondaryDdtEntry *secondary = NULL;

    if(get_write_secondary_ddt_v2(ctx, ddt_position, true, &secondary) != AARUF_STATUS_OK || secondary == NULL)
    {
        TRACE("Exiting set_ddt_multi_level_v2() = false");
        return false;
    }

    // Step 3: Update the corresponding DDT entry
    if(*ddt_entry == 0)
    {
        const uint64_t block_index = block_offset >> ctx->user_data_ddt_header.blockAlignmentShift;
        *ddt_entry                 = offset & (1ULL << ctx->user_data_ddt_header.dataShift) - 1 |
                                     block_index << ctx->user_data_ddt_header.dataShift;

        // Overflow detection for DDT entry
        if(*ddt_entry > 0xFFFFFFFFFFFFFFF)
        {
            FATAL("DDT overflow: media does not fit in big DDT");
            TRACE("Exiting set_ddt_multi_level_v2() = false");
            return false;
        }
    }

    // Sector status can be different from previous deduplicated sector
    *ddt_entry &= 0x0FFFFFFFFFFFFFFF;
    *ddt_entry |= (uint64_t)sector_status << 60;

    TRACE("Setting secondary DDT entry %" PRIu64 " to %" PRIu64, sector_address % items_per_ddt_entry, *ddt_entry);
    secondary->table[sector_address % items_per_ddt_entry] = *ddt_entry;
    secondary->dirty                                       = true;
    ctx->dirty_secondary_ddt                               = true;
    ctx->dirty_primary_ddt                                 = true;

    TRACE("Exiting set_ddt_multi_level_v2() = true");
    return true;
}

/**
 * @brief Reads and decodes a secondary DDT table from the file without touching the DDT cache.
 *
 * @param ctx Image context.
 * @param offset File offset of the table header.
 * @param table Receives a newly allocated array of entries (caller frees).
 * @param entries Receives the number of entries.
 *
 * @retval AARUF_STATUS_OK Table read, decompressed and CRC verified.
 * @retval AARUF_ERROR_CANNOT_READ_BLOCK Header or payload could not be read or is not a user-data DDT.
 * @retval AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK Decompression failed.
 * @retval AARUF_ERROR_INVALID_BLOCK_CRC CRC mismatch.
 * @retval AARUF_ERROR_NOT_ENOUGH_MEMORY Allocation failed.
 */
int32_t read_secondary_ddt_v2(aaruformat_context *ctx, const uint64_t offset, uint64_t **table, uint64_t *entries)
{
    DdtHeader2 header;

    *table   = NULL;
    *entries = 0;

    const aaru_off_t saved_position = aaruf_ftell(ctx->imageStream);

    if(aaruf_fseek(ctx->imageStream, (aaru_off_t)offset, SEEK_SET) != 0 ||
       fread(&header, 1, sizeof(DdtHeader2), ctx->imageStream) != sizeof(DdtHeader2))
    {
        aaruf_fseek(ctx->imageStream, saved_position, SEEK_SET);
        return AARUF_ERROR_CANNOT_READ_BLOCK;
    }

    if((header.identifier != DeDuplicationTableSecondary && header.identifier != DeDuplicationTableSAlpha) ||
       header.type != kDataTypeUserData || header.length == 0 || header.length % sizeof(uint64_t) != 0 ||
       header.cmpLength == 0 || header.length > UINT32_MAX || header.cmpLength > UINT32_MAX)
    {
        aaruf_fseek(ctx->imageStream, saved_position, SEEK_SET);
        return AARUF_ERROR_CANNOT_READ_BLOCK;
    }

    uint8_t *cmp = malloc((size_t)header.cmpLength);
    uint8_t *out = malloc((size_t)header.length);

    if(cmp == NULL || out == NULL)
    {
        free(cmp);
        free(out);
        aaruf_fseek(ctx->imageStream, saved_position, SEEK_SET);
        return AARUF_ERROR_NOT_ENOUGH_MEMORY;
    }

    const bool read_ok = fread(cmp, 1, (size_t)header.cmpLength, ctx->imageStream) == header.cmpLength;
    aaruf_fseek(ctx->imageStream, saved_position, SEEK_SET);

    int32_t res = read_ok ? AARUF_STATUS_OK : AARUF_ERROR_CANNOT_READ_BLOCK;

    if(res == AARUF_STATUS_OK) switch(header.compression)
        {
            case kCompressionNone:
                if(header.cmpLength != header.length)
                    res = AARUF_ERROR_CANNOT_READ_BLOCK;
                else
                    memcpy(out, cmp, (size_t)header.length);
                break;
            case kCompressionLzma:
            {
                if(header.cmpLength <= LZMA_PROPERTIES_LENGTH)
                {
                    res = AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK;
                    break;
                }

                size_t dst_size = (size_t)header.length;
                size_t src_size = (size_t)header.cmpLength - LZMA_PROPERTIES_LENGTH;
                if(aaruf_lzma_decode_buffer(out, &dst_size, cmp + LZMA_PROPERTIES_LENGTH, &src_size, cmp,
                                            LZMA_PROPERTIES_LENGTH) != 0 ||
                   dst_size != header.length)
                    res = AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK;
                break;
            }
            case kCompressionZstd:
                if(aaruf_zstd_decode_buffer(out, (size_t)header.length, cmp, (size_t)header.cmpLength) != header.length)
                    res = AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK;
                break;
            default:
                res = AARUF_ERROR_CANNOT_DECOMPRESS_BLOCK;
                break;
        }

    free(cmp);

    if(res == AARUF_STATUS_OK && aaruf_crc64_data(out, (uint32_t)header.length) != header.crc64)
        res = AARUF_ERROR_INVALID_BLOCK_CRC;

    if(res != AARUF_STATUS_OK)
    {
        free(out);
        return res;
    }

    *table   = (uint64_t *)out;
    *entries = header.length / sizeof(uint64_t);
    return AARUF_STATUS_OK;
}

/**
 * @brief Gets the in-memory copy of a secondary DDT table while writing a multi-level DDT image.
 *
 * Every secondary table touched while writing is kept in memory (at most the same memory a single-level DDT of the
 * same image would take), so moving between tables never has to write one out. A table already on disk is loaded
 * the first time it is needed; a table never written is created empty when @p create is true.
 *
 * @param ctx Pointer to the aaruformat context, in write mode, with a multi-level DDT.
 * @param ddt_position Index of the table in the primary DDT.
 * @param create True to create an empty table when the image has none yet at that position.
 * @param secondary Receives the table, or NULL if there is none and @p create is false.
 *
 * @retval AARUF_STATUS_OK The table was found, loaded or created, or there is none and @p create is false.
 * @retval AARUF_ERROR_SECTOR_OUT_OF_BOUNDS @p ddt_position is outside the primary DDT.
 * @retval AARUF_ERROR_NOT_ENOUGH_MEMORY Not enough memory for the table.
 * @retval AARUF_ERROR_CANNOT_READ_BLOCK The table on disk could not be read or is not the expected size.
 * @internal
 */
int32_t get_write_secondary_ddt_v2(aaruformat_context *ctx, const uint64_t ddt_position, const bool create,
                                   SecondaryDdtEntry **secondary)
{
    *secondary = NULL;

    if(ddt_position >= ctx->user_data_ddt_header.entries) return AARUF_ERROR_SECTOR_OUT_OF_BOUNDS;

    SecondaryDdtEntry *entry = NULL;
    HASH_FIND(hh, ctx->write_secondary_ddts, &ddt_position, sizeof(uint64_t), entry);

    if(entry != NULL)
    {
        *secondary = entry;
        return AARUF_STATUS_OK;
    }

    const uint64_t items_per_ddt_entry  = 1ULL << ctx->user_data_ddt_header.tableShift;
    const uint64_t secondary_ddt_offset = ctx->user_data_ddt2[ddt_position]
                                          << ctx->user_data_ddt_header.blockAlignmentShift;
    uint64_t      *table                = NULL;

    if(secondary_ddt_offset != 0)
    {
        // Load the existing table, so its entries are kept
        uint64_t entries = 0;

        const int32_t res = read_secondary_ddt_v2(ctx, secondary_ddt_offset, &table, &entries);

        if(res != AARUF_STATUS_OK || entries != items_per_ddt_entry)
        {
            free(table);
            FATAL("Could not load secondary DDT at %" PRIu64, secondary_ddt_offset);
            return res != AARUF_STATUS_OK ? res : AARUF_ERROR_CANNOT_READ_BLOCK;
        }

        TRACE("Loaded secondary DDT for position %" PRIu64 " from %" PRIu64, ddt_position, secondary_ddt_offset);
    }
    else
    {
        if(!create) return AARUF_STATUS_OK;

        table = calloc(items_per_ddt_entry, sizeof(uint64_t));

        if(table == NULL)
        {
            FATAL("Cannot allocate memory for new secondary DDT.");
            return AARUF_ERROR_NOT_ENOUGH_MEMORY;
        }

        TRACE("Created new secondary DDT for position %" PRIu64, ddt_position);
    }

    entry = calloc(1, sizeof(SecondaryDdtEntry));

    if(entry == NULL)
    {
        free(table);
        FATAL("Cannot allocate memory for secondary DDT entry.");
        return AARUF_ERROR_NOT_ENOUGH_MEMORY;
    }

    entry->position    = ddt_position;
    entry->table       = table;
    entry->disk_offset = secondary_ddt_offset;
    entry->dirty       = false;

    HASH_ADD(hh, ctx->write_secondary_ddts, position, sizeof(uint64_t), entry);

    *secondary = entry;
    return AARUF_STATUS_OK;
}

/**
 * @brief Writes one secondary DDT table at the end of the image.
 *
 * The table is written after the end of the file and never over a copy already on disk, so the image keeps its
 * previous state until a new index is written. The index entry of the previous copy is replaced and the primary
 * DDT, in memory, is pointed to the new copy; the primary table itself is written by the caller.
 *
 * @param ctx Pointer to the aaruformat context, with no data block being filled.
 * @param secondary Table to write.
 *
 * @retval AARUF_STATUS_OK The table was written.
 * @retval AARUF_ERROR_NOT_ENOUGH_MEMORY Not enough memory to compress the table.
 * @retval AARUF_ERROR_CANNOT_WRITE_BLOCK_DATA The table could not be written.
 * @internal
 */
static int32_t write_secondary_ddt_v2(aaruformat_context *ctx, SecondaryDdtEntry *secondary)
{
    const uint64_t items_per_ddt_entry = 1ULL << ctx->user_data_ddt_header.tableShift;
    const uint64_t alignment_mask      = (1ULL << ctx->user_data_ddt_header.blockAlignmentShift) - 1;

    TRACE("Writing secondary DDT for position %" PRIu64, secondary->position);

    // After the end of file, and never over the space reserved for the next data block
    aaruf_fseek(ctx->imageStream, 0, SEEK_END);
    uint64_t position = (uint64_t)aaruf_ftell(ctx->imageStream);
    if(ctx->next_block_position > position) position = ctx->next_block_position;
    position = position + alignment_mask & ~alignment_mask;

    DdtHeader2 ddt_header;
    memset(&ddt_header, 0, sizeof(DdtHeader2));
    ddt_header.identifier = DeDuplicationTableSecondary;
    ddt_header.type       = kDataTypeUserData;
    ddt_header.compression =
        ctx->compression_enabled ? (ctx->use_zstd ? kCompressionZstd : kCompressionLzma) : kCompressionNone;
    ddt_header.levels              = ctx->user_data_ddt_header.levels;
    ddt_header.tableLevel          = ctx->user_data_ddt_header.tableLevel + 1;
    ddt_header.previousLevelOffset = ctx->primary_ddt_offset;
    ddt_header.negative            = ctx->user_data_ddt_header.negative;
    ddt_header.blocks              = ctx->user_data_ddt_header.blocks;
    ddt_header.overflow            = ctx->user_data_ddt_header.overflow;
    ddt_header.start               = secondary->position * items_per_ddt_entry;
    ddt_header.blockAlignmentShift = ctx->user_data_ddt_header.blockAlignmentShift;
    ddt_header.dataShift           = ctx->user_data_ddt_header.dataShift;
    ddt_header.tableShift          = 0;  // Secondary tables are single level
    ddt_header.entries             = items_per_ddt_entry;
    ddt_header.length              = items_per_ddt_entry * sizeof(uint64_t);
    ddt_header.crc64               = aaruf_crc64_data((const uint8_t *)secondary->table, (uint32_t)ddt_header.length);

    uint8_t *cmp_buffer                              = (uint8_t *)secondary->table;
    size_t   cmp_size                                = (size_t)ddt_header.length;
    uint8_t  lzma_properties[LZMA_PROPERTIES_LENGTH] = {0};

    if(ddt_header.compression != kCompressionNone)
    {
        cmp_buffer = malloc((size_t)ddt_header.length * 2);
        if(cmp_buffer == NULL) return AARUF_ERROR_NOT_ENOUGH_MEMORY;

        if(ctx->use_zstd)
        {
            cmp_size = aaruf_zstd_encode_buffer(cmp_buffer, (size_t)ddt_header.length * 2, (uint8_t *)secondary->table,
                                                (size_t)ddt_header.length, ctx->zstd_level, ctx->num_threads);
            if(cmp_size == 0) cmp_size = (size_t)ddt_header.length;
        }
        else
        {
            cmp_size          = (size_t)ddt_header.length * 2;
            size_t props_size = LZMA_PROPERTIES_LENGTH;
            if(aaruf_lzma_encode_buffer(cmp_buffer, &cmp_size, (uint8_t *)secondary->table, (size_t)ddt_header.length,
                                        lzma_properties, &props_size, 9, ctx->lzma_dict_size, 4, 0, 2, 273,
                                        LZMA_THREADS(ctx)) != 0)
                cmp_size = (size_t)ddt_header.length;
        }

        if(cmp_size >= ddt_header.length)
        {
            free(cmp_buffer);
            cmp_buffer             = (uint8_t *)secondary->table;
            cmp_size               = (size_t)ddt_header.length;
            ddt_header.compression = kCompressionNone;
        }
    }

    if(ddt_header.compression == kCompressionNone)
        ddt_header.cmpCrc64 = ddt_header.crc64;
    else
    {
        ddt_header.cmpCrc64 = aaruf_crc64_data(cmp_buffer, (uint32_t)cmp_size);
        if(ctx->use_zstd) ctx->has_zstd_blocks = true;
    }

    ddt_header.cmpLength = cmp_size + (ddt_header.compression == kCompressionLzma ? LZMA_PROPERTIES_LENGTH : 0);

    // Header, LZMA properties (if any), then the table
    aaruf_fseek(ctx->imageStream, (aaru_off_t)position, SEEK_SET);
    bool ok = fwrite(&ddt_header, sizeof(DdtHeader2), 1, ctx->imageStream) == 1;
    if(ok && ddt_header.compression == kCompressionLzma)
        ok = fwrite(lzma_properties, LZMA_PROPERTIES_LENGTH, 1, ctx->imageStream) == 1;
    if(ok) ok = fwrite(cmp_buffer, cmp_size, 1, ctx->imageStream) == 1;

    if(cmp_buffer != (uint8_t *)secondary->table) free(cmp_buffer);

    if(!ok)
    {
        FATAL("Could not write secondary DDT at %" PRIu64, position);
        return AARUF_ERROR_CANNOT_WRITE_BLOCK_DATA;
    }

    const uint64_t end = (uint64_t)aaruf_ftell(ctx->imageStream);

    // Replace the index entry of the previous copy of this table, if it was on disk
    for(unsigned int i = 0; i < utarray_len(ctx->index_entries); i++)
    {
        const IndexEntry *entry = (IndexEntry *)utarray_eltptr(ctx->index_entries, i);
        if(secondary->disk_offset != 0 && entry->offset == secondary->disk_offset &&
           (entry->blockType == DeDuplicationTableSecondary || entry->blockType == DeDuplicationTableSAlpha))
        {
            utarray_erase(ctx->index_entries, i, 1);
            break;
        }
    }

    IndexEntry new_ddt_entry;
    new_ddt_entry.blockType = DeDuplicationTableSecondary;
    new_ddt_entry.dataType  = kDataTypeUserData;
    new_ddt_entry.offset    = position;
    utarray_push_back(ctx->index_entries, &new_ddt_entry);
    ctx->dirty_index_block = true;

    // Point the primary entry of this table to the new copy, the primary table is written afterwards
    ctx->user_data_ddt2[secondary->position] = position >> ctx->user_data_ddt_header.blockAlignmentShift;
    ctx->dirty_primary_ddt                   = true;

    // Next data block goes after the table
    ctx->next_block_position = end + alignment_mask & ~alignment_mask;

    secondary->disk_offset = position;
    secondary->dirty       = false;

    aaruf_fseek(ctx->imageStream, 0, SEEK_END);

    return AARUF_STATUS_OK;
}

/**
 * @brief Writes every secondary DDT table changed since it was last written at the end of the image.
 *
 * Closes the data block being filled first, because a table written at the end of the file moves the place the
 * next data block goes to. The tables stay in memory; the primary DDT has to be written after this.
 *
 * @param ctx Pointer to the aaruformat context, in write mode.
 *
 * @retval AARUF_STATUS_OK All the changed tables were written, or there were none.
 * @retval AARUF_ERROR_NOT_ENOUGH_MEMORY Not enough memory to compress a table.
 * @retval AARUF_ERROR_CANNOT_WRITE_BLOCK_DATA A table could not be written.
 * @internal
 */
int32_t write_dirty_secondary_ddts_v2(aaruformat_context *ctx)
{
    if(ctx->user_data_ddt_header.tableShift == 0 || ctx->write_secondary_ddts == NULL) return AARUF_STATUS_OK;

    if(ctx->writing_buffer != NULL)
    {
        const int32_t error = aaruf_close_current_block(ctx);
        if(error != AARUF_STATUS_OK) return error;
    }

    SecondaryDdtEntry *entry = NULL;
    SecondaryDdtEntry *tmp   = NULL;

    HASH_ITER(hh, ctx->write_secondary_ddts, entry, tmp)
    {
        if(!entry->dirty) continue;

        const int32_t res = write_secondary_ddt_v2(ctx, entry);
        if(res != AARUF_STATUS_OK) return res;
    }

    ctx->dirty_secondary_ddt = false;

    return AARUF_STATUS_OK;
}

/**
 * @brief Frees the secondary DDT tables held in memory while writing.
 *
 * @param ctx Pointer to the aaruformat context.
 * @internal
 */
void free_write_secondary_ddts_v2(aaruformat_context *ctx)
{
    SecondaryDdtEntry *entry = NULL;
    SecondaryDdtEntry *tmp   = NULL;

    HASH_ITER(hh, ctx->write_secondary_ddts, entry, tmp)
    {
        HASH_DEL(ctx->write_secondary_ddts, entry);
        free(entry->table);
        free(entry);
    }

    ctx->write_secondary_ddts = NULL;
}

/**
 * @brief Sets a DDT entry for tape media using a hash-based lookup table.
 *
 * This function is specifically designed for tape media images where sectors are accessed
 * non-sequentially and the traditional DDT array structure is inefficient. Instead of using
 * a large contiguous array, it uses a hash table (UTHASH) to store only the sectors that
 * have been written, providing sparse storage for tape media.
 *
 * The function performs the following operations:
 * 1. Validates the context and verifies it's a tape image
 * 2. Constructs a DDT entry encoding offset, block alignment, and sector status
 * 3. Creates a hash table entry with the sector address as the key
 * 4. Inserts or replaces the entry in the tape DDT hash table
 *
 * **DDT Entry Format:**
 * The DDT entry is a 64-bit value with the following bit layout:
 * ```
 * Bits 0-(dataShift-1):    Sector offset within block (masked by dataShift)
 * Bits dataShift-27:       Block index (block_offset >> blockAlignmentShift)
 * Bits 28-31:              Sector status (4 bits for status flags)
 * Bits 32-63:              Unused (reserved for future use)
 * ```
 *
 * **Hash Table Management:**
 * Uses HASH_REPLACE macro from UTHASH library which:
 * - Adds new entries if the key (sector_address) doesn't exist
 * - Replaces existing entries if the key is found (automatically frees old entry)
 * - Maintains O(1) average lookup time for sector address resolution
 *
 * **Overflow Detection:**
 * The function checks if the constructed DDT entry exceeds 28 bits (0xFFFFFFF).
 * This limit ensures the sector status can fit in the upper 4 bits while leaving
 * room for future extensions in the upper 32 bits.
 *
 * @param ctx Pointer to the aaruformat context. Must not be NULL.
 *            The context must have a valid imageStream and is_tape must be true.
 *            The ctx->tapeDdt hash table will be updated with the new entry.
 *            The ctx->userDataDdtHeader contains alignment and shift parameters.
 *
 * @param sector_address Logical sector address on the tape to set. This serves as
 *                       the unique key in the hash table. Multiple calls with the
 *                       same sector_address will replace the previous entry.
 *
 * @param offset Byte offset within the aligned block where the sector data begins.
 *               This value is masked by (1 << dataShift) - 1 to extract only the
 *               lower bits representing the offset within the block.
 *
 * @param block_offset Absolute byte offset in the image file where the data block starts.
 *                     This is right-shifted by blockAlignmentShift to get the block index,
 *                     which is stored in the DDT entry's middle bits.
 *
 * @param sector_status Status flags for the sector (4 bits). Common values include:
 *                      - 0x0 (SectorStatusNotDumped): Sector not yet acquired during image dumping
 *                      - 0x1 (SectorStatusDumped): Sector successfully dumped without error
 *                      - 0x2 (SectorStatusErrored): Error during dumping; data may be incomplete or corrupt
 *                      - 0x3 (SectorStatusMode1Correct): Valid MODE 1 data with regenerable suffix/prefix
 *                      - 0x4 (SectorStatusMode2Form1Ok): Suffix verified/regenerable for MODE 2 Form 1
 *                      - 0x5 (SectorStatusMode2Form2Ok): Suffix matches MODE 2 Form 2 with valid CRC
 *                      - 0x6 (SectorStatusMode2Form2NoCrc): Suffix matches MODE 2 Form 2 but CRC empty/missing
 *                      - 0x7 (SectorStatusTwin): Pointer references a twin sector table
 *                      - 0x8 (SectorStatusUnrecorded): Sector physically unrecorded; repeated reads non-deterministic
 *                      - 0x9 (SectorStatusEncrypted): Content encrypted and stored encrypted in image
 *                      - 0xA (SectorStatusUnencrypted): Content originally encrypted but stored decrypted in image
 *                      See SectorStatus enum for complete list of defined values
 *
 * @param ddt_entry Pointer to a 64-bit value that will receive the constructed DDT entry.
 *                  - If *ddt_entry is 0: A new entry is constructed from the provided parameters
 *                  - If *ddt_entry is non-zero: The existing value is used directly
 *                  The constructed or provided value is stored in the hash table.
 *
 * @return Returns one of the following status codes:
 * @retval true Successfully created and inserted the DDT entry. This occurs when:
 *         - The context and image stream are valid
 *         - The image is confirmed to be a tape image (is_tape == true)
 *         - The DDT entry fits within the 28-bit limit (< 0xFFFFFFF)
 *         - Memory allocation for the hash entry succeeds
 *         - The entry is successfully inserted or replaced in the hash table
 *
 * @retval false Failed to set the DDT entry. This can happen when:
 *         - ctx is NULL or ctx->imageStream is NULL (invalid context)
 *         - ctx->is_tape is false (wrong function called for non-tape media)
 *         - The DDT entry exceeds 0xFFFFFFF (media too large for big DDT)
 *         - Memory allocation fails for the new hash table entry (out of memory)
 *
 * @note This function is only for tape images. For disk images, use set_ddt_single_level_v2()
 *       or set_ddt_multi_level_v2() instead, which use array-based DDT structures.
 *
 * @note Memory Management:
 *       - Allocates a new TapeDdtHashEntry for each sector
 *       - HASH_REPLACE automatically frees replaced entries
 *       - All hash entries remain in context until cleanup
 *       - The tapeDdt hash table must be freed during context destruction
 *
 * @note Tape Media Characteristics:
 *       - Tape sectors are typically accessed sequentially during streaming
 *       - File marks and partition boundaries create sparse address spaces
 *       - Hash table provides efficient storage for sparse sector maps
 *       - Supports variable block sizes common in tape formats
 *
 * @note Error Handling:
 *       - All errors are logged with FATAL level messages
 *       - Function returns false immediately on any error condition
 *       - TRACE logging marks entry/exit points for debugging
 *       - No partial state changes occur on failure
 *
 * @warning The DDT entry overflow check at 0xFFFFFFF (28 bits) is critical. Exceeding
 *          this limit indicates the media is too large to fit in the current DDT format,
 *          and continuing would cause data corruption.
 *
 * @warning This function modifies the shared tapeDdt hash table. In multi-threaded
 *          environments, external synchronization is required to prevent race conditions.
 *
 * @see TapeDdtHashEntry for the hash table entry structure
 * @see set_ddt_entry_v2() for the main DDT entry point that dispatches to this function
 * @see decode_ddt_tape() for retrieving tape DDT entries from the hash table
 */
bool set_ddt_tape(aaruformat_context *ctx, uint64_t sector_address, const uint64_t offset, const uint64_t block_offset,
                  const uint8_t sector_status, uint64_t *ddt_entry)
{
    TRACE("Entering set_ddt_tape(%p, %" PRIu64 ", %llu, %llu, %d)", ctx, sector_address, offset, block_offset,
          sector_status);

    // Check if the context and image stream are valid
    if(ctx == NULL || ctx->imageStream == NULL)
    {
        FATAL("Invalid context or image stream.");
        TRACE("Exiting set_ddt_tape() = false");
        return false;
    }

    // Should not really be here
    if(!ctx->is_tape)
    {
        FATAL("Image is not tape, wrong function called.");
        TRACE("Exiting set_ddt_tape() = false");
        return false;
    }

    if(*ddt_entry == 0)
    {
        const uint64_t block_index = block_offset >> ctx->user_data_ddt_header.blockAlignmentShift;
        *ddt_entry                 = offset & (1ULL << ctx->user_data_ddt_header.dataShift) - 1 |
                     block_index << ctx->user_data_ddt_header.dataShift;
        // Overflow detection for DDT entry
        if(*ddt_entry > 0xFFFFFFFFFFFFFFF)
        {
            FATAL("DDT overflow: media does not fit in big DDT");
            TRACE("Exiting set_ddt_tape() = false");
            return false;
        }
    }

    // Sector status can be different from previous deduplicated sector
    *ddt_entry &= 0x0FFFFFFFFFFFFFFF;
    *ddt_entry |= (uint64_t)sector_status << 60;

    // Create DDT hash entry
    TapeDdtHashEntry *new_entry = calloc(1, sizeof(TapeDdtHashEntry));
    TapeDdtHashEntry *old_entry = NULL;
    if(new_entry == NULL)
    {
        FATAL("Cannot allocate memory for new tape DDT hash entry.");
        TRACE("Exiting set_ddt_tape() = false");
        return false;
    }

    TRACE("Setting tape DDT entry %d to %u", sector_address, (uint32_t)*ddt_entry);

    new_entry->key   = sector_address;
    new_entry->value = *ddt_entry;

    // Insert entry into tape DDT
    HASH_REPLACE(hh, ctx->tape_ddt, key, sizeof(uint64_t), new_entry, old_entry);
    ctx->dirty_tape_ddt = true;  // Mark tape DDT as dirty
    if(old_entry) free(old_entry);

    TRACE("Exiting set_ddt_tape() = true");
    return true;
}

/**
 * @brief Decodes a DDT entry of a tape image being written.
 *
 * Until the image is closed, tape DDT entries are only in the hash table filled by set_ddt_tape(). Entries are
 * decoded the same way as single-level DDT v2 ones.
 *
 * @param ctx Pointer to the aaruformat context, of a tape image being written.
 * @param sector_address Logical sector (tape block) address to decode.
 * @param offset Pointer to store the resulting sector offset within the block.
 * @param block_offset Pointer to store the resulting block offset in the image.
 * @param sector_status Pointer to store the sector status, SectorStatusNotDumped if the block was not written.
 *
 * @return AARUF_STATUS_OK, or AARUF_ERROR_NOT_AARUFORMAT if the context is not a tape image.
 */
int32_t decode_ddt_tape(aaruformat_context *ctx, const uint64_t sector_address, uint64_t *offset,
                        uint64_t *block_offset, uint8_t *sector_status)
{
    TRACE("Entering decode_ddt_tape(%p, %" PRIu64 ")", ctx, sector_address);

    if(ctx == NULL || !ctx->is_tape)
    {
        FATAL("Image is not tape, wrong function called.");
        TRACE("Exiting decode_ddt_tape() = AARUF_ERROR_NOT_AARUFORMAT");
        return AARUF_ERROR_NOT_AARUFORMAT;
    }

    TapeDdtHashEntry *entry = NULL;
    HASH_FIND(hh, ctx->tape_ddt, &sector_address, sizeof(uint64_t), entry);

    if(entry == NULL || entry->value == 0)
    {
        *sector_status = SectorStatusNotDumped;
        *offset        = 0;
        *block_offset  = 0;
        TRACE("Exiting decode_ddt_tape() = AARUF_STATUS_OK (not dumped)");
        return AARUF_STATUS_OK;
    }

    *sector_status            = entry->value >> 60;
    const uint64_t ddt_entry  = entry->value & 0xFFFFFFFFFFFFFFF;
    const uint64_t offset_mask = (1ULL << ctx->user_data_ddt_header.dataShift) - 1;
    *offset                   = ddt_entry & offset_mask;
    *block_offset = (ddt_entry >> ctx->user_data_ddt_header.dataShift) << ctx->user_data_ddt_header.blockAlignmentShift;

    TRACE("Exiting decode_ddt_tape() = AARUF_STATUS_OK");
    return AARUF_STATUS_OK;
}

/**
 * @brief Changes the number of user and overflow sectors of a single-level user data DDT.
 *
 * Overflow sectors sit at the end of the DDT (after the negative and user sectors), so growing the overflow area never
 * moves an existing entry: the table is reallocated and the new entries are zeroed (not dumped). Changing the number
 * of user sectors moves the overflow area, so callers do it only before any sector has been written. An image created
 * with no sectors (flux captures only) gets its single-level DDT here.
 *
 * The block media tag array (Apple and Priam tags) and the floppy tags, when they exist, follow the new size. The DDT is written again
 * when the image is closed or at the next checkpoint, as any other changed DDT.
 *
 * @param ctx Image context, in write mode.
 * @param user_sectors New number of user sectors.
 * @param overflow_sectors New number of overflow sectors.
 * @retval AARUF_STATUS_OK The DDT has the new size.
 * @retval AARUF_ERROR_INCORRECT_MEDIA_TYPE The image is a tape.
 * @retval AARUF_ERROR_SECTOR_OUT_OF_BOUNDS The DDT is multi-level, which cannot change its size, or the overflow area
 *         would exceed what the DDT header can count.
 * @retval AARUF_ERROR_NOT_ENOUGH_MEMORY Out of memory; the DDT keeps its old size.
 */
int32_t ddt_resize_v2(aaruformat_context *ctx, const uint64_t user_sectors, const uint64_t overflow_sectors)
{
    TRACE("Entering ddt_resize_v2(%p, %" PRIu64 ", %" PRIu64 ")", ctx, user_sectors, overflow_sectors);

    if(ctx->is_tape) return AARUF_ERROR_INCORRECT_MEDIA_TYPE;

    // The DDT header keeps the overflow count in 32 bits
    if(overflow_sectors > UINT32_MAX) return AARUF_ERROR_SECTOR_OUT_OF_BOUNDS;

    if(!ctx->no_user_data_ddt && ctx->image_info.Sectors == user_sectors &&
       ctx->user_data_ddt_header.overflow == overflow_sectors)
        return AARUF_STATUS_OK;

    // An image created with no sectors has no DDT yet: give it a single-level one
    const bool had_no_ddt = ctx->no_user_data_ddt;

    if(ctx->no_user_data_ddt)
    {
        ctx->ddt_version                              = 2;
        ctx->in_memory_ddt                            = true;
        ctx->user_data_ddt_header.identifier          = DeDuplicationTable2;
        ctx->user_data_ddt_header.type                = kDataTypeUserData;
        ctx->user_data_ddt_header.compression         = kCompressionNone;
        ctx->user_data_ddt_header.levels              = 1;
        ctx->user_data_ddt_header.tableLevel          = 0;
        ctx->user_data_ddt_header.previousLevelOffset = 0;
        ctx->user_data_ddt_header.negative            = 0;
        ctx->user_data_ddt_header.overflow            = 0;
        ctx->user_data_ddt_header.start               = 0;
        ctx->user_data_ddt_header.tableShift          = 0;
        ctx->user_data_ddt_header.blocks              = 0;
        ctx->user_data_ddt_header.entries             = 0;
        ctx->image_info.Sectors                       = 0;
        free(ctx->user_data_ddt2);
        ctx->user_data_ddt2   = NULL;
        ctx->no_user_data_ddt = false;
    }
    else if(ctx->user_data_ddt_header.tableShift != 0)
    {
        FATAL("A multi-level DDT cannot change its size");
        TRACE("Exiting ddt_resize_v2() = AARUF_ERROR_SECTOR_OUT_OF_BOUNDS");
        return AARUF_ERROR_SECTOR_OUT_OF_BOUNDS;
    }

    const uint64_t blocks  = ctx->user_data_ddt_header.negative + user_sectors + overflow_sectors;
    const uint64_t entries = blocks == 0 ? 1 : blocks;
    const uint64_t old     = ctx->user_data_ddt2 == NULL ? 0 : ctx->user_data_ddt_header.entries;

    uint64_t *table = realloc(ctx->user_data_ddt2, entries * sizeof(uint64_t));

    if(table == NULL)
    {
        FATAL("Not enough memory to resize the DDT");
        TRACE("Exiting ddt_resize_v2() = AARUF_ERROR_NOT_ENOUGH_MEMORY");
        return AARUF_ERROR_NOT_ENOUGH_MEMORY;
    }

    if(entries > old) memset(table + old, 0, (entries - old) * sizeof(uint64_t));

    // Apple and Priam tags are kept for the user and overflow sectors, one fixed-size record each
    const uint32_t tag_size = ctx->image_info.MetadataMediaType == BlockMedia ? apple_tag_size(ctx) : 0;

    if(ctx->sector_subchannel != NULL && tag_size > 0)
    {
        const uint64_t old_tags = (ctx->image_info.Sectors + ctx->user_data_ddt_header.overflow) * tag_size;
        const uint64_t new_tags = (user_sectors + overflow_sectors) * tag_size;
        uint8_t       *tags     = realloc(ctx->sector_subchannel, new_tags == 0 ? 1 : new_tags);

        if(tags == NULL)
        {
            // The DDT may already have moved: keep it, at its new size, as it holds the same entries
            ctx->user_data_ddt2 = table;
            FATAL("Not enough memory to resize the sector tags");
            TRACE("Exiting ddt_resize_v2() = AARUF_ERROR_NOT_ENOUGH_MEMORY");
            return AARUF_ERROR_NOT_ENOUGH_MEMORY;
        }

        if(new_tags > old_tags) memset(tags + old_tags, 0, new_tags - old_tags);

        ctx->sector_subchannel = tags;
    }

    // Floppy tags also keep one record per user and overflow sector
    for(int kind = 0; kind < FLOPPY_TAG_KINDS; kind++)
    {
        if(ctx->floppy_tags[kind] == NULL) continue;

        const uint32_t width     = ctx->floppy_tag_width[kind];
        const uint64_t old_bytes = (ctx->image_info.Sectors + ctx->user_data_ddt_header.overflow) * width;
        const uint64_t new_bytes = (user_sectors + overflow_sectors) * width;
        uint8_t       *records   = realloc(ctx->floppy_tags[kind], new_bytes == 0 ? 1 : new_bytes);

        if(records == NULL)
        {
            ctx->user_data_ddt2 = table;
            FATAL("Not enough memory to resize the floppy tags");
            TRACE("Exiting ddt_resize_v2() = AARUF_ERROR_NOT_ENOUGH_MEMORY");
            return AARUF_ERROR_NOT_ENOUGH_MEMORY;
        }

        if(new_bytes > old_bytes) memset(records + old_bytes, 0, new_bytes - old_bytes);

        ctx->floppy_tags[kind] = records;
    }

    // Deduplication was left off when the image was created with no sectors to deduplicate
    if(had_no_ddt && ctx->deduplicate && ctx->sector_hash_map == NULL)
    {
        ctx->sector_hash_map = create_map(blocks * 25 / 100);  // 25% of total sectors, as when creating

        if(ctx->sector_hash_map == NULL)
        {
            ctx->user_data_ddt2 = table;
            FATAL("Not enough memory for the deduplication map");
            TRACE("Exiting ddt_resize_v2() = AARUF_ERROR_NOT_ENOUGH_MEMORY");
            return AARUF_ERROR_NOT_ENOUGH_MEMORY;
        }
    }

    ctx->user_data_ddt2                = table;
    ctx->user_data_ddt_header.blocks   = blocks;
    ctx->user_data_ddt_header.entries  = entries;
    ctx->user_data_ddt_header.overflow = (uint32_t)overflow_sectors;
    ctx->image_info.Sectors            = user_sectors;
    ctx->dirty_single_level_ddt        = true;

    TRACE("Exiting ddt_resize_v2() = AARUF_STATUS_OK");
    return AARUF_STATUS_OK;
}
