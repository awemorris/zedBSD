/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The dedicated workers of a view.
 *
 * A worker has a thread, a heap, a page with an empty document (its global)
 * and a client of the loader.  Its owner, a window of the page's thread, of
 * an iframe's thread or of another worker, and the worker talk over a pair
 * of message ports of the view's registry: the owner's end stays where the
 * Worker object is, the other is at home in the worker's window.
 *
 * Two locks: the frames' registry lock (the workers' list, each worker's
 * state, and the registry) and each worker's own (its inbox and what another
 * thread asks of it).  They are taken in that order, then the loader's; the
 * frames' lock is never taken while a worker's is held, so that
 * view_frames_ring may be called with the frames' lock held.
 *
 * A worker ends from outside (terminate, its owner's window goes, its end is
 * cut, the view ends) by worker_ask_end, which only marks it and interrupts
 * it, and never waits: the thread looks at the mark once a task of its has
 * begun, its request to end stops the script of that task, and its client
 * starts no request to be waited for any more, so the thread comes to the end
 * of its loop.  Then it destroys its page, settles its message ports
 * (worker_settle_ports), destroys its heap and says it is over; the page's
 * thread joins it and lets it go (view_workers_round, view_workers_join).
 */

#include "view/worker.h"
#include "view/ports.h"
#include "view/frames.h"
#include "view/front.h"
#include "page/page.h"
#include "bind/internal.h"
#include "base/base.h"
#include "base/os-system.h"
#include "base/os-time.h"
#include "base/thread.h"
#include "net/net.h"
#include "webaudio/seat.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most workers a view has at once. */
#define WORKERS_MAX		64U

/* The most workers of a page that is put away. */
#define WORKERS_KEPT_MAX	16U

/* The most messages a worker's inbox holds that were not sent again. */
#define WORKER_INBOX_MAX	65536U

/* The longest a worker's thread waits at a time, and how long it takes the news of its client and its messages in a round (ms). */
#define WORKER_WAIT_MAX		1000U
#define WORKER_DISPATCH_NS	50000000ULL
#define WORKER_MESSAGES_NS	32000000ULL

/* The next timer this near is not held up by the heap's sweeping (ns), and the slice of one sweep (us). */
#define WORKER_IDLE_NEAR_NS	2000000ULL
#define WORKER_SWEEP_US		1000ULL

/* How long the view's end waits at a time for a worker before asking it to end again (ms). */
#define WORKER_END_WAIT		20U

/* The least and the most bytes of Blobs a view keeps for object URLs named across threads (a share of memory in between). */
#define WORKER_URL_BYTES_MIN	(256ULL << 20)
#define WORKER_URL_BYTES_MAX	(4096ULL << 20)

/* Where a worker is (under the frames' lock). */
#define WORKER_OPEN		0	/* reserved: no thread yet */
#define WORKER_STARTING		1	/* its script given: its thread starts */
#define WORKER_RUNNING		2	/* its script runs, then its loop */
#define WORKER_ENDED		3	/* its ports are settled */

/* Why a worker is asked to end. */
#define WORKER_END_ASKED	0	/* terminate, its owner's window or the view went */
#define WORKER_END_FAILED	1	/* it cannot go on: its end was cut */

#ifdef WORKER_TEST_DELAY_US
/*
 * A test build holds a worker's thread and its asker apart at the places their order matters: the thread for longer
 * than the asker, so that a look taken before a task begins would lose an end asked in between.
 */
#include <time.h>
#define WORKER_TEST_DELAY()	worker_test_delay(WORKER_TEST_DELAY_US)
#define WORKER_TEST_ASK_DELAY()	worker_test_delay((WORKER_TEST_DELAY_US) / 10)
static void worker_test_delay(long microseconds);
#else
#define WORKER_TEST_DELAY()	((void)0)
#define WORKER_TEST_ASK_DELAY()	((void)0)
#endif

/* The script a worker was given, copied. */
struct worker_script {
	char *url;
	char *name;
	unsigned char *bytes;
	size_t length;
	struct bind_origin origin;
	int insecure;
	/* A module worker's script: its Content-Type and the BIND_CREDENTIALS_* of its imports. */
	char *mime;
	int module;
	int credentials;
	/* Its maker's policies, carried, and the header lines of its response (either NULL; a module may have both). */
	char *policies;
	char *headers;
	/* An audio worklet's seat, held while the worker is (NULL: a dedicated worker). */
	struct webaudio_seat *audio;
};

/* A message that waits in a worker's inbox: the end it is for, its number and its tape. */
struct worker_entry {
	uint64_t id;
	int64_t seq;
	struct bind_tape tape;
};

/* The bytes and type of a Blob that object URLs of other threads name (one allocation).  refs is under the frames' lock. */
struct worker_blob {
	unsigned refs;
	size_t length;
	size_t type_length;
	/* The bytes, then the type (no NUL). */
	unsigned char data[];
};

/* An object URL of the table: its text, the number of the window that made it, that window's origin, and the Blob (one reference). */
struct worker_url {
	char *url;
	uint64_t owner_number;
	struct bind_origin origin;
	struct worker_blob *blob;
};

/* The workers of a view. */
struct view_workers {
	struct wb_mutex *lock;
	struct view_ports *ports;
	uint64_t *next_number;
	struct view_frames *frames;
	struct browser_view *view;
	/* The workers (struct view_worker *), under the frames' lock; only the page's thread takes one out. */
	struct wb_vector list;
	/* The view ends: none is reserved or started any more. */
	int ending;
	/* The object URLs other threads may name (struct worker_url), the sum of their Blobs' lengths (the frames' lock), and the most that sum may be. */
	struct wb_vector urls;
	size_t url_bytes;
	size_t url_limit;
};

/* One worker.  The fields are its thread's, or under the lock their comment names. */
struct view_worker {
	struct view_workers *workers;
	uint64_t number;
	uint64_t stay;
	uint64_t move;
	/* The number of the window that made it (no pointer: the window may go first). */
	uint64_t owner_number;
	/* The number of the window at the top of the page it is of: its owner's page's, or its owner's when that is a worker (the frames' lock). */
	uint64_t top;
	/* WORKER_* (the frames' lock). */
	int state;
	/* Its thread, whether it has one, and whether it was started and is over (its own lock). */
	struct wb_thread thread;
	int threaded;
	int started;
	int finished;
	/* Its heap, page and the heap's stack end (its thread's), its agent (its own lock) and client. */
	struct page_heap *heap;
	struct vm_agent *agent;
	struct net_loader_client *client;
	struct script_left left;
	struct page *page;
	const void *stack_base;
	struct wb_mutex lock;
	struct wb_cond changed;
	struct wb_cond over;
	/* The messages that wait (struct worker_entry) and what another thread asks (its own lock). */
	struct wb_vector inbox;
	int rung;
	int working;
	int watched;
	int closing;
	int failed;
	/* The worker called close() (its thread's). */
	int self_closing;
	/* When its next timer is due and how many requests it waits for, as of its last round (its own lock). */
	uint64_t due_ns;
	size_t requests;
	uint64_t epoch_ns;
	/* It is put away with its page, since when, and whether its page may not be put away for what it holds (its own lock). */
	int frozen;
	uint64_t frozen_ns;
	int held;
	/* The note told to the owner when it ends, made at its reservation so that the end allocates nothing. */
	struct bind_tape note;
	/* What it was given at its start (written before its thread starts). */
	struct worker_script script;
	/* The origins of its owner and of those that embed it, nearest first, each ended by LF. */
	struct wb_buffer ancestors;
};

