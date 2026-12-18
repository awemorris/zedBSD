/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The i386 machine-check path.
 *
 * A machine check is a report of the machine, not an exception of the
 * interrupted program, so this path treats ring 3 and ring 0 the same, gives
 * the interrupted process no signal and never returns: the machine may
 * already have bad data.  It prints what the banks hold and stops through
 * HAL_FATAL, which hands the stop to the kernel (the screen and log, then the
 * panic.action policy, by default a reboot).
 *
 * CR4.MCE is what makes it an exception at all: with the bit clear,
 * an uncorrectable machine check shuts the CPU down and the machine resets
 * with nothing left behind.  The HAL sets the bit only on a CPU that has the
 * machine-check architecture too (CPUID.1:EDX bit 14): a Pentium or a K6 has
 * the exception alone, on a pin that boards often wire wrongly, and is left
 * with the bit clear as it was.  So the Pentium branch of the handler below
 * is not reached today.  The bank registers are never cleared here.
 *
 * i386 has no system-call entry that runs on the user's stack, so the
 * machine check needs no stack of its own.
 *
 * The decisions themselves are in ../x86/mce-policy.c.
 */

#include <hal/hal.h>
#include "asm.h"
#include "atomic-guard.h"
#include "bsp.h"
#include "i386.h"
#include "mce.h"
#include "../x86/mce-policy.h"

static uint32_t cpuid_edx(void);
static uint64_t read_msr(uint32_t msr);
static void print_u64(const char *name, uint64_t value);

/*
 * Reads CPUID.1:EDX, or 0 for a CPU that has no CPUID.
 */
