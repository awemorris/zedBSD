/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#include <hal/hal.h>
#include "asm.h"
#include "watch.h"

/* CTR_EL0: no data cache clean, and no instruction cache invalidation, needed for coherence. */
#define CTR_IDC ((uint64_t)1U << 28)
#define CTR_DIC ((uint64_t)1U << 29)

void
arm64_irq_mask(
	void)
{
	__asm__ volatile("msr daifset, #2" ::: "memory");
}

void
arm64_irq_unmask(
	void)
{
	__asm__ volatile("msr daifclr, #2" ::: "memory");
}

void
arm64_wfe(
	void)
{
	__asm__ volatile("wfe");
}

void
arm64_wfi(
	void)
{
	__asm__ volatile("wfi");
}

uint64_t
arm64_current_el(
	void)
{
	uint64_t value;
	__asm__ volatile("mrs %0, CurrentEL" : "=r"(value));
	return value >> 2;
}

void
arm64_dsb_sy(
	void)
{
	__asm__ volatile("dsb sy" ::: "memory");
}

void
arm64_isb(
	void)
{
	__asm__ volatile("isb" ::: "memory");
}

uint64_t
arm64_irq_save(
	void)
{
	uint64_t state;
	__asm__ volatile("mrs %0, daif\n\tmsr daifset, #2" : "=r"(state) :: "memory");
	return state;
}

void
arm64_irq_restore(
	uint64_t state)
{
	if ((state & (1U << 7)) == 0) arm64_irq_unmask();
}

void
arm64_write_ttbr0(
	uintptr_t physical)
{
	__asm__ volatile("msr ttbr0_el1, %0\n\tisb" :: "r"(physical) : "memory");
}

void
arm64_write_ttbr1(
	uintptr_t physical)
{
	__asm__ volatile("msr ttbr1_el1, %0\n\tisb" :: "r"(physical) : "memory");
}

void
arm64_flush_tlb(
	void)
{
	__asm__ volatile("dsb ishst\n\ttlbi vmalle1is\n\tdsb ish\n\tisb" ::: "memory");
}

/*
 * Drops every CPU's translations of some pages whose last-level entries the
 * calling CPU has written invalid.  The entries are made visible first, and
 * the invalidations are waited for before the instructions after.
 *
 * The cached walks above the last level are kept, so a caller that unlinked
 * a table uses arm64_flush_tlb() instead.  Every address space is named: no
 * ASIDs are used, and user pages are global.
 */
void
arm64_flush_tlb_pages(
	uintptr_t address,
	size_t pages)
{
	uint64_t operand;
	size_t index;

	/* Makes the cleared entries visible to every table walker. */
	__asm__ volatile("dsb ishst" ::: "memory");

	/* The operand holds bits 55:12 of the address in its bits 43:0 (the bits above hold the level hint and the ASID, left 0). */
	operand = ((uint64_t)address >> 12) & 0xfffffffffffULL;
	for (index = 0; index < pages; index++) {
		__asm__ volatile("tlbi vaale1is, %0" :: "r"(operand) : "memory");
		operand++;
	}

	/* Waits for every CPU to drop them. */
	__asm__ volatile("dsb ish\n\tisb" ::: "memory");
}

/*
 * Makes the page-table entries the calling CPU has just written visible to
 * every CPU's table walker, and orders them before the instructions after.
 *
 * For entries that were invalid, so no CPU holds a translation to replace.
 */
void
arm64_publish_tables(
	void)
{
	__asm__ volatile("dsb ishst\n\tisb" ::: "memory");
}

/*
 * Drops every EL1 translation cached by the calling CPU alone.
 *
 * A CPU selecting another address space needs only its own TLB emptied:
 * no ASIDs are used, so the entries of the space it leaves must not
 * survive, but no other CPU holds entries of this CPU's selection.
 */
void
arm64_flush_tlb_local(
	void)
{
	/* Orders earlier table stores, drops this CPU's entries, and waits for it. */
	__asm__ volatile("dsb ishst\n\ttlbi vmalle1\n\tdsb nsh\n\tisb" ::: "memory");
}

void
hal_mb(
	void){
	__asm__ volatile("dmb ish":::"memory");
}

void
hal_rmb(
	void)
{
	__asm__ volatile("dmb ishld":::"memory");
}

void
hal_wmb(
	void)
{
	__asm__ volatile("dmb ishst":::"memory");
}

void
hal_io_mb(
	void)
{
	__asm__ volatile("dmb osh":::"memory");
}

void
hal_io_rmb(
	void)
{
	__asm__ volatile("dmb oshld":::"memory");
}

void
hal_io_wmb(
	void)
{
	__asm__ volatile("dmb oshst":::"memory");
}

uint8_t
hal_mmio_read8(
	const volatile void *p)
{
	uint8_t v = *(const volatile uint8_t*)p;
	hal_io_rmb();
	return v;
}

uint16_t
hal_mmio_read16(
	const volatile void *p)
{
	uint16_t v = *(const volatile uint16_t*)p;
	hal_io_rmb();
	return v;
}

uint32_t
hal_mmio_read32(
	const volatile void*p)
{
	uint32_t v = *(const volatile uint32_t*)p;
	hal_io_rmb();
	return v;
}

uint64_t
hal_mmio_read64(
	const volatile void *p)
{
	uint64_t v = *(const volatile uint64_t*)p;
	hal_io_rmb();
	return v;
}

