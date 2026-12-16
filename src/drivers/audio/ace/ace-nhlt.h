/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A parser of the platform's audio endpoint table.
 *
 * The parser is used only to report which kinds of endpoint the platform
 * describes.  It never trusts the table's lengths.
 */

#ifndef ACE_NHLT_H
#define ACE_NHLT_H

#include <stddef.h>
#include <stdint.h>

/*
 * One endpoint of the table.
 *
 * One instance stands for one entry of the table and carries the link type,
 * the device type, the direction and the virtual bus identifier.  It is a
 * copy; the table is not referenced after the call.
 */
struct ace_nhlt_endpoint {
	/* fields: begin */
	unsigned reserved;
	unsigned link_type;
	unsigned device_type;
	unsigned direction;
	unsigned virtual_bus;
	/* fields: end */
};

/*
 * Lists the endpoints of an endpoint table.
 *
 * Input: table points to length bytes and is not NULL; eps is an array of
 * max entries; count is not NULL.
 * Output: on success *count entries of eps are filled; further entries are
 * counted in *count but not stored.  On error *count is 0.
 * Precondition: the table is a copy that stays unchanged during the call.
 * Errors: EINVAL when the table is truncated, an endpoint's length is 0 or
 * runs past the end, or the endpoint count exceeds what the length allows.
 * Spec: Intel Non-HD Audio Link Table layout.
 * Untrusted input: every length and count is checked against the remaining
 * bytes before it is used, and all arithmetic is done in 64 bits.
 * Locks: none required.
 */
int
ace_nhlt_parse(
	const uint8_t *table,
	size_t length,
	struct ace_nhlt_endpoint *eps,
	unsigned max,
	unsigned *count);

#endif
