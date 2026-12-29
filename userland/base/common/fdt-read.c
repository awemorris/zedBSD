/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Read-only flattened device tree (FDT) reader for userland tools.
 */

#include "userland/base/common/fdt-read.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Magic number at the start of every device tree blob. */
#define FDT_MAGIC		0xd00dfeedU

/* Oldest header version carrying the strings block size. */
#define FDT_OLDEST_VERSION	17U

/* Size of a version 17 header in bytes. */
#define FDT_HEADER_SIZE		40U

/* Byte offsets of header fields. */
#define FDT_HDR_MAGIC		0U
#define FDT_HDR_TOTALSIZE	4U
#define FDT_HDR_OFF_STRUCT	8U
#define FDT_HDR_OFF_STRINGS	12U
#define FDT_HDR_VERSION		20U
#define FDT_HDR_LAST_COMP	24U
#define FDT_HDR_SIZE_STRINGS	32U
#define FDT_HDR_SIZE_STRUCT	36U

/* Structure block token codes. */
#define FDT_TOKEN_BEGIN_NODE	1U
#define FDT_TOKEN_END_NODE	2U
#define FDT_TOKEN_PROPERTY	3U
#define FDT_TOKEN_NOP		4U
#define FDT_TOKEN_END		9U

/*
 * One decoded token from the structure block.
 *
 * payload holds the byte offset of the node name or property value inside
 * the blob; next is the byte offset of the following token.
 */
struct fdt_token {
	uint32_t kind;
	uint32_t payload;
	uint32_t payload_length;
	uint32_t name_offset;
	uint32_t next;
};

static uint32_t read_be32(const uint8_t *bytes);
static int read_token(const struct fdt_read *fdt, uint32_t offset, struct fdt_token *token);
static int validate_string_offset(const struct fdt_read *fdt, uint32_t name_offset);
static int validate_tree(const struct fdt_read *fdt);
static int find_root(const struct fdt_read *fdt, uint32_t *root);
static int node_content(const struct fdt_read *fdt, uint32_t node, uint32_t *content);
static int property_name_is(const struct fdt_read *fdt, uint32_t name_offset, const char *name);
static int find_child_component(const struct fdt_read *fdt, uint32_t parent, const char *component, size_t component_length, uint32_t *child);

/*
 * Validates a device tree blob and initializes fdt to read from it.
 *
 * Checks the header fields, alignment, block ranges, NUL-terminated names,
 * and structural balance up to depth FDT_READ_MAX_DEPTH.
 */
int
fdt_read_open(
	struct fdt_read *fdt,
	const void *blob,
	size_t available)
{
	const uint8_t *bytes;
	uint32_t magic;
	uint32_t total_size;
	uint32_t version;
	uint32_t compatible_version;
	int error;

	/* Rejects missing outputs or a buffer smaller than a header. */
	if (fdt == NULL || blob == NULL)
		return EINVAL;
	if (available < FDT_HEADER_SIZE)
		return EINVAL;

	/* Rejects blobs without the FDT magic number. */
	bytes = (const uint8_t *)blob;
	magic = read_be32(bytes + FDT_HDR_MAGIC);
	if (magic != FDT_MAGIC)
		return EINVAL;

	/* Rejects a declared total size outside the caller's buffer. */
	total_size = read_be32(bytes + FDT_HDR_TOTALSIZE);
	if (total_size < FDT_HEADER_SIZE)
		return EINVAL;
	if ((size_t)total_size > available)
		return EINVAL;

	/* Requires version 17 compatibility so strings_size is present. */
	version = read_be32(bytes + FDT_HDR_VERSION);
	compatible_version = read_be32(bytes + FDT_HDR_LAST_COMP);
	if (version < FDT_OLDEST_VERSION || compatible_version > FDT_OLDEST_VERSION)
		return ENOTSUP;

	/* Records the header bounds before inspecting the blocks. */
	memset(fdt, 0, sizeof(*fdt));
	fdt->blob = bytes;
	fdt->size = total_size;
	fdt->structure_offset = read_be32(bytes + FDT_HDR_OFF_STRUCT);
	fdt->structure_size = read_be32(bytes + FDT_HDR_SIZE_STRUCT);
	fdt->strings_offset = read_be32(bytes + FDT_HDR_OFF_STRINGS);
	fdt->strings_size = read_be32(bytes + FDT_HDR_SIZE_STRINGS);

	/* Rejects a misaligned or out-of-range structure block. */
	if ((fdt->structure_offset & 3U) != 0U || (fdt->structure_size & 3U) != 0U)
		return EINVAL;
	if (fdt->structure_offset < FDT_HEADER_SIZE || fdt->structure_offset > total_size)
		return EINVAL;
	if (fdt->structure_size > total_size - fdt->structure_offset)
		return EINVAL;

	/* Rejects an out-of-range strings block. */
	if (fdt->strings_offset < FDT_HEADER_SIZE || fdt->strings_offset > total_size)
		return EINVAL;
	if (fdt->strings_size > total_size - fdt->strings_offset)
		return EINVAL;

	/* Validates the entire token stream, string names, and nesting depth. */
	error = validate_tree(fdt);
	if (error != 0) {
		memset(fdt, 0, sizeof(*fdt));
		return error;
	}

	/* Succeeded: the blob is safe to query. */
	return 0;
}

