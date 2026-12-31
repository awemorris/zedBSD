/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The batches, the table of names and the reads between the IndexedDB engine
 * and the storage queue (storage/indexed-io.h says the rules).
 *
 * An operation is a node allocated whole before it is added, so that giving
 * it to the queue and taking its completion allocate nothing but what the
 * queue itself does.  It waits in a first-in first-out list, then is in the
 * queue's hands, then lands on the list of completions, which the storage
 * thread fills under the lock and the engine's thread empties.  Each
 * operation given to the queue carries a number that only rises: "given
 * after" is a comparison of numbers.
 *
 * Three tables: names (what is on the disk, as the engine knows it), unsent
 * (the newest operation not yet given to the queue, for each name) and later
 * (the removes waiting for a flush).
 *
 * Locking: the lock covers the list of completions and the count of
 * operations whose done has not returned; everything else belongs to the
 * engine's thread.
 */

#include "storage/indexed-io.h"
#include "storage/indexed-disk.h"
#include "storage/indexed-name.h"
#include "storage/records.h"
#include "base/os-system.h"
#include "base/os-time.h"
#include "base/thread.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* How long after a full queue (or a lack of memory in it) an operation is tried again, in ms. */
#define IO_RETRY_MS		50U

/* How long the queue may lack memory before an operation fails, in ms, and in waits of IO_RETRY_MS for a waiting write. */
#define IO_NOMEM_MS		5000U
#define IO_NOMEM_WAITS		(IO_NOMEM_MS / IO_RETRY_MS)

/* The reads of a name before it may be given up, and how long after each failed one the next comes, in ms. */
#define IO_READ_TRIES		4U
#define IO_READ_AGAIN_FIRST_MS	2000U
#define IO_READ_AGAIN_SECOND_MS	10000U
#define IO_READ_AGAIN_MS	30000U

/* Nanoseconds in one millisecond. */
#define IO_NS_PER_MS		UINT64_C(1000000)

/* How one read of a record from the backend came out. */
enum io_answer {
	IO_GOOD,		/* a whole record of the kind */
	IO_BROKEN,		/* read, but its header or checksum is wrong */
	IO_TOO_LARGE,		/* larger than a record may be */
	IO_NEWER,		/* whole, of a version not known here */
	IO_GONE,		/* the backend says there is none */
	IO_UNREAD,		/* EIO: counted toward giving up */
	IO_LATER		/* a failure whose cause may pass */
};

/* What an operation asks of the backend. */
enum io_kind {
	IO_WRITE,
	IO_REMOVE
};

/*
 * One write or remove from the time it is asked for until its outcome was
 * handled.
 *
 * next and previous link it in the waiting list (or the later list), and next
 * alone in the list of completions; older and newer link the operations of
 * one name that have not been given to the queue.  The spare entries are
 * allocated with it, so that neither the names table nor the unsent table
 * needs memory afterwards.  A direct operation belongs to the call that waits
 * for it, which frees it once settled.
 */
struct io_op {
	struct io_op *next;		/* of the waiting list or the later list */
	struct io_op *previous;
	struct io_op *landed;		/* the next completion; done may run before the queue's call returns */
	struct io_op *older;
	struct io_op *newer;
	struct wb_idb_io *io;
	struct wb_idb_batch *batch;	/* NULL: nobody waits for it in a batch */
	struct wb_idb_entry *name_spare;
	struct wb_idb_entry *unsent_spare;
	enum io_kind kind;
	char name[WB_IDB_NAME_MAX];
	struct wb_buffer bytes;
	size_t length;
	uint64_t sequence;		/* the number it was given to the queue with */
	uint64_t mark;			/* a remove that waits: the last number given when it was asked */
	int error;
	int direct;
	int settled;
};

/* The remove that waits for a flush, of one name (the region of an entry of later). */
struct io_later {
	struct io_op *op;
};

/*
 * What the engine knows of a name on the disk (the region of an entry of
 * names).  A name with failures that is not given up is read again by the
 * pump at next_ms; the failures and the giving up live in memory only, so a
 * new run of the program counts from the start.
 */
struct io_name {
	int sure;			/* 1: there; 0: there or not */
	uint64_t written;		/* the number of the latest write given to the queue */
	unsigned removing;		/* removes given to the queue and not yet handled */
	unsigned failures;		/* failed reads counted, 0 once it is read */
	uint64_t next_ms;
	int given_up;			/* it will not be read: WB_IDB_GIVEN_UP */
};

/* The newest operation of a name not yet given to the queue (the region of an entry of unsent). */
struct io_unsent {
	struct io_op *newest;
};

/*
 * A group of writes and removes with one done.  It lives from
 * wb_idb_batch_open until its done returns, on the list of all batches and,
 * once closed and complete, on the list of those whose done is due.
 */
struct wb_idb_batch {
	struct wb_idb_batch *next;
	struct wb_idb_batch *previous;
	struct wb_idb_batch *ready_next;
	struct wb_idb_io *io;
	void (*done)(void *context, enum wb_idb_result result);
	void *context;
	size_t pending;			/* operations of the batch not yet handled */
	int closed;
	int queued;			/* on the list of due dones */
	enum wb_idb_result result;	/* the first failure */
};

/*
 * One engine's layer over a queue.
 *
 * lock and arrived protect the list of completions (arrived_head,
 * arrived_tail) and outstanding, the operations whose done the storage thread
 * has not left yet; the condition is signalled when either changes.  The rest
 * is the engine thread's: the waiting list and its bytes, the bytes in the
 * queue's hands, the numbers (sequence: the last given; flushed: the largest
 * of a write that succeeded), the back-off of a full queue, the tables, the
 * removes that wait for a flush (in the order they were asked, so that their
 * marks never fall), the count of names being read again and the batches.
 */
struct wb_idb_io {
	struct wb_storage_queue *queue;
	struct wb_idb_io_calls calls;
	struct wb_mutex lock;
	struct wb_cond arrived;
	struct io_op *arrived_head;
	struct io_op *arrived_tail;
	size_t outstanding;
	struct io_op *wait_head;
	struct io_op *wait_tail;
	size_t waiting_bytes;
	size_t flying_bytes;
	uint64_t sequence;
	uint64_t flushed;
	int blocked;
	uint64_t blocked_until;
	int no_memory;
	uint64_t no_memory_since;
	unsigned no_memory_waits;
	struct wb_idb_table names;
	struct wb_idb_table unsent;
	struct wb_idb_table later;
	struct io_op *later_head;
	struct io_op *later_tail;
	size_t suspects;		/* names with failures, not given up, to read again */
	struct wb_idb_batch *batches;
	struct wb_idb_batch *ready_head;
	struct wb_idb_batch *ready_tail;
	int listed;
};

