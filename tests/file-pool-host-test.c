/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the pool of open files on the host.
 *
 * The kernel source src/kern/vfs/file.c is included into this file, so the
 * pool functions (the limit for a machine's memory, the chunked table, the
 * free list, and the places kept for the superuser) run as they are built.
 * Only what they call outside the file is replaced here.  The rest of
 * file.c is in the object file too; it is not called, and the linker drops
 * it with --gc-sections, so nothing it needs is defined.
 *
 * It checks the limit table, that a pool of 256 places gives 256 to a
 * privileged taker and one place fewer than the reserve to anyone else,
 * that chunks are taken only as places are needed, that a failing chunk
 * allocation reports NULL and leaves the pool able to try again, that the
 * count and the walk over taken places follow gives and takes, that a taker
 * that finds the last chunk being taken waits for it, and, over a long random
 * run, that the count equals the places really held.
 *
 * It also calls the three ways a description is asked for (an open by a
 * credential, a pseudo file, an open of a resolved path) with a pool filled
 * to its reserve, and checks which of them may take the reserve, and which
 * give the page cache's handles back first.  The calls beyond them (the
 * lookup, the inode) are stubs that report nothing found.
 *
 * Build and run from the top of the tree:
 *   clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
 *      -isystem $(clang -print-resource-dir)/include -DKERN_UAPI_NATIVE \
 *      -Iinclude -Iinclude/libc -Isrc -fsanitize=address,undefined \
 *      -ffunction-sections -fdata-sections tests/file-pool-host-test.c \
 *      -Wl,--gc-sections -o build/tmp/file-pool-host-test
 *   build/tmp/file-pool-host-test
 *
 * The last line is "file-pool-host-test: PASS".
 */

/*
 * A taker that finds the last chunk being taken looks again after a relax;
 * the test makes that relax do what the other taker would have done.
 */
#include "kern/atomic.h"
#include "hal/hal.h"
#undef hal_atomic_relax
#define hal_atomic_relax() test_relax()
static void test_relax(void);

#include "../src/kern/vfs/file.c"

int printf(const char *, ...);
void abort(void);
void *calloc(unsigned long, unsigned long);
void *aligned_alloc(unsigned long, unsigned long);
void free(void *);

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			fflush(NULL);					\
			abort();					\
		}							\
	} while (0)

/* How many chunks a pool of n places is taken in. */
#define CHUNKS_FOR(n) (((n) + FILE_POOL_CHUNK - 1U) / FILE_POOL_CHUNK)

/* What the stubs saw, and what they are told to do. */
static unsigned alloc_calls;
static unsigned release_calls;
static unsigned calloc_calls;
static size_t calloc_largest;
static unsigned pmem_alloc_calls;
static unsigned pmem_free_calls;
static size_t pmem_alloc_size;
static size_t pmem_alloc_align;
static size_t pmem_free_size;
static hal_physaddr_t pmem_free_paddr;
static int pmem_alloc_fails;
/* The books of the kernel's memory: the pages counted, and the claim refused or not. */
static long books_pinned;
static long books_inflight;
static int books_refuse;
static int pmem_to_kernel_fails;
static unsigned preempt_depth;
static unsigned alloc_saw_preempt_on;
static unsigned alloc_fail_after;
static int alloc_fail_enabled;
static int alloc_fail_call = -1;
static unsigned relax_calls;
static int relax_ends_grower;
static int nested_take;
static int nested_other_grower;
static struct file *nested_result;
static unsigned long stub_physical_total;
static unsigned log_calls;
static int log_says_boot_parameter;
static struct ucred stub_cred;
static int stub_have_cred;

unsigned long
spin_lock_irqsave(struct spinlock *lock)
{ (void)lock; return 0; }
void
spin_unlock_irqrestore(struct spinlock *lock, unsigned long irq)
{ (void)lock; (void)irq; }
int
mutex_init(struct mutex *mutex, enum lock_rank rank, const char *name)
{ (void)mutex; (void)rank; (void)name; return 0; }
void
kern_memstat(struct kern_memstat *statistics)
{
	kern_memset(statistics, 0, sizeof(*statistics));
	statistics->physical_total = stub_physical_total;
}
void
kern_logf(const char *format, ...)
{
	__builtin_va_list arguments;
	const char *suffix;

	/* The line of the file table says whether a boot parameter set it. */
	log_calls++;
	log_says_boot_parameter = 0;
	if (kern_strcmp(format, "kern: file table holds up to %u open files%s\n") == 0) {
		__builtin_va_start(arguments, format);
		(void)__builtin_va_arg(arguments, unsigned);
		suffix = __builtin_va_arg(arguments, const char *);
		__builtin_va_end(arguments);
		log_says_boot_parameter = kern_strcmp(suffix, " (boot parameter)") == 0;
	}
}
void *
kern_calloc(unsigned long count, unsigned long size)
{
	calloc_calls++;
	if (count * size > calloc_largest)
		calloc_largest = count * size;
	return calloc(count, size);
}

/*
 * The page allocator.  Its pages start full of 0xA5 so that a chunk that is
 * not cleared shows, and its address is the pointer itself.
 */
int
hal_pmem_alloc(size_t size, size_t align, hal_physaddr_t *block)
{
	void *memory;

	pmem_alloc_calls++;
	pmem_alloc_size = size;
	pmem_alloc_align = align;
	if (pmem_alloc_fails)
		return HAL_ERR_NOMEM;
	memory = aligned_alloc(align, (size + align - 1U) / align * align);
	if (memory == NULL)
		return HAL_ERR_NOMEM;
	kern_memset(memory, 0xA5, size);
	*block = (hal_physaddr_t)memory;
	return HAL_OK;
}
void *
hal_pmem_to_kernel(hal_physaddr_t paddr)
{ return pmem_to_kernel_fails ? NULL : (void *)paddr; }
int
hal_pmem_free(hal_physaddr_t *block, size_t size)
{
	pmem_free_calls++;
	pmem_free_size = size;
	pmem_free_paddr = *block;
	free((void *)*block);
	return HAL_OK;
}

