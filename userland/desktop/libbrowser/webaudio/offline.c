/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The computing of an offline context (offline.h).
 *
 * Renderings wait in one queue of the process, and at most two threads take
 * them from it; a thread ends when the queue is empty, and the next rendering
 * makes another.  A rendering that reaches a stop leaves its thread, so that
 * stopped ones never hold up the rest, and webaudio_offline_resume puts it
 * back in the queue.  One whose next quantum needs a script processor's
 * answer leaves its thread the same way, and webaudio_offline_answered puts it
 * back; the page's suspend and state do not show it.  Every field of a
 * rendering that another thread changes, the queue and the threads are under
 * one lock, which is taken before the context's and the graph's and held while
 * the news of a stop or of the end are told, so that whoever asks whether
 * something is pending sees one of the two.
 *
 * A rendering taken over (webaudio_offline_take) never waits in the queue:
 * where it would be queued it is ready for its taker's turn instead, holding
 * its context as a queued one does.  A thread that computes it lets it go at
 * its next quantum.
 *
 * A rendering is made at the first suspend or start of its context, lives as
 * long as the context and is freed by the context's last release.
 */

#include "webaudio/offline.h"

#include "base/os-time.h"
#include "base/thread.h"
#include "webaudio/graph.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The threads that compute at a time, at most. */
#define OFFLINE_THREADS		2U

/* The stops a rendering has room for at first. */
#define OFFLINE_STOPS_FIRST	8U

/* What a thread of the computing is: not made, computing, or over and not joined yet. */
#define OFFLINE_THREAD_NONE	0
#define OFFLINE_THREAD_RUNS	1
#define OFFLINE_THREAD_ENDED	2

/*
 * The computing of one context.  Its buffer is kept from the start to the
 * end; while it is queued, ready for its taker or on a thread (running) it
 * holds the context too.
 */
struct webaudio_offline {
	struct webaudio_offline *next;		/* in the queue */
	struct webaudio_context *context;	/* whose it is */
	struct webaudio_buffer *buffer;		/* kept from the start to the end */
	float *samples;				/* one quantum of every channel */
	uint64_t claimed;			/* the frames a thread has taken on; the next quantum starts here */
	uint64_t *stops;			/* the frames asked to stop at, ascending */
	size_t stop_count;
	size_t stop_room;
	int started;
	int stopped;				/* at a stop, waiting for a resume */
	int waiting;				/* left its thread for a script processor's answer */
	int running;				/* queued, ready for the taker or on a thread */
	int done;				/* computed to the end, or closed */
	int taken;				/* computed by its taker's turns, not by the engine's threads */
	int ready;				/* waits for its taker's turn, holding the context */
	void (*wake)(void *owner);		/* asks the taker for a turn; NULL when not taken */
	void *owner;				/* what the wake is given */
};

/* One of the computing threads of the process. */
struct offline_thread {
	struct wb_thread thread;
	int state;				/* OFFLINE_THREAD_* */
};

/* The lock of the queue, of the threads and of what a thread and a script both change in a rendering. */
static struct wb_static_mutex offline_lock = WB_STATIC_MUTEX_INIT;

/* The renderings that wait for a thread, first asked first; NULL when none waits. */
static struct webaudio_offline *offline_first;
static struct webaudio_offline *offline_last;

/* The threads; a slot that is not running can be started again. */
static struct offline_thread offline_threads[OFFLINE_THREADS];

static int offline_of(struct webaudio_context *context, struct webaudio_offline **offline);
static void offline_free(struct webaudio_offline *offline);
static int offline_enqueue(struct webaudio_offline *offline);
static int offline_unqueue(struct webaudio_offline *offline);
static void offline_thread_run(void *argument);
static void offline_render(struct webaudio_offline *offline, uint64_t until_ns);
static int offline_left(const struct webaudio_offline *offline, uint64_t until_ns);
static void offline_finish(struct webaudio_offline *offline);
static void offline_copy(struct webaudio_offline *offline, uint64_t at);
static void offline_tell(struct webaudio_context *context, uint32_t news);

/*
 * Computes the whole of a buffer from a context's graph.
 */
