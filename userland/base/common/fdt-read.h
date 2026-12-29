/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Read-only flattened device tree (FDT) reader for userland tools.
 *
 * Opens a big-endian device tree blob, checks the header and validates the
 * structure and strings blocks, and lets callers look up nodes by path, walk
 * children, read properties with explicit lengths, read #address-cells and
 * #size-cells, and resolve phandles.  All reads are bounded by the validated
 * blob sizes; nesting deeper than FDT_READ_MAX_DEPTH is rejected.
 *
 * A node is identified by the byte offset of its FDT_BEGIN_NODE token from
 * the start of the blob.  Since the header occupies the first 40 bytes, 0
 * (FDT_READ_NO_NODE) never names a valid node.
 */

#ifndef USERLAND_BASE_COMMON_FDT_READ_H
#define USERLAND_BASE_COMMON_FDT_READ_H

#include <stddef.h>
#include <stdint.h>

/* Maximum tree depth accepted when validating or walking a blob. */
#define FDT_READ_MAX_DEPTH	32U

/* Sentinel offset meaning no node. */
#define FDT_READ_NO_NODE	0U

/*
 * One opened device tree blob.
 *
 * Holds the validated bounds of the structure and strings blocks.  The
 * caller keeps the underlying blob alive for the lifetime of this handle.
 */
struct fdt_read {
	const uint8_t *blob;
	uint32_t size;
	uint32_t structure_offset;
	uint32_t structure_size;
	uint32_t strings_offset;
	uint32_t strings_size;
};

/*
 * Validates a device tree blob and initializes fdt to read from it.
 *
 * Checks the header, block bounds, alignment, string terminations, and the
 * structure token stream up to depth FDT_READ_MAX_DEPTH.  Returns 0, or an
 * errno value on invalid arguments, truncated data, or malformed structure.
 */
int
fdt_read_open(
	struct fdt_read *fdt,
	const void *blob,
	size_t available);

/*
 * Finds the node at the given slash-separated path (such as "/" or "/cpus").
 *
 * If a path component omits an @unit-address, an exact name match is preferred
 * and the first child whose name begins with "<component>@" matches as a
 * fallback.  Returns 0 and sets *node, or ENOENT when no node matches.
 */
int
fdt_read_node_by_path(
	const struct fdt_read *fdt,
	const char *path,
	uint32_t *node);

/*
 * Finds the next direct child of parent after the node named by after.
 *
 * Pass FDT_READ_NO_NODE for after to obtain the first child.  Returns 0 and
 * sets *child, or ENOENT when no more children follow.
 */
int
fdt_read_child(
	const struct fdt_read *fdt,
	uint32_t node,
	uint32_t after,
	uint32_t *child);

/*
 * Returns the NUL-terminated name of node inside the blob.
 */
int
fdt_read_node_name(
	const struct fdt_read *fdt,
	uint32_t node,
	const char **name);

/*
 * Looks up a property directly attached to node.
 *
 * Sets *value to point inside the blob and *length to the byte length of the
 * value (which may be 0 for an empty property).  Returns ENOENT if absent.
 */
int
fdt_read_property(
	const struct fdt_read *fdt,
	uint32_t node,
	const char *name,
	const uint8_t **value,
	uint32_t *length);

/*
 * Reads #address-cells and #size-cells from node, falling back to the
 * specification defaults (2 address cells, 1 size cell) when absent.
 */
int
fdt_read_cells(
	const struct fdt_read *fdt,
	uint32_t node,
	uint32_t *address_cells,
	uint32_t *size_cells);

/*
 * Decodes one 32-bit big-endian integer from a property value of length 4.
 */
int
fdt_read_u32(
	const uint8_t *bytes,
	uint32_t length,
	uint32_t *value);

/*
 * Decodes a 1-cell or 2-cell big-endian unsigned integer from bytes.
 */
int
fdt_read_cells_value(
	const uint8_t *bytes,
	uint32_t cell_count,
	uint64_t *value);

/*
 * Finds the node whose phandle (or linux,phandle) property equals phandle.
 *
 * Returns ENOENT when no node carries that phandle.
 */
int
fdt_read_find_phandle(
	const struct fdt_read *fdt,
	uint32_t phandle,
	uint32_t *node);

/*
 * Reports 1 if a NUL-separated string list contains wanted, 0 otherwise.
 */
int
fdt_read_string_list_has(
	const uint8_t *list,
	uint32_t length,
	const char *wanted);

#endif