int
vm_phys_kernel_take(size_t pages)
{
	if (books_refuse)
		return ENOMEM;
	books_pinned += (long)pages;
	books_inflight += (long)pages;
	return 0;
}
void
vm_phys_kernel_settle(size_t pages)
{ books_inflight -= (long)pages; }
void
vm_phys_kernel_cancel(size_t pages)
{
	books_inflight -= (long)pages;
	books_pinned -= (long)pages;
}
void
vm_phys_kernel_freed(size_t pages)
{ books_pinned -= (long)pages; }

/* Preemption: off while a chunk is being taken, and never left off. */
void
kern_preempt_disable(void)
{ preempt_depth++; }
void
kern_preempt_enable(void)
{
	CHECK(preempt_depth > 0U);
	preempt_depth--;
}
void
kern_free(void *pointer)
{ free(pointer); }
/* The boot parameter file.limit=, or none. */
static const char *stub_file_limit;
static struct kern_boot_parameters stub_parameters;
static int stub_have_parameters;

const struct kern_boot_parameters *
kern_boot_parameters_current(void)
{ return stub_have_parameters ? &stub_parameters : NULL; }
const char *
kern_boot_parameters_value(const struct kern_boot_parameters *parameters,
    enum kern_boot_parameter_key key)
{
	if (parameters != &stub_parameters ||
	    key != KERN_BOOT_PARAMETER_FILE_LIMIT)
		return NULL;
	return stub_file_limit;
}
const struct ucred *
cred_current(void)
{ return stub_have_cred ? &stub_cred : NULL; }
int
cred_is_superuser(const struct ucred *cred)
{ return cred != NULL && cred->euid == 0; }

/*
 * What the open paths call on the way once they hold a place.  Every test
 * here ends them before a file is made, or closes the file at once, so none
 * of these has a result to give.
 */
void backing_claim_release(struct backing_claim *claim)
{ (void)claim; }
int filedesc_get_file(struct filedesc *fd, int descriptor, struct file **result)
{ (void)fd; (void)descriptor; (void)result; return EBADF; }
int inode_create(struct inode *i, const struct componentname *n,
    const struct inode_creation_request *request, struct inode **r)
{ (void)i; (void)n; (void)request; (void)r; return EIO; }
int inode_creation_request_system(enum inode_type type, mode_t mode, uid_t uid,
    gid_t gid, dev_t rdev, struct inode_creation_request *request)
{ (void)type; (void)mode; (void)uid; (void)gid; (void)rdev; (void)request;
  return EIO; }
int inode_creation_request_user(struct inode *parent, const struct ucred *cred,
    enum inode_type type, mode_t mode, dev_t rdev, void *special,
    struct inode_creation_request *request)
{ (void)parent; (void)cred; (void)type; (void)mode; (void)rdev; (void)special;
  (void)request; return EIO; }
int inode_lookup_casefold(struct inode *directory,
    const struct componentname *name, struct inode **result)
{ (void)directory; (void)name; (void)result; return ENOENT; }
void inode_release(struct inode *inode)
{ (void)inode; }
int inode_truncate_limited_cred(struct inode *i, off_t size,
    uint64_t growth_limit, const struct ucred *cred, int *limit_exceeded)
{ (void)i; (void)size; (void)growth_limit; (void)cred; (void)limit_exceeded;
  return EIO; }
int inode_write_access_begin(struct inode *inode)
{ (void)inode; return 0; }
void inode_write_access_end(struct inode *inode)
{ (void)inode; }
void mount_vfs_transaction_enter(struct mount *mountp)
{ (void)mountp; }
void mount_vfs_transaction_leave(struct mount *mountp)
{ (void)mountp; }
int namei_path_create_at(struct cwdinfo *context, const char *path,
    unsigned flags, struct path *result, struct path *parent,
    struct componentname *last, char storage[NAME_MAX + 1U])
{ (void)context; (void)path; (void)flags; (void)result; (void)parent;
  (void)last; (void)storage; return ENOENT; }
void record_lock_release_file(struct file *file)
{ (void)file; }
struct thread *thread_current(void)
{ return NULL; }
int vfs_access(const struct inode *inode, const struct ucred *cred, int requested)
{ (void)inode; (void)cred; (void)requested; return 0; }

/* The table allocator the pool is given. */
static void *
test_alloc(size_t size)
{
	return calloc(1, size);
}

/* The chunk allocator the pool is given: counts, can fail, and can be re-entered. */
static void *
test_chunk_alloc(hal_physaddr_t *paddr)
{
	void *chunk;
	unsigned call;

	call = alloc_calls++;

	/* A chunk is taken with preemption off, by a taker counted as growing. */
	if (preempt_depth == 0U || file_pool.growing == 0U)
		alloc_saw_preempt_on++;
	if (alloc_fail_enabled && call >= alloc_fail_after)
		return NULL;

	/* Another taker comes in while this chunk is being taken. */
	if (nested_take) {
		nested_take = 0;
		if (nested_other_grower) {
			/* A third taker is taking a chunk too, and fails at it. */
			nested_other_grower = 0;
			file_pool.growing++;
			relax_ends_grower = 1;
		}
		nested_result = file_pool_take(1);
	}
	if (alloc_fail_call >= 0 && (int)call == alloc_fail_call)
		return NULL;
	chunk = calloc(1, FILE_POOL_CHUNK * sizeof(struct file_pool_slot));
	*paddr = (hal_physaddr_t)chunk;
	return chunk;
}

static void
test_relax(void)
{
	relax_calls++;

	/* The taker the others wait for gives up: its chunk is not coming. */
	if (relax_ends_grower) {
		relax_ends_grower = 0;
		file_pool.growing--;
	}
}

static void
test_release(void *pointer)
{
	release_calls++;
	free(pointer);
}

static void
test_chunk_release(void *chunk, hal_physaddr_t paddr)
{
	CHECK((hal_physaddr_t)chunk == paddr);
	release_calls++;
	free(chunk);
}

