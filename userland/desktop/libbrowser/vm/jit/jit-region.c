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
 * The functions of the region know neither the heap nor the clock: the time
 * comes in their now_ns, 0 when the caller does not know it, and then
 * nothing that needs the time is decided and the marks that need one wait
 * for the next vm_jit_region_stamp.
 *
 * The self-test (vm_jit_selftest) puts code that returns a constant into a
 * region of its own, seals it, calls it, writes other code at the same
 * addresses after flushes, and checks that a flush gives the commit charge
 * back.
 */

#include "vm/jit/jit.h"
#include "base/base.h"
#include "base/os-system.h"

#include <errno.h>
#include <stdint.h>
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

/* The modes of the self-test. */
#define JIT_SELFTEST_NORMAL	0U	/* put, seal, call, flush and put again at the same addresses */
#define JIT_SELFTEST_WRITE	1U	/* a write to sealed code, which ends the process */
#define JIT_SELFTEST_COMMIT	4U	/* commits and flushes in a loop: a flush gives the commit charge back */

/* The function the self-test's code is. */
typedef int (*jit_selftest_function)(void);

static size_t jit_round_up(size_t value, size_t unit);
static size_t jit_round_down(size_t value, size_t unit);
static void jit_region_block(struct vm_jit_region *region, uint64_t now_ns);
static int jit_region_decommit(struct vm_jit_region *region);
static uint64_t jit_region_gap(const struct vm_jit_region *region, uint32_t streak);
static size_t jit_selftest_code(int constant, unsigned char *bytes);
static int jit_selftest_put(struct vm_jit_region *region, int constant, void **place, size_t *size);
static int jit_selftest_call(void *place);
static int jit_selftest_normal(int64_t *detail);
static int jit_selftest_reuse(struct vm_jit_region *region, void *first, int64_t *detail);
static int jit_selftest_write(void);
static int jit_selftest_commit(int64_t *detail);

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
 * (the region is then blocked).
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
	void *memory;
	size_t start;
	size_t total;
	size_t pages_size;
	size_t commit_end;
	int error;

	/* Refuses a call that names no place for the code. */
	if (place == NULL)
		return EINVAL;

	/* Nothing is placed until the code is written. */
	*place = NULL;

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

	/* The first put reserves the whole region, with no commit charge yet. */
	if (region->base == NULL) {
		total = jit_round_up(region->limit, region->chunk_size);
		memory = NULL;
		if (region->fail_test == VM_JIT_FAIL_RESERVE_DENIED) {
			/* The tests' refusal of the system's policy. */
			error = EACCES;
		} else {
			error = wb_os_code_reserve(total, &memory);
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

		/* A limit the system does not take. */
		if (error != 0)
			return error;

		/* The reservation: nothing committed, written or sealed. */
		region->base = memory;
		region->reserved = total;
	}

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

	/* Nothing to flush, or no flush while blocked. */
	if (region->base == NULL)
		return 0;
	if (region->blocked != 0)
		return 0;

	/* More than half of a region of at least four chunks is dead code. */
	if (region->used >= 4U * region->chunk_size && region->dead * 2U > region->used)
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
 * Returns 0, or ENOMEM when the pages could not be given back: the region is
 * then as it was (its sealed code still runs), and blocked.  A failure for
 * good stays.
 */
int
vm_jit_region_flush(
	struct vm_jit_region *region,
	int why,
	uint64_t now_ns)
{
	uint64_t gap;
	int error;

	/* Gives the committed pages back; on a failure nothing changes. */
	if (region->committed != 0) {
		error = jit_region_decommit(region);
		if (error != 0) {
			jit_region_block(region, now_ns);
			return ENOMEM;
		}
	}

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

	/* The region is empty from its start again. */
	region->committed = 0;
	region->sealed = 0;
	region->used = 0;
	region->dead = 0;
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

	/* The whole reservation goes. */
	wb_os_release(region->base, region->reserved);
	region->base = NULL;
	region->reserved = 0;
	region->committed = 0;
	region->sealed = 0;
	region->used = 0;
	region->dead = 0;
	region->pending_since_ns = 0;
	region->full = 0;

	/* Tells a forced release that the committed pages could not be given back first. */
	if (decommit_error != 0)
		return decommit_error;

	/* Succeeded: the region has no reservation. */
	return 0;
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
 * Tests the code memory of this system in a region of the test's own and
 * gives 0 when it passed, the stage (or the round) that failed, or -1 when
 * the mode is not known or the system cannot run machine code.
 *
 * Mode 0 puts, seals and calls code, and puts other code at the same
 * addresses after flushes (detail: the flushes that kept the addresses);
 * mode 1 writes to sealed code, which ends the process with a fault (it
 * returns 1 if the write went through); mode 4 commits and flushes the
 * region again and again, many times what the system could commit if a
 * flush kept the commit charge (detail: the rounds).  Every mode gives its
 * region back before it returns.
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

	UNUSED_PARAMETER(heap);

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
	case JIT_SELFTEST_COMMIT:
		failed = jit_selftest_commit(detail);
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
	/* mov eax, constant; ret. */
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
	/* movz w0, constant; ret. */
	words[0] = 0x52800000U | ((uint32_t)constant << 5);
	words[1] = 0xd65f03c0U;
#else
	/* addi a0, zero, constant; jalr zero, 0(ra). */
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

/* Calls sealed self-test code and gives what it returned. */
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
