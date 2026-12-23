/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the open of an exec image (BUG-860) on the host.
 *
 * The kernel source src/kern/vfs/file.c is included, so file_open_exec_image
 * and the open it shares with file_openat_cred run as they are built.  Only
 * what they call outside the file is replaced: the lookup hands back an
 * inode the test chose, and the inode's open hook counts how often it runs.
 *
 * An exec must refuse a FIFO, a character device, a directory and a socket
 * with EACCES before the backend open runs: a FIFO opened for reading
 * sleeps until a writer comes, which held a vfork parent (a shell's `./p &`)
 * for ever.  A regular file opens once; a descriptor alias is left to the
 * file it names; the plain open (file_openat) is unchanged.
 *
 * Build and run from the top of the tree:
 *   clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
 *      -isystem $(clang -print-resource-dir)/include -DKERN_UAPI_NATIVE \
 *      -Iinclude -Iinclude/libc -Isrc -fsanitize=address,undefined \
 *      -ffunction-sections -fdata-sections \
 *      tests/file-open-exec-image-host-test.c -Wl,--gc-sections \
 *      -o build/tmp/file-open-exec-image-host-test
 *   build/tmp/file-open-exec-image-host-test
 *
 * The last line is "file-open-exec-image-host-test: PASS".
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


static unsigned path_releases;
void
path_set(struct path *path, struct mount *mountp, struct inode *inode)
{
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
vm_object_cache_evict_one(struct mount *mount)
{ (void)mount; return 0; }

static struct inode stub_inode;
static unsigned open_calls;
static int lookup_error;

static int
count_open(struct file *file)
{
	(void)file;
	open_calls++;
	return 0;
}

static const struct file_ops counting_ops = { .open = count_open };

/* The lookup finds the inode the test chose. */
int
namei_path_flags_at(struct cwdinfo *context, const char *name,
    unsigned flags, struct path *result)
{
	(void)context;
	(void)name;
	(void)flags;
	if (lookup_error != 0)
		return lookup_error;
	path_set(result, NULL, &stub_inode);
	return 0;
}

static void
use_inode(enum inode_type type, unsigned alias)
{
	kern_memset(&stub_inode, 0, sizeof(stub_inode));
	stub_inode.i_type = type;
	stub_inode.i_descriptor_alias = alias;
	stub_inode.i_fop = &counting_ops;
	open_calls = 0;
	path_releases = 0;
	lookup_error = 0;
}

/* An exec's open refuses everything but a regular file before the open hook. */
static void
test_exec_image(void)
{
	static const enum inode_type refused[] = {
		INODE_FIFO, INODE_CHAR, INODE_BLOCK, INODE_DIR, INODE_SOCKET
	};
	struct cwdinfo context;
	struct file *file;
	unsigned i;

	kern_memset(&context, 0, sizeof(context));
	pool_fresh(256U);
	stub_have_cred = 0;

	for (i = 0; i < sizeof(refused) / sizeof(refused[0]); i++) {
		use_inode(refused[i], 0U);
		file = NULL;
		CHECK(file_open_exec_image(&context, "p", &file) == EACCES);
		CHECK(file == NULL);
		CHECK(open_calls == 0U);
		CHECK(path_releases == 1U);
		CHECK(file_count() == 0U);
	}

	/* A regular file opens, once. */
	use_inode(INODE_REG, 0U);
	file = NULL;
	CHECK(file_open_exec_image(&context, "p", &file) == 0);
	CHECK(file != NULL);
	CHECK(open_calls == 1U);
	CHECK(file->f_inode == &stub_inode);
	CHECK(file_count() == 1U);
	file_free(file);
	CHECK(file_count() == 0U);

	/* A descriptor alias is not refused here: it reaches the replacement. */
	use_inode(INODE_REG, 1U);
	file = NULL;
	CHECK(file_open_exec_image(&context, "p", &file) == EBADF);
	CHECK(file == NULL);
	use_inode(INODE_FIFO, 1U);
	CHECK(file_open_exec_image(&context, "p", &file) == EBADF);
	CHECK(file_count() == 0U);

	/* A missing name still reports the lookup's error. */
	use_inode(INODE_REG, 0U);
	lookup_error = ENOENT;
	CHECK(file_open_exec_image(&context, "p", &file) == ENOENT);
	CHECK(open_calls == 0U);
	CHECK(file_count() == 0U);

	/* Bad arguments are refused as the plain open refuses them. */
	CHECK(file_open_exec_image(NULL, "p", &file) == EINVAL);
	CHECK(file_open_exec_image(&context, NULL, &file) == EINVAL);
	CHECK(file_open_exec_image(&context, "p", NULL) == EINVAL);
}

/* The plain opens are unchanged: a FIFO or a device still reaches its open hook. */
static void
test_plain_open_unchanged(void)
{
	struct cwdinfo context;
	struct file *file;

	kern_memset(&context, 0, sizeof(context));
	pool_fresh(256U);
	stub_have_cred = 0;

	use_inode(INODE_FIFO, 0U);
	file = NULL;
	CHECK(file_openat(&context, "p", O_RDONLY, 0, &file) == 0);
	CHECK(open_calls == 1U);
	file_free(file);
	use_inode(INODE_CHAR, 0U);
	CHECK(file_openat_cred(&context, NULL, "p", O_RDONLY, 0, &file) == 0);
	CHECK(open_calls == 1U);
	file_free(file);
	use_inode(INODE_DIR, 0U);
	CHECK(file_openat(&context, "p", O_RDONLY, 0, &file) == 0);
	CHECK(open_calls == 1U);
	file_free(file);
	CHECK(file_count() == 0U);
}

int
main(void)
{
	test_exec_image();
	test_plain_open_unchanged();
	pool_teardown();
	CHECK(preempt_depth == 0U);
	printf("file-open-exec-image-host-test: PASS\n");
	return 0;
}