/* Starts a fresh pool of limit places. */
static void
pool_fresh(size_t limit)
{
	alloc_fail_enabled = 0;
	alloc_fail_call = -1;
	relax_ends_grower = 0;
	nested_other_grower = 0;

	/* A test may leave places taken; the pool they came from goes away. */
	file_pool.used = 0;
	CHECK(preempt_depth == 0U);
	CHECK(file_pool_setup(limit, test_alloc, test_release, test_chunk_alloc,
	    test_chunk_release) == 0);

	/* The table of the chunks is taken by the setup; only chunks are counted. */
	alloc_calls = 0;
	alloc_saw_preempt_on = 0;
	release_calls = 0;
}

/* Gives a pool up: every chunk and the table of them, and the pool is empty. */
static void
pool_teardown(void)
{
	file_pool_release_all(&file_pool);
	kern_memset(&file_pool, 0, sizeof(file_pool));
}

static unsigned visited;
static void
count_visit(struct file *file)
{
	(void)file;
	visited++;
}

static void
test_limit_table(void)
{
	/* No memory and little memory give the least table. */
	CHECK(file_pool_limit_for_memory(0) == KERN_FILE_MAX);
	CHECK(file_pool_limit_for_memory(16ULL * 1024 * 1024) == KERN_FILE_MAX);

	/* 1 GiB gives one place for every 64 KiB. */
	CHECK(file_pool_limit_for_memory(1ULL << 30) == 16384U);
	CHECK(file_pool_limit_for_memory(4ULL << 30) == 65536U);

	/* A real machine: 8259325952 bytes gives 126027 places. */
	CHECK(file_pool_limit_for_memory(8259325952ULL) == 126027U);

	/* The largest table is 1048576 places, from 64 GiB up. */
	CHECK(file_pool_limit_for_memory(64ULL << 30) == 1048576U);
	CHECK(file_pool_limit_for_memory(1ULL << 40) == 1048576U);
	CHECK(file_pool_limit_for_memory(~0ULL) == 1048576U);
}

static void
test_reserve(void)
{
	/* A thirty-second of the pool, at least 32, a quarter of a tiny pool at most. */
	CHECK(file_pool_reserve_for(256U) == 32U);
	CHECK(file_pool_reserve_for(2048U) == 64U);
	CHECK(file_pool_reserve_for(64U) == 16U);
	CHECK(file_pool_reserve_for(1048576U) == 32768U);
	CHECK(file_pool_reserve_for(16384U) == 512U);
}

static void
test_limit_and_reserve(void)
{
	struct file *taken[256];
	unsigned i;

	pool_fresh(256U);
	CHECK(file_pool.chunk_max == CHUNKS_FOR(256U));
	CHECK(file_pool.limit == 256U);
	CHECK(file_pool.reserve == 32U);
	CHECK(file_pool_used() == 0U);

	/* A user takes 224 places, and the reserve is left. */
	for (i = 0; i < 224U; i++) {
		taken[i] = file_pool_take(0);
		CHECK(taken[i] != NULL);
	}
	CHECK(file_pool_take(0) == NULL);
	CHECK(file_pool_used() == 224U);

	/* The superuser takes the reserve, up to 256, and no more. */
	for (i = 224U; i < 256U; i++) {
		taken[i] = file_pool_take(1);
		CHECK(taken[i] != NULL);
	}
	CHECK(file_pool_take(1) == NULL);
	CHECK(file_pool_take(0) == NULL);
	CHECK(file_pool_used() == 256U);
	CHECK(alloc_calls == CHUNKS_FOR(256U));

	/* All 256 places are different. */
	for (i = 0; i < 256U; i++) {
		unsigned j;

		for (j = i + 1U; j < 256U; j++)
			CHECK(taken[i] != taken[j]);
	}

	/* One given back is one that can be taken, by a privileged taker. */
	file_pool_put(taken[10]);
	CHECK(file_pool_used() == 255U);
	CHECK(file_pool_take(0) == NULL);
	taken[10] = file_pool_take(1);
	CHECK(taken[10] != NULL);
	CHECK(file_pool_take(1) == NULL);

	/* Giving back to just under the reserve lets a user take again. */
	for (i = 0; i < 33U; i++)
		file_pool_put(taken[i]);
	CHECK(file_pool_used() == 223U);
	taken[0] = file_pool_take(0);
	CHECK(taken[0] != NULL);
	CHECK(file_pool_take(0) == NULL);
	CHECK(alloc_calls == CHUNKS_FOR(256U));

	/* Gives everything back. */
	for (i = 0; i < 256U; i++) {
		if (i >= 1U && i < 33U)
			continue;
		file_pool_put(taken[i]);
	}
	CHECK(file_pool_used() == 0U);
}

/* A pool whose limit is no whole number of chunks still holds exactly its limit. */
static void
test_exact_limit(void)
{
	struct file *taken[112];
	unsigned i;

	pool_fresh(100U);
	CHECK(file_pool.limit == 100U);
	CHECK(file_pool.chunk_max == CHUNKS_FOR(100U));
	CHECK(file_pool.reserve == 25U);
	for (i = 0; i < 75U; i++) {
		taken[i] = file_pool_take(0);
		CHECK(taken[i] != NULL);
	}
	CHECK(file_pool_take(0) == NULL);
	for (i = 75U; i < 100U; i++) {
		taken[i] = file_pool_take(1);
		CHECK(taken[i] != NULL);
	}
	CHECK(file_pool_take(1) == NULL);
	CHECK(file_pool_used() == 100U);
	for (i = 0; i < 100U; i++)
		file_pool_put(taken[i]);
	CHECK(file_pool_used() == 0U);
}

/* A chunk is never more than one page of memory. */
static void
test_chunk_bytes(void)
{
	struct file *taken[3 * 64];
	unsigned i;

	CHECK(FILE_POOL_CHUNK >= 1U);
	CHECK(FILE_POOL_CHUNK * sizeof(struct file_pool_slot) <= KERN_PAGE_SIZE);
	CHECK((FILE_POOL_CHUNK + 1U) * sizeof(struct file_pool_slot) >
	    KERN_PAGE_SIZE);
	pool_fresh(1024U);
	for (i = 0; i < 3U * 64U; i++)
		taken[i] = file_pool_take(1);
	CHECK(alloc_calls > 1U);
	CHECK(alloc_saw_preempt_on == 0U);
	for (i = 0; i < 3U * 64U; i++)
		file_pool_put(taken[i]);
}

