/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Low-level amd64 instruction and memory-barrier wrappers.
 */

#include "asm.h"
#include "cr4-policy.h"
#include "defs.h"
#include <hal/hal.h>
#include "debug-log.h"
#include "mce.h"
#include "xstate.h"

/*
 * Disables maskable interrupts on the current CPU.
 */
void
asm_cli(
	void)
{
	/* Prevents compiler memory operations from crossing the CLI. */
	__asm__ volatile("cli" ::: "memory");
}

/*
 * Enables maskable interrupts on the current CPU.
 */
void
asm_sti(
	void)
{
	/* Prevents compiler memory operations from crossing the STI. */
	__asm__ volatile("sti" ::: "memory");
}

/*
 * Halts the current CPU until an interrupt or reset arrives.
 */
void
asm_hlt(
	void)
{
	/* Enters the architectural halted state. */
	__asm__ volatile("hlt");
}

/*
 * Implements the public HAL halt primitive.
 */
void
hal_halt(
	void)
{
	/* Delegates to the amd64 halt instruction wrapper. */
	asm_hlt();
}

/*
 * Completes all preceding memory accesses before later accesses.
 */
void
hal_mb(
	void)
{
	/* Issues the amd64 full memory fence. */
	__asm__ volatile("mfence" ::: "memory");
}

/*
 * Completes preceding reads before later reads.
 */
void
hal_rmb(
	void)
{
	/* Issues the amd64 load fence. */
	__asm__ volatile("lfence" ::: "memory");
}

/*
 * Completes preceding writes before later writes.
 */
void
hal_wmb(
	void)
{
	/* Issues the amd64 store fence. */
	__asm__ volatile("sfence" ::: "memory");
}

/*
 * Applies the HAL full barrier to device I/O ordering.
 */
void
hal_io_mb(
	void)
{
	/* Uses the architectural full memory barrier. */
	hal_mb();
}

/*
 * Applies the HAL read barrier to device I/O ordering.
 */
void
hal_io_rmb(
	void)
{
	/* Uses the architectural read memory barrier. */
	hal_rmb();
}

/*
 * Applies the HAL write barrier to device I/O ordering.
 */
void
hal_io_wmb(
	void)
{
	/* Uses the architectural write memory barrier. */
	hal_wmb();
}

/*
 * Writes one byte to an x86 I/O port.
 */
void
asm_outb(
	uint16_t port,
	uint8_t data)
{
	/* Preserves the exact volatile port-write operation. */
	__asm__ volatile("outb %0,%w1" : : "a"(data), "Nd"(port));
}

/*
 * Writes one word to an x86 I/O port.
 */
void
asm_outw(
	uint16_t port,
	uint16_t data)
{
	/* Preserves the exact volatile port-write operation. */
	__asm__ volatile("outw %0,%w1" : : "a"(data), "Nd"(port));
}

/*
 * Reads one byte from an x86 I/O port.
 */
uint8_t
asm_inb(
	uint16_t port)
{
	uint8_t data;

	/* Samples the requested port through a volatile instruction. */
	__asm__ volatile("inb %w1,%0" : "=a"(data) : "Nd"(port));

	/* Returns the sampled byte. */
	return data;
}

/*
 * Reads one word from an x86 I/O port.
 */
uint16_t
asm_inw(
	uint16_t port)
{
	uint16_t data;

	/* Samples the requested port through a volatile instruction. */
	__asm__ volatile("inw %w1,%0" : "=a"(data) : "Nd"(port));

	/* Returns the sampled word. */
	return data;
}

/*
 * Reads the current CPU's RFLAGS register.
 */
uint64_t
asm_get_rflags(
	void)
{
	uint64_t value;

	/* Moves RFLAGS through the stack into a general-purpose register. */
	__asm__ volatile("pushfq; popq %0" : "=r"(value));

	/* Returns the complete architectural flags value. */
	return value;
}

