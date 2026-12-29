/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs an append that is written in two chunks against another user of the
 * same file, on the host.
 *
 * write() hands a long buffer to the file a chunk at a time, and writev() at
 * least one chunk for each element, all in one transaction (file_io_begin()
 * to file_io_complete()).  The kernel sources src/kern/vfs/file.c,
 * src/kern/vfs/inode.c and src/kern/vm/object-content.c are linked as they
 * are, over a file this test keeps in memory.  Three things use the file:
 *
 *   - the appender writes its first chunk, and then its second;
 *   - a reader of the cached file begins between the two chunks, which it can
 *     do without the file's I/O lock, and stays until everybody waits;
 *   - the other user, through an open file of its own, appends, truncates or
 *     reads.
 *
 * One thread runs at a time.  Whenever a thread has to wait, the other user
 * goes first if it can, then the appender, and the reader ends only when
 * neither can go on.  That is one order the kernel's locks allow; a thread
 * that waits for a lock somebody holds, or sleeps on a queue nobody woke,
 * never runs.
 *
 * It checks that:
 *   - alone: the append lands whole at the end when only the reader is there;
 *   - append-kept: every byte of both appends is in the file, each append's
 *     in order;
 *   - truncate-hole: a truncation to nothing leaves no hole in the file;
 *   - limit: with other bytes at the end by then, the second chunk is judged
 *     by the file's new end: it is refused past the limit of the file's size,
 *     and reported so, rather than written over the other bytes;
 *   - limit-cut: a second chunk that crosses the limit is cut there;
 *   - short: a second chunk of which the file takes a part ends the append
 *     after that part;
 *   - error: a second chunk the file refuses changes neither the file nor
 *     its end;
 *   - append-whole: nothing stands between the two chunks of the append;
 *   - truncate-whole: the truncation comes before the whole append, or
 *     after it;
 *   - reader-waits: a read that begins while the appender waits for the
 *     first reader begins after the second chunk, and reads all of the
 *     append.
 *
 * In limit, short and error no other thread writes: the test itself puts
 * other bytes at the end between the two chunks, to check that a later chunk
 * is placed at the end the file has by then.  A write that waited for the
 * device to take dirty data can meet such an end.
 *
 * In every scenario the appender's position ends after the last of its own
 * bytes, whatever its second chunk was answered.  A truncation that comes
 * after the append leaves that position where it was.
 *
 * Build and run it with tests/file-append-chunks-host-test.sh.
 */

#include "file-append-chunks-threads.h"

#include "kern/backing-claim.h"
#include "kern/clock.h"
#include "kern/cred.h"
#include "kern/klog.h"
#include "errno.h"
#include "stdio.h"
#include "kern/file.h"
#include "kern/inode.h"
#include "kern/io-stats.h"
#include "kern/kcrt.h"
#include "kern/lock.h"
#include "kern/mount.h"
#include "kern/vm-object.h"
#include "kern/vm-reclaim.h"
#include "kern/waitq.h"
#include "vm/object-internal.h"

void abort(void);

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			(void)fflush(NULL);				\
			abort();					\
		}							\
	} while (0)

/* The threads: the program's own, which ends the reader, and the two writers. */
#define THREAD_MAIN	0U
#define THREAD_APPENDER	1U
#define THREAD_OTHER	2U
#define THREADS		3U

/* The bytes the file begins with, and those of each piece written. */
#define OLD_BYTES	100U
#define CHUNK_BYTES	300U
#define OTHER_BYTES	500U
#define FILE_BYTES	4096U

/* What keeps a thread from running: a lock another one holds, or a queue nobody woke. */
struct waiter {
	int started;
	int finished;
	struct mutex *mutex;
	const struct wait_queue *queue;
	uint64_t sequence;
};

static struct waiter waiters[THREADS];

/* The file, its contents, and an open file for each user. */
static struct inode inode;
static struct mount volume;
static struct file appender_file;
static struct file other_file;
static struct file reader_file;
static struct file_ops file_ops;
static struct inode_ops inode_ops;
static char contents[FILE_BYTES];

/* The reader's transaction, from its first bytes to its end. */
static struct file_io reader_io;
static int reader_open;

/* The object the reader's cache pin names; nothing looks inside it. */
static struct vm_object reader_object;

/* What the other user does, and whether it is there at all. */
static void (*other_action)(void);

/* What each writer was answered. */
static ssize_t first_result;
static ssize_t second_result;
static ssize_t other_result;

