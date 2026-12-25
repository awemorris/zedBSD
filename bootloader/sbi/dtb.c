/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The firmware's reading of the flattened device tree.
 *
 * The firmware checks the tree's header and reservation list, copies it,
 * adds the reservation of its own memory, and reads the few facts it needs:
 * the memory, the UART, the CLINT, the time base, the harts and the reset
 * devices.  Every access stays inside the blocks the header describes, so a
 * damaged tree is refused rather than read past.  The code is pure and also
 * runs in the host tests.
 */

#include "sbi.h"

/*
 * The header's words and the structure block's tokens.
 *
 * Values referenced: Devicetree Specification v0.4, section 5.2 (the
 * header), section 5.3 (the memory reservation block) and section 5.4.1
 * (the structure block's tokens).
 */
#define DTB_MAGIC			0xd00dfeedU
#define DTB_HEADER_BYTES		40U
#define DTB_HEADER_MAGIC		0U
#define DTB_HEADER_TOTALSIZE		4U
#define DTB_HEADER_OFF_STRUCT		8U
#define DTB_HEADER_OFF_STRINGS		12U
#define DTB_HEADER_OFF_RESERVE		16U
#define DTB_HEADER_VERSION		20U
#define DTB_HEADER_LAST_COMPATIBLE	24U
#define DTB_HEADER_SIZE_STRINGS		32U
#define DTB_HEADER_SIZE_STRUCT		36U
#define DTB_VERSION_SIZED		17U
#define DTB_RESERVE_BYTES		16U
#define DTB_TOKEN_BEGIN_NODE		1U
#define DTB_TOKEN_END_NODE		2U
#define DTB_TOKEN_PROP			3U
#define DTB_TOKEN_NOP			4U
#define DTB_TOKEN_END			9U

/* The deepest node the reader follows, the root being at depth 0. */
#define DTB_MAX_DEPTH			16U

/* The longest node path the reader compares, with its NUL. */
#define DTB_PATH_BYTES			256U

/*
 * The cell counts a child has where its parent says nothing.
 *
 * Values referenced: Devicetree Specification v0.4, section 2.3.5.
 */
#define DTB_ADDRESS_CELLS_DEFAULT	2U
#define DTB_SIZE_CELLS_DEFAULT		1U

/*
 * The properties the reader keeps of a node, in the order of
 * dtb_property_names.
 */
enum dtb_slot {
	DTB_SLOT_ADDRESS_CELLS,
	DTB_SLOT_SIZE_CELLS,
	DTB_SLOT_TIMEBASE,
	DTB_SLOT_REG,
	DTB_SLOT_COMPATIBLE,
	DTB_SLOT_STATUS,
	DTB_SLOT_DEVICE_TYPE,
	DTB_SLOT_ENABLE_METHOD,
	DTB_SLOT_RELEASE_ADDRESS,
	DTB_SLOT_REG_SHIFT,
	DTB_SLOT_REG_IO_WIDTH,
	DTB_SLOT_RESET_VECTOR,
	DTB_SLOT_RANGES,
	DTB_SLOT_COUNT
};

/*
 * One token of the structure block, as dtb_next() reads it.
 */
struct dtb_token {
	uint32_t kind;			/* a DTB_TOKEN_ value */
	const char *name;		/* a node's or property's name */
	const uint8_t *value;		/* a property's value */
	uint32_t length;		/* the property's value's bytes */
};

/*
 * A place in the structure block, with the blocks it may read.
 */
struct dtb_cursor {
	const uint8_t *structure;
	const uint8_t *strings;
	uint32_t structure_bytes;
	uint32_t strings_bytes;
	uint32_t offset;
};

/*
 * One property a node has, or a null value when it lacks it.
 */
struct dtb_property {
	const uint8_t *value;
	uint32_t length;
};

/*
 * A node the reader is inside: its path's length and the properties that
 * matter.  The node is judged when it ends; what it gives its children (the
 * cell counts and translation) is decided when the first child begins,
 * since every property precedes the children.
 */
struct dtb_node {
	uint32_t path_length;		/* bytes of the path without its NUL */
	uint32_t address_cells;		/* what this node gives its children */
	uint32_t size_cells;
	int translatable;		/* 1: a child's reg is a processor address */
	int name_is_cpus;		/* 1: the /cpus node */
	struct dtb_property properties[DTB_SLOT_COUNT];
};

/* The names of the properties kept, one per slot. */
static const char *const dtb_property_names[DTB_SLOT_COUNT] = {
	"#address-cells",
	"#size-cells",
	"timebase-frequency",
	"reg",
	"compatible",
	"status",
	"device_type",
	"enable-method",
	"cpu-release-addr",
	"reg-shift",
	"reg-io-width",
	"lumiere,reset-vector",
	"ranges",
};

/*
 * The nodes open while sbi_dtb_scan() walks, the root first.
 *
 * Only the boot hart scans, before any other hart runs, so one array serves
 * and keeps the walk's stack use small.
 */
static struct dtb_node dtb_nodes[DTB_MAX_DEPTH];

/*
 * The path of the innermost open node, NUL-terminated, and the path
 * /chosen's stdout-path names (empty: none).  Both belong to the scan.
 */
static char dtb_path[DTB_PATH_BYTES];
static char dtb_console_path[DTB_PATH_BYTES];

/*
 * The first ns16550a of the tree, which stands in when the console path names
 * none; only its UART fields are used, and base 0 means none was seen.  It
 * belongs to the scan.
 */
static struct sbi_machine dtb_first_uart;

/*
 * 1 once the node the console path names proved not to be an ns16550a: the
 * firmware then has no console, as no other UART stands in for that node.
 * It belongs to the scan.
 */
static int dtb_console_foreign;