/*
 * Reads the x87 control word and status word of the current CPU.
 *
 * The control word is returned in the upper 16 bits and the status word in the
 * lower 16 bits.  The no-wait forms are used, so a pending unmasked exception
 * does not raise itself again while it is being read.
 */
uint32_t
asm_get_x87_status_control(
	void)
{
	uint16_t control;
	uint16_t status;

	/* Samples the x87 control word and status word. */
	__asm__ volatile("fnstcw %0" : "=m"(control));
	__asm__ volatile("fnstsw %0" : "=m"(status));

	/* Returns the control word above the status word. */
	return ((uint32_t)control << 16) | (uint32_t)status;
}

/*
 * Reads the MXCSR of the current CPU.
 */
uint32_t
asm_get_mxcsr(
	void)
{
	uint32_t value;

	/* Samples the SIMD control and status register. */
	__asm__ volatile("stmxcsr %0" : "=m"(value));

	/* Returns the sampled register. */
	return value;
}

/*
 * Reads the current CPU's page-fault linear address.
 */
uintptr_t
asm_get_cr2(
	void)
{
	uintptr_t value;

	/* Samples control register CR2. */
	__asm__ volatile("movq %%cr2,%0" : "=r"(value));

	/* Returns the sampled fault address. */
	return value;
}

/*
 * Reads the current CPU's page-table root address.
 */
uintptr_t
asm_get_cr3(
	void)
{
	uintptr_t value;

	/* Samples control register CR3. */
	__asm__ volatile("movq %%cr3,%0" : "=r"(value));

	/* Returns the sampled page-table root. */
	return value;
}

/*
 * Loads the current CPU's page-table root address.
 */
void
asm_load_cr3(
	uintptr_t address)
{
	/* Loads CR3 and prevents compiler memory reordering around it. */
	__asm__ volatile("movq %0,%%cr3" : : "r"(address) : "memory");
}

/*
 * Flushes the current CPU's non-global translation cache entries.
 */
void
asm_flush_tlb(
	void)
{
	uintptr_t value;

	/* Reloads the active CR3 value to invalidate translations. */
	value = asm_get_cr3();
	asm_load_cr3(value);
}

/*
 * Reads the current CPU's paging-control register CR4.
 */
uint64_t
asm_get_cr4(
	void)
{
	uint64_t value;

	/* Samples control register CR4. */
	__asm__ volatile("movq %%cr4,%0" : "=r"(value));

	/* Returns the sampled paging controls. */
	return value;
}

/*
 * Loads the current CPU's paging-control register CR4.
 */
void
asm_load_cr4(
	uint64_t value)
{
	/* Loads CR4 and prevents compiler memory reordering around it. */
	__asm__ volatile("movq %0,%%cr4" : : "r"(value) : "memory");
}

/*
 * Loads the current CPU's interrupt descriptor-table register.
 */
void
asm_lidt(
	const void *descriptor)
{
	/* Loads the caller-supplied packed descriptor from memory. */
	__asm__ volatile("lidt (%0)" : : "r"(descriptor) : "memory");
}

/*
 * Reads a model-specific register on the current CPU.
 */
uint64_t
asm_read_msr(
	uint32_t msr)
{
	uint32_t low;
	uint32_t high;

	/* Reads the requested MSR into its architectural halves. */
	__asm__ volatile("rdmsr" : "=a"(low), "=d"(high) : "c"(msr));

	/* Reassembles and returns the 64-bit register value. */
	return ((uint64_t)high << 32) | low;
}

/*
 * Writes a model-specific register on the current CPU.
 */
void
asm_write_msr(
	uint32_t msr,
	uint64_t value)
{
	/* Splits the value across the architectural WRMSR inputs. */
	__asm__ volatile("wrmsr" : : "c"(msr), "a"((uint32_t)value),
	    "d"((uint32_t)(value >> 32)));
}