int
webaudio_offline_start(
	struct webaudio_context *context,
	struct webaudio_buffer *buffer)
{
	struct webaudio_offline *offline;
	float *samples;
	int error;

	/* The rendering of the context. */
	error = wb_static_mutex_lock(&offline_lock);
	if (error != 0)
		return error;
	error = offline_of(context, &offline);
	if (error != 0) {
		wb_static_mutex_unlock(&offline_lock);
		return error;
	}

	/* A context is computed once. */
	if (offline->started) {
		wb_static_mutex_unlock(&offline_lock);
		return EALREADY;
	}

	/* The quantum the graph is computed into before it is copied. */
	samples = calloc((size_t)context->channels * WEBAUDIO_QUANTUM, sizeof(*samples));
	if (samples == NULL) {
		wb_static_mutex_unlock(&offline_lock);
		return ENOMEM;
	}
	offline->samples = samples;
	offline->buffer = webaudio_buffer_keep(buffer);
	offline->started = 1;

	/* Gives it to a thread; a failure leaves it as it was before. */
	error = offline_enqueue(offline);
	if (error != 0) {
		offline->started = 0;
		webaudio_buffer_release(offline->buffer);
		offline->buffer = NULL;
		free(offline->samples);
		offline->samples = NULL;
		wb_static_mutex_unlock(&offline_lock);
		return error;
	}

	wb_static_mutex_unlock(&offline_lock);

	/* Succeeded: it computes. */
	return 0;
}

/*
 * Asks for a stop before the quantum of a frame.
 */
int
webaudio_offline_suspend(
	struct webaudio_context *context,
	uint64_t frame)
{
	struct webaudio_offline *offline;
	uint64_t *stops;
	size_t room;
	size_t at;
	int error;

	/* The rendering of the context. */
	error = wb_static_mutex_lock(&offline_lock);
	if (error != 0)
		return error;
	error = offline_of(context, &offline);
	if (error != 0) {
		wb_static_mutex_unlock(&offline_lock);
		return error;
	}

	/* A frame a thread has taken on, or one past the end, is not reached any more. */
	if (offline->done || frame < offline->claimed) {
		wb_static_mutex_unlock(&offline_lock);
		return EINVAL;
	}

	/* A started rendering knows where it ends. */
	if (offline->started && frame >= offline->buffer->length) {
		wb_static_mutex_unlock(&offline_lock);
		return EINVAL;
	}

	/* The place in the ascending list. */
	for (at = 0; at < offline->stop_count; at++) {
		if (offline->stops[at] >= frame)
			break;
	}

	/* A stop asked for twice. */
	if (at < offline->stop_count && offline->stops[at] == frame) {
		wb_static_mutex_unlock(&offline_lock);
		return EEXIST;
	}

	/* Room for one more. */
	if (offline->stop_count == offline->stop_room) {
		room = offline->stop_room * 2U;
		if (room == 0)
			room = OFFLINE_STOPS_FIRST;
		stops = realloc(offline->stops, room * sizeof(*stops));
		if (stops == NULL) {
			wb_static_mutex_unlock(&offline_lock);
			return ENOMEM;
		}
		offline->stops = stops;
		offline->stop_room = room;
	}

	/* The new stop takes its place. */
	memmove(offline->stops + at + 1U, offline->stops + at, (offline->stop_count - at) * sizeof(*offline->stops));
	offline->stops[at] = frame;
	offline->stop_count++;

	wb_static_mutex_unlock(&offline_lock);

	/* Succeeded: the stop is asked. */
	return 0;
}

/*
 * Goes on from a stop.
 */
int
webaudio_offline_resume(
	struct webaudio_context *context)
{
	struct webaudio_offline *offline;
	int error;

	/* The rendering of the context. */
	error = wb_static_mutex_lock(&offline_lock);
	if (error != 0)
		return error;
	offline = context->offline;

	/* Only a started one that is not over goes on. */
	if (offline == NULL || !offline->started || offline->done) {
		wb_static_mutex_unlock(&offline_lock);
		return EINVAL;
	}

	/* One that runs already has nothing to go on from. */
	if (!offline->stopped) {
		wb_static_mutex_unlock(&offline_lock);
		return 0;
	}