static int workers_calls_open(void *context, struct bind_window *owner, uint64_t *worker, uint64_t *stay, uint64_t *move);
static int workers_calls_start(void *context, struct bind_window *owner, uint64_t worker, const struct bind_worker_script *script);
static void workers_calls_terminate(void *context, uint64_t worker);
static void workers_calls_forget(void *context, struct bind_window *owner);
static int worker_calls_open(void *context, struct bind_window *owner, uint64_t *worker, uint64_t *stay, uint64_t *move);
static int worker_calls_start(void *context, struct bind_window *owner, uint64_t worker, const struct bind_worker_script *script);
static void worker_calls_terminate(void *context, uint64_t worker);
static void worker_calls_forget(void *context, struct bind_window *owner);
static void worker_calls_closing(void *context);
static int workers_calls_url_put(void *context, struct bind_window *owner, const char *url, const unsigned char *bytes, size_t length, const char *type);
static void workers_calls_url_drop(void *context, struct bind_window *window, const char *url);
static int workers_calls_url_get(void *context, struct bind_window *window, const char *url, struct wb_buffer *bytes, struct wb_buffer *type);
static int worker_calls_url_put(void *context, struct bind_window *owner, const char *url, const unsigned char *bytes, size_t length, const char *type);
static void worker_calls_url_drop(void *context, struct bind_window *window, const char *url);
static int worker_calls_url_get(void *context, struct bind_window *window, const char *url, struct wb_buffer *bytes, struct wb_buffer *type);
static size_t workers_url_limit(void);
static int workers_url_put(struct view_workers *workers, struct bind_window *owner, const char *url, const unsigned char *bytes, size_t length, const char *type);
static void workers_url_drop(struct view_workers *workers, struct bind_window *window, const char *url);
static int workers_url_get(struct view_workers *workers, struct bind_window *window, const char *url, struct wb_buffer *bytes, struct wb_buffer *type);
static struct worker_url *workers_url_find(struct view_workers *workers, struct bind_window *window, const char *url);
static struct worker_blob *workers_url_remove(struct view_workers *workers, struct worker_url *entry);
static struct worker_blob *worker_blob_unref(struct worker_blob *blob);
static int workers_open(struct view_workers *workers, struct bind_window *owner, uint64_t top, uint64_t *number, uint64_t *stay, uint64_t *move);
static int workers_start(struct view_workers *workers, struct bind_window *owner, uint64_t number, const struct bind_worker_script *script);
static int workers_start_thread(struct view_workers *workers, uint64_t number, struct worker_script *script, struct wb_buffer *ancestors);
static void workers_terminate(struct view_workers *workers, uint64_t number);
static void workers_forget(struct view_workers *workers, const struct bind_window *owner);
static size_t workers_awake(struct view_workers *workers);
static int worker_rests(struct view_worker *worker);
static struct view_worker *workers_find(struct view_workers *workers, uint64_t number);
static int worker_create(struct view_workers *workers, struct view_worker **worker);
static int worker_script_copy(const struct bind_worker_script *script, struct worker_script *copy);
static void worker_script_release(struct worker_script *script);
static void worker_ask_end(struct view_worker *worker, int how);
static void worker_settle_ports(struct view_worker *worker);
static void worker_reap(struct view_worker *worker);
static void worker_free(struct view_worker *worker);
static void worker_run(void *argument);
static int worker_make_page(struct view_worker *worker);
static void worker_task_script(struct view_worker *worker);
static int worker_task_begin(struct view_worker *worker);
static void worker_task_result(struct view_worker *worker, int status);
static int worker_goes_on(struct view_worker *worker);
static int worker_round(struct view_worker *worker, uint64_t *deadline);
static int worker_wait(struct view_worker *worker, uint64_t deadline);
static void worker_inbox(struct view_worker *worker);
static int worker_put_back(struct view_worker *worker, struct wb_vector *taken, size_t from);
static void worker_drop(struct view_worker *worker, struct wb_vector *taken, size_t from);
static int worker_task_message(struct view_worker *worker, struct worker_entry *entry);
static void worker_task_dispatch(struct view_worker *worker);
static void worker_task_timers(struct view_worker *worker);
static int worker_task_checkpoint(struct view_worker *worker);
static uint64_t worker_publish(struct view_worker *worker);
static uint64_t worker_deadline(struct view_worker *worker);
static double worker_time(const struct view_worker *worker);
static void worker_idle(struct view_worker *worker, uint64_t deadline);
static void worker_notify(void *context);
static int worker_yield(void *context);
static void worker_log(const struct view_worker *worker, const char *what);
static int worker_post(void *context, struct bind_window *from, int kind, uint64_t frame, struct bind_tape *tape, const char *target_origin, const char *origin);
static int worker_navigate(void *context, struct bind_window *from, int kind, uint64_t frame, const char *url, int replace);
static int worker_info(void *context, int kind, uint64_t frame, int what);
static uint64_t worker_frame(void *context, const struct dom_element *element);
static int worker_port_open(void *context, uint64_t reserve, uint64_t *stay, uint64_t *move);
static int worker_port_send(void *context, uint64_t id, struct bind_tape *tape);
static int worker_port_requeue(void *context, uint64_t id, int64_t seq, struct bind_tape *tape);
static int worker_port_move(void *context, uint64_t id, int64_t next);
static int worker_port_claim(void *context, struct bind_window *window, uint64_t id, int64_t *next);
static void worker_port_close(void *context, uint64_t id);
static void worker_port_forget(void *context, struct bind_window *window);

/* How a window of the view's threads makes workers (constant, as long as the program). */
const struct bind_worker_calls view_worker_window_calls = {
	workers_calls_open,
	workers_calls_start,
	workers_calls_terminate,
	workers_calls_forget,
	NULL,
	workers_calls_url_put,
	workers_calls_url_drop,
	workers_calls_url_get
};

/* How a window of a worker makes workers of its own, and closes itself. */
static const struct bind_worker_calls worker_own_calls = {
	worker_calls_open,
	worker_calls_start,
	worker_calls_terminate,
	worker_calls_forget,
	worker_calls_closing,
	worker_calls_url_put,
	worker_calls_url_drop,
	worker_calls_url_get
};

/* How a worker's window reaches windows of other agents: its message ports only (it has no parent, frame or navigation). */
static const struct bind_remote_calls worker_remote_calls = {
	worker_post,
	worker_navigate,
	NULL,
	NULL,
	worker_info,
	worker_frame,
	worker_port_open,
	worker_port_send,
	worker_port_requeue,
	worker_port_move,
	worker_port_claim,
	worker_port_close,
	worker_port_forget,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL
};

/* Makes the workers of a view (none yet). */
int
view_workers_create(
	struct view_frames *frames,
	struct wb_mutex *lock,
	struct view_ports *ports,
	uint64_t *next_number,
	struct view_workers **workers)
{
	struct view_workers *made;

	/* The record. */
	*workers = NULL;
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->frames = frames;
	made->lock = lock;
	made->ports = ports;
	made->next_number = next_number;
	wb_vector_init(&made->list, sizeof(struct view_worker *));
	wb_vector_init(&made->urls, sizeof(struct worker_url));
	made->url_limit = workers_url_limit();

	/* Succeeded: no worker yet. */
	*workers = made;
	return 0;
}

/* Gives the view whose loader, fonts and instance the workers use. */
void
view_workers_set_view(
	struct view_workers *workers,
	struct browser_view *view)
{
	/* The view of the frames. */
	workers->view = view;
}

/* Ends the workers that are left and lets the record go. */
void
view_workers_destroy(
	struct view_workers *workers)
{
	/* None were made. */
	if (workers == NULL)
		return;

	/* The view's end ended them already; one left ends here. */
	view_workers_end(workers);
	view_workers_join(workers);

	/* The object URLs no window took back. */
	while (workers->urls.count != 0)
		free(workers_url_remove(workers, wb_vector_at(&workers->urls, workers->urls.count - 1U)));
	wb_vector_release(&workers->urls);

	/* The list and the record. */
	wb_vector_release(&workers->list);
	free(workers);
}

/* Reaps the workers whose threads are over. */
void
view_workers_round(
	struct view_workers *workers)
{
	struct view_worker *worker;
	struct view_worker **slot;
	size_t index;
	int over;

	/* None were made. */
	if (workers == NULL)
		return;

	/* One at a time, the list closing up over it under the lock; the join is without it. */
	for (;;) {
		worker = NULL;
		wb_mutex_lock(workers->lock);

		for (index = 0; index < workers->list.count; index++) {
			slot = wb_vector_at(&workers->list, index);
			wb_mutex_lock(&(*slot)->lock);
			over = (*slot)->started && (*slot)->finished;
			wb_mutex_unlock(&(*slot)->lock);
			if (!over)
				continue;
			worker = *slot;
			memmove(slot, slot + 1, (workers->list.count - index - 1U) * sizeof(*slot));
			workers->list.count--;
			break;
		}

		wb_mutex_unlock(workers->lock);
		if (worker == NULL)
			break;
		worker_reap(worker);
	}
}

/* Asks every worker to end; from then on none is reserved or started. */
void
view_workers_end(
	struct view_workers *workers)
{
	size_t index;

	/* None were made. */
	if (workers == NULL)
		return;

	/* All first, so that they end side by side. */
	wb_mutex_lock(workers->lock);

	workers->ending = 1;
	for (index = 0; index < workers->list.count; index++)
		worker_ask_end(*(struct view_worker **)wb_vector_at(&workers->list, index), WORKER_END_ASKED);

	wb_mutex_unlock(workers->lock);
}

/* Waits for every worker's thread and reaps it (after view_workers_end, on the page's thread). */
void
view_workers_join(
	struct view_workers *workers)
{
	struct view_worker *worker;

	/* None were made. */
	if (workers == NULL)
		return;

	/* Until the list is empty: the first is waited for, then what is over is reaped. */
	for (;;) {
		view_workers_round(workers);
		worker = NULL;
		wb_mutex_lock(workers->lock);

		if (workers->list.count != 0)
			worker = *(struct view_worker **)wb_vector_at(&workers->list, 0);

		wb_mutex_unlock(workers->lock);
		if (worker == NULL)
			break;

		/* Only this thread takes a worker out of the list, so the pointer lasts. */
		wb_mutex_lock(&worker->lock);

		if (!worker->started || !worker->finished)
			(void)wb_cond_wait_for(&worker->over, &worker->lock, WORKER_END_WAIT);

		wb_mutex_unlock(&worker->lock);

		/* Asked again, in case one began a task just as it was asked. */
		wb_mutex_lock(workers->lock);
		worker_ask_end(worker, WORKER_END_ASKED);
		wb_mutex_unlock(workers->lock);
	}
}

/* Ends the worker whose end of a pair was cut (the frames' lock held). */
void
view_workers_cut(
	struct view_workers *workers,
	uint64_t id)
{
	struct view_worker *worker;
	size_t index;

	/* Either end of a worker's pair; another end is a port of a page's. */
	for (index = 0; index < workers->list.count; index++) {
		worker = *(struct view_worker **)wb_vector_at(&workers->list, index);
		if (worker->stay == id || worker->move == id)
			worker_ask_end(worker, WORKER_END_FAILED);
	}
}

/* Puts a message for an end at home in a worker's window in its inbox (the frames' lock held). */
int
view_workers_port(
	struct view_workers *workers,
	uint64_t number,
	uint64_t id,
	int64_t seq,
	struct bind_tape *tape,
	int bounded)
{
	struct view_worker *worker;
	struct worker_entry entry;
	int error;

	/* The worker the frame names. */
	worker = workers_find(workers, number);
	if (worker == NULL || worker->state == WORKER_ENDED)
		return ENOENT;

	/* Into its inbox, which wakes it. */
	wb_mutex_lock(&worker->lock);

	if (bounded && worker->inbox.count >= WORKER_INBOX_MAX) {
		wb_mutex_unlock(&worker->lock);
		return ENOBUFS;
	}
	entry.id = id;
	entry.seq = seq;
	entry.tape = *tape;
	error = wb_vector_push(&worker->inbox, &entry);
	if (error == 0) {
		worker->rung = 1;
		wb_cond_signal(&worker->changed);
	}

	wb_mutex_unlock(&worker->lock);
	if (error != 0)
		return error;

	/* Succeeded: the tape is the inbox's now. */
	bind_tape_init(tape);
	return 0;
}

