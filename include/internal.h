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

#ifndef LIBAARUFORMAT_INTERNAL_H
#define LIBAARUFORMAT_INTERNAL_H

/** @brief Clamp num_threads to LZMA's valid range [1, 2]. */
#define LZMA_THREADS(ctx) ((ctx)->num_threads > 1 ? 2 : 1)

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "aaruformat/context.h"

#if defined(AARU_USE_WIN32_FILEIO64)
#define AARU_FSEEK _fseeki64
#define AARU_FTELL _ftelli64
#elif defined(AARU_USE_POSIX_FILEIO64)
#define AARU_FSEEK fseeko
#define AARU_FTELL ftello
#else
#define AARU_FSEEK fseek
#define AARU_FTELL ftell
#endif

typedef int64_t aaru_off_t;

/* Seek using a 64-bit offset. Returns 0 on success, non-zero on failure, just
 * like fseek()/_fseeki64(). Use aaruf_ftell() to retrieve the current offset. */
static inline int aaruf_fseek(FILE *stream, aaru_off_t offset, int origin)
{
    return AARU_FSEEK(stream, offset, origin);
}

/* Return the current file offset as a signed 64-bit value. */
static inline aaru_off_t aaruf_ftell(FILE *stream)
{
    return (aaru_off_t)AARU_FTELL(stream);
}

#ifndef AARU_NO_FILEIO_REMAP
#define fseek(stream, offset, origin) aaruf_fseek((stream), (aaru_off_t)(offset), (origin))
#define ftell(stream) aaruf_ftell((stream))
#endif

#include "utarray.h"

UT_array *process_index_v1(aaruformat_context *ctx);
int32_t   verify_index_v1(aaruformat_context *ctx);
UT_array *process_index_v2(aaruformat_context *ctx);
int32_t   verify_index_v2(aaruformat_context *ctx);
UT_array *process_index_v3(aaruformat_context *ctx);
UT_array *process_index_v3_from_memory(aaruformat_context *ctx, const uint8_t *raw, size_t length);
int32_t   verify_index_v3(aaruformat_context *ctx);
int32_t   process_data_block(aaruformat_context *ctx, IndexEntry *entry);
int32_t   process_ddt_v1(aaruformat_context *ctx, IndexEntry *entry, bool *found_user_data_ddt);
int32_t   process_ddt_v2(aaruformat_context *ctx, IndexEntry *entry, bool *found_user_data_ddt);
void      process_metadata_block(aaruformat_context *ctx, const IndexEntry *entry);
void      process_geometry_block(aaruformat_context *ctx, const IndexEntry *entry);
void      process_tracks_block(aaruformat_context *ctx, const IndexEntry *entry);
bool      find_cd_track_for_sector(const TrackEntry *tracks, int count, int64_t lba, TrackEntry *track, bool *outside);
void      process_cicm_block(aaruformat_context *ctx, const IndexEntry *entry);
void      process_aaru_metadata_json_block(aaruformat_context *ctx, const IndexEntry *entry);
void      process_dumphw_block(aaruformat_context *ctx, const IndexEntry *entry);
void      process_dumphw_tracks_block(aaruformat_context *ctx, const IndexEntry *entry);
int32_t   validate_dumphw_tracks_block(const uint8_t *data, size_t length);
uint16_t  dumphw_entry_count(const aaruformat_context *ctx);
void      process_dpm_block(aaruformat_context *ctx, const IndexEntry *entry);
int32_t   validate_dpm_block(const uint8_t *data, size_t length);
int32_t   recover_dpm_block(aaruformat_context *ctx);
uint64_t  dpm_payload_length(const DpmHeader *header);
void      process_checksum_block(aaruformat_context *ctx, const IndexEntry *entry);
void      process_tape_files_block(aaruformat_context *ctx, const IndexEntry *entry);
void      process_tape_partitions_block(aaruformat_context *ctx, const IndexEntry *entry);
void      process_flux_data_block(aaruformat_context *ctx, const IndexEntry *entry);
int32_t   flux_map_rebuild_from_entries(aaruformat_context *ctx);
int32_t   flux_ensure_entries_loaded(aaruformat_context *ctx);
bool      flux_block_is_indexed(const aaruformat_context *ctx);
int32_t   bitstream_ensure_loaded(aaruformat_context *ctx);
bool      bitstream_block_is_indexed(const aaruformat_context *ctx);
int32_t   write_bitstream_blocks(aaruformat_context *ctx);
void      free_bitstreams(aaruformat_context *ctx);
int32_t decode_ddt_entry_v1(aaruformat_context *ctx, uint64_t sector_address, uint64_t *offset, uint64_t *block_offset,
                            uint8_t *sector_status);
