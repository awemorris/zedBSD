/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Walking a flattened device tree: the parts a boot loader and the firmware
 * share.
 *
 * zbl_fdt_check() accepts a tree only if its header's blocks and its
 * reservation list lie inside the bytes given, and the walk then stays
 * inside those blocks, so a damaged tree is refused rather than read past.
 * The code keeps no state and allocates nothing.
 */

#include "fdt-walk.h"

/*
 * Accepts a tree whose header, blocks and reservation list lie within limit
 * bytes.
 *
 * Procedure referenced: Devicetree Specification v0.4, sections 5.2 and
 * 5.3 (the header's offsets and the reservation list ended by a zero entry).
 */
int
zbl_fdt_check(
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
	if (tree == NULL || limit < ZBL_FDT_HEADER_BYTES)
		return ZBL_FDT_BAD;

	/* Refuses what is not a tree, or one larger than the bytes given. */
	magic = zbl_fdt_be32(tree + ZBL_FDT_HEADER_MAGIC);
	total = zbl_fdt_be32(tree + ZBL_FDT_HEADER_TOTALSIZE);
	if (magic != ZBL_FDT_MAGIC)
		return ZBL_FDT_BAD;

	/* The size must hold the header and stay within the bytes given. */
	if (total < ZBL_FDT_HEADER_BYTES || total > limit)
		return ZBL_FDT_BAD;

	/* Refuses a format whose header does not size its blocks, or a later one. */
	version = zbl_fdt_be32(tree + ZBL_FDT_HEADER_VERSION);
	compatible = zbl_fdt_be32(tree + ZBL_FDT_HEADER_LAST_COMPATIBLE);
	if (version < ZBL_FDT_VERSION_SIZED || compatible > ZBL_FDT_VERSION_SIZED)
		return ZBL_FDT_BAD;

	/* Refuses a structure block that is misaligned or leaves the tree. */
	structure_offset = zbl_fdt_be32(tree + ZBL_FDT_HEADER_OFF_STRUCT);
	structure_bytes = zbl_fdt_be32(tree + ZBL_FDT_HEADER_SIZE_STRUCT);
	if ((structure_offset & 3U) != 0 || (structure_bytes & 3U) != 0)
		return ZBL_FDT_BAD;

	/* It lies after the header and ends inside the tree. */
	if (structure_offset < ZBL_FDT_HEADER_BYTES || (uint64_t)structure_offset + structure_bytes > total)
		return ZBL_FDT_BAD;

	/* Refuses a strings block that leaves the tree. */
	strings_offset = zbl_fdt_be32(tree + ZBL_FDT_HEADER_OFF_STRINGS);
	strings_bytes = zbl_fdt_be32(tree + ZBL_FDT_HEADER_SIZE_STRINGS);
	if (strings_offset < ZBL_FDT_HEADER_BYTES || (uint64_t)strings_offset + strings_bytes > total)
		return ZBL_FDT_BAD;

	/* Walks the reservation list, which must end with its zero entry inside the tree. */
	reserve_offset = zbl_fdt_be32(tree + ZBL_FDT_HEADER_OFF_RESERVE);
	if ((reserve_offset & 7U) != 0 || reserve_offset < ZBL_FDT_HEADER_BYTES)
		return ZBL_FDT_BAD;

	/* Looks for the zero entry. */
	for (offset = reserve_offset;
	     offset + ZBL_FDT_RESERVE_BYTES <= total;
	     offset += ZBL_FDT_RESERVE_BYTES) {
		/* The zero entry ends the list, and the tree is good. */
		base = zbl_fdt_be64(tree + offset);
		size = zbl_fdt_be64(tree + offset + 8U);
		if (base == 0 && size == 0)
			break;
	}

	/* The list ran off the tree without its end. */
	if (offset + ZBL_FDT_RESERVE_BYTES > total)
		return ZBL_FDT_BAD;

	/* Succeeded: the tree is sound. */
	return ZBL_FDT_OK;
}

/*
 * Reads the next token of the structure block, refusing one that leaves the
 * block or names a string that does.
 */
