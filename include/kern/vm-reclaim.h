/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Virtual memory reclaim
 */

#ifndef KERN_KERN_VM_RECLAIM_H
#define KERN_KERN_VM_RECLAIM_H

#include "kern/vm-commit.h"
#include <stddef.h>
#include <stdint.h>

struct vm_page;
struct vm_private_page;
struct kern_pmem;

struct vm_reclaim_stats {
	uint32_t resident;
	uint32_t swapped;
	uint32_t page_ins;
	uint32_t page_outs;
	uint32_t reclaims;
	uint32_t io_errors;
	uint32_t faults;
	uint32_t anonymous_resident;
	uint32_t file_resident;
	uint32_t wired;
	uint32_t busy;
	uint32_t dirty;
	uint32_t clean;
};

extern struct vm_reclaim_stats vm_reclaim_counters;

/*
 * What a shortage of memory has cost since the start: the waits callers
 * made and the ones that reached their time limit, and the walks reclaim
 * made over the private pages with how long they took.
 */
struct vm_shortage_stats {
	uint64_t waits;
	uint64_t timeouts;
	uint64_t scans;
	uint64_t scanned;
	uint64_t scan_us;
	uint64_t scan_us_max;
};

void
vm_reclaim_init(void);

void
vm_private_page_init(
	struct vm_private_page *backing);

void
vm_private_page_ref(
	struct vm_private_page *backing);

void
vm_private_page_put(
	struct vm_private_page *backing);

/*
 * The blocking acquire requires a caller-owned lifetime reference.
 */
int
vm_private_page_io_acquire(
	struct vm_private_page *backing);

/*
 * Owns an idle backing (*pinned is 0) or pins a resident one that only pins
 * hold (*pinned is 1), waiting otherwise.  Requires a caller-owned lifetime
 * reference, as the blocking acquire does.
 */
int
vm_private_page_io_acquire_or_pin(
	struct vm_private_page *backing,
	int *pinned);

/*
 * On success the nonblocking form also returns an I/O lifetime reference.
 */
int
vm_private_page_io_try_acquire(
	struct vm_private_page *backing);

void
vm_private_page_io_release(
	struct vm_private_page *backing);

int
vm_private_page_wait_idle(
	struct vm_private_page *backing);

/*
 * A successful short operation includes a backing lifetime reference.
 */
int
vm_private_page_operation_try_begin(
	struct vm_private_page *backing);

void
vm_private_page_operation_end(
	struct vm_private_page *backing);

void
vm_private_page_mark_dirty(
	struct vm_private_page *backing);

int
vm_private_page_pin(
	struct vm_private_page *backing,
	struct kern_pmem *memory);

void
vm_private_page_unpin(
	struct vm_private_page *backing);

void
vm_page_track(
	struct vm_page *page);

void
vm_page_untrack(
	struct vm_page *page);

/*
 * Gives back one page, in this order: disposable cache; a file's clean page
 * unused for a while, mapped or not; a private page, to swap; such a file
 * page again, without waiting, when no private page could be taken; and last
 * any file's object page, written back.  Only the page-out worker calls this,
 * since that write can need a lock another caller holds.
 */
int
vm_reclaim_one(
	void);

/*
 * Gives back one page without writing back a file's object page and without
 * waiting for memory: disposable cache first, then one private page.
 * Reports 0 when a page was given back and EAGAIN when no private page could
 * be taken.  The avoided mapping is left alone.
 */
int
vm_reclaim_direct(
	struct vm_page *avoid);

/*
 * Waits once for memory and says whether the caller may try again.
 *
 * The caller holds nothing of the VM or of an object.  *started is zero
 * before the first try of an operation and is kept across its tries; the
 * site names the place in the report of a long stall; flags are those of
 * waitq_sleep().  Reports 0 to try again, EINTR when an interruptible sleep
 * was cut, and ENOMEM when the caller must give up.
 */
int
vm_reclaim_wait_retry(
	uint64_t *started,
	enum vm_stall_site site,
	unsigned flags);

/* Copies what the shortages of memory have cost. */
void
vm_reclaim_get_shortage_stats(
	struct vm_shortage_stats *output);

/*
 * Allocates one page frame, reclaiming private pages while it can.
 *
 * It does not sleep: a shortage it cannot reclaim its way out of is ENOMEM,
 * and the outermost caller, which holds nothing, waits and tries again
 * (vm_reclaim_wait_retry()).  The avoided mapping is the one being faulted.
 */
int
vm_reclaim_frame(
	struct kern_pmem *memory,
	struct vm_page *avoid);

/*
 * Allocates one page frame for file system data, as vm_reclaim_frame()
 * does, for a caller inside a write path: it writes no file back and does
 * not sleep.
 */
int
vm_reclaim_frame_private(
	struct kern_pmem *memory);

/*
 * Waits until memory has been freed or a short time has passed, waking the
 * page-out worker first.
 */
void
vm_reclaim_wait_free(void);

/*
 * Reports whether the calling thread is the page-out worker, which a
 * caller short of memory must not wait for when it is that worker.
 */
int
vm_reclaim_current_is_pageout(void);

/*
 * Reports the free physical memory in bytes for a caller about to take a
 * page: the fault path's estimate, exact near the reserve.
 */
size_t
vm_free_bytes_estimate(void);

/*
 * Fault paths which retain BUSY VM/object state must not enter object
 * writeback, because an object content or resize transaction can be waiting
 * for that retained state.  This bounded form considers private mappings
 * only and never waits on an object transaction.  EAGAIN means that no
 * eligible private backing was available.
 */
int
vm_reclaim_private_one(
	struct vm_page *avoid);

/*
 * The caller owns backing I/O.  A successful call changes a swapped private
 * backing into a resident, dirty backing and returns its old slot to swap.
 * Failure leaves the swap token and its only valid copy intact.
 */
int
vm_private_page_in_owned(
	struct vm_private_page *backing,
	struct vm_page *accounting_page);

/*
 * Page in every private backing whose encoded slot belongs to source_id.
 * The swap manager must put that source in DRAINING state before calling.
 */
int
vm_reclaim_drain_swap_source(
	unsigned source_id);

/*
 * The cancel callback is sampled between page-ins and while retrying a busy
 * backing.  A nonzero result stops the drain without discarding any resident
 * page already recovered; the swap manager can then restore ACTIVE state.
 */
int
vm_reclaim_drain_swap_source_cancelable(
	unsigned source_id,
	int (*cancel)(void *),
	void *cancel_argument);

void
vm_page_note_in(
	struct vm_page *page);

void
vm_reclaim_note_fault(void);

void
vm_reclaim_get_stats(
	struct vm_reclaim_stats *output);

#endif