static uint64_t io_real_hash(void *context, const unsigned char *bytes, size_t length);
static int io_real_random(void *context, void *bytes, size_t length);
static uint64_t io_real_now_ms(void *context);
static uint64_t io_real_wall_ms(void *context);
static void io_real_wake(void *context);
static void io_real_note(void *context, int what, const struct wb_buffer *site, const struct wb_units *name);
static void io_fill_calls(struct wb_idb_io_calls *calls, const struct wb_idb_io_calls *given);
static int io_name_valid(const char *name);
static struct wb_idb_entry *io_find(const struct wb_idb_table *table, const char *name);
static void io_drop_entry(struct wb_idb_table *table, struct wb_idb_entry *entry);
static int io_op_new(struct wb_idb_io *io, enum io_kind kind, const char *name, struct io_op **op);
static void io_op_free(struct io_op *op);
static void io_enqueue(struct wb_idb_io *io, struct io_op *op);
static void io_dequeue(struct wb_idb_io *io, struct io_op *op);
static void io_send(struct wb_idb_io *io);
static int io_submit(struct wb_idb_io *io, struct io_op *op);
static void io_note_sent(struct wb_idb_io *io, struct io_op *op);
static int io_out_of_memory(struct wb_idb_io *io);
static void io_arrived(void *context, int error);
static void io_take_arrived(struct wb_idb_io *io);
static void io_note_done(struct wb_idb_io *io, const struct io_op *op, int error);
static void io_finish(struct io_op *op, int error);
static enum wb_idb_result io_result(int error);
static void io_batch_fail(struct wb_idb_batch *batch, enum wb_idb_result result);
static void io_batch_drop_unsent(struct wb_idb_batch *batch);
static void io_batch_check(struct wb_idb_batch *batch);
static void io_batch_unlink(struct wb_idb_batch *batch);
static void io_call_ready(struct wb_idb_io *io);
static int io_batch_add(struct wb_idb_batch *batch, enum io_kind kind, const char *name, struct wb_buffer *bytes);
static enum wb_idb_result io_direct(struct wb_idb_io *io, enum io_kind kind, const char *name, const void *bytes, size_t length);
static void io_wait(struct wb_idb_io *io, const struct io_op *op);
static void io_later_append(struct wb_idb_io *io, struct io_op *op);
static void io_later_unlink(struct wb_idb_io *io, struct io_op *op);
static void io_later_withdraw(struct wb_idb_io *io, const char *name);
static void io_later_send(struct wb_idb_io *io);
static uint32_t io_kind_of_name(const char *name);
static void io_name_forget(struct wb_idb_io *io, struct io_name *state);
static void io_name_drop(struct wb_idb_io *io, struct wb_idb_entry *entry);
static enum wb_idb_read io_read_unsent(const struct io_op *op, uint32_t kind, struct wb_buffer *out);
static enum io_answer io_read_once(struct wb_idb_io *io, const char *name, uint32_t kind, struct wb_buffer *out);
static void io_read_failed(struct wb_idb_io *io, struct wb_idb_entry *entry);
static uint32_t io_read_gap(unsigned failures);
static int io_probe(struct wb_idb_io *io, const struct wb_idb_entry *self);
static int io_probe_under(struct wb_idb_io *io, const struct wb_idb_entry *self, const char *prefix);
static void io_read_again(struct wb_idb_io *io);
static uint32_t io_until(uint64_t now, uint64_t when);

/*
 * Makes the layer over a queue.
 */
int
wb_idb_io_open(
	struct wb_storage_queue *queue,
	const struct wb_idb_io_calls *calls,
	struct wb_idb_io **io)
{
	struct wb_idb_io *made;
	uint64_t seed;
	int error;

	/* Refuses a missing argument. */
	if (io == NULL)
		return WB_IDB_FAILED;
	*io = NULL;
	if (queue == NULL)
		return WB_IDB_FAILED;

	/* Allocates the layer with nothing waiting and nothing listed. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return WB_IDB_NO_MEMORY;
	made->queue = queue;
	io_fill_calls(&made->calls, calls);

	/* Makes the lock of the completions. */
	error = wb_mutex_init(&made->lock);
	if (error != 0) {
		free(made);
		return WB_IDB_NO_MEMORY;
	}

	/* Makes the condition a waiting write sleeps on. */
	error = wb_cond_init(&made->arrived);
	if (error != 0) {
		wb_mutex_destroy(&made->lock);
		free(made);
		return WB_IDB_NO_MEMORY;
	}

	/* The levels of the tables come from a random number; any number does when there is none. */
	seed = 0;
	error = made->calls.random(made->calls.context, &seed, sizeof(seed));
	if (error != 0)
		seed = 1;
	wb_idb_table_init(&made->names, seed);
	wb_idb_table_init(&made->unsent, seed ^ UINT64_C(0x5555555555555555));
	wb_idb_table_init(&made->later, seed ^ UINT64_C(0xaaaaaaaaaaaaaaaa));

	/* Succeeded: the caller owns the layer. */
	*io = made;
	return WB_IDB_OK;
}

/*
 * Destroys the layer after what the queue holds was carried out.
 */
void
wb_idb_io_close(
	struct wb_idb_io *io)
{
	struct io_op *op;
	struct io_op *next;
	struct wb_idb_batch *batch;
	struct wb_idb_batch *batch_next;

	/* Closing nothing does nothing. */
	if (io == NULL)
		return;

	/* Waits until the storage thread has left every done of ours. */
	wb_mutex_lock(&io->lock);

	while (io->outstanding != 0)
		wb_cond_wait(&io->arrived, &io->lock);

	wb_mutex_unlock(&io->lock);

	/* Frees the operations that landed and were not handled. */
	for (op = io->arrived_head; op != NULL; op = next) {
		next = op->landed;
		io_op_free(op);
	}

	/* Frees the operations that were never given to the queue. */
	for (op = io->wait_head; op != NULL; op = next) {
		next = op->next;
		io_op_free(op);
	}

	/* Frees the removes that still waited for a flush. */
	for (op = io->later_head; op != NULL; op = next) {
		next = op->next;
		io_op_free(op);
	}

	/* Frees every batch; no done runs. */
	for (batch = io->batches; batch != NULL; batch = batch_next) {
		batch_next = batch->next;
		free(batch);
	}

	/* Frees the tables and the layer. */
	wb_idb_table_release(&io->names);
	wb_idb_table_release(&io->unsent);
	wb_idb_table_release(&io->later);
	wb_cond_destroy(&io->arrived);
	wb_mutex_destroy(&io->lock);
	free(io);
}

/*
 * Lists the names of the records when that was not done yet.
 */
int
wb_idb_io_ready(
	struct wb_idb_io *io)
{
	struct wb_buffer keys;
	struct wb_idb_entry *entry;
	struct io_name *state;
	const char *key;
	size_t count;
	size_t at;
	size_t i;
	size_t length;
	int error;

	/* Nothing to do when the table is there. */
	if (io->listed != 0)
		return WB_IDB_OK;

	/* Asks for every key of the space; the queue runs this after what was given before. */
	wb_buffer_init(&keys);
	count = 0;
	error = wb_storage_queue_list(io->queue, BROWSER_STORAGE_INDEXED, &keys, &count);
	if (error == ENOMEM) {
		wb_buffer_release(&keys);
		return WB_IDB_NO_MEMORY;
	}

	/* A list that failed leaves the layer unusable until a later list succeeds. */
	if (error != 0) {
		wb_buffer_release(&keys);
		return WB_IDB_STOPPED;
	}

	/* Puts each key into the table as surely there. */
	at = 0;
	for (i = 0; i < count; i++) {
		key = (const char *)keys.data + at;
		length = strlen(key);
		at += length + 1U;

		/* Makes the entry; a lack of memory leaves no part of the table. */
		error = wb_idb_entry_new(&io->names, (const unsigned char *)key, length, sizeof(*state), &entry);
		if (error != 0) {
			wb_idb_table_release(&io->names);
			wb_buffer_release(&keys);
			return WB_IDB_NO_MEMORY;
		}

		/* A key listed is there; a backend that names one twice adds it once. */
		state = entry->extra;
		state->sure = 1;
		error = wb_idb_table_insert(&io->names, entry);
		if (error != 0)
			wb_idb_entry_free(entry);
	}

	/* Succeeded: the table holds what the disk holds. */
	wb_buffer_release(&keys);
	io->listed = 1;
	return WB_IDB_OK;
}

/*
 * Handles the completions, sends what waits and calls the due dones.
 */
void
wb_idb_io_pump(
	struct wb_idb_io *io)
{
	/* What the storage thread finished. */
	io_take_arrived(io);

	/* The names that failed to be read and are due again. */
	io_read_again(io);

	/* The removes whose flush has happened. */
	io_later_send(io);

	/* What waits for room in the queue. */
	io_send(io);

	/* The batches that are complete. */
	io_call_ready(io);
}

/*
 * Tells how long until the pump has something to do by the clock.
 */
uint32_t
wb_idb_io_wait_ms(
	struct wb_idb_io *io)
{
	struct wb_idb_entry *entry;
	struct io_name *state;
	uint64_t now;
	uint32_t wait;
	uint32_t left;
	int landed;

	/* A completion that landed is work now. */
	wb_mutex_lock(&io->lock);

