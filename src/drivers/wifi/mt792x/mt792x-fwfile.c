/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x firmware file parsers.
 *
 * Declared in mt792x-fwfile.h.  Two file formats are read here.
 *
 * The ROM patch starts with a 96-byte big-endian header, then one 64-byte
 * descriptor per section; each descriptor says where the section's bytes lie
 * in the file and where in the chip they go.
 *
 * The RAM image holds its region bytes back to back from offset 0, then a
 * 16-byte gap, a release-information block, and at the end the region
 * descriptors (40 bytes each, in region order) followed by a 36-byte trailer.
 * Everything in it is little-endian.  A region the chip must not receive
 * (the CLC tables of transmit power rules) occupies its bytes like any other.
 *
 * Every offset the parsers hand back lies inside the caller's bytes, and no
 * parser reads outside them: each length from the file is checked against
 * what remains before it is used.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include "mt792x-bytes.h"
#include "mt792x-fwfile.h"

/*
 * The shape of a ROM patch file.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/mt76_connac_mcu.h
 * (patch header and patch section layouts: 96-byte header, 64-byte section
 * descriptor, section count at header offset 44).
 */
#define PATCH_HEADER_SIZE 96U
#define PATCH_SECTION_SIZE 64U
#define PATCH_BUILD_DATE_OFFSET 0U
#define PATCH_BUILD_DATE_SIZE 16U
#define PATCH_PLATFORM_OFFSET 16U
#define PATCH_PLATFORM_SIZE 4U
#define PATCH_HW_SW_VERSION_OFFSET 20U
#define PATCH_VERSION_OFFSET 24U
#define PATCH_COUNT_OFFSET 44U

/*
 * The fields of one patch section descriptor.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/mt76_connac_mcu.h
 * (patch section layout: type, file offset, size, then the info of the chip
 * address, length and security word).
 */
#define PATCH_SECTION_TYPE_OFFSET 0U
#define PATCH_SECTION_FILE_OFFSET_OFFSET 4U
#define PATCH_SECTION_ADDRESS_OFFSET 12U
#define PATCH_SECTION_LENGTH_OFFSET 16U
#define PATCH_SECTION_SECURITY_OFFSET 20U

/*
 * The section type: its low 16 bits must say "info".
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/mt76_connac_mcu.h
 * (PATCH_SEC_TYPE_MASK, PATCH_SEC_TYPE_INFO).
 */
#define PATCH_SECTION_TYPE_MASK 0xffffU
#define PATCH_SECTION_TYPE_INFO 0x2U

/*
 * The security word of a patch section: the word that means "not supported",
 * the field that names the encryption type, and the low byte that is the key
 * index of the AES type.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/mt76_connac_mcu.h
 * (PATCH_SEC_NOT_SUPPORT, PATCH_SEC_ENC_TYPE_MASK, PATCH_SEC_ENC_TYPE_PLAIN,
 * PATCH_SEC_ENC_TYPE_AES, PATCH_SEC_ENC_TYPE_SCRAMBLE, PATCH_SEC_ENC_AES_KEY_MASK).
 */
#define SECURITY_NOT_SUPPORTED 0xffffffffU
#define SECURITY_TYPE_SHIFT 24U
#define SECURITY_TYPE_PLAIN 0x00U
#define SECURITY_TYPE_AES 0x01U
#define SECURITY_TYPE_SCRAMBLE 0x02U
#define SECURITY_AES_KEY_MASK 0xffU

/*
 * The bits of a download mode word.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/mt76_connac_mcu.h
 * (DL_MODE_ENCRYPT, DL_MODE_KEY_IDX, DL_MODE_RESET_SEC_IV,
 * DL_CONFIG_ENCRY_MODE_SEL, DL_MODE_NEED_RSP).
 */
#define DOWNLOAD_ENCRYPT 0x00000001U
#define DOWNLOAD_KEY_INDEX_MASK 0x00000006U
#define DOWNLOAD_KEY_INDEX_SHIFT 1U
#define DOWNLOAD_RESET_IV 0x00000008U
#define DOWNLOAD_ENCRYPTION_MODE_SELECT 0x00000040U
#define DOWNLOAD_NEED_RESPONSE 0x80000000U

/*
 * The shape of a RAM image's end: a 36-byte trailer, and before it the 40-byte
 * region descriptors.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/mt76_connac_mcu.h
 * (firmware trailer and firmware region layouts).
 */
#define RAM_TRAILER_SIZE 36U
#define RAM_TRAILER_CHIP_ID_OFFSET 0U
#define RAM_TRAILER_ECO_OFFSET 1U
#define RAM_TRAILER_COUNT_OFFSET 2U
#define RAM_TRAILER_VERSION_OFFSET 7U
#define RAM_TRAILER_VERSION_SIZE 10U
#define RAM_TRAILER_BUILD_DATE_OFFSET 17U
#define RAM_TRAILER_BUILD_DATE_SIZE 15U
#define RAM_REGION_SIZE 40U
#define RAM_REGION_ADDRESS_OFFSET 16U
#define RAM_REGION_LENGTH_OFFSET 20U
#define RAM_REGION_FEATURE_OFFSET 24U
#define RAM_REGION_TYPE_OFFSET 25U

