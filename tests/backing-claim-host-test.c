/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the backing-store claim registry on the host.
 *
 * src/kern/block/backing-claim.c is built as it is and linked with this file.
 * The disks, the filesystem identity and the lock are stand-ins; each thread
 * has its own execution identity, and a scenario may borrow another one.
 *
 *   many       hundreds of reservations are in flight at once, and each
 *              still excludes a claim on what it reserved
 *   conflicts  what a claim and a reservation refuse each other
 *   inherit    a nested raw write takes over the ownership of the newest
 *              filesystem reservation of its own thread, and a filesystem
 *              write that of the newest owned file reservation
 *   remove     reservations are ended in every order, and their records are
 *              freed at once
 *   twice      ending a reservation again, or while it is being ended,
 *              leaves the others alone
 *   refused    a refused or unneeded begin leaves a record that may be ended
 *   stale      a begin leaves nothing of what its record held before
 *   threads    many threads reserve and end at once, and two threads end the
 *              same records, one of which then writes to them
 *   copied     ending a copy of the newest record stops the system
 *   older      ending a copy of an older record does
 *   broken     so does ending a record its follower does not lead back to
 *
 * Without an argument the names are listed.  Build and run it with
 * tests/backing-claim-host-test.sh.  The last line of a scenario that passes
 * is "NAME: PASS".
 */

#include <kern/atomic.h>
#include <kern/backing-claim.h>
#include <kern/disk.h>
#include <kern/inode.h>
#include <kern/kcrt.h>
#include <kern/kmem.h>
#include <kern/lock.h>
#include <kern/mount.h>
#include <uapi/errno.h>
#include <stdio.h>

void abort(void);
void *malloc(size_t);
void *calloc(size_t, size_t);
void free(void *);
void *memset(void *, int, size_t);
int pthread_create(unsigned long *, const void *, void *(*)(void *), void *);
int pthread_join(unsigned long, void **);
void exit(int);

void hal_fatal(const char *file, int line, const char *message);

/* Checks one condition, and names it where it fails. */
#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			fflush(NULL);					\
			abort();					\
		}							\
	} while (0)

/* Checks what a call answered, and prints the answer where it is another one. */
#define ANSWER(call, wanted)						\
	do {								\
		int answered;						\
									\
		answered = (call);					\
		if (answered != (wanted)) {				\
			printf("FAIL %s:%d: %s answered %d, not %d\n",	\
			    __FILE__, __LINE__, #call, answered,	\
			    (wanted));					\
			fflush(NULL);					\
			abort();					\
		}							\
	} while (0)

#define BLOCKS		100000U
#define PART_OFFSET	1000U
#define PART_BLOCKS	2000U
#define MANY		300U
#define MANY_FILES	40U
#define WORKERS		8U
#define WORKER_HELD	32U
#define WORKER_STEPS	3000U
#define SHARED_RECORDS	2000U

/* One name a scenario is asked for by, and the function that runs it. */
struct scenario {
	const char *name;
	void (*run)(void);
};

/* Two whole disks, and one partition on each. */
static struct disk disk_a;
static struct disk disk_b;
static struct disk part_a;
static struct disk part_b;

/* The mounts of the two partitions and one with no disk, and their files. */
static struct filesystem_type test_type;
static struct mount mount_a;
static struct mount mount_b;
static struct mount mount_none;
static struct inode files_a[8];
static struct inode files_b[MANY_FILES];
static struct inode file_none;
static struct inode directory;

/* What the filesystem's identity query answers: 0, or an errno. */
static int identity_error;

/* The execution identity of this thread, and the one it borrows. */
static __thread char thread_token;
static __thread char borrowed_token;
static __thread int borrowing;

/* How often this thread holds the registry lock. */
static __thread int lock_depth;

/* Called once, before the next acquisition of the lock. */
static void (*before_lock)(void);

/* The scenario that expects the system to stop, or NULL. */
static const char *stopping;

static int test_identity(struct inode *inode, struct disk **disk, uint64_t *object);
static void setup(void);

/* The stand-ins for the rest of the kernel. */
struct thread *thread_current(void);
struct thread *thread_current(void)
{
	return (struct thread *)(borrowing ? &borrowed_token : &thread_token);
}

unsigned long spin_lock_irqsave(struct spinlock *lock)
{
	void (*hook)(void);

	hook = before_lock;
	if (hook != NULL) {
		before_lock = NULL;
		hook();
	}
	CHECK(lock_depth == 0);
	while (!atomic_try_acquire_zero(&lock->held))
		;
	lock_depth++;
	return 0;
}

