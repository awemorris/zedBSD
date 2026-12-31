/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The registry of the message ports that cross agents of a view (ports.c).
 *
 * A message channel whose ends live in two agents is a pair of ends here,
 * numbered 2k and 2k+1 (the other end of an end is its number with the
 * lowest bit flipped; 0 names no end).  An end is at home in one window (a
 * frame of the view's agent, or a frame of another agent, and the thread
 * that runs the window), in transit (carried by a message, or not yet
 * claimed: what is sent to it waits) or closed.
 *
 * The registry has no lock of its own: every call is made with the lock of
 * the view's frames of other agents held (remote.c's), which also guards the
 * queues the routes below put messages in.
 */

#ifndef KEILAND_BROWSER_VIEW_PORTS_H
#define KEILAND_BROWSER_VIEW_PORTS_H

#include "bind/bind.h"

#include <stddef.h>
#include <stdint.h>

struct view_ports;

/*
 * Where a message for an end that is at home goes (the registry's lock is
 * held): to_view puts it in the queue of the view's agent for the thread
 * (runner) that runs the end's window; to_frame puts it in the inbox of the
 * frame of another agent.  Each takes the message's number (seq: the
 * messages for an end are numbered in the order they were sent, from the
 * number the end's home first receives) and reports 0, when the tape became
 * the queue's, or why not (the tape stays the caller's, and the end is
 * closed: a message that is lost would leave a gap in the numbers).  When
 * bounded, each reports ENOBUFS for a full queue or inbox and leaves the tape
 * the caller's and the end as it was.  cut (NULL: none) is told of an end
 * that was cut, once, after view_ports_send is done with the registry.
 */
struct view_ports_route {
	int (*to_view)(void *context, void *runner, uint64_t id, int64_t seq, struct bind_tape *tape, int bounded);
	int (*to_frame)(void *context, uint64_t frame, uint64_t id, int64_t seq, struct bind_tape *tape, int bounded);
	void (*cut)(void *context, uint64_t id);
};

/* Makes a registry and lets it go (what is left in it goes). */
int view_ports_create(const struct view_ports_route *route, void *context, struct view_ports **ports);
void view_ports_destroy(struct view_ports *ports);

/*
 * Makes a pair of ends, both in transit; reports 0 or ENOMEM.  The first end
 * stays where it is made: reserve messages for it already wait in its
 * owner's queue, so the numbers of what is sent to it begin after them.
 */
int view_ports_open(struct view_ports *ports, uint64_t reserve, uint64_t *first, uint64_t *second);

/*
 * Sends a message (its tape; the registry's from now on, released on either
 * outcome) from an end to the other end of its pair, numbering it.  A
 * message for an end that is gone or closed is dropped, and the ends its tape
 * carries closed.  When the end's queue is full the end is cut: that message
 * and what is sent to it after are dropped, and no number is taken.
 */
int view_ports_send(struct view_ports *ports, uint64_t from, struct bind_tape *tape);

/*
 * Sends the last message of an end to the other end of its pair, as
 * view_ports_send does, but past the bound of its queue and past a cut: it
 * tells that the sender is gone, so it is never the one that is dropped.
 */
void view_ports_send_last(struct view_ports *ports, uint64_t from, struct bind_tape *tape);

/*
 * Sends a message again to an end under the number it has (it was waiting at
 * an end's home that the end leaves).  An empty tape stands for a message
 * that could not be written: it keeps its number.
 */
int view_ports_requeue(struct view_ports *ports, uint64_t id, int64_t seq, struct bind_tape *tape);

/*
 * Takes an end out of its home to carry it in a message (what is sent to it
 * waits); next is the number of the message its next home receives first.
 * ENOENT for an end that is closed.
 */
int view_ports_move(struct view_ports *ports, uint64_t id, int64_t next);

/*
 * Makes a window (of a frame, 0 for the view's agent, and the thread that
 * runs it) the home of an end, and sends on to it the messages that waited.
 * Writes the number of the message the home receives first to *next.
 * Reports 0, or ENOENT for an end that is closed or not in transit.
 */
int view_ports_claim(struct view_ports *ports, uint64_t id, struct bind_window *window, uint64_t frame, void *runner, int64_t *next);

/* Whether an end is there and not closed. */
int view_ports_open_end(struct view_ports *ports, uint64_t id);

/* Closes an end: what waited for it is dropped (and the ends that carried), and a pair of closed ends is forgotten. */
void view_ports_close(struct view_ports *ports, uint64_t id);

/* Closes the ends that are at home in a window, or in a frame of another agent (the window ended). */
void view_ports_forget_window(struct view_ports *ports, const struct bind_window *window);
void view_ports_forget_frame(struct view_ports *ports, uint64_t frame);

/*
 * The window an end is at home in when it is at home in that frame (for the
 * view's agent, 0, on that thread), or NULL: the end moved on or closed.
 * With NULL as the runner of a frame of another agent the thread is not
 * asked.
 */
struct bind_window *view_ports_home(struct view_ports *ports, uint64_t id, uint64_t frame, void *runner, int ask_runner);

/* Sends a message for an end again (it was queued for a home the end left): to its home now, kept for it in transit, or dropped. */
void view_ports_resend(struct view_ports *ports, uint64_t id, int64_t seq, struct bind_tape *tape);

/* Closes the ends a tape's head carries (the message that carried them is dropped); the tape stays the caller's. */
void view_ports_drop_tape(struct view_ports *ports, const struct bind_tape *tape);

#endif