/* The bytes the other user read, and the file's size when its read began. */
static char read_bytes[FILE_BYTES];
static off_t size_at_read;

/* The limit of the file's size the appender runs under, and whether its second chunk hit it. */
static uint64_t size_limit = UINT64_MAX;
static int limit_hit;

/* What the file system takes of the appender's second chunk, or the error it answers. */
static ssize_t second_answer = (ssize_t)CHUNK_BYTES;
static int answer_second;

/* Whether other bytes come to stand at the end between the two chunks. */
static int bytes_between;

/* What the appender's second chunk is to be answered. */
static ssize_t second_expected = (ssize_t)CHUNK_BYTES;

static void run_scenario(void (*action)(void));
static void appender_main(void);
static void append_between(void);
static void other_main(void);
static void other_append(void);
static void other_truncate(void);
static void other_read(void);
static void set_limit(void);
static void set_limit_cut(void);
static void set_short(void);
static void set_error(void);
static void reader_begin(void);
static void reader_end(void);
static void schedule(int leaving);
static int runnable(unsigned number);
static ssize_t memory_write(struct file *file, const void *buffer, size_t length);
static ssize_t memory_read(struct file *file, void *buffer, size_t length);
static int memory_truncate(struct inode *file_inode, off_t size);
static unsigned run_of(size_t start, char byte);
static void print_contents(void);
static int check_append_kept(void);
static int check_append_whole(void);
static int check_truncate_hole(void);
static int check_truncate_whole(void);
static int check_alone(void);
static int check_limit(void);
static int check_limit_cut(void);
static int check_short(void);
static int check_error(void);
static int check_reader_waits(void);
static void check_position(void);

/* The scenarios, by the names the command line takes. */
static const struct {
	const char *name;
	void (*action)(void);
	int (*check)(void);
	void (*prepare)(void);
} scenarios[] = {
	{ "alone", NULL, check_alone, NULL },
	{ "append-kept", other_append, check_append_kept, NULL },
	{ "truncate-hole", other_truncate, check_truncate_hole, NULL },
	{ "limit", NULL, check_limit, set_limit },
	{ "limit-cut", NULL, check_limit_cut, set_limit_cut },
	{ "short", NULL, check_short, set_short },
	{ "error", NULL, check_error, set_error },
	{ "append-whole", other_append, check_append_whole, NULL },
	{ "truncate-whole", other_truncate, check_truncate_whole, NULL },
	{ "reader-waits", other_read, check_reader_waits, NULL }
};

#define SCENARIOS	(sizeof(scenarios) / sizeof(scenarios[0]))

/* Names the scenarios, or runs the one named. */
int
main(
	int argc,
	char **argv)
{
	size_t i;
	int good;

	/* Without a name, lists them all. */
	if (argc < 2) {
		for (i = 0; i < SCENARIOS; i++)
			printf("%s\n", scenarios[i].name);
		return 0;
	}

	/* Runs the one named, and shows the file it left. */
	for (i = 0; i < SCENARIOS; i++) {
		if (kern_strcmp(argv[1], scenarios[i].name) != 0)
			continue;
		if (scenarios[i].prepare != NULL)
			scenarios[i].prepare();
		run_scenario(scenarios[i].action);
		print_contents();
		check_position();
		good = scenarios[i].check();
		if (good)
			printf("%s: PASS\n", scenarios[i].name);
		else
			printf("%s: FAIL\n", scenarios[i].name);
		return !good;
	}
	printf("no such scenario\n");
	return 2;
}

/* Lays the file out, and lets the appender and the other user run to their ends. */
static void
run_scenario(
	void (*action)(void))
{
	struct file *files[3];
	size_t i;

	/* A file of a few old bytes, open three times. */
	kern_memset(contents, 'o', OLD_BYTES);
	inode_ops.truncate = memory_truncate;
	inode.i_type = INODE_REG;
	inode.i_mode = 0644;
	inode.i_size = OLD_BYTES;
	inode.i_mount = &volume;
	inode.i_op = &inode_ops;
	file_ops.write = memory_write;
	file_ops.read = memory_read;
	files[0] = &appender_file;
	files[1] = &other_file;
	files[2] = &reader_file;
	for (i = 0; i < 3U; i++) {
		files[i]->f_inode = &inode;
		files[i]->f_vm_inode = &inode;
		files[i]->f_ops = &file_ops;
		atomic_store_release(&files[i]->f_flags, O_RDWR | O_APPEND);
	}
	atomic_store_release(&reader_file.f_flags, O_RDONLY);

	/* Starts the appender, which starts the reader and the other user between its chunks. */
	other_action = action;
	turn_thread(THREAD_APPENDER, appender_main);
	turn_thread(THREAD_OTHER, other_main);
	waiters[THREAD_MAIN].started = 1;
	waiters[THREAD_APPENDER].started = 1;
	schedule(0);

	/* Neither writer can go on now: the reader ends. */
	if (reader_open)
		reader_end();
	schedule(0);
	CHECK(waiters[THREAD_APPENDER].finished);
	CHECK(action == NULL || waiters[THREAD_OTHER].finished);

	/* Every writer was told what became of its bytes. */
	CHECK(first_result == (ssize_t)CHUNK_BYTES);
	CHECK(second_result == second_expected);
	if (action == other_append)
		CHECK(other_result == (ssize_t)OTHER_BYTES);
	if (action == other_truncate)
		CHECK(other_result == 0);
}