/*
 * The feature set bits of a RAM region, and the region type of the CLC tables.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/mt76_connac_mcu.h
 * (FW_FEATURE_SET_ENCRYPT, FW_FEATURE_SET_KEY_IDX, FW_FEATURE_ENCRY_MODE,
 * FW_FEATURE_OVERRIDE_ADDR, FW_FEATURE_NON_DL, FW_TYPE_CLC).
 */
#define FEATURE_ENCRYPT 0x01U
#define FEATURE_KEY_INDEX_MASK 0x06U
#define FEATURE_KEY_INDEX_SHIFT 1U
#define FEATURE_ENCRYPTION_MODE 0x10U
#define FEATURE_OVERRIDE_ADDRESS 0x20U
#define FEATURE_NOT_DOWNLOADED 0x40U
#define REGION_TYPE_CLC 2U

/*
 * The release-information block: it starts 16 bytes after the last region's
 * bytes, with a 4-byte header {le16 length, u8 pad, u8 tag}; its entries have
 * the same header.  The length of the block header counts the bytes after
 * that header; the length of an entry counts its data bytes (not its header
 * and not its pad).  The entry with the feature tag holds {u8 segment,
 * u8 features}.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/mt792x_core.c
 * (the walk over the release information) and mt792x.h (release header
 * layout, MT792x_FW_TAG_FEATURE).
 */
#define RELEASE_GAP 16U
#define RELEASE_HEADER_SIZE 4U
#define RELEASE_TAG_OFFSET 3U
#define RELEASE_PAD_OFFSET 2U
#define RELEASE_TAG_FEATURE 4U
#define RELEASE_FEATURE_MIN_DATA 2U

/*
 * The shape of a CLC table and of a country rule inside it.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/mt7921/mt7921.h
 * (CLC table header: le32 length, index, version, country count, type, 8
 * reserved bytes; rule header: alpha2, type, le16 data length) and
 * mt7921/mcu.c (the power table's type bit 0 is the encapsulation bit; rules
 * are walked while more than 16 bytes remain).
 */
#define CLC_HEADER_SIZE 16U
#define CLC_LENGTH_OFFSET 0U
#define CLC_INDEX_OFFSET 4U
#define CLC_VERSION_OFFSET 5U
#define CLC_COUNTRY_COUNT_OFFSET 6U
#define CLC_TYPE_OFFSET 7U
#define CLC_ENCAPSULATION_BIT 0x01U
#define CLC_RULE_HEADER_SIZE 6U
#define CLC_RULE_TYPE_OFFSET 2U
#define CLC_RULE_LENGTH_OFFSET 4U
#define CLC_RULE_WALK_FLOOR 16U
#define CLC_SEGMENT_COUNT_OFFSET 8U

/*
 * The shape of the segment descriptors and rules of a connac3 CLC table.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/mt7925/
 * mt7925.h (struct mt7925_clc_segment: index, 3 reserved, le32 offset, le32
 * length, 4 reserved; struct mt7925_clc_rule: alpha2, type, segment number,
 * flag, 2 reserved).
 */
#define CLC3_SEGMENT_SIZE 16U
#define CLC3_SEGMENT_OFFSET 4U
#define CLC3_SEGMENT_LENGTH 8U
#define CLC3_RULE_SIZE 8U
#define CLC3_RULE_TYPE_OFFSET 2U
#define CLC3_RULE_SEGMENT_OFFSET 4U

/*
 * The addresses that open a download with the patch start command, and the
 * one more address that does on the newer generation.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/mt76_connac_mcu.c
 * (the choice of the start command by address, MCU_PATCH_ADDRESS).
 */
#define START_ADDRESS_PATCH_ROM 0x200000U
#define START_ADDRESS_PATCH_RAM 0x900000U
#define START_ADDRESS_PATCH_CONNAC3 0xe0002800U

static int fwfile_gen_known(enum mt792x_gen gen);
static void fwfile_zero(void *memory, size_t length);
static void fwfile_text_copy(char *destination, size_t capacity, const uint8_t *source, size_t source_length);
static int patch_section_read(const uint8_t *bytes, size_t length, enum mt792x_gen gen, uint32_t index, struct mt792x_patch_section *section);
static int ram_region_read(const uint8_t *bytes, size_t descriptor_offset, enum mt792x_gen gen, uint32_t index, uint64_t data_offset, struct mt792x_ram_region *region);
static int release_walk(const uint8_t *bytes, uint64_t start, size_t limit, uint8_t *features);

/*
 * Describes a ROM patch file.
 *
 * It checks the header and every section against the file's size first and
 * writes the description only when all of them hold.
 */
