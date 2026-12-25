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
 * /chosen/bootargs of zeros, two 8-byte initrd properties and the 4-byte
 * clock rates of the harts, the peripheral clock and the serial port.  Only
 * their values are overwritten, so no offset and no size of the tree changes.
 * The tree comes from the card, so it is checked before it is read, and all
 * the places are checked before the first byte is written.  The walk that
 * finds one of them stops where it finds it, so the written tree is then
 * checked to its end: what the firmware is given, it can read.  A damaged
 * tree whose strings block lies over a written value loses names by the
 * writes, and is then refused after it has been written to.
 *
 * The rates are the ones the SoC reports, so that one tree serves builds of
 * the SoC with different clocks: the machine-mode firmware and the kernel
 * take the rate of the time counter from the tree.
 */

#include "fdt-fill.h"

#include "bootloader/common/fdt-walk.h"

/* The nodes the properties are in, and their names. */
#define FDT_CHOSEN_PATH			"/chosen"
#define FDT_CPUS_PATH			"/cpus"
#define FDT_PERIPHERAL_PATH		"/clock-periph"
#define FDT_SERIAL_PATH			"/soc/serial@10000000"
#define FDT_CPUS_NODE			"cpus"
#define FDT_CPU_NODE			"cpu"
#define FDT_BOOTARGS			"bootargs"
#define FDT_INITRD_START		"linux,initrd-start"
#define FDT_INITRD_END			"linux,initrd-end"
#define FDT_TIMEBASE			"timebase-frequency"
#define FDT_CLOCK			"clock-frequency"

/*
 * The nodes open in a walk while it is in /cpus, and while it is in a cpu
 * node of it, the root being one of them.
 */
#define FDT_CPUS_OPEN			2U
#define FDT_CPU_OPEN			3U

/*
 * The bytes of an initrd property, one 64-bit address, and of a clock rate,
 * one 32-bit number.
 */
#define FDT_ADDRESS_BYTES		8U
#define FDT_RATE_BYTES			4U

/*
 * The bytes a walk keeps the path of the node it is in; a longer path is cut,
 * and a cut one is longer than any path sought.
 */
#define FDT_PATH_BYTES			64U

/* The clock rates' places outside the cpu nodes. */
struct fdt_rate_places {
	struct zbl_fdt_property timebase;
	struct zbl_fdt_property peripheral;
	struct zbl_fdt_property serial;
};

static int fdt_find(const uint8_t *tree, const char *node, const char *property, struct zbl_fdt_property *found);
static int fdt_check_value(const struct zbl_fdt_property *found, uint32_t needed, uint32_t bytes, const char *missing, const char *wrong_size, struct mp1_fdt_error *error);
static int fdt_rate_believed(uint32_t hz);
static int fdt_check_rates(const uint8_t *tree, const struct mp1_fdt_values *values, struct fdt_rate_places *places, struct mp1_fdt_error *error);
static int fdt_write_rates(uint8_t *tree, const struct mp1_fdt_values *values, const struct fdt_rate_places *places, struct mp1_fdt_rates *rates, struct mp1_fdt_error *error);
static int fdt_walk_cpus(const uint8_t *tree, uint8_t *writable, uint32_t hz, uint32_t *differs, struct mp1_fdt_error *error);
static void fdt_write_rate(uint8_t *tree, const struct zbl_fdt_property *found, uint32_t hz, uint32_t *differs);
static void fdt_refuse(struct mp1_fdt_error *error, const char *how);
static void fdt_write_address(uint8_t *tree, const struct zbl_fdt_property *found, uint64_t address);
static int fdt_readable(const uint8_t *tree, size_t bytes);
static int fdt_list_apart(const uint8_t *tree);
static int fdt_overlaps(uint64_t first, uint64_t end, uint32_t offset, uint32_t bytes);

/*
 * Checks a device tree and writes the command line, the ramdisk's range and
 * the clock rates into it.
 */
int
mp1_fdt_fill(
	uint8_t *tree,
	size_t bytes,
	const struct mp1_fdt_values *values,
	struct mp1_fdt_rates *rates,
	struct mp1_fdt_error *error)
{
	struct fdt_rate_places places;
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

