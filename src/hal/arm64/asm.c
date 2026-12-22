/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#include <hal/hal.h>
#include "asm.h"
#include "cache-type.h"
#include "watch.h"

/*
 * The cache type the cache maintenance follows, and the cache types of
 * every CPU started so far merged into one.
 *
 * A CPU reads its own CTR_EL0, but a range it cleans or invalidates may sit
 * in another CPU's caches, and code it writes may run on another CPU, so
 * the maintenance must suit every CPU: IDC and DIC only when all have them,
 * a PIPT instruction cache only when all have one, and each loop stepped
 * by the smallest line any of them has.  Until every CPU is up, IDC, DIC
 * and PIPT are not used at all: a CPU that lacks them could still come up
 * and run code whose clean or invalidation was left out.
 * The type the maintenance follows is zero (CTR_EL0 is never zero, its bit
 * 31 is one) until the boot CPU has read its own.
 */
static uint64_t cache_type_used;
static uint64_t cache_type_seen;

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

/* Merges one CPU's cache type into a shared merged type. */
static void
cache_type_fold(
	uint64_t *shared,
	uint64_t ctr)
{
	uint64_t old;
	uint64_t merged;

	/* Retries until no other CPU changed the word in between. */
	old = __atomic_load_n(shared, __ATOMIC_RELAXED);
	do {
		merged = arm64_cache_type_merge(old, ctr);
	} while (!__atomic_compare_exchange_n(shared, &old, merged, false,
					      __ATOMIC_ACQ_REL, __ATOMIC_RELAXED));
}

/* Reads the calling CPU's own cache type. */
static uint64_t
cache_type_local(
	void)
{
	uint64_t ctr;

	__asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
	return ctr;
}

/*
 * Reports the cache type the maintenance follows.
 *
 * Before the boot CPU has read its own, the calling CPU's lines are used
 * and IDC, DIC and PIPT are not.
 */
static uint64_t
cache_type(
	void)
{
	uint64_t ctr;

	ctr = __atomic_load_n(&cache_type_used, __ATOMIC_ACQUIRE);
	if (ctr == 0)
		ctr = arm64_cache_type_unconfirmed(cache_type_local());
	return ctr;
}

/*
 * Takes the boot CPU's cache type, before any other CPU starts.
 */
void
arm64_cache_type_boot(
	void)
{
	uint64_t ctr;

	ctr = cache_type_local();
	__atomic_store_n(&cache_type_seen, ctr, __ATOMIC_RELAXED);
	__atomic_store_n(&cache_type_used, arm64_cache_type_unconfirmed(ctr), __ATOMIC_RELEASE);
}

/*
 * Merges a secondary CPU's cache type, before it joins the kernel.
 *
 * Its lines take effect at once; whether IDC, DIC and PIPT may be used
 * is decided once every CPU is up.  A CPU whose type differs from the boot
 * CPU's is reported, since the maintenance then follows the common part.
 */
void
arm64_cache_type_join(
	uint32_t cpu)
{
	uint64_t ctr;
	uint64_t boot;

	ctr = cache_type_local();
	boot = __atomic_load_n(&cache_type_seen, __ATOMIC_RELAXED);
	cache_type_fold(&cache_type_seen, ctr);
	cache_type_fold(&cache_type_used, arm64_cache_type_unconfirmed(ctr));
	if (ctr != boot)
		hal_printf("hal: CPU %u cache type %x differs from %x seen so far\n",
			   cpu, (uint32_t)ctr, (uint32_t)boot);
}

/*
 * Lets the maintenance use IDC, DIC and PIPT where every CPU has them,
 * once every CPU the kernel was told about is up.
 */
void
arm64_cache_type_final(
	void)
{
	uint64_t ctr;

	ctr = __atomic_load_n(&cache_type_seen, __ATOMIC_RELAXED);
	__atomic_store_n(&cache_type_used, ctr, __ATOMIC_RELEASE);
}

/*
 * Reports whether an earlier synchronization of a frame's instruction
 * stream holds for any later mapping of it, as long as its bytes have not
 * changed.
 *
 * That is so when every CPU's instruction cache is PIPT, since the earlier
 * invalidation by the direct map's address dropped the lines of the frame
 * whatever address code reaches it by, or when no CPU needs its
 * instruction cache invalidated (DIC).  A VIPT instruction cache may keep
 * lines of the frame under another address, and is not trusted.
 */
int
arm64_isync_holds_for_frame(
	void)
{
	/* The type every CPU shares, once all are up. */
	return arm64_cache_type_isync_holds(cache_type());
}

/* Reports the smallest data cache line of every CPU, in bytes. */
static size_t
cache_line_size(
	void)
{
	return (size_t)4U << ((cache_type() & CTR_DMINLINE_MASK) >> CTR_DMINLINE_SHIFT);
}

