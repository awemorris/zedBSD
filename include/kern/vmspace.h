/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * vmspace
 * Process virtual-memory ownership.
 */

#ifndef KERN_KERN_VMSPACE_H
#define KERN_KERN_VMSPACE_H

#include <kern/types.h>
#include <kern/pmem.h>
#include <kern/atomic.h>
#include <kern/lock.h>
#include <stddef.h>
#include <stdint.h>
#include <uapi/types.h>

struct vm_layout {
	uintptr_t user_minimum;
	uintptr_t user_limit;
	uintptr_t brk_limit;
	uintptr_t mmap_base;
	uintptr_t stack_top;
};

extern struct vm_layout vm_layout;

void
vmspace_layout_init(void);

int
vmspace_user_range_valid(
	uintptr_t start,
	size_t size);

struct file;
struct vm_object;
struct file_exec_snapshot;
struct vm_object_page;
struct vm_private_page;
struct vm_region;
struct vmspace;
struct vm_device_mapping;
struct vm_lock_range;

/*
 * The locked ranges of an address space: sorted by address, never
 * overlapping.  Changed with the metadata lock and the VM lock held;
 * holding either one is enough to read it.
 */
struct vm_lock_table {
	struct vm_lock_range **ranges;
	size_t count;
	size_t capacity;
	uint64_t bytes;			/* the sum of the ranges' sizes */
};

#define VM_PAGE_RESIDENT		0x0001U
#define VM_PAGE_DIRTY			0x0002U
#define VM_PAGE_BUSY			0x0004U
#define VM_PAGE_SWAPPED			0x0008U

/*
 * A store through the mapping faults first: into a private page, which is
 * then copied, or into a page of a shared file mapping whose storage in the
 * file system has not been taken yet.
 */
#define VM_MAPPING_COW			0x0100U
#define VM_MAPPING_MAPPED		0x0200U
#define VM_MAPPING_BUSY			0x0400U

/*
 * Transient mprotect transaction markers; never visible after the call.
 */
#define VM_MAPPING_PROTECT_REMOVED	0x0800U
#define VM_MAPPING_PROTECT_ADDED	0x1000U

/*
 * Reclaim unmapped this PTE outside the metadata locks.
 */
#define VM_MAPPING_RECLAIM_UNMAPPED	0x2000U

/*
 * Reclaim write-protected this PTE before its final dirty-bit snapshot.
 */
#define VM_MAPPING_RECLAIM_PROTECTED	0x4000U

#define VM_REGION_STACK			0x0001U
#define VM_REGION_GUARD			0x0002U
#define VM_REGION_IMMUTABLE		0x0004U
#define VM_REGION_BRK			0x0008U
#define VM_REGION_SHARED		0x0010U
#define VM_REGION_ELF_ZERO_TAIL		0x0020U
/*
 * A MAP_PRIVATE file region that maps the file's cached pages read-only and
 * copies one on its first write, as an exec snapshot does; its object is the
 * file's shared VM object.
 */
#define VM_REGION_PRIVATE_OBJECT	0x0040U
/*
 * Anonymous private memory mapped with MAP_JIT: the one kind of region whose
 * protection may be writable and executable at once.
 */
#define VM_REGION_JIT			0x0080U
/*
 * The region that starts one attach of a System V shared-memory segment.
 * It is counted in the segment's attach count while it lives; a piece cut
 * from it does not carry the mark.
 */
#define VM_REGION_SYSV_SHM		0x0100U

enum vm_region_backing {
	VM_BACKING_ANON = 0,
	VM_BACKING_FILE,
	VM_BACKING_DEVICE,
};

struct vm_private_page {
	/*
	 * Mapping references plus explicit transient I/O/lifetime holds.
	 */
	refcount_t refs;

	/*
	 * Serializes backing state without being held across I/O.
	 */
	struct spinlock state_lock;

	struct wait_queue state_waitq;
	uint64_t generation;

	/*
	 * Short metadata operations exclude a new I/O owner.
	 */
	unsigned active_operations;

	/*
	 * Pins keep the resident frame stable without retaining vm_page
	 * metadata.
	 */
	unsigned pin_count;

