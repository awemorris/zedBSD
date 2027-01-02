/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the protections the VM gives the HAL on the host, for mappings that
 * may be written but not read and for pages that copy on write.
 *
 * The kernel sources of the address space, the fault, fork, mprotect,
 * revocation and reclaim paths are linked in as they are built.  The HAL is
 * replaced by a table of page-table entries that, as the real ports do,
 * refuses a protection with none of read, write and execute and counts each
 * such call, and that refuses a protection change over a hole.  Locks, the
 * object cache, swap and the physical allocator are replaced by the least
 * each case needs.  A case sets copy-on-write marks by hand where no other
 * way to make them exists.
 *
 * The wired cases lock a resident page with vmspace_lock() and check that
 * neither munmap() nor a fixed mapping over it is refused, and that nothing
 * stays locked behind.
 *
 * The file-tail cases follow the bytes a program stores into the page where
 * the data of a private file mapping ends, which the fault fills from the
 * file, through fork, protection changes and reclaim.  Their stores and loads
 * go through the fake page tables as a processor's do: a store faults on an
 * entry it may not write through, and sets the entry's dirty bit.
 *
 * The shared-split cases map a shared object whole in one address space and
 * cut the mapping of the same object in another, with a protection change, an
 * unmap or a fixed mapping over a part: every page left must still be the one
 * the whole mapping shows at the same address.
 *
 * The shared-sync case runs msync() over anonymous, file and private memory.
 *
 * The hole cases map pages of the file that its file system holds no storage
 * for, shared and writable: a store must have the file system take the storage
 * before an entry lets it through, with no lock and no hold kept meanwhile.
 * The stored-as-before case maps pages that have their storage.
 *
 * The counted cases do the same while the background writer serves the file.
 * A page is charged as dirty once, before an entry lets a store through, and
 * only the thread of a user's store is held back, with nothing held.
 *
 * The uncounted cases change the protection of a mapping of a file the writer
 * does not serve, where the entry alone tells of a store: the page must be
 * marked before the entry, or the right to store, goes.
 *
 * Each case runs in its own process, named by the argument, because a case
 * that fails may stop the kernel code under it.  A case that passes prints
 * "<name>: PASS".
 *
 * tests/vmspace-lock-host-test.c includes this file for its HAL and kernel
 * stubs.  It defines VMSPACE_TEST_OWN_STUBS, which leaves out main() and the
 * stubs that test replaces with ones that keep books or run hooks.
 *
 * Build and run from the top of the tree:
 *   sh tests/vmspace-protect-host-test.sh
 */

#include "../src/kern/vm/reclaim-internal.h"
#include "../src/kern/vm/vmspace-internal.h"
#include <hal/hal.h>
#include <kern/file.h>
#include <kern/kmem.h>
#include <kern/page.h>
#include <kern/lock.h>
#include <kern/sched.h>
#include <kern/signal.h>
#include <kern/swap.h>
#include <kern/thread.h>
#include <kern/vm-lock.h>
#include <kern/vm-object.h>
#include <kern/vm-phys.h>
#include <kern/vm-reclaim.h>
#include <kern/waitq.h>
#include <kern/writeback.h>
#include <kern/kcrt.h>
#include <uapi/errno.h>
#include <uapi/mman.h>

int printf(const char *, ...);
int strcmp(const char *, const char *);
void *calloc(size_t, size_t);
void free(void *);
void *aligned_alloc(size_t, size_t);
void exit(int);

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			fflush(NULL);					\
			exit(1);					\
		}							\
	} while (0)

/* The first address of the mappings each case makes. */
#define BASE		((uintptr_t)0x40000000U)

/* The three rights a protection may hold. */
#define RIGHTS		(HAL_SPACE_READ | HAL_SPACE_WRITE | HAL_SPACE_EXEC)

/* The bytes the fake file holds, and how many of them the file-tail cases map. */
#define FILE_BYTE	0x5a
#define TAIL_BYTES	((size_t)100)

/* How many pages the fake swap holds. */
#ifndef SWAP_SLOTS
#define SWAP_SLOTS	16
#endif

/* How many entries the fake page tables and the call log hold. */
#ifndef PTE_COUNT
#define PTE_COUNT	1024
#endif
#define LOG_COUNT	128

/* How many pages of each shared object a case may fault, and map at once. */
#ifndef OBJECT_PAGES
#define OBJECT_PAGES	10
#endif
#define SHARED_PAGES	((size_t)8)

/* The kinds of HAL calls the log records. */
enum hal_call {
	CALL_MAP,
	CALL_UNMAP,
	CALL_PROT,
	CALL_QUERY
};

/* One translation of the fake page tables; a free slot has no space. */
struct fake_pte {
	hal_space_t space;
	uintptr_t address;
	hal_physaddr_t paddr;
	uint32_t prot;
	uint32_t flags;
};

/* One recorded call that changes a translation. */
struct fake_call {
	enum hal_call call;
	hal_space_t space;
	uintptr_t address;
	size_t size;
	uint32_t prot;
};

/* A test case and the name the command line gives it. */
struct test_case {
	const char *name;
	void (*run)(void);
};

struct spinlock pageout_lock;
struct wait_queue pageout_waitq;
struct wait_queue free_waitq;
struct wait_queue retry_waitq;
int pageout_started;
int pageout_requested;

/* The fake page tables, the log of the calls while recording is on. */
static struct fake_pte ptes[PTE_COUNT];
static struct fake_call calls[LOG_COUNT];
static unsigned call_count;
static int recording;

/* How many calls asked for a protection with no right at all. */
static unsigned zero_refused;

/* The space whose next map at fail_map_address is refused for memory. */
static uintptr_t fail_map_address;

/* The status that refused map reports, 0 standing for a lack of memory. */
static int fail_map_status;

/* How many object faults report a lack of memory before one succeeds. */
static unsigned object_fault_shortage;

/*
 * A model of the physical memory, off unless a case turns it on: the free
 * pages and the floors a page is taken above.
 */
static int phys_modelled;
static size_t phys_free_pages;
static size_t phys_floor_frame;
static size_t phys_floor_kernel;

/* The most bytes one read gives, 0 for all asked, and an errno one read reports. */
static size_t pread_short;
static int pread_error;

/* A space whose every map is refused for memory, but the one named. */
static hal_space_t only_space_maps;

/* The space and address whose next unmap, or protection query, fails. */
static hal_space_t fail_unmap_space;
static uintptr_t fail_unmap_address;

/* The dummy spaces hal_space_create() hands out. */
#ifndef SPACE_COUNT
#define SPACE_COUNT	16
#endif
static char spaces[SPACE_COUNT];
static unsigned space_count;

/* The metadata lock's depth. */
static int metadata_depth;

/* Swap: how many pages were written, and the error a write reports. */
static unsigned swap_writes;
static int swap_write_error;

/* The pages on swap by their slot, the slot given out next, and whether there is no swap at all. */
static unsigned char swap_pages[SWAP_SLOTS][PAGE_SIZE];
static uint32_t swap_next_slot;
static int swap_absent;

/* How many times the file was read. */
static unsigned file_reads;

/* Whether the file has no object, so that a private mapping reads its pages one by one. */
static int file_uncached;

/* The fake file, its object and the one cached page it has. */
static struct file fake_file;
static struct vm_object file_object;
static struct vm_object_page file_page;

/* How many shared anonymous objects and object pages a case made. */
static struct vm_object anonymous_object;

/*
 * The pages of the anonymous object (0) and of the file's (1) by their place
 * in the object, each made by the first fault that asks for it.  The file's
 * first page is file_page instead, which the cases fill by hand.
 */
static struct vm_object_page *pages_of_objects[2][OBJECT_PAGES];

/* What a case does with the page a fault of an object found, or NULL. */
static void (*object_fault_hook)(struct vm_object *object, struct vm_object_page *page);

/* Where a mapping of SHARED_PAGES pages is cut: its first page, one near each end, and its last. */
static const size_t shared_cuts[] = { 0, 2, 5, 7 };

/* How many times the file's object was synced, with what, and the error that reports. */
static unsigned object_syncs;
static off_t object_sync_offset;
static size_t object_sync_size;
static int object_sync_flags;
static int object_sync_error;

/*
 * The pages of the fake file that have no storage, by their place in the file,
 * and the address space whose holds a reservation is checked against.
 */
static unsigned char hole_pages[OBJECT_PAGES];
static struct vmspace *store_vm;

/* How deep the lock of an address space is held. */
static int vm_lock_depth;

/* How many targets of a reservation were taken and given back, and how many reservations ran. */
static unsigned target_takes;
static unsigned target_releases;
static unsigned store_reserves;

/* The errno every reservation reports, how many report a lack of memory first, and what one runs. */
static int reserve_error;
static unsigned reserve_shortage;
static void (*reserve_hook)(void);

/* How many waits for memory are granted, and how many page transactions a fault waited out. */
static unsigned retry_waits_allowed;
static unsigned page_waits;

/* Whether a neighbour of a fault finds its page cached. */
static int pages_resident;

/*
 * Whether the background writer serves the fake file, the budget it charges,
 * how many pages were charged, how often a store was held back, and whether
 * the last charge came before any entry let a store into the page.
 */
static int stores_counted;
static struct writeback_budget store_budget;
static unsigned store_charges;
static unsigned store_waits;
static int charged_before_store;

/* The address whose next protection change fails. */
static uintptr_t fail_prot_address;

/* Whether the file's first page has to be marked dirty before its entry changes. */
static int marked_first;

static struct fake_pte *pte_find(hal_space_t space, uintptr_t address);
static struct fake_pte *pte_add(hal_space_t space, uintptr_t address);
static void call_record(enum hal_call call, hal_space_t space, void *address, size_t size, uint32_t prot);
static void *frame_new(void);
static struct vmspace *space_new(void);
static struct vm_region *map_private(struct vmspace *vm, uintptr_t start, size_t pages, uint32_t prot);
static struct vm_region *map_shared(struct vmspace *vm, uintptr_t start, size_t pages, uint32_t prot);
static struct vm_region *region_of(struct vmspace *vm, uintptr_t address);
static struct vm_page *page_of(struct vmspace *vm, uintptr_t address);
static void fault(struct vmspace *vm, uintptr_t address, uint32_t required);
static void mark_cow(struct vmspace *vm, uintptr_t address);
static uint32_t pte_prot(struct vmspace *vm, uintptr_t address);
static struct vm_page *shared_page(struct vmspace *vm, uintptr_t address, struct vm_object_page *object_page, uint32_t pte_rights, unsigned flags);
static struct vm_object_page *object_page_new(void);
static struct vm_object_page *object_page_at(struct vm_object *object, off_t offset);
static void shared_expect(struct vmspace *vm, size_t hole, off_t first_offset);
static struct vmspace *shared_pair(struct vmspace **whole);
static void run_shared_split_protect(void);
static void run_shared_split_key(void);
static uintptr_t shared_key(struct vmspace *vm, size_t index);
static void run_shared_split_unmap(void);
static void run_shared_split_fixed(void);
static void run_shared_split_file(void);
static void run_file_split_uncached(void);
static void run_shared_merge_offset(void);
static void run_shared_sync(void);
static void log_expect(unsigned index, enum hal_call call, hal_space_t space, uintptr_t address, size_t size, uint32_t prot);
static void log_start(void);
static void run_protection_without_store(void);
static void run_neighbour_nomem(void);
static void run_write_only_neighbour(size_t pages);
static void run_write_only_neighbour_small(void);
static void run_write_only_neighbour_large(void);
static void run_remove_access_unmap_fails(void);
static void run_cow_to_write_only(size_t pages);
static void run_cow_to_write_only_small(void);
static void run_cow_to_write_only_large(void);
static void run_revoke_cow(void);
static void run_revoke_write_only(void);
static void run_write_protect(void);
static void run_fork_write_only(void);
static void reclaim_prepare(struct vmspace *vm);
static void run_reclaim_clean(void);
static void run_reclaim_dirty(void);
static void run_reclaim_swap_fails(void);
static void run_reclaim_unmap_fails(void);
static void run_file_first_store(void);
static void run_usual_protections(void);
static void usual_revoke(uint32_t prot, uint32_t readonly);
static void usual_fork(uint32_t protect, uint32_t expected);
static struct vmspace *fork_scenario(void);
static void run_fork_then_protect(void);
static void run_failed_fork_then_protect(void);
static struct vmspace *tail_new(uint32_t prot);
static void user_store(struct vmspace *vm, uintptr_t address, unsigned char value);
static unsigned char user_load(struct vmspace *vm, uintptr_t address);
static void reclaim_all(void);
static struct vmspace *tail_fork(struct vmspace *vm);
static void run_tail_parent_unmaps(void);
static void run_tail_parent_stores(void);
static void run_tail_child_stores(void);
static void run_tail_no_access(void);
static void run_tail_swap_fails(void);
static void run_tail_no_swap(void);
static void tail_made_writable(size_t pages);
static void run_tail_made_writable_small(void);
static void run_tail_made_writable_large(void);
static void run_tail_read_only(void);
static void run_unmap_wired(void);
static void run_fixed_over_wired(void);
static struct vmspace *hole_new(uint32_t prot);
static int page_has_storage(const struct vm_object_page *page);
static void store_hold_check(void);
static void store_clean_check(void);
static void hook_expect_unmapped(void);
static void hook_unmap_hole(void);
static void hook_protect_hole(void);
static void hook_finish_page(struct vm_object *object, struct vm_object_page *page);
static void run_hole_read_then_store(void);
static void run_hole_store_first(void);
static void run_hole_full(void);
static void run_hole_short_memory(void);
static void run_hole_made_writable(void);
static void run_hole_unmap_meanwhile(void);
static void run_hole_protect_meanwhile(void);
static void run_hole_busy(void);
static void run_hole_prot_refused(void);
static void run_hole_copyout(void);
static void run_stored_as_before(void);
static struct vmspace *counted_new(void);
static void write_page_back(void);
static void run_counted_store_first(void);
static void run_counted_read_then_store(void);
static void run_counted_again(void);
static void run_counted_user_waits(void);
static void run_counted_hole(void);
static void run_counted_neighbour(void);
static void run_uncounted_neighbour(void);
static void run_revoke_stored(void);
static void run_uncounted_no_access_sync(void);
static void run_uncounted_no_access_unmap(void);
static void run_uncounted_no_access_exit(void);
static void run_uncounted_read_only_unmap(void);
static void run_uncounted_read_only_exit(void);
static void run_uncounted_large(void);
static void run_uncounted_store_kept(void);
static void run_uncounted_never_storing(void);
static void run_uncounted_marked_first(void);
static void run_uncounted_take_fails(void);
static void run_uncounted_give_fails(void);
static void run_counted_loses_store(void);
static struct vmspace *uncounted_stored(uint32_t prot);
static struct vmspace *uncounted_new(uint32_t prot);
static void protect(struct vmspace *vm, size_t size, uint32_t prot);
static void file_page_expect(int dirty);

/* The cases by the name the command line gives. */
static const struct test_case cases[] = {
	{ "protection-without-store", run_protection_without_store },
	{ "neighbour-nomem", run_neighbour_nomem },
	{ "write-only-neighbour-small", run_write_only_neighbour_small },
	{ "write-only-neighbour-large", run_write_only_neighbour_large },
	{ "remove-access-unmap-fails", run_remove_access_unmap_fails },
	{ "cow-to-write-only-small", run_cow_to_write_only_small },
	{ "cow-to-write-only-large", run_cow_to_write_only_large },
	{ "revoke-cow", run_revoke_cow },
	{ "revoke-write-only", run_revoke_write_only },
	{ "write-protect", run_write_protect },
	{ "fork-write-only", run_fork_write_only },
	{ "reclaim-clean", run_reclaim_clean },
	{ "reclaim-dirty", run_reclaim_dirty },
	{ "reclaim-swap-fails", run_reclaim_swap_fails },
	{ "reclaim-unmap-fails", run_reclaim_unmap_fails },
	{ "file-first-store", run_file_first_store },
	{ "usual-protections", run_usual_protections },
	{ "fork-then-protect", run_fork_then_protect },
	{ "failed-fork-then-protect", run_failed_fork_then_protect },
	{ "file-tail-parent-unmaps", run_tail_parent_unmaps },
	{ "file-tail-parent-stores", run_tail_parent_stores },
	{ "file-tail-child-stores", run_tail_child_stores },
	{ "file-tail-no-access", run_tail_no_access },
	{ "file-tail-swap-fails", run_tail_swap_fails },
	{ "file-tail-no-swap", run_tail_no_swap },
	{ "file-tail-made-writable-small", run_tail_made_writable_small },
	{ "file-tail-made-writable-large", run_tail_made_writable_large },
	{ "file-tail-read-only", run_tail_read_only },
	{ "unmap-wired", run_unmap_wired },
	{ "fixed-over-wired", run_fixed_over_wired },
	{ "shared-split-protect", run_shared_split_protect },
	{ "shared-split-key", run_shared_split_key },
	{ "shared-split-unmap", run_shared_split_unmap },
	{ "shared-split-fixed", run_shared_split_fixed },
	{ "shared-split-file", run_shared_split_file },
	{ "file-split-uncached", run_file_split_uncached },
	{ "shared-merge-offset", run_shared_merge_offset },
	{ "shared-sync", run_shared_sync },
	{ "hole-read-then-store", run_hole_read_then_store },
	{ "hole-store-first", run_hole_store_first },
	{ "hole-full", run_hole_full },
	{ "hole-short-memory", run_hole_short_memory },
	{ "hole-made-writable", run_hole_made_writable },
	{ "hole-unmap-meanwhile", run_hole_unmap_meanwhile },
	{ "hole-protect-meanwhile", run_hole_protect_meanwhile },
	{ "hole-busy", run_hole_busy },
	{ "hole-prot-refused", run_hole_prot_refused },
	{ "hole-copyout", run_hole_copyout },
	{ "counted-store-first", run_counted_store_first },
	{ "counted-read-then-store", run_counted_read_then_store },
	{ "counted-again", run_counted_again },
	{ "counted-user-waits", run_counted_user_waits },
	{ "counted-hole", run_counted_hole },
	{ "counted-neighbour", run_counted_neighbour },
	{ "uncounted-neighbour", run_uncounted_neighbour },
	{ "revoke-stored", run_revoke_stored },
	{ "uncounted-no-access-sync", run_uncounted_no_access_sync },
	{ "uncounted-no-access-unmap", run_uncounted_no_access_unmap },
	{ "uncounted-no-access-exit", run_uncounted_no_access_exit },
	{ "uncounted-read-only-unmap", run_uncounted_read_only_unmap },
	{ "uncounted-read-only-exit", run_uncounted_read_only_exit },
	{ "uncounted-large", run_uncounted_large },
	{ "uncounted-store-kept", run_uncounted_store_kept },
	{ "uncounted-never-storing", run_uncounted_never_storing },
	{ "uncounted-marked-first", run_uncounted_marked_first },
	{ "uncounted-take-fails", run_uncounted_take_fails },
	{ "uncounted-give-fails", run_uncounted_give_fails },
	{ "counted-loses-store", run_counted_loses_store },
	{ "stored-as-before", run_stored_as_before },
};