/* Whether a worker has work left by a time on the monotonic clock; one with work wakes the page's thread when its round ends. */
int
view_workers_working(
	struct view_workers *workers,
	uint64_t by_ns)
{
	struct view_worker *worker;
	size_t index;
	int working;
	int busy;

	/* None were made. */
	if (workers == NULL)
		return 0;

	/* Each, under its lock. */
	working = 0;
	for (index = 0; index < workers->list.count; index++) {
		worker = *(struct view_worker **)wb_vector_at(&workers->list, index);
		if (worker->state == WORKER_ENDED)
			continue;
		busy = worker->state != WORKER_RUNNING;
		wb_mutex_lock(&worker->lock);

		/* One put away does nothing until its page is shown. */
		if (worker->frozen) {
			wb_mutex_unlock(&worker->lock);
			continue;
		}

		/* One with news, work, requests or a timer due goes on, and is watched. */
		if (worker->rung || worker->working || worker->requests != 0 || worker->due_ns <= by_ns)
			busy = 1;
		if (busy)
			worker->watched = 1;

		wb_mutex_unlock(&worker->lock);
		if (busy)
			working = 1;
	}

	/* Succeeded: whether any goes on. */
	return working;
}

/*
 * Tells whether every worker of a page rests, so that the page may be put
 * away, and when they all do puts them all away with it.
 */
int
view_workers_rest(
	struct view_workers *workers,
	uint64_t top)
{
	struct view_worker *worker;
	uint64_t now;
	size_t index;
	size_t count;
	size_t locked;
	int rests;

	/* A view without workers has none that could be busy. */
	if (workers == NULL)
		return 1;

	/* Looks at the workers of the page, and freezes them in the same critical section. */
	wb_mutex_lock(workers->lock);

	/* Each stays locked until all were looked at, so that none begins a task in between. */
	rests = 1;
	count = 0;
	for (locked = 0; rests && locked < workers->list.count; locked++) {
		worker = *(struct view_worker **)wb_vector_at(&workers->list, locked);
		wb_mutex_lock(&worker->lock);

		/* Only the live workers of the page count. */
		if (worker->top != top || worker->state == WORKER_ENDED || worker->closing)
			continue;

		/* One that is busy, or one too many, keeps the page from being put away. */
		count++;
		rests = worker_rests(worker);
		if (count > WORKERS_KEPT_MAX)
			rests = 0;
	}

	/* Freezes them when all rest, and lets each lock go. */
	now = wb_os_monotonic_ns();
	for (index = 0; index < locked; index++) {
		worker = *(struct view_worker **)wb_vector_at(&workers->list, index);
		if (rests && worker->top == top && !worker->frozen) {
			worker->frozen = 1;
			worker->frozen_ns = now;
		}
		wb_mutex_unlock(&worker->lock);
	}

	wb_mutex_unlock(workers->lock);

	/* Succeeded: whether the page may be put away. */
	return rests;
}

/* The workers of a page shown again go on, their clocks from where they stopped. */
void
view_workers_thaw(
	struct view_workers *workers,
	uint64_t top)
{
	struct view_worker *worker;
	uint64_t now;
	size_t index;

	/* A view without workers has none put away. */
	if (workers == NULL)
		return;

	/* Wakes the workers of the page, under the lock. */
	wb_mutex_lock(workers->lock);

	now = wb_os_monotonic_ns();
	for (index = 0; index < workers->list.count; index++) {
		worker = *(struct view_worker **)wb_vector_at(&workers->list, index);
		if (worker->top != top)
			continue;
		wb_mutex_lock(&worker->lock);

		/* Its clock and its next timer go on as if the time away had not passed. */
		if (worker->frozen) {
			worker->frozen = 0;
			worker->epoch_ns += now - worker->frozen_ns;
			if (worker->due_ns != UINT64_MAX)
				worker->due_ns += now - worker->frozen_ns;
			worker->rung = 1;
			wb_cond_signal(&worker->changed);
		}

		wb_mutex_unlock(&worker->lock);
	}

	wb_mutex_unlock(workers->lock);
}

/* open of a window of the view's threads. */
static int
workers_calls_open(
	void *context,
	struct bind_window *owner,
	uint64_t *worker,
	uint64_t *stay,
	uint64_t *move)
{
	const struct page *page;

	/* The view's workers, under the number of the window at the top of the owner's page. */
	page = owner->host.context;
	return workers_open(context, owner, page->window->number, worker, stay, move);
}

/* start of a window of the view's threads. */
static int
workers_calls_start(
	void *context,
	struct bind_window *owner,
	uint64_t worker,
	const struct bind_worker_script *script)
{
	/* The view's workers. */
	return workers_start(context, owner, worker, script);
}

/* terminate of a window of the view's threads. */
static void
workers_calls_terminate(
	void *context,
	uint64_t worker)
{
	/* The view's workers. */
	workers_terminate(context, worker);
}

/* forget of a window of the view's threads. */
static void
workers_calls_forget(
	void *context,
	struct bind_window *owner)
{
	/* The view's workers. */
	workers_forget(context, owner);
}

/* open of a worker's window. */
static int
worker_calls_open(
	void *context,
	struct bind_window *owner,
	uint64_t *number,
	uint64_t *stay,
	uint64_t *move)
{
	struct view_worker *worker;

	/* The workers of the view the worker is one of. */
	worker = context;
	return workers_open(worker->workers, owner, worker->top, number, stay, move);
}

/* start of a worker's window. */
static int
worker_calls_start(
	void *context,
	struct bind_window *owner,
	uint64_t number,
	const struct bind_worker_script *script)
{
	struct view_worker *worker;

	/* The workers of the view the worker is one of. */
	worker = context;
	return workers_start(worker->workers, owner, number, script);
}

/* terminate of a worker's window. */
static void
worker_calls_terminate(
	void *context,
	uint64_t number)
{
	struct view_worker *worker;

	/* The workers of the view the worker is one of. */
	worker = context;
	workers_terminate(worker->workers, number);
}

/* forget of a worker's window. */
static void
worker_calls_forget(
	void *context,
	struct bind_window *owner)
{
	struct view_worker *worker;

	/* The workers of the view the worker is one of. */
	worker = context;
	workers_forget(worker->workers, owner);
}

/* The worker's own close(): its loop ends once the task that called it is done (on its thread). */
static void
worker_calls_closing(
	void *context)
{
	struct view_worker *worker;

	/* The worker's thread reads it after the task. */
	worker = context;
	worker->self_closing = 1;
}

/* url_put of a window of the view's threads. */
static int
workers_calls_url_put(
	void *context,
	struct bind_window *owner,
	const char *url,
	const unsigned char *bytes,
	size_t length,
	const char *type)
{
	/* The view's table. */
	return workers_url_put(context, owner, url, bytes, length, type);
}

/* url_drop of a window of the view's threads. */
static void
workers_calls_url_drop(
	void *context,
	struct bind_window *window,
	const char *url)
{
	/* The view's table. */
	workers_url_drop(context, window, url);
}

/* url_get of a window of the view's threads. */
static int
workers_calls_url_get(
	void *context,
	struct bind_window *window,
	const char *url,
	struct wb_buffer *bytes,
	struct wb_buffer *type)
{
	/* The view's table. */
	return workers_url_get(context, window, url, bytes, type);
}

/* url_put of a worker's window. */
static int
worker_calls_url_put(
	void *context,
	struct bind_window *owner,
	const char *url,
	const unsigned char *bytes,
	size_t length,
	const char *type)
{
	struct view_worker *worker;

	/* The table of the view the worker is one of. */
	worker = context;
	return workers_url_put(worker->workers, owner, url, bytes, length, type);
}

/* url_drop of a worker's window. */
static void
worker_calls_url_drop(
	void *context,
	struct bind_window *window,
	const char *url)
{
	struct view_worker *worker;

	/* The table of the view the worker is one of. */
	worker = context;
	workers_url_drop(worker->workers, window, url);
}

/* url_get of a worker's window. */
static int
worker_calls_url_get(
	void *context,
	struct bind_window *window,
	const char *url,
	struct wb_buffer *bytes,
	struct wb_buffer *type)
{
	struct view_worker *worker;

	/* The table of the view the worker is one of. */
	worker = context;
	return workers_url_get(worker->workers, window, url, bytes, type);
}

/* The most bytes of Blobs a view keeps for object URLs: an eighth of memory, within bounds. */
static size_t
workers_url_limit(void)
{
#ifdef WORKER_TEST_URL_LIMIT
	return WORKER_TEST_URL_LIMIT;
#else
	uint64_t memory;
	uint64_t limit;
	int error;

	/* The least when the memory is not known. */
	memory = 0;
	error = wb_os_physical_memory(&memory);
	if (error != 0)
		memory = 0;
	limit = memory / 8U;
	if (limit < WORKER_URL_BYTES_MIN)
		limit = WORKER_URL_BYTES_MIN;
	if (limit > WORKER_URL_BYTES_MAX)
		limit = WORKER_URL_BYTES_MAX;

	/* A share of the address space of a 32-bit program. */
	if (limit > SIZE_MAX / 4U)
		limit = SIZE_MAX / 4U;
	return (size_t)limit;
#endif
}

/*
 * Keeps a copy of a Blob's bytes and type under an object URL that owner made
 * (on owner's thread).  Returns 0; EAGAIN when too much is kept already; or
 * ENOMEM.
 */