	/*
	 * Reverse mappings only; transient refs do not affect COW reuse.
	 */
	unsigned mapping_count;

	struct kern_pmem pmem;
	unsigned flags;
	uint32_t swap_slot;
	struct vm_page *mappings;

	/*
	 * Which list the backing is on: the reclaim queue while its page is
	 * resident, the swapped list while it is on swap, the wired list
	 * while a mapping of it is wired, or none.  The neighbours are kept
	 * so a backing leaves its list at once.
	 */
	unsigned queue_kind;

	/*
	 * How many of the mappings are wired (locked in memory).  Changed
	 * with the reclaim lock and the state lock held.
	 */
	unsigned wired_mappings;
	struct vm_private_page *queue_next;
	struct vm_private_page *queue_prev;

	/*
	 * The statistics class this backing is counted under now (a set of
	 * VM_STAT_ bits, zero when it is counted nowhere).  Only the state
	 * lock holder changes it, together with the flags it was made from.
	 */
	unsigned stat_class;

	/*
	 * Whether the region this backing was attached to is file backed,
	 * decided once at attach time; it splits file pages from anonymous
	 * ones in the statistics.
	 */
	unsigned stat_file;
};

#define VM_QUEUE_NONE		0U
#define VM_QUEUE_RECLAIM	1U
#define VM_QUEUE_SWAPPED	2U
#define VM_QUEUE_WIRED		3U

struct vm_page {
	uintptr_t address;
	unsigned wire_count;
	unsigned flags;
	struct vmspace *vm;
	struct vm_region *region;
	struct vm_private_page *private_page;
	struct vm_page *private_next;
	struct vm_object_page *object_page;
	struct vm_page *object_next;
	/* The link that points at this page in its object page's list, so that it leaves without a walk. */
	struct vm_page **object_link;

	/*
	 * The neighbours in its region's page list (prev is NULL at the head
	 * and on a page in no list), so that a page leaves the list without
	 * a walk; vmspace_region_page_link and _unlink keep them.
	 */
	struct vm_page *next;
	struct vm_page *prev;

	/* The next page in the same bucket of its region's page index. */
	struct vm_page *index_next;
};

struct vm_region {
	uintptr_t start;
	size_t size;
	uint32_t prot;

	/*
	 * Maximum permissions established when the mapping is created.  In
	 * particular, a read-only MAP_SHARED descriptor must not become a
	 * writable mapping through a later mprotect().
	 */
	uint32_t max_prot;

	unsigned flags;
	size_t commit_size;

	/*
	 * Pins this metadata while a fault performs lockless backing I/O.
	 */
	unsigned hold_count;
	enum vm_region_backing backing;
	struct file *file;
	struct vm_object *object;
	struct file_exec_snapshot *snapshot;

	/* Driver storage is retained independently of descriptor close and splits. */
	struct vm_device_mapping *device;
	size_t device_offset;
	off_t file_offset;
	uintptr_t data_start;
	size_t data_size;
	struct vm_page *pages;

	/*
	 * An index of the pages above by address, so that a fault finds its
	 * page without walking the list: a power-of-two number of buckets
	 * chained through index_next, or none while the region has few pages
	 * or no memory could be had for one (the list is walked then).  The
	 * VM lock protects it with the list.  page_index_retry is the page
	 * count before which a larger index is not tried again after one could
	 * not be had (BUG-053: a failed try at every fault made each fault walk
	 * the whole list); zero when nothing failed.
	 */
	struct vm_page **page_index;
	size_t page_index_size;
	size_t page_index_retry;
	size_t page_count;
	struct vm_region *next;

	/*
	 * The region's place in its address space's index of regions by
	 * start address (struct vmspace's region_index), an AVL tree kept
	 * with the sorted list above so that finding the region of an address
	 * does not walk the list.  The VM lock protects it with the list.
	 */
	struct vm_region *index_left;
	struct vm_region *index_right;
	unsigned index_height;
};

/*
 * One address space: the regions of a process and the machine layer's tables
 * that translate them.
 *
 * It lives until its last reference is released, after which it is reaped.
 */