/* Appends two chunks in one transaction, as write() and writev() do. */
static void
appender_main(void)
{
	static char first[CHUNK_BYTES];
	static char second[CHUNK_BYTES];
	struct file_io io;
	int error;

	kern_memset(first, '1', sizeof(first));
	kern_memset(second, '2', sizeof(second));
	error = file_io_begin(&appender_file, FILE_IO_WRITE, 0, 0, &io);
	CHECK(error == 0);
	file_io_set_growth_limit(&io, size_limit);
	first_result = file_io_transfer(&io, first, sizeof(first));

	/* Other bytes come to stand at the end, where the scenario asks for them. */
	if (bytes_between)
		append_between();

	/* A reader begins here, and the other user is not held back either. */
	reader_begin();
	if (other_action != NULL)
		waiters[THREAD_OTHER].started = 1;

	/* Only the second chunk's own write is answered otherwise than in full. */
	answer_second = 1;
	second_result = file_io_transfer(&io, second, sizeof(second));
	limit_hit = file_io_take_growth_limit_hit(&io);
	(void)file_io_complete(&io, second_result);
	waiters[THREAD_APPENDER].finished = 1;
	schedule(1);
}

/* Puts another writer's bytes at the end of the file, without a call of the kernel's. */
static void
append_between(void)
{
	kern_memset(contents + inode.i_size, 'b', OTHER_BYTES);
	inode.i_size += (off_t)OTHER_BYTES;
}

/* Does the other user's one call. */
static void
other_main(void)
{
	other_action();
	waiters[THREAD_OTHER].finished = 1;
	schedule(1);
}

/* Appends through an open file of its own. */
static void
other_append(void)
{
	static char bytes[OTHER_BYTES];

	kern_memset(bytes, 'b', sizeof(bytes));
	other_result = file_write(&other_file, bytes, sizeof(bytes));
}

/* Truncates the file to nothing. */
static void
other_truncate(void)
{
	other_result = inode_truncate(&inode, 0);
}

/* Limits the size to where the append would end if nobody came between. */
static void
set_limit(void)
{
	size_limit = OLD_BYTES + 2U * CHUNK_BYTES;
	second_expected = -EFBIG;
	bytes_between = 1;
}

/* Limits the size to 100 bytes into the second chunk. */
static void
set_limit_cut(void)
{
	size_limit = OLD_BYTES + CHUNK_BYTES + 100U;
	second_expected = 100;
}

/* Lets the file take 70 bytes of the second chunk. */
static void
set_short(void)
{
	second_answer = 70;
	second_expected = 70;
	bytes_between = 1;
}

/* Lets the file refuse the second chunk. */
static void
set_error(void)
{
	second_answer = -EIO;
	second_expected = -EIO;
	bytes_between = 1;
}

/* Reads the whole file through an open file of its own. */
static void
other_read(void)
{
	struct file_io io;
	int error;

	error = file_io_begin(&other_file, FILE_IO_READ, 0, 0, &io);
	CHECK(error == 0);
	size_at_read = inode.i_size;
	other_result = file_io_transfer(&io, read_bytes, sizeof(read_bytes));
	(void)file_io_complete(&io, other_result);
}

/* Begins a read of the cached file, which takes its lease on the contents. */
static void
reader_begin(void)
{
	int error;

	error = file_io_begin(&reader_file, FILE_IO_READ, 0, 0, &reader_io);
	CHECK(error == 0);
	CHECK(reader_io.held_content_read);
	CHECK(!reader_io.held_inode_io);
	reader_open = 1;
}