	/* Finds the places of /chosen; a walk that fails means the tree is damaged. */
	sound = fdt_find(tree, FDT_CHOSEN_PATH, FDT_BOOTARGS, &arguments);
	if (!sound) {
		fdt_refuse(error, "damaged device tree");
		return MP1_FDT_FAILED;
	}
	sound = fdt_find(tree, FDT_CHOSEN_PATH, FDT_INITRD_START, &start);
	if (!sound) {
		fdt_refuse(error, "damaged device tree");
		return MP1_FDT_FAILED;
	}
	sound = fdt_find(tree, FDT_CHOSEN_PATH, FDT_INITRD_END, &end);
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
	status = fdt_check_value(&start, values->has_ramdisk, FDT_ADDRESS_BYTES, "no /chosen/linux,initrd-start", "/chosen/linux,initrd-start is not 8 bytes", error);
	if (status != MP1_FDT_OK)
		return MP1_FDT_FAILED;
	status = fdt_check_value(&end, values->has_ramdisk, FDT_ADDRESS_BYTES, "no /chosen/linux,initrd-end", "/chosen/linux,initrd-end is not 8 bytes", error);
	if (status != MP1_FDT_OK)
		return MP1_FDT_FAILED;

	/* Finds and checks the places of the clock rates. */
	status = fdt_check_rates(tree, values, &places, error);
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

	/* Writes the clock rates that are believed. */
	status = fdt_write_rates(tree, values, &places, rates, error);
	if (status != MP1_FDT_OK)
		return MP1_FDT_FAILED;

	/* Refuses a tree the firmware could not read as it now stands. */
	sound = fdt_readable(tree, bytes);
	if (!sound) {
		fdt_refuse(error, "damaged device tree");
		return MP1_FDT_FAILED;
	}

	/* Succeeded: the tree names the command line, the ramdisk and the clocks. */
	return MP1_FDT_OK;
}

/* Finds a property of a node; returns 0 when the walk met a damaged tree. */
static int
fdt_find(
	const uint8_t *tree,
	const char *node,
	const char *property,
	struct zbl_fdt_property *found)
{
	struct zbl_fdt_path path;
	char text[FDT_PATH_BYTES];
	int sound;

	/* Walks the tree with a place for the path of the node it is in. */
	path.text = text;
	path.bytes = FDT_PATH_BYTES;
	sound = zbl_fdt_find_property(tree, node, property, &path, found);
	if (!sound)
		return 0;

	/* Succeeded: found has the property, or a null value. */
	return 1;
}

/* Refuses a property that is absent while it is needed, or that has another size. */
static int
fdt_check_value(
	const struct zbl_fdt_property *found,
	uint32_t needed,
	uint32_t bytes,
	const char *missing,
	const char *wrong_size,
	struct mp1_fdt_error *error)
{
	/* A tree without the property can only go without its value. */
	if (found->value == NULL) {
		if (needed != 0U) {
			fdt_refuse(error, missing);
			return MP1_FDT_FAILED;
		}

		/* Succeeded: nothing to write. */
		return MP1_FDT_OK;
	}

	/* A property of another size cannot take the value. */
	if (found->length != bytes) {
		fdt_refuse(error, wrong_size);
		return MP1_FDT_FAILED;
	}

	/* Succeeded: the place takes the value. */
	return MP1_FDT_OK;
}

/* Tells whether a clock rate the SoC reports is one that can be written. */
static int
fdt_rate_believed(
	uint32_t hz)
{
	/* A register that reads as nothing or as no clock of the SoC is not. */
	if (hz < MP1_CLOCK_HZ_MIN || hz > MP1_CLOCK_HZ_MAX)
		return 0;

	/* Succeeded: it is a rate. */
	return 1;
}

/*
 * Finds the places of the clock rates and checks that each can take one.  A
 * rate that is believed needs them all but the serial port's.
 */
static int
fdt_check_rates(
	const uint8_t *tree,
	const struct mp1_fdt_values *values,
	struct fdt_rate_places *places,
	struct mp1_fdt_error *error)
{
	uint32_t cpu_hz;
	int believed;
	int status;
	int sound;