#ifndef VMSPACE_TEST_OWN_STUBS
/*
 * Runs the one case the argument names.
 */
int
main(
	int argc,
	char **argv)
{
	size_t index;
	int differs;

	/* Refuses a run without a case name. */
	CHECK(argc == 2);

	/* Runs the named case and reports that it passed. */
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		differs = strcmp(argv[1], cases[index].name);
		if (differs != 0)
			continue;
		vm_reclaim_init();
		cases[index].run();
		CHECK(zero_refused == 0);
		printf("%s: PASS\n", argv[1]);
		return 0;
	}

	/* The name belongs to no case. */
	printf("FAIL: no case %s\n", argv[1]);
	return 1;
}
#endif

/*
 * Reports a stop of the kernel as a failed case.
 */
void
hal_fatal(
	const char *file,
	int line,
	const char *message)
{
	printf("FAIL: HAL_FATAL %s:%d %s (protections with no right asked: %u)\n",
	    file, line, message, zero_refused);
	fflush(NULL);
	exit(3);
}

/*
 * Reports a failed assertion of the kernel as a failed case.
 */
void
hal_assert(
	const char *file,
	int line,
	const char *expression)
{
	printf("FAIL: assertion %s:%d %s\n", file, line, expression);
	fflush(NULL);
	exit(3);
}

/*
 * Reports the user address range.
 */
void
hal_space_get_user_range(
	uintptr_t *minimum,
	uintptr_t *limit)
{
	*minimum = 0x1000;
	*limit = (uintptr_t)1 << 46;
}

/*
 * Makes a new empty space.
 */
hal_space_t
hal_space_create(
	void)
{
	CHECK(space_count < sizeof(spaces));
	space_count++;
	return &spaces[space_count - 1U];
}

/*
 * Drops every translation of a space.
 */
void
hal_space_destroy(
	hal_space_t space)
{
	unsigned index;

	for (index = 0; index < PTE_COUNT; index++) {
		if (ptes[index].space == space)
			ptes[index].space = NULL;
	}
}

/*
 * Maps pages; a protection with no right is refused.
 */
int
hal_space_map(
	hal_space_t space,
	void *address,
	hal_physaddr_t paddr,
	size_t size,
	uint32_t attributes)
{
	struct fake_pte *pte;
	size_t offset;

	call_record(CALL_MAP, space, address, size, attributes);
	if ((attributes & RIGHTS) == 0) {
		zero_refused++;
		return HAL_ERR_INVALID;
	}

	/* Refuses the map a case told to fail for want of memory. */
	if (fail_map_address != 0 && (uintptr_t)address == fail_map_address) {
		fail_map_address = 0;
		if (fail_map_status != 0)
			return fail_map_status;
		return HAL_ERR_NOMEM;
	}

	/* Refuses the maps of every space but the one a case kept. */
	if (only_space_maps != NULL && space != only_space_maps)
		return HAL_ERR_NOMEM;

	/* Records each page, replacing an entry the address had. */
	for (offset = 0; offset < size; offset += PAGE_SIZE) {
		pte = pte_find(space, (uintptr_t)address + offset);
		if (pte == NULL)
			pte = pte_add(space, (uintptr_t)address + offset);
		pte->paddr = paddr + offset;
		pte->prot = attributes & RIGHTS;
		pte->flags = 0;
	}

	return HAL_OK;
}

/*
 * Removes the translations of a range.
 */
int
hal_space_unmap(
	hal_space_t space,
	void *address,
	size_t size)
{
	struct fake_pte *pte;
	size_t offset;

	call_record(CALL_UNMAP, space, address, size, 0);
	if (marked_first)
		file_page_expect(1);
	if (fail_unmap_address != 0 &&
	    space == fail_unmap_space &&
	    (uintptr_t)address == fail_unmap_address) {
		fail_unmap_address = 0;
		return HAL_ERR_STATE;
	}

	/* Forgets each page of the range. */
	for (offset = 0; offset < size; offset += PAGE_SIZE) {
		pte = pte_find(space, (uintptr_t)address + offset);
		if (pte != NULL)
			pte->space = NULL;
	}

	return HAL_OK;
}

/*
 * Changes the protection of mapped pages and reports what they recorded.
 */
int
hal_space_prot_query(
	hal_space_t space,
	void *address,
	size_t size,
	uint32_t attributes,
	uint32_t *flags)
{
	struct fake_pte *pte;
	size_t offset;
	uint32_t observed;

	/* A query that reports flags is the revoking form of the call. */
	if (flags != NULL)
		call_record(CALL_QUERY, space, address, size, attributes);
	else
		call_record(CALL_PROT, space, address, size, attributes);
	if (marked_first)
		file_page_expect(1);
	if ((attributes & RIGHTS) == 0) {
		zero_refused++;
		return HAL_ERR_INVALID;
	}

	/* Refuses the change a case told to fail. */
	if (fail_prot_address != 0 && (uintptr_t)address == fail_prot_address) {
		fail_prot_address = 0;
		return HAL_ERR_STATE;
	}

	/* Refuses a range with a page that is not mapped. */
	for (offset = 0; offset < size; offset += PAGE_SIZE) {
		pte = pte_find(space, (uintptr_t)address + offset);
		if (pte == NULL)
			return HAL_ERR_INVALID;
	}

	/* Changes each page and gathers what it recorded. */
	observed = 0;
	for (offset = 0; offset < size; offset += PAGE_SIZE) {
		pte = pte_find(space, (uintptr_t)address + offset);
		observed |= HAL_SPACE_PAGE_PRESENT | pte->flags;
		pte->prot = attributes & RIGHTS;
	}

	if (flags != NULL)
		*flags = observed;

	return HAL_OK;
}

/*
 * Changes the protection of mapped pages.
 */
int
hal_space_prot(
	hal_space_t space,
	void *address,
	size_t size,
	uint32_t attributes)
{
	int status;

	status = hal_space_prot_query(space, address, size, attributes, NULL);
	return status;
}

/*
 * Reports what one page recorded.
 */
int
hal_space_query(
	hal_space_t space,
	void *address,
	uint32_t *flags)
{
	struct fake_pte *pte;

	*flags = 0;
	pte = pte_find(space, (uintptr_t)address);
	if (pte != NULL)
		*flags = HAL_SPACE_PAGE_PRESENT | pte->flags;

	return HAL_OK;
}

/*
 * Clears recorded bits of one page.
 */
int
hal_space_clear_flags(
	hal_space_t space,
	void *address,
	uint32_t flags)
{
	struct fake_pte *pte;

	pte = pte_find(space, (uintptr_t)address);
	if (pte != NULL)
		pte->flags &= ~flags;

	return HAL_OK;
}

#ifndef VMSPACE_TEST_OWN_STUBS
/*
 * Hands out one host page as a physical frame.
 */
int
hal_pmem_alloc(
	size_t size,
	size_t alignment,
	hal_physaddr_t *block)
{
	void *frame;

	CHECK(size == PAGE_SIZE && alignment <= PAGE_SIZE);
	frame = frame_new();
	*block = (hal_physaddr_t)(uintptr_t)frame;
	return HAL_OK;
}
#endif

/*
 * Returns a frame.
 */
int
hal_pmem_free(
	hal_physaddr_t *block,
	size_t size)
{
	CHECK(size == PAGE_SIZE);
	free((void *)(uintptr_t)*block);
	return HAL_OK;
}

/*
 * A frame's address is its own host pointer.
 */
void *
hal_pmem_to_kernel(
	hal_physaddr_t paddr)
{
	return (void *)(uintptr_t)paddr;
}

/* The locks do nothing: the test has one thread. */

void
spin_init(
	struct spinlock *lock,
	uint32_t rank,
	const char *name)
{
	(void)lock;
	(void)rank;
	(void)name;
}

unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	(void)lock;
	return 0;
}

void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long state)
{
	(void)lock;
	(void)state;
}

int
mutex_init(
	struct mutex *lock,
	uint32_t rank,
	const char *name)
{
	(void)lock;
	(void)rank;
	(void)name;
	return 0;
}

#ifndef VMSPACE_TEST_OWN_STUBS
void
mutex_lock(
	struct mutex *lock)
{
	(void)lock;
}

void
mutex_unlock(
	struct mutex *lock)
{
	(void)lock;
}
#endif

int
rwlock_init(
	struct rwlock *lock,
	uint32_t rank,
	const char *name)
{
	(void)lock;
	(void)rank;
	(void)name;
	return 0;
}

#ifndef VMSPACE_TEST_OWN_STUBS
void
rwlock_rlock(
	struct rwlock *lock)
{
	(void)lock;
	vm_lock_depth++;
}

void
rwlock_runlock(
	struct rwlock *lock)
{
	(void)lock;
	CHECK(vm_lock_depth > 0);
	vm_lock_depth--;
}

void
rwlock_wlock(
	struct rwlock *lock)
{
	(void)lock;
	vm_lock_depth++;
}

void
rwlock_wunlock(
	struct rwlock *lock)
{
	(void)lock;
	CHECK(vm_lock_depth > 0);
	vm_lock_depth--;
}
#endif

void
waitq_init(
	struct wait_queue *queue,
	const char *name)
{
	(void)queue;
	(void)name;
}

uint64_t
waitq_sequence(
	const struct wait_queue *queue)
{
	(void)queue;
	return 0;
}

#ifndef VMSPACE_TEST_OWN_STUBS
int
waitq_sleep(
	struct wait_queue *queue,
	struct spinlock *interlock,
	uint64_t sequence,
	uint64_t deadline,
	unsigned flags)
{
	(void)queue;
	(void)interlock;
	(void)sequence;
	(void)deadline;
	(void)flags;
	return 0;
}
#endif

#ifndef VMSPACE_TEST_OWN_STUBS
void
waitq_wake_all(
	struct wait_queue *queue)
{
	(void)queue;
}
#endif

/* The metadata lock keeps its depth, which tells whether it is owned. */

void
vm_metadata_init(
	void)
{
}

void
vm_metadata_enter(
	void)
{
	metadata_depth++;
}

void
vm_metadata_leave(
	void)
{
	CHECK(metadata_depth > 0);
	metadata_depth--;
}

int
vm_metadata_owned(
	void)
{
	if (metadata_depth > 0)
		return 1;

	return 0;
}

/* Memory and accounting never run short. */

#ifndef VMSPACE_TEST_OWN_STUBS
void *
kern_calloc(
	size_t count,
	size_t size)
{
	void *pointer;

	pointer = calloc(count, size);
	return pointer;
}

void
kern_free(
	void *pointer)
{
	free(pointer);
}

int
vm_commit_reserve(
	size_t bytes)
{
	(void)bytes;
	return 0;
}

void
vm_commit_release(
	size_t bytes)
{
	(void)bytes;
}
#endif

int
vm_phys_take(
	size_t pages,
	enum vm_phys_floor floor)
{
	size_t keep;

	/* Takes anything unless a case models the memory. */
	if (!phys_modelled)
		return 0;

	/* Refuses, as the kernel does, what would reach under the floor. */
	keep = floor == VM_PHYS_FLOOR_FRAME ? phys_floor_frame : phys_floor_kernel;
	if (phys_free_pages < keep + pages)
		return ENOMEM;
	phys_free_pages -= pages;
	return 0;
}

void
vm_phys_settle(
	size_t pages)
{
	(void)pages;
}

void
vm_phys_cancel(
	size_t pages)
{
	(void)pages;
}

void
vm_phys_freed(
	size_t pages)
{
	(void)pages;
}

size_t
vm_phys_fork_run_pages(
	uintptr_t start,
	uintptr_t end)
{
	(void)start;
	(void)end;
	return 4;
}

size_t
vm_free_pages(
	void)
{
	if (phys_modelled)
		return phys_free_pages;
	return 100000;
}

size_t
vm_free_min_pages(
	void)
{
	return 16;
}

void
vm_reclaim_pageout_kick(
	void)
{
}

void
vm_reclaim_wait_free(
	void)
{
}

#ifndef VMSPACE_TEST_OWN_STUBS
/* No case here runs short of memory for good: a wait gives up unless a case grants it. */
int
vm_reclaim_wait_retry(
	uint64_t *started,
	enum vm_stall_site site,
	unsigned flags)
{
	(void)started;
	(void)site;
	(void)flags;
	if (retry_waits_allowed == 0)
		return ENOMEM;

	/* A wait for memory is made with nothing held. */
	store_hold_check();
	retry_waits_allowed--;
	return 0;
}
#endif

/* Splitting a region keeps no System V attach: no case has one. */
unsigned
ipc_logic_shm_split_keeps(
	uintptr_t whole_start,
	uintptr_t piece_start)
{
	(void)whole_start;
	(void)piece_start;
	return 0;
}

/* The clock stands still and no signal is pending. */

uint64_t
sched_ticks(
	void)
{
	return 0;
}

#ifndef VMSPACE_TEST_OWN_STUBS
struct thread *
thread_current(
	void)
{
	return NULL;
}
#endif

#ifndef VMSPACE_TEST_OWN_STUBS
/* Locked pages are counted nowhere here, and no thread is ending. */

int
vm_commit_lock(
	uint64_t pages,
	uint64_t anon,
	int exempt)
{
	(void)pages;
	(void)anon;
	(void)exempt;
	return 0;
}

void
vm_commit_unlock(
	uint64_t pages,
	uint64_t anon)
{
	(void)pages;
	(void)anon;
}

enum signal_fatal
signal_fatal_pending(
	const struct thread *thread)
{
	(void)thread;
	return SIGNAL_FATAL_NONE;
}
#endif

/* Swap takes every page unless a case told it to fail. */

/* A page can be written out when there is a swap. */
int
swap_can_store(
	void)
{
	return !swap_absent;
}

/* A counter that goes on a few microseconds at each reading. */
bool
kern_rtc_read_counter(
	uint64_t *counter,
	uint64_t *frequency_hz)
{
	static uint64_t microseconds;

	microseconds += 5U;
	*counter = microseconds;
	*frequency_hz = 1000000U;
	return true;
}

struct swap_backend *
swap_system_backend(
	void)
{
	static char backend;

	if (swap_absent)
		return NULL;

	return (struct swap_backend *)(void *)&backend;
}

#ifndef VMSPACE_TEST_OWN_STUBS
int
swap_alloc_slot(
	struct swap_backend *backend,
	uint32_t *slot)
{
	(void)backend;
	CHECK(swap_next_slot < SWAP_SLOTS);
	*slot = swap_next_slot;
	swap_next_slot++;
	return 0;
}

void
swap_free_slot(
	struct swap_backend *backend,
	uint32_t slot)
{
	(void)backend;
	(void)slot;
}

int
swap_write_page(
	struct swap_backend *backend,
	uint32_t slot,
	const void *page)
{
	(void)backend;
	CHECK(slot < SWAP_SLOTS);
	swap_writes++;
	if (swap_write_error != 0)
		return swap_write_error;

	/* Keeps the page's bytes for the read. */
	kern_memcpy(swap_pages[slot], page, PAGE_SIZE);
	return 0;
}

int
swap_read_page(
	struct swap_backend *backend,
	uint32_t slot,
	void *page)
{
	(void)backend;
	CHECK(slot < SWAP_SLOTS);
	kern_memcpy(page, swap_pages[slot], PAGE_SIZE);
	return 0;
}
#endif

/* The fake file holds one byte value throughout, or the number of each page in it when it has no object. */
ssize_t
file_pread(
	struct file *file,
	void *buffer,
	size_t length,
	off_t offset)
{
	int error;

	CHECK(file == &fake_file);

	/* Refuses the one read a case told to fail. */
	if (pread_error != 0) {
		error = pread_error;
		pread_error = 0;
		return -(ssize_t)error;
	}
	if (file_uncached) {
		/* A short read leaves the next one to go on in the middle of the page. */
		CHECK(offset >= 0 && length <= PAGE_SIZE);
		CHECK(pread_short != 0 || offset % (off_t)PAGE_SIZE == 0);
		if (pread_short != 0 && length > pread_short)
			length = pread_short;
		kern_memset(buffer, (int)(offset / (off_t)PAGE_SIZE), length);
		file_reads++;
		return (ssize_t)length;
	}

	CHECK(offset == 0 && length == TAIL_BYTES);
	kern_memset(buffer, FILE_BYTE, length);
	file_reads++;
	return (ssize_t)length;
}

/* The fake file has a reference count of its own that never ends. */

void
file_ref(
	struct file *file)
{
	CHECK(file == &fake_file);
}

int
file_close(
	struct file *file)
{
	CHECK(file == &fake_file);
	return 0;
}

#ifndef VMSPACE_TEST_OWN_STUBS
/* The fake file is never open for writing. */
int
file_access_writable(
	int flags)
{
	(void)flags;
	return 0;
}
#endif

/* The object cache holds the pages object_page_at() makes. */

int
vm_object_get_shared(
	struct file *file,
	struct vm_object **result)
{
	CHECK(file == &fake_file);
	if (file_uncached)
		return ENODEV;
	*result = &file_object;
	return 0;
}