/* Ends the read. */
static void
reader_end(void)
{
	reader_open = 0;
	(void)file_io_complete(&reader_io, 0);
}

/*
 * Gives the turn to the first thread that can run: the other user, the
 * appender, and at last the program's own.  A thread that is leaving does
 * not get it back.
 */
static void
schedule(
	int leaving)
{
	unsigned self;
	unsigned next;

	self = turn_number();
	if (runnable(THREAD_OTHER))
		next = THREAD_OTHER;
	else if (runnable(THREAD_APPENDER))
		next = THREAD_APPENDER;
	else
		next = THREAD_MAIN;
	if (leaving) {
		turn_leave(next);
		return;
	}
	if (next != self)
		turn_give(next);
}

/* Reports whether a thread is there and nothing keeps it. */
static int
runnable(
	unsigned number)
{
	const struct waiter *waiter;

	waiter = &waiters[number];
	if (!waiter->started || waiter->finished)
		return 0;
	if (waiter->mutex != NULL && waiter->mutex->locked)
		return 0;
	if (waiter->queue != NULL && waiter->queue->sequence == waiter->sequence)
		return 0;
	return 1;
}

/* The file system: writes the bytes at the offset the transaction chose. */
static ssize_t
memory_write(
	struct file *file,
	const void *buffer,
	size_t length)
{
	off_t offset;

	offset = file->f_offset;
	CHECK(inode.i_io_lock.locked);
	CHECK(offset >= 0 && (size_t)offset + length <= sizeof(contents));

	/* The appender's second chunk is answered as the scenario asks. */
	if (file == &appender_file && answer_second && second_answer < (ssize_t)length) {
		if (second_answer < 0)
			return second_answer;
		length = (size_t)second_answer;
	}
	kern_memcpy(contents + offset, buffer, length);
	file->f_offset = offset + (off_t)length;
	return (ssize_t)length;
}

/*
 * The file system: reads the other user's bytes.  The first reader only holds
 * the file; it asks for none.
 */
static ssize_t
memory_read(
	struct file *file,
	void *buffer,
	size_t length)
{
	off_t offset;
	size_t left;

	CHECK(file == &other_file);
	offset = file->f_offset;
	CHECK(offset >= 0);
	if (offset >= inode.i_size)
		return 0;
	left = (size_t)(inode.i_size - offset);
	if (length > left)
		length = left;
	kern_memcpy(buffer, contents + offset, length);
	file->f_offset = offset + (off_t)length;
	return (ssize_t)length;
}

/* The file system: clears what a truncation cuts off, so that a hole reads as zeroes. */
static int
memory_truncate(
	struct inode *file_inode,
	off_t size)
{
	CHECK(file_inode == &inode);
	CHECK(size >= 0 && size <= inode.i_size);
	kern_memset(contents + size, 0, sizeof(contents) - (size_t)size);
	return 0;
}

/* Counts how many times a byte stands from a place on. */
static unsigned
run_of(
	size_t start,
	char byte)
{
	unsigned count;

	count = 0;
	while (start + count < (size_t)inode.i_size && contents[start + count] == byte)
		count++;
	return count;
}

/* Shows the file as runs of one byte. */
static void
print_contents(void)
{
	size_t at;
	unsigned count;
	char shown;

	printf("%u bytes:", (unsigned)inode.i_size);
	for (at = 0; at < (size_t)inode.i_size; at += count) {
		count = run_of(at, contents[at]);
		shown = contents[at];
		if (shown == 0)
			shown = '0';
		printf(" %c*%u", shown, count);
	}
	printf("\n");
}

/* Both appends are there in full, whatever their order. */
static int
check_append_kept(void)
{
	size_t at;
	unsigned count;
	unsigned first;
	unsigned second;
	unsigned other;

	first = 0;
	second = 0;
	other = 0;
	if (run_of(0, 'o') != OLD_BYTES)
		return 0;
	for (at = OLD_BYTES; at < (size_t)inode.i_size; at += count) {
		count = run_of(at, contents[at]);
		if (contents[at] == '1') {
			if (second != 0)
				return 0;
			first += count;
		} else if (contents[at] == '2') {
			second += count;
		} else if (contents[at] == 'b') {
			other += count;
		} else {
			return 0;
		}
	}
	return first == CHUNK_BYTES && second == CHUNK_BYTES && other == OTHER_BYTES;
}

