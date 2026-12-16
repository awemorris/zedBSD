/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The judgement of the MMU's fault record (see nvrtx-fault.h), which touches
 * no hardware.
 */

#include <stddef.h>
#include <stdint.h>

#include "drivers/gpu/nvrtx/nvrtx-fault.h"

/*
 * Judges the record read now.  before is the record read before the GSP
 * started (NULL when it was not read): a record equal to it in every field
 * is an earlier boot's, not one this boot made.  console_size is the kept
 * console's size in bytes, 0 when none is kept.
 *
 * Returns NVRTX_FAULT_NONE for no record or an old one, NVRTX_FAULT_CONSOLE
 * for a CPU's access through the BAR1 window to an address inside the
 * console, and NVRTX_FAULT_OTHER for anything else.
 */
unsigned
nvrtx_fault_kind(
	const struct nvrtx_fault_record *before,
	const struct nvrtx_fault_record *now,
	uint64_t console_size)
{
	uint32_t engine;
	uint32_t client;

	/* No record waits. */
	if ((now->status & NVRTX_FAULT_STATUS_PENDING) == 0U && now->info == 0U)
		return NVRTX_FAULT_NONE;

	/* The record was there before the GSP started. */
	if (before != NULL &&
	    before->status == now->status &&
	    before->info == now->info &&
	    before->address == now->address &&
	    before->instance == now->instance)
		return NVRTX_FAULT_NONE;

	/* A write or read of the CPU through the window, inside the console. */
	engine = now->instance & NVRTX_FAULT_ENGINE_MASK;
	client = (now->info >> NVRTX_FAULT_CLIENT_SHIFT) & NVRTX_FAULT_CLIENT_MASK;
	if (engine == NVRTX_FAULT_ENGINE_BAR1 &&
	    (client == NVRTX_FAULT_CLIENT_CPU || client == NVRTX_FAULT_CLIENT_CPU_POSTED) &&
	    console_size != 0U &&
	    now->address < console_size)
		return NVRTX_FAULT_CONSOLE;

	/* Anything else is a fault to show. */
	return NVRTX_FAULT_OTHER;
}

/*
 * Says whether a record waits to be read: the status says so, or the
 * information word is valid.
 */
int
nvrtx_fault_waiting(
	const struct nvrtx_fault_record *record)
{
	if ((record->status & NVRTX_FAULT_STATUS_PENDING) != 0U)
		return 1;
	if ((record->info & NVRTX_FAULT_INFO_VALID) != 0U)
		return 1;
	return 0;
}