void spin_unlock_irqrestore(struct spinlock *lock, unsigned long enabled)
{
	(void)enabled;
	CHECK(lock_depth == 1);
	lock_depth--;
	atomic_store_release(&lock->held, 0);
}

/* The stop of the system, which ends a scenario that expects it. */
void hal_fatal(const char *file, int line, const char *message)
{
	if (stopping != NULL) {
		printf("%s: PASS\n", stopping);
		exit(0);
	}
	printf("FAIL the system stopped at %s:%d: %s\n", file, line, message);
	fflush(NULL);
	abort();
}

void *kern_calloc(size_t count, size_t size) { return calloc(count, size); }
void kern_free(void *pointer) { free(pointer); }
void disk_ref(struct disk *disk) { (void)disk; }
void disk_release(struct disk *disk) { (void)disk; }
int mount_disk_writable_busy(struct disk *disk) { (void)disk; return 0; }

int disk_resolve_range(struct disk *disk, uint64_t block, uint32_t count, struct disk **leaf, uint64_t *first)
{
	(void)count;
	if (disk->d_parent != NULL) {
		*leaf = disk->d_parent;
		*first = disk->d_parent_offset + block;
		return 0;
	}
	*leaf = disk;
	*first = block;
	return 0;
}

static int test_identity(struct inode *inode, struct disk **disk, uint64_t *object)
{
	if (identity_error != 0)
		return identity_error;
	*disk = inode->i_mount->m_disk;
	*object = inode->i_ino;
	return 0;
}

static void setup(void)
{
	unsigned index;

	disk_a.d_block_size = 512;
	disk_a.d_block_count = BLOCKS;
	disk_b.d_block_size = 512;
	disk_b.d_block_count = BLOCKS;
	part_a.d_block_size = 512;
	part_a.d_block_count = PART_BLOCKS;
	part_a.d_parent = &disk_a;
	part_a.d_parent_offset = PART_OFFSET;
	part_b = part_a;
	part_b.d_parent = &disk_b;
	test_type.file_backing_identity = test_identity;
	mount_a.m_disk = &part_a;
	mount_a.m_type = &test_type;
	mount_b.m_disk = &part_b;
	mount_b.m_type = &test_type;
	mount_none.m_type = &test_type;
	for (index = 0; index < 8; index++) {
		files_a[index].i_type = INODE_REG;
		files_a[index].i_ino = 10 + index;
		files_a[index].i_mount = &mount_a;
	}
	for (index = 0; index < MANY_FILES; index++) {
		files_b[index].i_type = INODE_REG;
		files_b[index].i_ino = 100 + index;
		files_b[index].i_mount = &mount_b;
	}
	file_none.i_type = INODE_REG;
	file_none.i_mount = &mount_none;
	directory.i_type = INODE_DIR;
	directory.i_mount = &mount_a;
}

/* What a claim on a raw range answers; a claim that is admitted is withdrawn. */
static int claim_answer(struct disk *disk, uint64_t block, uint64_t count)
{
	struct backing_claim *claim;
	int error;

	error = backing_claim_prepare_disk(disk, block, count, BACKING_CLAIM_SWAP, &claim);
	if (error == 0)
		backing_claim_release(claim);
	return error;
}

/* The same for a claim on a file. */
static int file_claim_answer(struct inode *inode)
{
	struct backing_claim *claim;
	int error;

	error = backing_claim_prepare_inode(inode, BACKING_CLAIM_SWAP, &claim);
	if (error == 0)
		backing_claim_release(claim);
	return error;
}

/* A published claim on a file of the first partition with one extent. */
static struct backing_claim *file_claim(struct inode *inode, uint64_t block, uint64_t count)
{
	struct backing_claim *claim;
	struct backing_claim_extent extent;

	ANSWER(backing_claim_prepare_inode(inode, BACKING_CLAIM_LOOP, &claim), 0);
	extent.disk = &part_a;
	extent.block = block;
	extent.block_count = count;
	ANSWER(backing_claim_finalize(claim, &extent, 1), 0);
	return claim;
}

