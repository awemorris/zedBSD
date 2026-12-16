/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The CS35L56 firmware parser of the Intel ACE audio driver.
 *
 * A program image is a header, the sizes of the core's memories, a footer and
 * then regions.  Its header is 12 bytes: the magic "WMFW", the length of the
 * header, sizes and footer together (40), a 16-bit revision, the core type (4
 * for this core) and the format version (3).  A region is 8 bytes of header,
 * whose first three bytes are an offset and whose fourth byte is the memory
 * type, then a 32-bit length, then the data; every number is little endian.
 *
 * A tuning image is a header of 16 bytes (the magic "WMDR", the length of the
 * header, a revision whose last byte is 1 to 3, and a core word) followed by
 * blocks.  A block is 20 bytes of header (16-bit offset, 16-bit type, 32-bit
 * algorithm identifier, 32-bit version, 32-bit long offset, 32-bit length),
 * then the data, padded to a multiple of 4 bytes.
 *
 * Value(s) referenced: Linux 7.1 drivers/firmware/cirrus/cs_dsp.c (cs_dsp_load,
 * cs_dsp_load_coeff, cs_dsp_halo_region_to_reg, cs_dsp_halo_setup_algs,
 * cs_dsp_read_algs), include/linux/firmware/cirrus/wmfw.h (the header, region,
 * block and algorithm list layouts and the type numbers) and
 * sound/soc/codecs/cs35l56-shared.c (cs35l56_dsp1_regions, the base address of
 * each memory space).
 */

#include <stddef.h>
#include <stdint.h>

#include <drivers/kapi/klog.h>
#include <uapi/errno.h>

#include "cs35l56-wmfw.h"

/* The sizes of the parts of a program image's header. */
#define WMFW_HEADER_BYTES	12U
#define WMFW_SIZES_BYTES	16U
#define WMFW_FOOTER_BYTES	12U
#define WMFW_PREFIX_BYTES	(WMFW_HEADER_BYTES + WMFW_SIZES_BYTES + WMFW_FOOTER_BYTES)
#define WMFW_REGION_BYTES	8U

/* The core type and format version this amplifier's images have. */
#define WMFW_CORE_HALO		4U
#define WMFW_VERSION		3U

/* The region types of a program image that are not memory. */
#define WMFW_TYPE_ALGORITHM_DATA	0xF2U
#define WMFW_TYPE_NAME_TEXT		0xFEU
#define WMFW_TYPE_INFO_TEXT		0xFFU

/* The sizes of the parts of a tuning image. */
#define BIN_HEADER_BYTES	16U
#define BIN_BLOCK_BYTES		20U

/* The block types of a tuning image that are not memory, and the long forms. */
#define BIN_TYPE_ABSOLUTE	0xF000U
#define BIN_TYPE_METADATA	0xFC00U
#define BIN_TYPE_NAME_TEXT	0xFE00U
#define BIN_TYPE_INFO_TEXT	0xFF00U
#define BIN_TYPE_XM_LONG	0xF405U
#define BIN_TYPE_YM_LONG	0xF406U
#define BIN_TYPE_XM_PACKED_LONG	0xF411U
#define BIN_TYPE_YM_PACKED_LONG	0xF412U

/* The base address of each memory space of the amplifier's core. */
#define BASE_PM_PACKED		0x03800000U
#define BASE_XM_PACKED		0x02000000U
#define BASE_YM_PACKED		0x02C00000U
#define BASE_XM_UNPACKED	0x02800000U
#define BASE_YM_UNPACKED	0x03400000U

/* The number of addresses of the device's 32-bit space. */
#define ADDRESS_SPACE		((uint64_t)1 << 32)

/* The most skipped regions that are written to the log in one parse. */
#define SKIP_LOG_MAX		4U

/* Forward declarations of the static functions. */
static uint32_t le16(const uint8_t *bytes);
static uint32_t le24(const uint8_t *bytes);
static uint32_t le32(const uint8_t *bytes);
static uint32_t be32(const uint8_t *bytes);
static int wmfw_region_address(uint32_t type, uint32_t offset, uint64_t *address);
static uint64_t space_base(uint32_t type, uint32_t base_words);
static void note_skipped(const char *what, uint32_t type, unsigned *logged);

/*
 * Visits the regions of a program image.
 */
