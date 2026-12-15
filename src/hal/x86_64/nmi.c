/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The amd64 non-maskable-interrupt path.
 *
 * An NMI is not an exception of the interrupted program.  It reports a
 * condition of the machine (a chipset error, a debugger or hypervisor
 * request, a panicking CPU asking the others to stop) and arrives at any
 * instruction, in ring 3 or ring 0 alike, on a per-CPU stack of its own,
 * with further NMIs blocked until the handler returns by IRET.  So this path
 * treats the two rings the same and does only what an NMI can safely do:
 *
 *   - It never gives the interrupted process a signal, never registers a
 *     user frame, never runs the kernel's fault or user-return callbacks,
 *     and never enables interrupts, takes a lock, sleeps or switches.
 *   - A stop request parks every CPU but the one that asked for it.
 *   - A chipset system-error or I/O-channel-check latch is fatal: memory or
 *     a bus may already hold bad data.
 *   - Any other NMI is only noted in a per-CPU slot (a count, and where it
 *     hit), and the interrupted code resumes.  The note is printed later by
 *     amd64_nmi_report(), from an ordinary interrupt path, because printing
 *     is not safe from an NMI that may have interrupted the printer.
 *
 * The decisions themselves are in nmi-policy.c.
 */

#include <hal/hal.h>
#include "bsp.h"
#include "defs.h"
#include "nmi.h"
#include "nmi-policy.h"
#include "smp.h"

/*
 * The notes the NMI path leaves for the reporting path, one slot per CPU.
 *
 * A CPU's slot is written only by that CPU's NMI path and drained only by
 * that CPU's reporting path, so nothing is shared between CPUs.  It lives
 * as long as the kernel; zero means empty.
 */
static struct amd64_nmi_slot nmi_slots[AMD64_SMP_MAX_CPUS];

/*
 * How many records each CPU's reporting path has taken, which decides how
 * many of them are printed.  Written only by that CPU's reporting path.
 */
static uint32_t nmi_reports[AMD64_SMP_MAX_CPUS];

/*
 * Handles one NMI taken on the current CPU, from ring 3 or ring 0.
 */
void
amd64_nmi_handle(
	struct amd64_interrupt_frame *frame)
{
	struct amd64_nmi_record record;
	enum amd64_nmi_action action;
	hal_cpu_id_t cpu;
	uint8_t reason;
	int stop;

	/* Asks whether a panicking CPU sent this NMI to stop this one. */
	stop = amd64_smp_stop_requested();

	/*
	 * Reads which chipset latch raised the NMI and acknowledges it.  A stop
	 * NMI never touches the port: the CPU is about to halt for good.
	 */
	reason = 0;
	if (!stop) {
		reason = amd64_bsp_nmi_reason();
		amd64_bsp_nmi_reason_clear(reason);
	}

	/* Decides what this NMI means; the ring it hit is not part of that. */
	action = amd64_nmi_action(stop, reason);

	/* Halts this CPU for a panic stop. */
	if (action == AMD64_NMI_ACTION_PARK)
		hal_cpu_park();

	/* Identifies the CPU for the report and the note. */
	cpu = hal_cpu_current();

	/* Stops the machine for a chipset error, saying where it hit. */
	if (action == AMD64_NMI_ACTION_FATAL) {
		/* Bounds the console waits of the report (BUG-887). */
		pcat_cons_output_fatal();
		hal_printf("amd64 NMI cpu=%u reason=%02X rip=%08X:%08X cs=%04X\n",
			   (uint32_t)cpu,
			   (uint32_t)reason,
			   (uint32_t)(frame->rip >> 32),
			   (uint32_t)frame->rip,
			   (uint32_t)frame->cs);
		HAL_FATAL("amd64 NMI: chipset error");
	}

	/* Leaves the note for the reporting path; a CPU number out of range is not noted. */
	if (cpu >= AMD64_SMP_MAX_CPUS)
		return;

#ifdef AMD64_NMI_TEST
	/* Test builds only: lets the NMI test hook count this NMI; it does nothing but an atomic addition. */
	amd64_nmi_test_received((uint32_t)cpu, frame->cs);
#endif

	record.cpu = (uint32_t)cpu;
	record.reason = (uint32_t)reason;
	record.rip = frame->rip;
	record.cs = frame->cs;
	amd64_nmi_note(&nmi_slots[cpu], &record);
}

/*
 * Prints the NMI the current CPU noted since the last report, if any.
 */
void
amd64_nmi_report(void)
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
	if (cpu < AMD64_SMP_MAX_CPUS)
		taken = amd64_nmi_take(&nmi_slots[cpu], &record, &count);
	if (taken) {
		/* Counts the report and asks whether this one is printed. */
		nmi_reports[cpu]++;
		number = nmi_reports[cpu];
		wanted = amd64_nmi_report_wanted(number);

		/* Prints the first reports and then one in a while; count is every NMI so far. */
		if (wanted) {
			hal_printf("amd64: NMI cpu=%u count=%u reason=%02X rip=%08X:%08X cs=%04X ring=%u\n",
				   (uint32_t)record.cpu,
				   count,
				   record.reason,
				   (uint32_t)(record.rip >> 32),
				   (uint32_t)record.rip,
				   (uint32_t)record.cs,
				   (uint32_t)(record.cs & 3U));
		}
	}

	/* Puts the interrupt state back as it was. */
	if (enabled)
		hal_irq_enable();
}