struct vmspace {
	kern_space_handle_t space;
	refcount_t refs;

	/*
	 * Intrusive link used only after the final reference is released.
	 */
	struct vmspace *reap_next;

	/*
	 * Called once, when the space has been destroyed and its commit and
	 * pages are returned; set by vmspace_set_teardown_hook() before the
	 * last reference can be released.
	 */
	void (*teardown_hook)(void *);
	void *teardown_argument;

	/*
	 * How many vfork children run on this space as borrowers: raised by
	 * the vfork that lends it, lowered when the borrower execs or ends.
	 * Only a thread that already runs on the space raises it (the owner's,
	 * or a borrower's that vforks in turn), and a borrower holds a count
	 * of its own, so an owner that has no thread left sees it only fall.
	 */
	atomic_uint_t borrowers;

	/*
	 * How many pages in memory the space's mappings refer to: those of
	 * tracked private backings, and those of memory objects (files and
	 * shared memory).  Each mapping counts its page, so a page two spaces
	 * share is in the count of both.  A device's pages are in neither.
	 * They move with the metadata lock held and are read without a lock.
	 */
	atomic_uint_t resident_private;
	atomic_uint_t resident_object;

	/*
	 * Serializes region/page metadata; generation changes on every commit.
	 */
	struct rwlock lock;

	struct wait_queue fault_waitq;
	uint64_t generation;

	/*
	 * Nonzero while a fork copies this address space.  The fork lets
	 * the VM locks go between its batches of pages; a fault waits on
	 * fault_waitq until the copy ends rather than add or change a page
	 * under it, and so does another fork of the same space.
	 */
	int forking;

	/*
	 * The regions, sorted by start address and never overlapping, and the
	 * root of their index by the same order (struct vm_region's
	 * index_left): every region on the list is in the index.
	 */
	struct vm_region *regions;
	struct vm_region *region_index;
	uintptr_t entry;
	uintptr_t brk_start;
	uintptr_t brk_current;

	/*
	 * Initialized data + BSS charged to RLIMIT_DATA before heap growth.
	 */
	uint64_t static_data_bytes;

	/*
	 * The bytes of private memory the process has committed, which
	 * RLIMIT_DATA bounds: every region with a commit charge except the main
	 * stack and the shared ones (vm_region_data_charge).  It moves with the
	 * charge of each region that comes or goes, so it always equals the sum
	 * over the regions on the list; the VM write lock guards it.
	 */
	uint64_t data_bytes;

	uintptr_t stack_guard_bottom;
	uintptr_t stack_bottom;
	uintptr_t stack_top;

	/*
	 * The lowest stack page address allowed so far (the top before any
	 * page below it is used).  The soft RLIMIT_STACK is enforced against
	 * it when a stack page is first reached; changed only with the lock
	 * held for writing.
	 */
	uintptr_t stack_reach;
	uint64_t address_limit;
	uint64_t data_limit;
	uint64_t mapped_virtual_bytes;
	uint64_t stack_limit;

	/* The ranges locked in memory (mlock). */
	struct vm_lock_table lock_table;

	/*
	 * RLIMIT_MEMLOCK in bytes, UINT64_MAX for none; changed with the
	 * metadata lock and the VM lock held.
	 */
	uint64_t lock_limit;

	/*
	 * Nonzero while an mlock runs on the space.  A second mlock waits on
	 * fault_waitq until the first one ends.
	 */
	int lock_busy;
};

enum vmspace_pinned_page_kind {
	VMSPACE_PINNED_NONE = 0,
	VMSPACE_PINNED_PRIVATE,
	VMSPACE_PINNED_OBJECT,
	VMSPACE_PINNED_DEVICE,
};

/*
 * One physical-page identity captured while the complete user range was
 * stable under the VM metadata locks.  The backing pin, rather than the
 * vm_page reverse mapping, owns the storage after the snapshot is published.
 */
struct vmspace_pinned_page {
	enum vmspace_pinned_page_kind kind;
	union {
		struct vm_private_page *private_page;
		struct vm_object_page *object_page;
		struct vm_device_mapping *device;
	} owner;
	size_t device_offset;

