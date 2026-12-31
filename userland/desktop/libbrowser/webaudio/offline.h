/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The computing of an offline context: its graph is computed as fast as it
 * can into a buffer, on a thread of the engine's, at most two contexts at a
 * time.  The thread touches nothing but the context, its graph and the
 * buffer.  The context's news (context.h) tell of the ended sources, of the
 * blocks of script processors, of each stop and of the end.  A computing that
 * needs a script processor's answer leaves its thread until
 * webaudio_offline_answered.  Another thread may take the computing of a
 * context over (webaudio_offline_take) and do it in turns of its own until it
 * gives it back.  Every call may be made from the thread of the scripts while
 * the computing goes on.
 */

#ifndef KEILAND_BROWSER_WEBAUDIO_OFFLINE_H
#define KEILAND_BROWSER_WEBAUDIO_OFFLINE_H

#include "webaudio/context.h"
#include "webaudio/source.h"

#include <stdint.h>

/*
 * Computes the length of the buffer of a context into it, from the context's
 * first frame.  Holds the context and the buffer until it ends or is closed
 * (webaudio_context_close); a stopped computing holds only the buffer.  0,
 * EALREADY (started before), ENOMEM, or what the start of a thread reported.
 */
int webaudio_offline_start(struct webaudio_context *context, struct webaudio_buffer *buffer);

/*
 * Asks for a stop before the quantum of a frame, a multiple of the quantum;
 * it may be asked before the start.  0, EINVAL (computed already, not before
 * the end, or the computing is over), EEXIST (asked already) or ENOMEM.
 */
int webaudio_offline_suspend(struct webaudio_context *context, uint64_t frame);

/* Goes on from a stop.  0 (also when it is not stopped), EINVAL (not started, or over), or a thread's error. */
int webaudio_offline_resume(struct webaudio_context *context);

/* Goes on with a rendering that waits for a script, once no processor needs an answer. */
void webaudio_offline_answered(struct webaudio_context *context);

/* Whether the rendering stands at a stop. */
int webaudio_offline_stopped(struct webaudio_context *context);

/* Whether it computes, waits for a thread or for a script, or has news not taken yet. */
int webaudio_offline_busy(struct webaudio_context *context);

/*
 * Has the caller compute a context, started or not, instead of the engine's
 * threads; wake as webaudio_live_take's.  The caller keeps the context while
 * it takes it.  0, EBUSY or ENOMEM.
 */
int webaudio_offline_take(struct webaudio_context *context, void (*wake)(void *owner), void *owner);

/*
 * Computes until a monotonic time: 1 when more can be computed now, 0 when
 * there is nothing to do until the wake.  A time of 0 computes nothing.
 */
int webaudio_offline_turn(struct webaudio_context *context, uint64_t until_ns);

/* Gives what is left to the engine's threads. */
void webaudio_offline_give(struct webaudio_context *context);

#endif
