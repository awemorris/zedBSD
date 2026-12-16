/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Parsing of the two firmware container formats of the CS35L56 amplifier:
 * the program image and the tuning image.
 *
 * The module is pure.  It walks the regions of a file and gives each one to a
 * visitor with the device address it belongs at; the caller does the writes.
 */

#ifndef CS35L56_WMFW_H
#define CS35L56_WMFW_H

#include <stddef.h>
#include <stdint.h>

/*
 * The visitor of a region.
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
 * Visits the regions of a program image.
 *
 * Input: file points to len bytes; visit is not NULL; arg is passed to it.
 * Output: on success visit was called once per writable region in file
 * order.  Name and information regions are skipped.
 * Precondition: none.
 * Errors: EINVAL when the magic or the version is wrong or the file is
 * truncated, ENOTSUP for a region type the amplifier does not have, and a
 * value returned by visit.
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
 * Input, Output, Precondition, Errors, Spec, Untrusted input and Locks are
 * those of cs35l56_wmfw_parse, for the tuning image layout.
 */
int
cs35l56_bin_parse(
	const uint8_t *file,
	size_t len,
	cs35l56_region_visitor_t visit,
	void *arg);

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