int
drv_mt792x_fwfile_patch_parse(
	enum mt792x_gen gen,
	const uint8_t *bytes,
	size_t length,
	struct mt792x_patch_info *info)
{
	struct mt792x_patch_section sections[MT792X_PATCH_SECTION_MAX];
	uint64_t table_end;
	uint32_t count;
	uint32_t index;
	int known;
	int error;

	/* Refuses missing arguments. */
	if (bytes == NULL)
		return EINVAL;
	if (info == NULL)
		return EINVAL;

	/* Refuses a generation this driver does not know. */
	known = fwfile_gen_known(gen);
	if (known == 0)
		return EINVAL;

	/* Refuses a file too short for the header. */
	if (length < PATCH_HEADER_SIZE)
		return EINVAL;

	/* Reads how many sections the file says it has and bounds it. */
	count = mt792x_be32_load(bytes + PATCH_COUNT_OFFSET);
	if (count < 1U)
		return EINVAL;
	if (count > MT792X_PATCH_SECTION_MAX)
		return EINVAL;

	/* Refuses a file too short for all the section descriptors. */
	table_end = (uint64_t)PATCH_HEADER_SIZE + (uint64_t)count * PATCH_SECTION_SIZE;
	if (table_end > (uint64_t)length)
		return EINVAL;

	/* Reads and checks every section before anything is written out. */
	for (index = 0; index < count; index++) {
		error = patch_section_read(bytes, length, gen, index, &sections[index]);
		if (error != 0)
			return error;
	}

	/* Clears the description so the unused sections read as zero. */
	fwfile_zero(info, sizeof(*info));

	/* Copies the header's identification and versions. */
	fwfile_text_copy(info->build_date, sizeof(info->build_date),
			 bytes + PATCH_BUILD_DATE_OFFSET, PATCH_BUILD_DATE_SIZE);
	fwfile_text_copy(info->platform, sizeof(info->platform),
			 bytes + PATCH_PLATFORM_OFFSET, PATCH_PLATFORM_SIZE);
	info->hw_sw_version = mt792x_be32_load(bytes + PATCH_HW_SW_VERSION_OFFSET);
	info->patch_version = mt792x_be32_load(bytes + PATCH_VERSION_OFFSET);
	info->section_count = count;

	/* Copies the checked sections. */
	for (index = 0; index < count; index++)
		info->sections[index] = sections[index];

	/* Succeeded: info describes the patch. */
	return 0;
}

/*
 * Describes a RAM image.
 *
 * It finds the descriptors from the end of the file, checks that the regions
 * fit in front of them, then reads the regions and the release information.
 */
int
drv_mt792x_fwfile_ram_parse(
	enum mt792x_gen gen,
	const uint8_t *bytes,
	size_t length,
	struct mt792x_ram_info *info)
{
	const uint8_t *trailer;
	uint64_t data_total;
	uint64_t data_offset;
	size_t descriptors_size;
	size_t descriptor_start;
	uint32_t count;
	uint32_t index;
	uint32_t region_length;
	uint8_t features;
	int known;
	int error;
	int found;

	/* Refuses missing arguments. */
	if (bytes == NULL)
		return EINVAL;
	if (info == NULL)
		return EINVAL;

	/* Refuses a generation this driver does not know. */
	known = fwfile_gen_known(gen);
	if (known == 0)
		return EINVAL;

	/* Refuses a file too short for the trailer. */
	if (length < RAM_TRAILER_SIZE)
		return EINVAL;

	/* Reads the region count from the trailer and bounds it. */
	trailer = bytes + (length - RAM_TRAILER_SIZE);
	count = trailer[RAM_TRAILER_COUNT_OFFSET];
	if (count < 1U)
		return EINVAL;
	if (count > MT792X_RAM_REGION_MAX)
		return EINVAL;

	/* Refuses a file too short for all the region descriptors. */
	descriptors_size = (size_t)count * RAM_REGION_SIZE;
	if (descriptors_size > length - RAM_TRAILER_SIZE)
		return EINVAL;
	descriptor_start = length - RAM_TRAILER_SIZE - descriptors_size;

	/* Adds up the region lengths and refuses regions that overrun the descriptors. */
	data_total = 0;
	for (index = 0; index < count; index++) {
		region_length = mt792x_le32_load(bytes + descriptor_start +
						 (size_t)index * RAM_REGION_SIZE +
						 RAM_REGION_LENGTH_OFFSET);
		data_total += region_length;
		if (data_total > (uint64_t)descriptor_start)
			return EINVAL;
	}

	/* Clears the description so the unused regions read as zero. */
	fwfile_zero(info, sizeof(*info));

