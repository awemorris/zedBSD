/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The code region of the just-in-time compilers and its self-test.
 *
 * A region is one reservation that never moves.  The first put reserves it
 * (the limit rounded up to chunks) and commits chunks from its start as code
 * is put; code is written at the end of what was used and then sealed: made
 * executable and never written again.  A flush gives every committed page
 * back to the reserved state, contents and commit charge and all, and moves
 * the generation on; the reservation, and so every address, stays.  A
 * lasting failure of the system (a refusal of its policy) leaves the region
 * failed for good; a transient one (a shortage) blocks it until a later
 * stamp, at a retry time, lifts the block.
 *
 * The reservation is asked for near the engine's own code, so that the calls
 * of the machine code may go straight to the C functions; a relay of the
 * calls, for a machine whose call does not reach that far, is put into the
 * region by the heap's layer before the code that goes through it.
 *
 * On Windows a region has a table of its units, which the system unwinds a
 * stack by (vm_masm_unwind, wb_os_code_unwind_open): it is made with the
 * reservation, a unit's entry is added once its code is written, the entries
 * go after the pages at a flush, and the table goes before the reservation.
 * Code no entry can be had for is not run.
 *
 * The functions of the region know neither the heap nor the clock: the time
 * comes in their now_ns, 0 when the caller does not know it, and then
 * nothing that needs the time is decided and the marks that need one wait
 * for the next vm_jit_region_stamp.
 *
 * The heap's layer over its region (vm_jit_place and the others) counts what
 * the region did, turns the heap's compilers off after a lasting failure, and
 * does the work that waits for a time at the interpreter's exits and in the
 * idle time (vm_jit_tick): only the outermost exit reads the clock, once in
 * the agent's task, and only it flushes the region or gives it back, since no
 * frame runs machine code then.
 *
 * The self-test (vm_jit_selftest) puts code that returns a constant into a
 * region of its own, seals it, calls it, writes other code at the same
 * addresses after flushes, and checks that a flush gives the commit charge
 * back; two of its modes make the heap's own region fail, for good or for a
 * while, and one runs the macro assembler's code (vm_masm_check).
 */

#include "vm/jit/jit.h"
#include "vm/jit/abi.h"
#include "vm/jit/masm.h"
#include "vm/jit/opt.h"
#include "vm/internal.h"
#include "base/base.h"
#include "base/os-system.h"
#include "base/os-time.h"
#include "base/stats.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The constants the self-test's code returns: they fit riscv64's 12-bit immediate and arm64's movz. */
#define JIT_SELFTEST_K1		42
#define JIT_SELFTEST_K2		85
#define JIT_SELFTEST_K3		99
#define JIT_SELFTEST_K4		77

/* The bytes of the longest self-test code, and the alignment the self-test puts code at. */
#define JIT_SELFTEST_CODE_MAX	8U
#define JIT_SELFTEST_ALIGN	16U

/* The flushes of the self-test's stage of reuse, and the commits and flushes of its commit charge test. */
#define JIT_SELFTEST_REUSES	8
#define JIT_SELFTEST_COMMITS	200000

/* The chunks of the self-test's region. */
#define JIT_SELFTEST_CHUNKS	2U

/* The time the self-test gives its region: any value but 0, which means the time is not known. */
#define JIT_SELFTEST_NOW	1U

/* The alignment of a relay of the calls in the region. */
#define JIT_RELAY_ALIGN		8U

/* The stage the heap's modes give when the heap is not as they need it: its compilers on and its region not reserved. */
#define JIT_SELFTEST_PREMISE	100

/* The modes of the self-test. */
#define JIT_SELFTEST_NORMAL	0U	/* put, seal, call, flush and put again at the same addresses */
#define JIT_SELFTEST_WRITE	1U	/* a write to sealed code, which ends the process */
#define JIT_SELFTEST_LASTING	2U	/* the heap's reservation refused: the heap's compilers go off */
#define JIT_SELFTEST_TRANSIENT	3U	/* the heap's commit short: the region blocked, then lifted */
#define JIT_SELFTEST_COMMIT	4U	/* commits and flushes in a loop: a flush gives the commit charge back */
#define JIT_SELFTEST_MASM	5U	/* the macro assembler's code run and compared with C */

/* The function the self-test's code is. */
typedef int (VM_JIT_ABI *jit_selftest_function)(void);

static size_t jit_round_up(size_t value, size_t unit);
static size_t jit_round_down(size_t value, size_t unit);
static void jit_region_block(struct vm_jit_region *region, uint64_t now_ns);
static int jit_region_decommit(struct vm_jit_region *region);
static int jit_region_unwind_open(struct vm_jit_region *region, void *memory, size_t size);
static void jit_region_unwind_reset(struct vm_jit_region *region);
static int jit_unwind_fits(size_t size, uint32_t unwind);
static int jit_region_relay(struct vm_jit_region *region, const struct vm_jit_calls *calls, size_t size, size_t align);
static int jit_sites_fit(const struct vm_jit_region *region, const struct vm_jit_calls *calls, size_t size);
static void jit_count_reservation(struct vm_heap *heap, const unsigned char *base_before);
static uint64_t jit_region_gap(const struct vm_jit_region *region, uint32_t streak);
static uint64_t jit_clock(struct vm_heap *heap);
static void jit_count_fail(struct vm_heap *heap);
static void jit_code_bytes(size_t before, size_t after);
static void jit_after_call(struct vm_heap *heap, int error, int failed_before);
static int jit_seal_now(struct vm_heap *heap, int whole, uint64_t now_ns);
static void jit_drop_all(struct vm_heap *heap);
static size_t jit_selftest_code(int constant, unsigned char *bytes);
static int jit_selftest_put(struct vm_jit_region *region, int constant, void **place, size_t *size);
PORTABLE_NO_SANITIZE_FUNCTION static int jit_selftest_call(void *place);
static int jit_selftest_normal(int64_t *detail);
static int jit_selftest_reuse(struct vm_jit_region *region, void *first, int64_t *detail);
static int jit_selftest_write(void);
static int jit_selftest_commit(int64_t *detail);
static int jit_selftest_premise(struct vm_heap *heap);
static int jit_selftest_lasting(struct vm_heap *heap);
static int jit_selftest_transient(struct vm_heap *heap);
static int jit_selftest_masm(int64_t *detail);

/*
 * Reserves a region's address space, with no commit charge yet, when it has
 * none: near the engine's code, so that the calls of the machine code may
 * reach the C functions, when the system finds such a place (else anywhere).
 *
 * Returns 0 (also when it is reserved already); EINVAL for a region with no
 * limit, or when the system refuses for another reason (which fails the
 * region for good); the region's failure for good; EAGAIN while it is
 * blocked; ENOMEM for no address space now (the region is then blocked).
 */
int
vm_jit_region_reserve(
	struct vm_jit_region *region,
	uint64_t now_ns)
{
	const void *anchor;
	void *memory;
	size_t total;
	uint64_t reach;
	int error;

	/* A region never given its limit, failed for good or waiting. */
	if (region->limit == 0)
		return EINVAL;
	if (region->failed != 0)
		return region->failed;
	if (region->blocked != 0)
		return EAGAIN;

	/* The page size, read once (and kept by a release), and the chunk of commits made of it. */
	if (region->page == 0) {
		region->page = wb_os_code_page_size();
		region->chunk_size = (size_t)VM_JIT_CHUNK_PAGES * region->page;
	}

	/* Reserved already. */
	if (region->base != NULL)
		return 0;

	/* Near the engine's own code, which is what the machine code calls. */
	total = jit_round_up(region->limit, region->chunk_size);
	anchor = (const void *)(uintptr_t)vm_jit_region_put;
	reach = vm_masm_call_reach();
	memory = NULL;
	if (region->fail_test == VM_JIT_FAIL_RESERVE_DENIED) {
		/* The tests' refusal of the system's policy. */
		error = EACCES;
	} else {
		error = wb_os_code_reserve(total, anchor, reach, &memory);
	}

	/* The system refuses code memory for good. */
	if (error == EACCES || error == ENOTSUP) {
		region->failed = error;
		return error;
	}

	/* No address space now: a later tick may find some. */
	if (error == ENOMEM) {
		jit_region_block(region, now_ns);
		return ENOMEM;
	}

	/* Any other failure is one the system will give again: the region fails for good. */
	if (error != 0) {
		region->failed = EINVAL;
		return EINVAL;
	}

	/* The table of its units; without one no code may run from it, so the reservation goes back. */
	error = jit_region_unwind_open(region, memory, total);
	if (error != 0) {
		wb_os_release(memory, total);
		if (error == ENOMEM) {
			jit_region_block(region, now_ns);
			return ENOMEM;
		}
		region->failed = error;
		return error;
	}

	/* The reservation: nothing committed, written or sealed. */
	region->base = memory;
	region->reserved = total;
	region->reserved_near = wb_os_code_near(memory, total, anchor, reach);

	/* Succeeded: the region has its address space. */
	return 0;
}