static int dtb_next(struct dtb_cursor *cursor, struct dtb_token *token);
static void dtb_open_cursor(const uint8_t *tree, struct dtb_cursor *cursor);
static uint32_t dtb_be32(const uint8_t *bytes);
static uint64_t dtb_be64(const uint8_t *bytes);
static void dtb_put_be32(uint8_t *bytes, uint32_t number);
static void dtb_put_be64(uint8_t *bytes, uint64_t number);
static int dtb_name_is(const char *name, const char *wanted);
static int dtb_node_name_is(const char *name, const char *wanted);
static void dtb_path_enter(uint32_t depth, const char *name);
static void dtb_path_leave(uint32_t depth);
static void dtb_pass_on(uint32_t depth);
static int dtb_find_property(const uint8_t *tree, const char *path, const char *property, struct dtb_property *found);
static void dtb_find_console(const uint8_t *tree);
static uint32_t dtb_cell_count(const struct dtb_property *property, uint32_t fallback);
static uint32_t dtb_cell(const struct dtb_property *property, uint32_t fallback);
static int dtb_enabled(const struct dtb_node *node);
static int dtb_compatible(const struct dtb_node *node, const char *wanted);
static int dtb_reg(const struct dtb_node *node, const struct dtb_node *parent, uint32_t index, uint64_t *base, uint64_t *size);
static void dtb_record_property(struct dtb_node *node, const char *name, const uint8_t *value, uint32_t length);
static int dtb_evaluate(uint32_t depth, struct sbi_machine *machine);
static int dtb_evaluate_cpu(const struct dtb_node *node, const struct dtb_node *parent, struct sbi_machine *machine);
static int dtb_evaluate_device(const struct dtb_node *node, const struct dtb_node *parent, struct sbi_machine *machine);
static void dtb_clear_node(struct dtb_node *node);

/*
 * Accepts a tree whose header, blocks and reservation list lie within limit
 * bytes.
 *
 * Procedure referenced: Devicetree Specification v0.4, sections 5.2 and
 * 5.3 (the header's offsets and the reservation list ended by a zero entry).
 */
int
sbi_dtb_check(
	const void *blob,
	size_t limit)
{
	const uint8_t *tree;
	uint32_t magic;
	uint32_t total;
	uint32_t version;
	uint32_t compatible;
	uint32_t structure_offset;
	uint32_t structure_bytes;
	uint32_t strings_offset;
	uint32_t strings_bytes;
	uint32_t reserve_offset;
	uint64_t base;
	uint64_t size;
	uint64_t offset;

	/* Refuses what cannot hold a header. */
	tree = blob;
	if (tree == NULL || limit < DTB_HEADER_BYTES)
		return SBI_DTB_BAD;

	/* Refuses what is not a tree, or one larger than the bytes given. */
	magic = dtb_be32(tree + DTB_HEADER_MAGIC);
	total = dtb_be32(tree + DTB_HEADER_TOTALSIZE);
	if (magic != DTB_MAGIC)
		return SBI_DTB_BAD;

	/* The size must hold the header and stay within the bytes given. */
	if (total < DTB_HEADER_BYTES || total > limit)
		return SBI_DTB_BAD;

	/* Refuses a format whose header does not size its blocks, or a later one. */
	version = dtb_be32(tree + DTB_HEADER_VERSION);
	compatible = dtb_be32(tree + DTB_HEADER_LAST_COMPATIBLE);
	if (version < DTB_VERSION_SIZED || compatible > DTB_VERSION_SIZED)
		return SBI_DTB_BAD;

	/* Refuses a structure block that is misaligned or leaves the tree. */
	structure_offset = dtb_be32(tree + DTB_HEADER_OFF_STRUCT);
	structure_bytes = dtb_be32(tree + DTB_HEADER_SIZE_STRUCT);
	if ((structure_offset & 3U) != 0 || (structure_bytes & 3U) != 0)
		return SBI_DTB_BAD;

	/* It lies after the header and ends inside the tree. */
	if (structure_offset < DTB_HEADER_BYTES || (uint64_t)structure_offset + structure_bytes > total)
		return SBI_DTB_BAD;

	/* Refuses a strings block that leaves the tree. */
	strings_offset = dtb_be32(tree + DTB_HEADER_OFF_STRINGS);
	strings_bytes = dtb_be32(tree + DTB_HEADER_SIZE_STRINGS);
	if (strings_offset < DTB_HEADER_BYTES || (uint64_t)strings_offset + strings_bytes > total)
		return SBI_DTB_BAD;

	/* Walks the reservation list, which must end with its zero entry inside the tree. */
	reserve_offset = dtb_be32(tree + DTB_HEADER_OFF_RESERVE);
	if ((reserve_offset & 7U) != 0 || reserve_offset < DTB_HEADER_BYTES)
		return SBI_DTB_BAD;

	/* Looks for the zero entry. */
	for (offset = reserve_offset;
	     offset + DTB_RESERVE_BYTES <= total;
	     offset += DTB_RESERVE_BYTES) {
		/* The zero entry ends the list, and the tree is good. */
		base = dtb_be64(tree + offset);
		size = dtb_be64(tree + offset + 8U);
		if (base == 0 && size == 0)
			break;
	}

	/* The list ran off the tree without its end. */
	if (offset + DTB_RESERVE_BYTES > total)
		return SBI_DTB_BAD;

	/* Succeeded: the tree is sound. */
	return SBI_DTB_OK;
}

/*
 * Copies a tree the check accepts to a place of capacity bytes, which may
 * overlap it.
 */
int
sbi_dtb_move(
	void *destination,
	size_t capacity,
	const void *source)
{
	const uint8_t *from;
	uint8_t *to;
	uint32_t total;
	uint32_t index;
	int status;

	/* Refuses a source that is not a tree within the capacity. */
	from = source;
	to = destination;
	status = sbi_dtb_check(source, capacity);
	if (status != SBI_DTB_OK)
		return status;

	/* Copies in the direction that keeps an overlapping source intact. */
	total = dtb_be32(from + DTB_HEADER_TOTALSIZE);
	if (to < from) {
		for (index = 0; index < total; index++)
			to[index] = from[index];
	} else if (to > from) {
		for (index = total; index > 0; index--)
			to[index - 1U] = from[index - 1U];
	}

	/* Succeeded: the tree is at the destination. */
	return SBI_DTB_OK;
}