static int
workers_url_put(
	struct view_workers *workers,
	struct bind_window *owner,
	const char *url,
	const unsigned char *bytes,
	size_t length,
	const char *type)
{
	struct worker_url entry;
	struct worker_blob *blob;
	size_t type_length;
	int fits;
	int error;

	/* What is known not to fit is not copied. */
	wb_mutex_lock(workers->lock);
	fits = length <= workers->url_limit && workers->url_bytes <= workers->url_limit - length;
	wb_mutex_unlock(workers->lock);
	if (!fits)
		return EAGAIN;

	/* The copy, made outside the lock. */
	type_length = strlen(type);
	if (length > SIZE_MAX - sizeof(*blob) - type_length)
		return ENOMEM;
	blob = malloc(sizeof(*blob) + length + type_length);
	if (blob == NULL)
		return ENOMEM;
	blob->refs = 1;
	blob->length = length;
	blob->type_length = type_length;
	if (length != 0)
		memcpy(blob->data, bytes, length);
	memcpy(blob->data + length, type, type_length);
	memset(&entry, 0, sizeof(entry));
	entry.url = strdup(url);
	if (entry.url == NULL) {
		free(blob);
		return ENOMEM;
	}
	entry.owner_number = owner->number;
	entry.origin = *bind_window_origin(owner);
	entry.blob = blob;

	/* Into the table, looked at again as others may have put theirs. */
	error = 0;
	wb_mutex_lock(workers->lock);

	if (length > workers->url_limit || workers->url_bytes > workers->url_limit - length)
		error = EAGAIN;
	if (error == 0)
		error = wb_vector_push(&workers->urls, &entry);
	if (error == 0)
		workers->url_bytes += length;

	wb_mutex_unlock(workers->lock);
	if (error != 0) {
		free(entry.url);
		free(blob);
	}
	return error;
}

/* Lets go of the copy a URL names, when it is of the origin of window. */
static void
workers_url_drop(
	struct view_workers *workers,
	struct bind_window *window,
	const char *url)
{
	struct worker_url *entry;
	struct worker_blob *freed;

	/* Out of the table under the lock, freed outside it. */
	freed = NULL;
	wb_mutex_lock(workers->lock);

	entry = workers_url_find(workers, window, url);
	if (entry != NULL)
		freed = workers_url_remove(workers, entry);

	wb_mutex_unlock(workers->lock);
	free(freed);
}

/*
 * Appends the bytes and the type a URL names to the buffers (either may be
 * NULL), when it is of the origin of window.  Returns 0; ENOENT when none is;
 * or ENOMEM.
 */
static int
workers_url_get(
	struct view_workers *workers,
	struct bind_window *window,
	const char *url,
	struct wb_buffer *bytes,
	struct wb_buffer *type)
{
	struct worker_url *entry;
	struct worker_blob *blob;
	struct worker_blob *freed;
	int error;

	/* A reference keeps the Blob while it is copied outside the lock. */
	blob = NULL;
	wb_mutex_lock(workers->lock);

	entry = workers_url_find(workers, window, url);
	if (entry != NULL) {
		blob = entry->blob;
		blob->refs++;
	}

	wb_mutex_unlock(workers->lock);
	if (blob == NULL)
		return ENOENT;

	/* The copies, which no other thread waits for. */
	error = 0;
	if (bytes != NULL && blob->length != 0)
		error = wb_buffer_append(bytes, blob->data, blob->length);
	if (error == 0 && type != NULL && blob->type_length != 0)
		error = wb_buffer_append(type, blob->data + blob->length, blob->type_length);

	/* The reference back; the last one frees. */
	wb_mutex_lock(workers->lock);
	freed = worker_blob_unref(blob);
	wb_mutex_unlock(workers->lock);
	free(freed);
	return error;
}

/* Finds the entry of a URL that window's origin may name (the frames' lock held). */
static struct worker_url *
workers_url_find(
	struct view_workers *workers,
	struct bind_window *window,
	const char *url)
{
	struct worker_url *entry;
	const struct bind_origin *origin;
	size_t index;
	int differs;
	int same;

	origin = bind_window_origin(window);
	for (index = 0; index < workers->urls.count; index++) {
		entry = wb_vector_at(&workers->urls, index);
		differs = strcmp(entry->url, url);
		if (differs != 0)
			continue;
		same = bind_origin_same(origin, &entry->origin);
		if (same)
			return entry;
	}

	/* Succeeded: none is named. */
	return NULL;
}

/*
 * Takes an entry out of the table (the frames' lock held, or no other thread
 * left), the last one taking its place.  Returns the Blob to free, or NULL
 * when a copy of it is being read.
 */
static struct worker_blob *
workers_url_remove(
	struct view_workers *workers,
	struct worker_url *entry)
{
	struct worker_url *last;
	struct worker_blob *blob;

	blob = entry->blob;
	free(entry->url);
	workers->url_bytes -= blob->length;
	last = wb_vector_at(&workers->urls, workers->urls.count - 1U);
	if (entry != last)
		*entry = *last;
	workers->urls.count--;
	return worker_blob_unref(blob);
}

/* Lets go of a reference to a Blob (the frames' lock held): the Blob when it was the last, for the caller to free, else NULL. */
static struct worker_blob *
worker_blob_unref(
	struct worker_blob *blob)
{
	blob->refs--;
	if (blob->refs != 0)
		return NULL;

	/* Succeeded: no one reads it any more. */
	return blob;
}

/* Reserves a worker of a window: its number and the ends of its pair. */
static int
workers_open(
	struct view_workers *workers,
	struct bind_window *owner,
	uint64_t top,
	uint64_t *number,
	uint64_t *stay,
	uint64_t *move)
{
	struct view_worker *worker;
	int error;

	/* Without a loader a worker's thread has no client; a view that ends, or has its workers, takes no more. */
	wb_mutex_lock(workers->lock);

	if (workers->ending || workers_awake(workers) >= WORKERS_MAX || workers->view == NULL || view_loader(workers->view) == NULL) {
		wb_mutex_unlock(workers->lock);
		return EAGAIN;
	}

	/* The worker and its pair. */
	error = worker_create(workers, &worker);
	if (error == 0)
		error = view_ports_open(workers->ports, 0, &worker->stay, &worker->move);
	if (error == 0) {
		worker->number = (*workers->next_number)++;
		worker->owner_number = owner->number;
		worker->top = top;
		error = wb_vector_push(&workers->list, &worker);
		if (error != 0) {
			view_ports_close(workers->ports, worker->stay);
			view_ports_close(workers->ports, worker->move);
		}
	}
	if (error == 0) {
		*number = worker->number;
		*stay = worker->stay;
		*move = worker->move;
	} else {
		worker_free(worker);
	}

	wb_mutex_unlock(workers->lock);
	return error;
}

/*
 * Starts a reserved worker with its script (on the owner's thread).  Returns
 * 0 when it was taken (a thread that could not be made is told to the owner
 * by a note), ESRCH when the worker is gone or the view ends, or ENOMEM.
 */
static int
workers_start(
	struct view_workers *workers,
	struct bind_window *owner,
	uint64_t number,
	const struct bind_worker_script *script)
{
	struct worker_script copy;
	struct wb_buffer ancestors;
	int error;

	/* The script and the origins up the owner's way, copied before any lock: the owner is this thread's. */
	error = worker_script_copy(script, &copy);
	if (error != 0)
		return error;
	wb_buffer_init(&ancestors);
	error = page_window_ancestor_origins((struct page *)owner->host.context, owner, &ancestors);
	if (error == ENOENT)
		error = wb_buffer_append(&ancestors, "null\n", 5);

	/* The thread. */
	if (error == 0)
		error = workers_start_thread(workers, number, &copy, &ancestors);
	if (error != 0) {
		worker_script_release(&copy);
		wb_buffer_release(&ancestors);
		return error;
	}

	/* Succeeded: the worker has the copies. */
	return 0;
}

/*
 * Opens the worker's client, hands it the script and starts its thread.
 * The script and ancestors are the worker's when it returns 0, the caller's
 * otherwise.
 */
static int
workers_start_thread(
	struct view_workers *workers,
	uint64_t number,
	struct worker_script *script,
	struct wb_buffer *ancestors)
{
	struct view_worker *worker;
	struct net_loader_client *client;
	struct wb_thread thread;
	size_t stack;
	int error;

	/*
	 * The worker is only named to the client here: a view that ends may let an open worker go meanwhile, and a
	 * client with no request calls nothing.
	 */
	wb_mutex_lock(workers->lock);
	worker = workers_find(workers, number);
	wb_mutex_unlock(workers->lock);
	if (worker == NULL)
		return ESRCH;
	client = NULL;
	error = net_loader_client_open(view_loader(workers->view), worker_notify, worker, &client);

	/* The worker found again takes them; from then on it is not reaped until it was started. */
	wb_mutex_lock(workers->lock);

	worker = workers_find(workers, number);
	if (worker == NULL || worker->state != WORKER_OPEN || workers->ending) {
		wb_mutex_unlock(workers->lock);
		if (client != NULL)
			net_loader_client_close(client);
		return ESRCH;
	}
	wb_mutex_lock(&worker->lock);
	worker->script = *script;
	worker->ancestors = *ancestors;
	worker->client = client;
	worker->working = 1;
	wb_mutex_unlock(&worker->lock);
	worker->state = WORKER_STARTING;

	wb_mutex_unlock(workers->lock);