/*
 * Puts code into a region and gives where it went.
 *
 * Reserves the region at the first put and commits chunks as the code needs
 * them.  The code goes after what was used, at an alignment of a power of
 * two up to the page size, never over sealed code.  Returns 0; the region's
 * failure for good (EACCES, ENOTSUP); EAGAIN while it is blocked; EINVAL for
 * no code, no place or a wrong alignment; EFBIG for code larger than the
 * whole reservation (it never fits, and the region is not full); ENOSPC when
 * the region is full; ENOMEM when the reservation or a commit fell short
 * (the region is then blocked).  A region with no limit gives EINVAL; a
 * reservation the system refuses for another reason fails the region for
 * good with EINVAL.
 */
int
vm_jit_region_put(
	struct vm_jit_region *region,
	const void *bytes,
	size_t size,
	size_t align,
	uint64_t now_ns,
	void **place)
{
	size_t start;
	size_t pages_size;
	size_t commit_end;
	int error;

	/* Refuses a call that names no place for the code. */
	if (place == NULL)
		return EINVAL;

	/* Nothing is placed until the code is written. */
	*place = NULL;

	/* Refuses a region that was never given its limit (not made by vm_jit_region_init). */
	if (region->limit == 0)
		return EINVAL;

	/* A lasting failure stays. */
	if (region->failed != 0)
		return region->failed;

	/* A transient failure waits for a stamp to lift the block. */
	if (region->blocked != 0)
		return EAGAIN;

	/* The page size, read at the first put (and kept by a release), and the chunk of commits made of it. */
	if (region->page == 0) {
		region->page = wb_os_code_page_size();
		region->chunk_size = (size_t)VM_JIT_CHUNK_PAGES * region->page;
	}

	/* Refuses no code. */
	if (bytes == NULL || size == 0)
		return EINVAL;

	/* Refuses an alignment that is not a power of two up to the page size. */
	if (align == 0 || (align & (align - 1U)) != 0 || align > region->page)
		return EINVAL;

	/* The first put reserves the whole region, unless it was reserved already. */
	error = vm_jit_region_reserve(region, now_ns);
	if (error != 0)
		return error;

	/* Refuses code larger than the whole reservation: it never fits, so the region is not full. */
	if (size > region->reserved)
		return EFBIG;
	pages_size = jit_round_up(size, region->page);
	if (pages_size > region->reserved)
		return EFBIG;

	/* A full region takes nothing until it is flushed. */
	if (region->full != 0)
		return ENOSPC;

	/* The code goes after what was used; the region is full when it does not fit before the end. */
	start = jit_round_up(region->used, align);
	if (start + size > region->reserved) {
		region->full = 1;
		return ENOSPC;
	}

	/* Commits the chunks the code reaches that are not committed yet. */
	if (start + size > region->committed) {
		commit_end = jit_round_up(start + size, region->chunk_size);
		if (region->fail_test == VM_JIT_FAIL_COMMIT_SHORT) {
			/* The tests' shortage of memory. */
			error = ENOMEM;
		} else {
			error = wb_os_commit(region->base, region->committed, commit_end - region->committed);
		}

		/* The system refuses writable memory for good. */
		if (error == EACCES) {
			region->failed = error;
			return error;
		}

		/* Any other failure is a shortage the region waits out. */
		if (error != 0) {
			jit_region_block(region, now_ns);
			return ENOMEM;
		}

		/* The new chunks are writable and zero. */
		region->committed = commit_end;
	}

	/*
	 * Code put while nothing waits for its seal starts the wait now; with
	 * the time not known, the next stamp starts it.
	 */
	if (region->used == region->sealed)
		region->pending_since_ns = now_ns;

	/* Writes the code at its place, which is past every sealed page. */
	memcpy(region->base + start, bytes, size);
	region->used = start + size;
	*place = region->base + start;

	/* Succeeded: the code is written and waits for its seal. */
	return 0;
}

/*
 * Seals the code of a region that waits for it: makes its pages executable
 * and never writable again.
 *
 * A seal that is not whole seals only the pages the code fills, and leaves
 * the code of the last page partly filled waiting; a whole one seals that
 * page too and gives up the rest of it.  The pages go to the system a few
 * at a time, so that each call changes a small range.  Returns 0 (also with
 * nothing to seal); the region's failure for good (EACCES, ENOTSUP), which
 * the refusal of a seal sets; EAGAIN while it is blocked; ENOMEM when a
 * seal fell short (the region is then blocked, with what was sealed before
 * kept sealed).
 */
int
vm_jit_region_seal(
	struct vm_jit_region *region,
	int whole,
	uint64_t now_ns)
{
	size_t end;
	size_t piece;
	size_t piece_max;
	int error;

	/* A region that never had code put has nothing to seal. */
	if (region->page == 0 || region->base == NULL)
		return 0;

	/* Where the seal ends: the last page partly filled is in it only when it is whole. */
	if (whole != 0) {
		end = jit_round_up(region->used, region->page);
	} else {
		end = jit_round_down(region->used, region->page);
	}

	/* Nothing waits for a seal up to there. */
	if (end <= region->sealed)
		return 0;

	/* A lasting failure stays. */
	if (region->failed != 0)
		return region->failed;

	/* A transient failure waits for a stamp to lift the block. */
	if (region->blocked != 0)
		return EAGAIN;

	/* Seals the pages a piece at a time, each piece kept sealed once the system took it. */
	piece_max = (size_t)VM_JIT_SEAL_PAGES_MAX * region->page;
	while (region->sealed < end) {
		piece = end - region->sealed;
		if (piece > piece_max)
			piece = piece_max;

		/* The tests' failures, or the system's seal. */
		if (region->fail_test == VM_JIT_FAIL_SEAL_DENIED) {
			error = EACCES;
		} else if (region->fail_test == VM_JIT_FAIL_SEAL_SHORT) {
			error = ENOMEM;
		} else {
			error = wb_os_code_seal(region->base + region->sealed, piece);
		}

		/* The system refuses executable memory for good. */
		if (error == EACCES || error == ENOTSUP) {
			region->failed = error;
			return error;
		}

		/* Any other failure is a shortage the region waits out. */
		if (error != 0) {
			jit_region_block(region, now_ns);
			return ENOMEM;
		}

		/* The piece is code now and is never written again. */
		region->sealed += piece;
	}

	/* A whole seal gives up the rest of the last page: the next code starts on a new page. */
	if (whole != 0) {
		region->waste += end - region->used;
		region->used = end;

		/* Succeeded: every page of code is sealed. */
		return 0;
	}

	/*
	 * The code of the last page partly filled waits from now; with the time
	 * not known, the next stamp starts its wait.
	 */
	if (region->used > region->sealed)
		region->pending_since_ns = now_ns;

	/* Succeeded: the filled pages are code. */
	return 0;
}

/*
 * Tells whether code of a region is sealed: 1 when every byte of it is in
 * the executable part, 0 when not.  0 does not mean the code may be written:
 * code across a page may have its first part sealed.
 */
int
vm_jit_region_sealed(
	const struct vm_jit_region *region,
	const void *place,
	size_t size)
{
	uintptr_t start;
	uintptr_t base;

	/* A region with no reservation has no code. */
	if (region->base == NULL)
		return 0;

	/* Code before the region is not its own. */
	start = (uintptr_t)place;
	base = (uintptr_t)region->base;
	if (start < base)
		return 0;

	/* Code larger than the sealed part cannot be in it. */
	if (size > region->sealed)
		return 0;

	/* Code that ends past the sealed part waits for its seal, or is not the region's. */
	if (start - base > region->sealed - size)
		return 0;

	/* Every byte of it is executable. */
	return 1;
}

/*
 * Tells whether a region's code that waits for its seal is to be sealed now:
 * 0 not, 1 the filled pages (vm_jit_region_seal not whole), 2 whole.
 *
 * Whole when the caller cannot wait (urgent), when every put is to be sealed
 * at once (seal_bytes 0) or when the oldest code has waited seal_ms (only
 * with the time known); the filled pages when the code that waits reaches
 * seal_bytes, or a page where a page is larger.
 */
int
vm_jit_region_seal_due(
	const struct vm_jit_region *region,
	uint64_t now_ns,
	int urgent,
	uint32_t seal_bytes,
	uint32_t seal_ms)
{
	size_t threshold;
	uint64_t wait_ns;

	/* Nothing waits, or nothing can be sealed now. */
	if (region->used == region->sealed)
		return 0;
	if (region->failed != 0)
		return 0;
	if (region->blocked != 0)
		return 0;

	/* The caller cannot wait, or nothing is to wait at all. */
	if (urgent != 0)
		return 2;
	if (seal_bytes == 0)
		return 2;

	/* The oldest code has waited long enough (decided only with the time known and its wait stamped). */
	wait_ns = (uint64_t)seal_ms * 1000000U;
	if (now_ns != 0 &&
	    seal_ms != 0 &&
	    region->pending_since_ns != 0 &&
	    now_ns >= region->pending_since_ns &&
	    now_ns - region->pending_since_ns >= wait_ns)
		return 2;

	/*
	 * Enough code waits: at least seal_bytes, and at least a page, since a
	 * seal that is not whole seals filled pages only.
	 */
	threshold = seal_bytes;
	if (threshold < region->page)
		threshold = region->page;
	if (region->used - region->sealed >= threshold)
		return 1;

	/* The code waits on. */
	return 0;
}

