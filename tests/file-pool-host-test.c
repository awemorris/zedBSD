/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the pool of open files on the host.
 *
 * The kernel source src/kern/file.c is included into this file, so the
 * pool functions (the limit for a machine's memory, the chunked table and
 * the free list) run as they are built.
 * Only what they call outside the file is replaced here.  The rest of
 * file.c is in the object file too; it is not called, and the linker drops
 * it with --gc-sections, so nothing it needs is defined.
 *
 * It checks the limit table, that a pool of 256 places gives 256 places and
 * no more, that chunks are taken only as places are needed, that a failing chunk
 * allocation reports NULL and leaves the pool able to try again, that the
 * count and the walk over taken places follow gives and takes, and, over a
 * long random run, that the count equals the places really held.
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

#include "../src/kern/file.c"

int printf(const char *, ...);
void abort(void);
void *calloc(unsigned long, unsigned long);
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

/* What the stubs saw, and what they are told to do. */
static unsigned alloc_calls;
static unsigned release_calls;
static unsigned alloc_fail_after;
static int alloc_fail_enabled;
static int nested_take;
static struct file *nested_result;
static unsigned long stub_physical_total;
static unsigned log_calls;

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
{ (void)format; log_calls++; }
void *
kern_calloc(unsigned long count, unsigned long size)
{ return calloc(count, size); }
void
kern_free(void *pointer)
{ free(pointer); }

/* The chunk allocator the pool is given: counts, can fail, and can be re-entered. */
static void *
test_alloc(size_t size)
{
	unsigned call;

	call = alloc_calls++;
	if (alloc_fail_enabled && call >= alloc_fail_after)
		return NULL;
	if (nested_take) {
		nested_take = 0;
		nested_result = file_pool_take();
	}
	return calloc(1, size);
}

static void
test_release(void *pointer)
{
	release_calls++;
	free(pointer);
}

/* Starts a fresh pool of limit places. */
static void
pool_fresh(size_t limit)
{
	alloc_fail_enabled = 0;

	/* A test may leave places taken; the pool they came from goes away. */
	file_pool.used = 0;
	CHECK(file_pool_setup(limit, test_alloc, test_release) == 0);

	/* The table of the chunks is taken by the setup; only chunks are counted. */
	alloc_calls = 0;
	release_calls = 0;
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

	/* A real machine: 8259325952 bytes gives 126029, rounded down to chunks. */
	CHECK(file_pool_limit_for_memory(8259325952ULL) == 126016U);

	/* The largest table is 1048576 places, from 64 GiB up. */
	CHECK(file_pool_limit_for_memory(64ULL << 30) == 1048576U);
	CHECK(file_pool_limit_for_memory(1ULL << 40) == 1048576U);
	CHECK(file_pool_limit_for_memory(~0ULL) == 1048576U);
}

static void
test_limit(void)
{
	struct file *taken[256];
	unsigned i;

	pool_fresh(256U);
	CHECK(file_pool.chunk_max == 4U);
	CHECK(file_pool_used() == 0U);

	/* All 256 places are taken, and no more. */
	for (i = 0; i < 256U; i++) {
		taken[i] = file_pool_take();
		CHECK(taken[i] != NULL);
	}
	CHECK(file_pool_take() == NULL);
	CHECK(file_pool_used() == 256U);
	CHECK(alloc_calls == 4U);

	/* All 256 places are different. */
	for (i = 0; i < 256U; i++) {
		unsigned j;

		for (j = i + 1U; j < 256U; j++)
			CHECK(taken[i] != taken[j]);
	}

	/* One given back is one that can be taken. */
	file_pool_put(taken[10]);
	CHECK(file_pool_used() == 255U);
	taken[10] = file_pool_take();
	CHECK(taken[10] != NULL);
	CHECK(file_pool_take() == NULL);
	CHECK(alloc_calls == 4U);

	/* Gives everything back. */
	for (i = 0; i < 256U; i++)
		file_pool_put(taken[i]);
	CHECK(file_pool_used() == 0U);
}