	/* The thread, with a script thread's stack, outside the lock. */
	stack = WB_SCRIPT_STACK_64;
	if (sizeof(void *) < 8U)
		stack = WB_SCRIPT_STACK_32;
#ifdef WORKER_TEST_FAIL_START
	/* A test build fails the start of every worker whose number this divides. */
	if (error == 0 && number % (WORKER_TEST_FAIL_START) == 0U)
		error = ENOMEM;
#endif
	if (error == 0)
		error = wb_thread_start("browser-worker", stack, worker_run, worker, &thread);
	if (error == 0) {
		/* Under the frames' lock too: once it is started and over, the page's thread may free it as soon as it has that lock. */
		wb_mutex_lock(workers->lock);
		wb_mutex_lock(&worker->lock);

		worker->thread = thread;
		worker->threaded = 1;
		worker->started = 1;
		wb_cond_signal(&worker->over);

		wb_mutex_unlock(&worker->lock);
		wb_mutex_unlock(workers->lock);
		return 0;
	}

	/* Without a thread: settled here, and the owner told that it failed. */
	wb_mutex_lock(workers->lock);

	wb_mutex_lock(&worker->lock);
	worker->failed = 1;
	wb_mutex_unlock(&worker->lock);
	worker_settle_ports(worker);
	wb_mutex_lock(&worker->lock);
	worker->started = 1;
	worker->finished = 1;
	wb_cond_signal(&worker->over);
	wb_mutex_unlock(&worker->lock);

	wb_mutex_unlock(workers->lock);
	view_frames_ring(workers->frames, NULL);

	/* Succeeded: the worker was taken, and ends. */
	return 0;
}

/* Ends a worker by its number (none: it ended already). */
static void
workers_terminate(
	struct view_workers *workers,
	uint64_t number)
{
	struct view_worker *worker;

	/* Under the lock. */
	wb_mutex_lock(workers->lock);

	worker = workers_find(workers, number);
	if (worker != NULL)
		worker_ask_end(worker, WORKER_END_ASKED);

	wb_mutex_unlock(workers->lock);
}

/* Ends the workers a window made. */
static void
workers_forget(
	struct view_workers *workers,
	const struct bind_window *owner)
{
	struct view_worker *worker;
	struct worker_url *entry;
	size_t index;

	/* Under the lock. */
	wb_mutex_lock(workers->lock);

	for (index = 0; index < workers->list.count; index++) {
		worker = *(struct view_worker **)wb_vector_at(&workers->list, index);
		if (worker->owner_number == owner->number)
			worker_ask_end(worker, WORKER_END_ASKED);
	}

	/* The object URLs the window made name nothing any more (the last entry takes the place of one removed). */
	index = 0;
	while (index < workers->urls.count) {
		entry = wb_vector_at(&workers->urls, index);
		if (entry->owner_number != owner->number) {
			index++;
			continue;
		}
		free(workers_url_remove(workers, entry));
	}

	wb_mutex_unlock(workers->lock);
}

/* Counts the workers that are not put away with their pages (the frames' lock held). */
static size_t
workers_awake(
	struct view_workers *workers)
{
	struct view_worker *worker;
	size_t index;
	size_t count;

	/* Each, under its lock. */
	count = 0;
	for (index = 0; index < workers->list.count; index++) {
		worker = *(struct view_worker **)wb_vector_at(&workers->list, index);
		wb_mutex_lock(&worker->lock);

		if (!worker->frozen)
			count++;

		wb_mutex_unlock(&worker->lock);
	}

	/* Succeeded: how many are awake. */
	return count;
}

/* Tells whether a worker sleeps with nothing on its way (the frames' lock and its own held). */
static int
worker_rests(
	struct view_worker *worker)
{
	/* One already put away is resting. */
	if (worker->frozen)
		return 1;

	/* Its script is not yet running, or it is at work, waits for a request or has a stream of events. */
	if (worker->state != WORKER_RUNNING || worker->working || worker->requests != 0 || worker->held)
		return 0;

	/* An audio worklet computes its context's sound, which a page put away does not keep. */
	if (worker->script.audio != NULL)
		return 0;

	/* Succeeded: nothing of it goes on, though messages may wait for it. */
	return 1;
}

/* Finds a worker by its number (the frames' lock held). */
static struct view_worker *
workers_find(
	struct view_workers *workers,
	uint64_t number)
{
	struct view_worker *worker;
	size_t index;

	/* The list is short. */
	for (index = 0; index < workers->list.count; index++) {
		worker = *(struct view_worker **)wb_vector_at(&workers->list, index);
		if (worker->number == number)
			return worker;
	}

	/* Reports that no such worker is kept. */
	return NULL;
}

/* Makes a worker's record, with its note and its locks. */
static int
worker_create(
	struct view_workers *workers,
	struct view_worker **worker)
{
	struct view_worker *made;
	int error;

	/* The record. */
	*worker = NULL;
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->workers = workers;
	made->state = WORKER_OPEN;
	made->due_ns = UINT64_MAX;
	wb_vector_init(&made->inbox, sizeof(struct worker_entry));
	bind_tape_init(&made->note);
	wb_buffer_init(&made->ancestors);

	/* Its lock and conditions, and the note its end tells. */
	error = wb_mutex_init(&made->lock);
	if (error == 0)
		error = wb_cond_init(&made->changed);
	if (error == 0)
		error = wb_cond_init(&made->over);
	if (error == 0)
		error = bind_tape_note(&made->note, BIND_NOTE_ENDED);
	if (error != 0) {
		worker_free(made);
		return error;
	}

	/* Succeeded: the record is empty. */
	*worker = made;
	return 0;
}

/* Copies the script a worker was given. */
static int
worker_script_copy(
	const struct bind_worker_script *script,
	struct worker_script *copy)
{
	/* The URL, the name, the type and the bytes. */
	memset(copy, 0, sizeof(*copy));
	copy->url = strdup(script->url);
	copy->name = strdup(script->name != NULL ? script->name : "");
	copy->mime = strdup(script->mime != NULL ? script->mime : "");
	if (copy->url == NULL || copy->name == NULL || copy->mime == NULL) {
		worker_script_release(copy);
		return ENOMEM;
	}
	if (script->length != 0) {
		copy->bytes = malloc(script->length);
		if (copy->bytes == NULL) {
			worker_script_release(copy);
			return ENOMEM;
		}
		memcpy(copy->bytes, script->bytes, script->length);
		copy->length = script->length;
	}

	/* Its maker's policies, when it takes them. */
	if (script->policies != NULL) {
		copy->policies = strdup(script->policies);
		if (copy->policies == NULL) {
			worker_script_release(copy);
			return ENOMEM;
		}
	}

	/* The header lines of its response, when it takes those. */
	if (script->headers != NULL) {
		copy->headers = strndup(script->headers, script->headers_length);
		if (copy->headers == NULL) {
			worker_script_release(copy);
			return ENOMEM;
		}
	}

	/* The rest, by value. */
	copy->origin = *script->origin;
	copy->insecure = script->insecure;
	copy->module = script->module;
	copy->credentials = script->credentials;

	/* An audio worklet's seat, which the copy holds too. */
	if (script->audio != NULL)
		copy->audio = webaudio_seat_keep(script->audio);

	/* Succeeded: the copy is the caller's. */
	return 0;
}

/* Lets go of a script's copy. */
static void
worker_script_release(
	struct worker_script *script)
{
	/* The URL, the name, the type and the bytes. */
	free(script->url);
	free(script->name);
	free(script->mime);
	free(script->bytes);
	free(script->policies);
	free(script->headers);
	webaudio_seat_release(script->audio);
	memset(script, 0, sizeof(*script));
}

/*
 * Asks a worker to end (the frames' lock held), without waiting.  A worker
 * with no thread yet is settled at once.  It may be asked any number of
 * times.
 */
static void
worker_ask_end(
	struct view_worker *worker,
	int how)
{
	uint32_t task;

	/* One that ended is left to be reaped; its client lasts till then. */
	if (worker->state == WORKER_ENDED)
		return;

	/*
	 * The mark, then the task under way: the thread begins a task before it looks at the mark under the same
	 * lock (worker_task_begin), so one of the two sees the other.
	 */
	wb_mutex_lock(&worker->lock);

	if (!worker->closing && how == WORKER_END_FAILED)
		worker->failed = 1;
	worker->closing = 1;
	WORKER_TEST_ASK_DELAY();
	if (worker->agent != NULL) {
		task = vm_agent_task_current(worker->agent);
		if (task != 0U)
			vm_agent_request_termination(worker->agent, task);
	}

	/* No request of the worker's is waited for from now on. */
	if (worker->client != NULL)
		net_loader_client_refuse_waits(worker->client);
	worker->rung = 1;
	wb_cond_signal(&worker->changed);

	wb_mutex_unlock(&worker->lock);

	/* A worker with no thread ends here. */
	if (worker->state != WORKER_OPEN)
		return;
	worker_settle_ports(worker);
	wb_mutex_lock(&worker->lock);
	worker->started = 1;
	worker->finished = 1;
	wb_cond_signal(&worker->over);
	wb_mutex_unlock(&worker->lock);
	view_frames_ring(worker->workers->frames, NULL);
}

/*
 * Settles a worker's message ports (the frames' lock held, all in one): the
 * owner is told that it ended or failed, past a full queue; the worker's
 * end is closed before its frame's ends are forgotten (one not claimed yet
 * is in transit); what waited in its inbox goes on to the ends' homes, none
 * of it dropped here.
 */
static void
worker_settle_ports(
	struct view_worker *worker)
{
	struct view_workers *workers;
	struct wb_vector taken;
	struct worker_entry *entry;
	size_t index;
	int failed;
	int what;

	/* Once. */
	if (worker->state == WORKER_ENDED)
		return;
	worker->state = WORKER_ENDED;
	workers = worker->workers;

	/* What waits in the inbox, taken. */
	wb_mutex_lock(&worker->lock);
	failed = worker->failed;
	taken = worker->inbox;
	wb_vector_init(&worker->inbox, sizeof(struct worker_entry));
	wb_mutex_unlock(&worker->lock);

