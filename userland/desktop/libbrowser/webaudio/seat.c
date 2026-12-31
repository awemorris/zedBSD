/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The seat of an audio worklet (seat.h): it takes the computing of its
 * context from the engine's threads for the worklet's thread, and gives it
 * back.
 *
 * The computing is a live's (live.h) or an offline rendering's (offline.h).
 * A thread of the engine's may still be computing a quantum when the seat
 * takes either one over, and the worklet's runner runs the scripts of one
 * thread only.  So the graph is given a runner of the seat's own, which hands
 * a call on to the worklet's runner only while this thread turns the seat,
 * and leaves the node silent otherwise.
 *
 * Every field but the context and its kind is under the seat's lock, which is
 * taken before the lives', the offline rendering's and the graph's locks.
 * The turns of the computing run with the lock let go.  The seat holds the
 * live the page handed over (webaudio_live_keep), so that the page's close
 * does not free it under the sitter; the hold is let go with the lock let go,
 * by the page's end while nobody sits, by the sitter's leave after that end,
 * by a turn that finds the live closed, or by the last release.
 */

#include "webaudio/seat.h"

#include "base/thread.h"
#include "webaudio/graph.h"
#include "webaudio/offline.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <stdlib.h>

/* The nanoseconds of a millisecond, which a live reports its wait in. */
#define SEAT_NS_PER_MS		1000000ULL

/*
 * The place of one context's worklet.  It lives while the page or the
 * worklet's thread holds it.
 */
struct webaudio_seat {
	int references;				/* atomic */
	struct webaudio_context *context;	/* kept; never changes */
	int offline;				/* the context renders offline; never changes */
	struct wb_mutex lock;			/* over the fields below */
	struct webaudio_live *live;		/* handed over and held; NULL for none */
	int taken;				/* the live is taken over by the sitter */
	int over;				/* the page is done with the worklet */
	int seated;				/* a worklet's thread sits */
	struct webaudio_runner runner;		/* the sitter's; written before the graph is given the seat's */
	void (*wake)(void *owner);		/* the sitter's; NULL when nobody sits */
	void *owner;				/* what the wake is given */
};

/*
 * The seat this thread turns, or NULL: the graph's runner is the worklet's
 * only there.  A thread of the engine's never turns a seat, so it is NULL on
 * them.
 */
static PORTABLE_THREAD_LOCAL const struct webaudio_seat *seat_turning;

static int seat_run(void *owner, const struct webaudio_worklet_call *call);
static void seat_after(void *owner);
static void seat_gone(void *owner, uint32_t tag);
static struct webaudio_live *seat_forget_live(struct webaudio_seat *seat);

/*
 * Opens the seat of a context, held once by the caller.
 */
int
webaudio_seat_open(
	struct webaudio_context *context,
	int offline,
	struct webaudio_seat **seat)
{
	struct webaudio_seat *made;
	int error;

	/* A place for the result, emptied for a failure, and a context. */
	if (seat == NULL)
		return EINVAL;
	*seat = NULL;
	if (context == NULL)
		return EINVAL;

	/* Allocates the seat and its lock. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	error = wb_mutex_init(&made->lock);
	if (error != 0) {
		free(made);
		return error;
	}

	/* One holder, and a hold of the context. */
	made->references = 1;
	made->offline = offline;
	made->context = webaudio_context_keep(context);

	/* Succeeded: the caller has a seat. */
	*seat = made;
	return 0;
}

/*
 * Takes one more hold of a seat.
 */
struct webaudio_seat *
webaudio_seat_keep(
	struct webaudio_seat *seat)
{
	/* Counts the new holder. */
	(void)portable_atomic_add_fetch(&seat->references, 1, PORTABLE_RELAXED);

	/* The same seat, held once more. */
	return seat;
}

/*
 * Lets one hold of a seat go; the last one frees it.
 */
void
webaudio_seat_release(
	struct webaudio_seat *seat)
{
	int left;

	/* Nothing held. */
	if (seat == NULL)
		return;

	/* Another holder remains. */
	left = portable_atomic_sub_fetch(&seat->references, 1, PORTABLE_ACQ_REL);
	if (left != 0)
		return;

	/*
	 * A sitter that let go without getting up gets up now, so that the graph
	 * never calls a freed seat; then the live goes, then the context.
	 */
	webaudio_seat_leave(seat);
	webaudio_live_drop(seat->live);
	webaudio_context_release(seat->context);
	wb_mutex_destroy(&seat->lock);
	free(seat);
}