int
cs35l56_wmfw_parse(
	const uint8_t *file,
	size_t len,
	cs35l56_region_visitor_t visit,
	void *arg)
{
	const uint8_t *region;
	uint64_t address;
	uint64_t pos;
	uint32_t region_len;
	uint32_t offset;
	uint32_t type;
	unsigned logged;
	int error;

	/* Refuses missing arguments. */
	if (file == NULL || visit == NULL)
		return EINVAL;

	/* The header, the sizes and the footer have to be there whole. */
	if (len < WMFW_PREFIX_BYTES)
		return EINVAL;

	/* The magic, the core and the format version say it is this amplifier's image. */
	if (file[0] != 'W' || file[1] != 'M' || file[2] != 'F' || file[3] != 'W')
		return EINVAL;
	if (file[10] != WMFW_CORE_HALO)
		return EINVAL;
	if (file[11] != WMFW_VERSION)
		return EINVAL;

	/* The header's length field covers exactly the header, sizes and footer. */
	if (le32(file + 4) != WMFW_PREFIX_BYTES)
		return EINVAL;

	/* Walks the regions up to the end of the file. */
	pos = WMFW_PREFIX_BYTES;
	logged = 0;
	while (pos < len) {
		/* A region needs its whole header. */
		if (len - pos < WMFW_REGION_BYTES)
			return EINVAL;

		region = file + pos;
		offset = le24(region);
		type = region[3];
		region_len = le32(region + 4);

		/* The length must not run past the end of the file. */
		if ((uint64_t)region_len > len - pos - WMFW_REGION_BYTES)
			return EINVAL;

		/* Names, information and algorithm descriptions are not written to the device. */
		if (type == WMFW_TYPE_NAME_TEXT ||
		    type == WMFW_TYPE_INFO_TEXT ||
		    type == WMFW_TYPE_ALGORITHM_DATA) {
			pos += WMFW_REGION_BYTES + region_len;

			continue;
		}

		/* Finds where a memory region belongs. */
		error = wmfw_region_address(type, offset, &address);
		if (error == ENOENT) {
			note_skipped("wmfw region", type, &logged);
			pos += WMFW_REGION_BYTES + region_len;

			continue;
		}

		/* Writes of nothing, and at address 0, are skipped. */
		if (region_len == 0U || address == 0U) {
			pos += WMFW_REGION_BYTES + region_len;

			continue;
		}

		/* The device takes whole words in whole 32-bit steps that end inside its space. */
		if ((address & 3U) != 0U || (region_len & 3U) != 0U)
			return EINVAL;
		if (address + region_len > ADDRESS_SPACE)
			return EINVAL;

		/* Gives the region to the caller. */
		error = visit(arg, (uint32_t)address, region + WMFW_REGION_BYTES, region_len);
		if (error != 0)
			return error;

		pos += WMFW_REGION_BYTES + region_len;
	}

	/* Succeeded: every writable region was visited. */
	return 0;
}

/*
 * Visits the blocks of a tuning image.
 */
