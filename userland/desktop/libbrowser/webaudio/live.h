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
 * webaudio_live_pump, on one thread.  The other calls may be made from any
 * thread.  A live keeps a little written and not taken by the mixer, more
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

/*
 * Plays a context, held at first, into a new source of a mixer.  Keeps the
 * context.  The context's destination has two channels.  Returns 0, EINVAL,
 * ENOMEM, or what the source's or the thread's start returned.
 */
int webaudio_live_open(struct webaudio_context *context, struct wb_audio_mixer *mixer, unsigned flags, struct webaudio_live **live);

/* Plays (1) or holds (0) it; a held context's time stands still. */
void webaudio_live_run(struct webaudio_live *live, int running);

void webaudio_live_position(struct webaudio_live *live, struct webaudio_live_position *position);

/* A source was started: the thread looks again at once. */
void webaudio_live_stir(struct webaudio_live *live);

/* Whether it runs and something sounds. */
int webaudio_live_sounding(struct webaudio_live *live);

/*
 * Ends it without a wait; live is not used after.  The thread takes a
 * threaded one apart at its next turn: it closes the source, then lets the
 * context go.  One without a thread is taken apart at once.
 */
void webaudio_live_close(struct webaudio_live *live);

/* One turn of the thread's work at a monotonic time, for a live without a thread. */
void webaudio_live_pump(struct webaudio_live *live, uint64_t now_ns);

#endif