	landed = 0;
	if (io->arrived_head != NULL)
		landed = 1;

	wb_mutex_unlock(&io->lock);

	if (landed != 0)
		return 0;

	/* So is a done that is due, and a remove whose flush happened. */
	if (io->ready_head != NULL)
		return 0;
	if (io->later_head != NULL && io->later_head->mark < io->flushed)
		return 0;

	/* What waits can be sent at once, after the back-off, or at a completion that wakes the engine by itself. */
	wait = UINT32_MAX;
	now = io->calls.now_ms(io->calls.context);
	if (io->wait_head != NULL) {
		if (io->blocked != 0)
			wait = io_until(now, io->blocked_until);
		else if (io->flying_bytes == 0 || io->wait_head->length <= WB_IDB_IO_WINDOW - io->flying_bytes)
			return 0;
	}

	/* The soonest name to be read again. */
	if (io->suspects == 0)
		return wait;
	for (entry = wb_idb_table_first(&io->names); entry != NULL; entry = wb_idb_table_next(entry)) {
		state = entry->extra;
		if (state->failures == 0 || state->given_up != 0)
			continue;
		left = io_until(now, state->next_ms);
		if (left < wait)
			wait = left;
	}

	/* Tells the soonest of them. */
	return wait;
}

/*
 * Tells how many bytes are not yet given to the queue.
 */
size_t
wb_idb_io_waiting(
	const struct wb_idb_io *io)
{
	/* The bytes of the waiting list. */
	return io->waiting_bytes;
}

/*
 * Opens a batch.
 */
int
wb_idb_batch_open(
	struct wb_idb_io *io,
	void (*done)(void *context, enum wb_idb_result result),
	void *context,
	struct wb_idb_batch **batch)
{
	struct wb_idb_batch *made;
	int ready;

	/* Refuses a missing place or done. */
	if (batch == NULL)
		return WB_IDB_FAILED;
	*batch = NULL;
	if (done == NULL)
		return WB_IDB_FAILED;

	/* Nothing is written while the names are not known. */
	ready = wb_idb_io_ready(io);
	if (ready != WB_IDB_OK)
		return ready;

	/* Allocates the batch. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return WB_IDB_NO_MEMORY;
	made->io = io;
	made->done = done;
	made->context = context;
	made->result = WB_IDB_OK;

	/* Puts it on the list of the live batches, so that close frees it. */
	made->next = io->batches;
	if (io->batches != NULL)
		io->batches->previous = made;
	io->batches = made;

	/* Succeeded: the caller fills and closes it. */
	*batch = made;
	return WB_IDB_OK;
}

/*
 * Adds a write to a batch.
 */
int
wb_idb_batch_write(
	struct wb_idb_batch *batch,
	const char *name,
	struct wb_buffer *bytes)
{
	int result;

	/* Refuses a missing buffer. */
	if (bytes == NULL)
		return WB_IDB_FAILED;

	/* Adds it, taking the bytes. */
	result = io_batch_add(batch, IO_WRITE, name, bytes);
	return result;
}

/*
 * Adds a remove to a batch.
 */
int
wb_idb_batch_remove(
	struct wb_idb_batch *batch,
	const char *name)
{
	int result;

	/* Adds it. */
	result = io_batch_add(batch, IO_REMOVE, name, NULL);
	return result;
}

/*
 * Tells the first failure of a batch.
 */
enum wb_idb_result
wb_idb_batch_result(
	const struct wb_idb_batch *batch)
{
	/* The failure, or WB_IDB_OK so far. */
	return batch->result;
}

/*
 * Drops what of a batch was not yet sent.
 */
void
wb_idb_batch_cancel(
	struct wb_idb_batch *batch)
{
	/* The done says it failed unless it failed already. */
	if (batch->result == WB_IDB_OK)
		batch->result = WB_IDB_FAILED;

	/* What was not sent is never sent. */
	io_batch_drop_unsent(batch);
	io_batch_check(batch);
}

/*
 * Ends the filling of a batch.
 */
void
wb_idb_batch_close(
	struct wb_idb_batch *batch)
{
	/* The done is due once everything added was handled. */
	batch->closed = 1;
	io_batch_check(batch);
}

/*
 * Writes a record after what was added before, and waits.
 */
enum wb_idb_result
wb_idb_io_write_now(
	struct wb_idb_io *io,
	const char *name,
	const void *bytes,
	size_t length)
{
	enum wb_idb_result result;

	/* Refuses a length without bytes. */
	if (bytes == NULL && length > 0)
		return WB_IDB_FAILED;

	/* Writes and waits. */
	result = io_direct(io, IO_WRITE, name, bytes, length);
	return result;
}

/*
 * Removes a record after what was added before, and waits.
 */
enum wb_idb_result
wb_idb_io_remove_now(
	struct wb_idb_io *io,
	const char *name)
{
	enum wb_idb_result result;

	/* Removes and waits. */
	result = io_direct(io, IO_REMOVE, name, NULL, 0);
	return result;
}

/*
 * Removes a record when it can.
 */
void
wb_idb_io_remove(
	struct wb_idb_io *io,
	const char *name)
{
	struct io_op *op;
	int ready;
	int valid;
	int error;

	/* Without the names nothing is changed; the record stays an orphan. */
	ready = wb_idb_io_ready(io);
	if (ready != WB_IDB_OK)
		return;
	valid = io_name_valid(name);
	if (valid == 0)
		return;

	/* Without memory the record stays an orphan too. */
	error = io_op_new(io, IO_REMOVE, name, &op);
	if (error != 0)
		return;

	/* Sends it behind what waits. */
	io_enqueue(io, op);
	io_send(io);
}

/*
 * Removes a record once a later write has flushed the directory.
 */
void
wb_idb_io_remove_later(
	struct wb_idb_io *io,
	const char *name)
{
	struct wb_idb_entry *entry;
	struct io_later *later;
	struct io_op *op;
	size_t length;
	int ready;
	int valid;
	int error;

	/* Without the names nothing is remembered; the record stays an orphan. */
	ready = wb_idb_io_ready(io);
	if (ready != WB_IDB_OK)
		return;
	valid = io_name_valid(name);
	if (valid == 0)
		return;

	/* A wish already there is asked again: it waits for a write after this call. */
	entry = io_find(&io->later, name);
	if (entry != NULL) {
		later = entry->extra;
		op = later->op;
		io_later_unlink(io, op);
		op->mark = io->sequence;
		io_later_append(io, op);
		return;
	}

	/* The operation and its place in the table are made now, so that sending it later cannot fail. */
	error = io_op_new(io, IO_REMOVE, name, &op);
	if (error != 0)
		return;
	length = strlen(name);
	error = wb_idb_entry_new(&io->later, (const unsigned char *)name, length, sizeof(*later), &entry);
	if (error != 0) {
		io_op_free(op);
		return;
	}

	/* Remembers it with the last number given so far. */
	later = entry->extra;
	later->op = op;
	error = wb_idb_table_insert(&io->later, entry);
	(void)error;
	op->mark = io->sequence;
	io_later_append(io, op);
}

/*
 * Reads a record and checks its header.
 */
enum wb_idb_read
wb_idb_io_read(
	struct wb_idb_io *io,
	const char *name,
	uint32_t kind,
	struct wb_buffer *out)
{
	struct wb_idb_entry *entry;
	struct io_unsent *unsent;
	struct io_name *state;
	enum io_answer answer;
	enum wb_idb_read read;
	int ready;

	/* What waits to be given to the queue is what the record will hold. */
	entry = io_find(&io->unsent, name);
	if (entry != NULL) {
		unsent = entry->extra;
		read = io_read_unsent(unsent->newest, kind, out);
		return read;
	}

	/* Without the names nothing is known. */
	ready = wb_idb_io_ready(io);
	if (ready != WB_IDB_OK)
		return WB_IDB_UNKNOWN;

	/* A name not in the table is not on the disk. */
	entry = io_find(&io->names, name);
	if (entry == NULL)
		return WB_IDB_ABSENT;

