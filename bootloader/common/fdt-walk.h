/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Walking a flattened device tree: the check of its header, the reading of
 * its structure block's tokens, its big-endian words, its node paths and the
 * search of a property by path.  A boot loader and the firmware share it.
 */

#ifndef BOOTLOADER_COMMON_FDT_WALK_H
#define BOOTLOADER_COMMON_FDT_WALK_H

#include <stddef.h>
#include <stdint.h>

/* The results: the tree, or what was read of it, is sound or is not. */
#define ZBL_FDT_OK			0
#define ZBL_FDT_BAD			(-1)

/*
 * The header's words and the structure block's tokens.
 *
 * Values referenced: Devicetree Specification v0.4, section 5.2 (the
 * header), section 5.3 (the memory reservation block) and section 5.4.1
 * (the structure block's tokens).
 */
#define ZBL_FDT_MAGIC			0xd00dfeedU
#define ZBL_FDT_HEADER_BYTES		40U
#define ZBL_FDT_HEADER_MAGIC		0U
#define ZBL_FDT_HEADER_TOTALSIZE	4U
#define ZBL_FDT_HEADER_OFF_STRUCT	8U
#define ZBL_FDT_HEADER_OFF_STRINGS	12U
#define ZBL_FDT_HEADER_OFF_RESERVE	16U
#define ZBL_FDT_HEADER_VERSION		20U
#define ZBL_FDT_HEADER_LAST_COMPATIBLE	24U
#define ZBL_FDT_HEADER_SIZE_STRINGS	32U
#define ZBL_FDT_HEADER_SIZE_STRUCT	36U
#define ZBL_FDT_VERSION_SIZED		17U
#define ZBL_FDT_RESERVE_BYTES		16U
#define ZBL_FDT_TOKEN_BEGIN_NODE	1U
#define ZBL_FDT_TOKEN_END_NODE		2U
#define ZBL_FDT_TOKEN_PROP		3U
#define ZBL_FDT_TOKEN_NOP		4U
#define ZBL_FDT_TOKEN_END		9U

/* The deepest node a walk follows, the root being at depth 0. */
#define ZBL_FDT_MAX_DEPTH		16U

/*
 * One token of the structure block, as zbl_fdt_next() reads it.
 */
struct zbl_fdt_token {
	uint32_t kind;			/* a ZBL_FDT_TOKEN_ value */
	const char *name;		/* a node's or property's name */
	const uint8_t *value;		/* a property's value */
	uint32_t length;		/* the property's value's bytes */
};

/*
 * A place in the structure block, with the blocks it may read.
 */
struct zbl_fdt_cursor {
	const uint8_t *structure;
	const uint8_t *strings;
	uint32_t structure_bytes;
	uint32_t strings_bytes;
	uint32_t offset;
};

/*
 * One property a node has, or a null value when it lacks it.
 */
struct zbl_fdt_property {
	const uint8_t *value;
	uint32_t length;
};

/*
 * The path of the innermost open node of a walk.
 *
 * The caller gives text and its size in bytes; a path that does not fit is
 * cut.  length[d] is the length of the path of the node open at depth d.
 */
struct zbl_fdt_path {
	char *text;
	uint32_t bytes;
	uint32_t length[ZBL_FDT_MAX_DEPTH];
};

/*
 * zbl_fdt_check() accepts a tree only if every block of it lies within the
 * limit bytes given; the other functions take a tree it accepted.
 * zbl_fdt_next() reads the token at a cursor zbl_fdt_open_cursor() placed
 * and refuses one that leaves the structure or strings block.
 */
int zbl_fdt_check(const void *blob, size_t limit);
void zbl_fdt_open_cursor(const uint8_t *tree, struct zbl_fdt_cursor *cursor);
int zbl_fdt_next(struct zbl_fdt_cursor *cursor, struct zbl_fdt_token *token);

/* The tree's big-endian words. */
uint32_t zbl_fdt_be32(const uint8_t *bytes);
uint64_t zbl_fdt_be64(const uint8_t *bytes);
void zbl_fdt_put_be32(uint8_t *bytes, uint32_t number);
void zbl_fdt_put_be64(uint8_t *bytes, uint64_t number);

/*
 * Names and paths.  zbl_fdt_node_name_is() leaves a node's unit address out
 * of the comparison.
 */
int zbl_fdt_name_is(const char *name, const char *wanted);
int zbl_fdt_node_name_is(const char *name, const char *wanted);
void zbl_fdt_path_enter(struct zbl_fdt_path *path, uint32_t depth, const char *name);
void zbl_fdt_path_leave(struct zbl_fdt_path *path, uint32_t depth);
int zbl_fdt_find_property(const uint8_t *tree, const char *node_path, const char *property, struct zbl_fdt_path *path, struct zbl_fdt_property *found);

#endif