/* The two chunks stand together, and the other append on one side of them. */
static int
check_append_whole(void)
{
	size_t at;

	if (!check_append_kept())
		return 0;
	at = OLD_BYTES + run_of(OLD_BYTES, 'b');
	at += run_of(at, '1');
	return run_of(at, '2') == CHUNK_BYTES;
}

/* The file holds nothing but bytes that were written. */
static int
check_truncate_hole(void)
{
	size_t at;

	for (at = 0; at < (size_t)inode.i_size; at++) {
		if (contents[at] == 0)
			return 0;
	}
	return 1;
}

/* The file is empty, or holds the whole append. */
static int
check_truncate_whole(void)
{
	if (inode.i_size == 0)
		return 1;
	return inode.i_size == (off_t)(2U * CHUNK_BYTES) &&
	    run_of(0, '1') == CHUNK_BYTES &&
	    run_of(CHUNK_BYTES, '2') == CHUNK_BYTES;
}

/* The other user's read began after the whole append, and saw every byte of it. */
static int
check_reader_waits(void)
{
	size_t total;

	total = OLD_BYTES + 2U * CHUNK_BYTES;
	if (size_at_read != (off_t)total)
		return 0;
	if (other_result != (ssize_t)total)
		return 0;
	if (kern_memcmp(read_bytes, contents, total) != 0)
		return 0;
	return check_alone();
}

/* The append follows the old bytes. */
static int
check_alone(void)
{
	return inode.i_size == (off_t)(OLD_BYTES + 2U * CHUNK_BYTES) &&
	    run_of(0, 'o') == OLD_BYTES &&
	    run_of(OLD_BYTES, '1') == CHUNK_BYTES &&
	    run_of(OLD_BYTES + CHUNK_BYTES, '2') == CHUNK_BYTES;
}

/* The second chunk was refused past the limit; the first and the other append stand. */
static int
check_limit(void)
{
	return limit_hit &&
	    inode.i_size == (off_t)(OLD_BYTES + CHUNK_BYTES + OTHER_BYTES) &&
	    run_of(OLD_BYTES, '1') == CHUNK_BYTES &&
	    run_of(OLD_BYTES + CHUNK_BYTES, 'b') == OTHER_BYTES;
}

/* The second chunk ends at the limit. */
static int
check_limit_cut(void)
{
	return limit_hit &&
	    inode.i_size == (off_t)(OLD_BYTES + CHUNK_BYTES + 100U) &&
	    run_of(OLD_BYTES, '1') == CHUNK_BYTES &&
	    run_of(OLD_BYTES + CHUNK_BYTES, '2') == 100U;
}

/* What the file took of the second chunk stands after the other append. */
static int
check_short(void)
{
	return !limit_hit &&
	    inode.i_size == (off_t)(OLD_BYTES + CHUNK_BYTES + OTHER_BYTES + 70U) &&
	    run_of(OLD_BYTES, '1') == CHUNK_BYTES &&
	    run_of(OLD_BYTES + CHUNK_BYTES, 'b') == OTHER_BYTES &&
	    run_of(OLD_BYTES + CHUNK_BYTES + OTHER_BYTES, '2') == 70U;
}

/* The file ends with the other append. */
static int
check_error(void)
{
	return !limit_hit &&
	    inode.i_size == (off_t)(OLD_BYTES + CHUNK_BYTES + OTHER_BYTES) &&
	    run_of(OLD_BYTES, '1') == CHUNK_BYTES &&
	    run_of(OLD_BYTES + CHUNK_BYTES, 'b') == OTHER_BYTES;
}

/*
 * The appender's position: after what it wrote last, or after its first chunk.
 * A truncation comes after the whole append, and does not move it.
 */
static void
check_position(void)
{
	size_t at;

	if (second_result < 0) {
		CHECK(appender_file.f_offset == (off_t)(OLD_BYTES + CHUNK_BYTES));
		return;
	}
	at = (size_t)appender_file.f_offset;
	if (other_action == other_truncate) {
		CHECK(at == OLD_BYTES + CHUNK_BYTES + (size_t)second_result);
		return;
	}
	CHECK(at >= (size_t)second_result && at <= (size_t)inode.i_size);
	CHECK(run_of(at - (size_t)second_result, '2') == (unsigned)second_result);
}

/* The locks: a thread that finds one held gives the turn away until it is free. */
void
mutex_lock(
	struct mutex *mutex)
{
	struct waiter *waiter;

	waiter = &waiters[turn_number()];
	while (mutex->locked) {
		waiter->mutex = mutex;
		CHECK(turn_number() != THREAD_MAIN);
		schedule(0);
	}
	waiter->mutex = NULL;
	mutex->locked = 1;
}