	/* A name given up, or one that failed and waits to be read again, is not read now. */
	state = entry->extra;
	if (state->given_up != 0)
		return WB_IDB_GIVEN_UP;
	if (state->failures != 0)
		return WB_IDB_UNKNOWN;

	/* Damage is only damage when a second read says it again. */
	answer = io_read_once(io, name, kind, out);
	if (answer == IO_BROKEN)
		answer = io_read_once(io, name, kind, out);

	/* What the read says. */
	switch (answer) {
	case IO_GOOD:
		return WB_IDB_FOUND;
	case IO_BROKEN:
	case IO_TOO_LARGE:
		return WB_IDB_DAMAGED;
	case IO_GONE:
		/* A remove on its way took it; a name maybe there is not; a name surely there failed to be read. */
		if (state->removing != 0)
			return WB_IDB_ABSENT;
		if (state->sure == 0) {
			io_name_drop(io, entry);
			return WB_IDB_ABSENT;
		}
		io_read_failed(io, entry);
		return WB_IDB_UNKNOWN;
	case IO_UNREAD:
		io_read_failed(io, entry);
		return WB_IDB_UNKNOWN;
	case IO_NEWER:
	case IO_LATER:
		break;
	}

	/* A newer version, or a failure that may pass. */
	return WB_IDB_UNKNOWN;
}

/*
 * Reads a record back after its write failed.
 */
int
wb_idb_io_placed(
	struct wb_idb_io *io,
	const char *name,
	int had,
	uint64_t checksum)
{
	struct wb_buffer bytes;
	struct wb_idb_entry *entry;
	const unsigned char *body;
	size_t body_length;
	uint64_t found_checksum;
	uint32_t kind;
	int ready;
	int valid;
	int found;
	int error;

	/* What cannot be asked counts as placed. */
	ready = wb_idb_io_ready(io);
	if (ready != WB_IDB_OK)
		return 1;
	valid = io_name_valid(name);
	if (valid == 0)
		return 1;

	/* Reads it once. */
	wb_buffer_init(&bytes);
	found = 0;
	error = wb_storage_queue_read(io->queue, BROWSER_STORAGE_INDEXED, name, &bytes, &found);
	if (error != 0) {
		wb_buffer_release(&bytes);
		return 1;
	}

	/* A new record that is not there was never placed; its name goes. */
	if (had == 0) {
		wb_buffer_release(&bytes);
		if (found != 0)
			return 1;
		entry = io_find(&io->names, name);
		if (entry != NULL)
			io_name_drop(io, entry);
		return 0;
	}

	/* The record that was there is gone or cannot be told from another: placed. */
	if (found == 0) {
		wb_buffer_release(&bytes);
		return 1;
	}

	/* The same whole record as before means the write was not placed. */
	kind = io_kind_of_name(name);
	error = wb_idb_record_check(bytes.data, bytes.length, kind, &body, &body_length);
	if (error != 0) {
		wb_buffer_release(&bytes);
		return 1;
	}
	error = wb_idb_record_checksum(bytes.data, bytes.length, &found_checksum);
	wb_buffer_release(&bytes);
	if (error != 0)
		return 1;
	if (found_checksum != checksum)
		return 1;

	/* It is the record that was there before. */
	return 0;
}

/*
 * Reads the monotonic clock of the layer's source.
 */
uint64_t
wb_idb_io_now_ms(
	const struct wb_idb_io *io)
{
	/* The source's clock, the tests' or the real one. */
	return io->calls.now_ms(io->calls.context);
}

/*
 * The wall clock of the layer's source.
 */
uint64_t
wb_idb_io_wall_ms(
	const struct wb_idb_io *io)
{
	/* The source's clock, the tests' or the real one. */
	return io->calls.wall_ms(io->calls.context);
}

/*
 * The hash of the layer's source.
 */
uint64_t
wb_idb_io_hash(
	const struct wb_idb_io *io,
	const void *bytes,
	size_t length)
{
	uint64_t hash;

	/* Asks the source the layer was given. */
	hash = io->calls.hash(io->calls.context, bytes, length);

	/* Succeeded: the hash of the whole run. */
	return hash;
}

/*
 * Gives the layer's source a line for the console.
 */
void
wb_idb_io_note(
	const struct wb_idb_io *io,
	int what,
	const struct wb_buffer *site,
	const struct wb_units *name)
{
	/* The source prints it, or nothing does. */
	io->calls.note(io->calls.context, what, site, name);
}

/*
 * Fills bytes with random numbers of the layer's source.
 */
int
wb_idb_io_random(
	struct wb_idb_io *io,
	void *bytes,
	size_t length)
{
	int error;

	/* Asks the source the layer was given. */
	error = io->calls.random(io->calls.context, bytes, length);

	/* Succeeded or failed, as the source said. */
	return error;
}

/*
 * Asks the backend for its free space.
 */
int
wb_idb_io_space(
	struct wb_idb_io *io,
	uint64_t *free_bytes)
{
	int error;

	/* The queue asks after what was given before. */
	error = wb_storage_queue_space(io->queue, free_bytes);
	if (error != 0)
		return error;

	/* Succeeded: the backend said. */
	return 0;
}

/*
 * Gives the first name starting with prefix.
 */
struct wb_idb_entry *
wb_idb_io_names(
	struct wb_idb_io *io,
	const char *prefix)
{
	struct wb_idb_entry *entry;
	size_t length;
	int ready;
	int compared;

	/* Without the list there are no names to give. */
	ready = wb_idb_io_ready(io);
	if (ready != WB_IDB_OK)
		return NULL;

	/* The first name at or after the prefix. */
	length = strlen(prefix);
	entry = wb_idb_table_from(&io->names, (const unsigned char *)prefix, length, 0);
	if (entry == NULL)
		return NULL;
	if (entry->key_length < length)
		return NULL;
	compared = memcmp(entry->key, prefix, length);
	if (compared != 0)
		return NULL;

	/* Succeeded: a name that starts so. */
	return entry;
}

/* The real hash: the FNV-1a of the bytes. */
static uint64_t
io_real_hash(
	void *context,
	const unsigned char *bytes,
	size_t length)
{
	uint64_t hash;

	UNUSED_PARAMETER(context);

	/* Hashes the whole run. */
	hash = wb_storage_hash(bytes, length);
	return hash;
}

/* The real random numbers of the system. */
static int
io_real_random(
	void *context,
	void *bytes,
	size_t length)
{
	int error;

	UNUSED_PARAMETER(context);

	/* Asks the system. */
	error = wb_os_random(bytes, length);
	return error;
}

/* The real monotonic clock in milliseconds. */
static uint64_t
io_real_now_ms(
	void *context)
{
	uint64_t now;

	UNUSED_PARAMETER(context);

	/* Takes the engine's clock. */
	now = wb_os_monotonic_ns();
	return now / IO_NS_PER_MS;
}

/* The real time since 1970 in milliseconds. */
static uint64_t
io_real_wall_ms(
	void *context)
{
	int64_t now;

	UNUSED_PARAMETER(context);

	/* A clock set before 1970 reads as the start of it. */
	now = wb_os_wall_ns();
	if (now < 0)
		return 0;

	/* Gives it in milliseconds. */
	return (uint64_t)now / IO_NS_PER_MS;
}

/* A wake nobody asked for. */
static void
io_real_wake(
	void *context)
{
	UNUSED_PARAMETER(context);
}

/* A note that goes nowhere: the engine gives its own to print one. */
static void
io_real_note(
	void *context,
	int what,
	const struct wb_buffer *site,
	const struct wb_units *name)
{
	UNUSED_PARAMETER(context);
	UNUSED_PARAMETER(what);
	UNUSED_PARAMETER(site);
	UNUSED_PARAMETER(name);
}