/*
 * Programs IA32_PAT so page-attribute index 4 selects write-combining, following
 * the Intel SDM sequence for changing a memory-type MSR on a running CPU (the
 * cache_disable/cache_enable framework the reference cache_cpu_init() uses):
 * interrupts are held off, global pages are disabled, the CPU enters no-fill
 * cache mode (CR0.CD=1, NW=0) with caches and TLBs flushed, MTRRs are disabled
 * across the update while their contents are preserved, IA32_PAT is written,
 * MTRRs are re-enabled, caches and TLBs are flushed again, and CR0/CR4/EFLAGS
 * are restored.  Indices 0-3 and 5-7 keep their reset types (WB/WT/UC-/UC).
 */
static void
amd64_pat_configure(void)
{
	uint64_t flags;
	uint64_t cr0, cr0_save;
	uint64_t cr4, cr4_save;
	uint64_t cr3;
	uint64_t mtrr_def = 0;
	uint32_t eax, ebx, ecx, edx;
	int have_mtrr;

	/* CPUID.01H:EDX.MTRR[bit 12] gates the DEF_TYPE MSR access below. */
	eax = 1U;
	__asm__ volatile("cpuid" : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
	have_mtrr = (edx >> 12) & 1U;

	/* Save and disable interrupts across the memory-type update. */
	__asm__ volatile("pushfq; popq %0" : "=r"(flags));
	__asm__ volatile("cli");

	/* Disable global pages so a CR3 reload flushes every TLB entry. */
	__asm__ volatile("movq %%cr4,%0" : "=r"(cr4));
	cr4_save = cr4;
	cr4 &= ~(uint64_t)(1U << 7);   /* CR4.PGE = 0 */
	__asm__ volatile("movq %0,%%cr4" : : "r"(cr4) : "memory");

	/* Enter no-fill cache mode (CR0.CD=1, NW=0); flush caches and TLBs. */
	__asm__ volatile("movq %%cr0,%0" : "=r"(cr0));
	cr0_save = cr0;
	cr0 = (cr0 | ((uint64_t)1 << 30)) & ~((uint64_t)1 << 29);
	__asm__ volatile("movq %0,%%cr0" : : "r"(cr0) : "memory");
	__asm__ volatile("wbinvd" : : : "memory");
	__asm__ volatile("movq %%cr3,%0; movq %0,%%cr3" : "=&r"(cr3) : : "memory");

	/* Disable MTRRs during the update, preserving their contents. */
	if (have_mtrr) {
		mtrr_def = asm_read_msr(AMD64_MSR_IA32_MTRR_DEF_TYPE);
		asm_write_msr(AMD64_MSR_IA32_MTRR_DEF_TYPE, mtrr_def & ~((uint64_t)1 << 11));
	}

	/* Program IA32_PAT: index 4 = WC (0x01), others at their reset types. */
	asm_write_msr(AMD64_MSR_IA32_PAT, 0x0007040100070406ULL);

	/* Re-enable MTRRs with the original definition. */
	if (have_mtrr)
		asm_write_msr(AMD64_MSR_IA32_MTRR_DEF_TYPE, mtrr_def);

	/* Flush caches and TLBs before leaving no-fill mode. */
	__asm__ volatile("wbinvd" : : : "memory");
	__asm__ volatile("movq %%cr3,%0; movq %0,%%cr3" : "=&r"(cr3) : : "memory");

	/* Exit no-fill cache mode and restore CR4 (re-enables PGE if it was set). */
	__asm__ volatile("movq %0,%%cr0" : : "r"(cr0_save) : "memory");
	__asm__ volatile("movq %0,%%cr4" : : "r"(cr4_save) : "memory");

	/* Restore the saved interrupt state. */
	__asm__ volatile("pushq %0; popfq" : : "r"(flags) : "cc", "memory");

	/* Verify the new PAT took effect; a mismatch is fatal this early. */
	if (asm_read_msr(AMD64_MSR_IA32_PAT) != 0x0007040100070406ULL)
		HAL_FATAL("IA32_PAT write-combining programming failed");
}

/* The boot CPU's CR4 as the firmware left it, and the value it runs with. */
static uint64_t cr4_firmware;
static uint64_t cr4_final;
static int cr4_recorded;

/*
 * Prints the boot CPU's firmware CR4 and the CR4 every CPU runs with.
 */
void
amd64_cpu_report_cr4(
	void)
{
	/* Leaves a record that tells whether firmware bits were dropped. */
	amd64_hal_debugf("hal: CR4 firmware=%llx final=%llx\n",
	    (unsigned long long)cr4_firmware,
	    (unsigned long long)cr4_final);
}

/*
 * Makes a machine check an exception on the current CPU, when the CPU has it.
 *
 * Called on every CPU right after its interrupt table (the machine-check
 * gate and its stack) is loaded, never before.  Adds CR4.MCE to the CR4 that
 * amd64_cpu_init() set, so the final CR4 is the same on every CPU.
 */
void
amd64_cpu_enable_mce(
	void)
{
	uint64_t cr4;

	/* Reads the CR4 the CPU runs with. */
	__asm__ volatile("movq %%cr4,%0" : "=r"(cr4));

	/* Adds the machine-check bit for a CPU whose CPUID reports the exception. */
	cr4 = amd64_cr4_with_mce(cr4, amd64_mce_available());
	__asm__ volatile("movq %0,%%cr4" : : "r"(cr4) : "memory");
}

/*
 * Enables the amd64 floating-point, SSE and extended-state execution
 * environment.
 *
 * Every CPU ends with the same CR4 and XCR0.  The first call is the boot
 * CPU, which decides whether the extended state is used; a later call
 * follows that decision.  Returns 0, or -1 when this secondary CPU cannot
 * run the boot CPU's extended state, in which case CR4.OSXSAVE is left
 * clear and the caller stops the CPU.
 */
int
amd64_cpu_init(
	void)
{
	uint64_t cr0;
	uint64_t cr4;
	uint64_t cr4_before;
	int boot_cpu;
	int selected;
	int use_osxsave;
	int enable_error;
	int error;

	/* Program IA32_PAT (index 4 = WC) using the full cache-safe sequence. */
	amd64_pat_configure();

	/* Enables native floating-point execution and exception reporting. */
	__asm__ volatile("movq %%cr0,%0" : "=r"(cr0));
	cr0 &= ~((uint64_t)(1U << 2) | (uint64_t)(1U << 3));
	cr0 |= 1U << 1;
	__asm__ volatile("movq %0,%%cr0" : : "r"(cr0) : "memory");

	/* The first call is the boot CPU; every other CPU is started after it. */
	boot_cpu = 0;
	if (!cr4_recorded)
		boot_cpu = 1;

	/* Nothing has stopped this CPU yet; a mismatch below turns this to -1. */
	error = 0;

	/* Reads CR4 as this CPU started with it; the boot CPU keeps it to show what the kernel dropped. */
	__asm__ volatile("movq %%cr4,%0" : "=r"(cr4_before));
	if (boot_cpu) {
		cr4_firmware = cr4_before;
		cr4_recorded = 1;
	}

	/* Decides, or checks against the boot CPU's decision, whether OSXSAVE is used. */
	selected = amd64_xstate_cpu_select(boot_cpu);

	/* Names whether the allow-list below includes OSXSAVE. */
	use_osxsave = 0;
	if (selected == 1)
		use_osxsave = 1;

	/*
	 * Replaces CR4 with the kernel's allow-list so that every CPU runs
	 * with the same value, whatever the firmware left on the boot CPU.
	 * OSXSAVE is in the list only when the extended state is used.  MCE is
	 * not: amd64_cpu_enable_mce() adds it once the interrupt table is loaded.
	 */
	cr4 = amd64_cr4_compose(cr4_before, use_osxsave);
	__asm__ volatile("movq %0,%%cr4" : : "r"(cr4) : "memory");

	/* Programs XCR0, which needs OSXSAVE, and checks the processor agrees. */
	if (selected == 1) {
		enable_error = amd64_xstate_cpu_enable(boot_cpu);
		if (enable_error != 0) {
			/* Takes OSXSAVE away again; the boot CPU now runs FXSAVE. */
			cr4 = amd64_cr4_compose(cr4_before, 0);
			__asm__ volatile("movq %0,%%cr4" : : "r"(cr4) : "memory");

			/* A secondary CPU that cannot run the boot layout must stop. */
			if (!boot_cpu)
				error = -1;
		}
	}

	/* A secondary CPU that does not fit the boot CPU's decision cannot go on. */
	if (selected < 0)
		error = -1;

	/* Initializes the x87 state after enabling the execution environment. */
	__asm__ volatile("fninit");

	/* The boot CPU records the CR4 it ends with, and measures the initial state. */
	if (boot_cpu) {
		cr4_final = cr4;
		amd64_xstate_boot_finish();
	}

	/* Refuses a secondary CPU whose extended state cannot match the boot CPU's. */
	if (error != 0)
		return error;

	/* Succeeded: this CPU runs the same CR4 and XCR0 as the boot CPU. */
	return 0;
}

/*
 * Reads one 8-bit device register with the HAL I/O ordering guarantee.
 */
uint8_t
hal_mmio_read8(
	const volatile void *address)
{
	uint8_t contents;

	/* Samples the mapped register exactly once before later device reads. */
	contents = *(const volatile uint8_t *)address;
	hal_io_rmb();

	/* Succeeded: reports the register contents observed by this access. */
	return contents;
}

/*
 * Reads one 16-bit device register with the HAL I/O ordering guarantee.
 */
uint16_t
hal_mmio_read16(
	const volatile void *address)
{
	uint16_t contents;

	/* Samples the mapped register exactly once before later device reads. */
	contents = *(const volatile uint16_t *)address;
	hal_io_rmb();

	/* Succeeded: reports the register contents observed by this access. */
	return contents;
}

/*
 * Reads one 32-bit device register with the HAL I/O ordering guarantee.
 */
uint32_t
hal_mmio_read32(
	const volatile void *address)
{
	uint32_t contents;

	/* Samples the mapped register exactly once before later device reads. */
	contents = *(const volatile uint32_t *)address;
	hal_io_rmb();

	/* Succeeded: reports the register contents observed by this access. */
	return contents;
}

/*
 * Reads one 64-bit device register with the HAL I/O ordering guarantee.
 */
uint64_t
hal_mmio_read64(
	const volatile void *address)
{
	uint64_t contents;

	/* Samples the mapped register exactly once before later device reads. */
	contents = *(const volatile uint64_t *)address;
	hal_io_rmb();

	/* Succeeded: reports the register contents observed by this access. */
	return contents;
}

/*
 * Writes one 8-bit device register with the HAL I/O ordering guarantee.
 */
void
hal_mmio_write8(
	volatile void *address,
	uint8_t contents)
{
	/* Publishes the register update before a later device write can pass it. */
	*(volatile uint8_t *)address = contents;
	hal_io_wmb();

	/* Succeeded: the mapped register has received this write. */
	return;
}

/*
 * Writes one 16-bit device register with the HAL I/O ordering guarantee.
 */
void
hal_mmio_write16(
	volatile void *address,
	uint16_t contents)
{
	/* Publishes the register update before a later device write can pass it. */
	*(volatile uint16_t *)address = contents;
	hal_io_wmb();

	/* Succeeded: the mapped register has received this write. */
	return;
}

/*
 * Writes one 32-bit device register with the HAL I/O ordering guarantee.
 */
void
hal_mmio_write32(
	volatile void *address,
	uint32_t contents)
{
	/* Publishes the register update before a later device write can pass it. */
	*(volatile uint32_t *)address = contents;
	hal_io_wmb();

	/* Succeeded: the mapped register has received this write. */
	return;
}

/*
 * Writes one 64-bit device register with the HAL I/O ordering guarantee.
 */
void
hal_mmio_write64(
	volatile void *address,
	uint64_t contents)
{
	/* Publishes the register update before a later device write can pass it. */
	*(volatile uint64_t *)address = contents;
	hal_io_wmb();

	/* Succeeded: the mapped register has received this write. */
	return;
}