	/*
	 * Private-page pins copy directly through this immutable frame
	 * snapshot.
	 */
	struct kern_pmem memory;
};

/*
 * Where vmspace_map_device places a mapping: at a free range near the hint,
 * exactly at the hint when that range is free (MAP_FIXED_NOREPLACE), or
 * exactly at the hint in place of whatever the range holds (MAP_FIXED).
 */
#define VM_DEVICE_PLACE_HINT		0
#define VM_DEVICE_PLACE_NOREPLACE	1
#define VM_DEVICE_PLACE_FIXED		2

/* Maps a retained device extent where placement (a VM_DEVICE_PLACE_ value) says. */
int vmspace_map_device(struct vmspace *vm, uintptr_t hint, size_t size, uint32_t prot, struct vm_device_mapping *mapping, int placement, uintptr_t *mapped);

extern struct vmspace kernel_vmspace;

/* Maps an already pinned immutable range privately at an unoccupied address. */
int vmspace_map_exec_snapshot(struct vmspace *vm, uintptr_t start, uint32_t prot,
    struct file_exec_snapshot *snapshot);

struct vmspace *
vmspace_create(void);

struct vm_page *
vm_page_alloc_metadata(void);

void
vm_page_free_metadata(
	struct vm_page *page);

/*
 * Private backing metadata is page-slabbed independently of the general
 * kernel heap.  The final backing reference releases it through this helper.
 */
void
vm_private_page_free_metadata(
	struct vm_private_page *backing);

int
vmspace_tryref(
	struct vmspace *vm);

void
vmspace_ref(
	struct vmspace *vm);

int
vmspace_fork(
	struct vmspace *source,
	struct vmspace **result);

int
vmspace_map_anon_fixed_noreplace(
	struct vmspace *vm,
	uintptr_t start,
	size_t size,
	uint32_t prot,
	struct vm_region **result);

int
vmspace_map_anon_fixed(
	struct vmspace *vm,
	uintptr_t start,
	size_t size,
	uint32_t prot,
	int shared,
	struct vm_region **result);

int
vmspace_map_anon_shared_find(
	struct vmspace *vm,
	uintptr_t hint,
	size_t size,
	uint32_t prot,
	uintptr_t *mapped);

int
vmspace_map_file(
	struct vmspace *vm,
	uintptr_t start,
	size_t size,
	uint32_t prot,
	struct file *file,
	off_t offset,
	uintptr_t data_start,
	size_t data_size,
	struct vm_region **result);

int
vmspace_map_file_shared(
	struct vmspace *vm,
	uintptr_t start,
	size_t size,
	uint32_t prot,
	struct file *file,
	off_t offset,
	size_t data_size,
	struct vm_region **result);

int
vmspace_map_file_fixed(
	struct vmspace *vm,
	uintptr_t start,
	size_t size,
	uint32_t prot,
	struct file *file,
	off_t offset,
	size_t data_size,
	int shared,
	struct vm_region **result);

int
vmspace_map_stack(
	struct vmspace *vm,
	uintptr_t top,
	size_t size,
	size_t guard_size,
	size_t commit_size);

int
vmspace_set_brk_start(
	struct vmspace *vm,
	uintptr_t start,
	uint64_t static_data_bytes);

int
vmspace_brk(
	struct vmspace *vm,
	uintptr_t requested,
	uintptr_t *result);

int
vmspace_region_protection(
	struct vmspace *vm,
	uintptr_t address,
	size_t size,
	uint32_t *prot,
	uint32_t *max_prot);

int
vmspace_shared_mapping_key(
	struct vmspace *vm,
	uintptr_t address,
	size_t size,
	struct vm_object **object,
	uintptr_t *offset);

int
vmspace_find_free_range(
	struct vmspace *vm,
	uintptr_t hint,
	size_t size,
	size_t alignment,
	uintptr_t *mapped);

int
vmspace_find_free_range_bounded(
	struct vmspace *vm,
	uintptr_t minimum,
	uintptr_t maximum,
	size_t size,
	size_t alignment,
	uintptr_t *mapped);