/* Takes the given calls and puts the real ones for the missing members. */
static void
io_fill_calls(
	struct wb_idb_io_calls *calls,
	const struct wb_idb_io_calls *given)
{
	/* Starts from the given members. */
	memset(calls, 0, sizeof(*calls));
	if (given != NULL)
		*calls = *given;

	/* Puts the real hash, random numbers, clocks, wake and note where one is missing. */
	if (calls->hash == NULL)
		calls->hash = io_real_hash;
	if (calls->random == NULL)
		calls->random = io_real_random;
	if (calls->now_ms == NULL)
		calls->now_ms = io_real_now_ms;
	if (calls->wall_ms == NULL)
		calls->wall_ms = io_real_wall_ms;
	if (calls->wake == NULL)
		calls->wake = io_real_wake;
	if (calls->note == NULL)
		calls->note = io_real_note;
}

/* Tells whether a text can be the name of a record. */
static int
io_name_valid(
	const char *name)
{
	size_t length;
	int valid;

	/* Refuses a missing name or one too long for an operation to hold. */
	if (name == NULL)
		return 0;
	length = strlen(name);
	if (length >= WB_IDB_NAME_MAX)
		return 0;

	/* Only keys a backend may get. */
	valid = wb_storage_key_valid(name);
	if (valid == 0)
		return 0;

	/* It can name a record. */
	return 1;
}

/* Gives the entry of a name in a table, NULL when there is none. */
static struct wb_idb_entry *
io_find(
	const struct wb_idb_table *table,
	const char *name)
{
	struct wb_idb_entry *entry;
	size_t length;

	/* The key is the name without its end. */
	length = strlen(name);
	entry = wb_idb_table_find(table, (const unsigned char *)name, length);
	return entry;
}

/* Takes an entry out of a table and frees it. */
static void
io_drop_entry(
	struct wb_idb_table *table,
	struct wb_idb_entry *entry)
{
	/* Unlinks it first; the table does not free. */
	wb_idb_table_remove(table, entry);
	wb_idb_entry_free(entry);
}

/* Allocates an operation with the spare entries it will need. */
static int
io_op_new(
	struct wb_idb_io *io,
	enum io_kind kind,
	const char *name,
	struct io_op **op)
{
	struct io_op *made;
	size_t length;
	int error;

	/* Allocates the node. */
	*op = NULL;
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->io = io;
	made->kind = kind;
	wb_buffer_init(&made->bytes);
	length = strlen(name);
	memcpy(made->name, name, length + 1U);

	/* The entry of the names table, when the name turns out to be new. */
	error = wb_idb_entry_new(&io->names, (const unsigned char *)name, length, sizeof(struct io_name), &made->name_spare);
	if (error != 0) {
		io_op_free(made);
		return ENOMEM;
	}

	/* The entry of the unsent table. */
	error = wb_idb_entry_new(&io->unsent, (const unsigned char *)name, length, sizeof(struct io_unsent), &made->unsent_spare);
	if (error != 0) {
		io_op_free(made);
		return ENOMEM;
	}

	/* Succeeded: the caller owns the operation. */
	*op = made;
	return 0;
}

/* Frees an operation and what it still holds. */
static void
io_op_free(
	struct io_op *op)
{
	/* The spare entries it did not use. */
	if (op->name_spare != NULL)
		wb_idb_entry_free(op->name_spare);
	if (op->unsent_spare != NULL)
		wb_idb_entry_free(op->unsent_spare);

	/* Its bytes and itself. */
	wb_buffer_release(&op->bytes);
	free(op);
}

/* Appends an operation to the waiting list and notes it as the newest unsent one of its name. */
static void
io_enqueue(
	struct wb_idb_io *io,
	struct io_op *op)
{
	struct wb_idb_entry *entry;
	struct io_unsent *unsent;
	int error;

	/* Links it at the end of the waiting list. */
	op->next = NULL;
	op->previous = io->wait_tail;
	if (io->wait_tail != NULL)
		io->wait_tail->next = op;
	else
		io->wait_head = op;
	io->wait_tail = op;
	io->waiting_bytes += op->length;

	/* Finds the chain of its name, or starts one with the spare entry, which cannot fail. */
	entry = io_find(&io->unsent, op->name);
	if (entry == NULL) {
		entry = op->unsent_spare;
		op->unsent_spare = NULL;
		error = wb_idb_table_insert(&io->unsent, entry);
		(void)error;
	}

	/* Becomes the newest of the chain. */
	unsent = entry->extra;
	op->older = unsent->newest;
	op->newer = NULL;
	if (unsent->newest != NULL)
		unsent->newest->newer = op;
	unsent->newest = op;
}

/* Takes an operation out of the waiting list and out of the chain of its name. */
static void
io_dequeue(
	struct wb_idb_io *io,
	struct io_op *op)
{
	struct wb_idb_entry *entry;
	struct io_unsent *unsent;

	/* Unlinks it from the waiting list. */
	if (op->previous != NULL)
		op->previous->next = op->next;
	else
		io->wait_head = op->next;
	if (op->next != NULL)
		op->next->previous = op->previous;
	else
		io->wait_tail = op->previous;
	op->next = NULL;
	op->previous = NULL;
	io->waiting_bytes -= op->length;

	/* Takes it out of the chain of its name, and the entry with the last one. */
	entry = io_find(&io->unsent, op->name);
	unsent = entry->extra;
	if (op->older != NULL)
		op->older->newer = op->newer;
	if (op->newer != NULL)
		op->newer->older = op->older;
	else
		unsent->newest = op->older;
	op->older = NULL;
	op->newer = NULL;
	if (unsent->newest == NULL)
		io_drop_entry(&io->unsent, entry);
}

/* Gives the waiting operations to the queue, in order, as far as the window and the queue allow. */
static void
io_send(
	struct wb_idb_io *io)
{
	struct io_op *op;
	uint64_t now;
	size_t room;
	int error;
	int stop;

	/* Takes the head of the waiting list until something stops it. */
	for (op = io->wait_head; op != NULL; op = io->wait_head) {
		/* A queue that was full is left alone for a while. */
		if (io->blocked != 0) {
			now = io->calls.now_ms(io->calls.context);
			if (now < io->blocked_until)
				break;
			io->blocked = 0;
		}

		/* The bytes in the queue's hands stay within the window; a single record may pass it. */
		if (io->flying_bytes != 0) {
			room = WB_IDB_IO_WINDOW - io->flying_bytes;
			if (io->flying_bytes >= WB_IDB_IO_WINDOW || op->length > room)
				break;
		}

		/* Gives it to the queue. */
		error = io_submit(io, op);
		if (error == 0)
			continue;

		/* A queue without memory is tried again for a while, then the operation fails. */
		if (error == ENOMEM) {
			stop = io_out_of_memory(io);
			if (stop != 0)
				break;
		} else if (error == EAGAIN) {
			now = io->calls.now_ms(io->calls.context);
			io->blocked = 1;
			io->blocked_until = now + IO_RETRY_MS;
			break;
		}

		/* Every other refusal ends the operation. */
		io_dequeue(io, op);
		io_finish(op, error);
	}
}

/*
 * Keeps trying after the queue lacked memory.  Returns 1 to leave the
 * operation waiting, 0 when the time for it has passed.
 */
static int
io_out_of_memory(
	struct wb_idb_io *io)
{
	uint64_t now;

	/* Notes when the lack began. */
	now = io->calls.now_ms(io->calls.context);
	if (io->no_memory == 0) {
		io->no_memory = 1;
		io->no_memory_since = now;
		io->no_memory_waits = 0;
	}

	/* Five seconds of it (by the clock, or of waiting) are enough. */
	if (now - io->no_memory_since >= IO_NOMEM_MS || io->no_memory_waits >= IO_NOMEM_WAITS) {
		io->no_memory = 0;
		return 0;
	}

	/* Tries again after a while. */
	io->blocked = 1;
	io->blocked_until = now + IO_RETRY_MS;
	return 1;
}

/*
 * Gives one operation to the queue and, when the queue takes it, takes it out
 * of the waiting list.  Returns 0 or the queue's refusal.
 */
static int
io_submit(
	struct wb_idb_io *io,
	struct io_op *op)
{
	int error;

	/* Counts it before the call: a queue without a backend calls done before it returns. */
	wb_mutex_lock(&io->lock);