static uintptr_t
cache_end(
	uintptr_t a,
	size_t n)
{
	return n > UINTPTR_MAX - a ? UINTPTR_MAX : a + n;
}

/*
 * Brings bytes written through the data side over [start, end) to
 * instruction fetch on every CPU, all but an invalidation of whole
 * instruction caches.
 *
 * With IDC set on every CPU, the data cache need not be cleaned to the
 * point of unification: ordering the stores is enough.  With DIC set on
 * every CPU, the instruction cache need not be invalidated.  Each loop
 * steps by the smallest line of its own cache on any CPU.
 *
 * Invalidating by address drops only the lines of that address when an
 * instruction cache is not PIPT: a VIPT cache may keep lines of the same
 * bytes under another address, such as a user mapping of a frame the
 * caller reaches through the direct map.  Unless every CPU's instruction
 * cache is PIPT, the whole of every instruction cache is invalidated: that
 * is left to arm64_sync_instruction_stream_whole(), and 1 is returned, so that the
 * caller of several ranges invalidates once for all of them.
 */
static int
sync_instructions_part(
	uintptr_t start,
	uintptr_t end)
{
	uintptr_t a;
	uint64_t ctr;
	size_t line;

	ctr = cache_type();

	/* Brings the written bytes to the point of unification. */
	if ((ctr & CTR_IDC) != 0) {
		__asm__ volatile("dsb ishst" ::: "memory");
	} else {
		line = (size_t)4U << ((ctr & CTR_DMINLINE_MASK) >> CTR_DMINLINE_SHIFT);
		for (a = start & ~(uintptr_t)(line - 1U); a < end; a += line)
			__asm__ volatile("dc cvau, %0" :: "r"(a) : "memory");
		__asm__ volatile("dsb ish" ::: "memory");
	}

	/* Drops what the instruction caches hold of them, by any address. */
	switch (arm64_cache_type_icache_sync(ctr)) {
	case ARM64_ICACHE_SYNC_NONE:
		break;
	case ARM64_ICACHE_SYNC_BY_ADDRESS:
		line = (size_t)4U << (ctr & CTR_IMINLINE_MASK);
		for (a = start & ~(uintptr_t)(line - 1U); a < end; a += line)
			__asm__ volatile("ic ivau, %0" :: "r"(a) : "memory");
		__asm__ volatile("dsb ish" ::: "memory");
		break;
	case ARM64_ICACHE_SYNC_WHOLE:
	default:
		/* The barrier above orders the clean before that invalidation. */
		return 1;
	}

	__asm__ volatile("isb" ::: "memory");
	return 0;
}

/*
 * Invalidates every instruction cache whole, once for the ranges whose
 * synchronization left it to this.
 */
void
arm64_sync_instruction_stream_whole(
	void)
{
	/*
	 * Procedure referenced: Arm Architecture Reference Manual for
	 * A-profile architecture (DDI 0487), the instruction cache types of
	 * CTR_EL0.L1Ip and the instruction cache maintenance instructions IC
	 * IVAU and IC IALLUIS: an invalidation by virtual address of an
	 * instruction cache that is not PIPT need not drop the lines of the
	 * same physical bytes under other virtual addresses, and IC IALLUIS
	 * invalidates every instruction cache of the Inner Shareable domain
	 * to the point of unification.
	 */
	__asm__ volatile("ic ialluis" ::: "memory");
	__asm__ volatile("dsb ish" ::: "memory");
	__asm__ volatile("isb" ::: "memory");
}

/*
 * Makes bytes written through the data side over [start, end) visible to
 * instruction fetch on every CPU.
 */
static void
sync_instructions(
	uintptr_t start,
	uintptr_t end)
{
	if (sync_instructions_part(start, end))
		arm64_sync_instruction_stream_whole();
}

/*
 * Makes the instructions written over a range of the calling space visible
 * to instruction fetch, cleaning the data side first where a CPU needs it.
 */
void
hal_icache_invalidate_range(
	uintptr_t a,
	size_t n)
{
	sync_instructions(a, cache_end(a, n));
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
 */
void
hal_sync_instruction_stream(
	void *p,
	size_t n)
{
	uintptr_t start;

	start = (uintptr_t)p;
	sync_instructions(start, cache_end(start, n));
}

/*
 * Synchronizes a range as hal_sync_instruction_stream() does, but leaves an
 * invalidation of whole instruction caches to the caller: returns 1 when
 * arm64_sync_instruction_stream_whole() is to follow.
 */
int
arm64_sync_instruction_stream_part(
	void *p,
	size_t n)
{
	uintptr_t start;

	start = (uintptr_t)p;
	return sync_instructions_part(start, cache_end(start, n));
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