int
vm_object_create_anonymous(
	size_t size,
	struct vm_object **result)
{
	(void)size;
	*result = &anonymous_object;
	return 0;
}

void
vm_object_ref(
	struct vm_object *object)
{
	(void)object;
}

void
vm_object_put(
	struct vm_object *object)
{
	(void)object;
}

int
vm_object_fault(
	struct vm_object *object,
	off_t offset,
	int store,
	int *storable,
	struct vm_object_page **result)
{
	struct vm_object_page *page;

	(void)store;
	if (object_fault_shortage != 0) {
		object_fault_shortage--;
		return ENOMEM;
	}
	page = object_page_at(object, offset);
	if (object_fault_hook != NULL)
		object_fault_hook(object, page);
	page->hold_count++;
	if (storable != NULL)
		*storable = page_has_storage(page);
	*result = page;
	return 0;
}

/*
 * An invalidating sync drops the pages of the range, whatever the object is:
 * what an anonymous object held is gone, and what the file's held is on disk.
 */
int
vm_object_sync_range(
	struct vm_object *object,
	off_t offset,
	size_t size,
	int flags)
{
	struct vm_object_page *page;
	size_t done;

	/* Empties the pages of an anonymous object. */
	if (object == &anonymous_object) {
		for (done = 0; done < size && (flags & MS_INVALIDATE) != 0; done += PAGE_SIZE) {
			page = object_page_at(object, offset + (off_t)done);
			kern_memset(hal_pmem_to_kernel(page->pmem.paddr), 0, PAGE_SIZE);
		}

		return 0;
	}

	/* Notes the sync of the file's object. */
	CHECK(object == &file_object);
	object_syncs++;
	object_sync_offset = offset;
	object_sync_size = size;
	object_sync_flags = flags;
	return object_sync_error;
}

int
vm_object_fault_resident(
	struct vm_object *object,
	off_t offset,
	int store,
	int *storable,
	struct vm_object_page **result)
{
	struct vm_object_page *page;

	(void)store;

	/* Leaves every neighbour to its own fault unless a case has them cached. */
	if (!pages_resident)
		return EAGAIN;

	/* Holds the cached page as a fault does. */
	page = object_page_at(object, offset);
	page->hold_count++;
	if (storable != NULL)
		*storable = page_has_storage(page);
	*result = page;
	return 0;
}

int
vm_object_page_storable(
	struct vm_object_page *page,
	int *busy)
{
	int storable;

	*busy = 0;
	if ((page->flags & (VM_OBJECT_PAGE_BUSY | VM_OBJECT_PAGE_WRITEBACK)) != 0)
		*busy = 1;
	storable = page_has_storage(page);
	return storable;
}

int
vm_object_page_store_faults(
	struct vm_object_page *page)
{
	/* Only a held page's answer stands. */
	CHECK(page->hold_count > 0);
	if (!stores_counted || page->owner != &file_object)
		return 0;

	return page->writeback_budget == NULL;
}

struct writeback_budget *
vm_object_store_note(
	struct vm_object_page *page)
{
	const struct vm_page *mapping;

	/* A hold of the page or the metadata lock keeps its write-back away. */
	CHECK(page->hold_count > 0 || metadata_depth > 0);
	if (!stores_counted || page->owner != &file_object || page->writeback_budget != NULL)
		return NULL;

	/* Notes whether a store could have come before its charge. */
	charged_before_store = 1;
	for (mapping = page->mappings; mapping != NULL; mapping = mapping->object_next) {
		if ((mapping->flags & VM_MAPPING_MAPPED) != 0 &&
		    (mapping->flags & VM_MAPPING_COW) == 0)
			charged_before_store = 0;
	}

	store_charges++;
	page->writeback_budget = &store_budget;
	page->flags |= VM_OBJECT_PAGE_DIRTY;
	return &store_budget;
}

/* The thread that stored holds nothing the write-back could need. */
void
writeback_store_wait(
	struct writeback_budget *budget)
{
	CHECK(budget == &store_budget);
	store_hold_check();
	store_waits++;
}

void
vm_object_store_target_take(
	struct vm_object *object,
	struct vm_object_store_target *target)
{
	/* A target is taken while the lock that shows the region's object is held. */
	CHECK(vm_lock_depth > 0);
	CHECK(object == &file_object);
	target->object = object;
	target->file = &fake_file;
	target_takes++;
}

void
vm_object_store_target_release(
	struct vm_object_store_target *target)
{
	store_hold_check();
	CHECK(target->object == &file_object && target->file == &fake_file);
	target->object = NULL;
	target->file = NULL;
	target_releases++;
}

int
vm_object_store_reserve(
	const struct vm_object_store_target *target,
	off_t offset)
{
	store_hold_check();
	CHECK(target->object == &file_object && target->file == &fake_file);
	CHECK(offset >= 0 && offset % (off_t)PAGE_SIZE == 0);
	CHECK(offset / (off_t)PAGE_SIZE < OBJECT_PAGES);
	store_reserves++;

	/* Runs what another thread does while the file system takes the storage. */
	if (reserve_hook != NULL)
		reserve_hook();

	if (reserve_shortage != 0) {
		reserve_shortage--;
		return ENOMEM;
	}

	if (reserve_error != 0)
		return reserve_error;

	hole_pages[offset / (off_t)PAGE_SIZE] = 0;
	return 0;
}

int
vm_object_page_pin_read(
	struct vm_object_page *page,
	size_t offset,
	void *buffer,
	size_t length)
{
	kern_memcpy(buffer, (const char *)(uintptr_t)page->pmem.paddr + offset, length);
	return 0;
}

int
vm_object_page_pin_write(
	struct vm_object_page *page,
	size_t offset,
	const void *buffer,
	size_t length)
{
	kern_memcpy((char *)(uintptr_t)page->pmem.paddr + offset, buffer, length);
	return 0;
}

void
vm_object_mark_dirty(
	struct vm_object_page *page)
{
	page->flags |= VM_OBJECT_PAGE_DIRTY;
}

void
vm_object_fault_release(
	struct vm_object_page *page)
{
	CHECK(page->hold_count > 0);
	page->hold_count--;
}

void
vm_object_mapping_add(
	struct vm_object_page *object_page,
	struct vm_page *mapping)
{
	CHECK(object_page->hold_count > 0);
	mapping->object_next = object_page->mappings;
	if (mapping->object_next != NULL)
		mapping->object_next->object_link = &mapping->object_next;
	mapping->object_link = &object_page->mappings;
	object_page->mappings = mapping;
	object_page->mapping_count++;
	object_page->hold_count--;
	(void)atomic_fetch_add_relaxed(&mapping->vm->resident_object, 1U);
}

void
vm_object_mapping_remove_locked(
	struct vm_object_page *object_page,
	struct vm_page *mapping)
{
	struct vm_page **link;

	link = mapping->object_link;
	if (link == NULL || *link != mapping)
		return;
	*link = mapping->object_next;
	if (mapping->object_next != NULL)
		mapping->object_next->object_link = link;
	mapping->object_next = NULL;
	mapping->object_link = NULL;
	CHECK(object_page->mapping_count > 0);
	object_page->mapping_count--;
	(void)atomic_fetch_add_relaxed(&mapping->vm->resident_object, (unsigned)-1);
}

void
vm_object_mapping_remove(
	struct vm_object_page *object_page,
	struct vm_page *mapping)
{
	vm_object_mapping_remove_locked(object_page, mapping);
}

int
vm_object_page_pin(
	struct vm_object_page *page)
{
	page->pin_count++;
	return 0;
}

void
vm_object_page_unpin(
	struct vm_object_page *page)
{
	CHECK(page->pin_count > 0);
	page->pin_count--;
}

int
vm_object_page_pin_read_nowait(
	struct vm_object_page *page,
	size_t offset,
	void *buffer,
	size_t length)
{
	kern_memcpy(buffer, (const char *)(uintptr_t)page->pmem.paddr + offset, length);
	return 0;
}

int
vm_object_page_pin_wait(
	struct vm_object_page *page)
{
	page->pin_count++;
	return 0;
}

uint32_t
vm_object_page_map_attr(
	struct vm_object_page *page,
	uint32_t attributes,
	unsigned *stamp)
{
	(void)page;
	*stamp = 0;
	return attributes;
}

void
vm_object_page_map_done(
	struct vm_object_page *page,
	uint32_t attributes,
	unsigned stamp)
{
	(void)page;
	(void)attributes;
	(void)stamp;
}

/*
 * The protection without a store keeps the other rights, turns write alone
 * into read, and keeps no rights as none.
 */
static void
run_protection_without_store(
	void)
{
	uint32_t prot;

	/* No rights stay none. */
	prot = vm_prot_without_store(0);
	CHECK(prot == 0);

	/* Read stays read. */
	prot = vm_prot_without_store(HAL_SPACE_READ);
	CHECK(prot == HAL_SPACE_READ);

	/* Write alone becomes read. */
	prot = vm_prot_without_store(HAL_SPACE_WRITE);
	CHECK(prot == HAL_SPACE_READ);

	/* Read and write lose write. */
	prot = vm_prot_without_store(HAL_SPACE_READ | HAL_SPACE_WRITE);
	CHECK(prot == HAL_SPACE_READ);

	/* Write and execute keep execute alone. */
	prot = vm_prot_without_store(HAL_SPACE_WRITE | HAL_SPACE_EXEC);
	CHECK(prot == HAL_SPACE_EXEC);

	/* All three keep read and execute. */
	prot = vm_prot_without_store(RIGHTS);
	CHECK(prot == (HAL_SPACE_READ | HAL_SPACE_EXEC));
}

/*
 * A shared region that may be written but not read, with a marked page and
 * an unmarked one, is changed to read-only together with an inaccessible
 * neighbour whose map fails for memory: the rollback gives the marked page
 * read and the other page write back.
 */
static void
run_neighbour_nomem(
	void)
{
	struct vmspace *vm;
	struct vm_region *shared;
	uint32_t prot;
	int error;

	/* The shared pages: the unmarked one is linked first, the marked one heads the list. */
	vm = space_new();
	shared = map_shared(vm, BASE, 2, HAL_SPACE_WRITE);
	(void)shared_page(vm, BASE + PAGE_SIZE, object_page_new(), HAL_SPACE_WRITE, VM_MAPPING_MAPPED);
	(void)shared_page(vm, BASE, object_page_new(), HAL_SPACE_READ, VM_MAPPING_MAPPED | VM_MAPPING_COW);

	/* The neighbour has a resident page and no access. */
	(void)map_private(vm, BASE + 2 * PAGE_SIZE, 1, HAL_SPACE_READ | HAL_SPACE_WRITE);
	fault(vm, BASE + 2 * PAGE_SIZE, HAL_SPACE_WRITE);
	error = vmspace_protect(vm, BASE + 2 * PAGE_SIZE, PAGE_SIZE, 0);
	CHECK(error == 0);

	/* The neighbour's map runs out of memory, after the shared pages changed. */
	fail_map_address = BASE + 2 * PAGE_SIZE;
	error = vmspace_protect(vm, BASE, 3 * PAGE_SIZE, HAL_SPACE_READ);
	CHECK(error == ENOMEM);
	CHECK(zero_refused == 0);

	/* The shared region is as it was: write, but read for the marked page. */
	CHECK(shared->prot == HAL_SPACE_WRITE);
	prot = pte_prot(vm, BASE);
	CHECK(prot == HAL_SPACE_READ);
	prot = pte_prot(vm, BASE + PAGE_SIZE);
	CHECK(prot == HAL_SPACE_WRITE);
}

/*
 * A private region that may be written but not read, with one marked page,
 * is made writable together with a readable neighbour: mprotect() succeeds,
 * the marked page is read-only and the neighbour's page writable.
 */
static void
run_write_only_neighbour(
	size_t pages)
{
	struct vmspace *vm;
	uintptr_t neighbour;
	uint32_t prot;
	int error;

	vm = space_new();
	neighbour = BASE + pages * PAGE_SIZE;
	(void)map_private(vm, BASE, pages, HAL_SPACE_WRITE);
	fault(vm, BASE, HAL_SPACE_WRITE);
	mark_cow(vm, BASE);
	(void)map_private(vm, neighbour, 1, HAL_SPACE_READ);
	fault(vm, neighbour, HAL_SPACE_READ);

	error = vmspace_protect(vm, BASE, (pages + 1) * PAGE_SIZE, HAL_SPACE_WRITE);
	printf("mprotect -> %d\n", error);
	fflush(NULL);
	CHECK(error == 0);
	CHECK(zero_refused == 0);
	prot = pte_prot(vm, BASE);
	CHECK(prot == HAL_SPACE_READ);
	prot = pte_prot(vm, neighbour);
	CHECK(prot == HAL_SPACE_WRITE);
}

/* The write-only region is small enough to change in runs. */
static void
run_write_only_neighbour_small(
	void)
{
	run_write_only_neighbour(64);
}

/* The write-only region changes page by page. */
static void
run_write_only_neighbour_large(
	void)
{
	run_write_only_neighbour(65);
}

/*
 * A shared write-only region loses every right while the second unmap fails:
 * the rollback maps the marked page again, readable.
 */
static void
run_remove_access_unmap_fails(
	void)
{
	struct vmspace *vm;
	uint32_t prot;
	int error;

	/* The marked page heads the list, so it is unmapped first. */
	vm = space_new();
	(void)map_shared(vm, BASE, 2, HAL_SPACE_WRITE);
	(void)shared_page(vm, BASE + PAGE_SIZE, object_page_new(), HAL_SPACE_WRITE, VM_MAPPING_MAPPED);
	(void)shared_page(vm, BASE, object_page_new(), HAL_SPACE_READ, VM_MAPPING_MAPPED | VM_MAPPING_COW);

	fail_unmap_space = vm->space;
	fail_unmap_address = BASE + PAGE_SIZE;
	error = vmspace_protect(vm, BASE, 2 * PAGE_SIZE, 0);
	CHECK(error == EINVAL);
	CHECK(zero_refused == 0);
	prot = pte_prot(vm, BASE);
	CHECK(prot == HAL_SPACE_READ);
	prot = pte_prot(vm, BASE + PAGE_SIZE);
	CHECK(prot == HAL_SPACE_WRITE);
}

/*
 * A private read-write region's marked page is made write-only: mprotect()
 * succeeds and the page is readable.
 */
static void
run_cow_to_write_only(
	size_t pages)
{
	struct vmspace *vm;
	struct vm_region *region;
	uint32_t prot;
	int error;

	vm = space_new();
	(void)map_private(vm, BASE, pages, HAL_SPACE_READ | HAL_SPACE_WRITE);
	fault(vm, BASE, HAL_SPACE_WRITE);
	mark_cow(vm, BASE);

	error = vmspace_protect(vm, BASE, pages * PAGE_SIZE, HAL_SPACE_WRITE);
	printf("mprotect -> %d\n", error);
	fflush(NULL);
	CHECK(error == 0);
	CHECK(zero_refused == 0);
	region = region_of(vm, BASE);
	CHECK(region->prot == HAL_SPACE_WRITE);
	prot = pte_prot(vm, BASE);
	CHECK(prot == HAL_SPACE_READ);
}

/* A region small enough to change in runs. */
static void
run_cow_to_write_only_small(
	void)
{
	run_cow_to_write_only(1);
}

/* A region that changes page by page. */
static void
run_cow_to_write_only_large(
	void)
{
	run_cow_to_write_only(65);
}

/*
 * Revoking a marked page of a write-only region unmaps it and asks nothing
 * of its dirty bit: a marked page was never stored into.
 */
static void
run_revoke_cow(
	void)
{
	struct vmspace *vm;
	struct vm_object_page *object_page;
	struct vm_page *page;
	struct fake_pte *pte;
	uint32_t observed;
	unsigned index;
	unsigned queries;
	unsigned unmaps;
	int error;

	vm = space_new();
	(void)map_shared(vm, BASE, 1, HAL_SPACE_WRITE);
	object_page = object_page_new();
	page = shared_page(vm, BASE, object_page, HAL_SPACE_READ, VM_MAPPING_MAPPED | VM_MAPPING_COW);
	object_page->flags = VM_OBJECT_PAGE_BUSY;

	/* A dirty bit left in the entry must not be asked for. */
	pte = pte_find(vm->space, BASE);
	pte->flags = HAL_SPACE_PAGE_DIRTY;

	log_start();
	observed = 0;
	error = vmspace_object_page_revoke(object_page, &observed);
	CHECK(error == 0);
	CHECK((observed & HAL_SPACE_PAGE_DIRTY) == 0);
	queries = 0;
	unmaps = 0;
	for (index = 0; index < call_count; index++) {
		if (calls[index].call == CALL_QUERY)
			queries++;
		if (calls[index].call == CALL_UNMAP)
			unmaps++;
	}

	CHECK(queries == 0);
	CHECK(unmaps == 1);
	CHECK(object_page->mappings == NULL);
	page = page_of(vm, BASE);
	CHECK(page == NULL);
}

/*
 * Revoking an unmarked page of a write-only region reports the entry's own
 * dirty bit, set or clear.
 */
static void
run_revoke_write_only(
	void)
{
	struct vmspace *vm;
	struct vm_object_page *dirty_page;
	struct vm_object_page *clean_page;
	struct fake_pte *pte;
	uint32_t observed;
	int error;

	vm = space_new();
	(void)map_shared(vm, BASE, 2, HAL_SPACE_WRITE);
	dirty_page = object_page_new();
	(void)shared_page(vm, BASE, dirty_page, HAL_SPACE_WRITE, VM_MAPPING_MAPPED);
	clean_page = object_page_new();
	(void)shared_page(vm, BASE + PAGE_SIZE, clean_page, HAL_SPACE_WRITE, VM_MAPPING_MAPPED);
	pte = pte_find(vm->space, BASE);
	pte->flags = HAL_SPACE_PAGE_DIRTY;

	dirty_page->flags = VM_OBJECT_PAGE_BUSY;
	observed = 0;
	error = vmspace_object_page_revoke(dirty_page, &observed);
	CHECK(error == 0);
	CHECK((observed & HAL_SPACE_PAGE_DIRTY) != 0);

	clean_page->flags = VM_OBJECT_PAGE_BUSY;
	observed = 0;
	error = vmspace_object_page_revoke(clean_page, &observed);
	CHECK(error == 0);
	CHECK((observed & HAL_SPACE_PAGE_DIRTY) == 0);
	CHECK(zero_refused == 0);
}