	/* The note (made at the reservation: setting it allocates nothing), after every message the worker sent. */
	what = failed ? BIND_NOTE_FAILED : BIND_NOTE_ENDED;
	(void)bind_tape_note(&worker->note, what);
	view_ports_send_last(workers->ports, worker->move, &worker->note);
	bind_tape_init(&worker->note);
	view_ports_close(workers->ports, worker->move);
	view_ports_forget_frame(workers->ports, worker->number);

	/* What waited goes on. */
	for (index = 0; index < taken.count; index++) {
		entry = wb_vector_at(&taken, index);
		view_ports_resend(workers->ports, entry->id, entry->seq, &entry->tape);
	}
	wb_vector_release(&taken);
}

/* Joins a worker's thread and lets it go (on the page's thread, out of the list). */
static void
worker_reap(
	struct view_worker *worker)
{
	/* A worker without a thread is not joined. */
	if (worker->threaded)
		wb_thread_join(&worker->thread);

	/* What it left that is kept alive goes on on the view's client; then its own goes, and what is left. */
	if (worker->left.first != NULL)
		view_take_left(worker->workers->view, &worker->left);
	if (worker->client != NULL)
		net_loader_client_close(worker->client);
	worker->client = NULL;
	page_script_left_release(&worker->left);
	worker_free(worker);
}

/* Lets go of a worker's record. */
static void
worker_free(
	struct view_worker *worker)
{
	struct worker_entry *entry;
	size_t index;

	/* None made. */
	if (worker == NULL)
		return;

	/* Any message left, then its own. */
	for (index = 0; index < worker->inbox.count; index++) {
		entry = wb_vector_at(&worker->inbox, index);
		bind_tape_release(&entry->tape);
	}
	wb_vector_release(&worker->inbox);
	bind_tape_release(&worker->note);
	worker_script_release(&worker->script);
	wb_buffer_release(&worker->ancestors);
	wb_cond_destroy(&worker->over);
	wb_cond_destroy(&worker->changed);
	wb_mutex_destroy(&worker->lock);
	free(worker);
}

/* A worker's thread: makes its page, runs its script and its rounds until it ends, then takes itself down. */
static void
worker_run(
	void *argument)
{
	struct view_worker *worker;
	struct view_workers *workers;
	uint64_t deadline;
	int goes;
	int error;

	/* This thread is the worker's: its requests' client, no runner, and its heap's stack. */
	worker = argument;
	workers = worker->workers;
	worker->stack_base = PORTABLE_FRAME_ADDRESS();
	bind_set_thread_runner(NULL);
	page_set_thread_client(worker->client);
	worker_log(worker, "starts");

	/* The global, the script, then round after round. */
	error = worker_make_page(worker);
	if (error == 0) {
		worker_task_script(worker);
		deadline = 0;
		do {
			goes = worker_round(worker, &deadline);
		} while (goes);
	} else if (error != ECANCELED) {
		wb_mutex_lock(&worker->lock);
		worker->failed = 1;
		wb_mutex_unlock(&worker->lock);
	}

	/* The page first, whose own workers are ended (not waited for). */
	if (worker->page != NULL)
		page_destroy(worker->page);
	worker->page = NULL;

	/* Then its ports, its agent and its heap. */
	wb_mutex_lock(workers->lock);
	worker_settle_ports(worker);
	wb_mutex_unlock(workers->lock);
	worker_log(worker, worker->failed ? "failed" : "ends");
	wb_mutex_lock(&worker->lock);
	worker->agent = NULL;
	wb_mutex_unlock(&worker->lock);
	page_heap_destroy(worker->heap);
	worker->heap = NULL;

	/* Over: the page's thread joins it. */
	wb_mutex_lock(&worker->lock);
	worker->finished = 1;
	wb_cond_signal(&worker->over);
	wb_mutex_unlock(&worker->lock);
	view_frames_ring(workers->frames, NULL);
}

/*
 * Makes a worker's heap and page, the global of an empty document at its
 * script's URL with its owner's origin.  Returns 0, ECANCELED when the
 * worker was asked to end, or why it failed.
 */
static int
worker_make_page(
	struct view_worker *worker)
{
	struct page *page;
	uint64_t deadline;
	size_t limit;
	int begun;
	int goes;
	int error;

	/* The heap, with a limit of its own (an audio worklet's is smaller), whose agent terminate reaches. */
	limit = PAGE_WORKER_HEAP_LIMIT;
	if (worker->script.audio != NULL)
		limit = PAGE_WORKLET_HEAP_LIMIT;
	error = page_heap_create_limited(&worker->heap, worker->stack_base, limit, 1);
	if (error != 0)
		return error;
	wb_mutex_lock(&worker->lock);
	worker->agent = vm_heap_agent(worker->heap->heap);
	wb_mutex_unlock(&worker->lock);

	/* The page: its scripts' rounds end early when something waits, its own threads wake this one, and nothing is shown. */
	error = view_make_worker_page(worker->workers->view, worker->stack_base, worker->heap, &worker->page);
	if (error != 0)
		return error;
	page = worker->page;
	page_set_script_left(page, &worker->left);
	page_set_yield(page, worker_yield, worker);
	page_set_wake(page, worker_notify, worker);
	page_set_frames_presented(page, 0);

	/* The documents it stands in, its message ports and its workers. */
	error = wb_buffer_append(&page->embedder_origins, worker->ancestors.data, worker->ancestors.length);
	if (error != 0)
		return error;
	bind_window_set_remote(page->window, &worker_remote_calls, worker, 0, 0);
	error = bind_window_set_worker(page->window, &worker_own_calls, worker);
	if (error == 0)
		error = bind_window_set_embedder_origins(page->window, (const char *)page->embedder_origins.data, page->embedder_origins.length);
	if (error != 0)
		return error;

	/* Its clock starts, and its global is set up, in a task of its own. */
	worker->epoch_ns = wb_os_monotonic_ns();
	page_advance_time(page, 0.0);
	begun = worker_task_begin(worker);
	if (!begun)
		return ECANCELED;
	error = page_load_worker(page, worker->script.url, &worker->script.origin, worker->script.insecure);

	/*
	 * Its policies, before any of its code: a classic script's are those of its response, or else its maker's, carried.
	 * A module starts under its maker's, and takes its response's once its imports are loaded (page_run_worker_module).
	 */
	if (error == 0 && !worker->script.module && worker->script.headers != NULL)
		error = page_policy_install_worker(page->window, worker->script.headers, strlen(worker->script.headers), worker->script.url);
	else if (error == 0 && worker->script.policies != NULL)
		error = bind_csp_take(page->window, worker->script.policies);

	/* The global. */
	if (error == 0 && worker->script.audio != NULL)
		error = bind_worklet_scope(page->window, worker->move, worker->script.url, worker->script.audio);
	else if (error == 0)
		error = bind_worker_scope(page->window, worker->move, worker->script.name, worker->script.url, worker->script.module);
	vm_agent_task_end(worker->agent);
	if (error == VM_TERMINATED)
		return ECANCELED;
	if (error != 0)
		return error;

	/* An empty document has nothing to wait for; were it to, the worker's rounds bring it in. */
	deadline = 0;
	goes = 1;
	while (goes && (page->load_pending != 0 || page_load_waiting(page)))
		goes = worker_round(worker, &deadline);
	if (!goes)
		return ECANCELED;

	/* Succeeded: the global is ready for its script. */
	return 0;
}

/* Runs a worker's script, as a task, then lets the messages of its end come (also when the script threw). */
static void
worker_task_script(
	struct view_worker *worker)
{
	struct wb_units units;
	int begun;
	int loaded;
	int error;

	/* The script's text, without a byte order mark (a bad sequence is U+FFFD). */
	wb_units_init(&units);
	error = bind_worker_script_units(worker->script.bytes, worker->script.length, &units);
	if (error != 0) {
		wb_units_release(&units);
		worker_task_result(worker, error);
		return;
	}

	/* From now on it is running. */
	wb_mutex_lock(worker->workers->lock);
	wb_mutex_lock(&worker->lock);

	worker->working = 1;
	if (worker->state != WORKER_ENDED)
		worker->state = WORKER_RUNNING;

	wb_mutex_unlock(&worker->lock);
	wb_mutex_unlock(worker->workers->lock);

	/* The script, then the port. */
	begun = worker_task_begin(worker);
	if (!begun) {
		wb_units_release(&units);
		return;
	}
	/* A module runs even when its text is empty, as its type is looked at; a classic script that is empty does nothing. */
	error = 0;
	loaded = 1;
	if (worker->script.module)
		error = page_run_worker_module(worker->page, worker->script.url, units.data, units.length, worker->script.mime,
		    worker->script.credentials, worker->script.headers, &loaded);
	else if (units.length != 0)
		error = bind_run_script_external(worker->page->window, units.data, units.length, worker->script.url, 0, BIND_SCRIPT_BY_URL);
	worker_task_result(worker, error);

	/* A module that did not load ends the worker, which its owner hears as a failure (unless it asked for the end itself). */
	if (!loaded && error == 0) {
		wb_mutex_lock(&worker->lock);

		if (!worker->closing)
			worker->failed = 1;

		wb_mutex_unlock(&worker->lock);
	} else if (error != VM_TERMINATED) {
		error = bind_worker_open(worker->page->window);
		worker_task_result(worker, error);
	}
	vm_agent_task_end(worker->agent);
	wb_units_release(&units);
}

/* Begins a task of the worker's thread: 0 when the worker was asked to end, and nothing may run. */
static int
worker_task_begin(
	struct view_worker *worker)
{
	int closing;

	/*
	 * The task first, then the look: beginning a task clears an earlier request to end it, and a request for
	 * task 0 does nothing, so a look before would lose an end asked in between.
	 */
	vm_agent_task_begin(worker->agent);
	WORKER_TEST_DELAY();
	wb_mutex_lock(&worker->lock);
	closing = worker->closing;
	wb_mutex_unlock(&worker->lock);
	if (closing) {
		vm_agent_task_end(worker->agent);
		return 0;
	}

