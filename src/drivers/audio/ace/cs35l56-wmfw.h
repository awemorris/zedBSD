/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Parsing of the two firmware container formats of the CS35L56 amplifier:
 * the program image and the tuning image, and the arithmetic that turns an
 * algorithm's memory base into a device address.
 *
 * The module touches no hardware.  The program image's regions carry their
 * own device address, so the parser gives each one to a visitor with the
 * address it belongs at.  The tuning image's blocks belong to algorithms
 * whose base addresses only the running firmware knows, so the parser gives
 * each block to a visitor as it is, and the caller resolves the address with
 * the algorithm list it read from the device.  The caller does the writes.
 * A region or block of a type the amplifier does not have is skipped, with a
 * log line for the first few.
 */

#ifndef CS35L56_WMFW_H
#define CS35L56_WMFW_H

#include <stddef.h>
#include <stdint.h>

/*
 * The memory types of a tuning block, as the image numbers them.
 *
 * ABSOLUTE: offset is a register address.  XM_UNPACKED and YM_UNPACKED: 24-bit
 * words in the two data memories.  PM_PACKED, XM_PACKED and YM_PACKED: the
 * packed spaces.
 */
#define CS35L56_WMFW_TYPE_XM_UNPACKED	0x05U
#define CS35L56_WMFW_TYPE_YM_UNPACKED	0x06U
#define CS35L56_WMFW_TYPE_PM_PACKED	0x10U
#define CS35L56_WMFW_TYPE_XM_PACKED	0x11U
#define CS35L56_WMFW_TYPE_YM_PACKED	0x12U
#define CS35L56_WMFW_TYPE_ABSOLUTE	0xF0U

/*
 * The layout of the algorithm list in the firmware's memory: a header of
 * 40 bytes whose last word is the number of algorithms, then one entry of 24
 * bytes per algorithm, then a terminator word.
 */
#define CS35L56_ALG_HEADER_BYTES	40U
#define CS35L56_ALG_ENTRY_BYTES		24U
#define CS35L56_ALG_MAX			1024U
#define CS35L56_ALG_TERMINATOR		0x00BEDEADU

/*
 * One algorithm of the running firmware.
 *
 * One instance stands for the firmware itself or for one algorithm in its
 * list: the identifier and the bases, in words, of the algorithm's data in
 * the two data memories.
 */
struct cs35l56_alg {
	/* fields: begin */
	uint32_t id;
	uint32_t xm_base;
	uint32_t ym_base;
	/* fields: end */
};

/*
 * The visitor of a region of a program image.
 *
 * It receives arg, the device address of the region, the bytes to write there
 * and their count.  Returning nonzero stops the parse and that value is the
 * parse's result.  The bytes are valid only during the call.
 */
typedef int (*cs35l56_region_visitor_t)(
	void *arg,
	uint32_t address,
	const uint8_t *data,
	size_t length);

/*
 * The visitor of a block of a tuning image.
 *
 * It receives arg, the memory type of the block (a CS35L56_WMFW_TYPE_ value),
 * the identifier of the algorithm the block belongs to, the byte offset of
 * the block in the algorithm's memory (for an absolute block, the register
 * address), the bytes to write and their count.  Returning nonzero stops the
 * parse and that value is the parse's result.  The bytes are valid only
 * during the call.
 */
typedef int (*cs35l56_block_visitor_t)(
	void *arg,
	uint32_t type,
	uint32_t algorithm,
	uint32_t offset,
	const uint8_t *data,
	size_t length);

/*
 * Visits the regions of a program image.
 *
 * Input: file points to len bytes; visit is not NULL; arg is passed to it.
 * Output: on success visit was called once per writable region in file
 * order.  Name and information regions, regions of an unknown type, empty
 * regions and a region at address 0 are skipped.
 * Precondition: none.
 * Errors: EINVAL when the magic, the version or the core is wrong, the file
 * is truncated or a region's length runs past the end of the file, or a
 * region's address or length is not a multiple of 4 or its end does not fit
 * in 32 bits; and a value returned by visit.
 * Spec: the vendor's program image layout.
 * Untrusted input: every length and offset is checked against len in 64 bits
 * and address arithmetic is checked for overflow before visit is called.
 * Locks: none required; the visitor runs in the caller's context.
 */
