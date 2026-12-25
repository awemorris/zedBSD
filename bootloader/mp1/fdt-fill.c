/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The filling of a device tree without changing its shape.
 *
 * The tree is written with places of the right size already in it: a
 * /chosen/bootargs of zeros and two 8-byte initrd properties.  Only their
 * values are overwritten, so no offset and no size of the tree changes.  The
 * tree comes from the card, so it is checked before it is read, and all three
 * places are checked before the first byte is written.  The walk that finds
 * them stops where it finds them, so the written tree is then checked to its
 * end: what the firmware is given, it can read.
 */

#include "fdt-fill.h"

#include "bootloader/common/fdt-walk.h"

/* The node the properties are in, and their names. */
#define FDT_CHOSEN_PATH			"/chosen"
#define FDT_BOOTARGS			"bootargs"
#define FDT_INITRD_START		"linux,initrd-start"
#define FDT_INITRD_END			"linux,initrd-end"

/* The bytes of an initrd property, one 64-bit address. */
#define FDT_ADDRESS_BYTES		8U

/*
 * The bytes a walk keeps the path of the node it is in; a longer path is cut,
 * and a cut one is far longer than /chosen.
 */
#define FDT_PATH_BYTES			64U

static int fdt_find(const uint8_t *tree, const char *property, struct zbl_fdt_property *found);
static int fdt_check_address(const struct zbl_fdt_property *found, uint32_t has_ramdisk, const char *missing, const char *wrong_size, struct mp1_fdt_error *error);
static void fdt_refuse(struct mp1_fdt_error *error, const char *how);
static void fdt_write_address(uint8_t *tree, const struct zbl_fdt_property *found, uint64_t address);
static int fdt_readable(const uint8_t *tree, size_t bytes);
static int fdt_list_apart(const uint8_t *tree);
static int fdt_overlaps(uint64_t first, uint64_t end, uint32_t offset, uint32_t bytes);

/*
 * Checks a device tree and writes the command line and the ramdisk's range
 * into it.
 */
int
mp1_fdt_fill(
	uint8_t *tree,
	size_t bytes,
	const struct mp1_fdt_values *values,
	struct mp1_fdt_error *error)
{
	struct zbl_fdt_property arguments;
	struct zbl_fdt_property start;
	struct zbl_fdt_property end;
	uint8_t *text;
	uint64_t address;
	uint32_t index;
	int status;
	int sound;

	/* Refuses bytes that are not a tree whose blocks lie inside them. */
	status = zbl_fdt_check(tree, bytes);
	if (status != ZBL_FDT_OK) {
		fdt_refuse(error, "not a device tree");
		return MP1_FDT_FAILED;
	}

	/* Finds the three places; a walk that fails means the tree is damaged. */
	sound = fdt_find(tree, FDT_BOOTARGS, &arguments);
	if (!sound) {
		fdt_refuse(error, "damaged device tree");
		return MP1_FDT_FAILED;
	}
	sound = fdt_find(tree, FDT_INITRD_START, &start);
	if (!sound) {
		fdt_refuse(error, "damaged device tree");
		return MP1_FDT_FAILED;
	}
	sound = fdt_find(tree, FDT_INITRD_END, &end);
	if (!sound) {
		fdt_refuse(error, "damaged device tree");
		return MP1_FDT_FAILED;
	}

	/* The command line needs a place with room for its end mark. */
	if (arguments.value == NULL) {
		fdt_refuse(error, "no /chosen/bootargs");
		return MP1_FDT_FAILED;
	}

	/* The room is the property's size. */
	if (arguments.length < values->command_line_bytes + 1U) {
		fdt_refuse(error, "no room for the command line");
		error->counted = 1U;
		error->length = arguments.length;
		error->needed = values->command_line_bytes + 1U;
		return MP1_FDT_FAILED;
	}