int32_t decode_ddt_entry_v2(aaruformat_context *ctx, uint64_t sector_address, bool negative, uint64_t *offset,
                            uint64_t *block_offset, uint8_t *sector_status);
int32_t decode_ddt_single_level_v2(aaruformat_context *ctx, uint64_t sector_address, bool negative, uint64_t *offset,
                                   uint64_t *block_offset, uint8_t *sector_status);
int32_t decode_ddt_multi_level_v2(aaruformat_context *ctx, uint64_t sector_address, bool negative, uint64_t *offset,
                                  uint64_t *block_offset, uint8_t *sector_status);
bool    set_ddt_entry_v2(aaruformat_context *ctx, uint64_t sector_address, bool negative, uint64_t offset,
                         uint64_t block_offset, uint8_t sector_status, uint64_t *ddt_entry);
bool    set_ddt_single_level_v2(aaruformat_context *ctx, uint64_t sector_address, bool negative, uint64_t offset,
                                uint64_t block_offset, uint8_t sector_status, uint64_t *ddt_entry);
bool    set_ddt_multi_level_v2(aaruformat_context *ctx, uint64_t sector_address, bool negative, uint64_t offset,
                               uint64_t block_offset, uint8_t sector_status, uint64_t *ddt_entry);
int32_t read_secondary_ddt_v2(aaruformat_context *ctx, uint64_t offset, uint64_t **table, uint64_t *entries);
int32_t get_write_secondary_ddt_v2(aaruformat_context *ctx, uint64_t ddt_position, bool create,
                                   SecondaryDdtEntry **secondary);
int32_t write_dirty_secondary_ddts_v2(aaruformat_context *ctx);
int32_t ddt_resize_v2(aaruformat_context *ctx, uint64_t user_sectors, uint64_t overflow_sectors);
void    free_write_secondary_ddts_v2(aaruformat_context *ctx);
bool    set_ddt_tape(aaruformat_context *ctx, uint64_t sector_address, uint64_t offset, uint64_t block_offset,
                     uint8_t sector_status, uint64_t *ddt_entry);
int32_t decode_ddt_tape(aaruformat_context *ctx, uint64_t sector_address, uint64_t *offset, uint64_t *block_offset,
                        uint8_t *sector_status);
aaru_options parse_options(const char *options, bool *table_shift_found);
uint64_t     get_filetime_uint64();
uint64_t              twin_internal_index(const aaruformat_context *ctx, uint64_t sector_address, bool negative);
TwinSectorGroupEntry *twin_find_group(const aaruformat_context *ctx, uint64_t internal_index);
uint8_t               twin_resolve_twin0_status(const aaruformat_context *ctx, uint64_t sector_address, bool negative);
void                  process_twin_sector_table(aaruformat_context *ctx, const IndexEntry *entry);
int32_t               verify_twin_sector_table(aaruformat_context *ctx, uint64_t offset);
int32_t               write_twin_sector_table(aaruformat_context *ctx);
void                  free_twin_sectors(aaruformat_context *ctx);
void                  free_track_layout(aaruformat_context *ctx);
uint64_t              track_layout_key(uint32_t head, uint16_t track, uint8_t subtrack);
TrackLayoutTrackEntry *track_layout_find(const aaruformat_context *ctx, uint32_t head, uint16_t track,
                                         uint8_t subtrack);