/*
 * Finds the node at the given slash-separated path.
 *
 * Accepts "/" for the root node and walks components from there.  Returns
 * ENOENT if any component does not match a child node.
 */
int
fdt_read_node_by_path(
	const struct fdt_read *fdt,
	const char *path,
	uint32_t *node)
{
	uint32_t current;
	uint32_t next_node;
	const char *cursor;
	const char *slash;
	size_t length;
	int error;

	/* Rejects missing handles or non-absolute paths. */
	if (fdt == NULL || path == NULL || node == NULL)
		return EINVAL;
	if (path[0] != '/')
		return EINVAL;

	/* Locates the root node where every absolute path starts. */
	error = find_root(fdt, &current);
	if (error != 0)
		return error;

	/* Walks each slash-separated component from the root downward. */
	cursor = path + 1;
	while (*cursor != '\0') {
		/* Collapses redundant slashes. */
		if (*cursor == '/') {
			cursor++;
			continue;
		}

		/* Measures the next component name. */
		slash = strchr(cursor, '/');
		if (slash != NULL)
			length = (size_t)(slash - cursor);
		else
			length = strlen(cursor);

		/* Looks up the matching direct child. */
		error = find_child_component(fdt, current, cursor, length, &next_node);
		if (error != 0)
			return error;

		current = next_node;
		cursor += length;
	}

	/* Succeeded: the node at path is found. */
	*node = current;
	return 0;
}

/*
 * Finds the next direct child of node after the child at after.
 *
 * Pass FDT_READ_NO_NODE for after to start at the first direct child.
 */
int
fdt_read_child(
	const struct fdt_read *fdt,
	uint32_t node,
	uint32_t after,
	uint32_t *child)
{
	struct fdt_token token;
	uint32_t offset;
	uint32_t depth;
	int past_after;
	int error;

	/* Rejects missing handles or an unset parent node. */
	if (fdt == NULL || child == NULL || node == FDT_READ_NO_NODE)
		return EINVAL;

	/* Positions the cursor inside node's body after its begin-node token. */
	error = node_content(fdt, node, &offset);
	if (error != 0)
		return error;

	/* Tracks whether the walk has passed the previous child yet. */
	past_after = 0;
	if (after == FDT_READ_NO_NODE)
		past_after = 1;

	/* Walks tokens inside node at relative depth 0 until node closes. */
	depth = 0U;
	for (;;) {
		error = read_token(fdt, offset, &token);
		if (error != 0)
			return error;

		if (token.kind == FDT_TOKEN_END)
			return EINVAL;

		if (token.kind == FDT_TOKEN_BEGIN_NODE) {
			/* A direct child at depth 0 after the cursor is the answer. */
			if (depth == 0U && past_after != 0) {
				*child = offset;
				return 0;
			}

			/* Remembers when the previous child is entered so the next sibling qualifies. */
			if (depth == 0U && offset == after)
				past_after = 1;

			if (depth >= FDT_READ_MAX_DEPTH)
				return ERANGE;
			depth++;
		} else if (token.kind == FDT_TOKEN_END_NODE) {
			/* Closing depth 0 ends the parent node itself: no more children. */
			if (depth == 0U)
				return ENOENT;
			depth--;
		}

		offset = token.next;
	}
}