static void scenario_many(void)
{
	static struct backing_mutation_guard raw[MANY];
	static struct backing_mutation_guard keyed[MANY_FILES];
	unsigned index;

	for (index = 0; index < MANY; index++) {
		ANSWER(backing_mutation_begin_disk(&disk_a, index * 8, 8, NULL, &raw[index]), 0);
		CHECK(raw[index].active);
	}
	for (index = 0; index < MANY_FILES; index++) {
		ANSWER(backing_mutation_begin_inode(&files_b[index], &keyed[index]), 0);
		CHECK(keyed[index].active);
	}
	for (index = 0; index < MANY; index++)
		ANSWER(claim_answer(&disk_a, index * 8 + 3, 1), EBUSY);
	for (index = 0; index < MANY_FILES; index++)
		ANSWER(file_claim_answer(&files_b[index]), EBUSY);

	/* The odd ones go; the even ones still exclude their claims. */
	for (index = 1; index < MANY; index += 2)
		backing_mutation_end(&raw[index]);
	for (index = 0; index < MANY; index++)
		ANSWER(claim_answer(&disk_a, index * 8 + 3, 1), index % 2 ? 0 : EBUSY);
	for (index = 0; index < MANY; index += 2)
		backing_mutation_end(&raw[index]);
	ANSWER(claim_answer(&disk_a, 0, BLOCKS), 0);
	for (index = 0; index < MANY_FILES; index++)
		backing_mutation_end(&keyed[index]);
	ANSWER(claim_answer(&disk_b, 0, BLOCKS), 0);
}