	/* Copies the trailer's identification. */
	info->chip_id = trailer[RAM_TRAILER_CHIP_ID_OFFSET];
	info->eco_code = trailer[RAM_TRAILER_ECO_OFFSET];
	fwfile_text_copy(info->version, sizeof(info->version),
			 trailer + RAM_TRAILER_VERSION_OFFSET, RAM_TRAILER_VERSION_SIZE);
	fwfile_text_copy(info->build_date, sizeof(info->build_date),
			 trailer + RAM_TRAILER_BUILD_DATE_OFFSET, RAM_TRAILER_BUILD_DATE_SIZE);
	info->region_count = count;

	/*
	 * Reads each region, which starts where the previous one ended, and
	 * notes the override address and the CLC region on the way.
	 */
	data_offset = 0;
	for (index = 0; index < count; index++) {
		error = ram_region_read(bytes, descriptor_start, gen, index, data_offset, &info->regions[index]);
		if (error != 0)
			return error;
		data_offset += info->regions[index].length;

		/* Takes the address of a region that asks to override the entry point. */
		if (info->regions[index].download != 0 &&
		    (info->regions[index].feature_set & FEATURE_OVERRIDE_ADDRESS) != 0 &&
		    info->regions[index].address != 0) {
			info->has_override = 1;
			info->override_address = info->regions[index].address;
		}

		/* Takes the first region that carries the CLC tables and is not downloaded. */
		if (info->has_clc == 0 &&
		    info->regions[index].download == 0 &&
		    info->regions[index].type == REGION_TYPE_CLC) {
			info->has_clc = 1;
			info->clc_offset = info->regions[index].offset;
			info->clc_length = info->regions[index].length;
		}
	}

	/* Looks for the feature byte in the release information after the regions. */
	found = release_walk(bytes, data_total + RELEASE_GAP, descriptor_start, &features);
	if (found != 0) {
		info->has_features = 1;
		info->features = features;
	}

	/* Succeeded: info describes the image. */
	return 0;
}

/*
 * Computes the download mode word of a patch section.
 *
 * Plain sections and the "not supported" word ask for a response only; an
 * AES section also encrypts with its key index; a scrambled section encrypts
 * with the alternate mode.
 */
uint32_t
drv_mt792x_fwfile_patch_mode(
	enum mt792x_gen gen,
	uint32_t security)
{
	uint32_t mode;
	uint32_t type;
	uint32_t key;
	int known;

	/* Every download asks the chip to answer. */
	mode = DOWNLOAD_NEED_RESPONSE;

	/* Leaves an unknown generation without encryption. */
	known = fwfile_gen_known(gen);
	if (known == 0)
		return mode;

	/* Leaves a section that says its security is not supported without encryption. */
	if (security == SECURITY_NOT_SUPPORTED)
		return mode;

	/* Picks the encryption by the type in the top byte. */
	type = security >> SECURITY_TYPE_SHIFT;
	if (type == SECURITY_TYPE_AES) {
		/* AES encrypts with the key named in the low byte and restarts the IV. */
		key = (security & SECURITY_AES_KEY_MASK) << DOWNLOAD_KEY_INDEX_SHIFT;
		mode |= DOWNLOAD_ENCRYPT;
		mode |= key & DOWNLOAD_KEY_INDEX_MASK;
		mode |= DOWNLOAD_RESET_IV;
	} else if (type == SECURITY_TYPE_SCRAMBLE) {
		/* Scrambling encrypts with the selected encryption mode and restarts the IV. */
		mode |= DOWNLOAD_ENCRYPT;
		mode |= DOWNLOAD_ENCRYPTION_MODE_SELECT;
		mode |= DOWNLOAD_RESET_IV;
	}

	/* Reports the mode; plain and unknown types stay need-response only. */
	return mode;
}

/*
 * Computes the download mode word of a RAM region.
 *
 * The encrypt bit brings the IV restart with it; the key index is copied; the
 * encryption mode select exists on both known generations.
 */
uint32_t
drv_mt792x_fwfile_ram_mode(
	enum mt792x_gen gen,
	uint8_t feature_set)
{
	uint32_t mode;
	uint32_t key;
	int known;

	/* Every download asks the chip to answer. */
	mode = DOWNLOAD_NEED_RESPONSE;

	/* An encrypted region encrypts and restarts the IV. */
	if ((feature_set & FEATURE_ENCRYPT) != 0) {
		mode |= DOWNLOAD_ENCRYPT;
		mode |= DOWNLOAD_RESET_IV;
	}

	/* Only the known generations understand the alternate encryption mode. */
	known = fwfile_gen_known(gen);
	if (known != 0) {
		if ((feature_set & FEATURE_ENCRYPTION_MODE) != 0)
			mode |= DOWNLOAD_ENCRYPTION_MODE_SELECT;
	}

	/* Copies the key index into its place in the mode word. */
	key = (uint32_t)(feature_set & FEATURE_KEY_INDEX_MASK) >> FEATURE_KEY_INDEX_SHIFT;
	mode |= key << DOWNLOAD_KEY_INDEX_SHIFT;

	/* Reports the mode. */
	return mode;
}

