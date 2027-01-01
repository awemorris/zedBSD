/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the page cache's note that instruction fetch follows a page's bytes
 * (VM_OBJECT_PAGE_ISYNCED) on the host.
 *
 * The kernel sources src/kern/vm/object-cache.c and src/kern/vm/object-fault.c
 * are included into this file, so vm_object_page_map_attr(),
 * vm_object_page_map_done(), vm_object_page_isync_drop() and the reclaim's
 * test of an idle clean page run as they are built, over objects and pages
 * this file lays out by hand.  Everything else they may call is replaced by
 * a stub that stops the test when it is reached.
 *
 * It checks that:
 *   - an executable mapping that cannot store sets the note after it was
 *     made, and a later one is given HAL_SPACE_ISYNCED;
 *   - the note does not keep a page from reclaim: an unmapped page with it
 *     (alone or with a remembered error) is idle and clean, both to the
 *     test itself and to the trim that detaches idle pages of an object;
 *   - a mapping that may store drops the note and marks the object as
 *     stored into at once, so that no mapping made before the store-capable
 *     one is recorded gets the hint or sets the note;
 *   - a drop between the preparation and the end of a mapping, a busy page,
 *     and an uncached, device or write-combining mapping set no note.
 *
 * Build and run from the top of the tree:
 *   clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
 *      -isystem $(clang -print-resource-dir)/include -DKERN_UAPI_NATIVE \
 *      -Iinclude -Iinclude/libc -Isrc \
 *      tests/vm-object-isync-host-test.c -o build/tmp/vm-object-isync-host-test
 *   build/tmp/vm-object-isync-host-test
 *
 * The last line is "vm-object-isync-host-test: PASS".
 */

#include "../src/kern/vm/object-cache.c"
#include "../src/kern/vm/object-fault.c"

void abort(void);

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			fflush(NULL);					\
			abort();					\
		}							\
	} while (0)

/* Stops the test in a function it does not expect to be called. */
static void
unexpected(
	const char *name)
{
	printf("FAIL: unexpected call of %s\n", name);
	fflush(NULL);
	abort();
}

/* The globals of the files that are not included. */
struct vm_object *shared_objects;
struct vm_object *object_hash[VM_OBJECT_HASH_BUCKETS];
unsigned object_count;
uint64_t object_use_generation;
uint64_t object_cache_floor;
atomic_uint_t object_pages;

/* The pages the stub index walks, in offset order, and what left it. */
#define TEST_PAGES	4U
static struct vm_object_page *index_pages[TEST_PAGES];
static unsigned index_count;
static unsigned removed;

/* The lock's balance: every lock taken is released. */
static int locks_held;

/* Takes a reference of the object, which no case here needs. */
void
vm_object_ref(
	struct vm_object *object)
{
	(void)object;
	unexpected("vm_object_ref");
}

/* Gives a reference of the object back, which no case here needs. */
void
vm_object_put(
	struct vm_object *object)
{
	(void)object;
	unexpected("vm_object_put");
}

/* Takes a reference of a file, which no case here needs. */
void
file_ref(
	struct file *file)
{
	(void)file;
	unexpected("file_ref");
}

/* Gives a reference of a file back, which no case here needs. */
int
file_close(
	struct file *file)
{
	(void)file;
	unexpected("file_close");

	/* Never reached. */
	return 0;
}

unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	(void)lock;
	locks_held++;
	return 0;
}

void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long enabled)
{
	(void)lock;
	(void)enabled;
	CHECK(locks_held > 0);
	locks_held--;
}

struct vm_object_page *
vm_object_page_at_or_after(
	const struct vm_object *object,
	uint64_t offset)
{
	unsigned index;

	(void)object;
	for (index = 0; index < index_count; index++) {
		if (index_pages[index] != NULL &&
		    (uint64_t)index_pages[index]->offset >= offset)
			return index_pages[index];
	}
	return NULL;
}

struct vm_object_page *
vm_object_page_after(
	const struct vm_object *object,
	const struct vm_object_page *page)
{
	unsigned index;

	(void)object;
	for (index = 0; index < index_count; index++) {
		if (index_pages[index] != NULL &&
		    index_pages[index]->offset > page->offset)
			return index_pages[index];
	}
	return NULL;
}

void
vm_object_page_index_remove(
	struct vm_object *object,
	struct vm_object_page *page)
{
	unsigned index;

	(void)object;
	for (index = 0; index < index_count; index++) {
		if (index_pages[index] == page) {
			index_pages[index] = NULL;
			removed++;
			return;
		}
	}
	unexpected("vm_object_page_index_remove of a page not in the index");
}

void
hal_fatal(
	const char *file,
	int line,
	const char *s)
{
	printf("FAIL: hal_fatal %s:%d: %s\n", file, line, s);
	fflush(NULL);
	abort();
	for (;;)
		;
}