int
mutex_trylock(
	struct mutex *mutex)
{
	if (mutex->locked)
		return 0;
	mutex->locked = 1;
	return 1;
}

void
mutex_unlock(
	struct mutex *mutex)
{
	CHECK(mutex->locked);
	mutex->locked = 0;
}

/* The queues: a sleeper runs again once the queue was woken after its look at it. */
uint64_t
waitq_sequence(
	const struct wait_queue *queue)
{
	return queue->sequence;
}

int
waitq_sleep(
	struct wait_queue *queue,
	struct spinlock *lock,
	uint64_t observed,
	uint64_t deadline,
	unsigned flags)
{
	struct waiter *waiter;

	(void)lock;
	(void)flags;
	CHECK(deadline == 0);
	CHECK(turn_number() != THREAD_MAIN);
	waiter = &waiters[turn_number()];
	waiter->queue = queue;
	waiter->sequence = observed;
	schedule(0);
	CHECK(queue->sequence != observed);
	waiter->queue = NULL;
	return 0;
}

void
waitq_wake_all(
	struct wait_queue *queue)
{
	queue->sequence++;
}

/* The cache as the reader finds it: the file's pages are there. */
int
vm_object_cache_pin(
	struct inode *file_inode,
	struct vm_object **result)
{
	CHECK(file_inode == &inode);
	*result = &reader_object;
	return 0;
}

void
vm_object_cache_unpin(
	struct vm_object *object)
{
	CHECK(object == &reader_object);
}

/* The registry of objects: the writers find none, so they have no pages to bring up to date. */
bool
vm_object_registry_lock(void)
{
	return false;
}

void
vm_object_registry_unlock(
	bool enabled)
{
	(void)enabled;
}

struct vm_object *
vm_object_find_by_inode_locked(
	struct inode *file_inode)
{
	(void)file_inode;
	return NULL;
}

/* The generations a transaction on the file is numbered with. */
uint64_t
vm_object_next_inode_content_generation_locked(
	struct inode *file_inode)
{
	file_inode->i_vm_content_generation++;
	return file_inode->i_vm_content_generation;
}

uint64_t
vm_object_next_inode_resize_generation_locked(
	struct inode *file_inode)
{
	file_inode->i_vm_resize_generation++;
	return file_inode->i_vm_resize_generation;
}

/* The spin locks: one thread runs at a time, and none gives the turn away under one. */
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
	unsigned long enabled)
{
	(void)lock;
	(void)enabled;
}

/* Nothing claims the file's blocks, and no write has a privilege to clear. */
int
backing_mutation_begin_inode(
	struct inode *file_inode,
	struct backing_mutation_guard *guard)
{
	(void)file_inode;
	(void)guard;
	return 0;
}

int
backing_mutation_begin_inode_claimed(
	struct inode *file_inode,
	const struct backing_claim *claim,
	struct backing_mutation_guard *guard)
{
	(void)file_inode;
	(void)claim;
	(void)guard;
	return 0;
}

void
backing_mutation_end(
	struct backing_mutation_guard *guard)
{
	(void)guard;
}

int
vfs_clear_setid_on_write(
	struct inode *file_inode,
	const struct ucred *cred)
{
	(void)file_inode;
	(void)cred;
	return 0;
}

int
vfs_clear_setid_on_content_change(
	struct inode *file_inode)
{
	(void)file_inode;
	return 0;
}

int
vfs_clear_setid_on_writeback(
	struct inode *file_inode)
{
	(void)file_inode;
	return 0;
}

/* No case here runs short of memory: a wait gives up at once. */
int
vm_reclaim_wait_retry(
	uint64_t *started,
	enum vm_stall_site site,
	unsigned flags)
{
	(void)started;
	(void)site;
	(void)flags;
	return ENOMEM;
}

/* The counters, the clock and the reports. */
void
io_stats_record(
	enum io_stat_event event,
	uint64_t bytes)
{
	(void)event;
	(void)bytes;
}

void
clock_realtime(
	time_t *seconds,
	long *nanoseconds)
{
	*seconds = 0;
	*nanoseconds = 0;
}

void
kern_logf(
	const char *format,
	...)
{
	printf("the kernel reports: %s\n", format);
}

void
hal_fatal(
	const char *file,
	int line,
	const char *message)
{
	printf("FAIL %s:%d: %s\n", file, line, message);
	(void)fflush(NULL);
	abort();
}
