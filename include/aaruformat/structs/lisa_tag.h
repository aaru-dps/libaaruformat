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
 * @file lisa_tag.h
 * @brief Structure definitions and conversion/serialization function declarations for Lisa family disk tags.
 *
 * Provides compact C representations for on-disk tag metadata used by Sony, Profile, Widget and Priam storage devices
 * in the Apple Lisa ecosystem. See lisa_tag.c for detailed description of field semantics and conversion rules.
 */

#ifndef LIBAARUFORMAT_LISA_TAG_H
#define LIBAARUFORMAT_LISA_TAG_H

#include <stdint.h>

#pragma pack(push, 1)

typedef struct sony_tag
{
    uint16_t version;       ///< 0x00, Lisa OS version number
    uint8_t  kind     : 2;  ///< 0x02 bits 7 to 6, kind of info in this block
    uint8_t  reserved : 6;  ///< 0x02 bits 5 to 0, reserved
    uint8_t  volume;        ///< 0x03, disk volume number
    int16_t  file_id;       ///< 0x04, file ID
    uint16_t rel_page;      ///< 0x06, relative page number
    uint16_t next_block;    ///< 0x08, next block, 0x7FF if it's last block, 0x8000 set if block is valid
    uint16_t prev_block;    ///< 0x0A, previous block, 0x7FF if it's first block
} sony_tag;

typedef struct profile_tag
{
    uint16_t version;          ///< 0x00, Lisa OS version number
    uint8_t  kind     : 2;     ///< 0x02 bits 7 to 6, kind of info in this block
    uint8_t  reserved : 6;     ///< 0x02 bits 5 to 0, reserved
    uint8_t  volume;           ///< 0x03, disk volume number
    int16_t  file_id;          ///< 0x04, file ID
    uint8_t  valid_chk  : 1;   ///< 0x06 bit 7, checksum valid?
    uint16_t used_bytes : 15;  ///< 0x06 bits 6 to 0, used bytes in block
    uint32_t abs_page;         ///< 0x08, 3 bytes, absolute page number
    uint8_t  checksum;         ///< 0x0B, checksum of data
    uint16_t rel_page;         ///< 0x0C, relative page number
    uint32_t next_block;       ///< 0x0E, 3 bytes, next block, 0xFFFFFF if it's last block
    uint32_t prev_block;       ///< 0x11, 3 bytes, previous block, 0xFFFFFF if it's first block
} profile_tag;

typedef struct priam_tag
{
    uint16_t version;          ///< 0x00, Lisa OS version number
    uint8_t  kind     : 2;     ///< 0x02 bits 7 to 6, kind of info in this block
    uint8_t  reserved : 6;     ///< 0x02 bits 5 to 0, reserved
    uint8_t  volume;           ///< 0x03, disk volume number
    int16_t  file_id;          ///< 0x04, file ID
    uint8_t  valid_chk  : 1;   ///< 0x06 bit 7, checksum valid?
    uint16_t used_bytes : 15;  ///< 0x06 bits 6 to 0, used bytes in block
    uint32_t abs_page;         ///< 0x08, 3 bytes, absolute page number
    uint8_t  checksum;         ///< 0x0B, checksum of data
    uint16_t rel_page;         ///< 0x0C, relative page number
    uint32_t next_block;       ///< 0x0E, 3 bytes, next block, 0xFFFFFF if it's last block
    uint32_t prev_block;       ///< 0x11, 3 bytes, previous block, 0xFFFFFF if it's first block
    uint32_t disk_size;        ///< 0x14, disk size
} priam_tag;

/**
 * Header of a Widget block, 20 bytes, as the Lisa OS Widget driver (PROFILEASM's WR_WHDR and RD_WHDR) writes and reads
 * it after the 512 data bytes. It carries the fields of the Profile tag in another order, with 3-byte relative pages,
 * the volume after the links and, last, the checksum of the whole block.
 */
typedef struct widget_tag
{
    uint8_t  flags;            ///< 0x00 bits 7 to 4, flags: bits 7 to 4 of the third byte of the OS's header
    uint16_t version;          ///< 0x00 bits 3 to 0 and 0x01, Lisa OS version number, 12 bits
    int16_t  file_id;          ///< 0x02, file ID
    uint8_t  valid_chk  : 1;   ///< 0x04 bit 7, checksum present?
    uint16_t used_bytes : 15;  ///< 0x04 bits 6 to 0, used bytes in block
    uint32_t abs_page;         ///< 0x06, 3 bytes, absolute page number
    uint32_t rel_page;         ///< 0x09, 3 bytes, relative page number
    uint32_t next_block;       ///< 0x0C, 3 bytes, next block, 0xFFFFFF if it's last block
    uint32_t prev_block;       ///< 0x0F, 3 bytes, previous block, 0xFFFFFF if it's first block
    uint8_t  volume;           ///< 0x12, disk volume number
    uint8_t  checksum;         ///< 0x13, exclusive or of the 512 data bytes and the 19 bytes before it
} widget_tag;

#pragma pack(pop)

sony_tag    bytes_to_sony_tag(const uint8_t *bytes);
profile_tag bytes_to_profile_tag(const uint8_t *bytes);
priam_tag   bytes_to_priam_tag(const uint8_t *bytes);
widget_tag  bytes_to_widget_tag(const uint8_t *bytes);
uint8_t    *sony_tag_to_bytes(sony_tag tag);
uint8_t    *profile_tag_to_bytes(profile_tag tag);
uint8_t    *priam_tag_to_bytes(priam_tag tag);
uint8_t    *widget_tag_to_bytes(widget_tag tag);

profile_tag sony_tag_to_profile(sony_tag tag);
profile_tag priam_tag_to_profile(priam_tag tag);
priam_tag   sony_tag_to_priam(sony_tag tag);
priam_tag   profile_tag_to_priam(profile_tag tag);
sony_tag    profile_tag_to_sony(profile_tag tag);
sony_tag    priam_tag_to_sony(priam_tag tag);
widget_tag  profile_tag_to_widget(profile_tag tag);
profile_tag widget_tag_to_profile(widget_tag tag);

/* Size in bytes of a tag of the given SectorTagType: 12 (Sony), 20 (Profile, Widget) or 24 (Priam); 0 for others */
uint32_t lisa_tag_size(int32_t type);

/* Converts a tag between the given SectorTagTypes (Sony, Profile, Widget or Priam); 0 on success */
int lisa_tag_convert(const uint8_t *src, int32_t src_type, uint8_t *dst, int32_t dst_type);

#endif  // LIBAARUFORMAT_LISA_TAG_H
