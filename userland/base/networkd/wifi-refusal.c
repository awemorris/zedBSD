/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The decision of what a refused key leads to (wifi-refusal.h).
 */

#include "userland/base/networkd/wifi-refusal.h"

#include <errno.h>

/*
 * Tells whether a failed join means the saved key is removed.
 */
int
networkd_wifi_refusal_removes_key(
	int error,
	int l2_succeeded)
{
	/* A link that came up and then failed (the address, say) is not the key's fault. */
	if (l2_succeeded)
		return 0;

	/* Only the network's refusal of the key says the key is wrong; every other failure leaves the key unchecked. */
	if (error != EACCES)
		return 0;
	return 1;
}