/*
 * Reports the context of a seat, which the seat keeps.
 */
struct webaudio_context *
webaudio_seat_context(
	struct webaudio_seat *seat)
{
	/* Reports the context, which never changes. */
	return seat->context;
}

/*
 * Hands the live that plays a seat's context over to the seat.
 */
void
webaudio_seat_set_live(
	struct webaudio_seat *seat,
	struct webaudio_live *live)
{
	int error;

	/* No live, nothing to hand over. */
	if (live == NULL)
		return;

	/* The seat's state, against the sitter's calls. */
	wb_mutex_lock(&seat->lock);

	/* Handed over once, and not to a page that is done. */
	if (seat->over || seat->live != NULL) {
		wb_mutex_unlock(&seat->lock);
		return;
	}

	/* Held, so that the page's close leaves it for the seat; one without a thread cannot be. */
	error = webaudio_live_keep(live);
	if (error != 0) {
		wb_mutex_unlock(&seat->lock);
		return;
	}
	seat->live = live;

	/* A sitter takes it over at once, and is asked for a turn. */
	if (seat->seated) {
		error = webaudio_live_take(live, seat->wake, seat->owner);
		if (error == 0) {
			seat->taken = 1;
			seat->wake(seat->owner);
		}
	}

	wb_mutex_unlock(&seat->lock);
}

/*
 * Says the page is done with the worklet: the sitter's next turn reports it.
 */
void
webaudio_seat_end(
	struct webaudio_seat *seat)
{
	struct webaudio_live *let_go;

	/* The seat's state, against the sitter's calls. */
	wb_mutex_lock(&seat->lock);

	/* A sitter is asked for a turn and keeps the live until it leaves; with nobody, the live goes now. */
	seat->over = 1;
	let_go = NULL;
	if (seat->seated) {
		seat->wake(seat->owner);
	} else {
		let_go = seat_forget_live(seat);
	}

	wb_mutex_unlock(&seat->lock);

	/* Taking a closed live apart waits for no computing. */
	webaudio_live_drop(let_go);
}

/*
 * Sits a worklet's thread down: the computing of the context becomes its own,
 * with the runner of its worklet nodes.
 */
int
webaudio_seat_sit(
	struct webaudio_seat *seat,
	const struct webaudio_runner *runner,
	void (*wake)(void *owner),
	void *owner)
{
	struct webaudio_runner wrapped;
	int error;

	/* A seat, the runner of its nodes and a wake. */
	if (seat == NULL || runner == NULL || wake == NULL)
		return EINVAL;

	/* The computing changes hands with the seat held. */
	wb_mutex_lock(&seat->lock);

	/* One sitter at a time. */
	if (seat->seated) {
		wb_mutex_unlock(&seat->lock);
		return EBUSY;
	}

	/* An offline rendering is taken over first, which may fail for want of memory. */
	if (seat->offline) {
		error = webaudio_offline_take(seat->context, wake, owner);
		if (error != 0) {
			wb_mutex_unlock(&seat->lock);
			return error;
		}
	}

	/* The live handed over, if there is one. */
	if (seat->live != NULL) {
		error = webaudio_live_take(seat->live, wake, owner);
		if (error == 0)
			seat->taken = 1;
	}

	/* The sitter, known before the graph may call it. */
	seat->seated = 1;
	seat->wake = wake;
	seat->owner = owner;
	seat->runner = *runner;

	/* The graph's runner is the seat's, which hands on to the sitter's on the sitter's turns. */
	wrapped.run = seat_run;
	wrapped.after = seat_after;
	wrapped.gone = seat_gone;
	wrapped.owner = seat;
	webaudio_graph_set_runner(seat->context->graph, &wrapped);

	wb_mutex_unlock(&seat->lock);

	/* Succeeded: the sitter turns the context. */
	return 0;
}

/*
 * One turn of the sitter: computes what is due at a monotonic time, an offline
 * rendering until until_ns at the most.
 */
