/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host check of the cell counts in the HAL's device tree readers.
 *
 * The riscv64, riscv32 and armv7 readers read the same small tree while its
 * #address-cells and #size-cells hold every pair of a list of numbers, most
 * of which no whole tree has.  A reader must take the counts up to four and
 * must read no memory or processor with a larger one.  Each copy of the
 * tree is exactly as long as the tree, so that the address sanitizer stops
 * a read past its end.
 *
 * It also checks that a tree whose block of names does not end with a zero
 * is refused, and that a tree without names is not.
 *
 *   hal-fdt-cells-host-test tree.dtb
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hal/armv7/fdt.h"
#include "hal/riscv32/fdt.h"
#include "hal/riscv64/fdt.h"

/* The longest tree the check takes, and the most cell counts in one. */
#define TREE_ROOM		65536U
#define COUNTS_MAX		32U

/* The words of a tree's header the check reads, and a property's token. */
#define HEADER_STRUCTURE	2U
#define HEADER_STRINGS		3U
#define HEADER_STRINGS_SIZE	8U
#define HEADER_STRUCTURE_SIZE	9U
#define TOKEN_PROPERTY		3U

/* The most cells of one number that a reader takes. */
#define CELLS_MAX		4U

/* What a reader made of the tree. */
struct outcome {
	int status;
	unsigned memory_count;
	unsigned cpu_count;
	uint64_t memory_base;
	uint64_t memory_size;
};

/* One of the three readers. */
struct reader {
	const char *name;
	void (*read)(const unsigned char *blob, size_t size, struct outcome *outcome);
};

/* The numbers each count is given: whole ones, the first bad one and those whose sums overflow. */
static const uint32_t numbers[] = {
	0U, 1U, 2U, 3U, 4U, 5U, 255U, 256U, 257U, 258U,
	0x1fffffffU, 0x3ffffffeU, 0x3fffffffU, 0x40000000U, 0x40000001U, 0x40000002U,
	0x7fffffffU, 0x80000000U, 0x80000001U, 0x80000002U,
	0xbfffffffU, 0xc0000001U, 0xfffffffdU, 0xfffffffeU, 0xffffffffU
};

#define NUMBER_COUNT		(sizeof(numbers) / sizeof(numbers[0]))

/* How many checks failed, and how many ran. */
static unsigned failures;
static unsigned checks;

static void check(int condition, const char *reader, const char *name, uint32_t address_cells, uint32_t size_cells);
static uint32_t get_word(const unsigned char *bytes);
static void put_word(unsigned char *bytes, uint32_t number);
static unsigned find_counts(const unsigned char *blob, const char *name, size_t *places);
static void read_riscv64(const unsigned char *blob, size_t size, struct outcome *outcome);
static void read_riscv32(const unsigned char *blob, size_t size, struct outcome *outcome);
static void read_armv7(const unsigned char *blob, size_t size, struct outcome *outcome);
static void check_pair(const struct reader *reader, const unsigned char *tree, size_t size, uint32_t address_cells, uint32_t size_cells);
static void check_single(const struct reader *reader, const unsigned char *tree, size_t size);
static void check_names(const struct reader *reader, const unsigned char *tree, size_t size);

/* The readers the check runs. */
static const struct reader readers[] = {
	{ "riscv64", read_riscv64 },
	{ "riscv32", read_riscv32 },
	{ "armv7", read_armv7 }
};

#define READER_COUNT		(sizeof(readers) / sizeof(readers[0]))