static void
test_chunks_on_demand(void)
{
	struct file *taken[200];
	unsigned i;

	pool_fresh(256U);
	CHECK(alloc_calls == 0U);
	for (i = 0; i < 130U; i++) {
		taken[i] = file_pool_take(1);
		CHECK(taken[i] != NULL);
		/* The chunks taken are those the places taken need. */
		CHECK(alloc_calls == (i + FILE_POOL_CHUNK) / FILE_POOL_CHUNK);
	}
	CHECK(alloc_calls == CHUNKS_FOR(130U));
	CHECK(file_pool.chunk_count == CHUNKS_FOR(130U));

	/* Places given back are used again before another chunk is taken. */
	for (i = 0; i < 130U; i++)
		file_pool_put(taken[i]);
	for (i = 0; i < 130U; i++) {
		taken[i] = file_pool_take(1);
		CHECK(taken[i] != NULL);
	}
	CHECK(alloc_calls == CHUNKS_FOR(130U));

	/* Giving the pool up releases every chunk and the table of them. */
	for (i = 0; i < 130U; i++)
		file_pool_put(taken[i]);
	CHECK(file_pool_used() == 0U);
	release_calls = 0;
	pool_teardown();
	CHECK(release_calls == CHUNKS_FOR(130U) + 1U);
	CHECK(file_pool.chunks == NULL);
}

static void
test_alloc_failure(void)
{
	struct file *first;
	struct file *again;
	unsigned i;

	/* The first chunk cannot be had: NULL, and nothing is left growing. */
	pool_fresh(256U);
	alloc_fail_enabled = 1;
	alloc_fail_after = 0;
	CHECK(file_pool_take(1) == NULL);
	CHECK(file_pool.growing == 0U);
	CHECK(file_pool.chunk_count == 0U);
	CHECK(file_pool_used() == 0U);

	/* The memory comes back: the next take works. */
	alloc_fail_enabled = 0;
	first = file_pool_take(1);
	CHECK(first != NULL);
	CHECK(file_pool.chunk_count == 1U);

	/* A later chunk cannot be had: the places of the first still serve. */
	alloc_fail_enabled = 1;
	alloc_fail_after = 0;
	for (i = 1; i < FILE_POOL_CHUNK; i++)
		CHECK(file_pool_take(1) != NULL);
	CHECK(file_pool_take(1) == NULL);
	CHECK(file_pool.growing == 0U);
	file_pool_put(first);
	again = file_pool_take(1);
	CHECK(again == first);
	alloc_fail_enabled = 0;
	CHECK(file_pool_take(1) != NULL);
	CHECK(file_pool.chunk_count == 2U);
}

static void
test_growing_counts(void)
{
	struct file *taken;
	unsigned i;

	/* A taker that arrives while a chunk is being taken takes its own. */
	pool_fresh(2U * FILE_POOL_CHUNK);
	nested_take = 1;
	nested_result = NULL;
	taken = file_pool_take(1);
	CHECK(taken != NULL);
	CHECK(nested_result != NULL);
	CHECK(nested_result != taken);
	CHECK(file_pool.growing == 0U);
	CHECK(file_pool.chunk_count == 2U);
	CHECK(alloc_calls == 2U);
	CHECK(relax_calls == 0U);

	/* The pool holds all its places, and no more. */
	for (i = 2; i < 2U * FILE_POOL_CHUNK; i++)
		CHECK(file_pool_take(1) != NULL);
	CHECK(file_pool_take(1) == NULL);
	CHECK(relax_calls == 0U);
}

/*
 * A taker that finds no place free, and every chunk the pool may have being
 * taken, waits for the one taking it instead of reporting a full pool.
 */
static void
test_last_chunk_wait(void)
{
	struct file *taken;
	unsigned i;

	pool_fresh(2U * FILE_POOL_CHUNK);
	nested_take = 1;
	nested_other_grower = 1;
	nested_result = NULL;
	relax_calls = 0;
	taken = file_pool_take(1);
	CHECK(taken != NULL);
	CHECK(nested_result != NULL);
	CHECK(relax_calls == 1U);
	CHECK(file_pool.growing == 0U);
	CHECK(file_pool.chunk_count == 2U);
	for (i = 2; i < 2U * FILE_POOL_CHUNK; i++)
		CHECK(file_pool_take(1) != NULL);

	/* A pool that is full with nothing being taken does not wait. */
	relax_calls = 0;
	CHECK(file_pool_take(1) == NULL);
	CHECK(relax_calls == 0U);
}

/* A taker whose chunk cannot be had finds the places another one brought. */
static void
test_failed_chunk_sees_free_list(void)
{
	struct file *taken;

	pool_fresh(2U * FILE_POOL_CHUNK);
	nested_take = 1;
	nested_result = NULL;
	alloc_fail_call = 0;
	taken = file_pool_take(1);
	alloc_fail_call = -1;
	CHECK(taken != NULL);
	CHECK(nested_result != NULL);
	CHECK(file_pool.growing == 0U);
	CHECK(file_pool.chunk_count == 1U);
	CHECK(file_pool_used() == 2U);
}

/*
 * A chunk is one page taken from the page allocator, cleared, and given back
 * to it; it is not taken from the kernel heap, whose fixed part is small and
 * would be used up by chunks that are never returned.
 */