int
cs35l56_bin_parse(
	const uint8_t *file,
	size_t len,
	cs35l56_block_visitor_t visit,
	void *arg)
{
	const uint8_t *block;
	uint64_t pos;
	uint32_t header_len;
	uint32_t block_len;
	uint32_t block_offset;
	uint32_t block_type;
	uint32_t offset;
	uint32_t type;
	unsigned logged;
	int error;

	/* Refuses missing arguments. */
	if (file == NULL || visit == NULL)
		return EINVAL;

	/* The header has to be there whole and followed by something. */
	if (len <= BIN_HEADER_BYTES)
		return EINVAL;

	/* The magic and the format revision (the last byte of the revision word) are checked. */
	if (file[0] != 'W' || file[1] != 'M' || file[2] != 'D' || file[3] != 'R')
		return EINVAL;
	if (file[11] < 1U || file[11] > 3U)
		return EINVAL;

	/* The header's own length says where the blocks start. */
	header_len = le32(file + 4);
	if (header_len < BIN_HEADER_BYTES || (uint64_t)header_len > len)
		return EINVAL;

	/* Walks the blocks up to the end of the file. */
	pos = header_len;
	logged = 0;
	while (pos < len) {
		/* A block needs its whole header. */
		if (len - pos < BIN_BLOCK_BYTES)
			return EINVAL;

		block = file + pos;
		block_offset = le16(block);
		block_type = le16(block + 2);
		block_len = le32(block + 16);

		/* The length must not run past the end of the file. */
		if ((uint64_t)block_len > len - pos - BIN_BLOCK_BYTES)
			return EINVAL;

		offset = block_offset;
		type = 0;

		/* Chooses what the block is. */
		switch (block_type) {
		case BIN_TYPE_NAME_TEXT:
		case BIN_TYPE_INFO_TEXT:
		case BIN_TYPE_METADATA:
			/* Text and metadata are not written to the device. */
			break;
		case BIN_TYPE_ABSOLUTE:
			/* The offset is a register address, and 0 is the unused global form. */
			type = CS35L56_WMFW_TYPE_ABSOLUTE;
			if (offset == 0U)
				type = 0;

			break;
		case BIN_TYPE_XM_LONG:
		case BIN_TYPE_YM_LONG:
		case BIN_TYPE_XM_PACKED_LONG:
		case BIN_TYPE_YM_PACKED_LONG:
			/* The long forms keep the offset in a 32-bit field. */
			offset = le32(block + 12);
			type = block_type & 0xFFU;

			break;
		case CS35L56_WMFW_TYPE_XM_UNPACKED:
		case CS35L56_WMFW_TYPE_YM_UNPACKED:
		case CS35L56_WMFW_TYPE_PM_PACKED:
		case CS35L56_WMFW_TYPE_XM_PACKED:
		case CS35L56_WMFW_TYPE_YM_PACKED:
			type = block_type;

			break;
		default:
			/* Any other type is not one this core has. */
			note_skipped("tuning block", block_type, &logged);

			break;
		}

		/* Gives a writable block to the caller. */
		if (type != 0U && block_len != 0U) {
			error = visit(arg, type, le32(block + 4), offset,
				      block + BIN_BLOCK_BYTES, block_len);
			if (error != 0)
				return error;
		}

		/* The next block starts at the next multiple of 4. */
		pos += ((uint64_t)block_len + BIN_BLOCK_BYTES + 3U) & ~(uint64_t)3;
	}

	/* Succeeded: every writable block was visited. */
	return 0;
}

/*
 * Decodes the header of the algorithm list read from the device.
 */
int
cs35l56_alg_header_parse(
	const uint8_t *header,
	struct cs35l56_alg *firmware,
	uint32_t *count)
{
	uint32_t algorithms;

	/* Refuses missing arguments. */
	if (header == NULL || firmware == NULL || count == NULL)
		return EINVAL;

	/* An empty list, or an absurd one, means the firmware is not what it should be. */
	algorithms = be32(header + 36);
	if (algorithms == 0U || algorithms > CS35L56_ALG_MAX)
		return EINVAL;

	/* The firmware's own identifier and bases are in the header. */
	firmware->id = be32(header + 12);
	firmware->xm_base = be32(header + 20);
	firmware->ym_base = be32(header + 28);
	*count = algorithms;

	/* Succeeded: the header is decoded. */
	return 0;
}

/*
 * Decodes one entry of the algorithm list read from the device.
 */
void
cs35l56_alg_entry_parse(
	const uint8_t *entry,
	struct cs35l56_alg *alg)
{
	/* The identifier is first and the bases follow the version and the first size. */
	alg->id = be32(entry);
	alg->xm_base = be32(entry + 8);
	alg->ym_base = be32(entry + 16);
}

/*
 * Resolves the device address of a tuning block.
 */
int
cs35l56_alg_resolve(
	const struct cs35l56_alg *algs,
	uint32_t count,
	uint32_t type,
	uint32_t algorithm,
	uint32_t offset,
	size_t length,
	uint32_t *address)
{
	uint64_t base;
	uint64_t result;
	uint32_t index;
	uint32_t words;

	/* Refuses missing arguments. */
	if (address == NULL || (algs == NULL && count != 0U))
		return EINVAL;

	/* An absolute block's offset is the address. */
	base = 0;
	if (type != CS35L56_WMFW_TYPE_ABSOLUTE) {
		/* The program space has no algorithm memory. */
		if (type == CS35L56_WMFW_TYPE_PM_PACKED)
			return ENOENT;

		/* Looks for the algorithm; the first with the identifier wins. */
		for (index = 0;
		     index < count;
		     index++) {
			if (algs[index].id == algorithm)
				break;
		}

		if (index == count)
			return ENOENT;

		/* The bases are in words of the algorithm's own data memory. */
		if (type == CS35L56_WMFW_TYPE_XM_UNPACKED || type == CS35L56_WMFW_TYPE_XM_PACKED)
			words = algs[index].xm_base;
		else if (type == CS35L56_WMFW_TYPE_YM_UNPACKED || type == CS35L56_WMFW_TYPE_YM_PACKED)
			words = algs[index].ym_base;
		else
			return ENOENT;

		base = space_base(type, words);
	}

	/* Adds the offset in bytes and checks that the block ends inside the 32-bit space. */
	result = base + offset;
	if (result + length > ADDRESS_SPACE)
		return EOVERFLOW;

	*address = (uint32_t)result;

	/* Succeeded: the block's address is known. */
	return 0;
}

