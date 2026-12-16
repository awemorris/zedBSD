/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The amd64 interrupt-frame and interrupt-entry contract.
 */

#ifndef KERN_HAL_AMD64_INT_H
#define KERN_HAL_AMD64_INT_H

#include <hal/types.h>
#include "defs.h"

struct amd64_interrupt_frame {
	uint64_t r15, r14, r13, r12, r11, r10, r9, r8;
	uint64_t rbp, rdi, rsi, rdx, rcx, rbx, rax;
	uint64_t vector, error_code;
	uint64_t rip, cs, rflags, rsp, ss;
};

extern void *amd64_fault_table[32];
extern void *amd64_irq_table[64];
extern void *amd64_msi_table[AMD64_VECTOR_MSI_COUNT];

void
prekern_amd64_int_init(void);

void
amd64_int_load(void);

void
int_handler(
	struct amd64_interrupt_frame *frame);

struct amd64_interrupt_frame *
amd64_user_return_fault(
	struct amd64_interrupt_frame *frame);

/* The instructions of trap.S that return to ring 3, which a fault on one is reported by. */
extern const char amd64_user_return_iretq[];
extern const char amd64_user_return_sysretq[];

void
amd64_notify_entry(void);

void
amd64_syscall_fast_entry(void);

void
amd64_tlb_entry(void);

void
amd64_error_entry(void);

void
amd64_spurious_entry(void);

void
amd64_syscall_entry(void);

void
amd64_undefined_entry(void);

#endif