/*
 * Taking the stores from a page two spaces map leaves both mappings, reports
 * what the one that could store did, and the next store faults.
 */
static void
run_write_protect(
	void)
{
	struct vmspace *writer;
	struct vmspace *reader;
	struct vm_object_page *object_page;
	struct vm_page *stored;
	struct vm_page *marked;
	struct fake_pte *pte;
	struct vm_region *region;
	uint32_t observed;
	uint32_t prot;
	unsigned index;
	int error;

	/* One mapping that stored, and one that a store faults on. */
	writer = space_new();
	reader = space_new();
	(void)map_shared(writer, BASE, 1, HAL_SPACE_READ | HAL_SPACE_WRITE);
	(void)map_shared(reader, BASE, 1, HAL_SPACE_READ | HAL_SPACE_WRITE);
	object_page = object_page_new();
	stored = shared_page(writer, BASE, object_page, HAL_SPACE_READ | HAL_SPACE_WRITE, VM_MAPPING_MAPPED);
	marked = shared_page(reader, BASE, object_page, HAL_SPACE_READ, VM_MAPPING_MAPPED | VM_MAPPING_COW);
	pte = pte_find(writer->space, BASE);
	pte->flags = HAL_SPACE_PAGE_DIRTY;

	/* The store is reported, and no mapping goes, also for a page already known to be stored into. */
	object_page->flags = VM_OBJECT_PAGE_BUSY | VM_OBJECT_PAGE_STORED;
	log_start();
	observed = 0;
	error = vmspace_object_page_write_protect(object_page, &observed);
	CHECK(error == 0);
	CHECK((observed & HAL_SPACE_PAGE_DIRTY) != 0);
	for (index = 0; index < call_count; index++)
		CHECK(calls[index].call != CALL_UNMAP);
	CHECK(object_page->mapping_count == 2);
	CHECK(page_of(writer, BASE) == stored);
	CHECK(page_of(reader, BASE) == marked);
	CHECK(stored->flags == (VM_MAPPING_MAPPED | VM_MAPPING_COW));
	CHECK(marked->flags == (VM_MAPPING_MAPPED | VM_MAPPING_COW));
	prot = pte_prot(writer, BASE);
	CHECK(prot == HAL_SPACE_READ);
	region = region_of(writer, BASE);
	CHECK(region->hold_count == 0);

	/* A second time there is nothing to take, nor to ask. */
	log_start();
	observed = 0;
	error = vmspace_object_page_write_protect(object_page, &observed);
	CHECK(error == 0);
	CHECK(observed == 0);
	CHECK(call_count == 0);

	/* A store after the write-back goes through the fault. */
	object_page->flags = 0;
	error = vmspace_fault(writer, BASE, HAL_SPACE_WRITE);
	CHECK(error == 0);
	CHECK((stored->flags & VM_MAPPING_COW) == 0);
	prot = pte_prot(writer, BASE);
	CHECK(prot == (HAL_SPACE_READ | HAL_SPACE_WRITE));
}

/*
 * A process that wrote a page of a write-only private mapping forks: the
 * fork succeeds and both processes have the page read-only and marked.
 */
static void
run_fork_write_only(
	void)
{
	struct vmspace *vm;
	struct vmspace *child;
	struct vm_page *page;
	uint32_t prot;
	int error;

	vm = space_new();
	(void)map_private(vm, BASE, 1, HAL_SPACE_WRITE);
	fault(vm, BASE, HAL_SPACE_WRITE);

	error = vmspace_fork(vm, &child);
	printf("fork -> %d\n", error);
	fflush(NULL);
	CHECK(error == 0);
	CHECK(zero_refused == 0);
	prot = pte_prot(vm, BASE);
	CHECK(prot == HAL_SPACE_READ);
	prot = pte_prot(child, BASE);
	CHECK(prot == HAL_SPACE_READ);
	page = page_of(vm, BASE);
	CHECK((page->flags & VM_MAPPING_COW) != 0);
	page = page_of(child, BASE);
	CHECK((page->flags & VM_MAPPING_COW) != 0);
}

/* Makes the write-only page of a private mapping the only reclaim candidate. */
static void
reclaim_prepare(
	struct vmspace *vm)
{
	(void)map_private(vm, BASE, 1, HAL_SPACE_WRITE);
	fault(vm, BASE, HAL_SPACE_WRITE);
}

/*
 * A clean write-only file page is dropped without a write: the entry's dirty
 * bit is read, not assumed.
 */
static void
run_reclaim_clean(
	void)
{
	struct vmspace *vm;
	struct vm_region *region;
	struct vm_page *page;
	struct vm_private_page *backing;
	struct fake_pte *pte;
	unsigned long irq;
	int error;

	vm = space_new();
	reclaim_prepare(vm);

	/* The page stands for a file page nobody has written. */
	region = region_of(vm, BASE);
	region->backing = VM_BACKING_FILE;
	page = page_of(vm, BASE);
	backing = page->private_page;
	irq = spin_lock_irqsave(&backing->state_lock);

	backing->flags &= ~VM_PAGE_DIRTY;
	vm_reclaim_class_update_locked(backing);

	spin_unlock_irqrestore(&backing->state_lock, irq);

	error = vm_reclaim_private_one(NULL);
	CHECK(error == 0);
	CHECK(zero_refused == 0);
	CHECK(swap_writes == 0);
	page = page_of(vm, BASE);
	CHECK(page == NULL);
	pte = pte_find(vm->space, BASE);
	CHECK(pte == NULL);
}

/*
 * A write-only page the hardware recorded as written goes to swap.
 */
static void
run_reclaim_dirty(
	void)
{
	struct vmspace *vm;
	struct vm_region *region;
	struct vm_page *page;
	struct fake_pte *pte;
	int error;

	vm = space_new();
	reclaim_prepare(vm);
	region = region_of(vm, BASE);
	region->backing = VM_BACKING_FILE;
	pte = pte_find(vm->space, BASE);
	pte->flags = HAL_SPACE_PAGE_DIRTY;

	error = vm_reclaim_private_one(NULL);
	CHECK(error == 0);
	CHECK(zero_refused == 0);
	CHECK(swap_writes == 1);
	page = page_of(vm, BASE);
	CHECK(page != NULL);
	CHECK((page->flags & VM_MAPPING_MAPPED) == 0);
}

/*
 * The swap write of a marked write-only page fails: the page is mapped again,
 * readable.
 */
static void
run_reclaim_swap_fails(
	void)
{
	struct vmspace *vm;
	struct vm_page *page;
	uint32_t prot;
	int error;

	vm = space_new();
	reclaim_prepare(vm);
	mark_cow(vm, BASE);
	swap_write_error = EIO;

	error = vm_reclaim_private_one(NULL);
	CHECK(error == EIO);
	CHECK(zero_refused == 0);
	CHECK(swap_writes == 1);
	page = page_of(vm, BASE);
	CHECK((page->flags & VM_MAPPING_MAPPED) != 0);
	prot = pte_prot(vm, BASE);
	CHECK(prot == HAL_SPACE_READ);
}

/*
 * A page two write-only mappings share: the unmap of the second one fails and
 * both are put back, readable.
 */
static void
run_reclaim_unmap_fails(
	void)
{
	struct vmspace *vm;
	struct vmspace *other;
	struct vm_region *region;
	struct vm_page *source;
	struct vm_page *copy;
	uint32_t prot;
	int status;
	int error;

	vm = space_new();
	reclaim_prepare(vm);
	other = space_new();
	region = map_private(other, BASE, 1, HAL_SPACE_WRITE);

	/* Shares the page as a fork does, and gives both entries read. */
	source = page_of(vm, BASE);
	copy = vm_page_alloc_metadata();
	copy->vm = other;
	copy->region = region;
	copy->address = BASE;
	error = vm_page_share_private(source, copy);
	CHECK(error == 0);
	vm_private_page_operation_end(source->private_page);
	vmspace_region_page_link(region, copy);
	copy->flags |= VM_MAPPING_MAPPED;
	status = hal_space_map(other->space, (void *)BASE,
	    source->private_page->pmem.paddr, PAGE_SIZE, HAL_SPACE_READ);
	CHECK(status == HAL_OK);
	status = hal_space_prot(vm->space, (void *)BASE, PAGE_SIZE, HAL_SPACE_READ);
	CHECK(status == HAL_OK);

	/* The mapping reclaim unmaps second is the first space's. */
	fail_unmap_space = vm->space;
	fail_unmap_address = BASE;
	error = vm_reclaim_private_one(NULL);
	CHECK(error == EIO);
	CHECK(zero_refused == 0);
	CHECK(swap_writes == 0);
	prot = pte_prot(vm, BASE);
	CHECK(prot == HAL_SPACE_READ);
	prot = pte_prot(other, BASE);
	CHECK(prot == HAL_SPACE_READ);
}

/*
 * The first store into a write-only private file mapping makes a private
 * copy that takes the store.
 */
static void
run_file_first_store(
	void)
{
	struct vmspace *vm;
	struct vm_region *region;
	struct vm_page *page;
	unsigned char *source;
	unsigned char *copy;
	uint32_t prot;
	int error;

	vm = space_new();
	source = frame_new();
	source[0] = 0x5a;
	source[PAGE_SIZE - 1] = 0xa5;
	file_page.owner = &file_object;
	file_page.pmem.paddr = (hal_physaddr_t)(uintptr_t)source;
	file_page.pmem.size = PAGE_SIZE;

	error = vmspace_map_file(vm, BASE, PAGE_SIZE, HAL_SPACE_WRITE, &fake_file, 0, BASE, PAGE_SIZE, &region);
	CHECK(error == 0);
	CHECK((region->flags & VM_REGION_PRIVATE_OBJECT) != 0);

	error = vmspace_fault(vm, BASE, HAL_SPACE_WRITE);
	printf("first store -> %d\n", error);
	fflush(NULL);
	CHECK(error == 0);
	CHECK(zero_refused == 0);
	prot = pte_prot(vm, BASE);
	CHECK(prot == HAL_SPACE_WRITE);
	page = page_of(vm, BASE);
	CHECK(page->object_page == NULL);
	CHECK(page->private_page != NULL);
	CHECK((page->flags & VM_MAPPING_COW) == 0);
	copy = hal_pmem_to_kernel(page->private_page->pmem.paddr);
	CHECK(copy[0] == 0x5a && copy[PAGE_SIZE - 1] == 0xa5);
	CHECK(file_page.mappings == NULL);
}

/*
 * Ordinary readable protections reach the HAL as they did: mprotect of two
 * resident pages, revocation and fork.
 */
static void
run_usual_protections(
	void)
{
	struct vmspace *vm;
	int error;

	vm = space_new();
	(void)map_private(vm, BASE, 2, HAL_SPACE_READ | HAL_SPACE_WRITE);
	fault(vm, BASE, HAL_SPACE_WRITE);
	fault(vm, BASE + PAGE_SIZE, HAL_SPACE_WRITE);

	/* Each change is one run over both pages. */
	log_start();
	error = vmspace_protect(vm, BASE, 2 * PAGE_SIZE, HAL_SPACE_READ);
	CHECK(error == 0);
	CHECK(call_count == 1);
	log_expect(0, CALL_PROT, vm->space, BASE, 2 * PAGE_SIZE, HAL_SPACE_READ);

	log_start();
	error = vmspace_protect(vm, BASE, 2 * PAGE_SIZE, HAL_SPACE_READ | HAL_SPACE_EXEC);
	CHECK(error == 0);
	CHECK(call_count == 1);
	log_expect(0, CALL_PROT, vm->space, BASE, 2 * PAGE_SIZE, HAL_SPACE_READ | HAL_SPACE_EXEC);

	log_start();
	error = vmspace_protect(vm, BASE, 2 * PAGE_SIZE, HAL_SPACE_READ | HAL_SPACE_WRITE);
	CHECK(error == 0);
	CHECK(call_count == 1);
	log_expect(0, CALL_PROT, vm->space, BASE, 2 * PAGE_SIZE, HAL_SPACE_READ | HAL_SPACE_WRITE);
	recording = 0;

	/* A revocation asks the entry without write, then unmaps it. */
	usual_revoke(HAL_SPACE_READ | HAL_SPACE_WRITE, HAL_SPACE_READ);
	usual_revoke(HAL_SPACE_READ, HAL_SPACE_READ);
	usual_revoke(HAL_SPACE_READ | HAL_SPACE_EXEC, HAL_SPACE_READ | HAL_SPACE_EXEC);

	/* A fork makes the parent read-only and maps the child the same. */
	usual_fork(HAL_SPACE_READ | HAL_SPACE_WRITE, HAL_SPACE_READ);
	usual_fork(HAL_SPACE_READ, HAL_SPACE_READ);
	usual_fork(HAL_SPACE_READ | HAL_SPACE_EXEC, HAL_SPACE_READ | HAL_SPACE_EXEC);
}

/* Revokes one page of a shared region with prot and checks the calls. */
static void
usual_revoke(
	uint32_t prot,
	uint32_t readonly)
{
	struct vmspace *vm;
	struct vm_object_page *object_page;
	uint32_t observed;
	int error;

	vm = space_new();
	(void)map_shared(vm, BASE, 1, prot);
	object_page = object_page_new();
	(void)shared_page(vm, BASE, object_page, prot, VM_MAPPING_MAPPED);
	object_page->flags = VM_OBJECT_PAGE_BUSY;

	log_start();
	observed = 0;
	error = vmspace_object_page_revoke(object_page, &observed);
	CHECK(error == 0);
	CHECK(call_count == 2);
	log_expect(0, CALL_QUERY, vm->space, BASE, PAGE_SIZE, readonly);
	log_expect(1, CALL_UNMAP, vm->space, BASE, PAGE_SIZE, 0);
	recording = 0;
}

/* Forks two written private pages after a protection change and checks the calls. */
static void
usual_fork(
	uint32_t protect,
	uint32_t expected)
{
	struct vmspace *vm;
	struct vmspace *child;
	int error;

	vm = space_new();
	(void)map_private(vm, BASE, 2, HAL_SPACE_READ | HAL_SPACE_WRITE);
	fault(vm, BASE, HAL_SPACE_WRITE);
	fault(vm, BASE + PAGE_SIZE, HAL_SPACE_WRITE);
	error = vmspace_protect(vm, BASE, 2 * PAGE_SIZE, protect);
	CHECK(error == 0);

	log_start();
	error = vmspace_fork(vm, &child);
	CHECK(error == 0);
	CHECK(call_count == 3);
	log_expect(0, CALL_PROT, vm->space, BASE, 2 * PAGE_SIZE, expected);
	log_expect(1, CALL_MAP, child->space, BASE + PAGE_SIZE, PAGE_SIZE, expected);
	log_expect(2, CALL_MAP, child->space, BASE, PAGE_SIZE, expected);
	recording = 0;
}

/*
 * Two write-only pages, the first written, the second then made read-only:
 * the address space a fork starts from in the next two cases.
 */
static struct vmspace *
fork_scenario(
	void)
{
	struct vmspace *vm;
	int error;

	vm = space_new();
	(void)map_private(vm, BASE, 2, HAL_SPACE_WRITE);
	fault(vm, BASE, HAL_SPACE_WRITE);
	error = vmspace_protect(vm, BASE + PAGE_SIZE, PAGE_SIZE, HAL_SPACE_READ);
	CHECK(error == 0);

	return vm;
}

/*
 * The whole sequence a program can make, with the real fork: whatever the
 * fork reports, making both pages write-only again succeeds.
 */
static void
run_fork_then_protect(
	void)
{
	struct vmspace *vm;
	struct vmspace *child;
	struct vm_page *page;
	int forked;
	int marked;
	int error;

	vm = fork_scenario();
	child = NULL;
	forked = vmspace_fork(vm, &child);
	page = page_of(vm, BASE);
	marked = 0;
	if ((page->flags & VM_MAPPING_COW) != 0)
		marked = 1;
	printf("fork -> %d, first page marked copy-on-write: %d, protections with no right asked: %u\n",
	    forked, marked, zero_refused);
	fflush(NULL);

	error = vmspace_protect(vm, BASE, 2 * PAGE_SIZE, HAL_SPACE_WRITE);
	CHECK(error == 0);
	CHECK(zero_refused == 0);
}

/*
 * The same sequence when the child's map fails for memory: the fork reports
 * ENOMEM and leaves the parent's page marked, and making both pages
 * write-only again succeeds with the marked page readable.
 */
static void
run_failed_fork_then_protect(
	void)
{
	struct vmspace *vm;
	struct vmspace *child;
	struct vm_page *page;
	uint32_t prot;
	int forked;
	int marked;
	int error;

	vm = fork_scenario();
	child = NULL;
	only_space_maps = vm->space;
	forked = vmspace_fork(vm, &child);
	only_space_maps = NULL;
	page = page_of(vm, BASE);
	marked = 0;
	if ((page->flags & VM_MAPPING_COW) != 0)
		marked = 1;
	printf("fork -> %d, first page marked copy-on-write: %d, protections with no right asked: %u\n",
	    forked, marked, zero_refused);
	fflush(NULL);
	CHECK(forked == ENOMEM);
	CHECK((page->flags & VM_MAPPING_COW) != 0);

	error = vmspace_protect(vm, BASE, 2 * PAGE_SIZE, HAL_SPACE_WRITE);
	CHECK(error == 0);
	CHECK(zero_refused == 0);
	prot = pte_prot(vm, BASE);
	CHECK(prot == HAL_SPACE_READ);
}