	/* Back into the queue; a failure leaves it stopped. */
	offline->stopped = 0;
	error = offline_enqueue(offline);
	if (error != 0) {
		offline->stopped = 1;
		wb_static_mutex_unlock(&offline_lock);
		return error;
	}

	wb_static_mutex_unlock(&offline_lock);

	/* Succeeded: it goes on. */
	return 0;
}

/*
 * Goes on with a rendering that waits for a script, once no script processor
 * needs an answer before its next quantum, or once its context closes.
 */
void
webaudio_offline_answered(
	struct webaudio_context *context)
{
	struct webaudio_offline *offline;
	int closing;
	int blocked;
	int error;

	/* The rendering, when there is one that waits. */
	error = wb_static_mutex_lock(&offline_lock);
	if (error != 0)
		return;
	offline = context->offline;
	if (offline == NULL || !offline->waiting) {
		wb_static_mutex_unlock(&offline_lock);
		return;
	}

	/* Another processor may still be waited for, unless the context closes. */
	closing = webaudio_context_closing(context);
	if (!closing) {
		blocked = webaudio_graph_blocked(context->graph);
		if (blocked) {
			wb_static_mutex_unlock(&offline_lock);
			return;
		}
	}

	/* Back into the queue; a failure leaves it waiting, for the next answer to try again. */
	offline->waiting = 0;
	error = offline_enqueue(offline);
	if (error != 0)
		offline->waiting = 1;

	wb_static_mutex_unlock(&offline_lock);
}

/*
 * Tells whether a rendering stands at a stop.
 */
int
webaudio_offline_stopped(
	struct webaudio_context *context)
{
	int stopped;
	int error;

	/* The rendering, when there is one. */
	stopped = 0;
	error = wb_static_mutex_lock(&offline_lock);
	if (error != 0)
		return 0;
	if (context->offline != NULL)
		stopped = context->offline->stopped;
	wb_static_mutex_unlock(&offline_lock);

	/* Reports the stop. */
	return stopped;
}

/*
 * Tells whether a rendering computes, waits for a thread or for a script, or
 * has news.
 */
int
webaudio_offline_busy(
	struct webaudio_context *context)
{
	uint32_t news;
	int running;
	int waiting;
	int closing;
	int error;

	/* Under the lock, so that a stop or the end is seen as running or as news. */
	running = 0;
	waiting = 0;
	error = wb_static_mutex_lock(&offline_lock);
	if (error != 0)
		return 0;
	if (context->offline != NULL) {
		running = context->offline->running;
		waiting = context->offline->waiting;
	}
	news = webaudio_context_pending(context);
	wb_static_mutex_unlock(&offline_lock);

	/* Computing or waiting for a thread. */
	if (running)
		return 1;

	/* Waiting for a script, whose answer a closing context no longer awaits. */
	closing = webaudio_context_closing(context);
	if (waiting && !closing)
		return 1;

	/* News not taken yet. */
	if (news != 0)
		return 1;

	/* Nothing to wait for: not started, stopped, or over. */
	return 0;
}

/*
 * Has the caller compute a context instead of the engine's threads.
 */
int
webaudio_offline_take(
	struct webaudio_context *context,
	void (*wake)(void *owner),
	void *owner)
{
	struct webaudio_offline *offline;
	int queued;
	int error;

	/* A wake the taker is asked for turns by. */
	if (context == NULL || wake == NULL)
		return EINVAL;

	/* The rendering of the context, made now for one not started. */
	error = wb_static_mutex_lock(&offline_lock);
	if (error != 0)
		return error;
	error = offline_of(context, &offline);
	if (error != 0) {
		wb_static_mutex_unlock(&offline_lock);
		return error;
	}

	/* One taker at a time. */
	if (offline->taken) {
		wb_static_mutex_unlock(&offline_lock);
		return EBUSY;
	}
	offline->taken = 1;
	offline->wake = wake;
	offline->owner = owner;

	/* One that waits for a thread is the taker's now; one on a thread is let go at its next quantum. */
	queued = offline_unqueue(offline);
	if (queued) {
		offline->ready = 1;
		offline->wake(offline->owner);
	}

	wb_static_mutex_unlock(&offline_lock);

	/* Succeeded: the caller computes it. */
	return 0;
}