int
zbl_fdt_next(
	struct zbl_fdt_cursor *cursor,
	struct zbl_fdt_token *token)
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
			return ZBL_FDT_BAD;

		/* Takes the token. */
		kind = zbl_fdt_be32(cursor->structure + cursor->offset);
		cursor->offset += 4U;
		if (kind != ZBL_FDT_TOKEN_NOP)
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
	case ZBL_FDT_TOKEN_BEGIN_NODE:
		/* Finds the name's NUL within the block. */
		for (index = 0; index < remaining; index++) {
			if (cursor->structure[cursor->offset + index] == 0)
				break;
		}

		/* A name with no end in the block is damage. */
		if (index == remaining)
			return ZBL_FDT_BAD;

		/* Steps past the name and its padding. */
		token->name = (const char *)(cursor->structure + cursor->offset);
		next = ((uint64_t)cursor->offset + index + 1U + 3U) & ~(uint64_t)3U;
		if (next > cursor->structure_bytes)
			return ZBL_FDT_BAD;

		/* The next token starts there. */
		cursor->offset = (uint32_t)next;
		break;
	case ZBL_FDT_TOKEN_PROP:
		/* Refuses a property header or value that runs off the block. */
		if (remaining < 8U)
			return ZBL_FDT_BAD;

		/* The value's length and the name's place come first. */
		length = zbl_fdt_be32(cursor->structure + cursor->offset);
		name_offset = zbl_fdt_be32(cursor->structure + cursor->offset + 4U);
		if (length > remaining - 8U)
			return ZBL_FDT_BAD;

		/* Finds the name's NUL within the strings block. */
		if (name_offset >= cursor->strings_bytes)
			return ZBL_FDT_BAD;

		/* Looks for the name's end. */
		for (index = name_offset; index < cursor->strings_bytes; index++) {
			if (cursor->strings[index] == 0)
				break;
		}

		/* A name with no end in the block is damage. */
		if (index == cursor->strings_bytes)
			return ZBL_FDT_BAD;

		/* Steps past the value and its padding. */
		token->name = (const char *)(cursor->strings + name_offset);
		token->value = cursor->structure + cursor->offset + 8U;
		token->length = length;
		next = ((uint64_t)cursor->offset + 8U + length + 3U) & ~(uint64_t)3U;
		if (next > cursor->structure_bytes)
			return ZBL_FDT_BAD;

		/* The next token starts there. */
		cursor->offset = (uint32_t)next;
		break;
	case ZBL_FDT_TOKEN_END_NODE:
	case ZBL_FDT_TOKEN_END:
		break;
	default:
		/* The format has no other token. */
		return ZBL_FDT_BAD;
	}

	/* Succeeded: the token is read. */
	return ZBL_FDT_OK;
}

/* Puts a cursor at the start of a checked tree's structure block. */
void
zbl_fdt_open_cursor(
	const uint8_t *tree,
	struct zbl_fdt_cursor *cursor)
{
	/* The blocks the header names, which the check proved lie in the tree. */
	cursor->structure = tree + zbl_fdt_be32(tree + ZBL_FDT_HEADER_OFF_STRUCT);
	cursor->structure_bytes = zbl_fdt_be32(tree + ZBL_FDT_HEADER_SIZE_STRUCT);
	cursor->strings = tree + zbl_fdt_be32(tree + ZBL_FDT_HEADER_OFF_STRINGS);
	cursor->strings_bytes = zbl_fdt_be32(tree + ZBL_FDT_HEADER_SIZE_STRINGS);
	cursor->offset = 0;
}