/*
 * Returns the NUL-terminated name of node inside the blob.
 */
int
fdt_read_node_name(
	const struct fdt_read *fdt,
	uint32_t node,
	const char **name)
{
	struct fdt_token token;
	int error;

	/* Rejects missing arguments or an invalid node offset. */
	if (fdt == NULL || name == NULL || node == FDT_READ_NO_NODE)
		return EINVAL;

	/* Decodes the begin-node token to validate and locate the name string. */
	error = read_token(fdt, node, &token);
	if (error != 0)
		return error;
	if (token.kind != FDT_TOKEN_BEGIN_NODE)
		return EINVAL;

	/* Succeeded: points directly to the NUL-terminated node name. */
	*name = (const char *)(fdt->blob + token.payload);
	return 0;
}

/*
 * Looks up a property directly attached to node and returns its slice.
 */
int
fdt_read_property(
	const struct fdt_read *fdt,
	uint32_t node,
	const char *name,
	const uint8_t **value,
	uint32_t *length)
{
	struct fdt_token token;
	uint32_t offset;
	int error;

	/* Rejects missing arguments or an invalid node offset. */
	if (fdt == NULL || name == NULL || value == NULL || length == NULL ||
	    node == FDT_READ_NO_NODE)
		return EINVAL;

	/* Positions the cursor right after the node's name. */
	error = node_content(fdt, node, &offset);
	if (error != 0)
		return error;

	/* Scans properties belonging to node before its first child or end. */
	for (;;) {
		error = read_token(fdt, offset, &token);
		if (error != 0)
			return error;

		/* Child nodes and node close end this node's own property list. */
		if (token.kind != FDT_TOKEN_PROPERTY && token.kind != FDT_TOKEN_NOP)
			return ENOENT;

		if (token.kind == FDT_TOKEN_PROPERTY &&
		    property_name_is(fdt, token.name_offset, name) != 0) {
			*value = fdt->blob + token.payload;
			*length = token.payload_length;
			return 0;
		}

		offset = token.next;
	}
}

/*
 * Reads #address-cells and #size-cells from node, using specification
 * defaults (2 and 1) when either property is absent.
 */
int
fdt_read_cells(
	const struct fdt_read *fdt,
	uint32_t node,
	uint32_t *address_cells,
	uint32_t *size_cells)
{
	const uint8_t *value;
	uint32_t length;
	uint32_t decoded;
	int error;

	/* Rejects missing handles or node offset. */
	if (fdt == NULL || node == FDT_READ_NO_NODE)
		return EINVAL;

	/* Reads #address-cells if the caller asked for it. */
	if (address_cells != NULL) {
		error = fdt_read_property(fdt, node, "#address-cells", &value, &length);
		if (error == ENOENT) {
			*address_cells = 2U;
		} else if (error != 0) {
			return error;
		} else {
			error = fdt_read_u32(value, length, &decoded);
			if (error != 0)
				return error;
			*address_cells = decoded;
		}
	}

	/* Reads #size-cells if the caller asked for it. */
	if (size_cells != NULL) {
		error = fdt_read_property(fdt, node, "#size-cells", &value, &length);
		if (error == ENOENT) {
			*size_cells = 1U;
		} else if (error != 0) {
			return error;
		} else {
			error = fdt_read_u32(value, length, &decoded);
			if (error != 0)
				return error;
			*size_cells = decoded;
		}
	}

	/* Succeeded: cell counts are set. */
	return 0;
}

/*
 * Decodes one 32-bit big-endian integer from a 4-byte property slice.
 */