/*
 * Chooses the command that opens a download at an address.
 *
 * The addresses of the ROM and RAM patch areas start a patch; the newer
 * generation has one more.  Every other address is a plain target address.
 */
enum mt792x_download_start
drv_mt792x_fwfile_download_start(
	enum mt792x_gen gen,
	uint32_t address)
{
	/* The patch area of the ROM starts a patch on every generation. */
	if (address == START_ADDRESS_PATCH_ROM)
		return MT792X_DOWNLOAD_PATCH_START;

	/* The patch area of the RAM starts a patch on every generation. */
	if (address == START_ADDRESS_PATCH_RAM)
		return MT792X_DOWNLOAD_PATCH_START;

	/* The newer generation has a third patch area. */
	if (gen == MT792X_GEN_CONNAC3 && address == START_ADDRESS_PATCH_CONNAC3)
		return MT792X_DOWNLOAD_PATCH_START;

	/* Reports a plain download to a target address. */
	return MT792X_DOWNLOAD_TARGET_ADDRESS;
}

/*
 * Describes the next CLC table of a RAM image.
 *
 * The cursor is the table's offset from the start of the CLC region; it moves
 * past a table only when that table is whole.
 */
int
drv_mt792x_fwfile_clc_next(
	const uint8_t *bytes,
	size_t length,
	const struct mt792x_ram_info *info,
	size_t *cursor,
	struct mt792x_clc_table *table)
{
	const uint8_t *header;
	uint64_t region_end;
	size_t remaining;
	size_t table_length;
	size_t table_offset;

	/* Refuses missing arguments. */
	if (bytes == NULL)
		return EINVAL;
	if (info == NULL)
		return EINVAL;
	if (cursor == NULL)
		return EINVAL;
	if (table == NULL)
		return EINVAL;

	/* Refuses an image without a CLC region. */
	if (info->has_clc == 0)
		return EINVAL;

	/* Refuses a CLC region that does not lie inside the file. */
	region_end = (uint64_t)info->clc_offset + (uint64_t)info->clc_length;
	if (region_end > (uint64_t)length)
		return EINVAL;

	/* Reports that the cursor has passed the last table. */
	if (*cursor >= info->clc_length)
		return ENOENT;

	/* Refuses a rest too short for a table header. */
	remaining = info->clc_length - *cursor;
	if (remaining < CLC_HEADER_SIZE)
		return EINVAL;

	/* Reads the table's length and refuses one that cannot hold its header or runs past the region. */
	table_offset = info->clc_offset + *cursor;
	header = bytes + table_offset;
	table_length = mt792x_le32_load(header + CLC_LENGTH_OFFSET);
	if (table_length < CLC_HEADER_SIZE)
		return EINVAL;
	if (table_length > remaining)
		return EINVAL;

	/* Describes the table. */
	table->index = header[CLC_INDEX_OFFSET];
	table->version = header[CLC_VERSION_OFFSET];
	table->country_count = header[CLC_COUNTRY_COUNT_OFFSET];
	table->type = header[CLC_TYPE_OFFSET];
	table->offset = table_offset;
	table->length = table_length;
	table->segment_count = header[CLC_SEGMENT_COUNT_OFFSET];
	table->reserved[0] = 0U;
	table->reserved[1] = 0U;
	table->reserved[2] = 0U;

	/* Moves the cursor past the table. */
	*cursor += table_length;

	/* Succeeded: table describes the table at the old cursor. */
	return 0;
}

/*
 * Tells whether a CLC table applies to this module.
 *
 * Only the power table is picky: its encapsulation bit must equal the one
 * the module's efuse reports.
 */
int
drv_mt792x_fwfile_clc_table_applies(
	const struct mt792x_clc_table *table,
	uint8_t hw_type)
{
	uint8_t table_bit;
	uint8_t module_bit;

	/* Reports that a missing table applies to nothing. */
	if (table == NULL)
		return 0;

	/* Every table except the power table applies to every module. */
	if (table->index != MT792X_CLC_TABLE_POWER)
		return 1;

	/* Compares the encapsulation bit of the table with the module's. */
	table_bit = (uint8_t)(table->type & CLC_ENCAPSULATION_BIT);
	module_bit = (uint8_t)(hw_type & CLC_ENCAPSULATION_BIT);
	if (table_bit != module_bit)
		return 0;

	/* Reports that the power table matches the module. */
	return 1;
}

/*
 * Finds the next rule of one country in a CLC table.
 *
 * Rules that do not match the country are skipped; the cursor moves past
 * every rule the walk passes so a repeated call continues after the last
 * match.
 */
int
drv_mt792x_fwfile_clc_rule_next(
	const uint8_t *bytes,
	size_t length,
	const struct mt792x_clc_table *table,
	const char alpha2[2],
	size_t *cursor,
	struct mt792x_clc_rule *rule)
{
	const uint8_t *entry;
	uint64_t table_end;
	size_t payload_length;
	size_t payload_offset;
	size_t remaining;
	size_t entry_offset;
	size_t data_length;
	size_t step;