int
vmspace_map_find(
	struct vmspace *vm,
	uintptr_t hint,
	size_t size,
	uint32_t prot,
	uintptr_t *mapped);

/*
 * Maps anonymous private memory for a just-in-time compiler (MAP_JIT) where
 * placement (a VM_DEVICE_PLACE_ value) says; its protection may be writable
 * and executable at once.
 */
int
vmspace_map_jit(
	struct vmspace *vm,
	uintptr_t address,
	size_t size,
	uint32_t prot,
	int placement,
	uintptr_t *mapped);

int
vmspace_map_file_find(
	struct vmspace *vm,
	uintptr_t hint,
	size_t size,
	uint32_t prot,
	struct file *file,
	off_t offset,
	size_t data_size,
	uintptr_t *mapped);

int
vmspace_map_file_shared_find(
	struct vmspace *vm,
	uintptr_t hint,
	size_t size,
	uint32_t prot,
	struct file *file,
	off_t offset,
	size_t data_size,
	uintptr_t *mapped);

/*
 * Maps a System V segment's file shared, at address or (address 0) at a
 * free range, marked VM_REGION_SYSV_SHM and counted as one attach; with
 * readonly, writing can never be enabled.  EINVAL when address is taken.
 */
int
vmspace_map_sysv_shm(
	struct vmspace *vm,
	uintptr_t address,
	size_t size,
	unsigned readonly,
	struct file *file,
	uintptr_t *mapped);

/*
 * Finds the attach that starts at address (or, with address 0, the
 * lowest one) and returns its start and a reference to its file; ENOENT
 * or EINVAL when there is none.
 */
int
vmspace_sysv_shm_find(
	struct vmspace *vm,
	uintptr_t address,
	uintptr_t *start,
	struct file **file);

int
vmspace_unmap(
	struct vmspace *vm,
	uintptr_t start,
	size_t size);

int
vmspace_protect(
	struct vmspace *vm,
	uintptr_t start,
	size_t size,
	uint32_t prot);

int
vmspace_sync(
	struct vmspace *vm,
	uintptr_t start,
	size_t size,
	int flags);

int
vmspace_check(
	struct vmspace *vm,
	uintptr_t address,
	size_t size,
	uint32_t required);

/*
 * Resolves a fault of a kernel path that reaches user memory.  A shortage of
 * memory is waited for, and reported as ENOMEM when the wait gives up.
 */
int
vmspace_fault(
	struct vmspace *vm,
	uintptr_t address,
	uint32_t required);

/*
 * Resolves a fault of a user instruction.  A shortage of memory is waited
 * for as long as the thread may go on, and 0 is reported when the wait ends
 * for another reason: the instruction faults again after what is pending.
 */
int
vmspace_fault_user(
	struct vmspace *vm,
	uintptr_t address,
	uint32_t required);

/*
 * Revoke and detach every PTE for one shared object page.  The object page
 * must be BUSY, which prevents a new fault publication while the PTE
 * shootdowns run without VM/object locks.
 */
int
vmspace_object_page_revoke(
	struct vm_object_page *object_page,
	uint32_t *observed_flags);

/*
 * Takes the stores, and only them, from every mapping of a BUSY shared
 * object page, whose dirty state is reported as by the revoke.  The
 * mappings stay, and the next store through one of them faults.
 */
int
vmspace_object_page_write_protect(
	struct vm_object_page *object_page,
	uint32_t *observed_flags);

int
vmspace_pin_user_pages(
	struct vmspace *vm,
	uintptr_t address,
	size_t size,
	uint32_t required,
	struct vmspace_pinned_page *pages,
	size_t page_count);

void
vmspace_unpin_user_pages(
	struct vmspace_pinned_page *pages,
	size_t page_count);

int
vmspace_copy_to(
	struct vmspace *vm,
	uintptr_t destination,
	const void *source,
	size_t size);

int
vmspace_copy_from(
	struct vmspace *vm,
	void *destination,
	uintptr_t source,
	size_t size);

/*
 * Copies a user range within one page into kernel memory up to and
 * including its first NUL.  Reports in terminated the bytes copied with
 * the NUL, or 0 when the range holds none and was copied whole.
 */