static void scenario_conflicts(void)
{
	struct backing_mutation_guard held;
	struct backing_mutation_guard other;
	struct backing_claim_extent extent;
	struct backing_claim *claim;

	/* A raw reservation against raw claims: half-open ranges of one disk. */
	ANSWER(backing_mutation_begin_disk(&disk_a, 10, 10, NULL, &held), 0);
	ANSWER(claim_answer(&disk_a, 19, 1), EBUSY);
	ANSWER(claim_answer(&disk_a, 20, 1), 0);
	ANSWER(claim_answer(&disk_a, 9, 1), 0);
	ANSWER(claim_answer(&disk_b, 10, 10), 0);
	backing_mutation_end(&held);
	ANSWER(claim_answer(&disk_a, 19, 1), 0);

	/* A reservation through a partition is one of the disk under it. */
	ANSWER(backing_mutation_begin_disk(&part_a, 0, 8, NULL, &held), 0);
	ANSWER(claim_answer(&disk_a, PART_OFFSET + 7, 1), EBUSY);
	ANSWER(claim_answer(&disk_a, PART_OFFSET + 8, 1), 0);
	backing_mutation_end(&held);

	/* A raw claim against reservations. */
	ANSWER(backing_claim_prepare_disk(&disk_a, 100, 10, BACKING_CLAIM_SWAP, &claim), 0);
	ANSWER(backing_mutation_begin_disk(&disk_a, 105, 1, NULL, &held), EBUSY);
	ANSWER(backing_mutation_begin_disk_filesystem(&disk_a, 105, 1, &held), EBUSY);
	ANSWER(backing_mutation_begin_disk(&disk_a, 110, 1, NULL, &held), 0);
	backing_mutation_end(&held);
	ANSWER(backing_mutation_begin_disk(&disk_a, 99, 1, NULL, &held), 0);
	backing_mutation_end(&held);
	ANSWER(backing_mutation_begin_disk(&disk_a, 105, 1, claim, &held), 0);
	backing_mutation_end(&held);
	ANSWER(backing_mutation_begin_disk(&disk_a, 99, 2, claim, &held), EBUSY);
	ANSWER(backing_claim_check_disk(&disk_a, 105, 1, NULL), EBUSY);
	ANSWER(backing_claim_check_disk(&disk_a, 0, 8, NULL), 0);
	ANSWER(claim_answer(&disk_a, 0, 1), 0);
	backing_claim_release(claim);
	ANSWER(backing_mutation_begin_disk(&disk_a, 105, 1, claim, &held), EINVAL);

	/* A file claim that is still preparing. */
	ANSWER(backing_claim_prepare_inode(&files_a[0], BACKING_CLAIM_SWAP, &claim), 0);
	ANSWER(backing_mutation_begin_inode(&files_a[0], &held), EBUSY);
	ANSWER(backing_mutation_begin_inode(&files_a[1], &held), 0);
	backing_mutation_end(&held);
	ANSWER(backing_mutation_begin_disk(&part_a, 0, 1, NULL, &held), EBUSY);
	ANSWER(backing_mutation_begin_disk_filesystem(&part_a, 200, 4, &held), 0);
	extent.disk = &part_a;
	extent.block = 200;
	extent.block_count = 8;
	ANSWER(backing_claim_finalize(claim, &extent, 1), EBUSY);
	backing_mutation_end(&held);
	ANSWER(backing_claim_finalize(claim, &extent, 1), 0);

	/*
	 * A write of the file system already in flight, beside a raw one nested
	 * in it, keeps no file claim away, and the publication refuses it only
	 * on the file's own extents.
	 */
	backing_claim_release(claim);
	ANSWER(backing_mutation_begin_disk_filesystem(&part_a, 200, 4, &held), 0);
	ANSWER(backing_mutation_begin_disk(&part_a, 200, 4, NULL, &other), 0);
	ANSWER(backing_claim_prepare_inode(&files_a[0], BACKING_CLAIM_SWAP, &claim), 0);
	ANSWER(backing_claim_finalize(claim, &extent, 1), EBUSY);
	backing_mutation_end(&other);
	ANSWER(backing_claim_finalize(claim, &extent, 1), EBUSY);
	backing_mutation_end(&held);
	ANSWER(backing_mutation_begin_disk_filesystem(&part_a, 208, 4, &held), 0);
	ANSWER(backing_claim_finalize(claim, &extent, 1), 0);
	backing_mutation_end(&held);

	/* Finalization passes over the reservation of another file. */
	backing_claim_release(claim);
	ANSWER(backing_claim_prepare_inode(&files_a[0], BACKING_CLAIM_SWAP, &claim), 0);
	ANSWER(backing_mutation_begin_inode(&files_a[1], &held), 0);
	ANSWER(backing_claim_finalize(claim, &extent, 1), 0);
	backing_mutation_end(&held);

	/* The published extents. */
	ANSWER(backing_mutation_begin_disk_filesystem(&part_a, 200, 1, &held), EBUSY);
	ANSWER(backing_mutation_begin_disk_filesystem(&part_a, 208, 1, &held), 0);
	backing_mutation_end(&held);
	ANSWER(backing_mutation_begin_disk(&part_a, 200, 1, claim, &held), 0);
	backing_mutation_end(&held);
	ANSWER(backing_mutation_begin_disk(&part_a, 208, 1, claim, &held), EBUSY);
	ANSWER(backing_mutation_begin_inode_claimed(&files_a[0], claim, &held), 0);
	ANSWER(backing_mutation_begin_inode(&files_a[0], &other), EBUSY);
	backing_mutation_end(&held);
	backing_claim_release(claim);

	/* A file reservation against claims made after it. */
	ANSWER(backing_mutation_begin_inode(&files_a[0], &held), 0);
	ANSWER(file_claim_answer(&files_a[0]), EBUSY);
	ANSWER(file_claim_answer(&files_a[1]), 0);
	ANSWER(claim_answer(&disk_a, PART_OFFSET + 500, 1), EBUSY);
	ANSWER(claim_answer(&disk_a, PART_OFFSET + PART_BLOCKS, 1), 0);
	backing_mutation_end(&held);
	ANSWER(file_claim_answer(&files_a[0]), 0);

	/* A raw reservation inside a volume against a claim on a file of it. */
	ANSWER(backing_mutation_begin_disk(&part_a, 10, 1, NULL, &held), 0);
	ANSWER(file_claim_answer(&files_a[0]), EBUSY);
	backing_mutation_end(&held);
	ANSWER(file_claim_answer(&files_a[0]), 0);
}