/*
 * Adds a memory reservation to the tree in place, unless it has it already.
 *
 * The entry goes where the list's zero entry is; everything from there on
 * moves up and the header's offsets and size follow, so the blocks keep the
 * specification's order.
 *
 * Procedure referenced: Devicetree Specification v0.4, sections 5.3 and 5.6
 * (the reservation block, and the order of the blocks).
 */
int
sbi_dtb_reserve(
	void *blob,
	size_t capacity,
	uint64_t base,
	uint64_t size)
{
	uint8_t *tree;
	uint32_t total;
	uint32_t structure_offset;
	uint32_t structure_bytes;
	uint32_t strings_offset;
	uint32_t strings_bytes;
	uint32_t reserve_offset;
	uint64_t position;
	uint64_t entry_base;
	uint64_t entry_size;
	uint64_t index;
	int status;

	/* Refuses a blob that is not a tree. */
	tree = blob;
	status = sbi_dtb_check(blob, capacity);
	if (status != SBI_DTB_OK)
		return status;

	/* Finds the zero entry, stopping early if the range is there already. */
	total = dtb_be32(tree + DTB_HEADER_TOTALSIZE);
	reserve_offset = dtb_be32(tree + DTB_HEADER_OFF_RESERVE);
	position = reserve_offset;
	for (;;) {
		/* Takes the next entry of the list, which the check proved ends. */
		entry_base = dtb_be64(tree + position);
		entry_size = dtb_be64(tree + position + 8U);
		if (entry_base == 0 && entry_size == 0)
			break;

		/* The same range is reserved already. */
		if (entry_base == base && entry_size == size)
			return SBI_DTB_OK;

		/* Steps to the next entry. */
		position += DTB_RESERVE_BYTES;
	}

	/* Refuses a tree with no room for one more entry. */
	if ((uint64_t)total + DTB_RESERVE_BYTES > capacity)
		return SBI_DTB_NO_SPACE;

	/* Refuses a tree whose blocks overlap the list it is about to move. */
	structure_offset = dtb_be32(tree + DTB_HEADER_OFF_STRUCT);
	structure_bytes = dtb_be32(tree + DTB_HEADER_SIZE_STRUCT);
	strings_offset = dtb_be32(tree + DTB_HEADER_OFF_STRINGS);
	strings_bytes = dtb_be32(tree + DTB_HEADER_SIZE_STRINGS);
	if (structure_offset < position + DTB_RESERVE_BYTES &&
	    (uint64_t)structure_offset + structure_bytes > reserve_offset)
		return SBI_DTB_BAD;

	/* The strings block must not overlap it either. */
	if (strings_offset < position + DTB_RESERVE_BYTES &&
	    (uint64_t)strings_offset + strings_bytes > reserve_offset)
		return SBI_DTB_BAD;

	/* Moves everything from the zero entry on up by one entry. */
	for (index = total; index > position; index--)
		tree[index + DTB_RESERVE_BYTES - 1U] = tree[index - 1U];

	/* Writes the new entry where the zero entry was. */
	dtb_put_be64(tree + position, base);
	dtb_put_be64(tree + position + 8U, size);

	/* The structure block moved if it lay after the new entry. */
	if (structure_offset >= position)
		dtb_put_be32(tree + DTB_HEADER_OFF_STRUCT, structure_offset + DTB_RESERVE_BYTES);

	/* The strings block moved likewise. */
	if (strings_offset >= position)
		dtb_put_be32(tree + DTB_HEADER_OFF_STRINGS, strings_offset + DTB_RESERVE_BYTES);

	/* The tree grew by one entry. */
	dtb_put_be32(tree + DTB_HEADER_TOTALSIZE, total + DTB_RESERVE_BYTES);

	/* Succeeded: the range is reserved. */
	return SBI_DTB_OK;
}

/*
 * Reads the machine's facts from a tree the check accepts.
 *
 * The machine must have the memory that holds the firmware, a CLINT and a
 * time base; a missing one gives SBI_DTB_MISSING, and a device below a node
 * that does not translate one to one gives SBI_DTB_TRANSLATED.  What the
 * walk found before is left in *machine either way.
 *
 * Procedure referenced: Devicetree Specification v0.4, sections 2.3 (the
 * standard properties), 3.3 (/aliases), 3.4 (/memory), 3.6 (/chosen), 3.7
 * and 3.8 (/cpus and its cpu nodes).
 */
int
sbi_dtb_scan(
	const void *blob,
	struct sbi_machine *machine)
{
	const uint8_t *tree;
	struct dtb_cursor cursor;
	struct dtb_token token;
	uint32_t depth;
	uint32_t index;
	int status;
	int result;

	/* Starts from a machine with nothing found. */
	tree = blob;
	machine->memory_base = 0;
	machine->memory_size = 0;
	machine->uart_base = 0;
	machine->uart_shift = 0;
	machine->uart_width = 1;
	machine->clint_base = 0;
	machine->timebase = 0;
	machine->hart_present = 0;
	for (index = 0; index < SBI_HART_MAX; index++)
		machine->release_address[index] = 0;

	/* No reset device is seen yet, and no first UART. */
	machine->test_base = 0;
	machine->sysregs_base = 0;
	machine->reset_vector = 0;
	dtb_first_uart.uart_base = 0;
	dtb_console_foreign = 0;

	/* Refuses a tree whose header does not hold up. */
	status = sbi_dtb_check(blob, SBI_DTB_CAPACITY);
	if (status != SBI_DTB_OK)
		return status;

	/* Finds the console's node path first, which may follow the node itself. */
	dtb_find_console(tree);

