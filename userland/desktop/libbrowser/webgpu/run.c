/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A run of WebGPU (run.h) and its two threads.
 *
 * The page's thread queues the chunks of commands the client hands on, and
 * takes the replies.  The exec thread ("webgpu") runs the commands through the
 * device layer on the session, records and sends the GPU's work and answers
 * what waits for it; only it touches the session, the objects and the Vulkan
 * device.  The wait thread ("webgpu-wait") waits for the fences of the batches
 * sent, in their order, and tells the exec thread how far they are over, or
 * that the GPU stopped answering.
 *
 * Locks: the run's lock guards the queue, the replies and what the threads
 * tell each other; the wake lock guards the wake function, and only it is held
 * while that is called; the lock of the closed runs guards their list.  No two
 * are held at once, and none while Vulkan is called.
 *
 * The wait thread waits for a batch's fence without a lock.  So the exec thread
 * asks, before it resets a fence, that the wait thread is past that batch
 * (run_fence_free).
 */

#include "webgpu/run-internal.h"

#include "base/job.h"
#include "base/thread.h"
#include "gpu/session.h"
#include "webgpu/client.h"
#include "webgpu/command.h"
#include "webgpu/session.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The bytes of commands that may be queued before the page waits, and down to where. */
#define RUN_QUEUED_MOST		((uint64_t)256U * 1024U * 1024U)
#define RUN_QUEUED_LOW		((uint64_t)128U * 1024U * 1024U)

/* The chunks run between two looks at the completions and the replies. */
#define RUN_CHUNKS_BETWEEN	8U

/* The waits of the wait thread: slices of a second, for the longest wait of a run together. */
#define RUN_SLICE		((uint64_t)1000000000U)
#define RUN_SLICES		(WEBGPU_RUN_WAIT_MOST / 1000U)

/*
 * One run.  The run of the Vulkan parts is its first member, so that a pointer
 * to it is a pointer to the whole.  The page frees it once its threads ended
 * (webgpu_run_collect).
 */
struct run_loop {
	struct webgpu_run run;

	/* How it was opened, and its place among the process's sessions. */
	char *origin;
	struct gpu_share *share;
	int force;
	struct gpu_session_place place;

	/* The exec thread's alone. */
	struct webgpu_session session;
	uint8_t opened;			/* the GPU was asked for */
	uint8_t lost;			/* the session was told of the loss */
	uint8_t blamed;			/* the site was blamed for it */
	uint8_t broken_told;		/* the page was told the session is broken */
	uint8_t answered;		/* replies wait and the page was not woken for them */

	/* The page's alone. */
	struct webgpu_client client;
	uint8_t closed;			/* the run is closing: a flush waits for no room */

	/* Guarded by lock. */
	struct wb_mutex lock;
	struct wb_cond changed;		/* broadcast at every change below */
	struct webgpu_chunk *first, *last;	/* the commands not taken yet */
	uint64_t queued;		/* the bytes of the chunks not run yet */
	uint64_t queued_most;
	struct webgpu_object *orphans;	/* handles whose release could not be queued */
	struct wb_vector replies;	/* struct webgpu_reply: not taken by the page yet */
	uint64_t sent;			/* the last batch the wait thread was told of */
	uint64_t waited;		/* the wait thread is done with the fences up to here */
	uint64_t completed;		/* the last batch it saw over */
	uint8_t news;			/* something the exec thread has not looked at */
	uint8_t failed;			/* the client failed */
	uint8_t broken;			/* the client is to be broken */
	uint8_t closing;		/* the page closed the run */
	uint8_t stopping;		/* the wait thread is to end */
	uint8_t waiter_over;		/* the wait thread has ended */
	uint8_t hung;			/* the GPU stopped answering */
	uint8_t down;			/* the run is lost or ending: the page does not wait */

	/* Guarded by wake_lock. */
	struct wb_mutex wake_lock;
	void (*wake)(void *context);
	void *context;

	struct wb_thread exec;
	struct wb_thread waiter;

	/* Guarded by run_closed_lock. */
	struct run_loop *next;
	uint8_t ended;			/* the exec thread is done */
};

/* The closed runs that are not freed yet, and their lock. */
static struct wb_static_mutex run_closed_lock = WB_STATIC_MUTEX_INIT;
static struct run_loop *run_closed;