/* Finds the entry of one page of a space. */
static struct fake_pte *
pte_find(
	hal_space_t space,
	uintptr_t address)
{
	unsigned index;

	for (index = 0; index < PTE_COUNT; index++) {
		if (ptes[index].space == space && ptes[index].address == address)
			return &ptes[index];
	}

	return NULL;
}

/* Takes a free entry for one page of a space. */
static struct fake_pte *
pte_add(
	hal_space_t space,
	uintptr_t address)
{
	unsigned index;

	for (index = 0; index < PTE_COUNT; index++) {
		if (ptes[index].space == NULL)
			break;
	}

	CHECK(index < PTE_COUNT);
	ptes[index].space = space;
	ptes[index].address = address;
	return &ptes[index];
}

/* Notes one call while recording is on. */
static void
call_record(
	enum hal_call call,
	hal_space_t space,
	void *address,
	size_t size,
	uint32_t prot)
{
	if (!recording)
		return;
	CHECK(call_count < LOG_COUNT);
	calls[call_count].call = call;
	calls[call_count].space = space;
	calls[call_count].address = (uintptr_t)address;
	calls[call_count].size = size;
	calls[call_count].prot = prot;
	call_count++;
}

/* Allocates one zeroed, page-aligned host page. */
static void *
frame_new(
	void)
{
	void *frame;

	frame = aligned_alloc(PAGE_SIZE, PAGE_SIZE);
	CHECK(frame != NULL);
	kern_memset(frame, 0, PAGE_SIZE);
	return frame;
}

/* Makes an empty address space. */
static struct vmspace *
space_new(
	void)
{
	struct vmspace *vm;

	vm = vmspace_create();
	CHECK(vm != NULL);
	return vm;
}

/* Maps private anonymous pages. */
static struct vm_region *
map_private(
	struct vmspace *vm,
	uintptr_t start,
	size_t pages,
	uint32_t prot)
{
	struct vm_region *region;
	int error;

	error = vmspace_map_anon_fixed(vm, start, pages * PAGE_SIZE, prot, 0, &region);
	CHECK(error == 0);
	return region;
}

/* Maps shared anonymous pages. */
static struct vm_region *
map_shared(
	struct vmspace *vm,
	uintptr_t start,
	size_t pages,
	uint32_t prot)
{
	struct vm_region *region;
	int error;

	error = vmspace_map_anon_fixed(vm, start, pages * PAGE_SIZE, prot, 1, &region);
	CHECK(error == 0);
	return region;
}

/*
 * Maps the first bytes of the file privately at BASE, with the page they end
 * in as the whole mapping.
 */
static struct vmspace *
tail_new(
	uint32_t prot)
{
	struct vmspace *vm;
	struct vm_region *region;
	int error;

	vm = space_new();
	error = vmspace_map_file(vm, BASE, PAGE_SIZE, prot, &fake_file, 0, BASE, TAIL_BYTES, &region);
	CHECK(error == 0);
	CHECK(region->backing == VM_BACKING_FILE);
	return vm;
}

/* Stores one byte as a program does, through the page tables. */
static void
user_store(
	struct vmspace *vm,
	uintptr_t address,
	unsigned char value)
{
	struct fake_pte *pte;
	uintptr_t start;
	unsigned char *frame;

	/* Faults unless the entry lets the store through. */
	start = address & ~(uintptr_t)(PAGE_SIZE - 1U);
	pte = pte_find(vm->space, start);
	if (pte == NULL || (pte->prot & HAL_SPACE_WRITE) == 0)
		fault(vm, start, HAL_SPACE_WRITE);
	pte = pte_find(vm->space, start);
	CHECK(pte != NULL);
	CHECK((pte->prot & HAL_SPACE_WRITE) != 0);

	/* The processor notes the store in the entry alone. */
	frame = hal_pmem_to_kernel(pte->paddr);
	frame[address - start] = value;
	pte->flags |= HAL_SPACE_PAGE_ACCESSED | HAL_SPACE_PAGE_DIRTY;
}

/* Loads one byte as a program does. */
static unsigned char
user_load(
	struct vmspace *vm,
	uintptr_t address)
{
	struct fake_pte *pte;
	uintptr_t start;
	unsigned char *frame;

	/* Faults when nothing is mapped. */
	start = address & ~(uintptr_t)(PAGE_SIZE - 1U);
	pte = pte_find(vm->space, start);
	if (pte == NULL)
		fault(vm, start, HAL_SPACE_READ);
	pte = pte_find(vm->space, start);
	CHECK(pte != NULL);
	frame = hal_pmem_to_kernel(pte->paddr);
	pte->flags |= HAL_SPACE_PAGE_ACCESSED;
	return frame[address - start];
}

/* Reclaims until nothing is left that can be. */
static void
reclaim_all(
	void)
{
	unsigned round;
	int error;

	error = 0;
	for (round = 0; round < 16 && error == 0; round++)
		error = vm_reclaim_private_one(NULL);
	CHECK(error == EAGAIN);
}

/* Forks an address space, which must succeed. */
static struct vmspace *
tail_fork(
	struct vmspace *vm)
{
	struct vmspace *child;
	int error;

	child = NULL;
	error = vmspace_fork(vm, &child);
	CHECK(error == 0);
	CHECK(child != NULL);
	return child;
}

/*
 * The parent stores and forks, and its mapping goes: the child still reads
 * the store after a reclaim.
 */
static void
run_tail_parent_unmaps(
	void)
{
	struct vmspace *vm;
	struct vmspace *child;
	unsigned char value;
	int error;

	vm = tail_new(HAL_SPACE_READ | HAL_SPACE_WRITE);
	user_store(vm, BASE + 8, 0x77);
	child = tail_fork(vm);
	error = vmspace_unmap(vm, BASE, PAGE_SIZE);
	CHECK(error == 0);

	reclaim_all();
	value = user_load(child, BASE + 8);
	CHECK(value == 0x77);
	value = user_load(child, BASE + 9);
	CHECK(value == FILE_BYTE);
	CHECK(file_reads == 1);
}

/*
 * The parent stores, forks and stores again, which gives it a copy: the
 * child still reads the first store after a reclaim, and the parent its own.
 */
static void
run_tail_parent_stores(
	void)
{
	struct vmspace *vm;
	struct vmspace *child;
	unsigned char value;

	vm = tail_new(HAL_SPACE_READ | HAL_SPACE_WRITE);
	user_store(vm, BASE + 8, 0x77);
	child = tail_fork(vm);
	user_store(vm, BASE + 8, 0x78);

	reclaim_all();
	value = user_load(child, BASE + 8);
	CHECK(value == 0x77);
	value = user_load(vm, BASE + 8);
	CHECK(value == 0x78);
	CHECK(file_reads == 1);
}

/* The child stores after the fork: both keep what they stored after a reclaim. */
static void
run_tail_child_stores(
	void)
{
	struct vmspace *vm;
	struct vmspace *child;
	unsigned char value;

	vm = tail_new(HAL_SPACE_READ | HAL_SPACE_WRITE);
	user_store(vm, BASE + 8, 0x77);
	child = tail_fork(vm);
	user_store(child, BASE + 8, 0x79);

	reclaim_all();
	value = user_load(child, BASE + 8);
	CHECK(value == 0x79);
	value = user_load(vm, BASE + 8);
	CHECK(value == 0x77);
	CHECK(file_reads == 1);
}

/*
 * A stored page loses every access and gets it back, which makes its entry
 * anew: the store survives a reclaim before and after the access comes back.
 */
static void
run_tail_no_access(
	void)
{
	struct vmspace *vm;
	unsigned char value;
	int error;

	vm = tail_new(HAL_SPACE_READ | HAL_SPACE_WRITE);
	user_store(vm, BASE + 8, 0x77);
	error = vmspace_protect(vm, BASE, PAGE_SIZE, 0);
	CHECK(error == 0);
	error = vmspace_protect(vm, BASE, PAGE_SIZE, HAL_SPACE_READ | HAL_SPACE_WRITE);
	CHECK(error == 0);
	reclaim_all();
	value = user_load(vm, BASE + 8);
	CHECK(value == 0x77);

	/* Reclaimed while nothing may touch it. */
	error = vmspace_protect(vm, BASE, PAGE_SIZE, 0);
	CHECK(error == 0);
	reclaim_all();
	error = vmspace_protect(vm, BASE, PAGE_SIZE, HAL_SPACE_READ);
	CHECK(error == 0);
	value = user_load(vm, BASE + 8);
	CHECK(value == 0x77);
	CHECK(file_reads == 1);
}

/* The swap write of a stored page fails, and the next reclaim writes it again. */
static void
run_tail_swap_fails(
	void)
{
	struct vmspace *vm;
	unsigned char value;
	int error;

	vm = tail_new(HAL_SPACE_READ | HAL_SPACE_WRITE);
	user_store(vm, BASE + 8, 0x77);
	swap_write_error = EIO;
	error = vm_reclaim_private_one(NULL);
	CHECK(error == EIO);
	swap_write_error = 0;

	reclaim_all();
	value = user_load(vm, BASE + 8);
	CHECK(value == 0x77);
	CHECK(swap_writes == 2);
	CHECK(file_reads == 1);
}

/* With no swap at all a stored page stays, however often reclaim comes by. */
static void
run_tail_no_swap(
	void)
{
	struct vmspace *vm;
	unsigned round;
	unsigned char value;
	int error;

	swap_absent = 1;
	vm = tail_new(HAL_SPACE_READ | HAL_SPACE_WRITE);
	user_store(vm, BASE + 8, 0x77);
	for (round = 0; round < 4; round++) {
		error = vm_reclaim_private_one(NULL);
		CHECK(error == EAGAIN);
	}

	value = user_load(vm, BASE + 8);
	CHECK(value == 0x77);
	CHECK(file_reads == 1);
}

/*
 * A page first read through a read-only mapping is made writable, stored
 * into, and loses the entry that noted the store.  The mapping of one page
 * is changed as a run, a large one page by page.
 */
static void
tail_made_writable(
	size_t pages)
{
	struct vmspace *vm;
	struct vm_region *region;
	unsigned char value;
	int error;

	vm = space_new();
	error = vmspace_map_file(vm, BASE, pages * PAGE_SIZE, HAL_SPACE_READ, &fake_file, 0, BASE, TAIL_BYTES, &region);
	CHECK(error == 0);
	value = user_load(vm, BASE + 8);
	CHECK(value == FILE_BYTE);
	error = vmspace_protect(vm, BASE, pages * PAGE_SIZE, HAL_SPACE_READ | HAL_SPACE_WRITE);
	CHECK(error == 0);
	user_store(vm, BASE + 8, 0x77);
	swap_write_error = EIO;
	error = vm_reclaim_private_one(NULL);
	CHECK(error == EIO);
	swap_write_error = 0;

	reclaim_all();
	value = user_load(vm, BASE + 8);
	CHECK(value == 0x77);
	CHECK(file_reads == 1);
}

/* Runs the case over a mapping whose pages an mprotect changes as a run. */
static void
run_tail_made_writable_small(
	void)
{
	tail_made_writable(1);
}

/* Runs the case over a mapping whose pages an mprotect changes one by one. */
static void
run_tail_made_writable_large(
	void)
{
	tail_made_writable(65);
}

/*
 * A page no store could reach is dropped, and read from the file again, by
 * both sides of a fork: whatever read-only protection it takes, and also when
 * one side may store into its copy-on-write mapping but has not.
 */
static void
run_tail_read_only(
	void)
{
	struct vmspace *vm;
	struct vmspace *child;
	unsigned char value;
	int error;

	vm = tail_new(HAL_SPACE_READ);
	value = user_load(vm, BASE + 8);
	CHECK(value == FILE_BYTE);
	error = vmspace_protect(vm, BASE, PAGE_SIZE, HAL_SPACE_READ | HAL_SPACE_EXEC);
	CHECK(error == 0);
	child = tail_fork(vm);
	error = vmspace_protect(child, BASE, PAGE_SIZE, HAL_SPACE_READ | HAL_SPACE_WRITE);
	CHECK(error == 0);
	reclaim_all();
	CHECK(swap_writes == 0);
	CHECK(file_reads == 1);

	value = user_load(vm, BASE + 8);
	CHECK(value == FILE_BYTE);
	value = user_load(child, BASE + 8);
	CHECK(value == FILE_BYTE);
	CHECK(file_reads == 3);
}

/*
 * A locked resident page does not stop munmap(): the whole range goes, the
 * page's translation with it.
 */
static void
run_unmap_wired(
	void)
{
	struct vmspace *vm;
	struct vm_region *region;
	struct vm_page *page;
	struct fake_pte *pte;
	int error;

	vm = space_new();
	(void)map_private(vm, BASE, 2, HAL_SPACE_READ | HAL_SPACE_WRITE);
	fault(vm, BASE, HAL_SPACE_WRITE);
	error = vmspace_lock(vm, BASE, PAGE_SIZE, 1);
	CHECK(error == 0);
	page = page_of(vm, BASE);
	CHECK(page->wire_count == 1);

	error = vmspace_unmap(vm, BASE, 2 * PAGE_SIZE);
	printf("munmap -> %d\n", error);
	fflush(NULL);
	CHECK(error == 0);
	region = vmspace_find_region_locked(vm, BASE, 1);
	CHECK(region == NULL);
	pte = pte_find(vm->space, BASE);
	CHECK(pte == NULL);
	CHECK(vm->lock_table.count == 0);
}

/*
 * A locked resident page does not stop a fixed mapping over it: the new
 * region replaces the old one, and it is not locked.
 */
static void
run_fixed_over_wired(
	void)
{
	struct vmspace *vm;
	struct vm_region *region;
	struct vm_page *page;
	struct fake_pte *pte;
	int error;

	vm = space_new();
	(void)map_private(vm, BASE, 2, HAL_SPACE_READ | HAL_SPACE_WRITE);
	fault(vm, BASE, HAL_SPACE_WRITE);
	error = vmspace_lock(vm, BASE, PAGE_SIZE, 1);
	CHECK(error == 0);
	page = page_of(vm, BASE);
	CHECK(page->wire_count == 1);

	error = vmspace_map_anon_fixed(vm, BASE, 2 * PAGE_SIZE, HAL_SPACE_READ, 0, &region);
	printf("MAP_FIXED -> %d\n", error);
	fflush(NULL);
	CHECK(error == 0);
	CHECK(region->prot == HAL_SPACE_READ);
	page = vmspace_find_page(region, BASE);
	CHECK(page == NULL);
	pte = pte_find(vm->space, BASE);
	CHECK(pte == NULL);
	CHECK(vm->lock_table.count == 0);
}

/*
 * A protection change over one page of a shared anonymous mapping leaves
 * every page of it the one the other address space sees, in a child forked
 * from the cut mapping as well, and so does putting the protection back.
 */
static void
run_shared_split_protect(
	void)
{
	struct vmspace *vm;
	struct vmspace *whole;
	struct vmspace *child;
	struct vm_region *region;
	unsigned char value;
	size_t index;
	size_t cut;
	int error;

	for (index = 0; index < sizeof(shared_cuts) / sizeof(shared_cuts[0]); index++) {
		/* Cuts the mapping before anything in it was touched. */
		cut = shared_cuts[index];
		vm = shared_pair(&whole);
		error = vmspace_protect(vm, BASE + cut * PAGE_SIZE, PAGE_SIZE, HAL_SPACE_READ);
		CHECK(error == 0);
		region = region_of(vm, BASE + cut * PAGE_SIZE);
		CHECK(region->size == PAGE_SIZE);

		/* A child of the cut mapping and the mapping itself see the object's pages. */
		child = tail_fork(vm);
		shared_expect(child, SHARED_PAGES, 0);
		shared_expect(vm, SHARED_PAGES, 0);

		/* A store after the cut reaches the other address space. */
		if (cut + 1U < SHARED_PAGES) {
			user_store(vm, BASE + (SHARED_PAGES - 1U) * PAGE_SIZE, 0x77);
			value = user_load(whole, BASE + (SHARED_PAGES - 1U) * PAGE_SIZE);
			CHECK(value == 0x77);
			user_store(whole, BASE + (SHARED_PAGES - 1U) * PAGE_SIZE, (unsigned char)SHARED_PAGES);
		}

		/* The old protection makes the mapping one region again. */
		error = vmspace_protect(vm, BASE + cut * PAGE_SIZE, PAGE_SIZE, HAL_SPACE_READ | HAL_SPACE_WRITE);
		CHECK(error == 0);
		region = region_of(vm, BASE);
		CHECK(region->start == BASE);
		CHECK(region->size == SHARED_PAGES * PAGE_SIZE);
		shared_expect(vm, SHARED_PAGES, 0);
		child = tail_fork(vm);
		shared_expect(child, SHARED_PAGES, 0);
	}
}

/*
 * A cut leaves each address of a shared anonymous mapping the name it had for
 * the locks processes share: the one the mapping had before and the one the
 * whole mapping of another process has, and no other address's.  Joining the
 * parts again keeps the names too.
 */
static void
run_shared_split_key(
	void)
{
	struct vmspace *vm;
	struct vmspace *whole;
	struct vm_region *region;
	uintptr_t before[SHARED_PAGES];
	uintptr_t key;
	size_t index;
	size_t page;
	size_t other;
	size_t cut;
	int error;

	for (index = 0; index < sizeof(shared_cuts) / sizeof(shared_cuts[0]); index++) {
		/* Notes the names before the cut. */
		cut = shared_cuts[index];
		vm = shared_pair(&whole);
		for (page = 0; page < SHARED_PAGES; page++)
			before[page] = shared_key(vm, page);

		/* Cuts one page out and compares every name. */
		error = vmspace_protect(vm, BASE + cut * PAGE_SIZE, PAGE_SIZE, HAL_SPACE_READ);
		CHECK(error == 0);
		for (page = 0; page < SHARED_PAGES; page++) {
			key = shared_key(vm, page);
			printf("cut %u page %u: %lx, was %lx\n", (unsigned)cut, (unsigned)page, (unsigned long)key, (unsigned long)before[page]);
			fflush(NULL);
			CHECK(key == before[page]);
			CHECK(key == shared_key(whole, page));
			for (other = 0; other < page; other++)
				CHECK(key != shared_key(vm, other));
		}

		/* Joins the parts and compares again. */
		error = vmspace_protect(vm, BASE + cut * PAGE_SIZE, PAGE_SIZE, HAL_SPACE_READ | HAL_SPACE_WRITE);
		CHECK(error == 0);
		region = region_of(vm, BASE);
		CHECK(region->size == SHARED_PAGES * PAGE_SIZE);
		CHECK(region->file_offset == 0);
		for (page = 0; page < SHARED_PAGES; page++)
			CHECK(shared_key(vm, page) == before[page]);
	}
}