int
cs35l56_wmfw_parse(
	const uint8_t *file,
	size_t len,
	cs35l56_region_visitor_t visit,
	void *arg);

/*
 * Visits the blocks of a tuning image.
 *
 * Input: file points to len bytes; visit is not NULL; arg is passed to it.
 * Output: on success visit was called once per writable block in file order.
 * Blocks that carry only text or metadata, blocks of an unknown type, empty
 * blocks and an absolute block at offset 0 are skipped.
 * Precondition: none.
 * Errors: EINVAL when the magic or the version is wrong, the file is
 * truncated or a block's length runs past the end of the file; and a value
 * returned by visit.
 * Spec: the vendor's tuning image layout.
 * Untrusted input: every length and offset is checked against len in 64 bits.
 * Locks: none required; the visitor runs in the caller's context.
 */
int
cs35l56_bin_parse(
	const uint8_t *file,
	size_t len,
	cs35l56_block_visitor_t visit,
	void *arg);

/*
 * Decodes the header of the algorithm list read from the device.
 *
 * Input: header points to CS35L56_ALG_HEADER_BYTES bytes in the order the
 * device returned them; firmware and count are not NULL.
 * Output: on success *firmware is the firmware's own entry (its identifier and
 * data memory bases) and *count is the number of algorithms that follow.
 * Precondition: none.
 * Errors: EINVAL when the count is 0 or above CS35L56_ALG_MAX.
 * Spec: the vendor's firmware memory layout.
 * Untrusted input: the words come from the device and are only decoded.
 * Locks: none; the function is pure.
 */
int
cs35l56_alg_header_parse(
	const uint8_t *header,
	struct cs35l56_alg *firmware,
	uint32_t *count);

/*
 * Decodes one entry of the algorithm list read from the device.
 *
 * Input: entry points to CS35L56_ALG_ENTRY_BYTES bytes in the order the
 * device returned them; alg is not NULL.
 * Output: *alg is the algorithm's identifier and data memory bases.
 * Precondition: none.
 * Errors: none.
 * Spec: the vendor's firmware memory layout.
 * Untrusted input: the words come from the device and are only decoded.
 * Locks: none; the function is pure.
 */
void
cs35l56_alg_entry_parse(
	const uint8_t *entry,
	struct cs35l56_alg *alg);

/*
 * Resolves the device address of a tuning block.
 *
 * Input: algs points to count algorithms (the firmware's own entry first);
 * type is a CS35L56_WMFW_TYPE_ value other than PM_PACKED; algorithm is the
 * block's algorithm identifier; offset is the block's offset; length is the
 * block's length; address is not NULL.
 * Output: on success *address is where the block belongs.  An absolute
 * block's address is its offset.
 * Precondition: none.
 * Errors: ENOENT when no algorithm has the identifier or the type has no
 * algorithm memory, and EOVERFLOW when the block would end beyond 32 bits.
 * Spec: the vendor's firmware memory layout.
 * Untrusted input: all arithmetic is done in 64 bits and the sum checked.
 * Locks: none; the function is pure.
 */
int
cs35l56_alg_resolve(
	const struct cs35l56_alg *algs,
	uint32_t count,
	uint32_t type,
	uint32_t algorithm,
	uint32_t offset,
	size_t length,
	uint32_t *address);

/*
 * Finds the address of a named control of an algorithm in a program image.
 *
 * Input: file points to len bytes; algorithm is the algorithm identifier;
 * name is a NUL-terminated control name; address is not NULL.
 * Output: on success *address is the device address of the control.
 * Precondition: none.
 * Errors: ENOENT when the control is not in the image, and the errors of
 * cs35l56_wmfw_parse for a malformed file.
 * Spec: the vendor's program image layout.
 * Untrusted input: as for cs35l56_wmfw_parse; names are compared with a
 * bounded length.
 * Locks: none; the function is pure.
 */
int
cs35l56_wmfw_control_find(
	const uint8_t *file,
	size_t len,
	uint32_t algorithm,
	const char *name,
	uint32_t *address);

#endif