/*
 * Tells whether a region is to be flushed now: 0 not, 1 because most of its
 * code is dead, 2 because it is full and the last flush of a full region was
 * long enough ago (only with the time known).  A region full too soon waits,
 * longer each time it fills up again soon.
 */
int
vm_jit_region_should_flush(
	const struct vm_jit_region *region,
	uint64_t now_ns)
{
	uint64_t gap;
	size_t code;

	/* Nothing to flush, or no flush while blocked. */
	if (region->base == NULL)
		return 0;
	if (region->blocked != 0)
		return 0;

	/* More than half of the code of a region of at least four chunks is dead (what whole seals gave up is no code). */
	code = region->used - region->waste;
	if (region->used >= 4U * region->chunk_size && region->dead * 2U > code)
		return 1;

	/* A full region waits for its gap from the last flush (none for the first). */
	if (now_ns == 0 || region->full == 0)
		return 0;
	if (region->last_flush_ns == 0)
		return 2;
	gap = jit_region_gap(region, region->full_streak);
	if (now_ns >= region->last_flush_ns && now_ns - region->last_flush_ns >= gap)
		return 2;

	/* Too soon after the last flush. */
	return 0;
}

/*
 * Flushes a region: gives every committed page back to the reserved state
 * and moves the generation on, with the reservation kept where it is.
 *
 * why is what vm_jit_region_should_flush said (1 dead code, 2 full, which
 * makes the next flush of a full region wait longer).  now_ns is not 0.
 * Returns 0; EAGAIN while the region is blocked; or ENOMEM when the pages
 * could not be given back: the region is then as it was (its sealed code
 * still runs), and blocked.  A failure for good stays.
 */
int
vm_jit_region_flush(
	struct vm_jit_region *region,
	int why,
	uint64_t now_ns)
{
	uint64_t gap;
	int error;

	/* A transient failure waits for a stamp to lift the block. */
	if (region->blocked != 0)
		return EAGAIN;

	/* Gives the committed pages back; on a failure nothing changes. */
	if (region->committed != 0) {
		error = jit_region_decommit(region);
		if (error != 0) {
			jit_region_block(region, now_ns);
			return ENOMEM;
		}
	}

	/* No code is there, so no unit is to be found. */
	jit_region_unwind_reset(region);

	/*
	 * A full region flushed again soon waits longer the next time; one
	 * flushed after a long quiet time starts again from the shortest wait.
	 * A flush for dead code says nothing about the region's size, so it
	 * leaves the streak as it is.  The streak stops at its maximum, as the
	 * gap does.
	 */
	if (why == 2) {
		gap = jit_region_gap(region, region->full_streak);
		if (region->last_flush_ns == 0 || now_ns < region->last_flush_ns || now_ns - region->last_flush_ns > 2U * gap)
			region->full_streak = 0;
		if (region->full_streak < VM_JIT_FLUSH_STREAK_MAX)
			region->full_streak++;
	}

	/* The region is empty from its start again, the relay with it. */
	region->relay = NULL;
	region->committed = 0;
	region->sealed = 0;
	region->used = 0;
	region->dead = 0;
	region->waste = 0;
	region->pending_since_ns = 0;
	region->full = 0;
	region->last_flush_ns = now_ns;

	/*
	 * A new generation makes every unit's machine code of the old one
	 * meaningless.  It skips 0, which a unit's state uses for no machine
	 * code.
	 */
	region->generation++;
	if (region->generation == 0)
		region->generation = 1;

	/* Succeeded: the region is empty and its addresses stay. */
	return 0;
}

/*
 * Counts bytes of a region's code dead: the code of a unit that died or was
 * dropped.  The caller takes the same bytes off the unit's state.
 */
void
vm_jit_region_note_dead(
	struct vm_jit_region *region,
	size_t bytes)
{
	/* Dead code makes a flush for it come sooner. */
	region->dead += bytes;
}

/*
 * Makes a unit that was put at place, size bytes with its unwind data at the
 * offset unwind, known to the system's unwinder.  It is called once the
 * unit's code is whole and before it is sealed.
 *
 * Returns 0 (also for VM_JIT_UNWIND_LEAF, and where the system needs no data,
 * for any offset); EINVAL for an offset with no data; ENOMEM (the region is
 * then blocked); or ENOTSUP, a failure for good.  After a failure the unit is
 * not to run, and its bytes are the caller's to count dead.
 */
int
vm_jit_region_unwind(
	struct vm_jit_region *region,
	const void *place,
	size_t size,
	uint32_t unwind)
{
#ifdef VM_MASM_UNWIND
	size_t begin;
	int fits;
	int error;

	/* Code with no frame needs no entry, and a unit whose writer forgot the data gets none. */
	fits = jit_unwind_fits(size, unwind);
	if (!fits)
		return EINVAL;
	if (unwind == VM_JIT_UNWIND_LEAF)
		return 0;

	/* The tests' failures, or the entry: the data is where the code ends. */
	begin = (size_t)((const unsigned char *)place - region->base);
	if (region->fail_test == VM_JIT_FAIL_UNWIND_ADD_SHORT) {
		error = ENOMEM;
	} else if (region->unwind_closed != 0) {
		error = ENOTSUP;
	} else {
		error = wb_os_code_unwind_add(region->unwind, begin, begin + unwind, begin + unwind);
	}

	/* The system takes no entry any more. */
	if (error == ENOTSUP) {
		region->failed = error;
		return error;
	}

	/* A shortage the region waits out. */
	if (error == ENOMEM) {
		jit_region_block(region, 0);
		return error;
	}

	/* An entry the table refuses is wrong each time. */
	if (error != 0)
		return EINVAL;
#else
	(void)region;
	(void)place;
	(void)size;
	(void)unwind;
#endif

	/* Succeeded: a stack is unwound through the unit. */
	return 0;
}

/*
 * Gives a region's reservation back to the system, committed pages first so
 * that their commit charge surely goes.
 *
 * The generation, the failure for good and the block stay, and so do the
 * page and chunk sizes.  Returns 0 (also with no reservation), or ENOMEM
 * when the committed pages could not be given back: with force 0 the region
 * is then as it was, and blocked; with force 1 the reservation is given back
 * all the same (its pages and their charge go with it) and ENOMEM only tells
 * the caller that the first step failed.
 */
int
vm_jit_region_release(
	struct vm_jit_region *region,
	int force,
	uint64_t now_ns)
{
	int decommit_error;
	int error;

	/* No reservation, nothing to give back. */
	if (region->base == NULL)
		return 0;

	/* The committed pages go first; a failure keeps the region unless forced. */
	decommit_error = 0;
	if (region->committed != 0) {
		error = jit_region_decommit(region);
		if (error != 0 && force == 0) {
			jit_region_block(region, now_ns);
			return ENOMEM;
		}
		if (error != 0)
			decommit_error = ENOMEM;
	}

	/* The whole reservation goes, its table first. */
	wb_os_code_unwind_close(region->unwind);
	region->unwind = NULL;
	region->unwind_closed = 0;
	wb_os_release(region->base, region->reserved);
	region->relay = NULL;
	region->base = NULL;
	region->reserved = 0;
	region->committed = 0;
	region->sealed = 0;
	region->used = 0;
	region->dead = 0;
	region->waste = 0;
	region->pending_since_ns = 0;
	region->full = 0;

	/* Tells a forced release that the committed pages could not be given back first. */
	if (decommit_error != 0)
		return decommit_error;

	/* Succeeded: the region has no reservation. */
	return 0;
}

/*
 * Gives back a region's reservation that no code used: nothing committed or
 * written, so nothing is lost and no generation moves.  A region with code, or
 * with no reservation, is left as it is.
 */
void
vm_jit_region_release_unused(
	struct vm_jit_region *region)
{
	/* No reservation, or one that code went into. */
	if (region->base == NULL || region->committed != 0U || region->used != 0U)
		return;

	/* With nothing committed, the release cannot fail. */
	(void)vm_jit_region_release(region, 1, 0);
}

/*
 * Gives a region the time a tick learned: starts the wait of code put while
 * the time was not known, and sets or reaches the retry time of a block.
 * 0 (the system has no clock) does nothing.
 */
void
vm_jit_region_stamp(
	struct vm_jit_region *region,
	uint64_t now_ns)
{
	/* The time is not known: nothing to stamp. */
	if (now_ns == 0)
		return;

	/* Code that waits for its seal with its wait not started starts it now. */
	if (region->used > region->sealed && region->pending_since_ns == 0)
		region->pending_since_ns = now_ns;

	/* A region not blocked has no retry time. */
	if (region->blocked == 0)
		return;

	/* A block with its retry time not known yet waits the gap from now. */
	if (region->retry_ns == 0) {
		region->retry_ns = now_ns + region->flush_gap_ns;
		return;
	}

	/* The retry time came: puts, seals and flushes may try again. */
	if (now_ns >= region->retry_ns) {
		region->blocked = 0;
		region->retry_ns = 0;
	}
}