/* Reports the place in the anonymous object that names a page of the mapping at BASE. */
static uintptr_t
shared_key(
	struct vmspace *vm,
	size_t index)
{
	struct vm_object *object;
	uintptr_t offset;
	int error;

	error = vmspace_shared_mapping_key(vm, BASE + index * PAGE_SIZE, sizeof(int), &object, &offset);
	CHECK(error == 0);
	CHECK(object == &anonymous_object);
	return offset;
}

/* An unmap of one page of a shared anonymous mapping leaves the others as they were. */
static void
run_shared_split_unmap(
	void)
{
	struct vmspace *vm;
	struct vmspace *whole;
	size_t index;
	int error;

	for (index = 0; index < sizeof(shared_cuts) / sizeof(shared_cuts[0]); index++) {
		vm = shared_pair(&whole);
		error = vmspace_unmap(vm, BASE + shared_cuts[index] * PAGE_SIZE, PAGE_SIZE);
		CHECK(error == 0);
		shared_expect(vm, shared_cuts[index], 0);
	}
}

/* A fixed mapping over one page of a shared anonymous mapping leaves the others as they were. */
static void
run_shared_split_fixed(
	void)
{
	struct vmspace *vm;
	struct vmspace *whole;
	unsigned char value;
	size_t index;

	for (index = 0; index < sizeof(shared_cuts) / sizeof(shared_cuts[0]); index++) {
		vm = shared_pair(&whole);
		(void)map_private(vm, BASE + shared_cuts[index] * PAGE_SIZE, 1, HAL_SPACE_READ | HAL_SPACE_WRITE);
		shared_expect(vm, shared_cuts[index], 0);
		value = user_load(vm, BASE + shared_cuts[index] * PAGE_SIZE);
		CHECK(value == 0);
	}
}

/* A shared file mapping that starts inside the file keeps its offsets over a cut as well. */
static void
run_shared_split_file(
	void)
{
	struct vmspace *vm;
	struct vm_region *region;
	struct vm_object_page *page;
	unsigned char *frame;
	size_t index;
	int error;

	/* Gives each page the file has behind the mapping its byte. */
	for (index = 0; index < SHARED_PAGES; index++) {
		page = object_page_at(&file_object, (off_t)((index + 1U) * PAGE_SIZE));
		frame = hal_pmem_to_kernel(page->pmem.paddr);
		frame[0] = (unsigned char)(index + 1U);
	}

	/* Cuts a new mapping at each place in turn. */
	for (index = 0; index < sizeof(shared_cuts) / sizeof(shared_cuts[0]); index++) {
		vm = space_new();
		error = vmspace_map_file_shared(vm, BASE, SHARED_PAGES * PAGE_SIZE, HAL_SPACE_READ, &fake_file,
		    (off_t)PAGE_SIZE, SHARED_PAGES * PAGE_SIZE, &region);
		CHECK(error == 0);
		error = vmspace_unmap(vm, BASE + shared_cuts[index] * PAGE_SIZE, PAGE_SIZE);
		CHECK(error == 0);
		shared_expect(vm, shared_cuts[index], (off_t)PAGE_SIZE);
	}
}

/*
 * A private mapping of a file with no object, which reads each page from the
 * file by itself, keeps the place and the end of its data over a cut.  It
 * starts inside the file, and its data ends inside its last page.
 */
static void
run_file_split_uncached(
	void)
{
	struct vmspace *vm;
	struct vm_region *region;
	unsigned char value;
	size_t data_size;
	size_t index;
	size_t page;
	size_t cut;
	int error;

	file_uncached = 1;
	data_size = (SHARED_PAGES - 1U) * PAGE_SIZE + TAIL_BYTES;
	for (index = 0; index < sizeof(shared_cuts) / sizeof(shared_cuts[0]); index++) {
		/* Cuts a new mapping before anything in it was touched. */
		cut = shared_cuts[index];
		vm = space_new();
		error = vmspace_map_file(vm, BASE, SHARED_PAGES * PAGE_SIZE, HAL_SPACE_READ, &fake_file,
		    (off_t)PAGE_SIZE, BASE, data_size, &region);
		CHECK(error == 0);
		CHECK(region->object == NULL);
		error = vmspace_unmap(vm, BASE + cut * PAGE_SIZE, PAGE_SIZE);
		CHECK(error == 0);

		/* The part after the cut starts at its own place in the file. */
		if (cut + 1U < SHARED_PAGES) {
			region = region_of(vm, BASE + (cut + 1U) * PAGE_SIZE);
			CHECK(region->start == BASE + (cut + 1U) * PAGE_SIZE);
			CHECK(region->file_offset == (off_t)((cut + 2U) * PAGE_SIZE));
		}

		/* Each page left holds the file's page of its place. */
		for (page = 0; page < SHARED_PAGES; page++) {
			if (page == cut)
				continue;
			value = user_load(vm, BASE + page * PAGE_SIZE);
			printf("page %u reads %u\n", (unsigned)page, (unsigned)value);
			fflush(NULL);
			CHECK(value == page + 1U);
		}

		/* The data still ends inside the last page, with zeroes after it. */
		if (cut + 1U < SHARED_PAGES) {
			value = user_load(vm, BASE + data_size - 1U);
			CHECK(value == SHARED_PAGES);
			value = user_load(vm, BASE + data_size);
			CHECK(value == 0);
		}
	}
}

/*
 * Two neighbours that map places of one object that do not follow each other
 * stay two regions.  No call makes such a pair, so the case moves the second
 * one's place by hand.
 */
static void
run_shared_merge_offset(
	void)
{
	struct vmspace *vm;
	struct vm_region *region;
	unsigned char value;
	int error;

	/* Cuts two pages apart, and lets the second be the object's third. */
	vm = space_new();
	(void)map_shared(vm, BASE, 2, HAL_SPACE_READ | HAL_SPACE_WRITE);
	error = vmspace_protect(vm, BASE + PAGE_SIZE, PAGE_SIZE, HAL_SPACE_READ);
	CHECK(error == 0);
	region = region_of(vm, BASE + PAGE_SIZE);
	CHECK(region->start == BASE + PAGE_SIZE);
	region->file_offset = (off_t)(2 * PAGE_SIZE);
	*(unsigned char *)hal_pmem_to_kernel(object_page_at(&anonymous_object, (off_t)(2 * PAGE_SIZE))->pmem.paddr) = 0x33;

	/* The same protection does not join them. */
	error = vmspace_protect(vm, BASE + PAGE_SIZE, PAGE_SIZE, HAL_SPACE_READ | HAL_SPACE_WRITE);
	CHECK(error == 0);
	region = region_of(vm, BASE);
	CHECK(region->size == PAGE_SIZE);
	value = user_load(vm, BASE + PAGE_SIZE);
	CHECK(value == 0x33);
}

/*
 * An msync() over shared anonymous, shared file and private memory syncs the
 * file's part alone: the others have nothing but memory to hold their bytes,
 * and keep them.
 */
static void
run_shared_sync(
	void)
{
	static const int flags[] = { MS_SYNC, MS_ASYNC, MS_SYNC | MS_INVALIDATE, MS_ASYNC | MS_INVALIDATE };
	struct vmspace *vm;
	struct vm_region *region;
	unsigned char value;
	size_t index;
	int error;

	/* Maps two anonymous pages, two of the file's from its second on, and a private one. */
	vm = space_new();
	(void)map_shared(vm, BASE, 2, HAL_SPACE_READ | HAL_SPACE_WRITE);
	error = vmspace_map_file_shared(vm, BASE + 2 * PAGE_SIZE, 2 * PAGE_SIZE, HAL_SPACE_READ, &fake_file,
	    (off_t)PAGE_SIZE, 2 * PAGE_SIZE, &region);
	CHECK(error == 0);
	(void)map_private(vm, BASE + 4 * PAGE_SIZE, 1, HAL_SPACE_READ | HAL_SPACE_WRITE);
	user_store(vm, BASE, 0x11);
	user_store(vm, BASE + PAGE_SIZE, 0x22);
	user_store(vm, BASE + 4 * PAGE_SIZE, 0x33);

	/* Every form of the call reaches the file alone and keeps the memory. */
	for (index = 0; index < sizeof(flags) / sizeof(flags[0]); index++) {
		object_syncs = 0;
		error = vmspace_sync(vm, BASE, 5 * PAGE_SIZE, flags[index]);
		CHECK(error == 0);
		CHECK(object_syncs == 1);
		CHECK(object_sync_offset == (off_t)PAGE_SIZE);
		CHECK(object_sync_size == 2 * PAGE_SIZE);
		CHECK(object_sync_flags == flags[index]);
		value = user_load(vm, BASE);
		printf("flags %x: page 0 reads %x\n", (unsigned)flags[index], (unsigned)value);
		fflush(NULL);
		CHECK(value == 0x11);
		value = user_load(vm, BASE + PAGE_SIZE);
		CHECK(value == 0x22);
		value = user_load(vm, BASE + 4 * PAGE_SIZE);
		CHECK(value == 0x33);
	}

	/* The file's failure and a hole after the memory are still reported. */
	object_sync_error = EIO;
	error = vmspace_sync(vm, BASE, 5 * PAGE_SIZE, MS_SYNC);
	CHECK(error == EIO);
	object_sync_error = 0;
	error = vmspace_sync(vm, BASE, 6 * PAGE_SIZE, MS_SYNC);
	CHECK(error == ENOMEM);

	/* Aligned ranges outside the user address space fail with ENOMEM. */
	error = vmspace_sync(vm, 0, PAGE_SIZE, MS_SYNC);
	CHECK(error == ENOMEM);
	error = vmspace_sync(vm, (uintptr_t)1U << 50, PAGE_SIZE, MS_SYNC);
	CHECK(error == ENOMEM);
	error = vmspace_sync(vm, BASE, (size_t)1U << 50, MS_SYNC);
	CHECK(error == ENOMEM);

	/* Misaligned ranges, zero length, and bad flags fail with EINVAL. */
	error = vmspace_sync(vm, BASE + 1, PAGE_SIZE, MS_SYNC);
	CHECK(error == EINVAL);
	error = vmspace_sync(vm, BASE, 0, MS_SYNC);
	CHECK(error == EINVAL);
	error = vmspace_sync(vm, BASE, PAGE_SIZE + 1, MS_SYNC);
	CHECK(error == EINVAL);
	error = vmspace_sync(vm, BASE, PAGE_SIZE, 0);
	CHECK(error == EINVAL);
	error = vmspace_sync(vm, BASE, PAGE_SIZE, MS_ASYNC | MS_SYNC);
	CHECK(error == EINVAL);
}

/*
 * A read of a hole takes no storage and maps it without write; the first store
 * has the file system take the storage and then lets the entry take stores.
 */
static void
run_hole_read_then_store(
	void)
{
	struct vmspace *vm;
	struct vm_page *page;
	uint32_t prot;

	vm = hole_new(HAL_SPACE_READ | HAL_SPACE_WRITE);
	fault(vm, BASE, HAL_SPACE_READ);
	prot = pte_prot(vm, BASE);
	CHECK((prot & HAL_SPACE_WRITE) == 0);
	page = page_of(vm, BASE);
	CHECK((page->flags & VM_MAPPING_COW) != 0);
	CHECK(store_reserves == 0);

	/* The store changes the one entry and nothing else. */
	log_start();
	fault(vm, BASE, HAL_SPACE_WRITE);
	recording = 0;
	CHECK(store_reserves == 1);
	CHECK(call_count == 1);
	log_expect(0, CALL_PROT, vm->space, BASE, PAGE_SIZE, HAL_SPACE_READ | HAL_SPACE_WRITE);
	prot = pte_prot(vm, BASE);
	CHECK(prot == (HAL_SPACE_READ | HAL_SPACE_WRITE));
	CHECK((page->flags & VM_MAPPING_COW) == 0);
	store_clean_check();
}

/* A first access that stores has the storage taken before any entry is made. */
static void
run_hole_store_first(
	void)
{
	struct vmspace *vm;
	struct vm_page *page;
	uint32_t prot;

	vm = hole_new(HAL_SPACE_READ | HAL_SPACE_WRITE);
	reserve_hook = hook_expect_unmapped;
	fault(vm, BASE, HAL_SPACE_WRITE);
	CHECK(store_reserves == 1);
	prot = pte_prot(vm, BASE);
	CHECK(prot == (HAL_SPACE_READ | HAL_SPACE_WRITE));
	page = page_of(vm, BASE);
	CHECK((page->flags & VM_MAPPING_COW) == 0);
	store_clean_check();
}

/* A full file system fails the store and leaves the mapping; with room the same store passes. */
static void
run_hole_full(
	void)
{
	struct vmspace *vm;
	struct vm_page *page;
	uint32_t prot;
	int error;

	vm = hole_new(HAL_SPACE_READ | HAL_SPACE_WRITE);
	fault(vm, BASE, HAL_SPACE_READ);
	reserve_error = ENOSPC;

	/* A page already there stays without write. */
	error = vmspace_fault(vm, BASE, HAL_SPACE_WRITE);
	CHECK(error == ENOSPC);
	prot = pte_prot(vm, BASE);
	CHECK((prot & HAL_SPACE_WRITE) == 0);
	page = page_of(vm, BASE);
	CHECK((page->flags & VM_MAPPING_COW) != 0);

	/* A page that was not there is not mapped at all. */
	error = vmspace_fault(vm, BASE + PAGE_SIZE, HAL_SPACE_WRITE);
	CHECK(error == ENOSPC);
	page = page_of(vm, BASE + PAGE_SIZE);
	CHECK(page == NULL);
	store_clean_check();

	/* Room was made. */
	reserve_error = 0;
	fault(vm, BASE, HAL_SPACE_WRITE);
	fault(vm, BASE + PAGE_SIZE, HAL_SPACE_WRITE);
	prot = pte_prot(vm, BASE);
	CHECK((prot & HAL_SPACE_WRITE) != 0);
	prot = pte_prot(vm, BASE + PAGE_SIZE);
	CHECK((prot & HAL_SPACE_WRITE) != 0);
	store_clean_check();
}

/* A lack of memory in the reservation is waited out with nothing held. */
static void
run_hole_short_memory(
	void)
{
	struct vmspace *vm;
	uint32_t prot;

	/* A page that is not there yet. */
	vm = hole_new(HAL_SPACE_READ | HAL_SPACE_WRITE);
	reserve_shortage = 2;
	retry_waits_allowed = 2;
	fault(vm, BASE, HAL_SPACE_WRITE);
	CHECK(store_reserves == 3);
	prot = pte_prot(vm, BASE);
	CHECK((prot & HAL_SPACE_WRITE) != 0);
	store_clean_check();

	/* A page that is there without write. */
	fault(vm, BASE + PAGE_SIZE, HAL_SPACE_READ);
	reserve_shortage = 2;
	retry_waits_allowed = 2;
	fault(vm, BASE + PAGE_SIZE, HAL_SPACE_WRITE);
	CHECK(store_reserves == 6);
	prot = pte_prot(vm, BASE + PAGE_SIZE);
	CHECK((prot & HAL_SPACE_WRITE) != 0);
	store_clean_check();
}

/*
 * A hole read through a mapping that may not be written, its neighbour with it,
 * stays without write when mprotect() adds write, until it is stored into.
 */
static void
run_hole_made_writable(
	void)
{
	struct vmspace *vm;
	struct vm_page *page;
	uint32_t prot;
	size_t index;
	int error;

	vm = hole_new(HAL_SPACE_READ);
	pages_resident = 1;
	fault(vm, BASE, HAL_SPACE_READ);
	for (index = 0; index < 2; index++) {
		page = page_of(vm, BASE + index * PAGE_SIZE);
		CHECK(page != NULL);
		CHECK((page->flags & VM_MAPPING_COW) != 0);
	}

	error = vmspace_protect(vm, BASE, 2 * PAGE_SIZE, HAL_SPACE_READ | HAL_SPACE_WRITE);
	CHECK(error == 0);
	for (index = 0; index < 2; index++) {
		prot = pte_prot(vm, BASE + index * PAGE_SIZE);
		CHECK((prot & HAL_SPACE_WRITE) == 0);
	}

	CHECK(store_reserves == 0);

	/* Each page takes its storage at its own first store. */
	for (index = 0; index < 2; index++) {
		fault(vm, BASE + index * PAGE_SIZE, HAL_SPACE_WRITE);
		CHECK(store_reserves == index + 1U);
		prot = pte_prot(vm, BASE + index * PAGE_SIZE);
		CHECK((prot & HAL_SPACE_WRITE) != 0);
	}

	store_clean_check();
}

/* A munmap() while the storage is taken does not wait for the fault, which then fails. */
static void
run_hole_unmap_meanwhile(
	void)
{
	struct vmspace *vm;
	int error;

	/* A page that is not there yet. */
	vm = hole_new(HAL_SPACE_READ | HAL_SPACE_WRITE);
	reserve_hook = hook_unmap_hole;
	error = vmspace_fault(vm, BASE, HAL_SPACE_WRITE);
	CHECK(error == EFAULT);
	CHECK(store_reserves == 1);
	CHECK(target_takes == 1);
	store_clean_check();

	/* A page that is there without write. */
	reserve_hook = NULL;
	vm = hole_new(HAL_SPACE_READ | HAL_SPACE_WRITE);
	fault(vm, BASE, HAL_SPACE_READ);
	reserve_hook = hook_unmap_hole;
	error = vmspace_fault(vm, BASE, HAL_SPACE_WRITE);
	CHECK(error == EFAULT);
	CHECK(store_reserves == 2);
	CHECK(target_takes == 2);
	store_clean_check();
}