	/* Walks every node, keeping what each says until it ends. */
	dtb_open_cursor(tree, &cursor);
	depth = 0;
	result = SBI_DTB_OK;
	for (;;) {
		/* Takes the next token, refusing a damaged block. */
		status = dtb_next(&cursor, &token);
		if (status != SBI_DTB_OK)
			return status;

		/* The end token closes the walk. */
		if (token.kind == DTB_TOKEN_END)
			break;

		/* Follows the token's kind. */
		switch (token.kind) {
		case DTB_TOKEN_BEGIN_NODE:
			/* Refuses a tree deeper than the reader follows. */
			if (depth >= DTB_MAX_DEPTH)
				return SBI_DTB_BAD;

			/* The parent has all its properties: settle what it gives its children. */
			if (depth > 0)
				dtb_pass_on(depth - 1U);

			/* Opens the node's record and extends the path with its name. */
			dtb_clear_node(&dtb_nodes[depth]);
			dtb_path_enter(depth, token.name);

			/* /cpus is remembered by its name, for its children are processors. */
			if (depth == 1)
				dtb_nodes[depth].name_is_cpus = dtb_node_name_is(token.name, "cpus");

			/* The walk is inside the node now. */
			depth++;
			break;
		case DTB_TOKEN_END_NODE:
			/* Refuses an end with no node open. */
			if (depth == 0)
				return SBI_DTB_BAD;

			/* Reads what the node said, then returns to its parent's path. */
			depth--;
			status = dtb_evaluate(depth, machine);
			if (status != SBI_DTB_OK)
				result = status;

			/* The path is the parent's again. */
			dtb_path_leave(depth);
			break;
		case DTB_TOKEN_PROP:
			/* Refuses a property outside every node. */
			if (depth == 0)
				return SBI_DTB_BAD;

			/* Keeps the properties the node may be judged by. */
			dtb_record_property(&dtb_nodes[depth - 1U], token.name, token.value, token.length);
			break;
		default:
			break;
		}
	}

	/* Refuses a block that ends inside a node. */
	if (depth != 0)
		return SBI_DTB_BAD;

	/* Takes the first UART when the console path named none. */
	if (machine->uart_base == 0 &&
	    dtb_first_uart.uart_base != 0 &&
	    !dtb_console_foreign) {
		machine->uart_base = dtb_first_uart.uart_base;
		machine->uart_shift = dtb_first_uart.uart_shift;
		machine->uart_width = dtb_first_uart.uart_width;
	}

	/* Reports a device that could not be translated. */
	if (result != SBI_DTB_OK)
		return result;

	/* Refuses a machine that lacks what the firmware cannot work without. */
	if (machine->memory_size == 0 ||
	    machine->clint_base == 0 ||
	    machine->timebase == 0)
		return SBI_DTB_MISSING;

	/* Succeeded: the machine is described. */
	return SBI_DTB_OK;
}

/*
 * Reads the next token of the structure block, refusing one that leaves the
 * block or names a string that does.
 */
static int
dtb_next(
	struct dtb_cursor *cursor,
	struct dtb_token *token)
{
	uint32_t kind;
	uint32_t remaining;
	uint32_t length;
	uint32_t name_offset;
	uint32_t index;
	uint64_t next;

	/* Skips the placeholders until a token that carries something. */
	for (;;) {
		/* Refuses a block that ends without its end token. */
		if (cursor->structure_bytes - cursor->offset < 4U)
			return SBI_DTB_BAD;

		/* Takes the token. */
		kind = dtb_be32(cursor->structure + cursor->offset);
		cursor->offset += 4U;
		if (kind != DTB_TOKEN_NOP)
			break;
	}

	/* A token has no name and no value until one is read. */
	token->kind = kind;
	token->name = NULL;
	token->value = NULL;
	token->length = 0;
	remaining = cursor->structure_bytes - cursor->offset;

	/* Reads what follows the token. */
	switch (kind) {
	case DTB_TOKEN_BEGIN_NODE:
		/* Finds the name's NUL within the block. */
		for (index = 0; index < remaining; index++) {
			if (cursor->structure[cursor->offset + index] == 0)
				break;
		}

		/* A name with no end in the block is damage. */
		if (index == remaining)
			return SBI_DTB_BAD;

		/* Steps past the name and its padding. */
		token->name = (const char *)(cursor->structure + cursor->offset);
		next = ((uint64_t)cursor->offset + index + 1U + 3U) & ~(uint64_t)3U;
		if (next > cursor->structure_bytes)
			return SBI_DTB_BAD;

		/* The next token starts there. */
		cursor->offset = (uint32_t)next;
		break;
	case DTB_TOKEN_PROP:
		/* Refuses a property header or value that runs off the block. */
		if (remaining < 8U)
			return SBI_DTB_BAD;

		/* The value's length and the name's place come first. */
		length = dtb_be32(cursor->structure + cursor->offset);
		name_offset = dtb_be32(cursor->structure + cursor->offset + 4U);
		if (length > remaining - 8U)
			return SBI_DTB_BAD;

		/* Finds the name's NUL within the strings block. */
		if (name_offset >= cursor->strings_bytes)
			return SBI_DTB_BAD;

		/* Looks for the name's end. */
		for (index = name_offset; index < cursor->strings_bytes; index++) {
			if (cursor->strings[index] == 0)
				break;
		}

		/* A name with no end in the block is damage. */
		if (index == cursor->strings_bytes)
			return SBI_DTB_BAD;

		/* Steps past the value and its padding. */
		token->name = (const char *)(cursor->strings + name_offset);
		token->value = cursor->structure + cursor->offset + 8U;
		token->length = length;
		next = ((uint64_t)cursor->offset + 8U + length + 3U) & ~(uint64_t)3U;
		if (next > cursor->structure_bytes)
			return SBI_DTB_BAD;

		/* The next token starts there. */
		cursor->offset = (uint32_t)next;
		break;
	case DTB_TOKEN_END_NODE:
	case DTB_TOKEN_END:
		break;
	default:
		/* The format has no other token. */
		return SBI_DTB_BAD;
	}

