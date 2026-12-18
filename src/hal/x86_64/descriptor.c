/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Per-CPU amd64 global descriptor tables and task-state segments.
 */

#include <hal/hal.h>
#include "defs.h"
#include "descriptor.h"
#include "asm.h"
#include "int.h"
#include "percpu.h"
#include "space.h"

struct amd64_tss {
	uint32_t reserved0;
	uint64_t rsp0, rsp1, rsp2;
	uint64_t reserved1;
	uint64_t ist1, ist2, ist3, ist4, ist5, ist6, ist7;
	uint64_t reserved2;
	uint16_t reserved3;
	uint16_t iomap_base;
} __attribute__((packed));

struct table_descriptor {
	uint16_t limit;
	uint64_t base;
} __attribute__((packed));

struct descriptor_state {
	uint64_t gdt[7] __attribute__((aligned(16)));
	struct amd64_tss tss __attribute__((aligned(16)));
};

typedef char amd64_tss_size_must_be_104[
	sizeof(struct amd64_tss) == 104 ? 1 : -1];

static struct descriptor_state states[AMD64_SMP_MAX_CPUS];

/* IST1 double fault, IST2 NMI, IST3 machine check, IST4 debug. */
#define AMD64_IST_COUNT 4U

_Static_assert(AMD64_STACK_GUARD_SIZE >= 8192U,
    "an IST guard is deeper than the largest frame -Wframe-larger-than allows");

/*
 * The bottoms of each CPU's IST stacks in the kernel stack window, each
 * above an unmapped guard; 0 until amd64_descriptor_prepare().  Index 0 is
 * IST1.
 */
static uintptr_t ist_bottoms[AMD64_SMP_MAX_CPUS][AMD64_IST_COUNT];

/*
 * Makes the exception stacks of a CPU in the kernel stack window.  The
 * stacks live as long as the kernel and are never unmapped.  Calling it
 * again keeps the stacks already made, so a retry after a failure loses
 * nothing.
 */
int
amd64_descriptor_prepare(
	hal_cpu_id_t cpu)
{
	void *bottom;
	unsigned index;
	int error;

	/* Refuses a CPU the table has no room for. */
	if (cpu >= AMD64_SMP_MAX_CPUS)
		return HAL_ERR_INVALID;

	/* Makes each stack that is still missing. */
	for (index = 0; index < AMD64_IST_COUNT; index++) {
		if (ist_bottoms[cpu][index] != 0)
			continue;
		error = amd64_stack_map(&bottom);
		if (error != HAL_OK)
			return error;
		ist_bottoms[cpu][index] = (uintptr_t)bottom;
	}
	return HAL_OK;
}

/*
 * Initializes descriptor state for the current CPU.
 */