static int run_start(struct run_loop *loop);
static size_t run_stack(void);
static void run_execute(void *argument);
static void run_commands(struct run_loop *loop, struct webgpu_chunk *chunks);
static void run_open_device(struct run_loop *loop);
static void run_orphans(struct webgpu_object *orphans);
static void run_settle(struct run_loop *loop);
static void run_send(struct run_loop *loop);
static void run_answer(struct run_loop *loop);
static void run_end(struct run_loop *loop);
static void run_watch(void *argument);
static VkResult run_fence_wait(VkDevice device, VkFence fence);
static void run_fence_free(struct webgpu_run *run, uint64_t serial);
static int run_reply(void *context, const struct webgpu_reply *reply);
static void run_flush(void *context, struct webgpu_chunk *chunks, int failed);
static void run_keep(struct run_loop *loop, struct webgpu_object *orphans);
static void run_free(struct run_loop *loop);

/*
 * Opens a run for a site: its place among the process's sessions, and its
 * threads.  The GPU is opened by the exec thread at the first command.
 */
int
webgpu_run_open(
	const struct webgpu_run_options *options,
	void (*wake)(void *context),
	void *context,
	struct webgpu_run **run)
{
	struct run_loop *loop;
	size_t length;
	int error;

	/* The closed runs that ended go first. */
	webgpu_run_collect(0);
	*run = NULL;

	/* The list of closed runs must be usable before a run can be closed. */
	error = wb_static_mutex_lock(&run_closed_lock);
	if (error != 0)
		return ENOMEM;
	wb_static_mutex_unlock(&run_closed_lock);

	/* The run, with a copy of its site. */
	loop = calloc(1U, sizeof(*loop));
	if (loop == NULL)
		return ENOMEM;
	length = strlen(options->origin) + 1U;
	loop->origin = malloc(length);
	if (loop->origin == NULL) {
		free(loop);
		return ENOMEM;
	}
	memcpy(loop->origin, options->origin, length);
	loop->share = options->share;
	loop->force = options->force;
	loop->wake = wake;
	loop->context = context;

	/* One of the process's sessions. */
	error = gpu_session_take(loop->origin, &loop->place);
	if (error != 0) {
		free(loop->origin);
		free(loop);
		return error;
	}

	/* The two sides of the device layer, and the threads. */
	webgpu_session_init(&loop->session, &webgpu_run_backend, &loop->run, run_reply, loop);
	webgpu_client_init(&loop->client, run_flush, loop);
	wb_vector_init(&loop->replies, sizeof(struct webgpu_reply));
	error = run_start(loop);
	if (error != 0) {
		webgpu_client_finish(&loop->client);
		webgpu_session_release(&loop->session);
		gpu_session_give(&loop->place);
		run_free(loop);
		return ENOMEM;
	}

	/* Succeeded: the run takes commands. */
	*run = &loop->run;
	return 0;
}

/*
 * The page's side of a run.
 */
struct webgpu_client *
webgpu_run_client(
	struct webgpu_run *run)
{
	struct run_loop *loop;

	/* The run is the first member of its loop. */
	loop = (struct run_loop *)run;
	return &loop->client;
}

/*
 * Gives the replies that wait to the client, and breaks it when the session
 * could not answer.
 */
void
webgpu_run_replies(
	struct webgpu_run *run)
{
	struct run_loop *loop;
	struct wb_vector replies;
	struct webgpu_reply *reply;
	size_t index;
	int broken;
	int error;

	/* Takes the whole list. */
	loop = (struct run_loop *)run;
	wb_mutex_lock(&loop->lock);
	replies = loop->replies;
	wb_vector_init(&loop->replies, sizeof(struct webgpu_reply));
	broken = loop->broken;
	wb_mutex_unlock(&loop->lock);

	/* Each in turn; one that does not fit breaks the client. */
	for (index = 0; index < replies.count; index++) {
		reply = wb_vector_at(&replies, index);
		error = webgpu_client_receive(&loop->client, reply);
		if (error != 0) {
			free(reply->text);
			free(reply->data);
		}
	}
	wb_vector_release(&replies);

	/* What waits is settled by the client itself. */
	if (broken)
		webgpu_client_break(&loop->client);
}

/*
 * Closes a run without waiting: what is queued is still run, and the exec
 * thread ends by itself.
 */