/* Loads the tree and gives its counts every pair of numbers. */
int
main(
	int argc,
	char **argv)
{
	static unsigned char tree[TREE_ROOM];
	struct outcome outcome;
	size_t size;
	size_t address;
	size_t length;
	unsigned reader;
	FILE *file;

	/* Needs the tree. */
	if (argc != 2)
		return 2;
	file = fopen(argv[1], "rb");
	if (file == NULL)
		return 2;
	size = fread(tree, 1, sizeof(tree), file);
	fclose(file);

	/* Runs every reader. */
	for (reader = 0; reader < READER_COUNT; reader++) {
		/* The tree as it is: one memory of 1 GiB at 2 GiB and one processor. */
		readers[reader].read(tree, size, &outcome);
		check(outcome.status == 0, readers[reader].name, "the whole tree is read", 2U, 2U);
		check(outcome.memory_count == 1U && outcome.memory_base == 0x80000000ULL && outcome.memory_size == 0x40000000ULL,
		      readers[reader].name, "the whole tree's memory", 2U, 2U);
		check(outcome.cpu_count == 1U, readers[reader].name, "the whole tree's processor", 2U, 2U);

		/* The same tree with every pair of counts, everywhere and in one place. */
		for (address = 0; address < NUMBER_COUNT; address++) {
			for (length = 0; length < NUMBER_COUNT; length++)
				check_pair(&readers[reader], tree, size, numbers[address], numbers[length]);
		}
		check_single(&readers[reader], tree, size);

		/* The tree with names that do not end, and one without names. */
		check_names(&readers[reader], tree, size);
	}

	/* Reports the count, and failure if any check failed. */
	printf("%u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;
	return 0;
}

/* Counts one check and names it when it fails. */
static void
check(
	int condition,
	const char *reader,
	const char *name,
	uint32_t address_cells,
	uint32_t size_cells)
{
	/* A check that holds is only counted. */
	checks++;
	if (condition)
		return;

	/* Names the failure and the counts it happened with. */
	failures++;
	printf("FAIL: %s: %s (address cells 0x%x, size cells 0x%x)\n", reader, name, (unsigned)address_cells, (unsigned)size_cells);
}

/* Reads a big-endian word. */
static uint32_t
get_word(
	const unsigned char *bytes)
{
	/* Succeeded: the word. */
	return ((uint32_t)bytes[0] << 24) | ((uint32_t)bytes[1] << 16) | ((uint32_t)bytes[2] << 8) | bytes[3];
}

/* Writes a big-endian word. */
static void
put_word(
	unsigned char *bytes,
	uint32_t number)
{
	bytes[0] = (unsigned char)(number >> 24);
	bytes[1] = (unsigned char)(number >> 16);
	bytes[2] = (unsigned char)(number >> 8);
	bytes[3] = (unsigned char)number;
}

/* Finds the values of every one-cell property of a name. */
static unsigned
find_counts(
	const unsigned char *blob,
	const char *name,
	size_t *places)
{
	const char *strings;
	size_t offset;
	size_t end;
	unsigned count;
	uint32_t place;
	int difference;

	/* Looks at each word of the structure for such a property's token. */
	offset = get_word(blob + HEADER_STRUCTURE * 4U);
	end = offset + get_word(blob + HEADER_STRUCTURE_SIZE * 4U);
	strings = (const char *)blob + get_word(blob + HEADER_STRINGS * 4U);
	count = 0;
	for (; offset + 16U <= end && count < COUNTS_MAX; offset += 4U) {
		/* Skips a word that is not a one-cell property's token. */
		if (get_word(blob + offset) != TOKEN_PROPERTY || get_word(blob + offset + 4U) != 4U)
			continue;

		/* Skips a property of another name. */
		place = get_word(blob + offset + 8U);
		if (place >= 1024U)
			continue;
		difference = strcmp(strings + place, name);
		if (difference != 0)
			continue;

		/* Keeps the value's place. */
		places[count] = offset + 12U;
		count++;
	}

	/* Succeeded: how many there are. */
	return count;
}

/* Reads the tree as the riscv64 HAL does. */
static void
read_riscv64(
	const unsigned char *blob,
	size_t size,
	struct outcome *outcome)
{
	static struct riscv64_fdt_info info;

	memset(&info, 0, sizeof(info));
	outcome->status = riscv64_fdt_parse(blob, size, &info);
	outcome->memory_count = info.memory_count;
	outcome->cpu_count = info.cpu_count;
	outcome->memory_base = info.memory[0].base;
	outcome->memory_size = info.memory[0].size;
}

/* Reads the tree as the riscv32 HAL does. */
static void
read_riscv32(
	const unsigned char *blob,
	size_t size,
	struct outcome *outcome)
{
	static struct riscv32_fdt_info info;

	memset(&info, 0, sizeof(info));
	outcome->status = riscv32_fdt_parse(blob, size, &info);
	outcome->memory_count = info.memory_count;
	outcome->cpu_count = info.cpu_count;
	outcome->memory_base = info.memory[0].base;
	outcome->memory_size = info.memory[0].size;
}

/* Reads the tree as the armv7 HAL does. */
static void
read_armv7(
	const unsigned char *blob,
	size_t size,
	struct outcome *outcome)
{
	static struct armv7_fdt_info info;

	memset(&info, 0, sizeof(info));
	outcome->status = armv7_fdt_parse(blob, size, &info);
	outcome->memory_count = info.memory_count;
	outcome->cpu_count = info.cpu_count;
	outcome->memory_base = info.memory[0].base;
	outcome->memory_size = info.memory[0].size;
}

/* Reads a copy of the tree whose counts all hold one pair of numbers. */
static void
check_pair(
	const struct reader *reader,
	const unsigned char *tree,
	size_t size,
	uint32_t address_cells,
	uint32_t size_cells)
{
	struct outcome outcome;
	size_t places[COUNTS_MAX];
	unsigned char *copy;
	unsigned count;
	unsigned index;

	/* Makes the copy, exactly as long as the tree. */
	copy = malloc(size);
	if (copy == NULL)
		exit(2);
	memcpy(copy, tree, size);
	count = find_counts(tree, "#address-cells", places);
	for (index = 0; index < count; index++)
		put_word(copy + places[index], address_cells);
	count = find_counts(tree, "#size-cells", places);
	for (index = 0; index < count; index++)
		put_word(copy + places[index], size_cells);

	/* Reads it. */
	memset(&outcome, 0, sizeof(outcome));
	reader->read(copy, size, &outcome);
	free(copy);

	/* No memory is read with a count that is too large. */
	if (address_cells > CELLS_MAX || size_cells > CELLS_MAX)
		check(outcome.memory_count == 0U, reader->name, "no memory with a count too large", address_cells, size_cells);

	/* A processor's reg has an address alone. */
	if (address_cells > CELLS_MAX)
		check(outcome.cpu_count == 0U, reader->name, "no processor with a count too large", address_cells, size_cells);

	/* Four cells are the most that one address has. */
	if (address_cells == CELLS_MAX)
		check(outcome.cpu_count == 1U, reader->name, "a processor's address of four cells", address_cells, size_cells);

	/* The memory's four cells are also three of an address and one of a size. */
	if (address_cells == 3U && size_cells == 1U) {
		check(outcome.memory_count == 1U && outcome.memory_base == 0x8000000000000000ULL && outcome.memory_size == 0x40000000ULL,
		      reader->name, "a memory of three cells and one", address_cells, size_cells);
	}
}

/* Reads copies of the tree in which one count alone holds each number. */
static void
check_single(
	const struct reader *reader,
	const unsigned char *tree,
	size_t size)
{
	static const char *const names[] = { "#address-cells", "#size-cells" };
	struct outcome outcome;
	size_t places[COUNTS_MAX];
	unsigned char *copy;
	unsigned count;
	unsigned index;
	unsigned name;
	unsigned number;

	/* Gives each count of each name each number in turn. */
	for (name = 0; name < 2U; name++) {
		count = find_counts(tree, names[name], places);
		check(count == 4U, reader->name, "the tree has four of each count", count, name);
		for (index = 0; index < count; index++) {
			for (number = 0; number < NUMBER_COUNT; number++) {
				/* Reads the copy; the sanitizer judges the reads. */
				copy = malloc(size);
				if (copy == NULL)
					exit(2);
				memcpy(copy, tree, size);
				put_word(copy + places[index], numbers[number]);
				reader->read(copy, size, &outcome);
				free(copy);
				checks++;
			}
		}
	}
}

/* Reads trees whose block of names does not end with a zero, and one that has no names. */
static void
check_names(
	const struct reader *reader,
	const unsigned char *tree,
	size_t size)
{
	/*
	 * A tree of the root node alone: the header, the end of the
	 * reservations, and the tokens that begin and end the node and the
	 * structure.  Its empty block of names is at its end, after a byte
	 * that is not zero.
	 */
	static const uint32_t bare[] = {
		0xd00dfeedU, 72U, 56U, 72U, 40U, 17U, 16U, 0U, 0U, 16U,
		0U, 0U, 0U, 0U,
		1U, 0U, 2U, 9U
	};
	struct outcome outcome;
	unsigned char *copy;
	uint32_t strings_size;
	size_t end;
	unsigned word;

	/* Finds where the names end, and that they are the last of the tree. */
	strings_size = get_word(tree + HEADER_STRINGS_SIZE * 4U);
	end = get_word(tree + HEADER_STRINGS * 4U) + (size_t)strings_size;
	check(end == size && strings_size > 1U, reader->name, "the names are the last of the tree", 0U, 0U);

	/* The last name runs to the end of the tree. */
	copy = malloc(size);
	if (copy == NULL)
		exit(2);
	memcpy(copy, tree, size);
	copy[end - 1U] = 'x';
	reader->read(copy, size, &outcome);
	free(copy);
	check(outcome.status != 0, reader->name, "names without a last zero are refused", 0U, 0U);

	/* The block of names ends inside its last name. */
	copy = malloc(size);
	if (copy == NULL)
		exit(2);
	memcpy(copy, tree, size);
	put_word(copy + HEADER_STRINGS_SIZE * 4U, strings_size - 1U);
	reader->read(copy, size, &outcome);
	free(copy);
	check(outcome.status != 0, reader->name, "names cut in the last one are refused", 0U, 0U);

	/* A tree without names has none that does not end. */
	copy = malloc(sizeof(bare));
	if (copy == NULL)
		exit(2);
	for (word = 0; word < sizeof(bare) / sizeof(bare[0]); word++)
		put_word(copy + word * 4U, bare[word]);
	reader->read(copy, sizeof(bare), &outcome);
	free(copy);
	check(outcome.status == 0, reader->name, "a tree without names is read", 0U, 0U);
}