int
fdt_read_u32(
	const uint8_t *bytes,
	uint32_t length,
	uint32_t *value)
{
	/* Rejects missing pointers or lengths other than 4 bytes. */
	if (bytes == NULL || value == NULL || length != 4U)
		return EINVAL;

	/* Decodes the big-endian cell. */
	*value = read_be32(bytes);

	/* Succeeded: value decoded. */
	return 0;
}

/*
 * Decodes a 1-cell or 2-cell big-endian integer from bytes.
 */
int
fdt_read_cells_value(
	const uint8_t *bytes,
	uint32_t cell_count,
	uint64_t *value)
{
	uint64_t high;
	uint64_t low;

	/* Rejects missing pointers or unsupported cell widths. */
	if (bytes == NULL || value == NULL)
		return EINVAL;

	/* Reads 32-bit or 64-bit value according to cell_count. */
	if (cell_count == 1U) {
		*value = (uint64_t)read_be32(bytes);
		return 0;
	}
	if (cell_count == 2U) {
		high = (uint64_t)read_be32(bytes);
		low = (uint64_t)read_be32(bytes + 4U);
		*value = (high << 32) | low;
		return 0;
	}

	/* Unsupported cell count (0 or > 2). */
	return ERANGE;
}

/*
 * Finds the node whose phandle or linux,phandle equals phandle.
 */
int
fdt_read_find_phandle(
	const struct fdt_read *fdt,
	uint32_t phandle,
	uint32_t *node)
{
	struct fdt_token token;
	const uint8_t *value;
	uint32_t length;
	uint32_t offset;
	uint32_t stored;
	int error;

	/* Rejects missing arguments or invalid phandle 0. */
	if (fdt == NULL || node == NULL || phandle == 0U)
		return EINVAL;

	/* Walks every node in the structure block looking for a matching phandle. */
	offset = fdt->structure_offset;
	for (;;) {
		error = read_token(fdt, offset, &token);
		if (error != 0)
			return error;

		if (token.kind == FDT_TOKEN_END)
			return ENOENT;

		if (token.kind == FDT_TOKEN_BEGIN_NODE) {
			error = fdt_read_property(fdt, offset, "phandle", &value, &length);
			if (error == ENOENT)
				error = fdt_read_property(fdt, offset, "linux,phandle", &value, &length);
			if (error == 0 && fdt_read_u32(value, length, &stored) == 0 && stored == phandle) {
				*node = offset;
				return 0;
			}
		}

		offset = token.next;
	}
}

/*
 * Reports 1 if a NUL-separated string list contains wanted, 0 otherwise.
 */
int
fdt_read_string_list_has(
	const uint8_t *list,
	uint32_t length,
	const char *wanted)
{
	size_t wanted_length;
	uint32_t start;
	uint32_t end;

	/* Rejects missing arguments. */
	if (list == NULL || wanted == NULL || length == 0U)
		return 0;

	/* Scans each NUL-terminated element inside length. */
	wanted_length = strlen(wanted);
	start = 0U;
	while (start < length) {
		end = start;
		while (end < length && list[end] != 0U)
			end++;

		if ((size_t)(end - start) == wanted_length &&
		    memcmp(list + start, wanted, wanted_length) == 0)
			return 1;

		start = end + 1U;
	}

	/* No element matched. */
	return 0;
}

/* Decodes a big-endian 32-bit unsigned word. */
static uint32_t
read_be32(
	const uint8_t *bytes)
{
	uint32_t result;

	/* Assembles the 4 bytes in big-endian order. */
	result = ((uint32_t)bytes[0] << 24) |
	    ((uint32_t)bytes[1] << 16) |
	    ((uint32_t)bytes[2] << 8) |
	    (uint32_t)bytes[3];

	/* Succeeded. */
	return result;
}

/* Decodes and bounds-checks one structure block token at offset. */
static int
read_token(
	const struct fdt_read *fdt,
	uint32_t offset,
	struct fdt_token *token)
{
	uint32_t structure_end;
	uint32_t name_end;
	uint32_t padded;
	int error;

