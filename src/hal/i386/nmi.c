/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The i386 non-maskable-interrupt path.
 *
 * An NMI is not an exception of the interrupted program.  It reports a
 * condition of the machine (a chipset error, a debugger or hypervisor
 * request) and arrives at any instruction, in ring 3 or ring 0 alike.  So
 * this path treats the two rings the same and does only what an NMI can
 * safely do:
 *
 *   - It never gives the interrupted process a signal, never registers a
 *     user frame, never runs the kernel's fault or user-return callbacks,
 *     and never enables interrupts, takes a lock, sleeps or switches.
 *   - A chipset error the board reports is fatal: memory or a bus may
 *     already hold bad data.
 *   - Any other NMI is only noted in a per-CPU slot (a count, and where it
 *     hit), and the interrupted code resumes.  The note is printed later by
 *     i386_nmi_report(), from an ordinary interrupt path, because printing
 *     is not safe from an NMI that may have interrupted the printer.
 *
 * The decisions themselves are the shared x86 NMI policy (nmi-policy.c in
 * the x86 directory, which has no hardware in it).  i386 stops other CPUs
 * with a fixed vector, so no NMI here is a stop request.
 */

#include <hal/hal.h>
#include "atomic-guard.h"
#include "bsp.h"
#include "nmi.h"
#include "../x86/nmi-policy.h"

/*
 * The notes the NMI path leaves for the reporting path, one slot per CPU.
 *
 * A CPU's slot is written only by that CPU's NMI path and drained only by
 * that CPU's reporting path, so nothing is shared between CPUs.  It lives
 * as long as the kernel; zero means empty.
 */
static struct x86_nmi_slot nmi_slots[I386_NMI_CPU_MAX];

/*
 * How many records each CPU's reporting path has taken, which decides how
 * many of them are printed.  Written only by that CPU's reporting path.
 */
static uint32_t nmi_reports[I386_NMI_CPU_MAX];

/*
 * Whether some CPU may have a note waiting: set by the NMI path after it
 * fills a slot, and cleared by a report that found no note left on any CPU,
 * so that an interrupt with nothing to report costs one load.  Read and
 * written atomically.
 */
static int nmi_noted;

static int nmi_any_waiting(void);

/*
 * Handles one NMI taken on the current CPU, from ring 3 or ring 0.
 */
void
i386_nmi_handle(
	struct interrupt_frame *fp)
{
	struct x86_nmi_record record;
	enum x86_nmi_action action;
	hal_cpu_id_t cpu;
	uint8_t reason;

	/* Reads which latch the board says raised the NMI and acknowledges it. */
	reason = i386_bsp_nmi_reason();
	i386_bsp_nmi_reason_clear(reason);

	/* Decides what this NMI means; the ring it hit is not part of that. */
	action = x86_nmi_action(0, reason);

	/* Identifies the CPU for the report and the note. */
	cpu = hal_cpu_current();

	/* Stops the machine for a chipset error, saying where it hit. */
	if (action == X86_NMI_ACTION_FATAL) {
		/* Gives up the atomic guard this CPU may hold, so that no other CPU waits for a CPU that stops. */
		i386_atomic_guard_abandon();

		/* Bounds the console waits of the report. */
		i386_bsp_cons_fatal();
		hal_printf("hal: NMI cpu=%u reason=%02X eip=%08X cs=%04X\n",
			   (uint32_t)cpu,
			   (uint32_t)reason,
			   fp->eip,
			   (uint32_t)fp->cs);
		HAL_FATAL("i386 NMI: chipset error");
	}

	/* Leaves the note for the reporting path; a CPU number out of range is not noted. */
	if (cpu >= I386_NMI_CPU_MAX)
		return;

	record.cpu = (uint32_t)cpu;
	record.reason = (uint32_t)reason;
	record.rip = fp->eip;
	record.cs = fp->cs;
	x86_nmi_note(&nmi_slots[cpu], &record);

	/* Tells the reporting path that a note may be waiting. */
	__atomic_store_n(&nmi_noted, 1, __ATOMIC_SEQ_CST);
}

/*
 * Prints the NMI the current CPU noted since the last report, if any.
 */
void
i386_nmi_report(
	void)
{
	struct x86_nmi_record record;
	hal_cpu_id_t cpu;
	uint32_t count;
	uint32_t number;
	bool enabled;
	int taken;
	int wanted;

	/* Most interrupts find nothing noted on any CPU and leave at once. */
	if (!__atomic_load_n(&nmi_noted, __ATOMIC_SEQ_CST))
		return;

	/* Keeps this CPU for the whole report: the slots are per CPU. */
	enabled = hal_irq_disable();
	cpu = hal_cpu_current();

	/* Looks for a note; most interrupts find none and leave at once. */
	taken = 0;
	if (cpu < I386_NMI_CPU_MAX)
		taken = x86_nmi_take(&nmi_slots[cpu], &record, &count);
	if (taken) {
		/* Counts the report and asks whether this one is printed. */
		nmi_reports[cpu]++;
		number = nmi_reports[cpu];
		wanted = x86_nmi_report_wanted(number);

		/* Prints the first reports and then one in a while; count is every NMI so far. */
		if (wanted) {
			hal_printf("i386: NMI cpu=%u count=%u reason=%02X eip=%08X cs=%04X ring=%u\n",
				   record.cpu,
				   count,
				   record.reason,
				   (uint32_t)record.rip,
				   (uint32_t)record.cs,
				   (uint32_t)(record.cs & 3U));
		}
	}

	/*
	 * Drops the mark when no CPU has a note left; a note that a CPU's NMI
	 * path fills after the mark is dropped raises it again, and one filled
	 * before is seen by the look.
	 */
	__atomic_store_n(&nmi_noted, 0, __ATOMIC_SEQ_CST);
	if (nmi_any_waiting())
		__atomic_store_n(&nmi_noted, 1, __ATOMIC_SEQ_CST);

	/* Puts the interrupt state back as it was. */
	if (enabled)
		hal_irq_enable();
}

/*
 * Reports whether any CPU has a note that is complete and not yet reported.
 */
static int
nmi_any_waiting(
	void)
{
	unsigned index;
	uint32_t state;

	/* Looks at the slot of every CPU. */
	for (index = 0; index < I386_NMI_CPU_MAX; index++) {
		state = __atomic_load_n(&nmi_slots[index].state, __ATOMIC_SEQ_CST);
		if (state != X86_NMI_SLOT_EMPTY)
			return 1;
	}

	/* Succeeded: every slot is empty. */
	return 0;
}