static uint32_t
cpuid_edx(void)
{
	uint32_t eax;
	uint32_t ebx;
	uint32_t ecx;
	uint32_t edx;

	/* A 386 and an early 486 have no CPUID, and so no machine check. */
	if (!i386_cpuid_supported())
		return 0;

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
 * Reads one model-specific register.
 */
static uint64_t
read_msr(
	uint32_t msr)
{
	uint32_t low;
	uint32_t high;

	/* Reads EDX:EAX of the register. */
	__asm__ volatile("rdmsr" : "=a"(low), "=d"(high) : "c"(msr));
	return ((uint64_t)high << 32) | low;
}

/*
 * Prints one 64-bit value as high:low words.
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
 * Sets CR4.MCE on the current CPU when it has the exception and the
 * architecture.
 */
void
i386_mce_init_cpu(void)
{
	uint32_t cr4;
	uint32_t edx;

	/* Leaves a CPU without the exception or without the architecture alone. */
	edx = cpuid_edx();
	if (!x86_mce_cpuid_has_mce(edx) || !x86_mce_cpuid_has_mca(edx))
		return;

	/* Reads CR4, adds the machine-check bit and writes it back. */
	__asm__ volatile("movl %%cr4, %0" : "=r"(cr4));
	cr4 = (uint32_t)x86_mce_cr4(cr4, edx);
	__asm__ volatile("movl %0, %%cr4" : : "r"(cr4) : "memory");
}

/*
 * Prints what the firmware left of the machine-check registers.
 */
void
i386_mce_report_boot(void)
{
	uint64_t mcg_cap;
	uint64_t mcg_ctl;
	uint32_t banks;
	uint32_t bank;
	uint32_t ctl_mask;
	uint32_t val_mask;
	uint32_t edx;

	/* A CPU without the architecture has nothing to read. */
	edx = cpuid_edx();
	if (!x86_mce_cpuid_has_mca(edx)) {
		hal_printf("hal: MCE mce=%d mca=0\n",
		    x86_mce_cpuid_has_mce(edx));
		return;
	}

	/* Reads the capability and the global control, if it exists. */
	mcg_cap = read_msr(X86_MSR_MCG_CAP);
	banks = x86_mce_bank_count(mcg_cap);
	mcg_ctl = 0;
	if ((mcg_cap & X86_MCG_CAP_CTL_P) != 0U)
		mcg_ctl = read_msr(X86_MSR_MCG_CTL);

	/*
	 * Marks the banks whose error reporting the firmware enabled, and the
	 * banks that still hold an error from before this boot (a warm reset
	 * keeps the status registers), which a later machine check report would
	 * show beside its own.
	 */
	ctl_mask = 0;
	val_mask = 0;
	for (bank = 0; bank < banks; bank++) {
		if (read_msr(x86_mce_bank_msr(bank, X86_MCE_BANK_CTL)) != 0U)
			ctl_mask |= 1U << bank;
		if (x86_mce_status_valid(read_msr(x86_mce_bank_msr(bank, X86_MCE_BANK_STATUS))))
			val_mask |= 1U << bank;
	}

	/* Leaves the record in the boot log. */
	hal_printf("hal: MCE mce=%d mca=1 banks=%u cap=%08X:%08X mcg_ctl=%08X:%08X ctl_mask=%08X val_mask=%08X\n",
	    x86_mce_cpuid_has_mce(edx),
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
i386_mce_handle(
	struct interrupt_frame *fp)
{
	uint64_t mcg_cap;
	uint64_t mcg_status;
	uint64_t status;
	uint32_t banks;
	uint32_t bank;
	uint32_t printed;
	uint32_t edx;

	/* Gives up the atomic guard this CPU may hold, so that no other CPU waits for a CPU that stops. */
	i386_atomic_guard_abandon();

	/* Bounds the console waits of the report, and names where the machine check hit. */
	i386_bsp_cons_fatal();
	hal_printf("\ni386 machine check: cs=%04X eip=%08X eflags=%08X\n",
	    (uint32_t)fp->cs,
	    fp->eip,
	    fp->eflags);

	/* Reads the registers the CPU has. */
	edx = cpuid_edx();
	printed = 0;
	if (x86_mce_cpuid_has_mca(edx)) {
		/* Reads the global state: the capability, and how far the error got. */
		mcg_cap = read_msr(X86_MSR_MCG_CAP);
		mcg_status = read_msr(X86_MSR_MCG_STATUS);
		banks = x86_mce_bank_count(mcg_cap);
		hal_printf("hal: machine check: banks=%u mcg_status=%08X:%08X%s%s%s\n",
		    banks,
		    (uint32_t)(mcg_status >> 32),
		    (uint32_t)mcg_status,
		    (mcg_status & X86_MCG_STATUS_RIPV) != 0U ? " RIPV" : "",
		    (mcg_status & X86_MCG_STATUS_EIPV) != 0U ? " EIPV" : "",
		    (mcg_status & X86_MCG_STATUS_MCIP) != 0U ? " MCIP" : "");

		/* Prints each bank that holds an error, and leaves it in place. */
		for (bank = 0; bank < banks; bank++) {
			status = read_msr(x86_mce_bank_msr(bank, X86_MCE_BANK_STATUS));
			if (!x86_mce_status_valid(status))
				continue;
			printed++;
			hal_printf("hal: machine check: bank=%u", bank);
			print_u64("status", status);
			hal_printf("%s%s%s",
			    x86_mce_status_uncorrected(status) ? " UNCORRECTED" : " corrected",
			    (status & X86_MCI_STATUS_OVER) != 0U ? " OVER" : "",
			    (status & X86_MCI_STATUS_EN) != 0U ? " EN" : "");
			if (x86_mce_status_has_addr(status)) {
				print_u64("addr",
				    read_msr(x86_mce_bank_msr(bank, X86_MCE_BANK_ADDR)));
			}
			if (x86_mce_status_has_misc(status)) {
				print_u64("misc",
				    read_msr(x86_mce_bank_msr(bank, X86_MCE_BANK_MISC)));
			}
			hal_printf("\n");
		}

		/* Says so when no bank holds an error. */
		if (printed == 0)
			hal_printf("hal: machine check: no bank of this CPU holds an error\n");
	} else if (x86_mce_cpuid_has_mce(edx)) {
		/*
		 * The Pentium's two registers hold the address and the type of the
		 * cycle.  Not reached while the HAL leaves CR4.MCE clear on a
		 * Pentium (see the head of this file); reading the type may clear
		 * its check bit.
		 */
		hal_printf("hal: machine check: P5");
		print_u64("addr", read_msr(X86_MSR_P5_MC_ADDR));
		print_u64("type", read_msr(X86_MSR_P5_MC_TYPE));
		hal_printf("\n");
	}

	/* Stops: the kernel's policy decides whether the machine then resets. */
	HAL_FATAL("i386 machine check");

	/* Halts permanently should the fatal path return. */
	for (;;)
		asm_hlt();
}