void
hal_mmio_write8(
	volatile void *p,
	uint8_t v)
{
	*(volatile uint8_t*)p = v;
	hal_io_wmb();
}

void
hal_mmio_write16(
	volatile void *p,
	uint16_t v)
{
	*(volatile uint16_t*)p = v;
	hal_io_wmb();
}

void
hal_mmio_write32(
	volatile void *p,
	uint32_t v)
{
	*(volatile uint32_t*)p = v;
	hal_io_wmb();
}

void
hal_mmio_write64(
	volatile void *p,
	uint64_t v)
{
	*(volatile uint64_t*)p = v;
	hal_io_wmb();
}

void
hal_halt(
	void)
{
	arm64_wfi();
}

static void
port_io_fatal(
	void)
{
	HAL_FATAL("port I/O is unavailable on Raspberry Pi 4");
}

uint8_t
hal_io_inp8(
	uint16_t p)
{
	(void)p;
	port_io_fatal();
	return 0;
}

uint16_t
hal_io_inp16(
	uint16_t p)
{
	(void)p;
	port_io_fatal();
	return 0;
}

uint32_t
hal_io_inp32(
	uint16_t p)
{
	(void)p;
	port_io_fatal();
	return 0;
}

void
hal_io_outp8(
	uint16_t p,
	uint8_t v)
{
	(void)p;
	(void)v;
	port_io_fatal();
}

void
hal_io_outp16(
	uint16_t p,
	uint16_t v)
{
	(void)p;
	(void)v;
	port_io_fatal();
}

void
hal_io_outp32(
	uint16_t p,
	uint32_t v)
{
	(void)p;
	(void)v;
	port_io_fatal();
}

static size_t
cache_line_size(
	void)
{
	uint64_t ctr;
	__asm__ volatile("mrs %0,ctr_el0":"=r"(ctr));
	return(size_t)4U<<(ctr>>16&15U);
}

static uintptr_t
cache_end(
	uintptr_t a,
	size_t n)
{
	return n > UINTPTR_MAX - a ? UINTPTR_MAX : a + n;
}

void
hal_icache_invalidate_range(
	uintptr_t a,
	size_t n)
{
	size_t line = cache_line_size();
	uintptr_t end = cache_end(a, n);
	a &= ~(uintptr_t)(line-1U);
	for(; a < end; a += line)
		__asm__ volatile("ic ivau, %0" :: "r"(a) : "memory");

	__asm__ volatile("dsb ish\n\tisb" ::: "memory");
}

void
hal_dcache_clean_range(
	uintptr_t a,
	size_t n)
{
	size_t line = cache_line_size();
	uintptr_t end = cache_end(a, n);
	a &= ~(uintptr_t)(line - 1U);
	for(; a < end; a += line)
		__asm__ volatile("dc cvac,%0" :: "r"(a) : "memory");

	__asm__ volatile("dsb ish" ::: "memory");
}

void
hal_dcache_invalidate_range(
	uintptr_t a,
	size_t n)
{
	/* CIVAC preserves dirty bytes sharing an edge cache line. */
	size_t line = cache_line_size();
	uintptr_t end = cache_end(a, n);
	a &= ~(uintptr_t)(line - 1U);
	for(; a < end; a += line)
		__asm__ volatile("dc civac, %0" :: "r"(a) :"memory");

	__asm__ volatile("dsb ish" ::: "memory");
}

void
hal_dcache_clean_invalidate_range(
	uintptr_t a,
	size_t n)
{
	hal_dcache_invalidate_range(a, n);
}

/*
 * Makes bytes written through the data side visible to instruction fetch.
 *
 * CTR_EL0 tells what the CPU needs.  With IDC set, the data cache need not
 * be cleaned to the point of unification: ordering the stores is enough.
 * With DIC set, the instruction cache need not be invalidated.  Each loop
 * steps by the smallest line of its own cache.  The boards this port runs
 * on have CPUs of one kind, so the calling CPU's register speaks for all.
 */
void
hal_sync_instruction_stream(
	void *p,
	size_t n)
{
	uintptr_t start = (uintptr_t)p, end = cache_end(start, n), a;
	uint64_t ctr;
	size_t line;

	__asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));

	/* Brings the written bytes to the point of unification. */
	if ((ctr & CTR_IDC) != 0) {
		__asm__ volatile("dsb ishst" ::: "memory");
	} else {
		line = (size_t)4U << (ctr >> 16 & 15U);
		for (a = start & ~(uintptr_t)(line - 1U); a < end; a += line)
			__asm__ volatile("dc cvau,%0" :: "r"(a) : "memory");
		__asm__ volatile("dsb ish" ::: "memory");
	}

	/* Drops what the instruction caches hold of them. */
	if ((ctr & CTR_DIC) == 0) {
		line = (size_t)4U << (ctr & 15U);
		for (a = start & ~(uintptr_t)(line - 1U); a < end; a += line)
			__asm__ volatile("ic ivau,%0" :: "r"(a) : "memory");
		__asm__ volatile("dsb ish" ::: "memory");
	}

	__asm__ volatile("isb" ::: "memory");
}

/*
 * Stops the calling CPU for good after a kernel panic.
 *
 * The panic was already reported; the stall watch is told that this
 * CPU's silence is meant.
 */
void
hal_panic(
	void)
{
	/* Nothing wakes the CPU into the kernel again. */
	arm64_irq_mask();

	/* The other CPUs do not report this one as stalled. */
	arm64_watch_park();

	/* Halts for ever. */
	for (;;)
		arm64_wfi();
}
