/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * libsecurity's way to a chip on zedBSD (device.h): /dev/securityN.
 *
 * Not implemented yet.
 */

#include "userland/base/libsecurity/device.h"

#include <errno.h>
#include <stddef.h>

/*
 * Opens and claims the first TPM 2.0.
 */
int
tpm2_node_open(
	struct tpm2_node *node,
	struct tpm2_device *device,
	unsigned wait_ms)
{
	(void)node;
	(void)device;
	(void)wait_ms;

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Closes the caller's descriptor of the chip.
 */
void
tpm2_node_close(
	struct tpm2_node *node)
{
	(void)node;
}