int
vmspace_copy_string_from(
	struct vmspace *vm,
	char *destination,
	uintptr_t source,
	size_t size,
	size_t *terminated);

/*
 * Makes bytes written into an executable user range of a (possibly other)
 * address space visible to instruction fetch, through the frames' kernel
 * aliases.
 */
int
vmspace_sync_instructions(
	struct vmspace *vm,
	uintptr_t address,
	size_t size);

/*
 * Release a reference.  The ordinary form may sleep while destroying it.
 */
void
vmspace_put(
	struct vmspace *vm);

/*
 * Scheduler retirement uses the non-sleeping form; a reaper destroys it.
 */
void
vmspace_put_deferred(
	struct vmspace *vm);

/*
 * Registers a function that vmspace_destroy() calls after it has given back
 * every region's commit and the space itself, whoever drops the last
 * reference.  The caller holds a reference of its own, so the space cannot
 * be destroyed before the call returns.
 *
 * The function runs in the context that destroys the space and holds no
 * lock of the caller's: the process reaper, a parent's wait that took the
 * space off the reaper's queue, or any thread that drops the last
 * reference with vmspace_put() (exec, ptrace, the system devices, the user
 * copy helpers).  All of them may sleep.
 */
void
vmspace_set_teardown_hook(
	struct vmspace *vm,
	void (*hook)(void *),
	void *argument);

/*
 * A vfork child borrows its parent's space: vmspace_borrow_begin() counts it
 * while the lender still has a thread, vmspace_borrow_end() when the borrower
 * execs or ends (before it drops its own reference).  The space of an owner
 * that has borrowers gets no teardown hook: the last reference is the
 * borrower's, and the owner's wait does not wait for it.
 */
void
vmspace_borrow_begin(
	struct vmspace *vm);

void
vmspace_borrow_end(
	struct vmspace *vm);

int
vmspace_is_borrowed(
	struct vmspace *vm);

/*
 * Destroys, in the caller's context, the queued space that carries the
 * given teardown hook and argument, and reports how many it destroyed (zero
 * when none is queued: the reaper has it, or it is not queued yet).
 */
unsigned
vmspace_reap_owned(
	void (*hook)(void *),
	void *argument);

/*
 * Register the retained, non-sleeping wakeup used by the deferred reaper.
 * Registration is process-lifetime: notify and its argument must remain valid
 * until replaced.  Passing NULL unregisters it.
 */
void
vmspace_set_reaper_notify(
	void (*notify)(void *),
	void *argument);

unsigned
vmspace_reap_pending(void);

/*
 * The stage a teardown of an address space reached, for the report below.
 * It names the call the teardown last entered for a region, or the last
 * thing it finished.
 */
enum vmspace_destroy_stage {
	VMSPACE_DESTROY_NONE = 0,
	VMSPACE_DESTROY_FILE_CLOSE,
	VMSPACE_DESTROY_OBJECT_PUT,
	VMSPACE_DESTROY_SNAPSHOT_PUT,
	VMSPACE_DESTROY_DEVICE_PUT,
	VMSPACE_DESTROY_REGION_DONE,
};

/*
 * The state of the reaper's queue and of the teardowns now running, as one
 * look sees them: the spaces queued, the teardowns inside the call, and the
 * last stage reached with the start of its region.
 */
struct vmspace_reap_report {
	unsigned queued;
	unsigned destroying;
	unsigned stage;
	uint64_t region_start;
};

void
vmspace_reap_report(
	struct vmspace_reap_report *report);

/*
 * Writes back and destroys the file objects whose last mapping was released
 * while operations were in flight and that have since fallen idle.
 *
 * It runs on the calling thread and returns how many objects it handled.
 * The process reaper calls it.
 */
unsigned
vm_object_retire_pending(void);

/*
 * Registers the non-sleeping wakeup that tells the reaper such objects are
 * waiting.  Passing NULL unregisters it.
 */
void
vm_object_set_retire_notify(
	void (*notify)(void *),
	void *argument);

unsigned
vmspace_count(void);