	/* Succeeded: the task is under way. */
	return 1;
}

/* Takes what a task's work came to: a script's throw or an end asked is no failure of the worker's, anything else is. */
static void
worker_task_result(
	struct view_worker *worker,
	int status)
{
	/* Done, or the script's own. */
	if (status == 0 || status == VM_THROWN || status == VM_TERMINATED)
		return;

	/* The worker cannot go on. */
	wb_mutex_lock(&worker->lock);
	worker->failed = 1;
	wb_mutex_unlock(&worker->lock);
}

/* Whether a worker's loop goes on: not asked to end, not failed and not closed by itself. */
static int
worker_goes_on(
	struct view_worker *worker)
{
	int stop;

	/* What another thread asked, and what its own tasks did. */
	wb_mutex_lock(&worker->lock);
	stop = worker->closing || worker->failed;
	wb_mutex_unlock(&worker->lock);
	if (stop || worker->self_closing)
		return 0;

	/* Succeeded: it goes on. */
	return 1;
}

/* One round of a worker's loop, from *deadline, which it sets to the next round's.  Whether the worker goes on. */
static int
worker_round(
	struct view_worker *worker,
	uint64_t *deadline)
{
	uint64_t due;
	int again;
	int goes;

	/* The wait for a message, news, the end or the next timer. */
	(void)worker_wait(worker, *deadline);
	goes = worker_goes_on(worker);
	if (!goes)
		return 0;

	/* The messages, the client's news, then the timers and images, each a task of its own. */
	worker_inbox(worker);
	goes = worker_goes_on(worker);
	if (goes)
		worker_task_dispatch(worker);
	goes = worker_goes_on(worker);
	if (goes)
		worker_task_timers(worker);
	again = 0;
	goes = worker_goes_on(worker);
	if (goes)
		again = worker_task_checkpoint(worker);

	/* The C code that pinned slots has returned. */
	vm_pin_round_end(worker->heap->heap);

	/* What a settle reads, and a little of the heap's work while there is time. */
	*deadline = worker_publish(worker);
	if (again)
		*deadline = 0;
	worker_idle(worker, *deadline);

	/* A collection in there may have found targets of a FinalizationRegistry dead, whose calls are due now. */
	due = worker_deadline(worker);
	if (due < *deadline)
		*deadline = worker_publish(worker);
	return worker_goes_on(worker);
}

/* Waits for a worker's work, at most until a time on the monotonic clock, and begins the round: whether it is to end. */
static int
worker_wait(
	struct view_worker *worker,
	uint64_t deadline)
{
	uint64_t now;
	uint64_t wait;
	int closing;

	/* The wait, under the lock. */
	wb_mutex_lock(&worker->lock);

	while (!worker->closing) {
		/* One put away waits for its page to be shown, whatever comes. */
		if (worker->frozen) {
			(void)wb_cond_wait_for(&worker->changed, &worker->lock, WORKER_WAIT_MAX);
			continue;
		}

		/* Work has come, or the next timer is due. */
		if (worker->rung)
			break;
		now = wb_os_monotonic_ns();
		if (deadline != UINT64_MAX && now >= deadline)
			break;
		wait = WORKER_WAIT_MAX;
		if (deadline != UINT64_MAX && (deadline - now + 999999ULL) / 1000000ULL < wait)
			wait = (deadline - now + 999999ULL) / 1000000ULL;
		(void)wb_cond_wait_for(&worker->changed, &worker->lock, (uint32_t)wait);
	}

	/* The round has begun: what comes from now on is for the next. */
	worker->rung = 0;
	worker->working = 1;
	closing = worker->closing;

	wb_mutex_unlock(&worker->lock);
	return closing;
}

/* Delivers the messages in a worker's inbox, for a bounded time; what is left goes back to its head in order. */
static void
worker_inbox(
	struct view_worker *worker)
{
	struct wb_vector taken;
	uint64_t started;
	size_t index;
	int timed;
	int goes;
	int delivered;
	int kept;

	/* All that waits, taken. */
	wb_mutex_lock(&worker->lock);
	taken = worker->inbox;
	wb_vector_init(&worker->inbox, sizeof(struct worker_entry));
	wb_mutex_unlock(&worker->lock);

	/* Each in order, until the time is up or the worker ends. */
	started = wb_os_monotonic_ns();
	timed = 1;
	index = 0;
	while (index < taken.count) {
		goes = worker_goes_on(worker);
		if (!goes || (timed && wb_os_monotonic_ns() - started >= WORKER_MESSAGES_NS)) {
			kept = worker_put_back(worker, &taken, index);
			if (kept)
				break;
			if (!goes) {
				worker_drop(worker, &taken, index);
				break;
			}

			/* No memory to keep them for the next round: they are all delivered now. */
			timed = 0;
		}
		delivered = worker_task_message(worker, wb_vector_at(&taken, index));
		if (delivered)
			index++;
	}
	wb_vector_release(&taken);
}

/*
 * Puts the messages from index from on back at the head of the inbox, before
 * those that came meanwhile, for the next round (or the end, which sends them
 * on): whether it did.
 */
static int
worker_put_back(
	struct view_worker *worker,
	struct wb_vector *taken,
	size_t from)
{
	struct wb_vector rest;
	size_t index;
	int error;

	/* The ones left, then the ones that came. */
	wb_vector_init(&rest, sizeof(struct worker_entry));
	wb_mutex_lock(&worker->lock);

	error = 0;
	for (index = from; error == 0 && index < taken->count; index++)
		error = wb_vector_push(&rest, wb_vector_at(taken, index));
	for (index = 0; error == 0 && index < worker->inbox.count; index++)
		error = wb_vector_push(&rest, wb_vector_at(&worker->inbox, index));
	if (error == 0) {
		wb_vector_release(&worker->inbox);
		worker->inbox = rest;
		worker->rung = 1;
	}

	wb_mutex_unlock(&worker->lock);
	if (error != 0) {
		wb_vector_release(&rest);
		return 0;
	}

	/* Succeeded: they wait again. */
	return 1;
}

/* Lets go of messages that cannot be kept for a worker that ends: the ports they carry are closed. */
static void
worker_drop(
	struct view_worker *worker,
	struct wb_vector *taken,
	size_t from)
{
	struct worker_entry *entry;
	size_t index;

	/* Each, under the registry's lock. */
	wb_mutex_lock(worker->workers->lock);

	for (index = from; index < taken->count; index++) {
		entry = wb_vector_at(taken, index);
		view_ports_drop_tape(worker->workers->ports, &entry->tape);
		bind_tape_release(&entry->tape);
	}

	wb_mutex_unlock(worker->workers->lock);
}

/* Delivers one message of a worker's inbox, as a task: whether it was (not, when the worker was asked to end). */
static int
worker_task_message(
	struct view_worker *worker,
	struct worker_entry *entry)
{
	struct view_workers *workers;
	struct bind_window *window;
	int begun;
	int error;

	/* The task, at the clock as it is. */
	page_advance_time(worker->page, worker_time(worker));
	begun = worker_task_begin(worker);
	if (!begun)
		return 0;

	/* The window the end is at home in; an end that moved on takes it along. */
	workers = worker->workers;
	wb_mutex_lock(workers->lock);

	window = view_ports_home(workers->ports, entry->id, worker->number, NULL, 0);
	if (window == NULL) {
		view_ports_resend(workers->ports, entry->id, entry->seq, &entry->tape);
		bind_tape_init(&entry->tape);
	}

	wb_mutex_unlock(workers->lock);
	if (window != NULL) {
		error = bind_port_deliver(window, entry->id, entry->seq, &entry->tape);
		worker_task_result(worker, error);
	}
	vm_agent_task_end(worker->agent);
	bind_tape_release(&entry->tape);
	return 1;
}

/* Runs the callbacks of a worker's requests, as one task, for a bounded time. */
static void
worker_task_dispatch(
	struct view_worker *worker)
{
	int reached;
	int begun;

	/* The news; the rest is the next round's. */
	begun = worker_task_begin(worker);
	if (!begun)
		return;
	page_advance_time(worker->page, worker_time(worker));
	reached = net_loader_client_dispatch_until(worker->client, wb_os_monotonic_ns() + WORKER_DISPATCH_NS);
	vm_agent_task_end(worker->agent);
	if (reached)
		worker_notify(worker);
}

/* Runs a worker's timers that are due, and its images' work, as one task. */
static void
worker_task_timers(
	struct view_worker *worker)
{
	int begun;
	int error;

	/* The task. */
	begun = worker_task_begin(worker);
	if (!begun)
		return;
	error = page_set_time(worker->page, worker_time(worker));
	if (error == 0)
		error = page_images_checkpoint(worker->page);
	worker_task_result(worker, error);

	/* The modules compiled for its scripts, each settled with its microtasks. */
	bind_wasm_process(worker->page);
	vm_agent_task_end(worker->agent);
}

/* Runs the page's checkpoint a script left owed, as a task: whether another is owed. */
static int
worker_task_checkpoint(
	struct view_worker *worker)
{
	int begun;
	int error;

	/* Nothing was left. */
	if (!worker->heap->owed)
		return 0;

	/* The task. */
	worker->heap->owed = 0;
	begun = worker_task_begin(worker);
	if (!begun)
		return 0;
	page_advance_time(worker->page, worker_time(worker));
	error = page_checkpoint(worker->page);
	worker_task_result(worker, error);
	vm_agent_task_end(worker->agent);
	return worker->heap->owed != 0;
}