static void scenario_inherit(void)
{
	struct backing_mutation_guard outer;
	struct backing_mutation_guard second;
	struct backing_mutation_guard file_first;
	struct backing_mutation_guard file_second;
	struct backing_mutation_guard nested;
	struct backing_claim *first_claim;
	struct backing_claim *second_claim;

	first_claim = file_claim(&files_a[0], 200, 8);

	/* A nested raw write takes over its own thread's filesystem write. */
	ANSWER(backing_mutation_begin_disk_filesystem(&part_a, 0, 16, &outer), 0);
	ANSWER(backing_mutation_begin_disk(&part_a, 0, 8, NULL, &nested), 0);
	backing_mutation_end(&nested);
	ANSWER(backing_mutation_begin_disk(&part_a, 32, 8, NULL, &nested), EBUSY);
	borrowing = 1;
	ANSWER(backing_mutation_begin_disk(&part_a, 0, 8, NULL, &nested), EBUSY);
	borrowing = 0;
	backing_mutation_end(&outer);
	ANSWER(backing_mutation_begin_disk(&part_a, 0, 8, NULL, &nested), EBUSY);

	/* A filesystem write takes the owner of its thread's file write. */
	ANSWER(backing_mutation_begin_inode_claimed(&files_a[0], first_claim, &file_first), 0);
	borrowing = 1;
	ANSWER(backing_mutation_begin_disk_filesystem(&part_a, 200, 4, &outer), EBUSY);
	borrowing = 0;
	ANSWER(backing_mutation_begin_disk_filesystem(&part_a, 200, 4, &outer), 0);
	ANSWER(backing_mutation_begin_disk(&part_a, 200, 4, NULL, &nested), 0);
	backing_mutation_end(&nested);
	ANSWER(backing_mutation_begin_disk(&part_a, 208, 1, NULL, &nested), EBUSY);
	backing_mutation_end(&outer);
	backing_mutation_end(&file_first);

	/* The newest owned file write is the one whose owner is taken. */
	second_claim = file_claim(&files_a[1], 300, 8);
	ANSWER(backing_mutation_begin_inode_claimed(&files_a[0], first_claim, &file_first), 0);
	ANSWER(backing_mutation_begin_inode_claimed(&files_a[1], second_claim, &file_second), 0);
	ANSWER(backing_mutation_begin_disk_filesystem(&part_a, 200, 4, &outer), EBUSY);
	ANSWER(backing_mutation_begin_disk_filesystem(&part_a, 300, 4, &outer), 0);
	backing_mutation_end(&outer);
	backing_mutation_end(&file_second);
	ANSWER(backing_mutation_begin_disk_filesystem(&part_a, 200, 4, &outer), 0);
	backing_mutation_end(&outer);
	backing_mutation_end(&file_first);
	ANSWER(backing_mutation_begin_inode_claimed(&files_a[1], second_claim, &file_second), 0);
	ANSWER(backing_mutation_begin_inode_claimed(&files_a[0], first_claim, &file_first), 0);
	ANSWER(backing_mutation_begin_disk_filesystem(&part_a, 300, 4, &outer), EBUSY);
	ANSWER(backing_mutation_begin_disk_filesystem(&part_a, 200, 4, &outer), 0);
	backing_mutation_end(&outer);
	backing_mutation_end(&file_first);
	backing_mutation_end(&file_second);

	/* The newest overlapping filesystem write is the one inherited. */
	ANSWER(backing_mutation_begin_inode_claimed(&files_a[0], first_claim, &file_first), 0);
	ANSWER(backing_mutation_begin_disk_filesystem(&part_a, 0, 16, &outer), 0);
	ANSWER(backing_mutation_begin_inode_claimed(&files_a[1], second_claim, &file_second), 0);
	ANSWER(backing_mutation_begin_disk_filesystem(&part_a, 8, 16, &second), 0);
	ANSWER(backing_mutation_begin_disk(&part_a, 8, 200, NULL, &nested), EBUSY);
	backing_mutation_end(&second);
	ANSWER(backing_mutation_begin_disk(&part_a, 8, 200, NULL, &nested), 0);
	backing_mutation_end(&nested);
	backing_mutation_end(&outer);
	backing_mutation_end(&file_first);
	backing_mutation_end(&file_second);

	backing_claim_release(first_claim);
	backing_claim_release(second_claim);
	ANSWER(claim_answer(&disk_a, 0, BLOCKS), 0);
}

/* Reserves five ranges and ends them in the given order, checking what is left after each. */
static void remove_in_order(const unsigned *order)
{
	struct backing_mutation_guard *guards[5];
	unsigned held[5];
	unsigned step;
	unsigned index;

	for (index = 0; index < 5; index++) {
		guards[index] = malloc(sizeof(*guards[index]));
		CHECK(guards[index] != NULL);
		ANSWER(backing_mutation_begin_disk(&disk_a, index * 8, 8, NULL, guards[index]), 0);
		held[index] = 1;
	}
	for (step = 0; step < 5; step++) {
		index = order[step];
		backing_mutation_end(guards[index]);
		free(guards[index]);
		held[index] = 0;
		for (index = 0; index < 5; index++)
			ANSWER(claim_answer(&disk_a, index * 8, 1), held[index] ? EBUSY : 0);
	}
}

