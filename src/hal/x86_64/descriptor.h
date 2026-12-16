/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The amd64 descriptor-table and task-state-segment contract.
 */

#ifndef KERN_HAL_AMD64_DESCRIPTOR_H
#define KERN_HAL_AMD64_DESCRIPTOR_H

#include <hal/types.h>

int
amd64_descriptor_prepare(
	hal_cpu_id_t cpu);

void
amd64_descriptor_init(void);

void
amd64_debug_stack_bounds(
	uintptr_t *base,
	uintptr_t *top);

void
amd64_set_tss_rsp0(
	uintptr_t stack_top);

void
amd64_syscall_init(void);

void
amd64_load_gdt(
	const void *descriptor);

#endif