/*
 * Tells whether the heap may compile code for its region now: 0 while its
 * compilers are off, or its region failed for good, is full or is blocked
 * (the compiled code could not be placed), else 1.  It reads no clock and
 * calls no system function.
 */
int
vm_jit_may_place(
	struct vm_heap *heap)
{
	const struct vm_jit_region *region;

	/* The compilers are off. */
	if (heap->jit.mode == VM_JIT_MODE_OFF)
		return 0;

	/* The region takes no code now. */
	region = &heap->jit.region;
	if (region->failed != 0 || region->full != 0 || region->blocked != 0)
		return 0;

	/* Code may be compiled and placed. */
	return 1;
}

/*
 * Reserves the heap's region, when it has none, so that the code compiled for
 * it may know where it will be: vm_jit_region_reserve, with the time not
 * known.  Returns 0; ENOTSUP while the heap's compilers are off; else what
 * the reservation returns (a lasting failure turns them off).
 */
int
vm_jit_prepare(
	struct vm_heap *heap)
{
	struct vm_jit_region *region;
	const unsigned char *base;
	int failed;
	int error;

	/* The compilers are off: no code is to be placed. */
	if (heap->jit.mode == VM_JIT_MODE_OFF)
		return ENOTSUP;

	/* The reservation, with what a failure of it means for the heap. */
	region = &heap->jit.region;
	base = region->base;
	failed = region->failed;
	error = vm_jit_region_reserve(region, 0);
	jit_count_reservation(heap, base);
	jit_after_call(heap, error, failed);
	return error;
}

/*
 * Puts machine code into the heap's region (vm_jit_region_put, with the
 * time not known) and gives where it went.  calls, when given, are the code's
 * calls of C functions, which are linked to its place (with the relay they go
 * through put before it, when the last one is too far).  A site that does not
 * fit the code or the relay, and a call that does not reach, give EINVAL (the
 * bytes put counted dead) and leave the compilers on.
 *
 * unwind is what vm_masm_unwind gave for the unit, or VM_JIT_UNWIND_LEAF.
 * Where the system needs unwind data, 0 says that the unit's writer forgot
 * them: it and any other offset with no data in the code give EINVAL with
 * nothing put.  Elsewhere the value is not looked at.
 *
 * Returns 0; ENOTSUP while the heap's compilers are off; what the region's
 * put returns otherwise: EFBIG (the code never fits), ENOSPC (full), EAGAIN
 * (blocked) and ENOMEM (a shortage just now) say to try later, and a lasting
 * failure of the region's (EACCES, ENOTSUP, EINVAL) turns the heap's
 * compilers off.  A failure the system gave just now is counted; a relay's
 * ENOMEM of the program's own memory is not one.
 */
int
vm_jit_place(
	struct vm_heap *heap,
	const void *bytes,
	size_t size,
	size_t align,
	const struct vm_jit_calls *calls,
	uint32_t unwind,
	void **place)
{
	struct vm_jit_region *region;
	const unsigned char *base;
	const unsigned char *relay;
	size_t committed;
	int failed;
	int fits;
	int error;

	/* Nothing is placed yet. */
	if (place != NULL)
		*place = NULL;

	/* The compilers are off: no code goes to the region. */
	if (heap->jit.mode == VM_JIT_MODE_OFF)
		return ENOTSUP;

	/* A unit the system could not unwind is not placed. */
	fits = jit_unwind_fits(size, unwind);
	if (!fits)
		return EINVAL;

	/* The relay, when the code's calls want one, then the put, with what the region was before them. */
	region = &heap->jit.region;
	base = region->base;
	relay = region->relay;
	committed = region->committed;
	failed = region->failed;
	error = 0;
	if (calls != NULL && calls->site_count != 0U) {
		error = jit_region_relay(region, calls, size, align);
		if (error == 0) {
			fits = jit_sites_fit(region, calls, size);
			if (!fits)
				error = EINVAL;
		}
	}
	if (error == 0)
		error = vm_jit_region_put(region, bytes, size, align, 0, place);

	/* The calls, linked to the place while it is still writable: the only step that gives the code its address. */
	if (error == 0 && calls != NULL && calls->site_count != 0U) {
		error = vm_masm_link(calls->sites, calls->site_count, *place, (uint64_t)(uintptr_t)*place,
		    (uint64_t)(uintptr_t)region->relay, region->relay_far);
		if (error != 0) {
			/* A call that does not reach: the bytes are no code's. */
			vm_jit_region_note_dead(region, size);
			*place = NULL;
			error = EINVAL;
		}
	}

	/* The unit's entry in the system's table, before the code may be sealed and run. */
	if (error == 0) {
		error = vm_jit_region_unwind(region, *place, size, unwind);
		if (error != 0) {
			/* Without it the code is not to run. */
			vm_jit_region_note_dead(region, size);
			*place = NULL;
		}
	}

	/* A reservation made now, and a relay put now, by their form. */
	jit_count_reservation(heap, base);
	if (region->relay != NULL && region->relay != relay) {
		if (region->relay_far != 0)
			heap->jit.counts.relay_far++;
		else
			heap->jit.counts.relay_near++;
		heap->jit.counts.dirty = 1;
	}

	/* The chunks it committed, and what a failure means for the heap. */
	jit_code_bytes(committed, region->committed);
	jit_after_call(heap, error, failed);
	return error;
}

/*
 * Seals the code of the heap's region that waits for it, if it is due (with
 * the time not known: by its bytes, or whole when urgent).
 *
 * Returns 0 (also with nothing due), or the region's seal's failure: a
 * lasting one turns the heap's compilers off, a shortage blocks the region,
 * and the code that waits stays unsealed either way.
 */
int
vm_jit_seal(
	struct vm_heap *heap,
	int urgent)
{
	const struct vm_jit_config *config;
	int due;
	int error;

	/* Whether a seal is due, and how much of the code. */
	config = &heap->jit.config;
	due = vm_jit_region_seal_due(&heap->jit.region, 0, urgent, config->seal_bytes, config->seal_ms);
	if (due == 0)
		return 0;

	/* The seal. */
	error = jit_seal_now(heap, due == 2, 0);
	return error;
}

/*
 * Counts one time a unit's machine code was found put but not sealed (the
 * dispatcher ran the interpreter for baseline code, or a hot at a call found
 * its version waiting); at config.seal_misses such times the region is
 * sealed whole.
 */
void
vm_jit_note_unsealed(
	struct vm_heap *heap)
{
	/* Not yet as many misses as a seal waits for. */
	heap->jit.unsealed_misses++;
	if (heap->jit.unsealed_misses < heap->jit.config.seal_misses)
		return;

	/* An urgent seal of the whole region (it starts the count again when it seals). */
	heap->jit.unsealed_misses = 0;
	(void)vm_jit_seal(heap, 1);
}

/*
 * Turns the heap's compilers off for good after a lasting failure of its
 * region: no unit is compiled again, and the new generation keeps every
 * unit out of the machine code it has.  The region goes back to the system
 * at the next outermost exit.
 */
void
vm_jit_disable(
	struct vm_heap *heap)
{
	struct vm_jit_region *region;

	/* The interpreter only, from now on. */
	heap->jit.mode = VM_JIT_MODE_OFF;

	/* Every unit's machine code is of an old generation now (0 is skipped: it means none). */
	region = &heap->jit.region;
	region->generation++;
	if (region->generation == 0)
		region->generation = 1;
}

/*
 * Does the work of the heap's region that waits for an exit of the
 * interpreter, or for the idle time.
 *
 * A nested exit only seals what its bytes make due, with no clock.  The
 * outermost exit reads the clock (once in the agent's task) when code waits
 * for its seal, the region is full or blocked, and stamps the region with
 * it; then it gives the region back when the compilers are off, and else
 * seals what is due and flushes the region when most of it is dead or it is
 * full.  A flush that fails leaves the region and the units as they were.
 */
void
vm_jit_tick(
	struct vm_heap *heap)
{
	struct vm_jit_region *region;
	const struct vm_jit_config *config;
	uint64_t now;
	size_t before;
	int due;
	int why;
	int error;

	/* A nested exit: a frame of an outer one may still run, and the clock is not read. */
	if (heap->script_depth > 0) {
		(void)vm_jit_seal(heap, 0);
		return;
	}

	/* The time, when the region has something that waits for one; 0 means it is not known. */
	region = &heap->jit.region;
	now = 0;
	if (region->used > region->sealed || region->full != 0 || region->blocked != 0) {
		now = jit_clock(heap);
		vm_jit_region_stamp(region, now);
	}

