/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The natives of Media Source Extensions: what the prelude's MediaSource
 * and SourceBuffer ask of the host's stores (bind_host.mse).
 *
 * Not written yet: no native is added.
 */

#include "bind/internal.h"

/*
 * Adds the natives of Media Source Extensions to the prelude's natives.
 *
 * Not written yet: adds nothing.
 */
int
bind_mse_natives(
	struct vm_realm *realm,
	struct vm_object *natives)
{
	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(natives);
	return 0;
}