	/* Requires a 4-byte aligned offset within the structure block. */
	structure_end = fdt->structure_offset + fdt->structure_size;
	if ((offset & 3U) != 0U)
		return EINVAL;
	if (offset < fdt->structure_offset || offset > structure_end)
		return EINVAL;
	if (structure_end - offset < 4U)
		return EINVAL;

	/* Reads the token tag. */
	memset(token, 0, sizeof(*token));
	token->kind = read_be32(fdt->blob + offset);
	token->payload = offset + 4U;
	token->next = offset + 4U;

	/* Parses the token payload according to its kind. */
	switch (token->kind) {
	case FDT_TOKEN_BEGIN_NODE:
		/* Finds the terminating NUL within the structure block. */
		name_end = token->payload;
		while (name_end < structure_end && fdt->blob[name_end] != 0U)
			name_end++;
		if (name_end == structure_end)
			return EINVAL;

		/* Computes the 4-byte aligned offset after the NUL byte. */
		token->payload_length = name_end - token->payload;
		if (structure_end - name_end < 1U)
			return EINVAL;
		padded = (token->payload_length + 1U + 3U) & ~3U;
		if (padded > structure_end - token->payload)
			return EINVAL;
		token->next = token->payload + padded;
		break;
	case FDT_TOKEN_PROPERTY:
		/* Requires 8 bytes of length and name offset before the value. */
		if (structure_end - token->payload < 8U)
			return EINVAL;
		token->payload_length = read_be32(fdt->blob + token->payload);
		token->name_offset = read_be32(fdt->blob + token->payload + 4U);
		token->payload += 8U;

		/* Validates that the property name is terminated inside the strings block. */
		error = validate_string_offset(fdt, token->name_offset);
		if (error != 0)
			return error;

		/* Checks value bounds and 4-byte padding without overflow. */
		if (token->payload_length > UINT32_MAX - 3U)
			return EINVAL;
		padded = (token->payload_length + 3U) & ~3U;
		if (padded > structure_end - token->payload)
			return EINVAL;
		token->next = token->payload + padded;
		break;
	case FDT_TOKEN_END_NODE:
	case FDT_TOKEN_NOP:
	case FDT_TOKEN_END:
		break;
	default:
		/* Rejects unknown token numbers. */
		return EINVAL;
	}

	/* Succeeded: token is valid and bounded. */
	return 0;
}

/* Verifies that a strings block offset points to a NUL-terminated string. */
static int
validate_string_offset(
	const struct fdt_read *fdt,
	uint32_t name_offset)
{
	const uint8_t *start;
	uint32_t remaining;

	/* Rejects an offset outside the strings block. */
	if (name_offset >= fdt->strings_size)
		return EINVAL;

	/* Requires a NUL terminator before the end of the strings block. */
	start = fdt->blob + fdt->strings_offset + name_offset;
	remaining = fdt->strings_size - name_offset;
	if (memchr(start, '\0', remaining) == NULL)
		return EINVAL;

	/* Succeeded: string is properly terminated. */
	return 0;
}

/* Validates the entire structure stream for balance, depth, and termination. */
static int
validate_tree(
	const struct fdt_read *fdt)
{
	struct fdt_token token;
	uint32_t offset;
	uint32_t depth;
	int saw_root;
	int ended;
	int error;

	/* Walks every token from the start of the structure block to FDT_TOKEN_END. */
	offset = fdt->structure_offset;
	depth = 0U;
	saw_root = 0;
	ended = 0;
	for (;;) {
		error = read_token(fdt, offset, &token);
		if (error != 0)
			return error;

		if (token.kind == FDT_TOKEN_BEGIN_NODE) {
			if (depth == 0U && saw_root != 0)
				return EINVAL;
			saw_root = 1;
			depth++;
			if (depth > FDT_READ_MAX_DEPTH)
				return ERANGE;
		} else if (token.kind == FDT_TOKEN_END_NODE) {
			if (depth == 0U)
				return EINVAL;
			depth--;
		} else if (token.kind == FDT_TOKEN_PROPERTY) {
			if (depth == 0U)
				return EINVAL;
		} else if (token.kind == FDT_TOKEN_END) {
			if (depth != 0U || saw_root == 0)
				return EINVAL;
			ended = 1;
			break;
		}

		offset = token.next;
	}

	/* Requires a terminating FDT_TOKEN_END. */
	if (ended == 0)
		return EINVAL;

	/* Succeeded: tree structure is balanced and bounded. */
	return 0;
}