void
webgpu_run_close(
	struct webgpu_run *run)
{
	struct run_loop *loop;
	struct webgpu_object *orphans;

	/* The page is not woken any more, and waits for nothing. */
	loop = (struct run_loop *)run;
	loop->closed = 1U;
	wb_mutex_lock(&loop->wake_lock);
	loop->wake = NULL;
	wb_mutex_unlock(&loop->wake_lock);

	/* Everything queued goes to the exec thread, then the end. */
	webgpu_client_flush(&loop->client);
	orphans = webgpu_client_orphans(&loop->client);
	wb_mutex_lock(&loop->lock);
	run_keep(loop, orphans);
	loop->closing = 1U;
	loop->news = 1U;
	wb_cond_broadcast(&loop->changed);
	wb_mutex_unlock(&loop->lock);

	/* The page's side goes now. */
	webgpu_client_finish(&loop->client);

	/* The rest goes once the threads end. */
	(void)wb_static_mutex_lock(&run_closed_lock);
	loop->next = run_closed;
	run_closed = loop;
	wb_static_mutex_unlock(&run_closed_lock);
}

/*
 * Frees the closed runs whose exec threads are done; with wait, every closed
 * run, once its thread is done.
 */
void
webgpu_run_collect(
	int wait)
{
	struct run_loop **link;
	struct run_loop *loop;
	struct run_loop *taken;
	int error;

	/* Takes them off the list; none was ever closed without the lock. */
	error = wb_static_mutex_lock(&run_closed_lock);
	if (error != 0)
		return;
	taken = NULL;
	link = &run_closed;
	while (*link != NULL) {
		loop = *link;
		if (!wait && !loop->ended) {
			link = &loop->next;
			continue;
		}
		*link = loop->next;
		loop->next = taken;
		taken = loop;
	}
	wb_static_mutex_unlock(&run_closed_lock);

	/* Joins and frees each. */
	while (taken != NULL) {
		loop = taken;
		taken = loop->next;
		wb_thread_join(&loop->exec);
		run_free(loop);
	}
}

/*
 * The most bytes of commands that waited at once in a run.
 */
uint64_t
webgpu_run_queued_most(
	struct webgpu_run *run)
{
	struct run_loop *loop;
	uint64_t most;

	/* Read under the queue's lock. */
	loop = (struct run_loop *)run;
	wb_mutex_lock(&loop->lock);
	most = loop->queued_most;
	wb_mutex_unlock(&loop->lock);

	/* The most there was. */
	return most;
}

/* Makes the locks and the two threads of a run; on a failure run_free undoes what was made. */
static int
run_start(
	struct run_loop *loop)
{
	int error;

	/* The locks and the condition. */
	error = wb_mutex_init(&loop->lock);
	if (error != 0)
		return error;
	error = wb_mutex_init(&loop->wake_lock);
	if (error != 0)
		return error;
	error = wb_cond_init(&loop->changed);
	if (error != 0)
		return error;

	/* The wait thread, which idles until something is sent. */
	error = wb_thread_start("webgpu-wait", run_stack(), run_watch, loop, &loop->waiter);
	if (error != 0)
		return error;

	/* The exec thread; without it the wait thread ends again. */
	error = wb_thread_start("webgpu", run_stack(), run_execute, loop, &loop->exec);
	if (error != 0) {
		wb_mutex_lock(&loop->lock);
		loop->stopping = 1U;
		wb_cond_broadcast(&loop->changed);
		wb_mutex_unlock(&loop->lock);
		wb_thread_join(&loop->waiter);
		return error;
	}

	/* Succeeded: both threads run. */
	return 0;
}

/* The stack of a run's threads, as a parse thread's. */
static size_t
run_stack(
	void)
{
	/* Less where the address space is small. */
	if (sizeof(void *) < 8U)
		return WB_JOB_STACK_32;

	/* A 64-bit one. */
	return WB_JOB_STACK_64;
}