static void scenario_remove(void)
{
	unsigned order[5];
	unsigned code;
	unsigned rest;
	unsigned seen;
	unsigned place;
	unsigned permutations;

	/* Every five digits of base five that are all different. */
	permutations = 0;
	for (code = 0; code < 3125; code++) {
		rest = code;
		seen = 0;
		for (place = 0; place < 5; place++) {
			order[place] = rest % 5;
			rest /= 5;
			seen |= 1U << order[place];
		}
		if (seen != 31)
			continue;
		remove_in_order(order);
		permutations++;
	}
	CHECK(permutations == 120);
}

/* The record the hook ends while its owner is about to end it too. */
static struct backing_mutation_guard *contested;

static void end_contested(void)
{
	backing_mutation_end(contested);
}

static void scenario_twice(void)
{
	struct backing_mutation_guard guards[3];
	unsigned victim;
	unsigned index;

	for (victim = 0; victim < 3; victim++) {
		for (index = 0; index < 3; index++)
			ANSWER(backing_mutation_begin_disk(&disk_a, index * 8, 8, NULL, &guards[index]), 0);
		backing_mutation_end(&guards[victim]);
		backing_mutation_end(&guards[victim]);
		for (index = 0; index < 3; index++)
			ANSWER(claim_answer(&disk_a, index * 8, 1), index == victim ? 0 : EBUSY);
		for (index = 0; index < 3; index++)
			backing_mutation_end(&guards[index]);
		ANSWER(claim_answer(&disk_a, 0, BLOCKS), 0);

		/* The other end arrives between the first look and the lock. */
		for (index = 0; index < 3; index++)
			ANSWER(backing_mutation_begin_disk(&disk_a, index * 8, 8, NULL, &guards[index]), 0);
		contested = &guards[victim];
		before_lock = end_contested;
		backing_mutation_end(&guards[victim]);
		CHECK(before_lock == NULL);
		for (index = 0; index < 3; index++)
			ANSWER(claim_answer(&disk_a, index * 8, 1), index == victim ? 0 : EBUSY);
		for (index = 0; index < 3; index++)
			backing_mutation_end(&guards[index]);
		ANSWER(claim_answer(&disk_a, 0, BLOCKS), 0);

		/* Ending a record that holds nothing takes no lock. */
		contested = &guards[victim];
		before_lock = end_contested;
		backing_mutation_end(&guards[victim]);
		CHECK(before_lock == end_contested);
		before_lock = NULL;
	}
	backing_mutation_end(NULL);
}

/* Ends a record that a begin answered for without reserving, and checks that nothing else went. */
static void end_unreserved(struct backing_mutation_guard *guard)
{
	CHECK(!guard->active);
	backing_mutation_end(guard);
	ANSWER(claim_answer(&disk_b, 0, 1), EBUSY);
}

static void scenario_refused(void)
{
	struct backing_mutation_guard kept;
	struct backing_mutation_guard guard;
	struct backing_claim *claim;

	ANSWER(backing_mutation_begin_disk(&disk_b, 0, 8, NULL, &kept), 0);
	ANSWER(backing_claim_prepare_disk(&disk_a, 100, 10, BACKING_CLAIM_SWAP, &claim), 0);

	/* A conflict, found under the lock. */
	memset(&guard, 0xa5, sizeof(guard));
	ANSWER(backing_mutation_begin_disk(&disk_a, 100, 1, NULL, &guard), EBUSY);
	end_unreserved(&guard);
	memset(&guard, 0xa5, sizeof(guard));
	ANSWER(backing_mutation_begin_disk_filesystem(&disk_a, 100, 1, &guard), EBUSY);
	end_unreserved(&guard);

	/* Refusals before the registry is looked at. */
	memset(&guard, 0xa5, sizeof(guard));
	ANSWER(backing_mutation_begin_disk(&disk_a, BLOCKS, 1, NULL, &guard), EINVAL);
	end_unreserved(&guard);
	memset(&guard, 0xa5, sizeof(guard));
	ANSWER(backing_mutation_begin_disk_filesystem(&disk_a, BLOCKS, 1, &guard), EINVAL);
	end_unreserved(&guard);
	memset(&guard, 0xa5, sizeof(guard));
	ANSWER(backing_mutation_begin_retired_disk(&disk_a, &guard), EINVAL);
	end_unreserved(&guard);
	identity_error = EIO;
	memset(&guard, 0xa5, sizeof(guard));
	ANSWER(backing_mutation_begin_inode(&files_a[0], &guard), EIO);
	end_unreserved(&guard);
	identity_error = 0;
	ANSWER(backing_mutation_begin_disk(&disk_a, 0, 1, NULL, NULL), EINVAL);
	ANSWER(backing_mutation_begin_disk_filesystem(&disk_a, 0, 1, NULL), EINVAL);
	ANSWER(backing_mutation_begin_retired_disk(&disk_a, NULL), EINVAL);
	ANSWER(backing_mutation_begin_inode(&files_a[0], NULL), EINVAL);

	/* Files that need no reservation. */
	memset(&guard, 0xa5, sizeof(guard));
	ANSWER(backing_mutation_begin_inode(&file_none, &guard), 0);
	end_unreserved(&guard);
	memset(&guard, 0xa5, sizeof(guard));
	ANSWER(backing_mutation_begin_inode(&directory, &guard), 0);
	end_unreserved(&guard);

	/* A disk whose media is gone is reserved whole. */
	backing_claim_release(claim);
	atomic_raw_store_release(&disk_a.d_media_revoked, 1);
	ANSWER(backing_mutation_begin_retired_disk(&disk_a, &guard), 0);
	ANSWER(claim_answer(&disk_a, BLOCKS - 1, 1), EBUSY);
	backing_mutation_end(&guard);
	ANSWER(claim_answer(&disk_a, BLOCKS - 1, 1), 0);
	backing_mutation_end(&kept);
	ANSWER(claim_answer(&disk_b, 0, 1), 0);
}