	/* The compilers are off: the region goes back to the system, with no seal and no flush. */
	if (heap->jit.mode == VM_JIT_MODE_OFF) {
		/* A reservation not blocked goes now: no frame runs machine code at the outermost exit. */
		if (region->base != NULL && region->blocked == 0) {
			jit_drop_all(heap);
			before = region->committed;
			error = vm_jit_region_release(region, 0, now);
			if (error == 0) {
				jit_code_bytes(before, 0);
			} else {
				/* The region is blocked; a later tick tries again. */
				jit_count_fail(heap);
			}
		}
		return;
	}

	/* The seal that is due. */
	config = &heap->jit.config;
	due = vm_jit_region_seal_due(region, now, 0, config->seal_bytes, config->seal_ms);
	if (due != 0)
		(void)jit_seal_now(heap, due == 2, now);

	/* Whether the region is to be flushed: for dead code even with the time not known. */
	why = vm_jit_region_should_flush(region, now);
	if (why == 0)
		return;

	/* A flush keeps its time, so a flush for dead code reads the clock now if it was not read. */
	if (now == 0)
		now = jit_clock(heap);

	/* A system with no clock does not flush. */
	if (now == 0)
		return;

	/* The flush; the units' machine code goes once the generation moved on. */
	before = region->committed;
	error = vm_jit_region_flush(region, why, now);
	if (error != 0) {
		/* The region is as it was, and blocked. */
		jit_count_fail(heap);
		return;
	}
	jit_drop_all(heap);
	heap->jit.counts.flushes++;
	heap->jit.counts.dirty = 1;
	jit_code_bytes(before, 0);
}

/*
 * Does the work of the heap's region in the idle time (from
 * vm_heap_idle_sweep, on the thread that owns the heap): a tick, and its
 * counts to the process's at once.
 */
void
vm_jit_idle(
	struct vm_heap *heap)
{
	/* The tick, when the region has anything for it. */
	if (vm_jit_tick_due(&heap->jit))
		vm_jit_tick(heap);

	/* What it counted. */
	vm_jit_flush_stats(heap);
}

/*
 * Tests the code memory of this system and gives 0 when it passed, the
 * stage (or the round) that failed, or -1 when the mode is not known or the
 * system cannot run machine code.
 *
 * Modes 0, 1 and 4 use a region of the test's own.  Mode 0 puts, seals and
 * calls code, and puts other code at the same addresses after flushes
 * (detail: the flushes that kept the addresses); mode 1 writes to sealed
 * code, which ends the process with a fault (it returns 1 if the write went
 * through); mode 4 commits and flushes the region again and again, many
 * times what the system could commit if a flush kept the commit charge
 * (detail: the rounds).  Each gives its region back before it returns.
 *
 * Modes 2 and 3 use the heap's region, which must hold no code yet, with
 * the heap's compilers on (else they give 100): mode 2 has the reservation
 * refused, which turns the heap's compilers off; mode 3 has a commit fall
 * short, which blocks the region until two stamps lift the block, and then
 * places code.
 *
 * Mode 5 runs the macro assembler's code in a region of its own and compares
 * what it does with C (detail: the calls made, or which case failed; see
 * vm_masm_check).  It gives -1 in a build with no macro assembler.
 */
int
vm_jit_selftest(
	struct vm_heap *heap,
	unsigned mode,
	int64_t *detail)
{
	int64_t ignored;
	int supported;
	int failed;

	/* Nothing found yet. */
	if (detail == NULL)
		detail = &ignored;
	*detail = 0;

	/* A build that cannot run machine code has nothing to test. */
	supported = vm_jit_supported();
	if (supported == 0)
		return -1;

	/* The mode's test. */
	switch (mode) {
	case JIT_SELFTEST_NORMAL:
		failed = jit_selftest_normal(detail);
		break;
	case JIT_SELFTEST_WRITE:
		failed = jit_selftest_write();
		break;
	case JIT_SELFTEST_LASTING:
		failed = jit_selftest_lasting(heap);
		break;
	case JIT_SELFTEST_TRANSIENT:
		failed = jit_selftest_transient(heap);
		break;
	case JIT_SELFTEST_COMMIT:
		failed = jit_selftest_commit(detail);
		break;
	case JIT_SELFTEST_MASM:
		failed = jit_selftest_masm(detail);
		break;
	default:
		/* A mode this build does not know. */
		return -1;
	}

	/* Reports the stage that failed. */
	if (failed != 0)
		return failed;

	/* Succeeded: every stage passed. */
	return 0;
}

/* Rounds a size up to a multiple of a power of two. */
static size_t
jit_round_up(
	size_t value,
	size_t unit)
{
	/* The next multiple at or above the value. */
	return (value + unit - 1U) & ~(unit - 1U);
}

/* Rounds a size down to a multiple of a power of two. */
static size_t
jit_round_down(
	size_t value,
	size_t unit)
{
	/* The multiple at or below the value. */
	return value & ~(unit - 1U);
}

/*
 * Blocks a region after a transient failure: no put, seal or flush until a
 * stamp at the retry time lifts it.  With the time not known, the next stamp
 * sets the retry time.
 */
static void
jit_region_block(
	struct vm_jit_region *region,
	uint64_t now_ns)
{
	/* The region waits; only vm_jit_region_stamp lifts the block. */
	region->blocked = 1;
	region->retry_ns = 0;
	if (now_ns != 0)
		region->retry_ns = now_ns + region->flush_gap_ns;
}

/*
 * Puts a relay for the calls before code of size bytes at align, when the
 * machine's calls go through one and there is none near enough: 0, or what
 * the put or the relay says.
 */
static int
jit_region_relay(
	struct vm_jit_region *region,
	const struct vm_jit_calls *calls,
	size_t size,
	size_t align)
{
	void *place;
	unsigned char *bytes;
	uint64_t at;
	size_t relay_size;
	size_t end;
	int use_far;
	int error;

	/* No relay on a machine whose calls reach. */
	relay_size = vm_masm_relay_size(calls->address_count, 0);
	if (relay_size == 0U)
		return 0;

	/* The newest one is near enough to the end the code would have. */
	if (region->relay != NULL) {
		end = jit_round_up(region->used, align) + size;
		if ((size_t)(region->base + end - region->relay) <= (size_t)vm_masm_relay_reach())
			return 0;
	}

	/* The addresses, so that where the put will put the relay is known before it is written. */
	error = vm_jit_region_reserve(region, 0);
	if (error != 0)
		return error;
	at = (uint64_t)(uintptr_t)region->base + jit_round_up(region->used, JIT_RELAY_ALIGN);

	/* Its form, by whether every function is near from anywhere in the region's rest; the tests may ask for the far one. */
	use_far = vm_masm_relay_far(calls->addresses, calls->address_count, (uint64_t)(uintptr_t)region->base + region->used,
	    (uint64_t)(uintptr_t)region->base + region->reserved);
	if (calls->far_call != 0)
		use_far = 1;
	relay_size = vm_masm_relay_size(calls->address_count, use_far);

	/* Its entries, written apart from the region, so that a failure takes none of it. */
	bytes = calloc(1U, relay_size);
	if (bytes == NULL)
		return ENOMEM;
	error = vm_masm_relay(bytes, at, calls->addresses, calls->address_count, use_far);
	if (error != 0) {
		/* A shortage of the buffer passes; anything else is a fault of the call. */
		free(bytes);
		if (error == ENOMEM)
			return ENOMEM;
		return EINVAL;
	}

	/* Then into the region, where it was written for. */
	error = vm_jit_region_put(region, bytes, relay_size, JIT_RELAY_ALIGN, 0, &place);
	free(bytes);
	if (error != 0)
		return error;
	if ((uint64_t)(uintptr_t)place != at) {
		vm_jit_region_note_dead(region, relay_size);
		return EINVAL;
	}

	/* The calls go through it from now on. */
	region->relay = place;
	region->relay_far = use_far;
	region->relay_count = calls->address_count;

	/* Succeeded: the relay is in the region. */
	return 0;
}

/*
 * Tells whether the sites of code of size bytes can be linked: every one
 * within the bytes, and, where the calls go through a relay, to an entry of
 * the relay that goes to the site's function.
 */
static int
jit_sites_fit(
	const struct vm_jit_region *region,
	const struct vm_jit_calls *calls,
	size_t size)
{
	const struct vm_masm_site *site;
	size_t relay_size;
	uint32_t i;

	/* Whether the calls of this machine go through a relay. */
	relay_size = vm_masm_relay_size(calls->address_count, 0);

	/* Checks every site: its bytes, and the relay's entry it goes to. */
	for (i = 0; i < calls->site_count; i++) {
		site = &calls->sites[i];
		if (site->at > size || size - site->at < VM_MASM_SITE_BYTES)
			return 0;
		if (relay_size == 0U)
			continue;
		if (region->relay == NULL || site->callee >= region->relay_count || site->callee >= calls->address_count)
			return 0;
		if (calls->addresses[site->callee] != site->address)
			return 0;
	}

	/* Succeeded: every site can be linked. */
	return 1;
}