/* An mprotect() while the storage is taken does not wait for the fault, which then fails. */
static void
run_hole_protect_meanwhile(
	void)
{
	struct vmspace *vm;
	uint32_t prot;
	int error;

	/* A page that is not there yet. */
	vm = hole_new(HAL_SPACE_READ | HAL_SPACE_WRITE);
	reserve_hook = hook_protect_hole;
	error = vmspace_fault(vm, BASE, HAL_SPACE_WRITE);
	CHECK(error == EFAULT);
	CHECK(store_reserves == 1);
	CHECK(target_takes == 1);
	store_clean_check();

	/* A page that is there without write. */
	reserve_hook = NULL;
	vm = hole_new(HAL_SPACE_READ | HAL_SPACE_WRITE);
	fault(vm, BASE, HAL_SPACE_READ);
	reserve_hook = hook_protect_hole;
	error = vmspace_fault(vm, BASE, HAL_SPACE_WRITE);
	CHECK(error == EFAULT);
	CHECK(store_reserves == 2);
	CHECK(target_takes == 2);
	prot = pte_prot(vm, BASE);
	CHECK((prot & HAL_SPACE_WRITE) == 0);
	store_clean_check();
}

/*
 * A store into a present page under a write-back or a transaction waits it
 * out first, and no entry takes a store while it waits.
 */
static void
run_hole_busy(
	void)
{
	struct vmspace *vm;
	struct vm_object_page *second;
	uint32_t prot;

	vm = hole_new(HAL_SPACE_READ | HAL_SPACE_WRITE);
	fault(vm, BASE, HAL_SPACE_READ);
	fault(vm, BASE + PAGE_SIZE, HAL_SPACE_READ);
	object_fault_hook = hook_finish_page;

	/* A page that has its storage but is under write-back. */
	hole_pages[0] = 0;
	file_page.flags |= VM_OBJECT_PAGE_WRITEBACK;
	fault(vm, BASE, HAL_SPACE_WRITE);
	CHECK(page_waits == 1);
	CHECK(store_reserves == 0);
	prot = pte_prot(vm, BASE);
	CHECK((prot & HAL_SPACE_WRITE) != 0);

	/* A hole whose page a transaction holds. */
	second = object_page_at(&file_object, (off_t)PAGE_SIZE);
	second->flags |= VM_OBJECT_PAGE_BUSY;
	fault(vm, BASE + PAGE_SIZE, HAL_SPACE_WRITE);
	CHECK(page_waits == 2);
	CHECK(store_reserves == 1);
	prot = pte_prot(vm, BASE + PAGE_SIZE);
	CHECK((prot & HAL_SPACE_WRITE) != 0);
	store_clean_check();
}

/* A protection change the HAL refuses leaves the page as one a store still faults on. */
static void
run_hole_prot_refused(
	void)
{
	struct vmspace *vm;
	struct vm_page *page;
	uint32_t prot;
	int error;

	vm = hole_new(HAL_SPACE_READ | HAL_SPACE_WRITE);
	fault(vm, BASE, HAL_SPACE_READ);
	fail_prot_address = BASE;
	error = vmspace_fault(vm, BASE, HAL_SPACE_WRITE);
	CHECK(error == EFAULT);
	prot = pte_prot(vm, BASE);
	CHECK((prot & HAL_SPACE_WRITE) == 0);
	page = page_of(vm, BASE);
	CHECK((page->flags & VM_MAPPING_COW) != 0);
	store_clean_check();

	/* The same store passes once the HAL takes the change. */
	fault(vm, BASE, HAL_SPACE_WRITE);
	prot = pte_prot(vm, BASE);
	CHECK((prot & HAL_SPACE_WRITE) != 0);
	CHECK((page->flags & VM_MAPPING_COW) == 0);
	store_clean_check();
}

/* The kernel's copy into a hole takes the storage the same way, or fails with EFAULT. */
static void
run_hole_copyout(
	void)
{
	static const char byte = 'x';
	struct vmspace *vm;
	struct vm_object_page *second;
	const char *frame;
	int error;

	vm = hole_new(HAL_SPACE_READ | HAL_SPACE_WRITE);
	error = vmspace_copy_to(vm, BASE + 10, &byte, 1);
	CHECK(error == 0);
	CHECK(store_reserves == 1);
	frame = hal_pmem_to_kernel(file_page.pmem.paddr);
	CHECK(frame[10] == 'x');
	CHECK(file_page.pin_count == 0);
	store_clean_check();

	/* A full file system, with the page not there and then there without write. */
	reserve_error = ENOSPC;
	error = vmspace_copy_to(vm, BASE + PAGE_SIZE, &byte, 1);
	CHECK(error == EFAULT);
	fault(vm, BASE + PAGE_SIZE, HAL_SPACE_READ);
	error = vmspace_copy_to(vm, BASE + PAGE_SIZE, &byte, 1);
	CHECK(error == EFAULT);
	second = object_page_at(&file_object, (off_t)PAGE_SIZE);
	frame = hal_pmem_to_kernel(second->pmem.paddr);
	CHECK(frame[0] == 0);
	CHECK(second->pin_count == 0);
	store_clean_check();
}

/* Pages that have their storage reach the HAL as before and reserve nothing. */
static void
run_stored_as_before(
	void)
{
	struct vmspace *vm;
	int error;

	vm = hole_new(HAL_SPACE_READ | HAL_SPACE_WRITE);
	hole_pages[0] = 0;
	hole_pages[1] = 0;

	/* A read maps the page writable, and the store that follows calls nothing. */
	log_start();
	fault(vm, BASE, HAL_SPACE_READ);
	fault(vm, BASE, HAL_SPACE_WRITE);
	CHECK(call_count == 1);
	log_expect(0, CALL_MAP, vm->space, BASE, PAGE_SIZE, HAL_SPACE_READ | HAL_SPACE_WRITE);

	/* Each protection change is one call. */
	error = vmspace_protect(vm, BASE, 2 * PAGE_SIZE, HAL_SPACE_READ);
	CHECK(error == 0);
	error = vmspace_protect(vm, BASE, 2 * PAGE_SIZE, HAL_SPACE_READ | HAL_SPACE_WRITE);
	CHECK(error == 0);
	fault(vm, BASE, HAL_SPACE_WRITE);
	CHECK(call_count == 3);
	log_expect(1, CALL_PROT, vm->space, BASE, PAGE_SIZE, HAL_SPACE_READ);
	log_expect(2, CALL_PROT, vm->space, BASE, PAGE_SIZE, HAL_SPACE_READ | HAL_SPACE_WRITE);

	/* A first store maps the page writable at once. */
	fault(vm, BASE + PAGE_SIZE, HAL_SPACE_WRITE);
	CHECK(call_count == 4);
	log_expect(3, CALL_MAP, vm->space, BASE + PAGE_SIZE, PAGE_SIZE, HAL_SPACE_READ | HAL_SPACE_WRITE);
	recording = 0;
	CHECK(store_reserves == 0 && target_takes == 0);
	store_clean_check();
}

/* A first access that stores is charged before its entry lets the store through. */
static void
run_counted_store_first(
	void)
{
	struct vmspace *vm;
	uint32_t prot;

	vm = counted_new();
	fault(vm, BASE, HAL_SPACE_WRITE);
	CHECK(store_charges == 1);
	CHECK(charged_before_store);
	CHECK((file_page.flags & VM_OBJECT_PAGE_DIRTY) != 0);
	prot = pte_prot(vm, BASE);
	CHECK(prot == (HAL_SPACE_READ | HAL_SPACE_WRITE));

	/* The stores that follow cost nothing. */
	log_start();
	fault(vm, BASE, HAL_SPACE_WRITE);
	recording = 0;
	CHECK(call_count == 0);
	CHECK(store_charges == 1);
	store_clean_check();
}

/* A read charges nothing and maps the page without write, so that the first store is seen. */
static void
run_counted_read_then_store(
	void)
{
	struct vmspace *vm;
	struct vm_page *page;
	uint32_t prot;

	vm = counted_new();
	fault(vm, BASE, HAL_SPACE_READ);
	CHECK(store_charges == 0);
	CHECK((file_page.flags & VM_OBJECT_PAGE_DIRTY) == 0);
	prot = pte_prot(vm, BASE);
	CHECK((prot & HAL_SPACE_WRITE) == 0);

	/* The store changes the one entry and charges the page. */
	log_start();
	fault(vm, BASE, HAL_SPACE_WRITE);
	recording = 0;
	CHECK(call_count == 1);
	log_expect(0, CALL_PROT, vm->space, BASE, PAGE_SIZE, HAL_SPACE_READ | HAL_SPACE_WRITE);
	CHECK(store_charges == 1);
	CHECK(charged_before_store);
	page = page_of(vm, BASE);
	CHECK((page->flags & VM_MAPPING_COW) == 0);
	CHECK(store_reserves == 0);
	store_clean_check();
}

/* A page is charged again by the first store after its write-back. */
static void
run_counted_again(
	void)
{
	struct vmspace *vm;
	uint32_t prot;

	vm = counted_new();
	fault(vm, BASE, HAL_SPACE_WRITE);
	write_page_back();
	fault(vm, BASE, HAL_SPACE_READ);
	prot = pte_prot(vm, BASE);
	CHECK((prot & HAL_SPACE_WRITE) == 0);
	CHECK(store_charges == 1);
	fault(vm, BASE, HAL_SPACE_WRITE);
	CHECK(store_charges == 2);
	store_clean_check();
}

/* A user's store is held back once for a page it charged, and a kernel path never. */
static void
run_counted_user_waits(
	void)
{
	struct vmspace *vm;
	int error;

	/* The kernel's own fault. */
	vm = counted_new();
	fault(vm, BASE, HAL_SPACE_WRITE);
	CHECK(store_charges == 1);
	CHECK(store_waits == 0);

	/* A user's read, its store, and a store into the page already charged. */
	error = vmspace_fault_user(vm, BASE + PAGE_SIZE, HAL_SPACE_READ);
	CHECK(error == 0);
	CHECK(store_waits == 0);
	error = vmspace_fault_user(vm, BASE + PAGE_SIZE, HAL_SPACE_WRITE);
	CHECK(error == 0);
	CHECK(store_charges == 2);
	CHECK(store_waits == 1);
	error = vmspace_fault_user(vm, BASE + PAGE_SIZE, HAL_SPACE_WRITE);
	CHECK(error == 0);
	CHECK(store_waits == 1);

	/* A file the writer does not serve. */
	stores_counted = 0;
	write_page_back();
	error = vmspace_fault_user(vm, BASE, HAL_SPACE_WRITE);
	CHECK(error == 0);
	CHECK(store_charges == 2);
	CHECK(store_waits == 1);

	/* A store whose map ran short of memory after its charge is held back once as well. */
	stores_counted = 1;
	write_page_back();
	fail_map_address = BASE;
	retry_waits_allowed = 1;
	error = vmspace_fault_user(vm, BASE, HAL_SPACE_WRITE);
	CHECK(error == 0);
	CHECK(retry_waits_allowed == 0);
	CHECK(store_charges == 3);
	CHECK(store_waits == 2);
	store_clean_check();
}

/* A hole has its storage taken first, and a store that fails for it is not charged. */
static void
run_counted_hole(
	void)
{
	struct vmspace *vm;
	int error;

	vm = counted_new();
	hole_pages[0] = 1;
	hole_pages[1] = 1;
	reserve_error = ENOSPC;
	error = vmspace_fault_user(vm, BASE, HAL_SPACE_WRITE);
	CHECK(error == ENOSPC);
	fault(vm, BASE, HAL_SPACE_READ);
	error = vmspace_fault_user(vm, BASE, HAL_SPACE_WRITE);
	CHECK(error == ENOSPC);
	CHECK(store_charges == 0);
	CHECK(store_waits == 0);

	/* With room, both ways to store are charged once. */
	reserve_error = 0;
	error = vmspace_fault_user(vm, BASE, HAL_SPACE_WRITE);
	CHECK(error == 0);
	error = vmspace_fault_user(vm, BASE + PAGE_SIZE, HAL_SPACE_WRITE);
	CHECK(error == 0);
	CHECK(store_charges == 2);
	CHECK(store_waits == 2);
	store_clean_check();
}

/* A read maps the cached neighbour without write, and the first store into it is charged with one change of its entry. */
static void
run_counted_neighbour(
	void)
{
	struct vmspace *vm;
	uint32_t prot;

	vm = counted_new();
	pages_resident = 1;
	fault(vm, BASE, HAL_SPACE_READ);
	CHECK(store_charges == 0);
	prot = pte_prot(vm, BASE + PAGE_SIZE);
	CHECK((prot & HAL_SPACE_READ) != 0);
	CHECK((prot & HAL_SPACE_WRITE) == 0);

	/* The neighbour is read with no fault of its own, and stored into after one. */
	log_start();
	fault(vm, BASE + PAGE_SIZE, HAL_SPACE_WRITE);
	recording = 0;
	CHECK(call_count == 1);
	log_expect(0, CALL_PROT, vm->space, BASE + PAGE_SIZE, PAGE_SIZE, HAL_SPACE_READ | HAL_SPACE_WRITE);
	CHECK(store_charges == 1);
	CHECK(charged_before_store);

	/* The page of the fault itself is still to be charged. */
	prot = pte_prot(vm, BASE);
	CHECK((prot & HAL_SPACE_WRITE) == 0);
	store_clean_check();
}

/* A neighbour over a hole of a file that nothing counts is mapped the same way, and has its storage taken first. */
static void
run_uncounted_neighbour(
	void)
{
	struct vmspace *vm;
	uint32_t prot;

	vm = counted_new();
	stores_counted = 0;
	hole_pages[1] = 1;
	pages_resident = 1;
	fault(vm, BASE, HAL_SPACE_READ);
	prot = pte_prot(vm, BASE);
	CHECK(prot == (HAL_SPACE_READ | HAL_SPACE_WRITE));
	prot = pte_prot(vm, BASE + PAGE_SIZE);
	CHECK((prot & HAL_SPACE_READ) != 0);
	CHECK((prot & HAL_SPACE_WRITE) == 0);
	CHECK(store_reserves == 0);

	/* The store takes the storage and is charged to nothing. */
	fault(vm, BASE + PAGE_SIZE, HAL_SPACE_WRITE);
	CHECK(store_reserves == 1);
	CHECK(store_charges == 0);
	prot = pte_prot(vm, BASE + PAGE_SIZE);
	CHECK(prot == (HAL_SPACE_READ | HAL_SPACE_WRITE));
	store_clean_check();
}

/* A page already known to be stored into is only unmapped, and reported dirty; any other is looked at. */
static void
run_revoke_stored(
	void)
{
	struct vmspace *vm;
	uint32_t observed;
	int error;

	/* A page whose entry alone could tell of a store. */
	vm = counted_new();
	fault(vm, BASE, HAL_SPACE_WRITE);
	file_page.flags |= VM_OBJECT_PAGE_BUSY;
	log_start();
	error = vmspace_object_page_revoke(&file_page, &observed);
	recording = 0;
	CHECK(error == 0);
	CHECK(call_count == 2);
	log_expect(0, CALL_QUERY, vm->space, BASE, PAGE_SIZE, HAL_SPACE_READ);
	log_expect(1, CALL_UNMAP, vm->space, BASE, PAGE_SIZE, 0);

	/* The same page once its store is on record. */
	file_page.writeback_budget = NULL;
	file_page.flags &= ~(VM_OBJECT_PAGE_BUSY | VM_OBJECT_PAGE_DIRTY);
	fault(vm, BASE, HAL_SPACE_WRITE);
	file_page.flags |= VM_OBJECT_PAGE_BUSY | VM_OBJECT_PAGE_STORED;
	log_start();
	error = vmspace_object_page_revoke(&file_page, &observed);
	recording = 0;
	CHECK(error == 0);
	CHECK(call_count == 1);
	log_expect(0, CALL_UNMAP, vm->space, BASE, PAGE_SIZE, 0);
	CHECK((observed & HAL_SPACE_PAGE_DIRTY) != 0);
	CHECK(file_page.mapping_count == 0);
	file_page.writeback_budget = NULL;
	file_page.flags &= ~(VM_OBJECT_PAGE_BUSY | VM_OBJECT_PAGE_DIRTY | VM_OBJECT_PAGE_STORED);
	store_clean_check();
}

/* A sync writes a store that came before all access was taken from its mapping. */
static void
run_uncounted_no_access_sync(
	void)
{
	struct vmspace *vm;
	uint32_t observed;
	int error;

	vm = uncounted_stored(0);

	/* What a sync goes by: what the mapping tells, and the page's own mark. */
	file_page.flags |= VM_OBJECT_PAGE_BUSY;
	error = vmspace_object_page_write_protect(&file_page, &observed);
	CHECK(error == 0);
	file_page.flags &= ~VM_OBJECT_PAGE_BUSY;
	if ((observed & HAL_SPACE_PAGE_DIRTY) == 0)
		file_page_expect(1);
	CHECK(vm->regions != NULL);
}

/* A store is on record when its mapping is unmapped after all access was taken from it. */
static void
run_uncounted_no_access_unmap(
	void)
{
	struct vmspace *vm;
	int error;

	vm = uncounted_stored(0);
	error = vmspace_unmap(vm, BASE, 2 * PAGE_SIZE);
	CHECK(error == 0);
	CHECK(file_page.mapping_count == 0);
	file_page_expect(1);
}

/* A store is on record when its space ends after all access was taken from its mapping. */
static void
run_uncounted_no_access_exit(
	void)
{
	struct vmspace *vm;

	vm = uncounted_stored(0);
	vmspace_put(vm);
	CHECK(file_page.mapping_count == 0);
	file_page_expect(1);
}

/* A store is on record when its mapping is unmapped after write was taken from it. */
static void
run_uncounted_read_only_unmap(
	void)
{
	struct vmspace *vm;
	int error;

	vm = uncounted_stored(HAL_SPACE_READ);
	error = vmspace_unmap(vm, BASE, 2 * PAGE_SIZE);
	CHECK(error == 0);
	CHECK(file_page.mapping_count == 0);
	file_page_expect(1);
}

