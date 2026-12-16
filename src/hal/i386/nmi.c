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
 * the x86_64 directory, which has no hardware in it).  i386 stops other CPUs
 * with a fixed vector, so no NMI here is a stop request.
 */

#include <hal/hal.h>
#include "bsp.h"
#include "nmi.h"
#include "../x86_64/nmi-policy.h"

/*
 * The notes the NMI path leaves for the reporting path, one slot per CPU.
 *
 * A CPU's slot is written only by that CPU's NMI path and drained only by
 * that CPU's reporting path, so nothing is shared between CPUs.  It lives
 * as long as the kernel; zero means empty.
 */
static struct amd64_nmi_slot nmi_slots[I386_NMI_CPU_MAX];

/*
 * How many records each CPU's reporting path has taken, which decides how
 * many of them are printed.  Written only by that CPU's reporting path.
 */
static uint32_t nmi_reports[I386_NMI_CPU_MAX];

/*
 * Handles one NMI taken on the current CPU, from ring 3 or ring 0.
 */
void
i386_nmi_handle(
	struct interrupt_frame *fp)
{
	struct amd64_nmi_record record;
	enum amd64_nmi_action action;
	hal_cpu_id_t cpu;
	uint8_t reason;

	/* Reads which latch the board says raised the NMI and acknowledges it. */
	reason = i386_bsp_nmi_reason();
	i386_bsp_nmi_reason_clear(reason);

	/* Decides what this NMI means; the ring it hit is not part of that. */
	action = amd64_nmi_action(0, reason);

	/* Identifies the CPU for the report and the note. */
	cpu = hal_cpu_current();

	/* Stops the machine for a chipset error, saying where it hit. */
	if (action == AMD64_NMI_ACTION_FATAL) {
		hal_printf("i386 NMI cpu=%u reason=%02X eip=%08X cs=%04X\n",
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
	amd64_nmi_note(&nmi_slots[cpu], &record);
}

/*
 * Prints the NMI the current CPU noted since the last report, if any.
 */
void
i386_nmi_report(void)
{
	struct amd64_nmi_record record;
	hal_cpu_id_t cpu;
	uint32_t count;
	uint32_t number;
	bool enabled;
	int taken;
	int wanted;

	/* Keeps this CPU for the whole report: the slots are per CPU. */
	enabled = hal_irq_disable();
	cpu = hal_cpu_current();

	/* Looks for a note; most interrupts find none and leave at once. */
	taken = 0;
	if (cpu < I386_NMI_CPU_MAX)
		taken = amd64_nmi_take(&nmi_slots[cpu], &record, &count);
	if (taken) {
		/* Counts the report and asks whether this one is printed. */
		nmi_reports[cpu]++;
		number = nmi_reports[cpu];
		wanted = amd64_nmi_report_wanted(number);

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

	/* Puts the interrupt state back as it was. */
	if (enabled)
		hal_irq_enable();
}
