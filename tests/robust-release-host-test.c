/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the walk an ending thread makes over its robust mutexes
 * (src/kern/proc/robust.c with robust-logic.c): while it walks, the thread is
 * marked so that its waits and frames are those of an ending thread, and a
 * walk that ran short of memory says so in one line, at most once a minute
 * for the whole kernel.
 *
 * The kernel source src/kern/proc/robust.c is included into this file.  The
 * user memory is a fake one of 4 KiB whose copies can be made to fail.
 *
 * Build and run from the top of the tree:
 *   sh tests/robust-release-host-test.sh
 *
 * The last line is "robust-release-host-test: PASS".
 */

#ifdef ROBUST_RELEASE_TEST_SOURCE
#include ROBUST_RELEASE_TEST_SOURCE
#else
#include "../src/kern/proc/robust.c"
#endif

int printf(const char *, ...);
int strcmp(const char *, const char *);
void exit(int) __attribute__((noreturn));
void *memcpy(void *, const void *, size_t);
void *memset(void *, int, size_t);

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			exit(1);					\
		}							\
	} while (0)

/* The fake user memory and the places of the list in it. */
#define MEMORY_BASE	0x10000UL
#define MEMORY_SIZE	0x1000U
#define HEAD_AT		(MEMORY_BASE + 0x100U)
#define LINK_AT		(MEMORY_BASE + 0x200U)
#define WORD_AT		(LINK_AT - 4U)
#define TID		7

struct process process0;
static struct process process;
static struct thread thread;
static unsigned char memory[MEMORY_SIZE];

/* The one copy that fails, and with what. */
static uintptr_t fail_read;
static uintptr_t fail_write;
static int fail_error;

/* The clock, in ticks of one millisecond, and what was logged. */
static uint64_t ticks;
static unsigned lines;

struct thread *
thread_current(void)
{
	return &thread;
}

uint64_t
sched_ticks(void)
{
	return ticks;
}

uint64_t
kern_ticks_to_ms(uint64_t count)
{
	return count;
}

int
copyin(uintptr_t source, void *destination, size_t size)
{
	/* A thread is marked as ending while it walks. */
	CHECK(thread.vm_exit_deadline == UINT64_MAX);
	CHECK(source >= MEMORY_BASE && source + size <= MEMORY_BASE + MEMORY_SIZE);
	if (source == fail_read)
		return fail_error;
	memcpy(destination, memory + (source - MEMORY_BASE), size);
	return 0;
}

int
copyout(const void *source, uintptr_t destination, size_t size)
{
	CHECK(thread.vm_exit_deadline == UINT64_MAX);
	CHECK(destination >= MEMORY_BASE &&
	    destination + size <= MEMORY_BASE + MEMORY_SIZE);
	if (destination == fail_write)
		return fail_error;
	memcpy(memory + (destination - MEMORY_BASE), source, size);
	return 0;
}

int
usync_wake(uintptr_t address, uintptr_t key, uintptr_t offset, unsigned count)
{
	(void)address;
	(void)key;
	(void)offset;
	(void)count;
	return 0;
}

int
vmspace_shared_mapping_key(struct vmspace *vm, uintptr_t address, size_t size,
    struct vm_object **object, uintptr_t *offset)
{
	(void)vm;
	(void)address;
	(void)size;
	(void)object;
	(void)offset;
	return ENOENT;
}

void
vm_object_put(struct vm_object *object)
{
	(void)object;
	CHECK(0);
}

void
kern_logf(const char *format, ...)
{
	(void)format;
	lines++;
}

/* Registers a list of one mutex the thread holds. */
static void
arrange(void)
{
	struct kern_robust_head head;
	uint32_t word;
	uint64_t next;

	memset(memory, 0, sizeof(memory));
	memset(&head, 0, sizeof(head));
	head.first = LINK_AT;
	head.lock_offset = -4;
	memcpy(memory + (HEAD_AT - MEMORY_BASE), &head, sizeof(head));
	next = 0;
	memcpy(memory + (LINK_AT - MEMORY_BASE), &next, sizeof(next));
	word = TID;
	memcpy(memory + (WORD_AT - MEMORY_BASE), &word, sizeof(word));
	thread.proc = &process;
	thread.tid = TID;
	thread.robust_head = HEAD_AT;
	thread.vm_exit_deadline = 0;
	process.pid = 42;
	process.robust_deadline = 0;
	fail_read = 0;
	fail_write = 0;
	fail_error = 0;
}

/*
 * Walks with one access failing, a minute after the walk before, and reports
 * how many lines it logged.
 */
static unsigned
walk(uintptr_t read, uintptr_t write, int error)
{
	arrange();
	fail_read = read;
	fail_write = write;
	fail_error = error;
	ticks += 61U * 1000U;
	lines = 0;
	robust_release_current();
	CHECK(thread.vm_exit_deadline == 0);
	CHECK(thread.robust_head == 0);
	/* Only a wait for memory sets the deadline the process shares. */
	CHECK(process.robust_deadline == 0);
	return lines;
}

int
main(void)
{
	uint32_t word;

	/* A walk with memory marks the mutex and says nothing. */
	CHECK(walk(0, 0, 0) == 0);
	memcpy(&word, memory + (WORD_AT - MEMORY_BASE), sizeof(word));
	CHECK(word != TID);

	/* Each access short of memory is said in one line. */
	CHECK(walk(HEAD_AT, 0, ENOMEM) == 1);
	CHECK(walk(LINK_AT, 0, ENOMEM) == 1);
	CHECK(walk(WORD_AT, 0, ENOMEM) == 1);
	CHECK(walk(0, WORD_AT, ENOMEM) == 1);

	/* A list that is wrong is not a shortage. */
	CHECK(walk(HEAD_AT, 0, EFAULT) == 0);
	CHECK(walk(LINK_AT, 0, EFAULT) == 0);
	CHECK(walk(WORD_AT, 0, EFAULT) == 0);
	CHECK(walk(0, WORD_AT, EFAULT) == 0);

	/* A second walk within a minute keeps quiet, and a later one speaks. */
	CHECK(walk(HEAD_AT, 0, ENOMEM) == 1);
	arrange();
	fail_read = HEAD_AT;
	fail_error = ENOMEM;
	ticks += 59U * 1000U;
	lines = 0;
	robust_release_current();
	CHECK(lines == 0);
	CHECK(walk(HEAD_AT, 0, ENOMEM) == 1);

	/* A thread with no list is not marked and walks nothing. */
	arrange();
	thread.robust_head = 0;
	robust_release_current();
	CHECK(thread.vm_exit_deadline == 0);

	printf("robust-release-host-test: PASS\n");
	return 0;
}