static void
test_chunks_on_demand(void)
{
	struct file *taken[200];
	unsigned i;

	pool_fresh(256U);
	CHECK(alloc_calls == 0U);
	for (i = 0; i < 130U; i++) {
		taken[i] = file_pool_take();
		CHECK(taken[i] != NULL);
		/* The chunks taken are those the places taken need. */
		CHECK(alloc_calls == (i + FILE_POOL_CHUNK) / FILE_POOL_CHUNK);
	}
	CHECK(alloc_calls == 3U);
	CHECK(file_pool.chunk_count == 3U);

	/* Places given back are used again before another chunk is taken. */
	for (i = 0; i < 130U; i++)
		file_pool_put(taken[i]);
	for (i = 0; i < 130U; i++) {
		taken[i] = file_pool_take();
		CHECK(taken[i] != NULL);
	}
	CHECK(alloc_calls == 3U);

	/* Giving the pool up releases every chunk and the table of them. */
	for (i = 0; i < 130U; i++)
		file_pool_put(taken[i]);
	CHECK(file_pool_used() == 0U);
	release_calls = 0;
	file_pool_teardown();
	CHECK(release_calls == 4U);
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
	CHECK(file_pool_take() == NULL);
	CHECK(file_pool.growing == 0U);
	CHECK(file_pool.chunk_count == 0U);
	CHECK(file_pool_used() == 0U);

	/* The memory comes back: the next take works. */
	alloc_fail_enabled = 0;
	first = file_pool_take();
	CHECK(first != NULL);
	CHECK(file_pool.chunk_count == 1U);

	/* A later chunk cannot be had: the places of the first still serve. */
	alloc_fail_enabled = 1;
	alloc_fail_after = 0;
	for (i = 1; i < FILE_POOL_CHUNK; i++)
		CHECK(file_pool_take() != NULL);
	CHECK(file_pool_take() == NULL);
	CHECK(file_pool.growing == 0U);
	file_pool_put(first);
	again = file_pool_take();
	CHECK(again == first);
	alloc_fail_enabled = 0;
	CHECK(file_pool_take() != NULL);
	CHECK(file_pool.chunk_count == 2U);
}

static void
test_growing_counts(void)
{
	struct file *taken;
	unsigned i;

	/* A taker that arrives while the only chunk is being taken gets NULL. */
	pool_fresh(64U);
	nested_take = 1;
	nested_result = (struct file *)1;
	taken = file_pool_take();
	CHECK(taken != NULL);
	CHECK(nested_result == NULL);
	CHECK(file_pool.growing == 0U);
	CHECK(file_pool.chunk_count == 1U);
	CHECK(alloc_calls == 1U);

	/* The pool still holds all its 64 places. */
	for (i = 1; i < 64U; i++)
		CHECK(file_pool_take() != NULL);
	CHECK(file_pool_take() == NULL);
}

static void
test_used_and_walk(void)
{
	struct file *taken[10];
	unsigned i;

	pool_fresh(256U);
	for (i = 0; i < 10U; i++)
		taken[i] = file_pool_take();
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
			held[slot] = file_pool_take();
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

	/* The allocations stop at 256. */
	for (i = 0; i < 256U; i++) {
		held[i] = file_alloc();
		CHECK(held[i] != NULL);
	}
	CHECK(file_alloc() == NULL);
	CHECK(file_count() == 256U);
	for (i = 0; i < 256U; i++)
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
	file_pool_teardown();
	CHECK(file_pool.chunks == NULL);

	log_calls = 0;
	CHECK(file_pool_init() == 0);
	CHECK(file_pool.chunk_max * FILE_POOL_CHUNK == 16384U);
	CHECK(log_calls == 1U);

	/* Runs once. */
	CHECK(file_pool_init() == 0);
	CHECK(log_calls == 1U);

	file = file_alloc();
	CHECK(file != NULL);
	CHECK(file_count() == 1U);
	file_free(file);
	CHECK(file_count() == 0U);

	/* A pool that holds a place is not set up again. */
	file = file_alloc();
	CHECK(file_pool_setup(256U, test_alloc, test_release) == EBUSY);
	CHECK(file_pool.chunk_max * FILE_POOL_CHUNK == 16384U);
	file_free(file);

	/* Bad arguments. */
	CHECK(file_pool_setup(63U, test_alloc, test_release) == EINVAL);
	CHECK(file_pool_setup(256U, NULL, test_release) == EINVAL);
	CHECK(file_pool_setup(256U, test_alloc, NULL) == EINVAL);
	CHECK(file_pool_setup(FILE_POOL_LIMIT_MAX + 64U, test_alloc,
	    test_release) == EINVAL);

	/* A pool that is given up gives nothing. */
	file_pool_teardown();
	CHECK(file_pool.chunks == NULL);
	CHECK(file_pool_take() == NULL);
	CHECK(file_alloc() == NULL);
}

int
main(void)
{
	test_limit_table();
	test_limit();
	test_chunks_on_demand();
	test_alloc_failure();
	test_growing_counts();
	test_used_and_walk();
	test_random_run();
	test_file_alloc();
	test_init();
	file_pool_teardown();
	printf("file-pool-host-test: PASS\n");
	return 0;
}
