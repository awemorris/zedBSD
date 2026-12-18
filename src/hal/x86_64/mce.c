/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The amd64 machine-check path.
 *
 * A machine check is a report of the machine, not an exception of the
 * interrupted program: it arrives at any instruction, in ring 3 or ring 0,
 * on a stack of its own (IST3), possibly right after SYSCALL before the
 * kernel stack is loaded.  So this path treats the two rings the same, gives
 * the interrupted process no signal and registers no user frame, and never
 * returns: the machine may already have bad data.  It prints what the banks
 * hold and stops through HAL_FATAL, which hands the stop to the kernel (the
 * screen and log, then the panic.action policy, by default a reboot).
 *
 * CR4.MCE is what makes it an exception at all: with the bit clear, an
 * uncorrectable machine check shuts the CPU down and the machine resets with
 * nothing left behind.  The registers are never cleared here, so the
 * record survives a warm reset.
 *
 * The decisions themselves are in ../x86/mce-policy.c.
 */

#include <hal/hal.h>
#include "asm.h"
#include "bsp.h"
#include "debug-log.h"
#include "mce.h"
#include "../x86/mce-policy.h"

static uint32_t cpuid_edx(void);
static void print_u64(const char *name, uint64_t value);
static void wait_for_error_cpu(void);

/*
 * How long a CPU with no error in its own banks waits before it stops the
 * machine: at most this many TSC ticks (some 0.3 to 1 second at 1 to 4 GHz)
 * and at most this many tries, whichever ends first, so a TSC that does not
 * tick (a hypervisor's) cannot make the wait endless.
 */
#define MCE_WAIT_TSC_TICKS  0x40000000ULL
#define MCE_WAIT_TRIES      0x4000000U

/*
 * Reads CPUID.1:EDX, which needs no per-CPU state and so is safe in a
 * machine check.
 */
static uint32_t
cpuid_edx(
	void)
{
	uint32_t eax;
	uint32_t ebx;
	uint32_t ecx;
	uint32_t edx;

	/* Asks for the feature leaf. */
	eax = 1;
	ecx = 0;
	__asm__ volatile("cpuid"
	    : "+a"(eax), "=b"(ebx), "+c"(ecx), "=d"(edx));
	(void)eax;
	(void)ebx;
	(void)ecx;

	/* Reports the feature bits. */
	return edx;
}

/*
 * Waits a bounded time so that a CPU that holds the error can take the stop.
 *
 * A machine check broadcast to every CPU makes each of them report.  The
 * first CPU into HAL_FATAL owns the stop and parks the others, so a CPU
 * whose own banks are empty would otherwise be able to stop the machine
 * before the CPU that holds the error has printed it.  The CPU that holds the
 * error never waits; it takes the stop, and its NMI ends this wait of the
 * others.  When no CPU holds an error (a machine check that left nothing in
 * the banks), the wait just ends.
 */
static void
wait_for_error_cpu(void)
{
	uint64_t start;
	uint64_t now;
	uint32_t low;
	uint32_t high;
	uint32_t tries;

	/* Reads the TSC, which needs no per-CPU state. */
	__asm__ volatile("rdtsc" : "=a"(low), "=d"(high));
	start = ((uint64_t)high << 32) | low;

	/* Spins until the time or the number of tries is up. */
	for (tries = 0; tries < MCE_WAIT_TRIES; tries++) {
		__asm__ volatile("pause" : : : "memory");
		__asm__ volatile("rdtsc" : "=a"(low), "=d"(high));
		now = ((uint64_t)high << 32) | low;
		if (now - start >= MCE_WAIT_TSC_TICKS)
			break;
	}
}

/*
 * Prints one 64-bit value as high:low words, which every printf form of the
 * HAL can show.
 */
static void
print_u64(
	const char *name,
	uint64_t value)
{
	/* Names the value and splits it. */
	hal_printf(" %s=%08X:%08X", name,
	    (uint32_t)(value >> 32),
	    (uint32_t)value);
}

/*
 * Reports whether this CPU implements the machine-check exception.
 */
int
amd64_mce_available(
	void)
{
	/* Asks CPUID, which a hypervisor may have masked. */
	return x86_mce_cpuid_has_mce(cpuid_edx());
}

/*
 * Prints what the firmware left of the machine-check registers.
 */