/* Counts a reservation of the heap's region made since base_before was read, by whether it lies near. */
static void
jit_count_reservation(
	struct vm_heap *heap,
	const unsigned char *base_before)
{
	const struct vm_jit_region *region;

	/* Reserved already then, or not reserved now. */
	region = &heap->jit.region;
	if (base_before != NULL || region->base == NULL)
		return;

	/* The process learns of it at the next exit. */
	if (region->reserved_near != 0)
		heap->jit.counts.region_near++;
	else
		heap->jit.counts.region_far++;
	heap->jit.counts.dirty = 1;
}

/* Gives a region's committed pages back to the reserved state: 0, or the failure (the tests' included). */
static int
jit_region_decommit(
	struct vm_jit_region *region)
{
	int error;

	/* The tests' shortage of memory. */
	if (region->fail_test == VM_JIT_FAIL_DECOMMIT_SHORT)
		return ENOMEM;

	/* The system drops the pages, their contents and their charge. */
	error = wb_os_code_decommit(region->base, region->committed);
	if (error != 0)
		return error;

	/* Succeeded: the pages are reserved again. */
	return 0;
}

/*
 * Makes the table of a reservation's units, where the system needs one: 0,
 * ENOMEM, or the error for good (the tests' included).
 */
static int
jit_region_unwind_open(
	struct vm_jit_region *region,
	void *memory,
	size_t size)
{
#ifdef VM_MASM_UNWIND
	int error;

	/* The tests' system that takes none. */
	if (region->fail_test == VM_JIT_FAIL_UNWIND_OPEN)
		return ENOTSUP;

	/* The table. */
	error = wb_os_code_unwind_open(memory, size, &region->unwind);
	if (error != 0)
		return error;
#else
	(void)region;
	(void)memory;
	(void)size;
#endif

	/* Succeeded: the reservation has what the system needs. */
	return 0;
}

/*
 * Has the table of a region's units forget them.  A table that cannot be made
 * anew takes no entry after it, which is found at the next unit.
 */
static void
jit_region_unwind_reset(
	struct vm_jit_region *region)
{
#ifdef VM_MASM_UNWIND
	/* No reservation has no table. */
	if (region->base == NULL)
		return;

	/* The entries, and the tests' failure of the table's making. */
	wb_os_code_unwind_reset(region->unwind);
	if (region->fail_test == VM_JIT_FAIL_UNWIND_RESET)
		region->unwind_closed = 1;
#else
	(void)region;
#endif
}

/*
 * Tells whether unwind may be the offset of the unwind data of code of size
 * bytes, or says that it has none: 1 also for any value where the system needs
 * no data.
 */
static int
jit_unwind_fits(
	size_t size,
	uint32_t unwind)
{
#ifdef VM_MASM_UNWIND
	/* Code with no frame. */
	if (unwind == VM_JIT_UNWIND_LEAF)
		return 1;

	/* A unit's data is after its entry, aligned, and whole in the code. */
	if (unwind == 0U || unwind % 4U != 0U)
		return 0;
	if (size < VM_MASM_UNWIND_BYTES || unwind > size - VM_MASM_UNWIND_BYTES)
		return 0;
#else
	(void)size;
	(void)unwind;
#endif

	/* Succeeded: the value fits the code. */
	return 1;
}

/* Gives the wait a full region asks for after a streak of flushes: the gap doubled for each, up to a maximum. */
static uint64_t
jit_region_gap(
	const struct vm_jit_region *region,
	uint32_t streak)
{
	/* The doublings stop at the maximum. */
	if (streak > VM_JIT_FLUSH_STREAK_MAX)
		streak = VM_JIT_FLUSH_STREAK_MAX;

	/* The gap times two to the streak. */
	return region->flush_gap_ns << streak;
}

/*
 * Gives the time for the heap's outermost exits: read once in the agent's
 * task and kept for the rest of it, read every time out of any task.  0 when
 * the system has no clock (the time is then not known).
 */
static uint64_t
jit_clock(
	struct vm_heap *heap)
{
	uint32_t task;
	uint64_t now;

	/* The time read earlier in this task. */
	task = vm_agent_task_current(heap->agent);
	if (task != 0 && task == heap->jit.clock_task)
		return heap->jit.clock_ns;

	/* The clock, kept for the task. */
	now = wb_os_monotonic_ns();
	heap->jit.clock_ns = now;
	heap->jit.clock_task = task;
	return now;
}

/* Counts a failure of the system in the heap's region. */
static void
jit_count_fail(
	struct vm_heap *heap)
{
	/* The process learns of it at the next exit. */
	heap->jit.counts.fails++;
	heap->jit.counts.dirty = 1;
}

/* Adds the change of a region's committed bytes to the process's counter of them. */
static void
jit_code_bytes(
	size_t before,
	size_t after)
{
	/* The bytes committed, or given back. */
	if (after > before)
		wb_stats_add(WB_STAT_JS_JIT_CODE_BYTES, (int64_t)(after - before));
	else if (after < before)
		wb_stats_add(WB_STAT_JS_JIT_CODE_BYTES, -(int64_t)(before - after));
}

/*
 * Does what a call of the region means for the heap: a failure the system
 * gave just now is counted (a shortage, or a lasting failure), and a lasting
 * one turns the heap's compilers off.
 */
static void
jit_after_call(
	struct vm_heap *heap,
	int error,
	int failed_before)
{
	/* The region failed for good just now. */
	if (heap->jit.region.failed != 0 && failed_before == 0) {
		jit_count_fail(heap);
		vm_jit_disable(heap);
		return;
	}

	/* A shortage just now blocked the region; a shortage of the program's own memory did not, and is not counted. */
	if (error == ENOMEM && heap->jit.region.blocked != 0)
		jit_count_fail(heap);
}

/*
 * Seals the heap's region (whole or the filled pages) and counts it: a seal
 * that moved the sealed part on, the bytes a whole seal gave up, and a
 * failure.  Returns the region's seal's result.
 */
static int
jit_seal_now(
	struct vm_heap *heap,
	int whole,
	uint64_t now_ns)
{
	struct vm_jit_region *region;
	size_t sealed;
	size_t used;
	int failed;
	int error;

	/* The seal, with what the region was before it. */
	region = &heap->jit.region;
	sealed = region->sealed;
	used = region->used;
	failed = region->failed;
	error = vm_jit_region_seal(region, whole, now_ns);

	/* A seal that went on starts the dispatcher's misses again. */
	if (region->sealed > sealed) {
		heap->jit.counts.seals++;
		heap->jit.counts.dirty = 1;
		heap->jit.unsealed_misses = 0;
	}

	/* The rest of a page a whole seal gave up. */
	if (region->used > used) {
		heap->jit.counts.seal_waste += region->used - used;
		heap->jit.counts.dirty = 1;
	}

	/* What a failure means for the heap. */
	jit_after_call(heap, error, failed);
	return error;
}

/*
 * Forgets every unit's machine code of the heap: after a flush moved the
 * generation on, or before the region goes back.  Each unit that had some is
 * of no tier now and marked dropped (its budget is to be put back).  It
 * reads no cell.
 */
static void
jit_drop_all(
	struct vm_heap *heap)
{
	struct vm_jit_opt_rules rules;
	struct vm_jit_code *state;

	/* What a row counts again once its version is gone. */
	vm_jit_opt_rules_make(&rules, &heap->jit);

	/* Every unit's state on the heap's list. */
	for (state = heap->jit.codes; state != NULL; state = state->next) {
		/* A unit with no machine code of a generation has nothing to drop. */
		if (state->generation == 0U)
			continue;

		/* Its machine code is gone. */
		state->tier = VM_JIT_TIER_NONE;
		state->generation = 0;
		state->code_bytes = 0;
		state->flags |= VM_JIT_DROPPED;
		state->flags &= ~VM_JIT_OPT_ARMED;

		/* What ran it goes too: no frame runs machine code at the outermost exit. */
		if (state->versions != NULL)
			vm_jit_opt_dropped(&rules, state->versions);
		vm_jit_baseline_free(state->baseline);
		state->baseline = NULL;
	}
}

/*
 * Writes the machine code of a function that takes nothing and returns a
 * constant (of 0 to 2047) into bytes, and gives its size (0 on a machine
 * the compilers do not know).
 */