/* Finds the root node at the start of the structure block. */
static int
find_root(
	const struct fdt_read *fdt,
	uint32_t *root)
{
	struct fdt_token token;
	uint32_t offset;
	int error;

	/* Skips any leading NOP tokens before the root node. */
	offset = fdt->structure_offset;
	for (;;) {
		error = read_token(fdt, offset, &token);
		if (error != 0)
			return error;
		if (token.kind == FDT_TOKEN_BEGIN_NODE) {
			*root = offset;
			return 0;
		}
		if (token.kind != FDT_TOKEN_NOP)
			return EINVAL;
		offset = token.next;
	}
}

/* Finds where the body (properties and children) of node starts. */
static int
node_content(
	const struct fdt_read *fdt,
	uint32_t node,
	uint32_t *content)
{
	struct fdt_token token;
	int error;

	/* Decodes the begin-node token to advance past its padded name. */
	error = read_token(fdt, node, &token);
	if (error != 0)
		return error;
	if (token.kind != FDT_TOKEN_BEGIN_NODE)
		return EINVAL;

	/* Succeeded: properties begin at token.next. */
	*content = token.next;
	return 0;
}

/* Reports 1 if the strings block entry at name_offset equals name. */
static int
property_name_is(
	const struct fdt_read *fdt,
	uint32_t name_offset,
	const char *name)
{
	const char *stored;
	size_t length;

	/* Rejects offsets outside the strings block. */
	if (name_offset >= fdt->strings_size)
		return 0;

	/* Compares including the terminating NUL byte. */
	length = strlen(name);
	if (length + 1U > (size_t)(fdt->strings_size - name_offset))
		return 0;
	stored = (const char *)(fdt->blob + fdt->strings_offset + name_offset);
	if (memcmp(stored, name, length + 1U) == 0)
		return 1;

	/* Name did not match. */
	return 0;
}

/* Finds a direct child matching component, preferring exact name over @unit-address. */
static int
find_child_component(
	const struct fdt_read *fdt,
	uint32_t parent,
	const char *component,
	size_t component_length,
	uint32_t *child)
{
	uint32_t candidate;
	uint32_t unit_fallback;
	const char *name;
	size_t name_length;
	int has_at;
	int error;

	/* Checks whether the caller gave an explicit @unit-address. */
	has_at = (memchr(component, '@', component_length) != NULL);
	unit_fallback = FDT_READ_NO_NODE;
	candidate = FDT_READ_NO_NODE;

	/* Scans every direct child of parent. */
	for (;;) {
		error = fdt_read_child(fdt, parent, candidate, &candidate);
		if (error == ENOENT)
			break;
		if (error != 0)
			return error;

		error = fdt_read_node_name(fdt, candidate, &name);
		if (error != 0)
			return error;

		/* Returns an exact name match immediately. */
		name_length = strlen(name);
		if (name_length == component_length &&
		    memcmp(name, component, component_length) == 0) {
			*child = candidate;
			return 0;
		}

		/* Remembers the first "<component>@..." match when component omitted '@'. */
		if (has_at == 0 &&
		    unit_fallback == FDT_READ_NO_NODE &&
		    name_length > component_length &&
		    name[component_length] == '@' &&
		    memcmp(name, component, component_length) == 0)
			unit_fallback = candidate;
	}

	/* Uses the unit-address fallback if one matched. */
	if (unit_fallback != FDT_READ_NO_NODE) {
		*child = unit_fallback;
		return 0;
	}

	/* No child matched the component. */
	return ENOENT;
}
