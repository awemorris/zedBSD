/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Parsers for the MT792x firmware files.
 *
 * A chip runs two files: the ROM patch, a big-endian header followed by a
 * table of sections, and the RAM image (the WM firmware), whose region table
 * and trailer sit at the end of the file.  The RAM image also carries a
 * release-information block (the firmware's feature byte) and, in a region
 * that is not downloaded, the CLC tables of transmit power rules per
 * country.  These functions only describe the files: offsets and lengths
 * into the caller's bytes, which must outlive the descriptions.  Pure.
 */

#ifndef KERN_DRIVERS_MT792X_FWFILE_H
#define KERN_DRIVERS_MT792X_FWFILE_H

#include <stddef.h>
#include <stdint.h>

#include "mt792x-devices.h"

/* The most sections a patch, and regions a RAM image, may have. */
#define MT792X_PATCH_SECTION_MAX 8U
#define MT792X_RAM_REGION_MAX 16U

/*
 * The feature bit of a firmware that runs channel contexts itself (it
 * grants remain-on-channel for a join); without it the host tunes the
 * channel.
 *
 * Value referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/mt792x.h
 * (MT792x_FW_CAP_CNM).
 */
#define MT792X_FW_FEATURE_CHANNEL_CONTEXT 0x80U

/* The CLC table index of the transmit power rules (filtered by HW type). */
#define MT792X_CLC_TABLE_POWER 0U

/* Which start command opens the download of one section. */
enum mt792x_download_start {
	MT792X_DOWNLOAD_PATCH_START = 1,
	MT792X_DOWNLOAD_TARGET_ADDRESS = 2
};

/* One section of the patch to send: bytes [offset, offset + length). */
struct mt792x_patch_section {
	uint32_t address;
	uint32_t length;
	uint32_t mode;
	size_t offset;
};

/* What drv_mt792x_fwfile_patch_parse() learned from a patch file. */
struct mt792x_patch_info {
	char build_date[17];
	char platform[5];
	uint32_t hw_sw_version;
	uint32_t patch_version;
	uint32_t section_count;
	struct mt792x_patch_section sections[MT792X_PATCH_SECTION_MAX];
};

/*
 * One region of the RAM image.
 *
 * download is 0 for a region the chip must not receive (the NON_DL feature
 * bit); such regions still occupy their bytes in the file.
 */
struct mt792x_ram_region {
	uint32_t address;
	uint32_t length;
	uint32_t mode;
	size_t offset;
	uint8_t feature_set;
	uint8_t type;
	uint8_t download;
	uint8_t reserved;
};

/* What drv_mt792x_fwfile_ram_parse() learned from a RAM image. */
struct mt792x_ram_info {
	char version[11];
	char build_date[16];
	uint8_t chip_id;
	uint8_t eco_code;
	uint8_t has_override;
	uint8_t has_features;
	uint8_t features;
	uint8_t has_clc;
	uint8_t reserved[2];
	uint32_t override_address;
	uint32_t region_count;
	struct mt792x_ram_region regions[MT792X_RAM_REGION_MAX];
	size_t clc_offset;
	size_t clc_length;
};

/*
 * One CLC table inside the CLC region: bytes [offset, offset + length).
 * index, version, country_count and type are header bytes 4, 5, 6 and 7;
 * segment_count is header byte 8 (connac3 tables of type 0 only: the number
 * of 16-byte segment descriptors after the header).
 * drv_mt792x_fwfile_clc_next() writes every field for every table of both
 * generations (segment_count copied, reserved zero); the connac3 functions
 * below use segment_count.
 */
struct mt792x_clc_table {
	uint8_t index;
	uint8_t version;
	uint8_t country_count;
	uint8_t type;
	size_t offset;
	size_t length;
	uint8_t segment_count;
	uint8_t reserved[3];
};

/* One country rule of a CLC table; its payload starts at data_offset. */
struct mt792x_clc_rule {
	char alpha2[2];
	uint8_t type[2];
	size_t data_offset;
	size_t data_length;
};

/*
 * Describes a ROM patch file.
 *
 * Checks: the header fits; the section count is 1..MT792X_PATCH_SECTION_MAX;
 * each section descriptor fits; each section's type field is the INFO type;
 * each section's bytes lie inside the file.  mode is computed from the
 * section's security word as drv_mt792x_fwfile_patch_mode() does.
 * gen selects nothing today (both generations share the format) but is
 * checked to be a known generation.
 *
 * Returns 0 with *info written; EINVAL for NULL arguments, an unknown gen or
 * any failed check.
 */
int drv_mt792x_fwfile_patch_parse(enum mt792x_gen gen, const uint8_t *bytes,
	size_t length, struct mt792x_patch_info *info);

/*
 * Describes a RAM image.
 *
 * The trailer is the last bytes of the file; the region descriptors sit
 * immediately before it, in file order.  Region bytes are laid out from
 * offset 0 in descriptor order (each region starts where the previous one
 * ended).  Checks: trailer and descriptors fit; region count 1..
 * MT792X_RAM_REGION_MAX; the sum of region lengths fits before the
 * descriptors.  The release block starts 16 bytes after the last region's
 * bytes: a 4-byte header {le16 length, u8 pad, u8 tag} whose length bounds
 * the entries, then entries of the same 4-byte header followed by length
 * data bytes and pad bytes.  The walk stops at the block's end, the file's
 * end or the descriptors.  In the FEATURE entry (tag 4) the data is
 * {u8 segment, u8 features, ...}: features is its second byte (an entry
 * shorter than 2 data bytes clears has_features).  The first region
 * whose feature set has NON_DL and whose type is the CLC type gives
 * clc_offset/clc_length.  An OVERRIDE_ADDR region gives override_address.
 * A malformed release block clears has_features but is not an error.
 *
 * Returns 0 with *info written; EINVAL for NULL arguments, unknown gen or a
 * failed check.
 */
int drv_mt792x_fwfile_ram_parse(enum mt792x_gen gen, const uint8_t *bytes,
	size_t length, struct mt792x_ram_info *info);

/*
 * The download mode word of a patch section, from its security word.
 *
 * Plain (or the all-ones "not supported" word): need-response only.  AES:
 * encrypt, the key index from the low bits, reset IV.  Scramble: encrypt,
 * encryption-mode select, reset IV.  An unknown type: need-response only.
 */
uint32_t drv_mt792x_fwfile_patch_mode(enum mt792x_gen gen, uint32_t security);

/*
 * The download mode word of a RAM region, from its feature set.
 */
uint32_t drv_mt792x_fwfile_ram_mode(enum mt792x_gen gen, uint8_t feature_set);

/*
 * Which start command a download at address uses.
 *
 * PATCH_START for 0x200000 and 0x900000 (and 0xe0002800 on connac3),
 * TARGET_ADDRESS otherwise.
 */
enum mt792x_download_start drv_mt792x_fwfile_download_start(enum mt792x_gen gen,
	uint32_t address);

/*
 * Walks the CLC tables of a RAM image's CLC region.
 *
 * *cursor starts at 0 (relative to info->clc_offset).  Each call describes
 * the table at the cursor and advances the cursor past it.  Returns 0 with
 * *table written; ENOENT when the cursor is at the end; EINVAL for NULL
 * arguments, a missing CLC region or a table whose length is shorter than
 * its header or runs past the region (the cursor is then not moved).
 */
int drv_mt792x_fwfile_clc_next(const uint8_t *bytes, size_t length,
	const struct mt792x_ram_info *info, size_t *cursor,
	struct mt792x_clc_table *table);

/*
 * Tests whether a CLC table applies to this module: a table whose index is
 * MT792X_CLC_TABLE_POWER applies only when bit 0 of its type (the
 * encapsulation bit) equals bit 0 of hw_type, the efuse byte read with
 * drv_mt792x_cmd_efuse_read_build(); every other table applies.  Returns
 * 1 or 0 (0 for NULL).
 */
int drv_mt792x_fwfile_clc_table_applies(const struct mt792x_clc_table *table,
	uint8_t hw_type);

/*
 * Finds the next rule of one country in a CLC table.
 *
 * *cursor starts at 0 (relative to the table's payload, after its 16-byte
 * header) and is advanced past each rule returned, so repeated calls return
 * every matching rule.  Rules are walked while more than 16 bytes remain
 * (the reference driver's bound); a rule whose payload runs past the table
 * ends the walk.  Returns 0 with *rule written; ENOENT when no further rule
 * matches; EINVAL for NULL arguments.
 */
int drv_mt792x_fwfile_clc_rule_next(const uint8_t *bytes, size_t length,
	const struct mt792x_clc_table *table, const char alpha2[2],
	size_t *cursor, struct mt792x_clc_rule *rule);

/*
 * The connac3 CLC tables: index 0 and 1 carry power rules (the module's
 * variant is in bits 1:0 of their type byte), index 2 is the EHT control
 * table this driver does not send (it runs no EHT).
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/mt792x.h
 * (MT792x_CLC_POWER, MT792x_CLC_POWER_EXT, MT792x_CLC_BE_CTRL) and
 * mt7925/mt7925.h (MT_EE_HW_TYPE_ENCAP).
 */
#define MT792X_CLC3_TABLE_POWER 0U
#define MT792X_CLC3_TABLE_POWER_EXT 1U
#define MT792X_CLC3_TABLE_EHT_CONTROL 2U
#define MT792X_CLC3_VARIANT_MASK 0x03U

/*
 * Tests whether a connac3 CLC table is to be sent: index 0 or 1 and bits
 * 1:0 of its type byte equal bits 1:0 of hw_type (the efuse byte at
 * MT792X_EFUSE_HW_TYPE_CONNAC3).  Index 2 and higher: 0.  Returns 1 or 0
 * (0 for NULL).
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/mcu.c (mt7925_load_clc, mt7925_mcu_set_clc).
 */
int drv_mt792x_fwfile_clc3_table_applies(const struct mt792x_clc_table *table,
	uint8_t hw_type);

/*
 * Finds the next rule of one country in a connac3 CLC table and the
 * segment that holds its payload.
 *
 * Layout (offsets from the table's start): the 16-byte header; then
 * segment_count segment descriptors of 16 bytes {u8 index, 3 reserved,
 * le32 offset, le32 length, 4 reserved}; then the rules, 8 bytes each
 * {alpha2[2], type[2], u8 segment number (1-based), u8 flag, 2 reserved},
 * running up to the payload offset of segment descriptor 0 (rules end
 * where the first segment's payload begins).  A segment's offset is from
 * the end of the 16-byte header.  *cursor starts at 0 (counts rules) and
 * is advanced past each rule returned.  rule->data_offset and
 * data_length locate the segment's payload in bytes (absolute file
 * offsets, like drv_mt792x_fwfile_clc_rule_next()).  A rule whose segment
 * number is 0 or above segment_count, or whose segment runs past the
 * table, is skipped.  A table with segment_count 0 has no rules (ENOENT:
 * there is no segment descriptor 0 to end them).  Returns 0 with *rule
 * written; ENOENT when no further rule matches; EINVAL for NULL arguments
 * or a table too short for its segment descriptors (cursor not moved).
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/mt7925.h (struct mt7925_clc, struct mt7925_clc_type0,
 * struct mt7925_clc_segment, struct mt7925_clc_rule) and mt7925/mcu.c
 * (__mt7925_mcu_set_clc).
 */
int drv_mt792x_fwfile_clc3_rule_next(const uint8_t *bytes, size_t length,
	const struct mt792x_clc_table *table, const char alpha2[2],
	size_t *cursor, struct mt792x_clc_rule *rule);

#endif