/* The exec thread: runs what is queued until the page closed the run and nothing is left. */
static void
run_execute(
	void *argument)
{
	struct run_loop *loop;
	struct webgpu_chunk *chunks;
	struct webgpu_object *orphans;
	int failed;
	int last;

	/* One round per change: take what is queued, run it, send the GPU's work and answer. */
	loop = argument;
	last = 0;
	while (!last) {
		wb_mutex_lock(&loop->lock);
		while (!loop->news && !loop->closing)
			wb_cond_wait(&loop->changed, &loop->lock);
		loop->news = 0U;
		chunks = loop->first;
		loop->first = NULL;
		loop->last = NULL;
		orphans = loop->orphans;
		loop->orphans = NULL;
		failed = loop->failed;

		/* After the close nothing more is queued, so a round with nothing is the last. */
		if (loop->closing && chunks == NULL)
			last = 1;
		wb_mutex_unlock(&loop->lock);

		run_commands(loop, chunks);

		/* A client out of memory ends the session; its handles go after every command. */
		if (failed)
			webgpu_session_lose(&loop->session, "out of memory");
		run_orphans(orphans);

		run_settle(loop);
		run_send(loop);
		run_settle(loop);
		run_answer(loop);
	}

	run_end(loop);
}

/* Runs a list of chunks in order, looking at the completions now and then. */
static void
run_commands(
	struct run_loop *loop,
	struct webgpu_chunk *chunks)
{
	struct webgpu_chunk *next;
	uint64_t weight;
	uint32_t count;

	/* Each chunk in turn. */
	for (count = 0U; chunks != NULL; chunks = next) {
		next = chunks->next;
		weight = chunks->weight;

		/* The GPU is opened at the first command. */
		if (!loop->opened)
			run_open_device(loop);
		webgpu_dispatch(&loop->session, chunks);

		/* The page may be waiting for room. */
		wb_mutex_lock(&loop->lock);
		loop->queued -= weight;
		wb_cond_broadcast(&loop->changed);
		wb_mutex_unlock(&loop->lock);

		/* A long queue answers as it goes. */
		count++;
		if (count % RUN_CHUNKS_BETWEEN == 0U) {
			run_settle(loop);
			run_answer(loop);
		}
	}
}

/* Opens the GPU of the run, and tells the session what it offers; without one the session is lost. */
static void
run_open_device(
	struct run_loop *loop)
{
	struct webgpu_run_options options;
	int error;

	/* Asked for once. */
	loop->opened = 1U;
	memset(&options, 0, sizeof(options));
	options.share = loop->share;
	options.origin = loop->origin;
	options.force = loop->force;

	/* A page gets no adapter from a session that is lost; no site is to blame. */
	error = webgpu_run_device_open(&options, &loop->run);
	if (error != 0) {
		loop->lost = 1U;
		webgpu_session_lose(&loop->session, "no GPU can serve");
		return;
	}

	/* The fences are reset only once the wait thread is past them. */
	loop->run.before_reset = run_fence_free;
	loop->session.features = loop->run.features;
	loop->session.limits = loop->run.offered;
}

/* Releases the handles whose release could not be queued. */
static void
run_orphans(
	struct webgpu_object *orphans)
{
	struct webgpu_object *next;

	/* Each in turn. */
	for (; orphans != NULL; orphans = next) {
		next = orphans->orphan_next;
		webgpu_object_release(orphans);
	}
}

/*
 * Looks at what changed: tells the wait thread what was sent, takes the batches
 * over as such, answers what waited for them, and tells the session of a loss.
 */
static void
run_settle(
	struct run_loop *loop)
{
	struct webgpu_run *run;
	uint64_t completed;
	int hung;

	/* What was sent, and what the wait thread saw. */
	run = &loop->run;
	wb_mutex_lock(&loop->lock);
	if (run->submitted > loop->sent) {
		loop->sent = run->submitted;
		wb_cond_broadcast(&loop->changed);
	}
	completed = loop->completed;
	hung = loop->hung;
	wb_mutex_unlock(&loop->lock);

	/* A GPU that stopped answering loses the run. */
	if (hung) {
		run->gpu_fault = 1U;
		webgpu_run_lose(run);
	}

	/* What the batches over used comes back. */
	if (run->device != VK_NULL_HANDLE)
		webgpu_run_finished(run, completed);

	/* A lost GPU, or a session that cannot answer, loses every device once. */
	if (!loop->lost && (run->lost || loop->session.lost || loop->session.broken)) {
		loop->lost = 1U;
		if (run->device != VK_NULL_HANDLE)
			webgpu_run_lose(run);
		webgpu_session_lose(&loop->session, "the GPU was lost");

		/* The page need not wait any more. */
		wb_mutex_lock(&loop->lock);
		loop->down = 1U;
		wb_cond_broadcast(&loop->changed);
		wb_mutex_unlock(&loop->lock);
	}