TrackLayoutTrackEntry *track_layout_get(aaruformat_context *ctx, uint32_t head, uint16_t track, uint8_t subtrack);
bool                  track_layout_reserve(TrackLayoutTrackEntry *entry, uint32_t count);
TrackLayoutTrackEntry **track_layout_sorted(const aaruformat_context *ctx, uint32_t *count);
int32_t write_track_layout(aaruformat_context *ctx);
void    process_track_layout(aaruformat_context *ctx, const IndexEntry *entry);
int32_t verify_track_layout(aaruformat_context *ctx, uint64_t offset);
void track_layout_note_lba_write(aaruformat_context *ctx, uint64_t sector_address);
bool track_layout_nothing_written(const aaruformat_context *ctx);
void track_layout_mapped_ends(const aaruformat_context *ctx, uint64_t *user_end, uint64_t *overflow_end);
bool track_layout_mapping_address(const TrackLayoutMapping *mapping, const uint16_t *skew, uint16_t skew_entries,
                                  uint32_t head, uint16_t track, uint16_t id_sector, uint64_t *address);
bool track_layout_mapping_location(const TrackLayoutMapping *mapping, const uint16_t *skew, uint16_t skew_entries,
                                   uint64_t address, uint32_t *head, uint16_t *track, uint16_t *id_sector);
const uint16_t *track_layout_mapping_skew(const aaruformat_context *ctx, const TrackLayoutMapping *mapping,
                                          uint16_t *entries);
uint32_t        track_layout_nominal_size(const aaruformat_context *ctx, uint64_t sector_address, bool negative);
bool            track_layout_alias_source(const aaruformat_context *ctx, uint64_t sector_address, uint64_t *source);
bool            track_layout_unwritable(const aaruformat_context *ctx, uint64_t sector_address);
bool            track_layout_stream_read(aaruformat_context *ctx, uint64_t sector_address, uint8_t *data,
                                         uint32_t *length, uint8_t *sector_status, int32_t *result);

/** Widest floppy tag record: a 16-bit length and a tag of up to 65535 bytes. */
#define FLOPPY_TAG_MAX_RECORD (UINT16_MAX + 2U)
int      floppy_tag_kind(int32_t tag);
int      floppy_tag_kind_from_data_type(uint16_t data_type);
uint16_t floppy_tag_data_type(int kind);
int32_t  floppy_tag_sector_tag(int kind);
uint32_t floppy_tag_fixed_size(int kind);
uint64_t floppy_tag_records(const aaruformat_context *ctx);
int32_t  floppy_tag_ensure_width(aaruformat_context *ctx, int kind, uint32_t width);
uint8_t *floppy_tag_slot(const aaruformat_context *ctx, int kind, uint64_t sector_address);
int32_t  floppy_tag_write(aaruformat_context *ctx, int kind, uint64_t sector_address, const uint8_t *data,
                          uint32_t length);
int32_t  floppy_tag_read(const aaruformat_context *ctx, int kind, uint64_t sector_address, uint8_t *buffer,
                         uint32_t *length);
bool     floppy_tag_load(aaruformat_context *ctx, int kind, const BlockHeader *header, uint8_t *data);
void     free_floppy_tags(aaruformat_context *ctx);
bool                  is_bluray_media(uint32_t media_type);
int32_t               apple_tag_type(const aaruformat_context *ctx);
uint32_t              apple_tag_size(const aaruformat_context *ctx);
int32_t               apple_tag_type_from_data_type(uint16_t data_type);
uint16_t              apple_tag_data_type(int32_t type);
int32_t      aaruf_close_current_block(aaruformat_context *ctx);
int32_t      aaruf_finalize_write(aaruformat_context *ctx);
int          compare_extents(const void *a, const void *b);
uint32_t     header_biggest_sector_size(const AaruHeaderV2 *header);
void         set_header_biggest_sector_size(AaruHeaderV2 *header, uint32_t size);
void         generate_random_bytes(uint8_t *buffer, size_t length);

#endif  // LIBAARUFORMAT_INTERNAL_H