	/* Succeeded: the token is read. */
	return SBI_DTB_OK;
}

/* Puts a cursor at the start of a checked tree's structure block. */
static void
dtb_open_cursor(
	const uint8_t *tree,
	struct dtb_cursor *cursor)
{
	/* The blocks the header names, which the check proved lie in the tree. */
	cursor->structure = tree + dtb_be32(tree + DTB_HEADER_OFF_STRUCT);
	cursor->structure_bytes = dtb_be32(tree + DTB_HEADER_SIZE_STRUCT);
	cursor->strings = tree + dtb_be32(tree + DTB_HEADER_OFF_STRINGS);
	cursor->strings_bytes = dtb_be32(tree + DTB_HEADER_SIZE_STRINGS);
	cursor->offset = 0;
}

/* Reads a big-endian 32-bit cell. */
static uint32_t
dtb_be32(
	const uint8_t *bytes)
{
	uint32_t number;

	/* Assembles the cell most significant byte first. */
	number = (uint32_t)bytes[0] << 24;
	number |= (uint32_t)bytes[1] << 16;
	number |= (uint32_t)bytes[2] << 8;
	number |= (uint32_t)bytes[3];

	/* Succeeded: the cell's value. */
	return number;
}

/* Reads a big-endian 64-bit value of two cells. */
static uint64_t
dtb_be64(
	const uint8_t *bytes)
{
	uint64_t high;
	uint64_t low;

	/* Takes the high cell, then the low one. */
	high = dtb_be32(bytes);
	low = dtb_be32(bytes + 4U);

	/* Succeeded: the two cells joined. */
	return (high << 32) | low;
}

/* Writes a big-endian 32-bit cell. */
static void
dtb_put_be32(
	uint8_t *bytes,
	uint32_t number)
{
	/* Stores the most significant byte first. */
	bytes[0] = (uint8_t)(number >> 24);
	bytes[1] = (uint8_t)(number >> 16);
	bytes[2] = (uint8_t)(number >> 8);
	bytes[3] = (uint8_t)number;
}

/* Writes a big-endian 64-bit value. */
static void
dtb_put_be64(
	uint8_t *bytes,
	uint64_t number)
{
	/* Stores the high cell, then the low one. */
	dtb_put_be32(bytes, (uint32_t)(number >> 32));
	dtb_put_be32(bytes + 4U, (uint32_t)number);
}

/* Tells whether a NUL-terminated string is the wanted one. */
static int
dtb_name_is(
	const char *name,
	const char *wanted)
{
	uint32_t index;

	/* Compares up to the end of the wanted string. */
	for (index = 0; wanted[index] != '\0'; index++) {
		if (name[index] != wanted[index])
			return 0;
	}

	/* The name must end here too. */
	if (name[index] != '\0')
		return 0;

	/* Succeeded: the two are equal. */
	return 1;
}

/* Tells whether a node's name, without its unit address, is the wanted one. */
static int
dtb_node_name_is(
	const char *name,
	const char *wanted)
{
	uint32_t index;

	/* Compares up to the end of the wanted name. */
	for (index = 0; wanted[index] != '\0'; index++) {
		if (name[index] != wanted[index])
			return 0;
	}

	/* The name ends here, or its unit address begins. */
	if (name[index] != '\0' && name[index] != '@')
		return 0;

	/* Succeeded: the node has the name. */
	return 1;
}

/* Opens the node at depth, appending its name to the path of its parent; the root's path is empty. */
static void
dtb_path_enter(
	uint32_t depth,
	const char *name)
{
	uint32_t length;
	uint32_t index;

	/* The root adds nothing. */
	length = 0;
	if (depth > 0) {
		length = dtb_nodes[depth - 1U].path_length;

		/* A path too long to keep stops growing; no console path is that long. */
		if (length + 1U < DTB_PATH_BYTES) {
			dtb_path[length] = '/';
			length++;
		}

		/* Appends as much of the name as fits. */
		for (index = 0;
		     name[index] != '\0' && length + 1U < DTB_PATH_BYTES;
		     index++) {
			dtb_path[length] = name[index];
			length++;
		}
	}

	/* Terminates the path and keeps its length for the children. */
	dtb_path[length] = '\0';
	dtb_nodes[depth].path_length = length;
}

/* Returns the path to the parent of the node that ended at depth. */
static void
dtb_path_leave(
	uint32_t depth)
{
	/* The root has no parent to return to. */
	if (depth > 0)
		dtb_path[dtb_nodes[depth - 1U].path_length] = '\0';
}

/*
 * Decides what the node at depth gives its children: the cell counts, and
 * whether their addresses are processor addresses.
 *
 * Procedure referenced: Devicetree Specification v0.4, sections 2.3.5 and
 * 2.3.8 (the cell counts, and an empty ranges as a one-to-one translation).
 */
static void
dtb_pass_on(
	uint32_t depth)
{
	struct dtb_node *node;
	int identity;

	/* The cell counts the node names, or the specification's defaults. */
	node = &dtb_nodes[depth];
	node->address_cells = dtb_cell_count(&node->properties[DTB_SLOT_ADDRESS_CELLS], DTB_ADDRESS_CELLS_DEFAULT);
	node->size_cells = dtb_cell_count(&node->properties[DTB_SLOT_SIZE_CELLS], DTB_SIZE_CELLS_DEFAULT);

	/* The root's children have processor addresses; lower ones need empty ranges all the way. */
	identity = 0;
	if (node->properties[DTB_SLOT_RANGES].value != NULL && node->properties[DTB_SLOT_RANGES].length == 0)
		identity = 1;

	/* Settles whether the children's addresses are the processor's. */
	if (depth == 0)
		node->translatable = 1;
	else if (identity && dtb_nodes[depth - 1U].translatable)
		node->translatable = 1;
	else
		node->translatable = 0;
}