	/* Refuses missing arguments. */
	if (bytes == NULL)
		return EINVAL;
	if (table == NULL)
		return EINVAL;
	if (alpha2 == NULL)
		return EINVAL;
	if (cursor == NULL)
		return EINVAL;
	if (rule == NULL)
		return EINVAL;

	/* Refuses a table that cannot hold its header or does not lie inside the file. */
	if (table->length < CLC_HEADER_SIZE)
		return EINVAL;
	table_end = (uint64_t)table->offset + (uint64_t)table->length;
	if (table_end > (uint64_t)length)
		return EINVAL;

	/* Finds the payload, which follows the table header. */
	payload_length = table->length - CLC_HEADER_SIZE;
	payload_offset = table->offset + CLC_HEADER_SIZE;

	/* Walks the rules from the cursor while more than the walk floor remains. */
	while (*cursor < payload_length &&
	       payload_length - *cursor > CLC_RULE_WALK_FLOOR) {
		remaining = payload_length - *cursor;
		entry_offset = payload_offset + *cursor;
		entry = bytes + entry_offset;
		data_length = mt792x_le16_load(entry + CLC_RULE_LENGTH_OFFSET);
		step = data_length + CLC_RULE_HEADER_SIZE;

		/* Ends the walk at a rule whose data runs past the table. */
		if (remaining < step)
			break;

		/* Moves the cursor past this rule whether or not it matches. */
		*cursor += step;

		/* Skips a rule of another country. */
		if (entry[0] != (uint8_t)alpha2[0])
			continue;
		if (entry[1] != (uint8_t)alpha2[1])
			continue;

		/* Describes the matching rule. */
		rule->alpha2[0] = (char)entry[0];
		rule->alpha2[1] = (char)entry[1];
		rule->type[0] = entry[CLC_RULE_TYPE_OFFSET];
		rule->type[1] = entry[CLC_RULE_TYPE_OFFSET + 1U];
		rule->data_offset = entry_offset + CLC_RULE_HEADER_SIZE;
		rule->data_length = data_length;

		/* Succeeded: rule is the next rule of the country. */
		return 0;
	}

	/* Reports that no further rule matches. */
	return ENOENT;
}

/* Tells whether a generation is one this driver knows. */
static int
fwfile_gen_known(
	enum mt792x_gen gen)
{
	/* The older generation. */
	if (gen == MT792X_GEN_CONNAC2)
		return 1;

	/* The newer generation. */
	if (gen == MT792X_GEN_CONNAC3)
		return 1;

	/* Reports a generation that is not known. */
	return 0;
}

/* Writes zero over a block of memory. */
static void
fwfile_zero(
	void *memory,
	size_t length)
{
	uint8_t *bytes;
	size_t index;

	/* Writes a zero over every byte. */
	bytes = (uint8_t *)memory;
	for (index = 0; index < length; index++)
		bytes[index] = 0;
}

/*
 * Copies a fixed-width text field into a string.
 *
 * The copy stops at the first zero byte or at the field's end, and the rest
 * of the destination is zero so it always ends with a terminator.
 */
static void
fwfile_text_copy(
	char *destination,
	size_t capacity,
	const uint8_t *source,
	size_t source_length)
{
	size_t index;
	size_t copied;

	/* Starts from an all-zero destination. */
	for (index = 0; index < capacity; index++)
		destination[index] = 0;

	/* Copies up to the first zero byte, leaving room for the terminator. */
	copied = 0;
	while (copied < source_length && copied + 1U < capacity) {
		if (source[copied] == 0)
			break;
		destination[copied] = (char)source[copied];
		copied++;
	}
}

/*
 * Reads and checks one patch section descriptor.
 *
 * The caller has checked that the descriptor lies inside the file; the
 * section's own bytes are checked here.
 */
static int
patch_section_read(
	const uint8_t *bytes,
	size_t length,
	enum mt792x_gen gen,
	uint32_t index,
	struct mt792x_patch_section *section)
{
	const uint8_t *descriptor;
	uint64_t section_end;
	uint32_t type;
	uint32_t file_offset;
	uint32_t security;

	/* Finds the descriptor of this section. */
	descriptor = bytes + PATCH_HEADER_SIZE + (size_t)index * PATCH_SECTION_SIZE;

	/* Refuses a section whose type is not the info type. */
	type = mt792x_be32_load(descriptor + PATCH_SECTION_TYPE_OFFSET);
	if ((type & PATCH_SECTION_TYPE_MASK) != PATCH_SECTION_TYPE_INFO)
		return EINVAL;

	/* Reads where the section lies in the file and in the chip. */
	file_offset = mt792x_be32_load(descriptor + PATCH_SECTION_FILE_OFFSET_OFFSET);
	section->address = mt792x_be32_load(descriptor + PATCH_SECTION_ADDRESS_OFFSET);
	section->length = mt792x_be32_load(descriptor + PATCH_SECTION_LENGTH_OFFSET);
	security = mt792x_be32_load(descriptor + PATCH_SECTION_SECURITY_OFFSET);

