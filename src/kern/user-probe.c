/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The record of the last user fault.
 *
 * The trap entry in fault.c fills the record, so that tests can observe the
 * last trap without a debugger.  The magic is published last, and a reader
 * trusts the record only when the magic is there.
 */

#include "kern/user-probe.h"

volatile struct user_fault_probe user_fault_probe;

_Static_assert(sizeof(user_fault_probe.fault_address) == sizeof(uintptr_t),
	       "user fault address width must match uintptr_t");

/*
 * Clears the fault probe.
 */
void
user_probe_init(
	void)
{
	/* Invalidates the record and restarts its counter. */
	user_fault_probe.magic = 0;
	user_fault_probe.count = 0;
}