static size_t
jit_selftest_code(
	int constant,
	unsigned char *bytes)
{
#if defined(__x86_64__) || defined(_M_X64)
	/*
	 * mov eax, constant; ret.
	 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
	 * Manual (325462-093US), Volume 2 (MOV, the opcode B8+rd with an imm32;
	 * RET, the near return C3).
	 */
	bytes[0] = 0xb8U;
	bytes[1] = (unsigned char)(constant & 0xff);
	bytes[2] = (unsigned char)((constant >> 8) & 0xff);
	bytes[3] = 0x00U;
	bytes[4] = 0x00U;
	bytes[5] = 0xc3U;
	return 6U;
#elif defined(__aarch64__) || defined(__riscv)
	uint32_t words[2];
	unsigned index;

#if defined(__aarch64__)
	/*
	 * movz w0, constant; ret.
	 * Values referenced: Arm Architecture Reference Manual for A-profile
	 * architecture (DDI 0487; MOVZ, 32-bit, the base 0x52800000 with imm16 at
	 * bit 5; RET, 0xd65f03c0 with Rn x30).
	 */
	words[0] = 0x52800000U | ((uint32_t)constant << 5);
	words[1] = 0xd65f03c0U;
#else
	/*
	 * addi a0, zero, constant; jalr zero, 0(ra).
	 * Values referenced: The RISC-V Instruction Set Manual, Volume I:
	 * Unprivileged ISA (20240411; the I-type of ADDI, opcode 0x13 with funct3
	 * 0, and of JALR, opcode 0x67; rd at bit 7, rs1 at bit 15, imm[11:0] at
	 * bit 20).
	 */
	words[0] = ((uint32_t)constant << 20) | 0x00000513U;
	words[1] = 0x00008067U;
#endif

	/* The words in little-endian order, as both machines fetch them. */
	for (index = 0; index < 8U; index++)
		bytes[index] = (unsigned char)((words[index / 4U] >> ((index % 4U) * 8U)) & 0xffU);
	return 8U;
#else
	/* A machine the compilers do not know. */
	UNUSED_PARAMETER(constant);
	UNUSED_PARAMETER(bytes);
	return 0;
#endif
}

/* Puts the code that returns a constant into the self-test's region and gives its size: 0, or the put's failure. */
static int
jit_selftest_put(
	struct vm_jit_region *region,
	int constant,
	void **place,
	size_t *size)
{
	unsigned char bytes[JIT_SELFTEST_CODE_MAX];
	int error;

	/* The machine code of this machine. */
	*place = NULL;
	*size = jit_selftest_code(constant, bytes);
	if (*size == 0)
		return ENOTSUP;

	/* The code goes after what was used. */
	error = vm_jit_region_put(region, bytes, *size, JIT_SELFTEST_ALIGN, JIT_SELFTEST_NOW, place);
	if (error != 0)
		return error;

	/* Succeeded: the code waits for its seal. */
	return 0;
}

/*
 * Calls sealed self-test code and gives what it returned.  The code has no
 * type mark before it for a sanitizer to read (it may start a reservation).
 */
PORTABLE_NO_SANITIZE_FUNCTION
static int
jit_selftest_call(
	void *place)
{
	jit_selftest_function function;
	int value;

	/* The code as the function it is. */
	function = (jit_selftest_function)wb_os_code_entry(place);

	/* Runs the machine code. */
	value = function();

	/* What the code returned. */
	return value;
}

/*
 * Runs the normal self-test in a region of its own: put, seal and call
 * code, then flush and put other code at the same addresses.  Gives 0 or
 * the stage that failed, with the region given back either way.
 */
static int
jit_selftest_normal(
	int64_t *detail)
{
	struct vm_jit_region region;
	void *first;
	void *second;
	size_t first_size;
	size_t second_size;
	unsigned char *page_start;
	int sealed;
	int value;
	int error;

	/* A region of two chunks of its own, not yet reserved. */
	vm_jit_region_init(&region, (size_t)JIT_SELFTEST_CHUNKS * VM_JIT_CHUNK_PAGES * wb_os_code_page_size(), 1U, VM_JIT_FAIL_NONE);

	/* Stage 1: code put and sealed whole is sealed, and returns its constant. */
	error = jit_selftest_put(&region, JIT_SELFTEST_K1, &first, &first_size);
	if (error == 0)
		error = vm_jit_region_seal(&region, 1, JIT_SELFTEST_NOW);
	sealed = 0;
	if (error == 0)
		sealed = vm_jit_region_sealed(&region, first, first_size);
	if (error != 0 || sealed != 1) {
		(void)vm_jit_region_release(&region, 1, JIT_SELFTEST_NOW);
		return 1;
	}

	/* The code runs as written. */
	value = jit_selftest_call(first);
	if (value != JIT_SELFTEST_K1) {
		(void)vm_jit_region_release(&region, 1, JIT_SELFTEST_NOW);
		return 1;
	}

	/* Stage 2: after a whole seal the next code starts on the next page. */
	error = jit_selftest_put(&region, JIT_SELFTEST_K2, &second, &second_size);
	page_start = region.base + region.page;
	if (error != 0 || (unsigned char *)second != page_start) {
		(void)vm_jit_region_release(&region, 1, JIT_SELFTEST_NOW);
		return 2;
	}

	/* A seal that is not whole leaves the code of a page partly filled unsealed. */
	error = vm_jit_region_seal(&region, 0, JIT_SELFTEST_NOW);
	sealed = vm_jit_region_sealed(&region, second, second_size);
	if (error != 0 || sealed != 0) {
		(void)vm_jit_region_release(&region, 1, JIT_SELFTEST_NOW);
		return 2;
	}

	/* A whole seal seals it, and both codes run. */
	error = vm_jit_region_seal(&region, 1, JIT_SELFTEST_NOW);
	sealed = vm_jit_region_sealed(&region, second, second_size);
	if (error != 0 || sealed != 1) {
		(void)vm_jit_region_release(&region, 1, JIT_SELFTEST_NOW);
		return 2;
	}
	value = jit_selftest_call(first);
	if (value != JIT_SELFTEST_K1) {
		(void)vm_jit_region_release(&region, 1, JIT_SELFTEST_NOW);
		return 2;
	}
	value = jit_selftest_call(second);
	if (value != JIT_SELFTEST_K2) {
		(void)vm_jit_region_release(&region, 1, JIT_SELFTEST_NOW);
		return 2;
	}

	/* Stage 3: flushes keep the addresses, and other code written there runs. */
	error = jit_selftest_reuse(&region, first, detail);
	if (error != 0) {
		(void)vm_jit_region_release(&region, 1, JIT_SELFTEST_NOW);
		return 3;
	}

	/* Stage 4: the reservation goes back to the system. */
	error = vm_jit_region_release(&region, 1, JIT_SELFTEST_NOW);
	if (error != 0)
		return 4;

	/* Succeeded: every stage passed. */
	return 0;
}

/*
 * Flushes the self-test's region and puts other code where the first code
 * was, a number of times, calling the code each time (which needs the
 * instruction fetch to see the new code).  Counts the flushes that kept the
 * addresses in detail.  Gives 0, or EIO when a flush failed, moved the
 * region or the code did not run as written.
 */
static int
jit_selftest_reuse(
	struct vm_jit_region *region,
	void *first,
	int64_t *detail)
{
	unsigned char *base;
	void *place;
	size_t size;
	int constant;
	int sealed;
	int value;
	int error;
	int round;

	/* The reservation stays where it is through every flush. */
	base = region->base;

	/* Each round writes the other constant's code at the start again. */
	for (round = 0; round < JIT_SELFTEST_REUSES; round++) {
		/* A flush that fails, or moves the region, fails the stage (a new reservation could fall at the same address). */
		error = vm_jit_region_flush(region, 1, JIT_SELFTEST_NOW);
		if (error != 0 || region->base != base)
			return EIO;

		/* The code of the round, alternating, put and sealed whole. */
		constant = JIT_SELFTEST_K4;
		if (round % 2 == 0)
			constant = JIT_SELFTEST_K3;
		error = jit_selftest_put(region, constant, &place, &size);
		if (error == 0)
			error = vm_jit_region_seal(region, 1, JIT_SELFTEST_NOW);
		sealed = 0;
		if (error == 0)
			sealed = vm_jit_region_sealed(region, place, size);
		if (error != 0 || sealed != 1)
			return EIO;

		/* The new code runs, not what was there before. */
		value = jit_selftest_call(place);
		if (value != constant)
			return EIO;

		/* The address of the first code was used again. */
		if (place == first)
			(*detail)++;
	}

	/* Succeeded: every round ran its code. */
	return 0;
}

/*
 * Writes to sealed code, which the system is to refuse with a fault that
 * ends the process.  Gives 1 when the write went through (or the code could
 * not be put and sealed), with the region given back.
 */
static int
jit_selftest_write(void)
{
	struct vm_jit_region region;
	volatile unsigned char *code;
	void *place;
	size_t code_size;
	int value;
	int error;

	/* A region of two chunks of its own, not yet reserved. */
	vm_jit_region_init(&region, (size_t)JIT_SELFTEST_CHUNKS * VM_JIT_CHUNK_PAGES * wb_os_code_page_size(), 1U, VM_JIT_FAIL_NONE);

	/* Code put, sealed whole and run. */
	error = jit_selftest_put(&region, JIT_SELFTEST_K1, &place, &code_size);
	if (error == 0)
		error = vm_jit_region_seal(&region, 1, JIT_SELFTEST_NOW);
	if (error != 0) {
		(void)vm_jit_region_release(&region, 1, JIT_SELFTEST_NOW);
		return 1;
	}
	value = jit_selftest_call(place);
	if (value != JIT_SELFTEST_K1) {
		(void)vm_jit_region_release(&region, 1, JIT_SELFTEST_NOW);
		return 1;
	}

	/* The write the system is to refuse: the process ends here. */
	code = place;
	code[0] = 0;

	/* The write went through: sealed code is writable. */
	(void)vm_jit_region_release(&region, 1, JIT_SELFTEST_NOW);
	return 1;
}