	/* The site is blamed for a loss of the GPU's, not for want of memory. */
	if (run->gpu_fault && !loop->blamed) {
		loop->blamed = 1U;
		gpu_session_blame(loop->origin);
	}

	/* What waited for the batches over is answered. */
	webgpu_session_complete(&loop->session, run->completed);

	/* A reply that could not be made is settled by the page itself. */
	if (loop->session.broken && !loop->broken_told) {
		loop->broken_told = 1U;
		loop->answered = 1U;
		wb_mutex_lock(&loop->lock);
		loop->broken = 1U;
		wb_mutex_unlock(&loop->lock);
	}
}

/* Sends the batch being recorded, so that the GPU does its work. */
static void
run_send(
	struct run_loop *loop)
{
	struct webgpu_run *run;
	VkCommandBuffer command;

	/* Nothing to send without a GPU. */
	run = &loop->run;
	if (run->device == VK_NULL_HANDLE || run->lost)
		return;

	/* With nothing in flight, what waits for the batch being recorded would wait for ever. */
	if (!run->open && run->retired.count > 0 && run->submitted == run->completed)
		(void)webgpu_run_record(run, &command);

	/* A failure loses the run, which the next look sees. */
	if (run->open)
		(void)webgpu_run_send(run);
}

/* Wakes the page when replies wait for it. */
static void
run_answer(
	struct run_loop *loop)
{
	/* Nothing new to tell. */
	if (!loop->answered)
		return;
	loop->answered = 0U;

	/* The page clears the function when it closes the run. */
	wb_mutex_lock(&loop->wake_lock);
	if (loop->wake != NULL)
		loop->wake(loop->context);
	wb_mutex_unlock(&loop->wake_lock);
}

/* Ends the exec thread: drops what waits, stops the wait thread, closes the GPU and gives the place back. */
static void
run_end(
	struct run_loop *loop)
{
	/* What waits lets go of its objects. */
	webgpu_session_release(&loop->session);

	/* The wait thread is done with the fences before they go. */
	wb_mutex_lock(&loop->lock);
	loop->stopping = 1U;
	loop->down = 1U;
	wb_cond_broadcast(&loop->changed);
	wb_mutex_unlock(&loop->lock);
	wb_thread_join(&loop->waiter);

	/* What is left on the GPU, and the GPU. */
	if (loop->run.device != VK_NULL_HANDLE) {
		webgpu_run_buffers_close(&loop->run);
		webgpu_run_device_close(&loop->run);
	}

	/* The place, and the run may be collected. */
	gpu_session_give(&loop->place);
	(void)wb_static_mutex_lock(&run_closed_lock);
	loop->ended = 1U;
	wb_static_mutex_unlock(&run_closed_lock);
}

/* The wait thread: waits for the fences of the batches sent, in order. */
static void
run_watch(
	void *argument)
{
	struct run_loop *loop;
	VkDevice device;
	VkFence fence;
	VkResult result;
	uint64_t serial;

	/* One batch at a time, until it is told to end and none is left. */
	loop = argument;
	wb_mutex_lock(&loop->lock);
	for (;;) {
		while (loop->waited >= loop->sent && !loop->stopping)
			wb_cond_wait(&loop->changed, &loop->lock);
		if (loop->waited >= loop->sent)
			break;

		/* The slot's fence stays until the exec thread sees this thread past the batch. */
		serial = loop->waited + 1U;
		device = loop->run.device;
		fence = loop->run.batches[serial % WEBGPU_RUN_SLOTS].fence;
		wb_mutex_unlock(&loop->lock);
		result = run_fence_wait(device, fence);
		wb_mutex_lock(&loop->lock);

		/* Tells how far the work is, or that the GPU stopped answering. */
		loop->waited = serial;
		loop->news = 1U;
		if (result == VK_SUCCESS) {
			loop->completed = serial;
		} else {
			loop->hung = 1U;
		}
		wb_cond_broadcast(&loop->changed);

		/* Nothing after a GPU that stopped answering is waited for. */
		if (loop->hung)
			break;
	}
	loop->waiter_over = 1U;
	wb_cond_broadcast(&loop->changed);
	wb_mutex_unlock(&loop->lock);
}