static void
test_chunk_pages(void)
{
	struct file *taken[3 * 64];
	hal_physaddr_t paddr;
	unsigned char *chunk;
	unsigned chunks;
	unsigned i;

	/* One chunk by itself: a cleared page, and the page given back. */
	pmem_alloc_calls = 0;
	pmem_free_calls = 0;
	calloc_calls = 0;
	chunk = file_pool_chunk_alloc(&paddr);
	CHECK(chunk != NULL);
	CHECK(paddr == (hal_physaddr_t)chunk);
	CHECK(pmem_alloc_calls == 1U);
	CHECK(pmem_alloc_size == KERN_PAGE_SIZE);
	CHECK(pmem_alloc_align == KERN_PAGE_SIZE);
	for (i = 0; i < KERN_PAGE_SIZE; i++)
		CHECK(chunk[i] == 0U);
	CHECK(calloc_calls == 0U);
	file_pool_chunk_release(chunk, paddr);
	CHECK(pmem_free_calls == 1U);
	CHECK(pmem_free_paddr == paddr);
	CHECK(pmem_free_size == KERN_PAGE_SIZE);
	CHECK(books_pinned == 0 && books_inflight == 0);

	/* The page is in the books while the chunk is held. */
	chunk = file_pool_chunk_alloc(&paddr);
	CHECK(chunk != NULL);
	CHECK(books_pinned == 1 && books_inflight == 0);
	file_pool_chunk_release(chunk, paddr);
	CHECK(books_pinned == 0);
	pmem_free_calls = 0;

	/* A refusal of the floor takes no page from the HAL. */
	pmem_alloc_calls = 0;
	books_refuse = 1;
	CHECK(file_pool_chunk_alloc(&paddr) == NULL);
	books_refuse = 0;
	CHECK(pmem_alloc_calls == 0U);
	CHECK(books_pinned == 0 && books_inflight == 0);

	/* No page: no chunk, nothing to give back, and nothing counted. */
	pmem_free_calls = 0;
	pmem_alloc_fails = 1;
	CHECK(file_pool_chunk_alloc(&paddr) == NULL);
	pmem_alloc_fails = 0;
	CHECK(pmem_free_calls == 0U);
	CHECK(books_pinned == 0 && books_inflight == 0);

	/* A page with no kernel address is given back at once, and leaves the books. */
	pmem_to_kernel_fails = 1;
	CHECK(file_pool_chunk_alloc(&paddr) == NULL);
	pmem_to_kernel_fails = 0;
	CHECK(pmem_free_calls == 1U);
	CHECK(pmem_free_size == KERN_PAGE_SIZE);
	CHECK(books_pinned == 0 && books_inflight == 0);

	/* A pool made as the kernel makes it: only its table is from the heap. */
	file_pool.used = 0;
	CHECK(preempt_depth == 0U);
	calloc_calls = 0;
	CHECK(file_pool_setup(1024U, file_pool_table_alloc, test_release,
	    file_pool_chunk_alloc, file_pool_chunk_release) == 0);
	CHECK(calloc_calls == 1U);
	CHECK(calloc_largest >= CHUNKS_FOR(1024U) * sizeof(struct file_pool_chunk));
	pmem_alloc_calls = 0;
	pmem_free_calls = 0;
	calloc_calls = 0;
	for (i = 0; i < 3U * 64U; i++) {
		taken[i] = file_pool_take(1);
		CHECK(taken[i] != NULL);
	}
	chunks = CHUNKS_FOR(3U * 64U);
	CHECK(file_pool.chunk_count == chunks);
	CHECK(pmem_alloc_calls == chunks);
	CHECK(pmem_alloc_size == KERN_PAGE_SIZE);
	CHECK(calloc_calls == 0U);
	CHECK(preempt_depth == 0U);
	CHECK(books_pinned == (long)chunks);
	for (i = 0; i < chunks; i++)
		CHECK(file_pool.chunks[i].paddr ==
		    (hal_physaddr_t)file_pool.chunks[i].slots);
	for (i = 0; i < 3U * 64U; i++)
		file_pool_put(taken[i]);

	/* Giving the pool up gives every page back. */
	file_pool_release_all(&file_pool);
	CHECK(pmem_free_calls == chunks);
	CHECK(books_pinned == 0 && books_inflight == 0);
	kern_memset(&file_pool, 0, sizeof(file_pool));
}

/* A taker is not preempted while its chunk is being taken, and is after. */
static void
test_preempt_while_growing(void)
{
	struct file *taken;

	pool_fresh(2U * FILE_POOL_CHUNK);
	taken = file_pool_take(1);
	CHECK(taken != NULL);
	CHECK(alloc_calls == 1U);
	CHECK(alloc_saw_preempt_on == 0U);
	CHECK(preempt_depth == 0U);

	/* A failed chunk leaves preemption on too. */
	alloc_fail_enabled = 1;
	alloc_fail_after = 0;
	while (file_pool_take(1) != NULL)
		;
	alloc_fail_enabled = 0;
	CHECK(alloc_saw_preempt_on == 0U);
	CHECK(preempt_depth == 0U);

	/* A full pool leaves it on too. */
	while (file_pool_take(1) != NULL)
		;
	CHECK(file_pool_take(1) == NULL);
	CHECK(alloc_saw_preempt_on == 0U);
	CHECK(preempt_depth == 0U);
}

/* A pool that is taking a chunk is not set up again under the taker. */
static void
test_setup_refuses_growing(void)
{
	struct file_pool_state before;

	pool_fresh(256U);
	file_pool.growing = 1U;
	before = file_pool;
	CHECK(file_pool_setup(512U, test_alloc, test_release, test_chunk_alloc,
	    test_chunk_release) == EBUSY);
	CHECK(file_pool.chunks == before.chunks);
	CHECK(file_pool.limit == 256U);
	CHECK(file_pool.growing == 1U);
	file_pool.growing = 0U;
	CHECK(file_pool_setup(512U, test_alloc, test_release, test_chunk_alloc,
	    test_chunk_release) == 0);
	CHECK(file_pool.limit == 512U);
}

static void
test_used_and_walk(void)
{
	struct file *taken[10];
	unsigned i;

	pool_fresh(256U);
	for (i = 0; i < 10U; i++)
		taken[i] = file_pool_take(1);
	visited = 0;
	file_pool_for_each_used(count_visit);
	CHECK(visited == 10U);
	CHECK(file_pool_used() == 10U);

	for (i = 0; i < 10U; i += 2U)
		file_pool_put(taken[i]);
	CHECK(file_pool_used() == 5U);
	visited = 0;
	file_pool_for_each_used(count_visit);
	CHECK(visited == 5U);

	/* A place given back twice is given back once. */
	file_pool_put(taken[0]);
	CHECK(file_pool_used() == 5U);
	for (i = 1; i < 10U; i += 2U)
		file_pool_put(taken[i]);
	CHECK(file_pool_used() == 0U);
	visited = 0;
	file_pool_for_each_used(count_visit);
	CHECK(visited == 0U);
}