	io->outstanding++;

	wb_mutex_unlock(&io->lock);

	/* Its number says what was given after it. */
	io->sequence++;
	op->sequence = io->sequence;

	/* Hands it over; the queue copies the bytes. */
	if (op->kind == IO_WRITE)
		error = wb_storage_queue_write_then(io->queue, BROWSER_STORAGE_INDEXED, op->name, op->bytes.data, op->length, io_arrived, op);
	else
		error = wb_storage_queue_remove_then(io->queue, BROWSER_STORAGE_INDEXED, op->name, io_arrived, op);

	/* A refusal calls no done. */
	if (error != 0) {
		wb_mutex_lock(&io->lock);

		io->outstanding--;

		wb_mutex_unlock(&io->lock);

		return error;
	}

	/* It is the queue's now: its bytes are no longer needed, the names are. */
	io->no_memory = 0;
	io_dequeue(io, op);
	io->flying_bytes += op->length;
	wb_buffer_release(&op->bytes);
	io_note_sent(io, op);

	/* Succeeded: done will tell the outcome. */
	return 0;
}

/* Notes in the names table that an operation was given to the queue. */
static void
io_note_sent(
	struct wb_idb_io *io,
	struct io_op *op)
{
	struct wb_idb_entry *entry;
	struct io_name *state;
	int error;

	/* A write of a new name adds it, not yet surely there; the spare entry cannot fail. */
	entry = io_find(&io->names, op->name);
	if (entry == NULL && op->kind == IO_WRITE) {
		entry = op->name_spare;
		op->name_spare = NULL;
		error = wb_idb_table_insert(&io->names, entry);
		(void)error;
	}

	/* A remove of a name that is not known changes nothing. */
	if (entry == NULL)
		return;

	/* Records what was given. */
	state = entry->extra;
	if (op->kind == IO_WRITE)
		state->written = op->sequence;
	else
		state->removing++;
}

/*
 * The done of an operation, on the storage thread: puts it on the list of
 * completions and wakes the engine.
 */
static void
io_arrived(
	void *context,
	int error)
{
	struct io_op *op;
	struct wb_idb_io *io;
	void (*wake)(void *wake_context);
	void *wake_context;

	/* Takes what outlives the operation before the engine can see it. */
	op = context;
	io = op->io;
	wake = io->calls.wake;
	wake_context = io->calls.context;

	/* Appends it for the engine's thread; this thread allocates nothing. */
	wb_mutex_lock(&io->lock);

	op->error = error;
	op->landed = NULL;
	if (io->arrived_tail != NULL)
		io->arrived_tail->landed = op;
	else
		io->arrived_head = op;
	io->arrived_tail = op;
	wb_cond_signal(&io->arrived);

	wb_mutex_unlock(&io->lock);

	/* Wakes the engine, holding no lock. */
	wake(wake_context);

	/* Only now may close free the layer. */
	wb_mutex_lock(&io->lock);

	io->outstanding--;
	wb_cond_signal(&io->arrived);

	wb_mutex_unlock(&io->lock);
}

/* Handles every completion that landed. */
static void
io_take_arrived(
	struct wb_idb_io *io)
{
	struct io_op *op;
	struct io_op *next;

	/* Takes the whole list. */
	wb_mutex_lock(&io->lock);

	op = io->arrived_head;
	io->arrived_head = NULL;
	io->arrived_tail = NULL;

	wb_mutex_unlock(&io->lock);

	/* Handles each in the order the storage thread did them. */
	for (; op != NULL; op = next) {
		next = op->landed;

		/* Its bytes left the queue, which may have room now. */
		io->flying_bytes -= op->length;
		io->blocked = 0;

		/* The names table and then whoever waits. */
		io_note_done(io, op, op->error);
		io_finish(op, op->error);
	}
}

/* Keeps the names table with the outcome of an operation. */
static void
io_note_done(
	struct wb_idb_io *io,
	const struct io_op *op,
	int error)
{
	struct wb_idb_entry *entry;
	struct io_name *state;

	/* A name that is not in the table needs nothing. */
	entry = io_find(&io->names, op->name);
	if (entry == NULL) {
		if (op->kind == IO_WRITE && error == 0 && op->sequence > io->flushed)
			io->flushed = op->sequence;
		return;
	}

	state = entry->extra;
	if (op->kind == IO_WRITE) {
		/* A write that succeeded is there, and flushed what came before it. */
		if (error != 0)
			return;
		state->sure = 1;
		io_name_forget(io, state);
		if (op->sequence > io->flushed)
			io->flushed = op->sequence;
		return;
	}

	/* One remove fewer is on the way. */
	if (state->removing > 0)
		state->removing--;

	/* A failed remove may or may not have taken it. */
	if (error != 0) {
		state->sure = 0;
		return;
	}

	/* A write given after the remove puts it back; until then it is not surely there. */
	if (state->written > op->sequence) {
		state->sure = 0;
		return;
	}

	/* Removed. */
	io_name_drop(io, entry);
}

/* Tells the batch of an operation how it went, and frees it. */
static void
io_finish(
	struct io_op *op,
	int error)
{
	struct wb_idb_batch *batch;

	/* A direct one is left to the call that waits for it. */
	if (op->direct != 0) {
		op->error = error;
		op->settled = 1;
		return;
	}

	/* An operation of no batch is only freed. */
	batch = op->batch;
	io_op_free(op);
	if (batch == NULL)
		return;

	/* Counts it, keeps the first failure and drops what was not sent. */
	batch->pending--;
	if (error != 0)
		io_batch_fail(batch, io_result(error));

	/* The done may be due. */
	io_batch_check(batch);
}

/* Gives what a failed operation answers. */
static enum wb_idb_result
io_result(
	int error)
{
	/* No error. */
	if (error == 0)
		return WB_IDB_OK;

	/* A disk or a quota without room. */
	if (error == ENOSPC)
		return WB_IDB_FULL;
#ifdef EDQUOT
	if (error == EDQUOT)
		return WB_IDB_FULL;
#endif

	/* Everything else. */
	return WB_IDB_FAILED;
}

/* Keeps the first failure of a batch and drops what was not sent. */
static void
io_batch_fail(
	struct wb_idb_batch *batch,
	enum wb_idb_result result)
{
	/* Only the first failure counts. */
	if (batch->result != WB_IDB_OK)
		return;
	batch->result = result;

	/* Nothing more of it is written. */
	io_batch_drop_unsent(batch);
}

/* Drops the operations of a batch that were not given to the queue. */
static void
io_batch_drop_unsent(
	struct wb_idb_batch *batch)
{
	struct wb_idb_io *io;
	struct io_op *op;
	struct io_op *next;

	/* Walks the waiting list for them. */
	io = batch->io;
	for (op = io->wait_head; op != NULL; op = next) {
		next = op->next;
		if (op->batch != batch)
			continue;
		io_dequeue(io, op);
		io_op_free(op);
		batch->pending--;
	}
}

/* Puts a closed batch with nothing left on the list of due dones. */
static void
io_batch_check(
	struct wb_idb_batch *batch)
{
	struct wb_idb_io *io;

	/* Not while it is filled, not while something is pending, not twice. */
	if (batch->closed == 0)
		return;
	if (batch->pending != 0)
		return;
	if (batch->queued != 0)
		return;

	/* Appends it to the list. */
	io = batch->io;
	batch->queued = 1;
	batch->ready_next = NULL;
	if (io->ready_tail != NULL)
		io->ready_tail->ready_next = batch;
	else
		io->ready_head = batch;
	io->ready_tail = batch;
}

/* Takes a batch off the list of the live ones. */
static void
io_batch_unlink(
	struct wb_idb_batch *batch)
{
	/* Patches the neighbours. */
	if (batch->previous != NULL)
		batch->previous->next = batch->next;
	else
		batch->io->batches = batch->next;
	if (batch->next != NULL)
		batch->next->previous = batch->previous;
}

/*
 * Calls the dones that were due when this began; those that become due while
 * they run wait for the next pump.
 */