/* A store is on record when its space ends after write was taken from its mapping. */
static void
run_uncounted_read_only_exit(
	void)
{
	struct vmspace *vm;

	vm = uncounted_stored(HAL_SPACE_READ);
	vmspace_put(vm);
	CHECK(file_page.mapping_count == 0);
	file_page_expect(1);
}

/* A mapping too large to be changed in runs records its stores the same way. */
static void
run_uncounted_large(
	void)
{
	struct vmspace *vm;
	struct vm_region *region;
	int error;

	vm = uncounted_new(HAL_SPACE_READ);
	error = vmspace_unmap(vm, BASE, 2 * PAGE_SIZE);
	CHECK(error == 0);
	error = vmspace_map_file_shared(vm, BASE, 65U * PAGE_SIZE, HAL_SPACE_READ, &fake_file, 0, 65U * PAGE_SIZE, &region);
	CHECK(error == 0);
	region->max_prot |= HAL_SPACE_WRITE;
	region->prot = HAL_SPACE_READ | HAL_SPACE_WRITE;
	fault(vm, BASE, HAL_SPACE_READ);
	user_store(vm, BASE, 7);
	protect(vm, 65U * PAGE_SIZE, HAL_SPACE_READ);
	error = vmspace_unmap(vm, BASE, 65U * PAGE_SIZE);
	CHECK(error == 0);
	file_page_expect(1);
}

/* A change that leaves the right to store records nothing yet: the entry still tells. */
static void
run_uncounted_store_kept(
	void)
{
	struct vmspace *vm;
	int error;

	vm = uncounted_stored(HAL_SPACE_WRITE);
	file_page_expect(0);
	error = vmspace_unmap(vm, BASE, 2 * PAGE_SIZE);
	CHECK(error == 0);
	file_page_expect(1);
}

/* A mapping that could not store leaves its page clean. */
static void
run_uncounted_never_storing(
	void)
{
	struct vmspace *vm;

	/* A region without write. */
	vm = uncounted_new(HAL_SPACE_READ);
	fault(vm, BASE, HAL_SPACE_READ);
	protect(vm, 2 * PAGE_SIZE, 0);
	file_page_expect(0);

	/* A page whose first store would still fault. */
	protect(vm, 2 * PAGE_SIZE, HAL_SPACE_READ | HAL_SPACE_WRITE);
	mark_cow(vm, BASE);
	protect(vm, 2 * PAGE_SIZE, 0);
	file_page_expect(0);
}

/* The page is marked before its entry changes, so that a store in between is covered. */
static void
run_uncounted_marked_first(
	void)
{
	struct vmspace *vm;

	vm = uncounted_new(HAL_SPACE_READ | HAL_SPACE_WRITE);
	fault(vm, BASE, HAL_SPACE_READ);
	marked_first = 1;
	protect(vm, 2 * PAGE_SIZE, HAL_SPACE_READ);

	/* The same when the entry goes. */
	marked_first = 0;
	protect(vm, 2 * PAGE_SIZE, HAL_SPACE_READ | HAL_SPACE_WRITE);
	file_page.flags &= ~VM_OBJECT_PAGE_DIRTY;
	marked_first = 1;
	protect(vm, 2 * PAGE_SIZE, 0);
	marked_first = 0;
}

/* A change that fails while it takes write leaves the mapping as it was, and no store unrecorded. */
static void
run_uncounted_take_fails(
	void)
{
	struct vmspace *vm;
	uint32_t prot;
	int error;

	vm = uncounted_new(HAL_SPACE_READ | HAL_SPACE_WRITE);
	fault(vm, BASE, HAL_SPACE_READ);
	user_store(vm, BASE, 7);
	fail_prot_address = BASE;
	error = vmspace_protect(vm, BASE, 2 * PAGE_SIZE, HAL_SPACE_READ);
	CHECK(error != 0);
	prot = pte_prot(vm, BASE);
	CHECK(prot == (HAL_SPACE_READ | HAL_SPACE_WRITE));
	vmspace_put(vm);
	file_page_expect(1);
}

/* A change that fails after it gave write to a page records what may have been stored meanwhile. */
static void
run_uncounted_give_fails(
	void)
{
	struct vmspace *vm;
	struct fake_pte *pte;
	int error;

	/* Two pages mapped for reading and then without access: the change maps both again. */
	vm = uncounted_new(HAL_SPACE_READ);
	fault(vm, BASE + PAGE_SIZE, HAL_SPACE_READ);
	fault(vm, BASE, HAL_SPACE_READ);
	protect(vm, 2 * PAGE_SIZE, 0);
	file_page_expect(0);

	/* The file's first page comes first in the region and takes write, and the second is refused. */
	CHECK(page_of(vm, BASE) == region_of(vm, BASE)->pages);
	fail_map_address = BASE + PAGE_SIZE;
	error = vmspace_protect(vm, BASE, 2 * PAGE_SIZE, HAL_SPACE_READ | HAL_SPACE_WRITE);
	CHECK(error == ENOMEM);
	pte = pte_find(vm->space, BASE);
	CHECK(pte == NULL);
	file_page_expect(1);
	CHECK((object_page_at(&file_object, (off_t)PAGE_SIZE)->flags & VM_OBJECT_PAGE_DIRTY) == 0);
}

/* A page the writer counts is charged once however its mapping loses write. */
static void
run_counted_loses_store(
	void)
{
	struct vmspace *vm;
	int error;

	vm = counted_new();
	fault(vm, BASE, HAL_SPACE_WRITE);
	CHECK(store_charges == 1);
	protect(vm, 2 * PAGE_SIZE, HAL_SPACE_READ);
	protect(vm, 2 * PAGE_SIZE, 0);
	protect(vm, 2 * PAGE_SIZE, HAL_SPACE_READ | HAL_SPACE_WRITE);
	fault(vm, BASE, HAL_SPACE_WRITE);
	error = vmspace_unmap(vm, BASE, 2 * PAGE_SIZE);
	CHECK(error == 0);
	CHECK(store_charges == 1);
	CHECK(file_page.writeback_budget == &store_budget);
	file_page_expect(1);
	store_clean_check();
}

/* Stores into the file's first page through a mapping nothing counts, which then gets a protection. */
static struct vmspace *
uncounted_stored(
	uint32_t prot)
{
	struct vmspace *vm;

	vm = uncounted_new(HAL_SPACE_READ | HAL_SPACE_WRITE);
	fault(vm, BASE, HAL_SPACE_READ);
	user_store(vm, BASE, 7);
	file_page_expect(0);
	protect(vm, 2 * PAGE_SIZE, prot);
	return vm;
}

/* Maps two pages of the fake file, with their storage, on a mount the writer does not serve. */
static struct vmspace *
uncounted_new(
	uint32_t prot)
{
	struct vmspace *vm;

	vm = hole_new(prot);
	hole_pages[0] = 0;
	hole_pages[1] = 0;
	stores_counted = 0;
	return vm;
}

/* Changes the protection of a range at BASE, which must succeed. */
static void
protect(
	struct vmspace *vm,
	size_t size,
	uint32_t prot)
{
	int error;

	error = vmspace_protect(vm, BASE, size, prot);
	CHECK(error == 0);
}

/* Checks whether the file's first page is marked to be written back. */
static void
file_page_expect(
	int dirty)
{
	int marked;

	marked = (file_page.flags & VM_OBJECT_PAGE_DIRTY) != 0;
	CHECK(marked == dirty);
}

/* Maps two pages of the fake file, with their storage, on a mount the writer serves. */
static struct vmspace *
counted_new(
	void)
{
	struct vmspace *vm;

	vm = hole_new(HAL_SPACE_READ | HAL_SPACE_WRITE);
	hole_pages[0] = 0;
	hole_pages[1] = 0;
	stores_counted = 1;
	return vm;
}

/* Does to the file's first page what its write-back does: every mapping goes, then the charge. */
static void
write_page_back(
	void)
{
	uint32_t observed;
	int error;

	file_page.flags |= VM_OBJECT_PAGE_BUSY;
	error = vmspace_object_page_revoke(&file_page, &observed);
	CHECK(error == 0);
	CHECK(file_page.mapping_count == 0);
	file_page.writeback_budget = NULL;
	file_page.flags &= ~(VM_OBJECT_PAGE_BUSY | VM_OBJECT_PAGE_DIRTY);
}

/*
 * Maps the fake file's first two pages shared at BASE with the protection
 * asked, both over holes, in a mapping that may be made writable.
 */
static struct vmspace *
hole_new(
	uint32_t prot)
{
	struct vmspace *vm;
	struct vm_region *region;
	void *frame;
	int error;

	/* Gives the file's first page, which is filled by hand, a frame and its object. */
	if (file_page.owner == NULL) {
		frame = frame_new();
		file_page.owner = &file_object;
		file_page.pmem.paddr = (hal_physaddr_t)(uintptr_t)frame;
		file_page.pmem.size = PAGE_SIZE;
	}

	hole_pages[0] = 1;
	hole_pages[1] = 1;

	/* The fake file is not open for writing, so the right to write is added by hand. */
	vm = space_new();
	error = vmspace_map_file_shared(vm, BASE, 2 * PAGE_SIZE, HAL_SPACE_READ, &fake_file, 0, 2 * PAGE_SIZE, &region);
	CHECK(error == 0);
	region->max_prot |= HAL_SPACE_WRITE;
	region->prot = prot;
	store_vm = vm;
	return vm;
}

/* Reports whether the file system holds storage for a page; only the file's pages may lack it. */
static int
page_has_storage(
	const struct vm_object_page *page)
{
	if (page->owner != &file_object)
		return 1;
	if (hole_pages[page->offset / (off_t)PAGE_SIZE] != 0)
		return 0;
	return 1;
}

/* Checks that nothing a write-back, a resize or an unmap would wait for is held. */
static void
store_hold_check(
	void)
{
	struct vm_region *region;
	struct vm_page *page;
	size_t index;

	CHECK(vm_lock_depth == 0);
	CHECK(metadata_depth == 0);
	CHECK(file_page.hold_count == 0);
	for (index = 0; index < OBJECT_PAGES; index++) {
		if (pages_of_objects[1][index] != NULL)
			CHECK(pages_of_objects[1][index]->hold_count == 0);
	}

	if (store_vm == NULL)
		return;

	for (region = store_vm->regions; region != NULL; region = region->next) {
		CHECK(region->hold_count == 0);
		for (page = region->pages; page != NULL; page = page->next)
			CHECK((page->flags & VM_MAPPING_BUSY) == 0);
	}
}

/* Checks, after a fault, that every target was given back and nothing stays held. */
static void
store_clean_check(
	void)
{
	CHECK(target_takes == target_releases);
	store_hold_check();
}

/* No entry is there while the storage of a page that was never mapped is taken. */
static void
hook_expect_unmapped(
	void)
{
	struct fake_pte *pte;

	pte = pte_find(store_vm->space, BASE);
	CHECK(pte == NULL);
}

/* Another thread unmaps the region while the storage is taken. */
static void
hook_unmap_hole(
	void)
{
	int error;

	error = vmspace_unmap(store_vm, BASE, 2 * PAGE_SIZE);
	CHECK(error == 0);
}

/* Another thread takes write from the region while the storage is taken. */
static void
hook_protect_hole(
	void)
{
	int error;

	error = vmspace_protect(store_vm, BASE, 2 * PAGE_SIZE, HAL_SPACE_READ);
	CHECK(error == 0);
}

/* Ends the transaction on a page a fault waits for, which no entry may store into meanwhile. */
static void
hook_finish_page(
	struct vm_object *object,
	struct vm_object_page *page)
{
	uint32_t prot;

	CHECK(object == &file_object);
	store_hold_check();
	prot = pte_prot(store_vm, BASE + (uintptr_t)page->offset);
	CHECK((prot & HAL_SPACE_WRITE) == 0);
	page->flags &= ~(VM_OBJECT_PAGE_BUSY | VM_OBJECT_PAGE_WRITEBACK);
	page_waits++;
}

/*
 * Maps SHARED_PAGES shared anonymous pages at BASE in two address spaces and
 * stores the number of each page, from 1, through the second one, reported in
 * whole.  Returns the first, which has touched none of them.
 */
static struct vmspace *
shared_pair(
	struct vmspace **whole)
{
	struct vmspace *vm;
	size_t index;

	vm = space_new();
	(void)map_shared(vm, BASE, SHARED_PAGES, HAL_SPACE_READ | HAL_SPACE_WRITE);
	*whole = tail_fork(vm);
	for (index = 0; index < SHARED_PAGES; index++)
		user_store(*whole, BASE + index * PAGE_SIZE, (unsigned char)(index + 1U));

	return vm;
}

/*
 * Checks that each of the SHARED_PAGES pages at BASE but the one numbered
 * hole reads as the object's page of its place, and is named by that place to
 * the locks processes share.  The first page's place is first_offset.
 */
static void
shared_expect(
	struct vmspace *vm,
	size_t hole,
	off_t first_offset)
{
	struct vm_object *object;
	uintptr_t offset;
	unsigned char value;
	size_t index;
	int error;

	for (index = 0; index < SHARED_PAGES; index++) {
		if (index == hole)
			continue;
		value = user_load(vm, BASE + index * PAGE_SIZE);
		printf("page %u reads %u\n", (unsigned)index, (unsigned)value);
		fflush(NULL);
		CHECK(value == index + 1U);
		error = vmspace_shared_mapping_key(vm, BASE + index * PAGE_SIZE, sizeof(int), &object, &offset);
		CHECK(error == 0);
		CHECK(offset == (uintptr_t)first_offset + index * PAGE_SIZE);
	}
}

/* Finds a page of a shared object, making it the first time it is asked for. */
static struct vm_object_page *
object_page_at(
	struct vm_object *object,
	off_t offset)
{
	struct vm_object_page **slot;
	unsigned which;

	/* The file's first page is the one the cases fill by hand. */
	CHECK(object == &file_object || object == &anonymous_object);
	if (object == &file_object && offset == 0)
		return &file_page;

	/* Names the page's place among the object's. */
	CHECK(offset >= 0 && offset % (off_t)PAGE_SIZE == 0);
	CHECK(offset / (off_t)PAGE_SIZE < OBJECT_PAGES);
	which = 0;
	if (object == &file_object)
		which = 1;
	slot = &pages_of_objects[which][offset / (off_t)PAGE_SIZE];

	/* Makes the page on its first use. */
	if (*slot == NULL) {
		*slot = object_page_new();
		(*slot)->owner = object;
		(*slot)->offset = offset;
	}

	return *slot;
}

/* Finds the region of an address. */
static struct vm_region *
region_of(
	struct vmspace *vm,
	uintptr_t address)
{
	struct vm_region *region;

	region = vmspace_find_region_locked(vm, address, 1);
	CHECK(region != NULL);
	return region;
}

/* Finds the mapping of an address, or none. */
static struct vm_page *
page_of(
	struct vmspace *vm,
	uintptr_t address)
{
	struct vm_region *region;
	struct vm_page *page;

	region = region_of(vm, address);
	page = vmspace_find_page(region, address);
	return page;
}

/* Takes a page fault that must succeed. */
static void
fault(
	struct vmspace *vm,
	uintptr_t address,
	uint32_t required)
{
	int error;

	error = vmspace_fault(vm, address, required);
	CHECK(error == 0);
}

/* Marks a resident page copy-on-write and leaves its entry read-only. */
static void
mark_cow(
	struct vmspace *vm,
	uintptr_t address)
{
	struct vm_page *page;
	struct fake_pte *pte;

	page = page_of(vm, address);
	CHECK(page != NULL);
	page->flags |= VM_MAPPING_COW;
	pte = pte_find(vm->space, address);
	CHECK(pte != NULL);
	pte->prot = HAL_SPACE_READ;
}

/* Reports the protection of a mapped page's entry. */
static uint32_t
pte_prot(
	struct vmspace *vm,
	uintptr_t address)
{
	struct fake_pte *pte;

	pte = pte_find(vm->space, address);
	CHECK(pte != NULL);
	return pte->prot;
}

/* Puts a mapping of an object page into a shared region. */
static struct vm_page *
shared_page(
	struct vmspace *vm,
	uintptr_t address,
	struct vm_object_page *object_page,
	uint32_t pte_rights,
	unsigned flags)
{
	struct vm_region *region;
	struct vm_page *page;
	int status;

	region = region_of(vm, address);
	page = vm_page_alloc_metadata();
	CHECK(page != NULL);
	page->vm = vm;
	page->region = region;
	page->address = address;
	page->object_page = object_page;
	page->flags = flags;
	vmspace_region_page_link(region, page);
	object_page->hold_count++;
	vm_object_mapping_add(object_page, page);
	status = hal_space_map(vm->space, (void *)address,
	    object_page->pmem.paddr, PAGE_SIZE, pte_rights);
	CHECK(status == HAL_OK);
	return page;
}

/* Makes a cached page of the shared anonymous object. */
static struct vm_object_page *
object_page_new(
	void)
{
	struct vm_object_page *object_page;
	void *frame;

	object_page = calloc(1, sizeof(*object_page));
	CHECK(object_page != NULL);
	frame = frame_new();
	object_page->owner = &anonymous_object;
	object_page->pmem.paddr = (hal_physaddr_t)(uintptr_t)frame;
	object_page->pmem.size = PAGE_SIZE;
	return object_page;
}

/* Checks one recorded call. */
static void
log_expect(
	unsigned index,
	enum hal_call call,
	hal_space_t space,
	uintptr_t address,
	size_t size,
	uint32_t prot)
{
	CHECK(index < call_count);
	CHECK(calls[index].call == call);
	CHECK(calls[index].space == space);
	CHECK(calls[index].address == address);
	CHECK(calls[index].size == size);
	CHECK(calls[index].prot == prot);
}

/* Starts an empty log of HAL calls. */
static void
log_start(
	void)
{
	call_count = 0;
	recording = 1;
}