/*
 * Finds the address of a named control of an algorithm in a program image.
 *
 * The function has no implementation yet and does nothing.
 */
int
cs35l56_wmfw_control_find(
	const uint8_t *file,
	size_t len,
	uint32_t algorithm,
	const char *name,
	uint32_t *address)
{
	(void)file;
	(void)len;
	(void)algorithm;
	(void)name;
	(void)address;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Reads a 16-bit little endian number.
 */
static uint32_t
le16(
	const uint8_t *bytes)
{
	/* The low byte is first. */
	return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8);
}

/*
 * Reads a 24-bit little endian number.
 */
static uint32_t
le24(
	const uint8_t *bytes)
{
	/* The low byte is first. */
	return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) | ((uint32_t)bytes[2] << 16);
}

/*
 * Reads a 32-bit little endian number.
 */
static uint32_t
le32(
	const uint8_t *bytes)
{
	/* The low byte is first. */
	return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
	       ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

/*
 * Reads a 32-bit big endian number.
 */
static uint32_t
be32(
	const uint8_t *bytes)
{
	/* The high byte is first. */
	return ((uint32_t)bytes[0] << 24) | ((uint32_t)bytes[1] << 16) |
	       ((uint32_t)bytes[2] << 8) | (uint32_t)bytes[3];
}

/*
 * Computes the device address of a region of a program image.
 *
 * Returns ENOENT for a type that is not a memory space of this core.  The
 * packed data memories take 3 bytes per word and round down to a word, the
 * program memory 5 bytes per word and the unpacked memories 4.
 */
static int
wmfw_region_address(
	uint32_t type,
	uint32_t offset,
	uint64_t *address)
{
	/* Chooses the formula of the memory space. */
	switch (type) {
	case CS35L56_WMFW_TYPE_PM_PACKED:
		*address = (uint64_t)BASE_PM_PACKED + (uint64_t)offset * 5U;

		break;
	case CS35L56_WMFW_TYPE_XM_PACKED:
		*address = ((uint64_t)BASE_XM_PACKED + (uint64_t)offset * 3U) & ~(uint64_t)3;

		break;
	case CS35L56_WMFW_TYPE_YM_PACKED:
		*address = ((uint64_t)BASE_YM_PACKED + (uint64_t)offset * 3U) & ~(uint64_t)3;

		break;
	case CS35L56_WMFW_TYPE_XM_UNPACKED:
		*address = (uint64_t)BASE_XM_UNPACKED + (uint64_t)offset * 4U;

		break;
	case CS35L56_WMFW_TYPE_YM_UNPACKED:
		*address = (uint64_t)BASE_YM_UNPACKED + (uint64_t)offset * 4U;

		break;
	case CS35L56_WMFW_TYPE_ABSOLUTE:
		*address = offset;

		break;
	default:
		return ENOENT;
	}

	/* Succeeded: *address is where the region belongs. */
	return 0;
}

/*
 * Computes the address of an algorithm's data in a data memory.
 */
static uint64_t
space_base(
	uint32_t type,
	uint32_t base_words)
{
	/* Chooses the formula of the memory space. */
	switch (type) {
	case CS35L56_WMFW_TYPE_XM_PACKED:
		return ((uint64_t)BASE_XM_PACKED + (uint64_t)base_words * 3U) & ~(uint64_t)3;
	case CS35L56_WMFW_TYPE_YM_PACKED:
		return ((uint64_t)BASE_YM_PACKED + (uint64_t)base_words * 3U) & ~(uint64_t)3;
	case CS35L56_WMFW_TYPE_XM_UNPACKED:
		return (uint64_t)BASE_XM_UNPACKED + (uint64_t)base_words * 4U;
	default:
		return (uint64_t)BASE_YM_UNPACKED + (uint64_t)base_words * 4U;
	}
}

/*
 * Writes a skipped region to the log, for the first few of a parse.
 */
static void
note_skipped(
	const char *what,
	uint32_t type,
	unsigned *logged)
{
	/* A damaged file could name thousands of them. */
	if (*logged >= SKIP_LOG_MAX)
		return;

	(*logged)++;
	kern_logf("cs35l56: %s of type %#x skipped\n", what, (unsigned)type);
}