/* Reads a big-endian 32-bit cell. */
uint32_t
zbl_fdt_be32(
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
uint64_t
zbl_fdt_be64(
	const uint8_t *bytes)
{
	uint64_t high;
	uint64_t low;

	/* Takes the high cell, then the low one. */
	high = zbl_fdt_be32(bytes);
	low = zbl_fdt_be32(bytes + 4U);

	/* Succeeded: the two cells joined. */
	return (high << 32) | low;
}

/* Writes a big-endian 32-bit cell. */
void
zbl_fdt_put_be32(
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
void
zbl_fdt_put_be64(
	uint8_t *bytes,
	uint64_t number)
{
	/* Stores the high cell, then the low one. */
	zbl_fdt_put_be32(bytes, (uint32_t)(number >> 32));
	zbl_fdt_put_be32(bytes + 4U, (uint32_t)number);
}

/* Tells whether a NUL-terminated string is the wanted one. */
int
zbl_fdt_name_is(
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
int
zbl_fdt_node_name_is(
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

/*
 * Opens the node at depth, which is below ZBL_FDT_MAX_DEPTH, appending its
 * name to the path of its parent; the root's path is empty.
 */
void
zbl_fdt_path_enter(
	struct zbl_fdt_path *path,
	uint32_t depth,
	const char *name)
{
	uint32_t length;
	uint32_t index;

	/* The root adds nothing. */
	length = 0;
	if (depth > 0) {
		length = path->length[depth - 1U];

		/* A path too long to keep stops growing. */
		if (length + 1U < path->bytes) {
			path->text[length] = '/';
			length++;
		}

		/* Appends as much of the name as fits. */
		for (index = 0;
		     name[index] != '\0' && length + 1U < path->bytes;
		     index++) {
			path->text[length] = name[index];
			length++;
		}
	}

	/* Terminates the path and keeps its length for the children. */
	path->text[length] = '\0';
	path->length[depth] = length;
}

/* Returns the path to the parent of the node that ended at depth. */
void
zbl_fdt_path_leave(
	struct zbl_fdt_path *path,
	uint32_t depth)
{
	/* The root has no parent to return to. */
	if (depth > 0)
		path->text[path->length[depth - 1U]] = '\0';
}

/*
 * Finds a property of the node at node_path in a checked tree; found gets a
 * null value when the node or the property is absent.  The walk keeps its
 * place in path, whose buffer the caller gives.  The result is 0 only for a
 * damaged tree.
 */
int
zbl_fdt_find_property(
	const uint8_t *tree,
	const char *node_path,
	const char *property,
	struct zbl_fdt_path *path,
	struct zbl_fdt_property *found)
{
	struct zbl_fdt_cursor cursor;
	struct zbl_fdt_token token;
	uint32_t depth;
	int status;
	int same;

	/* Nothing is found yet. */
	found->value = NULL;
	found->length = 0;

	/* Walks the tree, keeping the path of the node it is in. */
	zbl_fdt_open_cursor(tree, &cursor);
	depth = 0;
	for (;;) {
		/* Takes the next token. */
		status = zbl_fdt_next(&cursor, &token);
		if (status != ZBL_FDT_OK)
			return 0;

		/* The end token closes the walk. */
		if (token.kind == ZBL_FDT_TOKEN_END)
			break;

		/* A node begins: one too deep to follow ends the search. */
		if (token.kind == ZBL_FDT_TOKEN_BEGIN_NODE) {
			if (depth >= ZBL_FDT_MAX_DEPTH)
				return 0;

			/* Extends the path with the node's name. */
			zbl_fdt_path_enter(path, depth, token.name);
			depth++;
			continue;
		}

		/* A node ends: its parent's path returns. */
		if (token.kind == ZBL_FDT_TOKEN_END_NODE) {
			if (depth == 0)
				return 0;

			/* Takes the node's name off the path. */
			depth--;
			zbl_fdt_path_leave(path, depth);
			continue;
		}

		/* A property outside every node is damage. */
		if (depth == 0)
			return 0;

		/* The wanted property of the wanted node ends the search. */
		same = zbl_fdt_name_is(path->text, node_path);
		if (!same)
			continue;

		/* The node's other properties are passed over. */
		same = zbl_fdt_name_is(token.name, property);
		if (same) {
			found->value = token.value;
			found->length = token.length;
			break;
		}
	}

	/* Succeeded: the walk was sound. */
	return 1;
}