	/* Each initrd property must be there for a ramdisk, and be an address if there. */
	status = fdt_check_address(&start, values->has_ramdisk, "no /chosen/linux,initrd-start", "/chosen/linux,initrd-start is not 8 bytes", error);
	if (status != MP1_FDT_OK)
		return MP1_FDT_FAILED;
	status = fdt_check_address(&end, values->has_ramdisk, "no /chosen/linux,initrd-end", "/chosen/linux,initrd-end is not 8 bytes", error);
	if (status != MP1_FDT_OK)
		return MP1_FDT_FAILED;

	/* Writes the command line, and zeros over the rest of its room. */
	text = tree + (arguments.value - tree);
	for (index = 0U; index < arguments.length; index++) {
		if (index < values->command_line_bytes)
			text[index] = (uint8_t)values->command_line[index];
		else
			text[index] = 0U;
	}

	/* Writes the ramdisk's first address, or zero when there is none. */
	address = 0U;
	if (values->has_ramdisk != 0U)
		address = values->ramdisk_start;
	fdt_write_address(tree, &start, address);

	/* Writes the address after the ramdisk, or zero when there is none. */
	address = 0U;
	if (values->has_ramdisk != 0U)
		address = values->ramdisk_end;
	fdt_write_address(tree, &end, address);

	/* Refuses a tree the firmware could not read as it now stands. */
	sound = fdt_readable(tree, bytes);
	if (!sound) {
		fdt_refuse(error, "damaged device tree");
		return MP1_FDT_FAILED;
	}

	/* Succeeded: the tree names the command line and the ramdisk. */
	return MP1_FDT_OK;
}

/* Finds a property of /chosen; returns 0 when the walk met a damaged tree. */
static int
fdt_find(
	const uint8_t *tree,
	const char *property,
	struct zbl_fdt_property *found)
{
	struct zbl_fdt_path path;
	char text[FDT_PATH_BYTES];
	int sound;

	/* Walks the tree with a place for the path of the node it is in. */
	path.text = text;
	path.bytes = FDT_PATH_BYTES;
	sound = zbl_fdt_find_property(tree, FDT_CHOSEN_PATH, property, &path, found);
	if (!sound)
		return 0;

	/* Succeeded: found has the property, or a null value. */
	return 1;
}

/* Refuses an initrd property that is absent while there is a ramdisk, or that is not an address. */
static int
fdt_check_address(
	const struct zbl_fdt_property *found,
	uint32_t has_ramdisk,
	const char *missing,
	const char *wrong_size,
	struct mp1_fdt_error *error)
{
	/* A tree without the property can only go without a ramdisk. */
	if (found->value == NULL) {
		if (has_ramdisk != 0U) {
			fdt_refuse(error, missing);
			return MP1_FDT_FAILED;
		}

		/* Succeeded: nothing to write. */
		return MP1_FDT_OK;
	}

	/* A property of another size cannot take an address. */
	if (found->length != FDT_ADDRESS_BYTES) {
		fdt_refuse(error, wrong_size);
		return MP1_FDT_FAILED;
	}

	/* Succeeded: the place takes an address. */
	return MP1_FDT_OK;
}

/* Records a reason without numbers; the caller returns the failed result. */
static void
fdt_refuse(
	struct mp1_fdt_error *error,
	const char *how)
{
	/* The reason, with no numbers. */
	error->how = how;
	error->counted = 0U;
	error->length = 0U;
	error->needed = 0U;
}

/* Writes an address into a checked property, if the tree has it. */
static void
fdt_write_address(
	uint8_t *tree,
	const struct zbl_fdt_property *found,
	uint64_t address)
{
	uint8_t *place;

	/* A tree without the property has nothing to write. */
	if (found->value == NULL)
		return;

	/* The property's value inside the tree, which the caller owns. */
	place = tree + (found->value - tree);
	zbl_fdt_put_be64(place, address);
}