/*
 * Commits the self-test's region and flushes it again and again: if a flush
 * kept the commit charge, a commit would fail long before the last round.
 * Gives 0 (detail: the rounds) or the round that failed (1 also when the
 * region could not be set up), with the region given back either way.
 */
static int
jit_selftest_commit(
	int64_t *detail)
{
	struct vm_jit_region region;
	unsigned char *base;
	size_t size;
	size_t code_size;
	void *place;
	int round;
	int error;

	/* A region of two chunks of its own, not yet reserved. */
	vm_jit_region_init(&region, (size_t)JIT_SELFTEST_CHUNKS * VM_JIT_CHUNK_PAGES * wb_os_code_page_size(), 1U, VM_JIT_FAIL_NONE);

	/* The reservation, made by a put and a whole seal, then emptied so that no page is sealed. */
	error = jit_selftest_put(&region, JIT_SELFTEST_K1, &place, &code_size);
	if (error == 0)
		error = vm_jit_region_seal(&region, 1, JIT_SELFTEST_NOW);
	if (error == 0)
		error = vm_jit_region_flush(&region, 1, JIT_SELFTEST_NOW);
	if (error != 0) {
		(void)vm_jit_region_release(&region, 1, JIT_SELFTEST_NOW);
		return 1;
	}

	/* Each round commits the whole region, touching no page, and flushes it. */
	base = region.base;
	size = (size_t)JIT_SELFTEST_CHUNKS * region.chunk_size;
	for (round = 1; round <= JIT_SELFTEST_COMMITS; round++) {
		/* The commit is charged; it fails once the charge of earlier rounds was kept. */
		error = wb_os_commit(region.base, 0, size);
		if (error != 0) {
			(void)vm_jit_region_release(&region, 1, JIT_SELFTEST_NOW);
			return round;
		}
		region.committed = size;

		/* The flush is to give the charge back, at the same addresses. */
		error = vm_jit_region_flush(&region, 1, JIT_SELFTEST_NOW);
		if (error != 0 || region.base != base) {
			(void)vm_jit_region_release(&region, 1, JIT_SELFTEST_NOW);
			return round;
		}
	}

	/* Every round committed and gave the charge back. */
	*detail = JIT_SELFTEST_COMMITS;
	(void)vm_jit_region_release(&region, 1, JIT_SELFTEST_NOW);

	/* Succeeded: a flush gives the commit charge back. */
	return 0;
}

/* Tells whether the heap is as the heap's modes need it: 0, or the stage of a broken premise. */
static int
jit_selftest_premise(
	struct vm_heap *heap)
{
	/* A heap whose compilers are on. */
	if (heap == NULL || heap->jit.mode == VM_JIT_MODE_OFF)
		return JIT_SELFTEST_PREMISE;

	/* With a region no code went into yet, its reservation given back (a failure could not be made otherwise). */
	vm_jit_region_release_unused(&heap->jit.region);
	if (heap->jit.region.base != NULL)
		return JIT_SELFTEST_PREMISE;

	/* The heap can be tested. */
	return 0;
}

/*
 * Has the heap's reservation refused (the tests' failure), which is to turn
 * the heap's compilers off for good: the place gives EACCES, the mode is 0,
 * the region failed with EACCES, one failure is counted and the generation
 * moved on.  Gives 0 or the stage that failed.
 */
static int
jit_selftest_lasting(
	struct vm_heap *heap)
{
	struct vm_jit_region *region;
	unsigned char bytes[JIT_SELFTEST_CODE_MAX];
	uint64_t fails;
	uint32_t generation;
	uint32_t fail_test;
	size_t size;
	void *place;
	int premise;
	int error;

	/* The heap as the test needs it. */
	premise = jit_selftest_premise(heap);
	if (premise != 0)
		return premise;

	/* The code of this machine. */
	size = jit_selftest_code(JIT_SELFTEST_K1, bytes);
	if (size == 0)
		return 1;

	/* Stage 1: the place with the reservation refused gives the refusal. */
	region = &heap->jit.region;
	fails = heap->jit.counts.fails;
	generation = region->generation;
	fail_test = region->fail_test;
	region->fail_test = VM_JIT_FAIL_RESERVE_DENIED;
	error = vm_jit_place(heap, bytes, size, JIT_SELFTEST_ALIGN, NULL, VM_JIT_UNWIND_LEAF, &place);
	region->fail_test = fail_test;
	if (error != EACCES)
		return 1;

	/* Stage 2: the compilers are off and the region failed for good. */
	if (heap->jit.mode != VM_JIT_MODE_OFF || region->failed != EACCES)
		return 2;

	/* Stage 3: the failure was counted, and the units' machine code is of an old generation. */
	if (heap->jit.counts.fails != fails + 1U || region->generation == generation)
		return 3;

	/* Succeeded: a lasting failure turned the heap's compilers off. */
	return 0;
}

/*
 * Has a commit of the heap's region fall short (the tests' failure), which
 * is to block the region for a while: the place gives ENOMEM with the
 * compilers still on, the region blocked, nothing may be placed and one
 * failure counted; a place while blocked gives EAGAIN; two stamps (the retry
 * time set, then reached) lift the block, and then a place goes through.
 * Gives 0 or the stage that failed.
 */
static int
jit_selftest_transient(
	struct vm_heap *heap)
{
	struct vm_jit_region *region;
	unsigned char bytes[JIT_SELFTEST_CODE_MAX];
	uint64_t fails;
	uint32_t mode;
	uint32_t fail_test;
	size_t size;
	void *place;
	int premise;
	int stage;
	int error;

	/* The heap as the test needs it. */
	premise = jit_selftest_premise(heap);
	if (premise != 0)
		return premise;

	/* The code of this machine. */
	size = jit_selftest_code(JIT_SELFTEST_K1, bytes);
	if (size == 0)
		return 1;

	/* The heap before the test, and the commit made to fall short. */
	region = &heap->jit.region;
	mode = heap->jit.mode;
	fails = heap->jit.counts.fails;
	fail_test = region->fail_test;
	region->fail_test = VM_JIT_FAIL_COMMIT_SHORT;
	stage = 0;

	/* Stage 1: the place gives the shortage. */
	error = vm_jit_place(heap, bytes, size, JIT_SELFTEST_ALIGN, NULL, VM_JIT_UNWIND_LEAF, &place);
	if (error != ENOMEM)
		stage = 1;

	/* Stage 2: the compilers stay on, the region is blocked (not failed) and the failure was counted. */
	if (stage == 0 &&
	    (heap->jit.mode != mode ||
	     region->failed != 0 ||
	     region->blocked != 1 ||
	     vm_jit_may_place(heap) != 0 ||
	     heap->jit.counts.fails != fails + 1U))
		stage = 2;

	/* Stage 3: a place while blocked waits, and is no new failure. */
	if (stage == 0) {
		error = vm_jit_place(heap, bytes, size, JIT_SELFTEST_ALIGN, NULL, VM_JIT_UNWIND_LEAF, &place);
		if (error != EAGAIN || heap->jit.counts.fails != fails + 1U)
			stage = 3;
	}

	/* Stage 4: with no failure made, a stamp sets the retry time and one at it lifts the block. */
	region->fail_test = VM_JIT_FAIL_NONE;
	if (stage == 0) {
		vm_jit_region_stamp(region, JIT_SELFTEST_NOW);
		vm_jit_region_stamp(region, JIT_SELFTEST_NOW + region->flush_gap_ns);
		if (vm_jit_may_place(heap) != 1)
			stage = 4;
	}

	/* Stage 5: the place goes through once the block is lifted. */
	if (stage == 0) {
		error = vm_jit_place(heap, bytes, size, JIT_SELFTEST_ALIGN, NULL, VM_JIT_UNWIND_LEAF, &place);
		if (error != 0 || place == NULL)
			stage = 5;
	}

	/* The tests' failure as it was. */
	region->fail_test = fail_test;
	if (stage != 0)
		return stage;

	/* Succeeded: a shortage blocked the region for a while. */
	return 0;
}

/*
 * Runs the macro assembler's code and compares it with C: 0, the number of
 * the group that failed, or -1 in a build with no macro assembler.
 */
static int
jit_selftest_masm(
	int64_t *detail)
{
	int supported;
	int group;

	/* Nothing to run where the macro assembler writes for no machine. */
	supported = vm_masm_supported();
	if (supported == 0)
		return -1;

	/* Every operation's code. */
	group = vm_masm_check(detail);
	if (group != 0)
		return group;

	/* Succeeded: the code does what C does. */
	return 0;
}