/*
 * Finds a property of the node at the path; found gets a null value when the
 * node or the property is absent.  The result is 0 only for a damaged tree.
 */
static int
dtb_find_property(
	const uint8_t *tree,
	const char *path,
	const char *property,
	struct dtb_property *found)
{
	struct dtb_cursor cursor;
	struct dtb_token token;
	uint32_t depth;
	int status;
	int same;

	/* Nothing is found yet. */
	found->value = NULL;
	found->length = 0;

	/* Walks the tree, keeping the path of the node it is in. */
	dtb_open_cursor(tree, &cursor);
	depth = 0;
	for (;;) {
		/* Takes the next token. */
		status = dtb_next(&cursor, &token);
		if (status != SBI_DTB_OK)
			return 0;

		/* The end token closes the walk. */
		if (token.kind == DTB_TOKEN_END)
			break;

		/* A node begins: one too deep to follow ends the search. */
		if (token.kind == DTB_TOKEN_BEGIN_NODE) {
			if (depth >= DTB_MAX_DEPTH)
				return 0;

			/* Extends the path with the node's name. */
			dtb_path_enter(depth, token.name);
			depth++;
			continue;
		}

		/* A node ends: its parent's path returns. */
		if (token.kind == DTB_TOKEN_END_NODE) {
			if (depth == 0)
				return 0;

			/* Takes the node's name off the path. */
			depth--;
			dtb_path_leave(depth);
			continue;
		}

		/* A property outside every node is damage. */
		if (depth == 0)
			return 0;

		/* The wanted property of the wanted node ends the search. */
		same = dtb_name_is(dtb_path, path);
		if (!same)
			continue;

		/* The node's other properties are passed over. */
		same = dtb_name_is(token.name, property);
		if (same) {
			found->value = token.value;
			found->length = token.length;
			break;
		}
	}

	/* Succeeded: the walk was sound. */
	return 1;
}

/*
 * Copies the node path /chosen's stdout-path names to dtb_console_path,
 * following an alias, or leaves it empty.
 *
 * Procedure referenced: Devicetree Specification v0.4, sections 3.3 and
 * 3.6 (stdout-path is a path or alias, with options after a colon).
 */
static void
dtb_find_console(
	const uint8_t *tree)
{
	struct dtb_property property;
	char name[DTB_PATH_BYTES];
	uint32_t length;
	uint32_t index;
	int sound;

	/* No console is named until one is read. */
	dtb_console_path[0] = '\0';

	/* Reads /chosen's stdout-path. */
	sound = dtb_find_property(tree, "/chosen", "stdout-path", &property);
	if (!sound || property.value == NULL)
		return;

	/* Takes the path or alias before any option. */
	length = 0;
	while (length < property.length &&
	       length + 1U < DTB_PATH_BYTES &&
	       property.value[length] != 0 &&
	       property.value[length] != ':') {
		name[length] = (char)property.value[length];
		length++;
	}

	/* An empty value names nothing. */
	name[length] = '\0';
	if (length == 0)
		return;

	/* A name that is not a path is an alias, whose value is the path. */
	if (name[0] != '/') {
		sound = dtb_find_property(tree, "/aliases", name, &property);
		if (!sound || property.value == NULL)
			return;

		/* Takes the path the alias stands for. */
		length = 0;
		while (length < property.length &&
		       length + 1U < DTB_PATH_BYTES &&
		       property.value[length] != 0) {
			name[length] = (char)property.value[length];
			length++;
		}

		/* Terminates it in the alias's place. */
		name[length] = '\0';
	}

	/* Keeps the path for the walk to match. */
	for (index = 0; index <= length; index++)
		dtb_console_path[index] = name[index];
}

/* Reads a cell count, the fallback standing for an absent or odd one. */
static uint32_t
dtb_cell_count(
	const struct dtb_property *property,
	uint32_t fallback)
{
	uint32_t count;

	/* Takes a one-cell value, refusing a count too large to use. */
	count = dtb_cell(property, fallback);
	if (count > 4U)
		return fallback;

	/* Succeeded: the count. */
	return count;
}

/* Reads a one-cell property, or gives the fallback. */
static uint32_t
dtb_cell(
	const struct dtb_property *property,
	uint32_t fallback)
{
	uint32_t number;

	/* A property that is missing or short says nothing. */
	if (property->value == NULL || property->length < 4U)
		return fallback;

	/* Reads the one cell. */
	number = dtb_be32(property->value);

	/* Succeeded: its first cell. */
	return number;
}

/* Tells whether a node is enabled: no status, or okay. */
static int
dtb_enabled(
	const struct dtb_node *node)
{
	const char *status;
	int okay;

	/* A node with no status is enabled. */
	if (node->properties[DTB_SLOT_STATUS].value == NULL)
		return 1;

	/* Only a terminated "okay" or "ok" keeps it. */
	status = (const char *)node->properties[DTB_SLOT_STATUS].value;
	okay = 0;
	if (node->properties[DTB_SLOT_STATUS].length == 5U)
		okay = dtb_name_is(status, "okay");
	else if (node->properties[DTB_SLOT_STATUS].length == 3U)
		okay = dtb_name_is(status, "ok");

	/* Anything else disables it. */
	return okay;
}

/* Tells whether a node's compatible list names wanted. */
static int
dtb_compatible(
	const struct dtb_node *node,
	const char *wanted)
{
	uint32_t start;
	uint32_t end;
	uint32_t index;
	int same;

	/* Compares each NUL-terminated entry of the list. */
	start = 0;
	while (start < node->properties[DTB_SLOT_COMPATIBLE].length) {
		/* Finds the entry's end. */
		end = start;
		while (end < node->properties[DTB_SLOT_COMPATIBLE].length && node->properties[DTB_SLOT_COMPATIBLE].value[end] != 0)
			end++;

		/* An entry with no end is not compared. */
		if (end == node->properties[DTB_SLOT_COMPATIBLE].length)
			break;

		/* Compares the entry with the wanted string. */
		same = 1;
		for (index = 0;
		     same && index <= end - start;
		     index++) {
			/* A byte that differs ends the match. */
			if (node->properties[DTB_SLOT_COMPATIBLE].value[start + index] != (uint8_t)wanted[index])
				same = 0;

			/* Nothing of the wanted string lies beyond its end. */
			if (wanted[index] == '\0')
				break;
		}

		/* The entry matches when the wanted string ends where it does. */
		if (same && wanted[end - start] == '\0')
			return 1;

		/* Steps to the next entry. */
		start = end + 1U;
	}

	/* No entry is the wanted one. */
	return 0;
}

