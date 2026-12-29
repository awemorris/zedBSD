/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The registry of the message ports that cross agents of a view (see
 * view/ports.h).
 *
 * The ends are kept in a list searched by number: a page makes few
 * channels that cross agents, and a pair that both ends of closed is
 * forgotten.  Every call is made with the lock of the view's frames of other
 * agents held, so none of them takes a lock; the routes the registry sends a
 * message through take the locks of the queues they put it in (taken after
 * the registry's, never before).
 */

#include "view/ports.h"
#include "base/base.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The most messages that wait for one end in transit (past it the end is cut: what is sent to it after is dropped; a home's queue has its own bound). */
#define PORTS_PENDING_MAX	65536U

/* What an end is now. */
enum port_state {
	PORT_TRANSIT,
	PORT_HOME,
	PORT_CLOSED
};

/* A message that waits for an end in transit: its number and its tape. */
struct view_port_message {
	int64_t seq;
	struct bind_tape tape;
};

/*
 * One end of a pair of message ports.
 *
 * A home end names the window it is at home in, the frame of that window (0
 * for the view's agent) and the thread that runs it (the runner of the view's
 * agent; NULL for the page's own thread and for a frame of another agent).
 * An end in transit keeps the messages sent to it, in order, until a window
 * claims it.  The messages sent to an end are numbered, from 1, in the order
 * they are sent (next_seq is the number of the next); next_deliver is the
 * number of the message the end's next home receives first.
 */
struct view_port_end {
	uint64_t id;
	int state;
	int64_t next_seq;
	int64_t next_deliver;
	int cut;
	struct bind_window *window;
	uint64_t frame;
	void *runner;
	struct wb_vector pending;
};

/* The registry of one view: its ends, the number the next pair gets and where its messages go. */
struct view_ports {
	const struct view_ports_route *route;
	void *context;
	struct wb_vector ends;
	uint64_t next_pair;
};

static struct view_port_end *ports_find(struct view_ports *ports, uint64_t id);
static int ports_route(struct view_ports *ports, uint64_t id, int64_t seq, struct bind_tape *tape, int bounded);
static void ports_discard(struct view_ports *ports, struct bind_tape *tape);
static void ports_forget_dead(struct view_ports *ports, uint64_t id);

/* Makes a registry with no end. */
int
view_ports_create(
	const struct view_ports_route *route,
	void *context,
	struct view_ports **ports)
{
	struct view_ports *made;

	/* The record; its first pair is the first number 2. */
	*ports = NULL;
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->route = route;
	made->context = context;
	made->next_pair = 1;
	wb_vector_init(&made->ends, sizeof(struct view_port_end));

	/* Succeeded: no end yet. */
	*ports = made;
	return 0;
}

/* Lets the registry go with the messages that still wait in it (their ends need no closing: all ends go). */
void
view_ports_destroy(
	struct view_ports *ports)
{
	struct view_port_end *end;
	struct view_port_message *message;
	size_t index;
	size_t at;

	/* Nothing to let go. */
	if (ports == NULL)
		return;

	/* Each end's waiting messages. */
	for (index = 0; index < ports->ends.count; index++) {
		end = wb_vector_at(&ports->ends, index);
		for (at = 0; at < end->pending.count; at++) {
			message = wb_vector_at(&end->pending, at);
			bind_tape_release(&message->tape);
		}

		/* The end's own list. */
		wb_vector_release(&end->pending);
	}

	/* The list and the record. */
	wb_vector_release(&ports->ends);
	free(ports);
}

/* Makes a pair of ends, both in transit. */
int
view_ports_open(
	struct view_ports *ports,
	uint64_t reserve,
	uint64_t *first,
	uint64_t *second)
{
	struct view_port_end end;
	int status;

	/* The first end of the pair is the even number; the numbers of what is sent to it follow the messages that wait already. */
	*first = 0;
	*second = 0;
	end.id = ports->next_pair * 2U;
	end.state = PORT_TRANSIT;
	end.next_seq = 1 + (int64_t)reserve;
	end.next_deliver = end.next_seq;
	end.cut = 0;
	end.window = NULL;
	end.frame = 0;
	end.runner = NULL;
	wb_vector_init(&end.pending, sizeof(struct view_port_message));
	status = wb_vector_push(&ports->ends, &end);
	if (status != 0)
		return status;

	/* The second end is the odd number after it, the one that is carried: nothing waits for it. */
	end.id = ports->next_pair * 2U + 1U;
	end.next_seq = 1;
	end.next_deliver = 1;
	status = wb_vector_push(&ports->ends, &end);
	if (status != 0) {
		ports->ends.count--;
		return status;
	}

	/* Succeeded: the pair is made. */
	*first = ports->next_pair * 2U;
	*second = ports->next_pair * 2U + 1U;
	ports->next_pair++;
	return 0;
}

/* Sends a message from an end to the other end of its pair. */
int
view_ports_send(
	struct view_ports *ports,
	uint64_t from,
	struct bind_tape *tape)
{
	struct view_port_end *end;
	uint64_t id;
	int64_t seq;
	int status;

	/* No end sends from nowhere: such a message is dropped. */
	if (from == 0) {
		ports_discard(ports, tape);
		return 0;
	}

	/* The other end of the pair gets it, numbered under the lock, or drops it. */
	id = from ^ 1U;
	end = ports_find(ports, id);
	if (end == NULL || end->state == PORT_CLOSED || end->cut) {
		ports_discard(ports, tape);
		return 0;
	}
	seq = end->next_seq;
	status = ports_route(ports, id, seq, tape, 1);
	end = ports_find(ports, id);
	if (end == NULL)
		return 0;
	if (status == ENOBUFS) {
		/* The end is cut: no number is taken, so the home waits for none. */
		end->cut = 1;
		ports_discard(ports, tape);

		/* Whoever owns the end may act on it, after the registry is done with it (the call may change the list of ends). */
		if (ports->route->cut != NULL)
			ports->route->cut(ports->context, id);
		return 0;
	}
	end->next_seq = seq + 1;
	return 0;
}

/* Sends the last message of an end, however full the other end's queue is. */
void
view_ports_send_last(
	struct view_ports *ports,
	uint64_t from,
	struct bind_tape *tape)
{
	struct view_port_end *end;
	uint64_t id;
	int64_t seq;

	/* An end that is gone or closed gets nothing. */
	id = from ^ 1U;
	end = ports_find(ports, id);
	if (from == 0 || end == NULL || end->state == PORT_CLOSED) {
		ports_discard(ports, tape);
		return;
	}

	/* The next number, past the bound. */
	seq = end->next_seq;
	(void)ports_route(ports, id, seq, tape, 0);

	/* The end may have closed meanwhile (and the list may have moved). */
	end = ports_find(ports, id);
	if (end != NULL)
		end->next_seq = seq + 1;
}

/* Sends a message again to an end, under its number. */
int
view_ports_requeue(
	struct view_ports *ports,
	uint64_t id,
	int64_t seq,
	struct bind_tape *tape)
{
	/* The number it had. */
	(void)ports_route(ports, id, seq, tape, 0);
	return 0;
}

/* Takes an end out of its home. */
int
view_ports_move(
	struct view_ports *ports,
	uint64_t id,
	int64_t next)
{
	struct view_port_end *end;

	/* A closed end carries nothing. */
	end = ports_find(ports, id);
	if (end == NULL || end->state == PORT_CLOSED)
		return ENOENT;

	/* In transit from now on: what is sent to it waits. */
	end->state = PORT_TRANSIT;
	end->next_deliver = next;
	end->window = NULL;
	end->frame = 0;
	end->runner = NULL;
	return 0;
}

/* Makes a window the home of an end and sends on what waited for it. */
int
view_ports_claim(
	struct view_ports *ports,
	uint64_t id,
	struct bind_window *window,
	uint64_t frame,
	void *runner,
	int64_t *next)
{
	struct view_port_end *end;
	struct wb_vector waiting;
	struct view_port_message *message;
	struct view_port_message taken;
	size_t index;

	/* Only an end in transit has no home: one that is closed, or at a home already, is not taken. */
	*next = 0;
	end = ports_find(ports, id);
	if (end == NULL || end->state != PORT_TRANSIT)
		return ENOENT;
	*next = end->next_deliver;

	/* The home, and the messages that waited, taken out of the end. */
	end->state = PORT_HOME;
	end->window = window;
	end->frame = frame;
	end->runner = runner;
	waiting = end->pending;
	wb_vector_init(&end->pending, sizeof(struct view_port_message));

	/*
	 * Each in the order it was kept: the end is at home now, so each goes to the home's queue (a message that is
	 * lost closes the end, which moves the list of ends: end is not used again).
	 */
	for (index = 0; index < waiting.count; index++) {
		message = wb_vector_at(&waiting, index);
		taken = *message;
		(void)ports_route(ports, id, taken.seq, &taken.tape, 0);
	}

	/* The list of the messages is let go; the tapes went on. */
	wb_vector_release(&waiting);
	return 0;
}

/* Whether an end is there and not closed. */
int
view_ports_open_end(
	struct view_ports *ports,
	uint64_t id)
{
	struct view_port_end *end;

	end = ports_find(ports, id);
	return end != NULL && end->state != PORT_CLOSED;
}

/* Closes an end. */
void
view_ports_close(
	struct view_ports *ports,
	uint64_t id)
{
	struct view_port_end *end;
	struct wb_vector waiting;
	struct view_port_message *message;
	struct view_port_message taken;
	size_t index;

	/* An end that is gone is closed. */
	end = ports_find(ports, id);
	if (end == NULL)
		return;

	/* Closed: no home, and what waited for it is let go. */
	end->state = PORT_CLOSED;
	end->window = NULL;
	end->frame = 0;
	end->runner = NULL;
	waiting = end->pending;
	wb_vector_init(&end->pending, sizeof(struct view_port_message));
	for (index = 0; index < waiting.count; index++) {
		message = wb_vector_at(&waiting, index);
		taken = *message;
		ports_discard(ports, &taken.tape);
	}
	wb_vector_release(&waiting);

	/* A pair of closed ends is forgotten. */
	ports_forget_dead(ports, id);
}

/* Closes the ends at home in a window. */
void
view_ports_forget_window(
	struct view_ports *ports,
	const struct bind_window *window)
{
	struct view_port_end *end;
	size_t index;

	/* Each end of the window, one at a time (closing one may forget a pair, which moves the list). */
	index = 0;
	while (index < ports->ends.count) {
		end = wb_vector_at(&ports->ends, index);
		if (end->state == PORT_HOME && end->window == window) {
			view_ports_close(ports, end->id);
			index = 0;
			continue;
		}
		index++;
	}
}

/* Closes the ends at home in a frame of another agent. */
void
view_ports_forget_frame(
	struct view_ports *ports,
	uint64_t frame)
{
	struct view_port_end *end;
	size_t index;

	/* Each end of the frame; the view's agent (frame 0) has its windows forgotten one by one. */
	if (frame == 0)
		return;
	index = 0;
	while (index < ports->ends.count) {
		end = wb_vector_at(&ports->ends, index);
		if (end->state == PORT_HOME && end->frame == frame) {
			view_ports_close(ports, end->id);
			index = 0;
			continue;
		}
		index++;
	}
}

/* Gives the window an end is at home in, if it is at home where the caller is. */
struct bind_window *
view_ports_home(
	struct view_ports *ports,
	uint64_t id,
	uint64_t frame,
	void *runner,
	int ask_runner)
{
	struct view_port_end *end;

	/* The end must be at home, in this frame. */
	end = ports_find(ports, id);
	if (end == NULL || end->state != PORT_HOME || end->frame != frame)
		return NULL;

	/* In the view's agent it is also this thread's. */
	if (ask_runner && end->runner != runner)
		return NULL;
	return end->window;
}

/* Sends a message for an end again. */
void
view_ports_resend(
	struct view_ports *ports,
	uint64_t id,
	int64_t seq,
	struct bind_tape *tape)
{
	/* To the end's home now, or kept, or dropped; under the number it has. */
	(void)ports_route(ports, id, seq, tape, 0);
}

/* Closes the ends a tape's head carries. */
void
view_ports_drop_tape(
	struct view_ports *ports,
	const struct bind_tape *tape)
{
	uint64_t *ids;
	size_t count;
	size_t index;

	/* The head's ids, however many (a head that counts none carries none). */
	count = bind_tape_ports(tape, NULL, 0);
	if (count == 0)
		return;
	ids = malloc(count * sizeof(*ids));
	if (ids == NULL)
		return;
	(void)bind_tape_ports(tape, ids, count);

	/* Each end is closed. */
	for (index = 0; index < count; index++)
		view_ports_close(ports, ids[index]);
	free(ids);
}

/* Finds an end by its number (the pointer lasts until the list changes). */
static struct view_port_end *
ports_find(
	struct view_ports *ports,
	uint64_t id)
{
	struct view_port_end *end;
	size_t index;

	/* The list is short. */
	for (index = 0; index < ports->ends.count; index++) {
		end = wb_vector_at(&ports->ends, index);
		if (end->id == id)
			return end;
	}

	/* Reports that no such end is kept. */
	return NULL;
}

/*
 * Routes a message to an end by the end's state.  Reports 0, when the tape is
 * the registry's from now on (gone, kept or queued), or ENOBUFS, when bounded
 * and the end's queue (in transit, the queue of the view's agent, or the
 * inbox of its frame) is full: the tape stays the caller's and the end is
 * left as it was.  bounded is for a message being sent; one that has a number
 * already is never bounded.  Otherwise a message that cannot be kept or
 * queued for an end that is alive is dropped and the end closed: the numbers
 * would have a gap, and the end's home would wait for the message for ever.
 * The list of ends may move then, so no caller uses a pointer to an end after
 * the call.
 */
static int
ports_route(
	struct view_ports *ports,
	uint64_t id,
	int64_t seq,
	struct bind_tape *tape,
	int bounded)
{
	struct view_port_end *end;
	struct view_port_message message;
	uint64_t frame;
	void *runner;
	int status;

	/* A closed or forgotten end takes nothing. */
	end = ports_find(ports, id);
	if (end == NULL || end->state == PORT_CLOSED) {
		ports_discard(ports, tape);
		return 0;
	}

	/* In transit the message waits, in order, up to the bound. */
	if (end->state == PORT_TRANSIT) {
		message.seq = seq;
		message.tape = *tape;
		if (bounded && end->pending.count >= PORTS_PENDING_MAX)
			return ENOBUFS;
		if (wb_vector_push(&end->pending, &message) != 0) {
			ports_discard(ports, tape);
			view_ports_close(ports, id);
			return 0;
		}

		/* The tape is the end's now. */
		bind_tape_init(tape);
		return 0;
	}

	/* At home: to the queue of the view's agent or the frame's inbox. */
	frame = end->frame;
	runner = end->runner;
	if (frame == 0)
		status = ports->route->to_view(ports->context, runner, id, seq, tape, bounded);
	else
		status = ports->route->to_frame(ports->context, frame, id, seq, tape, bounded);
	if (status == ENOBUFS && bounded)
		return ENOBUFS;
	if (status != 0) {
		ports_discard(ports, tape);
		view_ports_close(ports, id);
	}
	return 0;
}

/* Drops a message: the ends it carries are closed, its tape let go. */
static void
ports_discard(
	struct view_ports *ports,
	struct bind_tape *tape)
{
	/* The ends first, then the tape. */
	view_ports_drop_tape(ports, tape);
	bind_tape_release(tape);
	bind_tape_init(tape);
}

/* Forgets a closed end whose pair is closed or gone (and the pair's other end with it). */
static void
ports_forget_dead(
	struct view_ports *ports,
	uint64_t id)
{
	struct view_port_end *end;
	struct view_port_end *peer;
	size_t at;
	size_t peer_at;
	size_t index;

	/* Both ends must be closed or gone. */
	end = ports_find(ports, id);
	peer = ports_find(ports, id ^ 1U);
	if (end == NULL || end->state != PORT_CLOSED)
		return;
	if (peer != NULL && peer->state != PORT_CLOSED)
		return;

	/* Their places in the list; the later one goes first so that the earlier keeps its place. */
	at = (size_t)(end - (struct view_port_end *)ports->ends.items);
	peer_at = at;
	if (peer != NULL)
		peer_at = (size_t)(peer - (struct view_port_end *)ports->ends.items);
	if (peer != NULL && peer_at > at) {
		index = at;
		at = peer_at;
		peer_at = index;
	}

	/* Each goes, its list of waiting messages (empty) let go. */
	end = wb_vector_at(&ports->ends, at);
	wb_vector_release(&end->pending);
	memmove(end, end + 1, (ports->ends.count - at - 1U) * sizeof(*end));
	ports->ends.count--;
	if (peer != NULL) {
		end = wb_vector_at(&ports->ends, peer_at);
		wb_vector_release(&end->pending);
		memmove(end, end + 1, (ports->ends.count - peer_at - 1U) * sizeof(*end));
		ports->ends.count--;
	}
}