/* Holds, probes and ends reservations of one thread's own blocks. */
static void *worker(void *argument)
{
	struct backing_mutation_guard *held[WORKER_HELD];
	uint64_t base;
	uint64_t block;
	unsigned state;
	unsigned step;
	unsigned slot;

	base = (uint64_t)(uintptr_t)argument * 1000U;
	state = (unsigned)(uintptr_t)argument * 7919U + 1U;
	for (slot = 0; slot < WORKER_HELD; slot++)
		held[slot] = NULL;
	for (step = 0; step < WORKER_STEPS; step++) {
		state = state * 1103515245U + 12345U;
		slot = (state >> 16) % WORKER_HELD;
		block = 20000U + base + slot * 8U;
		if (held[slot] != NULL) {
			if ((state & 3U) == 0)
				ANSWER(claim_answer(&disk_a, block, 1), EBUSY);
			backing_mutation_end(held[slot]);
			free(held[slot]);
			held[slot] = NULL;
			continue;
		}
		held[slot] = malloc(sizeof(*held[slot]));
		CHECK(held[slot] != NULL);
		if ((state & 4U) != 0)
			ANSWER(backing_mutation_begin_disk(&disk_a, block, 8, NULL, held[slot]), 0);
		else
			ANSWER(backing_mutation_begin_disk_filesystem(&disk_a, block, 8, held[slot]), 0);
	}
	for (slot = 0; slot < WORKER_HELD; slot++) {
		if (held[slot] == NULL)
			continue;
		backing_mutation_end(held[slot]);
		free(held[slot]);
	}
	return NULL;
}

/* A record that was full of something else, then filled by each kind of begin. */
static void scenario_stale(void)
{
	struct backing_mutation_guard guard;

	/* A raw write inside the volume of a file. */
	memset(&guard, 0xa5, sizeof(guard));
	ANSWER(backing_mutation_begin_disk(&part_a, 10, 1, NULL, &guard), 0);
	ANSWER(file_claim_answer(&files_a[0]), EBUSY);
	backing_mutation_end(&guard);
	ANSWER(file_claim_answer(&files_a[0]), 0);

	/* A filesystem write inside it, which a claim on a raw range of it still meets. */
	memset(&guard, 0xa5, sizeof(guard));
	ANSWER(backing_mutation_begin_disk_filesystem(&part_a, 10, 1, &guard), 0);
	ANSWER(file_claim_answer(&files_a[0]), 0);
	ANSWER(claim_answer(&part_a, 10, 1), EBUSY);
	backing_mutation_end(&guard);
	ANSWER(file_claim_answer(&files_a[0]), 0);

	/* A write of the file itself. */
	memset(&guard, 0xa5, sizeof(guard));
	ANSWER(backing_mutation_begin_inode(&files_a[0], &guard), 0);
	ANSWER(file_claim_answer(&files_a[0]), EBUSY);
	ANSWER(file_claim_answer(&files_a[1]), 0);
	backing_mutation_end(&guard);
	ANSWER(file_claim_answer(&files_a[0]), 0);
}