/*
 * Reads pair number index of a node's reg with its parent's cell counts;
 * returns 0 when there is no such pair or its cells do not fit in 64 bits.
 */
static int
dtb_reg(
	const struct dtb_node *node,
	const struct dtb_node *parent,
	uint32_t index,
	uint64_t *base,
	uint64_t *size)
{
	uint32_t address_cells;
	uint32_t size_cells;
	uint32_t stride;
	uint32_t cell;
	uint64_t offset;
	uint64_t number;

	/* The cell counts decide the pair's width. */
	address_cells = parent->address_cells;
	size_cells = parent->size_cells;
	if (address_cells == 0 ||
	    address_cells > 2U ||
	    size_cells > 2U)
		return 0;

	/* Refuses a pair that lies beyond the property. */
	stride = (address_cells + size_cells) * 4U;
	offset = (uint64_t)index * stride;
	if (node->properties[DTB_SLOT_REG].value == NULL || offset + stride > node->properties[DTB_SLOT_REG].length)
		return 0;

	/* Joins the address's cells. */
	number = 0;
	for (cell = 0; cell < address_cells; cell++)
		number = (number << 32) | dtb_be32(node->properties[DTB_SLOT_REG].value + offset + cell * 4U);

	/* Hands the address to the caller. */
	*base = number;

	/* Joins the size's cells, none meaning no size. */
	number = 0;
	for (cell = 0; cell < size_cells; cell++)
		number = (number << 32) | dtb_be32(node->properties[DTB_SLOT_REG].value + offset + (address_cells + cell) * 4U);

	/* Hands the size to the caller. */
	*size = number;

	/* Succeeded: the pair is read. */
	return 1;
}

/* Keeps a property of a node when it is one the reader judges by. */
static void
dtb_record_property(
	struct dtb_node *node,
	const char *name,
	const uint8_t *value,
	uint32_t length)
{
	uint32_t slot;
	int same;

	/* Keeps the value in the slot of its name; other properties say nothing the firmware needs. */
	for (slot = 0; slot < DTB_SLOT_COUNT; slot++) {
		same = dtb_name_is(name, dtb_property_names[slot]);
		if (same) {
			node->properties[slot].value = value;
			node->properties[slot].length = length;
			break;
		}
	}
}

/*
 * Reads what the node that just ended says: it is at depth, with its parent
 * one level up.
 */
static int
dtb_evaluate(
	uint32_t depth,
	struct sbi_machine *machine)
{
	const struct dtb_node *node;
	const struct dtb_node *parent;
	uint64_t timebase;
	int status;

	/* The root has no parent to read its reg by. */
	node = &dtb_nodes[depth];
	if (depth == 0)
		return SBI_DTB_OK;

	/* The parent gives the widths and the translation. */
	parent = &dtb_nodes[depth - 1U];

	/* /cpus gives the time base, in one cell or two; its value fits in 32 bits. */
	if (node->name_is_cpus) {
		timebase = 0;
		if (node->properties[DTB_SLOT_TIMEBASE].value != NULL && node->properties[DTB_SLOT_TIMEBASE].length == 4U)
			timebase = dtb_be32(node->properties[DTB_SLOT_TIMEBASE].value);
		else if (node->properties[DTB_SLOT_TIMEBASE].value != NULL && node->properties[DTB_SLOT_TIMEBASE].length == 8U)
			timebase = dtb_be64(node->properties[DTB_SLOT_TIMEBASE].value);

		/* Keeps it when it fits. */
		if (timebase <= 0xffffffffULL)
			machine->timebase = (uint32_t)timebase;

		/* Succeeded: /cpus is read. */
		return SBI_DTB_OK;
	}

	/* A child of /cpus is a processor or a description of one. */
	if (parent->name_is_cpus) {
		status = dtb_evaluate_cpu(node, parent, machine);

		/* What the processor's node gave is the walk's. */
		return status;
	}

	/* Every other node may be memory or a device the firmware drives. */
	status = dtb_evaluate_device(node, parent, machine);
	if (status != SBI_DTB_OK)
		return status;

	/* Succeeded: the node is read. */
	return SBI_DTB_OK;
}

/*
 * Counts an enabled processor and its release address.
 *
 * Procedure referenced: Devicetree Specification v0.4, section 3.8 (the cpu
 * node's reg, status, enable-method and cpu-release-addr).
 */
static int
dtb_evaluate_cpu(
	const struct dtb_node *node,
	const struct dtb_node *parent,
	struct sbi_machine *machine)
{
	uint64_t hart;
	uint64_t unused;
	int read;
	int enabled;
	int is_cpu;
	int spin_table;

	/* Only a node that calls itself a cpu is one. */
	is_cpu = 0;
	if (node->properties[DTB_SLOT_DEVICE_TYPE].value != NULL && node->properties[DTB_SLOT_DEVICE_TYPE].length == 4U)
		is_cpu = dtb_name_is((const char *)node->properties[DTB_SLOT_DEVICE_TYPE].value, "cpu");

	/* A disabled processor is not counted either. */
	enabled = dtb_enabled(node);
	if (!is_cpu || !enabled)
		return SBI_DTB_OK;

	/* The reg is the hart's number; a hart the firmware cannot run is left out. */
	read = dtb_reg(node, parent, 0, &hart, &unused);
	if (!read || hart >= SBI_HART_MAX)
		return SBI_DTB_OK;