void
amd64_descriptor_init(
	void)
{
	struct table_descriptor gdtr;
	struct descriptor_state *state;
	uintptr_t base;
	uint64_t low;
	hal_cpu_id_t cpu;
	unsigned index;

	/* Refuses to load tables that name stacks that do not exist. */
	cpu = hal_cpu_current();
	for (index = 0; index < AMD64_IST_COUNT; index++) {
		if (cpu >= AMD64_SMP_MAX_CPUS || ist_bottoms[cpu][index] == 0)
			HAL_FATAL("amd64 exception stacks not prepared");
	}

	/* Selects and clears the current CPU's private descriptor state. */
	state = &states[cpu];
	base = (uintptr_t)&state->tss;
	hal_memset(state, 0, sizeof(*state));

	/* Installs kernel and user code and data descriptors unchanged. */
	state->gdt[1] = 0x00af9a000000ffffULL;
	state->gdt[2] = 0x00cf92000000ffffULL;
	state->gdt[3] = 0x00cff2000000ffffULL;
	state->gdt[4] = 0x00affa000000ffffULL;

	/* Encodes the private TSS as the final two GDT entries. */
	low = (sizeof(state->tss) - 1U) & 0xffffU;
	low |= (uint64_t)(base & 0xffffffU) << 16;
	low |= (uint64_t)0x89U << 40;
	low |= (uint64_t)((sizeof(state->tss) - 1U) >> 16 & 0x0fU) << 48;
	low |= (uint64_t)((base >> 24) & 0xffU) << 56;
	state->gdt[5] = low;
	state->gdt[6] = base >> 32;

	/*
	 * Provides IST1 for double faults, IST2 for NMIs, IST3 for machine
	 * checks and IST4 for debug exceptions, and disables the I/O bitmap.
	 * An NMI, a machine check or a debug exception can arrive between
	 * SYSCALL and its stack switch, while the stack pointer is still the
	 * user's.  Each stack has an unmapped guard below it, so one that
	 * overflows faults instead of writing over the tables above.
	 */
	state->tss.ist1 = ist_bottoms[cpu][0] + AMD64_STACK_SIZE;
	state->tss.ist2 = ist_bottoms[cpu][1] + AMD64_STACK_SIZE;
	state->tss.ist3 = ist_bottoms[cpu][2] + AMD64_STACK_SIZE;
	state->tss.ist4 = ist_bottoms[cpu][3] + AMD64_STACK_SIZE;
	state->tss.iomap_base = sizeof(state->tss);

	/* Loads the completed GDT and its TSS descriptor. */
	gdtr.limit = sizeof(state->gdt) - 1U;
	gdtr.base = (uintptr_t)state->gdt;
	amd64_load_gdt(&gdtr);
}

/*
 * Tells where the current CPU's debug-exception stack lies.
 */
void
amd64_debug_stack_bounds(
	uintptr_t *base,
	uintptr_t *top)
{
	struct descriptor_state *state;
	hal_cpu_id_t cpu;

	/* Selects the current CPU's private descriptor state. */
	cpu = hal_cpu_current();
	state = &states[cpu];

	/* The stack grows down from the address the TSS names. */
	*base = ist_bottoms[cpu][3];
	*top = (uintptr_t)state->tss.ist4;
}

/*
 * Updates the current CPU's ring-zero entry stack.
 */
void
amd64_set_tss_rsp0(
	uintptr_t stack_top)
{
	struct amd64_percpu *cpu;

	/* Publishes the stack used by privilege-level transitions. */
	states[hal_cpu_current()].tss.rsp0 = stack_top;

	/*
	 * SYSCALL switches stacks by hand, to the same top, once this CPU's
	 * private state is selected.
	 */
	__asm__ volatile("movq %%gs:0, %0" : "=r"(cpu));
	if (cpu != NULL && cpu->self == cpu)
		cpu->syscall_rsp = stack_top;
}

/*
 * Enables the SYSCALL instruction on the current CPU: its entry, the
 * segments it and SYSRET load, and the flags it clears.
 */
void
amd64_syscall_init(
	void)
{
	uint64_t efer;

	/*
	 * Kernel CS/SS from 0x08; user SS/CS from STAR[63:48] + 8 and + 16.
	 * AMD's SYSRET takes the RPL of SS from STAR as it is, where Intel's
	 * forces it to 3, so the base carries RPL 3: SS is 0x13 + 8 = 0x1b
	 * and CS is (0x13 + 16) | 3 = 0x23.
	 */
	asm_write_msr(AMD64_MSR_STAR,
	    ((uint64_t)((SEG_USER_DATA - 8U) | 3U) << 48) |
	    ((uint64_t)SEG_KERNEL_CODE << 32));
	asm_write_msr(AMD64_MSR_LSTAR, (uint64_t)(uintptr_t)amd64_syscall_fast_entry);

	/* Enters with interrupts, traps, direction, alignment checks and NT clear. */
	asm_write_msr(AMD64_MSR_FMASK, 0x00047700U);

	/*
	 * Turns SYSCALL on. Fast FXSAVE (AMD) stays off: the kernel's
	 * FXSAVE/FXRSTOR must carry the XMM registers.
	 */
	efer = asm_read_msr(AMD64_MSR_EFER);
	asm_write_msr(AMD64_MSR_EFER,
	    (efer | AMD64_EFER_SCE) & ~(uint64_t)AMD64_EFER_FFXSR);
}