	/* Finds the three places outside the cpu nodes. */
	sound = fdt_find(tree, FDT_CPUS_PATH, FDT_TIMEBASE, &places->timebase);
	if (!sound) {
		fdt_refuse(error, "damaged device tree");
		return MP1_FDT_FAILED;
	}
	sound = fdt_find(tree, FDT_PERIPHERAL_PATH, FDT_CLOCK, &places->peripheral);
	if (!sound) {
		fdt_refuse(error, "damaged device tree");
		return MP1_FDT_FAILED;
	}
	sound = fdt_find(tree, FDT_SERIAL_PATH, FDT_CLOCK, &places->serial);
	if (!sound) {
		fdt_refuse(error, "damaged device tree");
		return MP1_FDT_FAILED;
	}

	/* The CPU rate goes into the time base. */
	believed = fdt_rate_believed(values->cpu_hz);
	cpu_hz = 0U;
	if (believed)
		cpu_hz = values->cpu_hz;
	status = fdt_check_value(&places->timebase, cpu_hz != 0U, FDT_RATE_BYTES, "no /cpus/timebase-frequency", "/cpus/timebase-frequency is not 4 bytes", error);
	if (status != MP1_FDT_OK)
		return MP1_FDT_FAILED;

	/* And into every cpu node. */
	status = fdt_walk_cpus(tree, NULL, cpu_hz, NULL, error);
	if (status != MP1_FDT_OK)
		return MP1_FDT_FAILED;

	/* The peripheral rate goes into the fixed clock. */
	believed = fdt_rate_believed(values->peripheral_hz);
	status = fdt_check_value(&places->peripheral, believed != 0, FDT_RATE_BYTES, "no /clock-periph/clock-frequency", "/clock-periph/clock-frequency is not 4 bytes", error);
	if (status != MP1_FDT_OK)
		return MP1_FDT_FAILED;

	/* The serial port may name the clock only, and have no rate of its own. */
	status = fdt_check_value(&places->serial, 0U, FDT_RATE_BYTES, "", "the serial port's clock-frequency is not 4 bytes", error);
	if (status != MP1_FDT_OK)
		return MP1_FDT_FAILED;

	/* Succeeded: every place that is there takes its rate. */
	return MP1_FDT_OK;
}

/*
 * Writes the believed clock rates into the places fdt_check_rates() accepted,
 * and says whether the tree had other values.
 */
static int
fdt_write_rates(
	uint8_t *tree,
	const struct mp1_fdt_values *values,
	const struct fdt_rate_places *places,
	struct mp1_fdt_rates *rates,
	struct mp1_fdt_error *error)
{
	uint32_t differs;
	int believed;
	int status;

	/* The CPU clock: the time base and each hart. */
	rates->cpu = MP1_FDT_RATE_IGNORED;
	believed = fdt_rate_believed(values->cpu_hz);
	if (believed) {
		differs = 0U;
		fdt_write_rate(tree, &places->timebase, values->cpu_hz, &differs);
		status = fdt_walk_cpus(tree, tree, values->cpu_hz, &differs, error);
		if (status != MP1_FDT_OK)
			return MP1_FDT_FAILED;

		/* One other value among them is enough to say so. */
		rates->cpu = MP1_FDT_RATE_SAME;
		if (differs != 0U)
			rates->cpu = MP1_FDT_RATE_WRITTEN;
	}

	/* The peripheral clock: the fixed clock and the serial port. */
	rates->peripheral = MP1_FDT_RATE_IGNORED;
	believed = fdt_rate_believed(values->peripheral_hz);
	if (believed) {
		differs = 0U;
		fdt_write_rate(tree, &places->peripheral, values->peripheral_hz, &differs);
		fdt_write_rate(tree, &places->serial, values->peripheral_hz, &differs);
		rates->peripheral = MP1_FDT_RATE_SAME;
		if (differs != 0U)
			rates->peripheral = MP1_FDT_RATE_WRITTEN;
	}

	/* Succeeded: the rates are in place. */
	return MP1_FDT_OK;
}

/*
 * Goes over the cpu nodes of /cpus.  With writable null it checks that each
 * has a clock-frequency that can take hz, and that there is a cpu node at all;
 * with hz 0, when no rate is to be written, only that the ones there are have
 * the right size.  With writable, the tree's bytes, it writes hz into each and
 * sets *differs when one had another value.
 */