	/* Counts the hart. */
	machine->hart_present |= 1U << hart;

	/* A spin-table hart waits for the address at its release address. */
	spin_table = 0;
	if (node->properties[DTB_SLOT_ENABLE_METHOD].value != NULL && node->properties[DTB_SLOT_ENABLE_METHOD].length == 11U)
		spin_table = dtb_name_is((const char *)node->properties[DTB_SLOT_ENABLE_METHOD].value, "spin-table");

	/* Keeps its release address, a 64-bit value. */
	if (spin_table &&
	    node->properties[DTB_SLOT_RELEASE_ADDRESS].value != NULL &&
	    node->properties[DTB_SLOT_RELEASE_ADDRESS].length == 8U)
		machine->release_address[hart] = dtb_be64(node->properties[DTB_SLOT_RELEASE_ADDRESS].value);

	/* Succeeded: the hart is counted. */
	return SBI_DTB_OK;
}

/*
 * Records the memory, a UART, the CLINT, the test finisher or the system
 * registers from a node.
 */
static int
dtb_evaluate_device(
	const struct dtb_node *node,
	const struct dtb_node *parent,
	struct sbi_machine *machine)
{
	uint64_t base;
	uint64_t size;
	uint32_t index;
	uint32_t shift;
	uint32_t width;
	int read;
	int memory;
	int uart;
	int console;
	int clint;
	int test;
	int sysregs;
	int enabled;

	/* A disabled node is no device. */
	enabled = dtb_enabled(node);
	if (!enabled)
		return SBI_DTB_OK;

	/* The memory that holds the firmware, from whichever bank node has it. */
	memory = 0;
	if (node->properties[DTB_SLOT_DEVICE_TYPE].value != NULL && node->properties[DTB_SLOT_DEVICE_TYPE].length == 7U)
		memory = dtb_name_is((const char *)node->properties[DTB_SLOT_DEVICE_TYPE].value, "memory");

	/* A memory node holds no device. */
	if (memory) {
		/* Keeps the bank that holds the firmware's base. */
		for (index = 0;
		     ;
		     index++) {
			read = dtb_reg(node, parent, index, &base, &size);
			if (!read)
				break;

			/* The difference cannot wrap once the base is not above. */
			if (SBI_FIRMWARE_BASE >= base && SBI_FIRMWARE_BASE - base < size) {
				machine->memory_base = base;
				machine->memory_size = size;
			}
		}

		/* Succeeded: the banks are read. */
		return SBI_DTB_OK;
	}

	/* What the node is, if it is anything the firmware drives. */
	uart = dtb_compatible(node, "ns16550a");
	console = 0;
	if (dtb_console_path[0] != '\0')
		console = dtb_name_is(dtb_path, dtb_console_path);

	/* A console that is no 16550 is not touched as one. */
	if (console && !uart) {
		dtb_console_foreign = 1;
		console = 0;
	}

	/* The CLINT goes by either of two names. */
	clint = dtb_compatible(node, "riscv,clint0");
	if (!clint)
		clint = dtb_compatible(node, "sifive,clint0");

	/* The two reset devices; a node that is none of these is passed over. */
	test = dtb_compatible(node, "sifive,test0");
	sysregs = dtb_compatible(node, "lumiere,mp1-sysregs");
	if (!uart &&
	    !console &&
	    !clint &&
	    !test &&
	    !sysregs)
		return SBI_DTB_OK;

	/* A device behind a bus that does not translate one to one cannot be reached. */
	if (!parent->translatable)
		return SBI_DTB_TRANSLATED;

	/* A node with no address says nothing. */
	read = dtb_reg(node, parent, 0, &base, &size);
	if (!read)
		return SBI_DTB_OK;

	/* Keeps the UART's stride and access width. */
	if (uart || console) {
		shift = dtb_cell(&node->properties[DTB_SLOT_REG_SHIFT], 0);
		width = dtb_cell(&node->properties[DTB_SLOT_REG_IO_WIDTH], 1);
		/* A shift out of reason is taken as none. */
		if (shift > 4U)
			shift = 0;

		/* Only one byte and four bytes are accesses the console makes. */
		if (width != 4U)
			width = 1;

		/* The console's node wins over the first UART of the tree. */
		if (console) {
			machine->uart_base = base;
			machine->uart_shift = shift;
			machine->uart_width = width;
		} else if (dtb_first_uart.uart_base == 0) {
			dtb_first_uart.uart_base = base;
			dtb_first_uart.uart_shift = shift;
			dtb_first_uart.uart_width = width;
		}
	}

	/* Keeps the other devices' places. */
	if (clint)
		machine->clint_base = base;

	/* The finisher of the virt machine. */
	if (test)
		machine->test_base = base;

	/* The system registers, with the boot ROM's entry. */
	if (sysregs) {
		machine->sysregs_base = base;
		if (node->properties[DTB_SLOT_RESET_VECTOR].value != NULL && node->properties[DTB_SLOT_RESET_VECTOR].length == 8U)
			machine->reset_vector = dtb_be64(node->properties[DTB_SLOT_RESET_VECTOR].value);
	}

	/* Succeeded: the node is recorded. */
	return SBI_DTB_OK;
}

/* Forgets what a node slot held for an earlier node. */
static void
dtb_clear_node(
	struct dtb_node *node)
{
	uint32_t slot;

	/* The cell counts its children get unless it says otherwise. */
	node->path_length = 0;
	node->address_cells = DTB_ADDRESS_CELLS_DEFAULT;
	node->size_cells = DTB_SIZE_CELLS_DEFAULT;
	node->translatable = 0;
	node->name_is_cpus = 0;

	/* No property has been seen. */
	for (slot = 0; slot < DTB_SLOT_COUNT; slot++) {
		node->properties[slot].value = NULL;
		node->properties[slot].length = 0;
	}
}