void
amd64_mce_report_boot(void)
{
	uint64_t mcg_cap;
	uint64_t mcg_ctl;
	uint32_t banks;
	uint32_t bank;
	uint64_t cr4;
	uint32_t ctl_mask;
	uint32_t val_mask;
	uint32_t edx;

	/* Reads the CR4 this CPU runs with, to show whether CR4.MCE is on. */
	__asm__ volatile("movq %%cr4,%0" : "=r"(cr4));

	/* A CPU without the architecture has nothing to read. */
	edx = cpuid_edx();
	if (!x86_mce_cpuid_has_mca(edx)) {
		amd64_hal_debugf("hal: MCE mce=%d mca=0 cr4=%08X:%08X\n",
		    x86_mce_cpuid_has_mce(edx),
		    (uint32_t)(cr4 >> 32),
		    (uint32_t)cr4);
		return;
	}

	/* Reads the capability and the global control, if it exists. */
	mcg_cap = asm_read_msr(X86_MSR_MCG_CAP);
	banks = x86_mce_bank_count(mcg_cap);
	mcg_ctl = 0;
	if ((mcg_cap & X86_MCG_CAP_CTL_P) != 0U)
		mcg_ctl = asm_read_msr(X86_MSR_MCG_CTL);

	/*
	 * Marks the banks whose error reporting the firmware enabled, and the
	 * banks that still hold an error from before this boot (a warm reset
	 * keeps the status registers), which a later machine check report would
	 * show beside its own.
	 */
	ctl_mask = 0;
	val_mask = 0;
	for (bank = 0; bank < banks; bank++) {
		if (asm_read_msr(x86_mce_bank_msr(bank, X86_MCE_BANK_CTL)) != 0U)
			ctl_mask |= 1U << bank;
		if (x86_mce_status_valid(asm_read_msr(x86_mce_bank_msr(bank, X86_MCE_BANK_STATUS))))
			val_mask |= 1U << bank;
	}

	/* Leaves the record in the boot log. */
	amd64_hal_debugf("hal: MCE mce=%d mca=1 cr4=%08X:%08X banks=%u cap=%08X:%08X mcg_ctl=%08X:%08X ctl_mask=%08X val_mask=%08X\n",
	    x86_mce_cpuid_has_mce(edx),
	    (uint32_t)(cr4 >> 32),
	    (uint32_t)cr4,
	    banks,
	    (uint32_t)(mcg_cap >> 32),
	    (uint32_t)mcg_cap,
	    (uint32_t)(mcg_ctl >> 32),
	    (uint32_t)mcg_ctl,
	    ctl_mask,
	    val_mask);
}

/*
 * Handles one machine check on the current CPU.
 */
void
amd64_mce_handle(
	struct amd64_interrupt_frame *frame)
{
	uint64_t output_token;
	uint64_t mcg_cap;
	uint64_t mcg_status;
	uint64_t status;
	uint32_t banks;
	uint32_t bank;
	uint32_t printed;
	uint32_t edx;

	/* Bounds the console waits of the report that follows. */
	pcat_cons_output_fatal();

	/*
	 * Keeps the console this CPU's for the report, so that a machine check
	 * broadcast to every CPU does not interleave their lines.  Names the
	 * CPU by its APIC identity: the per-CPU state may be what broke.
	 */
	output_token = pcat_cons_output_begin();
	hal_printf("\namd64 machine check: apic=%u cs=%04X rip=%08X:%08X rflags=%08X\n",
	    pcat_cpu_identity(),
	    (uint32_t)frame->cs,
	    (uint32_t)(frame->rip >> 32),
	    (uint32_t)frame->rip,
	    (uint32_t)frame->rflags);

	/* Without the architecture there is nothing more to read. */
	edx = cpuid_edx();
	printed = 0;
	if (!x86_mce_cpuid_has_mca(edx)) {
		hal_printf("amd64 MCE: the CPU has no machine-check banks\n");
	} else {
		/* Reads the global state: the capability, and how far the error got. */
		mcg_cap = asm_read_msr(X86_MSR_MCG_CAP);
		mcg_status = asm_read_msr(X86_MSR_MCG_STATUS);
		banks = x86_mce_bank_count(mcg_cap);
		hal_printf("amd64 MCE: banks=%u mcg_status=%08X:%08X%s%s%s\n",
		    banks,
		    (uint32_t)(mcg_status >> 32),
		    (uint32_t)mcg_status,
		    (mcg_status & X86_MCG_STATUS_RIPV) != 0U ? " RIPV" : "",
		    (mcg_status & X86_MCG_STATUS_EIPV) != 0U ? " EIPV" : "",
		    (mcg_status & X86_MCG_STATUS_MCIP) != 0U ? " MCIP" : "");

		/* Prints each bank that holds an error, and leaves it in place. */
		for (bank = 0; bank < banks; bank++) {
			status = asm_read_msr(x86_mce_bank_msr(bank, X86_MCE_BANK_STATUS));
			if (!x86_mce_status_valid(status))
				continue;
			printed++;
			hal_printf("amd64 MCE: bank=%u", bank);
			print_u64("status", status);
			hal_printf("%s%s%s",
			    x86_mce_status_uncorrected(status) ? " UNCORRECTED" : " corrected",
			    (status & X86_MCI_STATUS_OVER) != 0U ? " OVER" : "",
			    (status & X86_MCI_STATUS_EN) != 0U ? " EN" : "");
			if (x86_mce_status_has_addr(status)) {
				print_u64("addr",
				    asm_read_msr(x86_mce_bank_msr(bank, X86_MCE_BANK_ADDR)));
			}
			if (x86_mce_status_has_misc(status)) {
				print_u64("misc",
				    asm_read_msr(x86_mce_bank_msr(bank, X86_MCE_BANK_MISC)));
			}
			hal_printf("\n");
		}

		/* Says so when no bank holds an error (another CPU's, or one not logged). */
		if (printed == 0)
			hal_printf("amd64 MCE: no bank of this CPU holds an error\n");
	}
	pcat_cons_output_end(output_token);

	/* Lets a CPU that holds an error stop the machine before one that does not. */
	if (printed == 0)
		wait_for_error_cpu();

	/* Stops: the kernel's policy decides whether the machine then resets. */
	HAL_FATAL("amd64 machine check");

	/* Halts permanently should the fatal path return. */
	for (;;)
		asm_hlt();
}