static int
fdt_walk_cpus(
	const uint8_t *tree,
	uint8_t *writable,
	uint32_t hz,
	uint32_t *differs,
	struct mp1_fdt_error *error)
{
	struct zbl_fdt_property found;
	struct zbl_fdt_cursor cursor;
	struct zbl_fdt_token token;
	uint32_t open;
	uint32_t cpus;
	uint32_t in_cpus;
	uint32_t in_cpu;
	uint32_t has_rate;
	int same;
	int status;

	/* Walks the whole tree, counting the nodes that are open. */
	zbl_fdt_open_cursor(tree, &cursor);
	open = 0U;
	cpus = 0U;
	in_cpus = 0U;
	in_cpu = 0U;
	has_rate = 0U;
	for (;;) {
		/* A token that does not read is damage. */
		status = zbl_fdt_next(&cursor, &token);
		if (status != ZBL_FDT_OK) {
			fdt_refuse(error, "damaged device tree");
			return MP1_FDT_FAILED;
		}

		/* The end token closes the walk. */
		if (token.kind == ZBL_FDT_TOKEN_END)
			break;

		/* A node opens: /cpus, or a cpu node in it. */
		if (token.kind == ZBL_FDT_TOKEN_BEGIN_NODE) {
			open++;
			if (open == FDT_CPUS_OPEN) {
				in_cpus = 0U;
				same = zbl_fdt_name_is(token.name, FDT_CPUS_NODE);
				if (same)
					in_cpus = 1U;
			}

			/* A node of /cpus that is a hart. */
			if (open == FDT_CPU_OPEN && in_cpus != 0U) {
				in_cpu = 0U;
				has_rate = 0U;
				same = zbl_fdt_node_name_is(token.name, FDT_CPU_NODE);
				if (same) {
					in_cpu = 1U;
					cpus++;
				}
			}

			/* Its properties come next. */
			continue;
		}

		/* A node closes; a cpu node must have had a rate to take. */
		if (token.kind == ZBL_FDT_TOKEN_END_NODE) {
			if (open == FDT_CPU_OPEN && in_cpu != 0U) {
				if (has_rate == 0U && hz != 0U) {
					fdt_refuse(error, "a cpu node has no clock-frequency");
					return MP1_FDT_FAILED;
				}

				/* The walk has left the cpu node. */
				in_cpu = 0U;
			}
			if (open == FDT_CPUS_OPEN)
				in_cpus = 0U;
			if (open == 0U) {
				fdt_refuse(error, "damaged device tree");
				return MP1_FDT_FAILED;
			}

			/* The node is closed. */
			open--;
			continue;
		}

		/* Only a cpu node's own clock-frequency is wanted. */
		if (open != FDT_CPU_OPEN || in_cpu == 0U)
			continue;
		same = zbl_fdt_name_is(token.name, FDT_CLOCK);
		if (!same)
			continue;

		/* It must be a 32-bit number. */
		found.value = token.value;
		found.length = token.length;
		status = fdt_check_value(&found, 0U, FDT_RATE_BYTES, "", "a cpu node's clock-frequency is not 4 bytes", error);
		if (status != MP1_FDT_OK)
			return MP1_FDT_FAILED;

		/* Writes the rate on the writing walk. */
		has_rate = 1U;
		if (writable != NULL)
			fdt_write_rate(writable, &found, hz, differs);
	}

	/* A tree with no cpu node has nowhere to say the rate. */
	if (cpus == 0U && hz != 0U) {
		fdt_refuse(error, "no cpu node");
		return MP1_FDT_FAILED;
	}

	/* Succeeded: every cpu node was gone over. */
	return MP1_FDT_OK;
}

/* Writes a clock rate into a checked property, if the tree has it. */
static void
fdt_write_rate(
	uint8_t *tree,
	const struct zbl_fdt_property *found,
	uint32_t hz,
	uint32_t *differs)
{
	uint8_t *place;
	uint32_t before;

	/* A tree without the property has nothing to write. */
	if (found->value == NULL)
		return;

	/* The property's value inside the tree, which the caller owns. */
	place = tree + (found->value - tree);
	before = zbl_fdt_be32(place);
	if (before != hz)
		*differs = 1U;
	zbl_fdt_put_be32(place, hz);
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