uint64_t
webaudio_seat_turn(
	struct webaudio_seat *seat,
	uint64_t now_ns,
	uint64_t until_ns)
{
	struct webaudio_live *live;
	struct webaudio_live *let_go;
	uint64_t next;
	uint32_t wait;
	int over;
	int more;

	wb_mutex_lock(&seat->lock);

	/* What is turned in this turn. */
	over = seat->over;
	live = NULL;
	if (seat->taken)
		live = seat->live;

	wb_mutex_unlock(&seat->lock);

	/* A page done with the worklet is computed no more here. */
	if (over)
		return WEBAUDIO_SEAT_OVER;

	/* The graph's runner calls run on this thread from here. */
	next = UINT64_MAX;
	seat_turning = seat;

	/* The live's turn; one the page closed is given back and let go. */
	if (live != NULL) {
		wait = webaudio_live_turn(live, now_ns);
		if (wait == WEBAUDIO_LIVE_OVER) {
			wb_mutex_lock(&seat->lock);

			webaudio_live_give(live);
			let_go = seat_forget_live(seat);

			wb_mutex_unlock(&seat->lock);

			webaudio_live_drop(let_go);
		} else if (wait != WEBAUDIO_LIVE_NEVER) {
			next = now_ns + (uint64_t)wait * SEAT_NS_PER_MS;
		}
	}

	/* The offline rendering's turn; one with more to compute is turned again at once. */
	if (seat->offline) {
		more = webaudio_offline_turn(seat->context, until_ns);
		if (more)
			next = now_ns;
	}

	seat_turning = NULL;

	/* Reports when the next turn is due. */
	return next;
}

/*
 * Gets the sitter up: the computing goes back to the engine's threads, and no
 * node waits for the worklet any more.
 */
void
webaudio_seat_leave(
	struct webaudio_seat *seat)
{
	struct webaudio_live *let_go;

	/* The computing changes hands with the seat held. */
	wb_mutex_lock(&seat->lock);

	/* Nobody sits: nothing to give back. */
	if (!seat->seated) {
		wb_mutex_unlock(&seat->lock);
		return;
	}

	/* The graph has no runner from here, which lets go every wait for a processor. */
	webaudio_graph_set_runner(seat->context->graph, NULL);

	/* A rendering that waited for one goes on, and what is left of it goes to the engine's threads. */
	if (seat->offline) {
		webaudio_offline_answered(seat->context);
		webaudio_offline_give(seat->context);
	}

	/* The live goes back; one of a page that is done is let go too. */
	if (seat->taken)
		webaudio_live_give(seat->live);
	seat->taken = 0;
	let_go = NULL;
	if (seat->over)
		let_go = seat_forget_live(seat);

	/* Nobody sits from here. */
	seat->seated = 0;
	seat->wake = NULL;
	seat->owner = NULL;

	wb_mutex_unlock(&seat->lock);

	/* Taking a closed live apart waits for no computing. */
	webaudio_live_drop(let_go);
}

/*
 * The graph's runner: the sitter's on the thread that turns the seat.  A
 * thread of the engine's reads nothing of the seat's here.
 */
static int
seat_run(
	void *owner,
	const struct webaudio_worklet_call *call)
{
	const struct webaudio_seat *seat;
	int result;

	/* Only the worklet's thread runs the worklet's scripts. */
	seat = owner;
	if (seat_turning != seat || seat->runner.run == NULL)
		return WEBAUDIO_WORKLET_ABSENT;

	/* The sitter's run. */
	result = seat->runner.run(seat->runner.owner, call);

	/* Reports what the sitter's run came to. */
	return result;
}

/* Tells the sitter's runner of the end of a quantum it ran in, on its thread only. */
static void
seat_after(
	void *owner)
{
	const struct webaudio_seat *seat;

	seat = owner;
	/* Only on the sitter's turn, as run. */
	if (seat_turning != seat || seat->runner.after == NULL)
		return;

	/* The sitter's after. */
	seat->runner.after(seat->runner.owner);
}

/* Tells the sitter's runner that a node went, on whatever thread took it; the graph's lock is held. */
static void
seat_gone(
	void *owner,
	uint32_t tag)
{
	const struct webaudio_seat *seat;

	/* The graph has the seat's runner only while somebody sits. */
	seat = owner;
	if (seat->runner.gone != NULL)
		seat->runner.gone(seat->runner.owner, tag);
}

/* Takes the live off a seat for its hold to be let go, and reports it (NULL for none); the lock is held. */
static struct webaudio_live *
seat_forget_live(
	struct webaudio_seat *seat)
{
	struct webaudio_live *live;

	/* Empties the seat of it. */
	live = seat->live;
	seat->live = NULL;
	seat->taken = 0;

	/* Reports the live, which the caller drops. */
	return live;
}
