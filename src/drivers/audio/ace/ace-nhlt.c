/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The endpoint table parser of the Intel ACE audio driver.
 */

#include <stddef.h>

#include <uapi/errno.h>

#include "ace-nhlt.h"

/*
 * Lists the endpoints of an endpoint table.
 *
 * The function has no implementation yet and does nothing.
 */
int
ace_nhlt_parse(
	const uint8_t *table,
	size_t length,
	struct ace_nhlt_endpoint *eps,
	unsigned max,
	unsigned *count)
{
	(void)table;
	(void)length;
	(void)eps;
	(void)max;
	(void)count;

	/* Reports that the operation is not available. */
	return ENOSYS;
}