static void
io_call_ready(
	struct wb_idb_io *io)
{
	struct wb_idb_batch *batch;
	struct wb_idb_batch *next;

	/* Takes the list as it is now. */
	batch = io->ready_head;
	io->ready_head = NULL;
	io->ready_tail = NULL;

	/* Calls each and frees it. */
	for (; batch != NULL; batch = next) {
		next = batch->ready_next;
		batch->done(batch->context, batch->result);
		io_batch_unlink(batch);
		free(batch);
	}
}

/* Adds a write or a remove to a batch; a write takes the bytes of the buffer. */
static int
io_batch_add(
	struct wb_idb_batch *batch,
	enum io_kind kind,
	const char *name,
	struct wb_buffer *bytes)
{
	struct wb_idb_io *io;
	struct io_op *op;
	int valid;
	int error;

	/* A closed batch takes nothing more. */
	io = batch->io;
	if (batch->closed != 0) {
		if (bytes != NULL)
			wb_buffer_release(bytes);
		return WB_IDB_FAILED;
	}

	/* A failed batch writes nothing more. */
	if (batch->result != WB_IDB_OK) {
		if (bytes != NULL)
			wb_buffer_release(bytes);
		return batch->result;
	}

	/* A name no backend may get fails the batch. */
	valid = io_name_valid(name);
	if (valid == 0) {
		if (bytes != NULL)
			wb_buffer_release(bytes);
		io_batch_fail(batch, WB_IDB_FAILED);
		return WB_IDB_FAILED;
	}

	/* Allocates the whole operation. */
	error = io_op_new(io, kind, name, &op);
	if (error != 0) {
		if (bytes != NULL)
			wb_buffer_release(bytes);
		io_batch_fail(batch, WB_IDB_NO_MEMORY);
		return WB_IDB_NO_MEMORY;
	}

	/* Takes the bytes of a write. */
	if (bytes != NULL) {
		op->bytes = *bytes;
		wb_buffer_init(bytes);
		op->length = op->bytes.length;
	}

	/* A write of a name takes back the wish to remove it. */
	if (kind == IO_WRITE)
		io_later_withdraw(io, name);

	/* Adds it and sends what can go. */
	op->batch = batch;
	batch->pending++;
	io_enqueue(io, op);
	io_send(io);

	/* Reports a failure met while sending it or one before it. */
	if (batch->result != WB_IDB_OK)
		return batch->result;

	/* Succeeded: the batch holds the operation. */
	return WB_IDB_OK;
}

/* Queues a direct operation behind what waits and waits for its outcome. */
static enum wb_idb_result
io_direct(
	struct wb_idb_io *io,
	enum io_kind kind,
	const char *name,
	const void *bytes,
	size_t length)
{
	struct io_op *op;
	enum wb_idb_result result;
	int ready;
	int valid;
	int error;

	/* Nothing is written while the names are not known. */
	ready = wb_idb_io_ready(io);
	if (ready != WB_IDB_OK)
		return ready;
	valid = io_name_valid(name);
	if (valid == 0)
		return WB_IDB_FAILED;

	/* Makes the operation and its copy of the bytes. */
	error = io_op_new(io, kind, name, &op);
	if (error != 0)
		return WB_IDB_NO_MEMORY;
	if (length > 0) {
		error = wb_buffer_append(&op->bytes, bytes, length);
		if (error != 0) {
			io_op_free(op);
			return WB_IDB_NO_MEMORY;
		}
		op->length = length;
	}

	/* A write of a name takes back the wish to remove it. */
	if (kind == IO_WRITE)
		io_later_withdraw(io, name);

	/* Queues it behind what waits and sleeps until it is done. */
	op->direct = 1;
	io_enqueue(io, op);
	io_wait(io, op);

	/* Tells how it went. */
	result = io_result(op->error);
	io_op_free(op);
	return result;
}

/* Sends and handles completions until a direct operation is settled; no done runs. */
static void
io_wait(
	struct wb_idb_io *io,
	const struct io_op *op)
{
	int status;
	int slept;

	/* Sleeps between the rounds until a completion or the back-off. */
	for (;;) {
		io_take_arrived(io);
		io_send(io);
		if (op->settled != 0)
			return;

		/* Nothing landed meanwhile: waits for it. */
		slept = 0;

		wb_mutex_lock(&io->lock);

		if (io->arrived_head == NULL) {
			status = wb_cond_wait_for(&io->arrived, &io->lock, IO_RETRY_MS);
			if (status == ETIMEDOUT)
				slept = 1;
		}

		wb_mutex_unlock(&io->lock);

		/* The back-off of a full queue passed in real time, whatever the clock says. */
		if (slept != 0 && io->blocked != 0) {
			io->blocked = 0;
			if (io->no_memory != 0)
				io->no_memory_waits++;
		}
	}
}

/* Appends a remove that waits to the end of the later list. */
static void
io_later_append(
	struct wb_idb_io *io,
	struct io_op *op)
{
	/* The marks never fall along the list. */
	op->next = NULL;
	op->previous = io->later_tail;
	if (io->later_tail != NULL)
		io->later_tail->next = op;
	else
		io->later_head = op;
	io->later_tail = op;
}

/* Takes a remove that waits out of the later list. */
static void
io_later_unlink(
	struct wb_idb_io *io,
	struct io_op *op)
{
	/* Patches the neighbours. */
	if (op->previous != NULL)
		op->previous->next = op->next;
	else
		io->later_head = op->next;
	if (op->next != NULL)
		op->next->previous = op->previous;
	else
		io->later_tail = op->previous;
	op->next = NULL;
	op->previous = NULL;
}

/* Forgets the wish to remove a name. */
static void
io_later_withdraw(
	struct wb_idb_io *io,
	const char *name)
{
	struct wb_idb_entry *entry;
	struct io_later *later;
	struct io_op *op;

	/* Nothing to do when there is no wish. */
	entry = io_find(&io->later, name);
	if (entry == NULL)
		return;

	/* Frees the operation with the wish. */
	later = entry->extra;
	op = later->op;
	io_later_unlink(io, op);
	io_drop_entry(&io->later, entry);
	io_op_free(op);
}

/* Moves to the waiting list the removes a write given after them has flushed. */
static void
io_later_send(
	struct wb_idb_io *io)
{
	struct wb_idb_entry *entry;
	struct io_op *op;

	/* The list is in the order of the marks, so the ready ones lead it. */
	for (op = io->later_head; op != NULL; op = io->later_head) {
		if (op->mark >= io->flushed)
			break;
		io_later_unlink(io, op);
		entry = io_find(&io->later, op->name);
		io_drop_entry(&io->later, entry);
		io_enqueue(io, op);
	}
}

/* Gives the kind of record a name is of, 0 for none. */
static uint32_t
io_kind_of_name(
	const char *name)
{
	/* The first letter says it (storage/indexed-name.h). */
	switch (name[0]) {
	case 'c':
		return WB_IDB_RECORD_CATALOGUE;
	case 'b':
		return WB_IDB_RECORD_MANIFEST;
	case 'd':
		return WB_IDB_RECORD_LEAF;
	case 'a':
		return WB_IDB_RECORD_LOG;
	case 'e':
		return WB_IDB_RECORD_VALUE;
	default:
		return 0;
	}
}

/* Forgets the failed reads of a name. */
static void
io_name_forget(
	struct wb_idb_io *io,
	struct io_name *state)
{
	/* A name that was waiting to be read again no longer does. */
	if (state->failures != 0 && state->given_up == 0)
		io->suspects--;
	state->failures = 0;
	state->given_up = 0;
}

/* Takes a name out of the names table. */
static void
io_name_drop(
	struct wb_idb_io *io,
	struct wb_idb_entry *entry)
{
	/* It may be on the list of those read again. */
	io_name_forget(io, entry->extra);
	io_drop_entry(&io->names, entry);
}