/*
 * Tells whether a tree reads to its end as the firmware reads it: the header
 * holds, every token up to the end one is sound, the nodes open and close,
 * and the reservation list, which the firmware extends where it lies, is
 * apart from the structure and strings blocks.
 */
static int
fdt_readable(
	const uint8_t *tree,
	size_t bytes)
{
	struct zbl_fdt_cursor cursor;
	struct zbl_fdt_token token;
	uint32_t depth;
	int status;
	int apart;

	/* The header, and a reservation list that still has its end. */
	status = zbl_fdt_check(tree, bytes);
	if (status != ZBL_FDT_OK)
		return 0;

	/* Walks every token, counting the nodes that are open. */
	zbl_fdt_open_cursor(tree, &cursor);
	depth = 0U;
	for (;;) {
		/* A token that does not read is damage. */
		status = zbl_fdt_next(&cursor, &token);
		if (status != ZBL_FDT_OK)
			return 0;

		/* The end token closes the walk. */
		if (token.kind == ZBL_FDT_TOKEN_END)
			break;

		/* A node opens, no deeper than a reader follows. */
		if (token.kind == ZBL_FDT_TOKEN_BEGIN_NODE) {
			if (depth >= ZBL_FDT_MAX_DEPTH)
				return 0;

			/* The walk is inside it now. */
			depth++;
			continue;
		}

		/* A property or a node's end outside every node is damage. */
		if (depth == 0U)
			return 0;

		/* A node closes. */
		if (token.kind == ZBL_FDT_TOKEN_END_NODE)
			depth--;
	}

	/* Every node must have closed. */
	if (depth != 0U)
		return 0;

	/* The reservation list must be where it can grow. */
	apart = fdt_list_apart(tree);
	if (!apart)
		return 0;

	/* Succeeded: the tree reads to its end. */
	return 1;
}

/*
 * Tells whether the reservation list of a checked tree, up to its zero entry,
 * overlaps neither the structure block nor the strings block.
 */
static int
fdt_list_apart(
	const uint8_t *tree)
{
	uint64_t base;
	uint64_t size;
	uint64_t first;
	uint64_t end;
	uint32_t offset;
	uint32_t bytes;
	int overlaps;

	/* Finds the end of the list; the check proved that it has one. */
	first = zbl_fdt_be32(tree + ZBL_FDT_HEADER_OFF_RESERVE);
	end = first;
	for (;;) {
		/* Takes the entry and steps past it; the zero one is the last. */
		base = zbl_fdt_be64(tree + end);
		size = zbl_fdt_be64(tree + end + 8U);
		end += ZBL_FDT_RESERVE_BYTES;
		if (base == 0U && size == 0U)
			break;
	}

	/* The structure block. */
	offset = zbl_fdt_be32(tree + ZBL_FDT_HEADER_OFF_STRUCT);
	bytes = zbl_fdt_be32(tree + ZBL_FDT_HEADER_SIZE_STRUCT);
	overlaps = fdt_overlaps(first, end, offset, bytes);
	if (overlaps)
		return 0;

	/* The strings block. */
	offset = zbl_fdt_be32(tree + ZBL_FDT_HEADER_OFF_STRINGS);
	bytes = zbl_fdt_be32(tree + ZBL_FDT_HEADER_SIZE_STRINGS);
	overlaps = fdt_overlaps(first, end, offset, bytes);
	if (overlaps)
		return 0;

	/* Succeeded: the list is by itself. */
	return 1;
}

/* Tells whether a block of the tree overlaps the bytes from first up to end. */
static int
fdt_overlaps(
	uint64_t first,
	uint64_t end,
	uint32_t offset,
	uint32_t bytes)
{
	/* A block that starts after the range is apart. */
	if (offset >= end)
		return 0;

	/* So is one that ends before it. */
	if ((uint64_t)offset + bytes <= first)
		return 0;

	/* Succeeded: the two share bytes. */
	return 1;
}
