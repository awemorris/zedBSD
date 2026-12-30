/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#include <errno.h>

#include "userland/base/libsmbclient/smb-rpc.h"

/*
 * Writes the bind of the srvsvc interface.
 */
int
smb_rpc_bind(
	uint8_t *out,
	size_t room,
	size_t *size)
{
	(void)out;
	(void)room;
	(void)size;

	return EINVAL;
}

/*
 * Writes the call that lists the shares.
 */
int
smb_rpc_share_enum(
	const char *host,
	uint8_t *out,
	size_t room,
	size_t *size)
{
	(void)host;
	(void)out;
	(void)room;
	(void)size;

	return EINVAL;
}