/*
 * Computes a context taken until a monotonic time.
 */
int
webaudio_offline_turn(
	struct webaudio_context *context,
	uint64_t until_ns)
{
	struct webaudio_offline *offline;
	int ready;
	int error;

	/* The rendering, when the taker has something to compute. */
	error = wb_static_mutex_lock(&offline_lock);
	if (error != 0)
		return 0;
	offline = context->offline;
	if (offline == NULL || !offline->taken || !offline->ready) {
		wb_static_mutex_unlock(&offline_lock);
		return 0;
	}

	/* A time of 0 computes nothing, and there is something to compute. */
	if (until_ns == 0) {
		wb_static_mutex_unlock(&offline_lock);
		return 1;
	}
	offline->ready = 0;

	wb_static_mutex_unlock(&offline_lock);

	/* The taker keeps the context, so the rendering stays once the render lets its hold go. */
	offline_render(offline, until_ns);

	/* Whether the time ran out with more to compute. */
	(void)wb_static_mutex_lock(&offline_lock);

	ready = offline->ready;

	wb_static_mutex_unlock(&offline_lock);

	/* Reports whether another turn computes more now. */
	return ready;
}

/*
 * Gives what is left of a context taken to the engine's threads.
 */
void
webaudio_offline_give(
	struct webaudio_context *context)
{
	struct webaudio_offline *offline;
	int left;
	int error;

	/* The rendering, when it was taken. */
	error = wb_static_mutex_lock(&offline_lock);
	if (error != 0)
		return;
	offline = context->offline;
	if (offline == NULL || !offline->taken) {
		wb_static_mutex_unlock(&offline_lock);
		return;
	}
	offline->taken = 0;
	offline->wake = NULL;
	offline->owner = NULL;

	/* What waited for the taker goes back to the queue, with a hold of the queue's own. */
	left = offline->ready;
	offline->ready = 0;
	if (left) {
		/* A failure to start the only thread leaves it, as a resume's does. */
		error = offline_enqueue(offline);
		if (error != 0)
			offline->waiting = 1;
	}

	wb_static_mutex_unlock(&offline_lock);

	/* The hold it waited with; the taker's keeps the context. */
	if (left)
		webaudio_context_release(context);
}

/* Finds a context's rendering, making it the first time; the lock is held. */
static int
offline_of(
	struct webaudio_context *context,
	struct webaudio_offline **offline)
{
	struct webaudio_offline *made;

	/* Made already. */
	*offline = context->offline;
	if (*offline != NULL)
		return 0;

	/* A new one, which the context frees. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->context = context;
	context->offline = made;
	context->offline_free = offline_free;

	/* Succeeded: the context has a rendering. */
	*offline = made;
	return 0;
}

/* Frees a rendering with its context, which nothing holds any more: none is queued or on a thread. */
static void
offline_free(
	struct webaudio_offline *offline)
{
	/* The buffer of a stopped one, or of one that never ended. */
	webaudio_buffer_release(offline->buffer);
	free(offline->samples);
	free(offline->stops);
	free(offline);
}

/*
 * Puts a rendering at the end of the queue, holding its context, and starts a
 * thread unless two compute already.  A failure to start the only thread
 * takes it out again.  One taken over is made ready for its taker instead,
 * holding its context.  The lock is held.
 */
static int
offline_enqueue(
	struct webaudio_offline *offline)
{
	struct offline_thread *slot;
	size_t index;
	int error;
	int runs;

	/* The thread holds the context while the rendering waits or computes. */
	(void)webaudio_context_keep(offline->context);
	offline->running = 1;

	/* One taken over waits for its taker's turn, not for a thread. */
	if (offline->taken) {
		offline->ready = 1;
		offline->wake(offline->owner);
		return 0;
	}

	/* The last in the queue. */
	offline->next = NULL;
	if (offline_last == NULL) {
		offline_first = offline;
	} else {
		offline_last->next = offline;
	}
	offline_last = offline;