/* Ends a worker's round: what a settle reads, and a settle that waited looks again.  Returns when the next round is due. */
static uint64_t
worker_publish(
	struct view_worker *worker)
{
	uint64_t deadline;
	size_t requests;
	int preparing;
	int compiling;
	int held;
	int watched;

	/* A worker lays nothing out, so the fonts' ready is looked at here (its next turn settles it). */
	page_fonts_check(worker->page);

	/* The next timer, and the requests and scripts on their way. */
	deadline = worker_deadline(worker);
	requests = net_loader_client_pending(worker->client);
	preparing = page_scripts_preparing(worker->page);
	if (preparing)
		requests++;

	/* So is a module that compiles. */
	compiling = bind_wasm_busy(worker->page);
	if (compiling)
		requests++;
	held = bind_windows_event_sources(worker->page->window, worker->page->windows);

	/* Under the lock, then the settle looks again. */
	wb_mutex_lock(&worker->lock);

	worker->working = 0;
	worker->due_ns = deadline;
	worker->requests = requests;
	worker->held = held;
	watched = worker->watched;
	worker->watched = 0;

	wb_mutex_unlock(&worker->lock);
	if (watched)
		view_frames_ring(worker->workers->frames, NULL);
	return deadline;
}

/* When a worker's next timer, image or prepared script is due on the monotonic clock (UINT64_MAX: none). */
static uint64_t
worker_deadline(
	struct view_worker *worker)
{
	double due;
	double wait;
	uint64_t now;
	int ready;
	int timer;

	/* Work due now. */
	now = wb_os_monotonic_ns();
	ready = page_images_ready(worker->page);
	if (ready)
		return now;
	ready = page_scripts_prepared_ready(worker->page);
	if (ready)
		return now;

	/* The page's next timer. */
	timer = page_next_timer(worker->page, &due);
	if (!timer || worker->self_closing)
		return UINT64_MAX;
	wait = due - worker_time(worker);
	if (wait <= 0.0)
		return now;
	if (wait > 3600000.0)
		wait = 3600000.0;
	return now + (uint64_t)(wait * 1000000.0);
}

/* A worker's clock, in milliseconds since its page was made. */
static double
worker_time(
	const struct view_worker *worker)
{
	uint64_t elapsed;

	/* To a tenth of a millisecond. */
	elapsed = wb_os_monotonic_ns() - worker->epoch_ns;
	return (double)(elapsed / 100000U) / 10.0;
}

/* While a worker would sleep with time to spare, sweeps its heap a slice at a time, and then lets it collect. */
static void
worker_idle(
	struct view_worker *worker,
	uint64_t deadline)
{
	uint64_t now;
	int64_t wait_us;
	size_t before;
	size_t left;
	int rung;

	/* Slice after slice, until something waits or a timer is near. */
	before = SIZE_MAX;
	for (;;) {
		wb_mutex_lock(&worker->lock);
		rung = worker->rung;
		wb_mutex_unlock(&worker->lock);
		now = wb_os_monotonic_ns();
		if (rung || (deadline != UINT64_MAX && deadline <= now + WORKER_IDLE_NEAR_NS))
			return;
		left = vm_heap_idle_sweep(worker->heap->heap, WORKER_SWEEP_US);
		if (left == 0)
			break;
		if (left >= before)
			return;
		before = left;
	}

	/* A collection soon due runs while nothing waits for it. */
	wait_us = -1;
	if (deadline != UINT64_MAX)
		wait_us = (int64_t)((deadline - now) / 1000U);
	(void)vm_heap_idle_collect(worker->heap->heap, wait_us);
}

/* A worker's client has news, or a thread of its page is done with some work: the worker's thread wakes. */
static void
worker_notify(
	void *context)
{
	struct view_worker *worker;

	/* Rung under the lock. */
	worker = context;
	wb_mutex_lock(&worker->lock);
	worker->rung = 1;
	wb_cond_signal(&worker->changed);
	wb_mutex_unlock(&worker->lock);
}

/* Whether a worker's round of timers is to end early: something waits for it, or it is asked to end. */
static int
worker_yield(
	void *context)
{
	struct view_worker *worker;
	int yields;

	/* Under the lock. */
	worker = context;
	wb_mutex_lock(&worker->lock);
	yields = worker->rung || worker->closing;
	wb_mutex_unlock(&worker->lock);
	return yields;
}

/* Says on standard error what became of a worker, when the environment asks (BROWSER_WORKER_LOG=1). */
static void
worker_log(
	const struct view_worker *worker,
	const char *what)
{
	const char *value;

	/* Only when asked. */
	value = getenv("BROWSER_WORKER_LOG");
	if (value == NULL || strcmp(value, "1") != 0)
		return;
	fprintf(stderr, "worker %llu %.100s %s\n", (unsigned long long)worker->number, worker->script.url, what);
}

#ifdef WORKER_TEST_DELAY_US
/* Sleeps for the test build's delay. */
static void
worker_test_delay(
	long microseconds)
{
	struct timespec wait;

	/* The delay. */
	wait.tv_sec = 0;
	wait.tv_nsec = microseconds * 1000L;
	(void)nanosleep(&wait, NULL);
}
#endif

/* A worker has no other window to post to: the ports the message carried are closed. */
static int
worker_post(
	void *context,
	struct bind_window *from,
	int kind,
	uint64_t frame,
	struct bind_tape *tape,
	const char *target_origin,
	const char *origin)
{
	struct view_worker *worker;

	UNUSED_PARAMETER(from);
	UNUSED_PARAMETER(kind);
	UNUSED_PARAMETER(frame);
	UNUSED_PARAMETER(target_origin);
	UNUSED_PARAMETER(origin);

	/* Under the registry's lock. */
	worker = context;
	wb_mutex_lock(worker->workers->lock);
	view_ports_drop_tape(worker->workers->ports, tape);
	wb_mutex_unlock(worker->workers->lock);
	bind_tape_release(tape);
	return 0;
}

/* A worker navigates no window. */
static int
worker_navigate(
	void *context,
	struct bind_window *from,
	int kind,
	uint64_t frame,
	const char *url,
	int replace)
{
	UNUSED_PARAMETER(context);
	UNUSED_PARAMETER(from);
	UNUSED_PARAMETER(kind);
	UNUSED_PARAMETER(frame);
	UNUSED_PARAMETER(url);
	UNUSED_PARAMETER(replace);
	return 0;
}

/* A worker knows nothing of other windows. */
static int
worker_info(
	void *context,
	int kind,
	uint64_t frame,
	int what)
{
	UNUSED_PARAMETER(context);
	UNUSED_PARAMETER(kind);
	UNUSED_PARAMETER(frame);
	UNUSED_PARAMETER(what);
	return 0;
}

/* No element of a worker's shows a frame of another agent. */
static uint64_t
worker_frame(
	void *context,
	const struct dom_element *element)
{
	UNUSED_PARAMETER(context);
	UNUSED_PARAMETER(element);
	return 0;
}

/* port_open of a worker's window. */
static int
worker_port_open(
	void *context,
	uint64_t reserve,
	uint64_t *stay,
	uint64_t *move)
{
	struct view_worker *worker;
	int error;

	/* The view's registry, under its lock. */
	worker = context;
	wb_mutex_lock(worker->workers->lock);
	error = view_ports_open(worker->workers->ports, reserve, stay, move);
	wb_mutex_unlock(worker->workers->lock);
	return error;
}

/* port_send of a worker's window. */
static int
worker_port_send(
	void *context,
	uint64_t id,
	struct bind_tape *tape)
{
	struct view_worker *worker;
	int error;

	/* The view's registry, under its lock. */
	worker = context;
	wb_mutex_lock(worker->workers->lock);
	error = view_ports_send(worker->workers->ports, id, tape);
	wb_mutex_unlock(worker->workers->lock);
	return error;
}

/* port_requeue of a worker's window. */
static int
worker_port_requeue(
	void *context,
	uint64_t id,
	int64_t seq,
	struct bind_tape *tape)
{
	struct view_worker *worker;
	int error;

	/* The view's registry, under its lock. */
	worker = context;
	wb_mutex_lock(worker->workers->lock);
	error = view_ports_requeue(worker->workers->ports, id, seq, tape);
	wb_mutex_unlock(worker->workers->lock);
	return error;
}

/* port_move of a worker's window. */
static int
worker_port_move(
	void *context,
	uint64_t id,
	int64_t next)
{
	struct view_worker *worker;
	int error;

	/* The view's registry, under its lock. */
	worker = context;
	wb_mutex_lock(worker->workers->lock);
	error = view_ports_move(worker->workers->ports, id, next);
	wb_mutex_unlock(worker->workers->lock);
	return error;
}

/* port_claim of a worker's window: at home in the worker, whose number is its frame's. */
static int
worker_port_claim(
	void *context,
	struct bind_window *window,
	uint64_t id,
	int64_t *next)
{
	struct view_worker *worker;
	int error;

	/* The view's registry, under its lock. */
	worker = context;
	wb_mutex_lock(worker->workers->lock);
	error = view_ports_claim(worker->workers->ports, id, window, worker->number, NULL, next);
	wb_mutex_unlock(worker->workers->lock);
	return error;
}

/* port_close of a worker's window. */
static void
worker_port_close(
	void *context,
	uint64_t id)
{
	struct view_worker *worker;

	/* The view's registry, under its lock. */
	worker = context;
	wb_mutex_lock(worker->workers->lock);
	view_ports_close(worker->workers->ports, id);
	wb_mutex_unlock(worker->workers->lock);
}

/* port_forget of a worker's window. */
static void
worker_port_forget(
	void *context,
	struct bind_window *window)
{
	struct view_worker *worker;

	/* The view's registry, under its lock. */
	worker = context;
	wb_mutex_lock(worker->workers->lock);
	view_ports_forget_window(worker->workers->ports, window);
	wb_mutex_unlock(worker->workers->lock);
}
