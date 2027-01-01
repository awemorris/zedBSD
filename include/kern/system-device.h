/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * System device (/dev/system)
 */

#ifndef KERN_KERN_SYSTEM_DEVICE_H
#define KERN_KERN_SYSTEM_DEVICE_H

#include <stdbool.h>

int
system_device_register(void);

/* Tells whether a system sleep is under way.  Any context, no lock. */
bool
system_sleep_active(
	void);

/* Common thread-context boundary for every orderly halt or reboot path. */
int
system_shutdown_prepare(void);

/*
 * Writes every volume out and leaves every device running, for the end of
 * init: the machine is stopped or reset next.  last is 1 for the last try: the
 * disks are then flushed though a volume failed, and the screen does not say
 * that another try follows.  A failing volume is given up as in
 * system_shutdown_prepare().  Returns 0, or the first error, and may be called
 * again.  A raw disk that could not be flushed is only logged.  Thread
 * context, no lock held.
 */
int
system_shutdown_volumes(
	int last);

#endif