static struct backing_mutation_guard shared[SHARED_RECORDS];

/*
 * Ends every shared record; another thread does the same.  The one that is
 * given a non-null argument writes to each record as soon as its end has come
 * back, as an owner that uses the memory again does.
 */
static void *ender(void *argument)
{
	unsigned index;

	for (index = 0; index < SHARED_RECORDS; index++) {
		backing_mutation_end(&shared[index]);
		if (argument == NULL)
			continue;
		shared[index].next = NULL;
		shared[index].previous = NULL;
		shared[index].generation = 0;
	}
	return NULL;
}

static void scenario_threads(void)
{
	unsigned long threads[WORKERS];
	unsigned long enders[2];
	unsigned index;
	unsigned round;

	for (index = 0; index < WORKERS; index++)
		CHECK(pthread_create(&threads[index], NULL, worker, (void *)(uintptr_t)index) == 0);
	for (index = 0; index < WORKERS; index++)
		CHECK(pthread_join(threads[index], NULL) == 0);
	ANSWER(claim_answer(&disk_a, 0, BLOCKS), 0);

	for (round = 0; round < 10; round++) {
		for (index = 0; index < SHARED_RECORDS; index++)
			ANSWER(backing_mutation_begin_disk(&disk_a, index, 1, NULL, &shared[index]), 0);
		for (index = 0; index < 2; index++)
			CHECK(pthread_create(&enders[index], NULL, ender, index == 0 ? shared : NULL) == 0);
		for (index = 0; index < 2; index++)
			CHECK(pthread_join(enders[index], NULL) == 0);
		ANSWER(claim_answer(&disk_a, 0, BLOCKS), 0);
	}
}

/* A copy of the only live record is not what the head leads to. */
static void scenario_copied(void)
{
	struct backing_mutation_guard first;
	struct backing_mutation_guard copy;

	ANSWER(backing_mutation_begin_disk(&disk_a, 0, 8, NULL, &first), 0);
	copy = first;
	stopping = "copied";
	backing_mutation_end(&copy);
	CHECK(!"a copy of the newest record was taken out of the list");
}

/* Nor is a copy of an older one what the record before it leads to. */
static void scenario_older(void)
{
	struct backing_mutation_guard first;
	struct backing_mutation_guard second;
	struct backing_mutation_guard copy;

	ANSWER(backing_mutation_begin_disk(&disk_a, 0, 8, NULL, &first), 0);
	ANSWER(backing_mutation_begin_disk(&disk_a, 8, 8, NULL, &second), 0);
	copy = first;
	stopping = "older";
	backing_mutation_end(&copy);
	CHECK(!"a copy of an older record was taken out of the list");
}

/* A follower that no longer leads back to a record. */
static void scenario_broken(void)
{
	struct backing_mutation_guard first;
	struct backing_mutation_guard second;

	ANSWER(backing_mutation_begin_disk(&disk_a, 0, 8, NULL, &first), 0);
	ANSWER(backing_mutation_begin_disk(&disk_a, 8, 8, NULL, &second), 0);
	first.previous = NULL;
	stopping = "broken";
	backing_mutation_end(&second);
	CHECK(!"a record with a broken neighbor was taken out of the list");
}

static const struct scenario scenarios[] = {
	{ "many", scenario_many },
	{ "conflicts", scenario_conflicts },
	{ "inherit", scenario_inherit },
	{ "remove", scenario_remove },
	{ "twice", scenario_twice },
	{ "refused", scenario_refused },
	{ "stale", scenario_stale },
	{ "threads", scenario_threads },
	{ "copied", scenario_copied },
	{ "older", scenario_older },
	{ "broken", scenario_broken },
};

int strcmp(const char *, const char *);

int main(int argc, char **argv)
{
	unsigned index;

	for (index = 0; index < sizeof(scenarios) / sizeof(scenarios[0]); index++) {
		if (argc < 2) {
			printf("%s\n", scenarios[index].name);
			continue;
		}
		if (strcmp(argv[1], scenarios[index].name) != 0)
			continue;
		setup();
		scenarios[index].run();
		CHECK(lock_depth == 0);
		printf("%s: PASS\n", scenarios[index].name);
		return 0;
	}
	return argc < 2 ? 0 : 2;
}