static unsigned
random_next(unsigned *state)
{
	*state = *state * 1103515245U + 12345U;
	return *state >> 8;
}

static void
test_random_run(void)
{
	static struct file *held[1024];
	unsigned state;
	unsigned count;
	unsigned i;
	unsigned slot;
	unsigned real;

	pool_fresh(1024U);
	state = 12345U;
	count = 0;
	for (i = 0; i < 10000U; i++) {
		slot = random_next(&state) % 1024U;
		if (held[slot] != NULL) {
			file_pool_put(held[slot]);
			held[slot] = NULL;
			count--;
		} else {
			held[slot] = file_pool_take(random_next(&state) % 2U);
			if (held[slot] != NULL)
				count++;
		}
		CHECK(file_pool_used() == count);
	}
	real = 0;
	for (i = 0; i < 1024U; i++) {
		if (held[i] != NULL)
			real++;
	}
	CHECK(real == count);
	CHECK(file_pool_used() == real);
	visited = 0;
	file_pool_for_each_used(count_visit);
	CHECK(visited == real);
	for (i = 0; i < 1024U; i++) {
		if (held[i] != NULL)
			file_pool_put(held[i]);
		held[i] = NULL;
	}
	CHECK(file_pool_used() == 0U);
}

static void
test_file_alloc(void)
{
	static struct file *held[256];
	unsigned i;

	pool_fresh(256U);

	/* A taken file has one reference; giving it back empties it. */
	held[0] = file_alloc();
	CHECK(held[0] != NULL);
	CHECK(refcount_load(&held[0]->f_refs) == 1U);
	CHECK(file_count() == 1U);
	held[0]->f_offset = 77;
	file_free(held[0]);
	CHECK(file_count() == 0U);
	held[0] = file_alloc();
	CHECK(held[0]->f_offset == 0);
	file_free(held[0]);

	/* Who may take the reserve: the superuser and the kernel, not others. */
	stub_have_cred = 1;
	stub_cred.euid = 1000U;
	CHECK(!file_alloc_privileged_for(NULL));
	CHECK(!file_alloc_privileged_for(&stub_cred));
	stub_cred.euid = 0U;
	CHECK(file_alloc_privileged_for(NULL));
	CHECK(file_alloc_privileged_for(&stub_cred));
	stub_have_cred = 0;
	CHECK(file_alloc_privileged_for(NULL));
	stub_cred.euid = 1000U;
	CHECK(!file_alloc_privileged_for(&stub_cred));
	stub_cred.euid = 0U;

	/* A user's allocations stop 32 short, the superuser's at 256. */
	for (i = 0; i < 224U; i++) {
		held[i] = file_alloc();
		CHECK(held[i] != NULL);
	}
	CHECK(file_alloc() == NULL);
	for (i = 224U; i < 256U; i++) {
		held[i] = file_alloc_privileged();
		CHECK(held[i] != NULL);
	}
	CHECK(file_alloc_privileged() == NULL);
	CHECK(file_count() == 256U);
	for (i = 0; i < 256U; i++)
		file_free(held[i]);
	CHECK(file_count() == 0U);
}

/*
 * The number a description is given when it is taken tells it apart from
 * every other, however its place is reused, and says nothing of its address.
 */
static void
test_file_serial(void)
{
	static struct file *held[64];
	uint64_t serial[64];
	uint64_t first;
	uint64_t previous;
	unsigned i;
	unsigned j;

	pool_fresh(256U);

	/* Every taken description has a number that is not zero and not shared. */
	for (i = 0; i < 64U; i++) {
		held[i] = file_alloc();
		CHECK(held[i] != NULL);
		serial[i] = held[i]->f_serial;
		CHECK(serial[i] != 0U);
	}
	for (i = 0; i < 64U; i++) {
		for (j = i + 1U; j < 64U; j++)
			CHECK(serial[i] != serial[j]);
	}

	/* The numbers count up by one: they are not made from the address. */
	CHECK(serial[0] == 1U);
	for (i = 1; i < 64U; i++)
		CHECK(serial[i] == serial[i - 1U] + 1U);
	for (i = 0; i < 64U; i++) {
		CHECK(serial[i] != (uint64_t)(uintptr_t)held[i]);
		CHECK(serial[i] != (uint64_t)((uintptr_t)held[i] /
		    sizeof(*held[i])));
	}

	/* A reference to the same description keeps its number. */
	first = held[0]->f_serial;
	file_ref(held[0]);
	CHECK(held[0]->f_serial == first);
	refcount_put(&held[0]->f_refs);
	CHECK(held[0]->f_serial == first);

	/* A place given back and taken again gets a new number. */
	previous = held[63]->f_serial;
	file_free(held[63]);
	held[63] = file_alloc();
	CHECK(held[63] != NULL);
	CHECK(held[63]->f_serial > previous);

	/* The privileged class counts on the same line. */
	previous = held[63]->f_serial;
	file_free(held[0]);
	held[0] = file_alloc_privileged();
	CHECK(held[0] != NULL);
	CHECK(held[0]->f_serial == previous + 1U);

	for (i = 0; i < 64U; i++)
		file_free(held[i]);
	CHECK(file_count() == 0U);
}