/* Every other function the included files may call. */
int backing_mutation_begin_inode(struct inode *inode, struct backing_mutation_guard *guard) { (void)inode; (void)guard; unexpected(__func__); return 0; }
void backing_mutation_end(struct backing_mutation_guard *guard) { (void)guard; unexpected(__func__); }
int disk_media_status(const struct disk *disk) { (void)disk; unexpected(__func__); return 0; }
int file_io_begin(struct file *file, enum file_io_kind kind, off_t offset, unsigned internal_flags, struct file_io *io) { (void)file; (void)kind; (void)offset; (void)internal_flags; (void)io; unexpected(__func__); return 0; }
void file_io_end(struct file_io *io) { (void)io; unexpected(__func__); }
ssize_t file_io_transfer(struct file_io *io, void *buffer, size_t length) { (void)io; (void)buffer; (void)length; unexpected(__func__); return 0; }
struct inode *file_vm_inode(struct file *file) { (void)file; unexpected(__func__); return NULL; }
void *hal_pmem_to_kernel(hal_physaddr_t paddr) { (void)paddr; unexpected(__func__); return NULL; }
void kern_free(void *pointer) { (void)pointer; unexpected(__func__); }
void *kern_malloc(size_t size) { (void)size; unexpected(__func__); return NULL; }
void vm_metadata_enter(void) { unexpected(__func__); }
void vm_metadata_leave(void) { unexpected(__func__); }
int vm_metadata_owned(void) { unexpected(__func__); return 0; }
struct vm_object_page *vm_object_alloc_page(struct vm_object *object, off_t offset, int optional) { (void)object; (void)offset; (void)optional; unexpected(__func__); return NULL; }
int vm_object_can_destroy(struct vm_object *object) { (void)object; unexpected(__func__); return 0; }
void vm_object_clear_page_dirty_locked(struct vm_object_page *page) { (void)page; unexpected(__func__); }
size_t vm_object_clock_count(void) { unexpected(__func__); return 0; }
int vm_object_clock_offer_locked(size_t *budget, struct vm_object_page **page, struct vm_object **owner, off_t *offset) { (void)budget; (void)page; (void)owner; (void)offset; unexpected(__func__); return 0; }
void vm_object_destroy(struct vm_object *object) { (void)object; unexpected(__func__); }
struct vm_object *vm_object_find_by_inode_locked(struct inode *inode) { (void)inode; unexpected(__func__); return NULL; }
struct vm_object_page *vm_object_find_page(struct vm_object *object, off_t offset) { (void)object; (void)offset; unexpected(__func__); return NULL; }
void vm_object_free_page(struct vm_object_page *page) { (void)page; unexpected(__func__); }
int vm_object_get_shared_internal(struct file *file, struct vm_object **result, int cache_only) { (void)file; (void)result; (void)cache_only; unexpected(__func__); return 0; }
int vm_object_has_dirty_pages_locked(struct vm_object *object) { (void)object; unexpected(__func__); return 0; }
unsigned vm_object_hash_index(const struct inode *inode) { (void)inode; unexpected(__func__); return 0; }
int vm_object_inode_cacheable(const struct inode *inode) { (void)inode; unexpected(__func__); return 0; }
int vm_object_io_read_pages(struct inode *inode, off_t base, struct vm_object_page *const *pages, unsigned count, size_t length, const struct io_context *context, vm_object_read_fallback fallback, void *argument) { (void)inode; (void)base; (void)pages; (void)count; (void)length; (void)context; (void)fallback; (void)argument; unexpected(__func__); return 0; }
void vm_object_operation_end(struct vm_object *object) { (void)object; unexpected(__func__); }
void vm_object_page_index_insert(struct vm_object *object, struct vm_object_page *page) { (void)object; (void)page; unexpected(__func__); }
int vm_object_page_overlaps(const struct vm_object_page *page, uint64_t start, uint64_t end) { (void)page; (void)start; (void)end; unexpected(__func__); return 0; }
void vm_object_page_store_mark(struct vm_object_page *page) { (void)page; unexpected(__func__); }
void vm_object_page_touch(struct vm_object_page *page) { (void)page; unexpected(__func__); }
bool vm_object_registry_lock(void) { unexpected(__func__); return false; }
void vm_object_registry_unlock(bool enabled) { (void)enabled; unexpected(__func__); }
void vm_object_release_page_storage(struct vm_object_page *page) { (void)page; unexpected(__func__); }
int vm_object_sync_range_internal(struct vm_object *object, off_t offset, size_t size, int flags, int detaching, int resize_owner, off_t resize_target) { (void)object; (void)offset; (void)size; (void)flags; (void)detaching; (void)resize_owner; (void)resize_target; unexpected(__func__); return 0; }
int vm_object_unlink_locked(struct vm_object *object) { (void)object; unexpected(__func__); return 0; }
int vm_object_unlink_page_locked(struct vm_object_page **head, struct vm_object_page *page) { (void)head; (void)page; unexpected(__func__); return 0; }
unsigned vm_reclaim_object_fault_reserve(void) { unexpected(__func__); return 0; }
int vm_reclaim_direct(struct vm_page *avoid) { (void)avoid; unexpected(__func__); return 0; }
void vm_reclaim_wait_free(void) { unexpected(__func__); }
uint64_t waitq_sequence(const struct wait_queue *queue) { (void)queue; unexpected(__func__); return 0; }
int waitq_sleep(struct wait_queue *queue, struct spinlock *condition_lock, uint64_t observed, uint64_t deadline, unsigned flags) { (void)queue; (void)condition_lock; (void)observed; (void)deadline; (void)flags; unexpected(__func__); return 0; }
void waitq_wake_all(struct wait_queue *queue) { (void)queue; unexpected(__func__); }

