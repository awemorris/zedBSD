/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Plays a context in real time: computes its graph just ahead of the
 * engine's mixer (base/audio.h) and writes it as one source of the mixer.
 *
 * One thread of the process (browser-webaudio) computes every live made with
 * WEBAUDIO_LIVE_THREADED; a live without it is computed by its owner with
 * webaudio_live_pump, on one thread.  Another thread may take a threaded live
 * over (webaudio_live_take) and turn it itself until it gives it back.  The
 * other calls may be made from any thread.  A live keeps a little written and
 * not taken by the mixer, more
 * after it ran empty; when nothing sounds it stops writing and moves the
 * context's time on by the clock.
 */

#ifndef KEILAND_BROWSER_WEBAUDIO_LIVE_H
#define KEILAND_BROWSER_WEBAUDIO_LIVE_H

#include "base/audio.h"
#include "webaudio/context.h"

#include <stdint.h>

struct webaudio_live;

/* Where the sound of a context is. */
struct webaudio_live_position {
	double heard;			/* seconds of the context's that were heard */
	double waiting;			/* seconds computed and not heard yet */
	uint64_t time_ns;		/* the monotonic time of the two */
};

#define WEBAUDIO_LIVE_THREADED	1U	/* computed by the engine's thread; else by webaudio_live_pump */

#define WEBAUDIO_LIVE_NEVER	UINT32_MAX		/* no turn is wanted until the wake */
#define WEBAUDIO_LIVE_OVER	(UINT32_MAX - 1U)	/* it was closed: give it back */

/*
 * Plays a context, held at first, into a new source of a mixer.  Keeps the
 * context.  The context's destination has two channels.  Returns 0, EINVAL,
 * ENOMEM, or what the source's or the thread's start returned.
 */
int webaudio_live_open(struct webaudio_context *context, struct wb_audio_mixer *mixer, unsigned flags, struct webaudio_live **live);

/*
 * Plays (1) or holds (0) it; a held context's time stands still.  The thread
 * looks at it at once, so one that plays is asked again when a source was
 * started.
 */
void webaudio_live_run(struct webaudio_live *live, int running);

void webaudio_live_position(struct webaudio_live *live, struct webaudio_live_position *position);

/* Whether it runs and something sounds. */
int webaudio_live_sounding(struct webaudio_live *live);

/*
 * Ends it without a wait; live is not used after, but by a holder of it
 * (webaudio_live_keep) and its taker.  The thread takes a threaded one apart
 * at its next turn: it closes the source, then lets the context go.  One held
 * or taken stays until it is let go or given back.  One without a thread is
 * taken apart at once.
 */
void webaudio_live_close(struct webaudio_live *live);

/*
 * Holds a threaded live, so that it stays after webaudio_live_close until the
 * last drop, which takes a closed one apart on the calling thread.  A live
 * that was closed and left by the engine's thread is silent and computed no
 * more.  A taker gives it back before the last drop.  0, or EINVAL (it has
 * no thread).
 */
int webaudio_live_keep(struct webaudio_live *live);
void webaudio_live_drop(struct webaudio_live *live);

/*
 * Takes a threaded live over from the engine's thread: from now on the caller
 * turns it, and wake(owner), called with the lives' lock held on any thread,
 * asks for a turn.  0, EINVAL (it has no thread) or EBUSY (taken).
 */
int webaudio_live_take(struct webaudio_live *live, void (*wake)(void *owner), void *owner);

/* One turn of a live taken: how long until the next is wanted (ms), or one of the two above. */
uint32_t webaudio_live_turn(struct webaudio_live *live, uint64_t now_ns);

/* Gives it back to the engine's thread, which goes on with it or takes it apart; live is not used after. */
void webaudio_live_give(struct webaudio_live *live);

/* One turn of the thread's work at a monotonic time, for a live without a thread. */
void webaudio_live_pump(struct webaudio_live *live, uint64_t now_ns);

#endif