	/* Refuses a section whose bytes are not inside the file. */
	section_end = (uint64_t)file_offset + (uint64_t)section->length;
	if (section_end > (uint64_t)length)
		return EINVAL;

	/* Completes the description. */
	section->offset = file_offset;
	section->mode = drv_mt792x_fwfile_patch_mode(gen, security);

	/* Succeeded: section describes the section. */
	return 0;
}

/*
 * Reads one RAM region descriptor.
 *
 * The caller has checked that the descriptors lie inside the file and that
 * the regions' bytes fit before them, so the offsets here are inside the file.
 */
static int
ram_region_read(
	const uint8_t *bytes,
	size_t descriptor_offset,
	enum mt792x_gen gen,
	uint32_t index,
	uint64_t data_offset,
	struct mt792x_ram_region *region)
{
	const uint8_t *descriptor;

	/* Finds the descriptor of this region. */
	descriptor = bytes + descriptor_offset + (size_t)index * RAM_REGION_SIZE;

	/* Reads where the region goes in the chip and its feature set and type. */
	region->address = mt792x_le32_load(descriptor + RAM_REGION_ADDRESS_OFFSET);
	region->length = mt792x_le32_load(descriptor + RAM_REGION_LENGTH_OFFSET);
	region->feature_set = descriptor[RAM_REGION_FEATURE_OFFSET];
	region->type = descriptor[RAM_REGION_TYPE_OFFSET];

	/* Places the region's bytes and decides whether the chip receives them. */
	region->offset = (size_t)data_offset;
	region->mode = drv_mt792x_fwfile_ram_mode(gen, region->feature_set);
	region->download = 1;
	if ((region->feature_set & FEATURE_NOT_DOWNLOADED) != 0)
		region->download = 0;
	region->reserved = 0;

	/* Succeeded: region describes the region. */
	return 0;
}

/*
 * Looks for the feature byte in the release information.
 *
 * The block runs from start to the end its own length says, but never past
 * limit (where the region descriptors begin).  Anything malformed ends the
 * walk without a feature byte.  Returns 1 with *features written when the
 * feature entry is found and holds the byte, otherwise 0.
 */
static int
release_walk(
	const uint8_t *bytes,
	uint64_t start,
	size_t limit,
	uint8_t *features)
{
	uint64_t block_end;
	size_t position;
	size_t end;
	size_t entry_length;
	size_t skip;
	uint8_t pad;
	uint8_t tag;

	/* Gives up when the block header does not fit before the limit. */
	if (start > (uint64_t)limit)
		return 0;
	if ((uint64_t)limit - start < RELEASE_HEADER_SIZE)
		return 0;

	/* Reads the block's length and clamps its end to the limit. */
	position = (size_t)start;
	block_end = start + RELEASE_HEADER_SIZE + mt792x_le16_load(bytes + position);
	end = limit;
	if (block_end < (uint64_t)limit)
		end = (size_t)block_end;
	position += RELEASE_HEADER_SIZE;

	/* Walks the entries while a whole entry header remains. */
	while (end - position >= RELEASE_HEADER_SIZE) {
		entry_length = mt792x_le16_load(bytes + position);
		pad = bytes[position + RELEASE_PAD_OFFSET];
		tag = bytes[position + RELEASE_TAG_OFFSET];
		position += RELEASE_HEADER_SIZE;

		/* Ends the walk at an entry whose data runs past the block. */
		if (end - position < entry_length)
			return 0;

		/* Reads the feature byte from the feature entry and stops there. */
		if (tag == RELEASE_TAG_FEATURE) {
			if (entry_length < RELEASE_FEATURE_MIN_DATA)
				return 0;
			*features = bytes[position + 1U];
			return 1;
		}

		/* Skips the entry's data and pad. */
		skip = entry_length + pad;
		if (end - position < skip)
			return 0;
		position += skip;
	}

	/* Reports that the block has no feature entry. */
	return 0;
}

/*
 * Tells whether a connac3 CLC table is to be sent.
 *
 * Only the two power tables are sent, and only the one whose variant (the low
 * two bits of its type) equals the module's.  The EHT control table is not
 * sent: this driver runs no EHT.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/mcu.c (mt7925_load_clc, mt7925_mcu_set_clc).
 */
int
drv_mt792x_fwfile_clc3_table_applies(
	const struct mt792x_clc_table *table,
	uint8_t hw_type)
{
	uint8_t table_variant;
	uint8_t module_variant;

	/* Reports that a missing table applies to nothing. */
	if (table == NULL)
		return 0;

	/* Only the two power tables are sent. */
	if (table->index != MT792X_CLC3_TABLE_POWER &&
	    table->index != MT792X_CLC3_TABLE_POWER_EXT)
		return 0;

	/* Compares the variant of the table with the module's. */
	table_variant = (uint8_t)(table->type & MT792X_CLC3_VARIANT_MASK);
	module_variant = (uint8_t)(hw_type & MT792X_CLC3_VARIANT_MASK);
	if (table_variant != module_variant)
		return 0;

	/* Reports that the table matches the module. */
	return 1;
}