/*
 * The memory a process uses, in bytes.  resident is every page in memory
 * that the space maps, and shared is the part of it that memory objects
 * (files and shared memory) hold.  The rest takes a walk of the pages:
 * proportional gives each page divided by the mappings it has, unique is
 * the pages with no other mapping, and swapped the pages on swap.
 */
struct vm_memory_usage {
	uint64_t resident;
	uint64_t shared;
	uint64_t proportional;
	uint64_t unique;
	uint64_t swapped;
};

/*
 * Reports the counts a space keeps, without a walk of its pages and
 * without a lock.
 */
void
vmspace_memory_counts(
	const struct vmspace *vm,
	struct vm_memory_usage *usage);

/*
 * Measures a space page by page, all the fields from the same walk, and
 * lets the locks go between batches.  EINTR for a caller that is ending,
 * and EAGAIN for a space that changes faster than it can be walked.
 */
int
vmspace_memory_measure(
	struct vmspace *vm,
	struct vm_memory_usage *usage);

int
vmspace_set_address_limit(
	struct vmspace *vm,
	uint64_t limit);

/*
 * Locks the pages of a user range in memory, rounded out to whole pages, and
 * faults them in.  An exempt caller is not held to the space's lock limit.
 */
int
vmspace_lock(
	struct vmspace *vm,
	uintptr_t start,
	size_t size,
	int exempt);

/*
 * Unlocks the pages of a user range, rounded out to whole pages.  Locking
 * does not nest: one unlock removes any number of locks.
 */
int
vmspace_unlock(
	struct vmspace *vm,
	uintptr_t start,
	size_t size);

/*
 * Reports per-page residency for a page-aligned chunk of a user address space.
 */
int
vmspace_mincore_chunk(
	struct vmspace *vm,
	uintptr_t start,
	size_t page_count,
	uint8_t *vec);

int
vmspace_set_data_limit(
	struct vmspace *vm,
	uint64_t limit);

/*
 * Returns the bytes a region counts against RLIMIT_DATA: its commit charge
 * when it is private memory that is not the main stack, else 0.
 */
uint64_t
vm_region_data_charge(
	unsigned flags,
	size_t commit_size);

/*
 * Returns nonzero when adding bytes to the bytes already counted stays within
 * a limit.  Adding nothing is always allowed, so that a limit set below what
 * is counted refuses growth and nothing else.
 */
int
vm_data_limit_allows(
	uint64_t used,
	uint64_t add,
	uint64_t limit);

/*
 * Sets the soft limit on the main stack's depth.  A higher limit charges the
 * extra commit it needs (the stack mapping is charged only to the soft limit)
 * and fails with ENOMEM, leaving the limit as it was, when the commit limit has
 * no room.  A lower limit gives nothing back.
 */
int
vmspace_set_stack_limit(
	struct vmspace *vm,
	uint64_t limit);

/*
 * Sets the most bytes of the space that may be locked in memory.  A lower
 * limit keeps what is locked now.  Returns 0, or EINVAL for no space or the
 * kernel's.
 */
int
vmspace_set_lock_limit(
	struct vmspace *vm,
	uint64_t limit);

uint64_t
vmspace_address_cap(void);

uint32_t
vm_page_effective_prot(
	const struct vm_page *page);

/*
 * Reports the protection that a mapping with these rights gets while a
 * store into it has to fault first: the same without write.  A mapping
 * with write alone becomes readable, since the HAL takes no mapping
 * without any right.  No rights at all stay none.
 */
uint32_t
vm_prot_without_store(
	uint32_t prot);

/*
 * Reports the protection one page is mapped with when its region has
 * prot: without write while the page is marked VM_MAPPING_COW.
 */
uint32_t
vm_mapping_prot(
	const struct vm_page *page,
	uint32_t prot);

int
vm_private_page_is_resident(
	const struct vm_page *page);

void
vm_page_replace_private(
	struct vm_page *page,
	struct vm_private_page *fresh);

/*
 * Success keeps a short backing operation active until the caller publishes
 * the new reverse/PTE metadata and calls vm_private_page_operation_end().
 */
int
vm_page_share_private(
	struct vm_page *source,
	struct vm_page *copy);

#endif