#define RX	((uint32_t)(HAL_SPACE_READ | HAL_SPACE_EXEC))

/* Lays out a resident page of an object, clean and referenced by nothing. */
static void
page_init(
	struct vm_object_page *page,
	struct vm_object *object,
	off_t offset)
{
	kern_memset(page, 0, sizeof(*page));
	page->owner = object;
	page->offset = offset;
	page->pmem.size = PAGE_SIZE;
}

/* Maps a page as a fault does, and reports the attributes it mapped with. */
static uint32_t
map_page(
	struct vm_object_page *page,
	uint32_t attr)
{
	uint32_t prepared;
	unsigned stamp;

	prepared = vm_object_page_map_attr(page, attr, &stamp);
	vm_object_page_map_done(page, prepared, stamp);
	return prepared;
}

/* An executable mapping sets the note, a later one is hinted, and an unmapped page with it is reclaimable. */
static void
test_note_and_reclaim(void)
{
	static struct vm_object object;
	static struct vm_object_page page;
	uint32_t attr;

	page_init(&page, &object, 0);

	/* The first executable mapping has no hint and leaves the note. */
	attr = map_page(&page, RX);
	CHECK(attr == RX);
	CHECK(page.flags == VM_OBJECT_PAGE_ISYNCED);

	/* A later one is told the instruction stream already follows the page. */
	attr = map_page(&page, RX);
	CHECK(attr == (RX | HAL_SPACE_ISYNCED));
	CHECK(page.flags == VM_OBJECT_PAGE_ISYNCED);

	/* While it is mapped, held or pinned, the page is in use. */
	page.mapping_count = 1;
	CHECK(object_page_idle_clean(&page) == 0);
	page.mapping_count = 0;
	page.hold_count = 1;
	CHECK(object_page_idle_clean(&page) == 0);
	page.hold_count = 0;

	/* Unmapped, the note alone does not keep it from reclaim. */
	CHECK(object_page_idle_clean(&page) == 1);

	/* Neither does the note with a remembered error. */
	page.flags |= VM_OBJECT_PAGE_ERROR;
	CHECK(object_page_idle_clean(&page) == 1);

	/* A dirty or busy page with the note is still in use. */
	page.flags = VM_OBJECT_PAGE_ISYNCED | VM_OBJECT_PAGE_DIRTY;
	CHECK(object_page_idle_clean(&page) == 0);
	page.flags = VM_OBJECT_PAGE_ISYNCED | VM_OBJECT_PAGE_BUSY;
	CHECK(object_page_idle_clean(&page) == 0);
}

/* The trim of an object detaches its unmapped pages that have the note. */
static void
test_trim_detaches_noted_pages(void)
{
	static struct vm_object object;
	static struct vm_object_page pages[TEST_PAGES];
	struct vm_object_page *retired;
	size_t freed;
	unsigned index;

	/* Four pages: noted, noted and dirty, noted and mapped, plain. */
	for (index = 0; index < TEST_PAGES; index++) {
		page_init(&pages[index], &object, (off_t)index * PAGE_SIZE);
		index_pages[index] = &pages[index];
	}
	index_count = TEST_PAGES;
	removed = 0;
	(void)map_page(&pages[0], RX);
	(void)map_page(&pages[1], RX);
	pages[1].flags |= VM_OBJECT_PAGE_DIRTY;
	(void)map_page(&pages[2], RX);
	pages[2].mapping_count = 1;
	CHECK(pages[0].flags == VM_OBJECT_PAGE_ISYNCED);
	CHECK(pages[2].flags == VM_OBJECT_PAGE_ISYNCED);

	/* Asks for more than the object has. */
	retired = NULL;
	freed = object_detach_idle_pages_locked(&object, 0,
	    (size_t)TEST_PAGES * PAGE_SIZE, &retired);

	/* The noted page and the plain one leave; the dirty and the mapped one stay. */
	CHECK(freed == 2U * PAGE_SIZE);
	CHECK(removed == 2U);
	CHECK(index_pages[0] == NULL);
	CHECK(index_pages[1] == &pages[1]);
	CHECK(index_pages[2] == &pages[2]);
	CHECK(index_pages[3] == NULL);
	CHECK(retired == &pages[3]);
	CHECK(retired->next == &pages[0]);
	CHECK(pages[0].next == NULL);
	index_count = 0;
}