/* Answers a read from the newest operation not yet given to the queue. */
static enum wb_idb_read
io_read_unsent(
	const struct io_op *op,
	uint32_t kind,
	struct wb_buffer *out)
{
	const unsigned char *body;
	size_t body_length;
	int error;

	/* A record about to be removed is not there. */
	if (op->kind == IO_REMOVE)
		return WB_IDB_ABSENT;

	/* The bytes are checked as those of the disk are. */
	error = wb_idb_record_check(op->bytes.data, op->bytes.length, kind, &body, &body_length);
	if (error == ENOTSUP)
		return WB_IDB_UNKNOWN;
	if (error != 0)
		return WB_IDB_DAMAGED;

	/* Gives the whole record. */
	error = wb_buffer_append(out, op->bytes.data, op->bytes.length);
	if (error != 0)
		return WB_IDB_UNKNOWN;

	/* Succeeded: what will be written. */
	return WB_IDB_FOUND;
}

/* Reads a record once; on IO_GOOD the record is appended to out, otherwise out is as it was. */
static enum io_answer
io_read_once(
	struct wb_idb_io *io,
	const char *name,
	uint32_t kind,
	struct wb_buffer *out)
{
	const unsigned char *body;
	size_t body_length;
	size_t start;
	size_t length;
	int found;
	int error;

	/* Asks the queue; it appends nothing when it fails or finds nothing. */
	start = out->length;
	found = 0;
	error = wb_storage_queue_read(io->queue, BROWSER_STORAGE_INDEXED, name, out, &found);
	if (error == EIO)
		return IO_UNREAD;
	if (error == EFBIG)
		return IO_TOO_LARGE;
	if (error != 0)
		return IO_LATER;
	if (found == 0)
		return IO_GONE;

	/* Checks the header and the checksum, and takes the record back out when they are wrong. */
	length = out->length - start;
	error = wb_idb_record_check(out->data + start, length, kind, &body, &body_length);
	if (error != 0) {
		out->length = start;
		if (out->data != NULL)
			out->data[start] = 0;
		if (error == ENOTSUP)
			return IO_NEWER;
		return IO_BROKEN;
	}

	/* Succeeded: a whole record. */
	return IO_GOOD;
}

/*
 * Counts a failed read; the fourth in a row, when another record can be read,
 * gives the name up.
 */
static void
io_read_failed(
	struct wb_idb_io *io,
	struct wb_idb_entry *entry)
{
	struct io_name *state;
	uint64_t now;
	int readable;

	/* The first one puts the name among those read again. */
	state = entry->extra;
	if (state->failures == 0)
		io->suspects++;
	state->failures++;

	/* After the fourth, a disk that reads something else is not the cause. */
	if (state->failures >= IO_READ_TRIES) {
		readable = io_probe(io, entry);
		if (readable != 0) {
			state->given_up = 1;
			io->suspects--;
			return;
		}
	}

	/* Reads it again after the gap. */
	now = io->calls.now_ms(io->calls.context);
	state->next_ms = now + io_read_gap(state->failures);
}

/* How long after the failed read number failures the next one comes: 2 s, 10 s, then 30 s. */
static uint32_t
io_read_gap(
	unsigned failures)
{
	/* 2, 12 and 42 seconds after the first. */
	if (failures <= 1U)
		return IO_READ_AGAIN_FIRST_MS;
	if (failures == 2U)
		return IO_READ_AGAIN_SECOND_MS;
	return IO_READ_AGAIN_MS;
}

/*
 * Tells whether some record can be read: a catalogue or manifest of the same
 * H first, then any catalogue.
 */
static int
io_probe(
	struct wb_idb_io *io,
	const struct wb_idb_entry *self)
{
	struct wb_idb_name name;
	char text[WB_IDB_NAME_MAX];
	char prefix[WB_IDB_NAME_MAX];
	int error;
	int found;

	/* The H comes from the name of the record that failed. */
	error = 1;
	if (self->key_length < sizeof(text)) {
		memcpy(text, self->key, self->key_length);
		text[self->key_length] = '\0';
		error = wb_idb_name_read(text, &name);
	}

	/* The catalogues and then the manifests of that H. */
	if (error == 0) {
		name.kind = 'c';
		wb_idb_name_prefix(&name, 1, prefix);
		found = io_probe_under(io, self, prefix);
		if (found != 0)
			return 1;
		name.kind = 'b';
		wb_idb_name_prefix(&name, 1, prefix);
		found = io_probe_under(io, self, prefix);
		if (found != 0)
			return 1;
	}

	/* Any catalogue. */
	found = io_probe_under(io, self, "c-");
	return found;
}

/* Tells whether a record whose name starts with prefix can be read, leaving out self and those that failed. */
static int
io_probe_under(
	struct wb_idb_io *io,
	const struct wb_idb_entry *self,
	const char *prefix)
{
	struct wb_idb_entry *entry;
	struct io_name *state;
	struct wb_buffer bytes;
	char text[WB_IDB_NAME_MAX];
	enum io_answer answer;
	size_t length;
	uint32_t kind;
	int compared;

	/* Walks while the names start so. */
	length = strlen(prefix);
	for (entry = wb_idb_table_from(&io->names, (const unsigned char *)prefix, length, 0); entry != NULL; entry = wb_idb_table_next(entry)) {
		if (entry->key_length < length || entry->key_length >= sizeof(text))
			break;
		compared = memcmp(entry->key, prefix, length);
		if (compared != 0)
			break;
		state = entry->extra;
		if (entry == self || state->failures != 0)
			continue;

		/* A whole record read proves the disk reads. */
		memcpy(text, entry->key, entry->key_length);
		text[entry->key_length] = '\0';
		kind = io_kind_of_name(text);
		wb_buffer_init(&bytes);
		answer = io_read_once(io, text, kind, &bytes);
		wb_buffer_release(&bytes);
		if (answer == IO_GOOD)
			return 1;
	}

	/* None of them could be read. */
	return 0;
}

/* Reads again the names whose time has come. */
static void
io_read_again(
	struct wb_idb_io *io)
{
	struct wb_idb_entry *entry;
	struct wb_idb_entry *next;
	struct io_name *state;
	struct wb_buffer bytes;
	char text[WB_IDB_NAME_MAX];
	enum io_answer answer;
	uint64_t now;
	uint32_t kind;

	/* Nothing waits to be read again. */
	if (io->suspects == 0)
		return;

	/* Each name that is due. */
	now = io->calls.now_ms(io->calls.context);
	for (entry = wb_idb_table_first(&io->names); entry != NULL; entry = next) {
		next = wb_idb_table_next(entry);
		state = entry->extra;
		if (state->failures == 0 || state->given_up != 0)
			continue;
		if (now < state->next_ms)
			continue;
		if (entry->key_length >= sizeof(text))
			continue;

		/* Reads it again. */
		memcpy(text, entry->key, entry->key_length);
		text[entry->key_length] = '\0';
		kind = io_kind_of_name(text);
		wb_buffer_init(&bytes);
		answer = io_read_once(io, text, kind, &bytes);
		wb_buffer_release(&bytes);

		/* Anything read, whatever it holds, ends the doubt. */
		switch (answer) {
		case IO_GOOD:
		case IO_BROKEN:
		case IO_TOO_LARGE:
		case IO_NEWER:
			io_name_forget(io, state);
			break;
		case IO_GONE:
			if (state->removing != 0) {
				io_name_forget(io, state);
			} else if (state->sure == 0) {
				io_name_drop(io, entry);
			} else {
				io_read_failed(io, entry);
			}
			break;
		case IO_UNREAD:
			io_read_failed(io, entry);
			break;
		case IO_LATER:
			state->next_ms = now + io_read_gap(state->failures);
			break;
		}
	}
}

/* The milliseconds from now until when, 0 when it has passed. */
static uint32_t
io_until(
	uint64_t now,
	uint64_t when)
{
	/* Already due. */
	if (when <= now)
		return 0;

	/* A wait longer than the answer holds is cut. */
	if (when - now >= UINT32_MAX)
		return UINT32_MAX - 1U;

	/* The time left. */
	return (uint32_t)(when - now);
}