	/* The first slot that is free starts a thread; with all taken, one of them takes it. */
	runs = 0;
	for (index = 0; index < OFFLINE_THREADS; index++) {
		slot = &offline_threads[index];
		if (slot->state == OFFLINE_THREAD_RUNS) {
			runs = 1;
			continue;
		}

		/* A thread that ended gave the lock away last, so the join does not wait for it. */
		if (slot->state == OFFLINE_THREAD_ENDED) {
			wb_thread_join(&slot->thread);
			slot->state = OFFLINE_THREAD_NONE;
		}

		/* Starts it. */
		slot->state = OFFLINE_THREAD_RUNS;
		error = wb_thread_start("browser-webaudio-offline", 0, offline_thread_run, slot, &slot->thread);
		if (error == 0)
			return 0;
		slot->state = OFFLINE_THREAD_NONE;

		/* Another thread takes it when one runs; else there is nobody to compute it. */
		for (index++; index < OFFLINE_THREADS; index++) {
			if (offline_threads[index].state == OFFLINE_THREAD_RUNS)
				runs = 1;
		}
		if (runs)
			return 0;
		offline_unqueue(offline);
		offline->running = 0;
		webaudio_context_release(offline->context);
		return error;
	}

	/* Succeeded: two threads compute, and one takes it. */
	return 0;
}

/* Takes a rendering out of the queue, and reports whether it was in it; the lock is held. */
static int
offline_unqueue(
	struct webaudio_offline *offline)
{
	struct webaudio_offline *before;

	/* The one before it, or none at the head. */
	before = NULL;
	if (offline_first != offline) {
		before = offline_first;
		while (before != NULL && before->next != offline)
			before = before->next;
		if (before == NULL)
			return 0;
		before->next = offline->next;
	} else {
		offline_first = offline->next;
	}

	/* The last one gives the end to the one before. */
	if (offline_last == offline)
		offline_last = before;

	/* Succeeded: it is out of the queue. */
	return 1;
}

/* A computing thread: takes the renderings of the queue one after another, and ends when none waits. */
static void
offline_thread_run(
	void *argument)
{
	struct offline_thread *slot;
	struct webaudio_offline *offline;

	slot = argument;

	/* The lock is held but while a rendering is computed. */
	(void)wb_static_mutex_lock(&offline_lock);

	/* One rendering after another. */
	for (;;) {
		offline = offline_first;
		if (offline == NULL)
			break;
		offline_unqueue(offline);

		wb_static_mutex_unlock(&offline_lock);
		offline_render(offline, 0);
		(void)wb_static_mutex_lock(&offline_lock);
	}

	/* The slot is free for another. */
	slot->state = OFFLINE_THREAD_ENDED;

	wb_static_mutex_unlock(&offline_lock);
}

/*
 * Computes a rendering quantum by quantum up to its end, a stop, a script
 * processor's answer not come or its context's closing, and lets go of the
 * context.  Neither the rendering nor the context is touched after that: the
 * context's last release frees both.
 *
 * until_ns is 0 on a thread of the engine's and the time a taker's turn ends
 * at otherwise.  A thread of the engine's leaves a rendering taken over, and
 * a turn leaves at its time: both leave it ready for the taker with the hold
 * still on the context, so that it may be looked at after.
 */