/* A mapping that may store drops the note and marks the object at once. */
static void
test_store_capable_mapping(void)
{
	static struct vm_object object;
	static struct vm_object_page page;
	uint32_t attr;
	uint32_t prepared;
	unsigned stamp;
	unsigned drops;

	page_init(&page, &object, 0);
	(void)map_page(&page, RX);
	CHECK(page.flags == VM_OBJECT_PAGE_ISYNCED);

	/* An executable mapping prepared before the store-capable one. */
	prepared = vm_object_page_map_attr(&page, RX, &stamp);
	CHECK(prepared == (RX | HAL_SPACE_ISYNCED));

	/* The store-capable mapping drops the note and marks the object before it is recorded. */
	drops = page.isync_drops;
	attr = vm_object_page_map_attr(&page, HAL_SPACE_READ | HAL_SPACE_WRITE, &stamp);
	CHECK(attr == (HAL_SPACE_READ | HAL_SPACE_WRITE));
	CHECK((page.flags & VM_OBJECT_PAGE_ISYNCED) == 0);
	CHECK(page.isync_drops == drops + 1U);
	CHECK(object.store_mapped == 1);

	/* Until it goes, no executable mapping is hinted or sets the note. */
	attr = map_page(&page, RX);
	CHECK(attr == RX);
	CHECK((page.flags & VM_OBJECT_PAGE_ISYNCED) == 0);

	/* With the object's last mapping gone, the note comes back. */
	object.store_mapped = 0;
	attr = map_page(&page, RX);
	CHECK(attr == RX);
	CHECK(page.flags == VM_OBJECT_PAGE_ISYNCED);

	/* A mapping that may both store and execute never sets the note. */
	attr = map_page(&page, RX | HAL_SPACE_WRITE);
	CHECK(attr == (RX | HAL_SPACE_WRITE));
	CHECK((page.flags & VM_OBJECT_PAGE_ISYNCED) == 0);
	CHECK(object.store_mapped == 1);
}

/* What keeps a mapping from setting the note. */
static void
test_no_note(void)
{
	static struct vm_object object;
	static struct vm_object_page page;
	static const uint32_t uncached[] = {
		HAL_SPACE_NOCACHE, HAL_SPACE_DEVICE, HAL_SPACE_WC,
	};
	uint32_t prepared;
	unsigned stamp;
	unsigned index;

	page_init(&page, &object, 0);

	/* A drop between the preparation and the end. */
	prepared = vm_object_page_map_attr(&page, RX, &stamp);
	vm_object_page_isync_drop(&page);
	vm_object_page_map_done(&page, prepared, stamp);
	CHECK((page.flags & VM_OBJECT_PAGE_ISYNCED) == 0);

	/* A page a transaction owns. */
	prepared = vm_object_page_map_attr(&page, RX, &stamp);
	page.flags = VM_OBJECT_PAGE_BUSY;
	vm_object_page_map_done(&page, prepared, stamp);
	CHECK(page.flags == VM_OBJECT_PAGE_BUSY);
	page.flags = 0;

	/* A mapping that neither stores nor executes. */
	CHECK(map_page(&page, HAL_SPACE_READ) == HAL_SPACE_READ);
	CHECK(page.flags == 0);

	/* A hint the caller passed is never kept. */
	CHECK(map_page(&page, HAL_SPACE_READ | HAL_SPACE_ISYNCED) == HAL_SPACE_READ);

	/* An uncached, device or write-combining executable mapping. */
	for (index = 0; index < sizeof(uncached) / sizeof(uncached[0]); index++) {
		prepared = map_page(&page, RX | uncached[index]);
		CHECK(prepared == (RX | uncached[index]));
		CHECK((page.flags & VM_OBJECT_PAGE_ISYNCED) == 0);
	}

	/* An ordinary one still does. */
	(void)map_page(&page, RX);
	CHECK(page.flags == VM_OBJECT_PAGE_ISYNCED);

	/* A page no object owns has nothing to note under. */
	page_init(&page, NULL, 0);
	CHECK(map_page(&page, RX) == RX);
	CHECK(page.flags == 0);
}

int
main(void)
{
	test_note_and_reclaim();
	test_trim_detaches_noted_pages();
	test_store_capable_mapping();
	test_no_note();
	CHECK(locks_held == 0);

	printf("vm-object-isync-host-test: PASS\n");
	return 0;
}