/*
 * Finds the next rule of one country in a connac3 CLC table.
 *
 * The rules sit between the segment descriptors and the first segment's
 * payload; each names the segment that holds its payload.  The cursor counts
 * rules, and moves past every rule the walk examines.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/mt7925/
 * mt7925.h (struct mt7925_clc, struct mt7925_clc_type0, struct
 * mt7925_clc_segment, struct mt7925_clc_rule).
 * Procedure referenced: the same directory's mcu.c (__mt7925_mcu_set_clc).
 */
int
drv_mt792x_fwfile_clc3_rule_next(
	const uint8_t *bytes,
	size_t length,
	const struct mt792x_clc_table *table,
	const char alpha2[2],
	size_t *cursor,
	struct mt792x_clc_rule *rule)
{
	const uint8_t *entry;
	const uint8_t *descriptor;
	uint64_t table_end;
	uint64_t segment_end;
	uint64_t rules_start;
	uint64_t rules_end;
	uint64_t entry_offset;
	size_t payload_length;
	size_t segment_offset;
	size_t segment_length;
	size_t first_offset;
	uint8_t number;

	/* Refuses missing arguments. */
	if (bytes == NULL)
		return EINVAL;
	if (table == NULL)
		return EINVAL;
	if (alpha2 == NULL)
		return EINVAL;
	if (cursor == NULL)
		return EINVAL;
	if (rule == NULL)
		return EINVAL;

	/* Refuses a table that cannot hold its header or does not lie inside the file. */
	if (table->length < CLC_HEADER_SIZE)
		return EINVAL;
	table_end = (uint64_t)table->offset + (uint64_t)table->length;
	if (table_end > (uint64_t)length)
		return EINVAL;

	/* Refuses a table whose segment descriptors do not fit. */
	payload_length = table->length - CLC_HEADER_SIZE;
	if ((uint64_t)table->segment_count * CLC3_SEGMENT_SIZE > (uint64_t)payload_length)
		return EINVAL;

	/* A table without segment descriptors has no rules. */
	if (table->segment_count == 0U)
		return ENOENT;

	/* The rules start after the descriptors and end where the first segment's payload begins. */
	rules_start = (uint64_t)table->segment_count * CLC3_SEGMENT_SIZE;
	descriptor = bytes + table->offset + CLC_HEADER_SIZE;
	first_offset = mt792x_le32_load(descriptor + CLC3_SEGMENT_OFFSET);
	rules_end = first_offset;

	/* A rule area that runs past the table ends at the table's end. */
	if (rules_end > (uint64_t)payload_length)
		rules_end = payload_length;

	/* Walks the rules from the cursor. */
	while (rules_start + ((uint64_t)*cursor + 1U) * CLC3_RULE_SIZE <= rules_end) {
		entry_offset = (uint64_t)table->offset + CLC_HEADER_SIZE + rules_start +
			(uint64_t)*cursor * CLC3_RULE_SIZE;
		entry = bytes + (size_t)entry_offset;

		/* Moves the cursor past this rule whether or not it matches. */
		*cursor += 1U;

		/* Skips a rule of another country. */
		if (entry[0] != (uint8_t)alpha2[0])
			continue;
		if (entry[1] != (uint8_t)alpha2[1])
			continue;

		/* Skips a rule whose segment does not exist. */
		number = entry[CLC3_RULE_SEGMENT_OFFSET];
		if (number == 0U)
			continue;
		if (number > table->segment_count)
			continue;

		/* Skips a rule whose segment runs past the table. */
		descriptor = bytes + table->offset + CLC_HEADER_SIZE +
			(size_t)(number - 1U) * CLC3_SEGMENT_SIZE;
		segment_offset = mt792x_le32_load(descriptor + CLC3_SEGMENT_OFFSET);
		segment_length = mt792x_le32_load(descriptor + CLC3_SEGMENT_LENGTH);
		segment_end = (uint64_t)segment_offset + (uint64_t)segment_length;
		if (segment_end > (uint64_t)payload_length)
			continue;

		/* Describes the matching rule. */
		rule->alpha2[0] = (char)entry[0];
		rule->alpha2[1] = (char)entry[1];
		rule->type[0] = entry[CLC3_RULE_TYPE_OFFSET];
		rule->type[1] = entry[CLC3_RULE_TYPE_OFFSET + 1U];
		rule->data_offset = table->offset + CLC_HEADER_SIZE + segment_offset;
		rule->data_length = segment_length;

		/* Succeeded: rule is the next rule of the country. */
		return 0;
	}

	/* Reports that no further rule matches. */
	return ENOENT;
}