static void
test_init(void)
{
	struct file *file;

	/* A machine of 1 GiB gets 16384 places, taken as it needs them. */
	stub_physical_total = 1UL << 30;
	pool_fresh(256U);
	pool_teardown();
	CHECK(file_pool.chunks == NULL);

	log_calls = 0;
	CHECK(file_pool_init() == 0);
	CHECK(file_pool.limit == 16384U);
	CHECK(file_pool.chunk_max == CHUNKS_FOR(16384U));
	CHECK(file_pool.reserve == 512U);
	CHECK(log_calls == 1U);

	/* Runs once. */
	CHECK(file_pool_init() == 0);
	CHECK(log_calls == 1U);
	CHECK(file_pool.limit == 16384U);
	CHECK(!log_says_boot_parameter);

	file = file_alloc();
	CHECK(file != NULL);
	CHECK(file_count() == 1U);
	file_free(file);
	CHECK(file_count() == 0U);

	/* A pool that holds a place is not set up again. */
	file = file_alloc();
	CHECK(file_pool_setup(256U, test_alloc, test_release, test_chunk_alloc,
	    test_chunk_release) == EBUSY);
	CHECK(file_pool.limit == 16384U);
	CHECK(file_pool.chunk_max == CHUNKS_FOR(16384U));
	file_free(file);

	/* Bad arguments. */
	CHECK(file_pool_setup(FILE_POOL_CHUNK - 1U, test_alloc, test_release,
	    test_chunk_alloc, test_chunk_release) == EINVAL);
	CHECK(file_pool_setup(256U, NULL, test_release, test_chunk_alloc,
	    test_chunk_release) == EINVAL);
	CHECK(file_pool_setup(256U, test_alloc, NULL, test_chunk_alloc,
	    test_chunk_release) == EINVAL);
	CHECK(file_pool_setup(256U, test_alloc, test_release, NULL,
	    test_chunk_release) == EINVAL);
	CHECK(file_pool_setup(256U, test_alloc, test_release, test_chunk_alloc,
	    NULL) == EINVAL);
	CHECK(file_pool_setup(FILE_POOL_LIMIT_MAX + 64U, test_alloc,
	    test_release, test_chunk_alloc, test_chunk_release) == EINVAL);

	/* A pool that is given up gives nothing. */
	pool_teardown();
	CHECK(file_pool.chunks == NULL);
	CHECK(file_pool_take(1) == NULL);
	CHECK(file_alloc() == NULL);
}

/* The page cache's idle handles, and what the open paths do with a full pool. */
static struct file *cached[256];
static unsigned cached_count;
static unsigned evict_calls;
static unsigned path_sets;
static unsigned path_releases;
static int lookup_error;

int
vm_object_cache_evict_one(struct mount *mount)
{
	(void)mount;
	evict_calls++;
	if (cached_count == 0U)
		return 0;
	file_free(cached[--cached_count]);
	return 1;
}

void
path_set(struct path *path, struct mount *mountp, struct inode *inode)
{
	path_sets++;
	path->p_mount = mountp;
	path->p_inode = inode;
}

void
path_release(struct path *path)
{
	path_releases++;
	path->p_mount = NULL;
	path->p_inode = NULL;
}

int
namei_path_flags_at(struct cwdinfo *context, const char *name,
    unsigned flags, struct path *result)
{
	(void)context;
	(void)name;
	(void)flags;
	(void)result;
	return lookup_error;
}

/* A user, as the calling thread or as a credential given to an open. */
static void
caller_is(unsigned euid)
{
	stub_have_cred = 1;
	stub_cred.euid = euid;
}

/* Fills a pool of 256 places to the point where only the reserve is left. */
static struct file *held_by_users[256];

static void
fill_to_reserve(void)
{
	unsigned i;

	pool_fresh(256U);
	for (i = 0; i < 224U; i++) {
		held_by_users[i] = file_alloc();
		CHECK(held_by_users[i] != NULL);
	}
	CHECK(file_alloc() == NULL);
}

static void
release_filled(void)
{
	unsigned i;

	for (i = 0; i < 224U; i++) {
		if (held_by_users[i] != NULL)
			file_free(held_by_users[i]);
		held_by_users[i] = NULL;
	}
	CHECK(file_count() == 0U);
}

/* An open by a credential takes the reserve for the superuser only. */
static void
test_openat_cred(void)
{
	struct cwdinfo context;
	struct ucred user;
	struct ucred root;
	struct file *file;
	unsigned i;

	kern_memset(&context, 0, sizeof(context));
	kern_memset(&user, 0, sizeof(user));
	kern_memset(&root, 0, sizeof(root));
	user.euid = 1000U;
	root.euid = 0U;
	lookup_error = ENOENT;

	/* The calling thread is a user, but the credential given is the superuser's. */
	fill_to_reserve();
	caller_is(1000U);
	evict_calls = 0;
	file = NULL;
	CHECK(file_openat_cred(&context, &root, "x", O_RDONLY, 0, &file) ==
	    ENOENT);
	CHECK(file_count() == 224U);

	/* And the other way: the credential given is a user's, the thread root. */
	caller_is(0U);
	CHECK(file_openat_cred(&context, &user, "x", O_RDONLY, 0, &file) ==
	    ENFILE);
	CHECK(file_count() == 224U);

	/* No credential given: the thread's decides. */
	CHECK(file_openat_cred(&context, NULL, "x", O_RDONLY, 0, &file) ==
	    ENOENT);
	caller_is(1000U);
	CHECK(file_openat_cred(&context, NULL, "x", O_RDONLY, 0, &file) ==
	    ENFILE);

	/* A full pool first gives back the page cache's handles, up to the limit. */
	evict_calls = 0;
	cached_count = 0;
	CHECK(file_openat_cred(&context, &user, "x", O_RDONLY, 0, &file) ==
	    ENFILE);
	CHECK(evict_calls == 1U);
	for (i = 0; i < 3U; i++) {
		cached[cached_count++] = held_by_users[i];
		held_by_users[i] = NULL;
	}
	evict_calls = 0;
	CHECK(file_openat_cred(&context, &user, "x", O_RDONLY, 0, &file) ==
	    ENOENT);
	CHECK(evict_calls == 1U);
	CHECK(cached_count == 2U);

	/* The superuser's open leaves them alone when the reserve serves it. */
	evict_calls = 0;
	CHECK(file_openat_cred(&context, &root, "x", O_RDONLY, 0, &file) ==
	    ENOENT);
	CHECK(evict_calls == 0U);

	while (cached_count > 0U)
		file_free(cached[--cached_count]);
	release_filled();
	stub_have_cred = 0;
}