/* Waits for a fence in slices of a second, for WEBGPU_RUN_WAIT_MOST together. */
static VkResult
run_fence_wait(
	VkDevice device,
	VkFence fence)
{
	VkResult result;
	uint32_t slice;

	/* Each slice in turn. */
	for (slice = 0U; slice < RUN_SLICES; slice++) {
		result = vkWaitForFences(device, 1U, &fence, VK_TRUE, RUN_SLICE);
		if (result != VK_TIMEOUT)
			return result;
	}

	/* Not over within the longest wait. */
	return VK_TIMEOUT;
}

/* Waits until the wait thread is past a batch, whose fence may then be reset (the run's before_reset). */
static void
run_fence_free(
	struct webgpu_run *run,
	uint64_t serial)
{
	struct run_loop *loop;

	/* The wait thread is told of every batch sent, or it could not get past. */
	loop = (struct run_loop *)run;
	wb_mutex_lock(&loop->lock);
	if (run->submitted > loop->sent) {
		loop->sent = run->submitted;
		wb_cond_broadcast(&loop->changed);
	}
	while (loop->waited < serial && !loop->waiter_over)
		wb_cond_wait(&loop->changed, &loop->lock);
	wb_mutex_unlock(&loop->lock);
}

/* The session's reply function: keeps the reply until the page takes it. */
static int
run_reply(
	void *context,
	const struct webgpu_reply *reply)
{
	struct run_loop *loop;
	int error;

	/* The list takes the text and the data over. */
	loop = context;
	wb_mutex_lock(&loop->lock);
	error = wb_vector_push(&loop->replies, reply);
	wb_mutex_unlock(&loop->lock);
	if (error != 0)
		return ENOMEM;

	/* Succeeded: the page is woken at the next chance. */
	loop->answered = 1U;
	return 0;
}

/* The client's flush function: queues the chunks, and waits when too much is queued. */
static void
run_flush(
	void *context,
	struct webgpu_chunk *chunks,
	int failed)
{
	struct run_loop *loop;
	struct webgpu_object *orphans;
	struct webgpu_chunk *chunk;

	/* The handles whose release could not be queued go with them. */
	loop = context;
	orphans = webgpu_client_orphans(&loop->client);
	wb_mutex_lock(&loop->lock);

	/* Adds the chunks at the end of the queue. */
	for (chunk = chunks; chunk != NULL; chunk = chunk->next) {
		if (loop->last == NULL) {
			loop->first = chunk;
		} else {
			loop->last->next = chunk;
		}
		loop->last = chunk;
		loop->queued += chunk->weight;
	}
	if (loop->queued > loop->queued_most)
		loop->queued_most = loop->queued;

	/* A failed client ends the session. */
	run_keep(loop, orphans);
	if (failed)
		loop->failed = 1U;
	loop->news = 1U;
	wb_cond_broadcast(&loop->changed);

	/* Too much queued: the page waits until enough of it was run. */
	if (loop->queued > RUN_QUEUED_MOST) {
		while (loop->queued > RUN_QUEUED_LOW && !loop->down && !loop->closed)
			wb_cond_wait(&loop->changed, &loop->lock);
	}
	wb_mutex_unlock(&loop->lock);
}

/* Adds handles to release to the queue's; called with the lock held. */
static void
run_keep(
	struct run_loop *loop,
	struct webgpu_object *orphans)
{
	struct webgpu_object *last;

	/* Nothing to add. */
	if (orphans == NULL)
		return;

	/* The new ones go in front of those kept. */
	for (last = orphans; last->orphan_next != NULL; last = last->orphan_next)
		;
	last->orphan_next = loop->orphans;
	loop->orphans = orphans;
}

/* Frees a run whose threads are done, or were never started. */
static void
run_free(
	struct run_loop *loop)
{
	struct webgpu_reply *reply;
	size_t index;

	/* The replies the page never took. */
	for (index = 0; index < loop->replies.count; index++) {
		reply = wb_vector_at(&loop->replies, index);
		free(reply->text);
		free(reply->data);
	}
	wb_vector_release(&loop->replies);

	/* The condition and the locks, then the run. */
	wb_cond_destroy(&loop->changed);
	wb_mutex_destroy(&loop->wake_lock);
	wb_mutex_destroy(&loop->lock);
	free(loop->origin);
	free(loop);
}
