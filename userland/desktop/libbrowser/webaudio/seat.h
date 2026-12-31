/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The place of a context's audio worklet: what the page that made the context
 * and the thread of its worklet share (seat.c).  The page hands over the
 * playing of the context and says when it is done with the worklet; the
 * worklet's thread sits down, computes the context in turns of its own with
 * the runner of its worklet nodes, and gets up again, giving the computing
 * back to the engine's threads.  The runner is run only on the thread that
 * turns the seat.
 *
 * The page's calls may be made on the page's thread and the sitter's on the
 * worklet's thread at the same time.  The sitter gets up (webaudio_seat_leave)
 * before it releases its hold of the seat.
 */

#ifndef KEILAND_BROWSER_WEBAUDIO_SEAT_H
#define KEILAND_BROWSER_WEBAUDIO_SEAT_H

#include "webaudio/context.h"
#include "webaudio/live.h"
#include "webaudio/worklet.h"

#include <stdint.h>

/* What a turn says when the page is done with the worklet: leave. */
#define WEBAUDIO_SEAT_OVER	0U

struct webaudio_seat;

/* Opens the seat of a context, held once; offline tells which kind the context is.  Keeps the context.  0, ENOMEM or a lock's error. */
int webaudio_seat_open(struct webaudio_context *context, int offline, struct webaudio_seat **seat);

/* Takes one more hold of a seat, and lets one go; the last one frees it and lets its context go. */
struct webaudio_seat *webaudio_seat_keep(struct webaudio_seat *seat);
void webaudio_seat_release(struct webaudio_seat *seat);

struct webaudio_context *webaudio_seat_context(struct webaudio_seat *seat);

/*
 * The page's: hands over the playing of the context, once, before it closes
 * the live, and says it is done with the worklet.  Neither waits; end may run
 * inside a collection.  A live handed over stays until the seat lets it go,
 * even when the page closes it.
 */
void webaudio_seat_set_live(struct webaudio_seat *seat, struct webaudio_live *live);
void webaudio_seat_end(struct webaudio_seat *seat);

/*
 * The worklet's thread's: takes the computing over with the runner of its
 * nodes, computes what is due, and gives all of it back.  wake(owner), called
 * on any thread with a lock held, asks for a turn; it calls no function of
 * the seat's.  A turn computes an offline context until until_ns at the most
 * (not at all when until_ns is 0) and gives the monotonic time of the next
 * one, UINT64_MAX for none before the wake, or WEBAUDIO_SEAT_OVER.  sit
 * reports 0, EINVAL, EBUSY (taken) or ENOMEM.
 */
int webaudio_seat_sit(struct webaudio_seat *seat, const struct webaudio_runner *runner, void (*wake)(void *owner), void *owner);
uint64_t webaudio_seat_turn(struct webaudio_seat *seat, uint64_t now_ns, uint64_t until_ns);
void webaudio_seat_leave(struct webaudio_seat *seat);

#endif