static const struct file_ops pseudo_ops;

/* A pipe, a socket or a queue takes the reserve for the superuser only, and gives cache back first. */
static void
test_create_pseudo(void)
{
	struct file *file;
	struct file *other;
	unsigned i;

	fill_to_reserve();

	/* A user does not get the reserve. */
	caller_is(1000U);
	cached_count = 0;
	evict_calls = 0;
	file = NULL;
	CHECK(file_create_pseudo(&pseudo_ops, O_RDWR, NULL, &file) == ENFILE);
	CHECK(evict_calls == 1U);
	CHECK(file_count() == 224U);

	/* The superuser does, and gives nothing back for it. */
	caller_is(0U);
	evict_calls = 0;
	CHECK(file_create_pseudo(&pseudo_ops, O_RDWR, NULL, &file) == 0);
	CHECK(file != NULL);
	CHECK(evict_calls == 0U);
	CHECK(file_count() == 225U);
	file_free(file);

	/* A kernel thread with no process does too. */
	stub_have_cred = 0;
	CHECK(file_create_pseudo(&pseudo_ops, O_RDWR, NULL, &file) == 0);
	file_free(file);

	/* A user's pipe makes room by giving back one idle handle of the cache. */
	caller_is(1000U);
	for (i = 0; i < 2U; i++) {
		cached[cached_count++] = held_by_users[i];
		held_by_users[i] = NULL;
	}
	evict_calls = 0;
	CHECK(file_create_pseudo(&pseudo_ops, O_RDWR, NULL, &file) == 0);
	CHECK(file != NULL);
	CHECK(evict_calls == 1U);
	CHECK(cached_count == 1U);
	other = file;
	CHECK(file_count() == 224U);
	file_free(other);
	while (cached_count > 0U)
		file_free(cached[--cached_count]);
	release_filled();
	stub_have_cred = 0;
}

/* The opens of an already resolved path say whose part of the pool they take. */
static void
test_open_resolved(void)
{
	struct mount mount_object;
	struct inode inode_object;
	struct path path;
	struct file *file;

	kern_memset(&mount_object, 0, sizeof(mount_object));
	kern_memset(&inode_object, 0, sizeof(inode_object));
	inode_object.i_type = INODE_REG;
	path.p_mount = &mount_object;
	path.p_inode = &inode_object;

	fill_to_reserve();
	evict_calls = 0;

	/* The class says it: 0 is a user's part of the pool, 1 the reserve's. */
	file = NULL;
	CHECK(file_open_resolved_class(&path, O_RDONLY, &file, 0) == ENFILE);
	CHECK(file_count() == 224U);
	CHECK(file_open_resolved_class(&path, O_RDONLY, &file, 1) == 0);
	CHECK(file != NULL);
	CHECK(file_count() == 225U);
	file_free(file);
	CHECK(file_count() == 224U);

	/* The kernel's own open is the reserve's. */
	CHECK(file_open_resolved(&path, O_RDONLY, &file) == 0);
	file_free(file);

	/* An open for the calling thread follows its credential. */
	caller_is(1000U);
	CHECK(file_open_resolved_caller(&path, O_RDONLY, &file) == ENFILE);
	caller_is(0U);
	CHECK(file_open_resolved_caller(&path, O_RDONLY, &file) == 0);
	file_free(file);
	stub_have_cred = 0;
	CHECK(file_open_resolved_caller(&path, O_RDONLY, &file) == 0);
	file_free(file);

	/* None of them gives the page cache's handles back. */
	CHECK(evict_calls == 0U);
	release_filled();
}

/* file.limit= sets the pool's limit, between the least table and the machine's. */
static void
test_file_limit_parameter(void)
{
	static const struct {
		const char *text;
		unsigned expect;
		int given;
	} cases[] = {
		{ NULL, 16384U, 0 },
		{ "", 16384U, 0 },
		{ "4096", 4096U, 1 },
		{ "16384", 16384U, 1 },
		{ "999999", 16384U, 1 },
		{ "0", KERN_FILE_MAX, 1 },
		{ "1", KERN_FILE_MAX, 1 },
		{ "2047", KERN_FILE_MAX, 1 },
		{ "2048", KERN_FILE_MAX, 1 },
		{ "2049", 2049U, 1 },
		{ "999999999", 16384U, 1 },
		{ "12x", 16384U, 0 },
		{ "1234567890", 16384U, 0 },
	};
	unsigned i;

	/* A machine of 1 GiB allows 16384. */
	stub_physical_total = 1UL << 30;
	stub_have_parameters = 1;
	for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		pool_fresh(256U);
		pool_teardown();
		stub_file_limit = cases[i].text;
		log_calls = 0;
		CHECK(file_pool_init() == 0);
		CHECK(file_pool.limit == cases[i].expect);
		CHECK(log_calls == 1U);
		CHECK(log_says_boot_parameter == cases[i].given);
	}

	/* Without the parameters at all, the machine's memory decides. */
	pool_fresh(256U);
	pool_teardown();
	stub_have_parameters = 0;
	CHECK(file_pool_init() == 0);
	CHECK(file_pool.limit == 16384U);
	CHECK(!log_says_boot_parameter);
	stub_file_limit = NULL;
}

int
main(void)
{
	/* First, so that the first number ever given is the one it sees. */
	test_file_serial();
	test_limit_table();
	test_reserve();
	test_limit_and_reserve();
	test_exact_limit();
	test_chunk_bytes();
	test_chunks_on_demand();
	test_alloc_failure();
	test_growing_counts();
	test_last_chunk_wait();
	test_failed_chunk_sees_free_list();
	test_chunk_pages();
	test_preempt_while_growing();
	test_setup_refuses_growing();
	test_used_and_walk();
	test_random_run();
	test_file_alloc();
	test_init();
	test_file_limit_parameter();
	test_openat_cred();
	test_create_pseudo();
	test_open_resolved();
	pool_teardown();
	CHECK(preempt_depth == 0U);
	printf("file-pool-host-test: PASS\n");
	return 0;
}