static void
offline_render(
	struct webaudio_offline *offline,
	uint64_t until_ns)
{
	struct webaudio_context *context;
	float *channels[WEBAUDIO_CHANNELS_MAX];
	uint64_t at;
	uint32_t index;
	int closing;
	int blocked;
	int ended;
	int ready;
	int left;

	/* The arrays the graph computes into. */
	context = offline->context;
	for (index = 0; index < context->channels; index++)
		channels[index] = offline->samples + (size_t)index * WEBAUDIO_QUANTUM;

	/* One quantum after another. */
	for (;;) {
		closing = webaudio_context_closing(context);

		(void)wb_static_mutex_lock(&offline_lock);

		/* The end, or a closing page: nothing more is computed. */
		if (closing || offline->claimed >= offline->buffer->length) {
			offline_finish(offline);
			wb_static_mutex_unlock(&offline_lock);
			break;
		}

		/* A stop asked for at the frame reached: the news and the state change together. */
		if (offline->stop_count != 0 && offline->stops[0] == offline->claimed) {
			offline->stop_count--;
			memmove(offline->stops, offline->stops + 1, offline->stop_count * sizeof(*offline->stops));
			offline->stopped = 1;
			offline->running = 0;
			offline_tell(context, WEBAUDIO_NEWS_SUSPENDED);
			wb_static_mutex_unlock(&offline_lock);
			break;
		}

		/*
		 * A script processor's answer the next quantum needs: the thread is let go until it
		 * comes.  Looked at with the lock held, so that an answer that comes now finds the
		 * rendering waiting.
		 */
		blocked = webaudio_graph_blocked(context->graph);
		if (blocked) {
			offline->waiting = 1;
			offline->running = 0;
			wb_static_mutex_unlock(&offline_lock);
			break;
		}

		/* Taken over, or the turn's time is up: the rest is the taker's next turn's. */
		left = offline_left(offline, until_ns);
		if (left) {
			offline->ready = 1;
			if (until_ns == 0)
				offline->wake(offline->owner);
			wb_static_mutex_unlock(&offline_lock);
			return;
		}

		/* The quantum is taken on: no stop can be asked before its end any more. */
		at = offline->claimed;
		offline->claimed += WEBAUDIO_QUANTUM;

		wb_static_mutex_unlock(&offline_lock);

		/* Computes it and keeps it. */
		webaudio_graph_render(context->graph, channels);
		offline_copy(offline, at);

		/* Sources that ended in it are told of at once. */
		ended = webaudio_graph_has_ended(context->graph);
		if (ended)
			offline_tell(context, WEBAUDIO_NEWS_ENDED);

		/* And so are the blocks a script processor filled. */
		ready = webaudio_graph_script_ready(context->graph);
		if (ready)
			offline_tell(context, WEBAUDIO_NEWS_SCRIPT);
	}

	/* The hold the queue took. */
	webaudio_context_release(context);
}

/* Tells whether a render leaves its rendering to the taker's next turn; the lock is held. */
static int
offline_left(
	const struct webaudio_offline *offline,
	uint64_t until_ns)
{
	uint64_t now;

	/* A thread of the engine's leaves one taken over. */
	if (until_ns == 0)
		return offline->taken;

	/* A taker's turn leaves at its time. */
	now = wb_os_monotonic_ns();
	if (now >= until_ns)
		return 1;

	/* The turn goes on. */
	return 0;
}

/* Ends a rendering, telling the news unless the context closes; the lock is held. */
static void
offline_finish(
	struct webaudio_offline *offline)
{
	int closing;

	/* The computing is over, and the buffer is the script's alone. */
	offline->done = 1;
	offline->running = 0;
	webaudio_buffer_release(offline->buffer);
	offline->buffer = NULL;

	/* A page that goes hears of nothing. */
	closing = webaudio_context_closing(offline->context);
	if (!closing)
		offline_tell(offline->context, WEBAUDIO_NEWS_COMPLETE);
}

/* Copies the quantum just computed into the buffer at a frame, dropping what goes past its end. */
static void
offline_copy(
	struct webaudio_offline *offline,
	uint64_t at)
{
	struct webaudio_buffer *buffer;
	size_t count;
	uint32_t index;
	uint32_t channels;

	/* The frames that fit. */
	buffer = offline->buffer;
	count = WEBAUDIO_QUANTUM;
	if (at + count > buffer->length)
		count = (size_t)(buffer->length - at);

	/* The channels both have. */
	channels = offline->context->channels;
	if (buffer->channels < channels)
		channels = buffer->channels;

	/* Each channel of the quantum. */
	for (index = 0; index < channels; index++)
		memcpy(buffer->samples[index] + at, offline->samples + (size_t)index * WEBAUDIO_QUANTUM, count * sizeof(float));
}

/* Tells a context's news, waking the script's thread only for news it has not been told yet. */
static void
offline_tell(
	struct webaudio_context *context,
	uint32_t news)
{
	uint32_t pending;

	/* News still waiting to be taken woke the thread already. */
	pending = webaudio_context_pending(context);
	if ((pending & news) == news)
		return;

	/* Adds them and wakes. */
	webaudio_context_tell(context, news);
}
