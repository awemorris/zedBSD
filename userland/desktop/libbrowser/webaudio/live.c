/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The real-time playing of a context (live.h).
 *
 * Threads.  A turn of a live does all of its work: the thread of the process
 * gives each threaded live a turn and then sleeps until the soonest of them
 * needs the next, and webaudio_live_pump gives one turn to a live without
 * a thread.  Every field of a live, and the list of the threaded ones, is
 * read and written with the lock of this file held; a turn lets it go only
 * while it computes a quantum of the graph.  A live is taken apart only by
 * the thread that turns it (the engine's, or the caller of close for one
 * without a thread), so a turn's live stays while the lock is let go.
 * Closing a threaded live only marks it, and the thread takes it apart at
 * its next turn.
 *
 * Taking over.  A taker (webaudio_live_take) turns a threaded live in place
 * of the thread, which passes over it on its list.  The thread may still be
 * turning it when it is taken; the taker's turns do nothing until that turn
 * is over.  A live that is closed while held (webaudio_live_keep) and not
 * taken is taken off the list by the thread, its source held, and the last
 * drop takes it apart: no thread turns it any more by then.
 *
 * Writing.  A turn computes quanta until the source holds its target of
 * frames the mixer has not taken; the target grows when the source ran
 * empty.  When nothing has run for a second the live rests: it holds and
 * empties the source and computes the graph by the clock, throwing the
 * sound away, until something runs again.
 *
 * Time.  The frames written to the source since it was last emptied are the
 * context's frames from base_frame on (at the mixer's rate), so what the
 * source has heard says what the context has heard.
 */

#include "webaudio/live.h"

#include "base/audio.h"
#include "base/os-time.h"
#include "base/thread.h"
#include "webaudio/graph.h"
#include "webaudio/resample.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The frames kept ahead of the mixer's taking at first and at most (20 ms and 80 ms). */
#define LIVE_TARGET_FIRST	(WB_AUDIO_RATE * 20U / 1000U)
#define LIVE_TARGET_MAX		(WB_AUDIO_RATE * 80U / 1000U)

/* How long nothing runs before a live rests (ns). */
#define LIVE_QUIET_NS		1000000000ULL

/* The waits of the thread (ms): the least and the most while writing, and while resting. */
#define LIVE_WAIT_MIN_MS	1U
#define LIVE_WAIT_MAX_MS	10U
#define LIVE_WAIT_REST_MS	50U

/* A wait that has no end: nothing asks for a turn until it is stirred. */
#define LIVE_WAIT_NONE		WEBAUDIO_LIVE_NEVER

/* The frames of the mixer's rate in a millisecond. */
#define LIVE_FRAMES_PER_MS	(WB_AUDIO_RATE / 1000U)

/* The value of a full scale sample. */
#define LIVE_SAMPLE_MAX		32767.0f

/*
 * A context played into a source of a mixer.  It lives from
 * webaudio_live_open until, after webaudio_live_close, the thread that turns
 * it took it apart, or the last drop of its holds did.
 */
struct webaudio_live {
	struct webaudio_live *next;		/* the threaded lives */
	struct webaudio_context *context;	/* kept */
	struct wb_audio_source *source;
	struct webaudio_resample *resample;	/* NULL at the mixer's rate */
	unsigned flags;
	int running;				/* asked with webaudio_live_run */
	int closing;				/* asked with webaudio_live_close */
	int playing;				/* the source plays */
	int resting;				/* nothing ran for a while: the clock moves the time on */
	int quiet;				/* nothing ran at the last turn, since quiet_since_ns */
	int writing;				/* the last turn left the source written and playing */
	int told;				/* the news of an ended source was told in this turn */
	int taken;				/* turned by its taker, not by the engine's thread */
	int turning;				/* a turn is under way, on either thread */
	int retired;				/* closed while held: off the list, and the last drop takes it apart */
	uint32_t holds;				/* the holds of webaudio_live_keep */
	void (*wake)(void *owner);		/* asks the taker for a turn; NULL when not taken */
	void *owner;				/* what the wake is given */
	uint64_t now_ns;			/* the time of the last turn; never goes back */
	uint64_t quiet_since_ns;
	uint64_t rest_since_ns;
	uint64_t rest_frames;			/* computed and thrown away since rest_since_ns */
	uint64_t base_frame;			/* the context's frame of the first frame written since the source was emptied */
	double heard_last;			/* the seconds last reported as heard; never goes back */
	size_t target;				/* the frames kept ahead of the mixer's taking */
	float left[WEBAUDIO_QUANTUM];		/* the quantum computed, a channel each */
	float right[WEBAUDIO_QUANTUM];
	float *resampled;			/* that quantum at the mixer's rate, interleaved */
	int16_t *held;				/* it as samples, what the source has not taken yet */
	size_t held_start;
	size_t held_count;
};

/*
 * The lock of the threaded lives and of every live's state.  It is made at
 * the first open and lives as long as the process.
 */
static struct wb_static_mutex live_lock = WB_STATIC_MUTEX_INIT;

/*
 * The thread's wake, made before the thread with the first threaded live;
 * live_wake_made says it was made.  The thread waits on it when no live
 * needs a turn.
 */
static struct wb_cond live_wake;
static int live_wake_made;

/* The thread of the threaded lives, started with the first one and kept as long as the process. */
static struct wb_thread live_thread;
static int live_thread_started;

/*
 * The threaded lives, newest first, taken ones too.  Only the thread takes one off; open puts
 * new ones at the head, so a walk that lets the lock go may go on from its
 * live's next.
 */
static struct webaudio_live *live_list;

/* A call asked for another turn of the thread since its last walk began. */
static int live_stirred;

static int live_thread_ready(void);
static void live_thread_run(void *argument);
static uint32_t live_turns(void);
static void live_unlink(const struct webaudio_live *live);
static void live_leave(struct webaudio_live *live);
static void live_destroy(struct webaudio_live *live);
static uint32_t live_turn(struct webaudio_live *live, uint64_t now_ns);
static void live_hold(struct webaudio_live *live);
static void live_rest_begin(struct webaudio_live *live);
static void live_rest_end(struct webaudio_live *live, uint64_t base_frame);
static void live_rest_go_on(struct webaudio_live *live);
static void live_write(struct webaudio_live *live, int *blocked);
static int live_flush_held(struct webaudio_live *live);
static void live_compute(struct webaudio_live *live);
static void live_convert(struct webaudio_live *live);
static int16_t live_sample(float value);
static uint32_t live_sleep(const struct webaudio_live *live, int blocked);
static void live_stir_locked(struct webaudio_live *live);

/*
 * Plays a context into a new source of a mixer, held at first.
 */
int
webaudio_live_open(
	struct webaudio_context *context,
	struct wb_audio_mixer *mixer,
	unsigned flags,
	struct webaudio_live **live)
{
	struct webaudio_live *made;
	size_t room;
	int error;

	/* A context, a mixer, a place for the result and only the flags there are. */
	if (live == NULL)
		return EINVAL;
	*live = NULL;
	if (context == NULL || mixer == NULL)
		return EINVAL;
	if ((flags & ~WEBAUDIO_LIVE_THREADED) != 0)
		return EINVAL;
	if (context->channels != WB_AUDIO_CHANNELS)
		return EINVAL;

	/* Allocates the live: held, not resting, the first target. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->flags = flags;
	made->target = LIVE_TARGET_FIRST;

	/* The change to the mixer's rate, when the context's differs. */
	room = WEBAUDIO_QUANTUM;
	if (context->rate != (double)WB_AUDIO_RATE) {
		error = webaudio_resample_create(context->rate, (double)WB_AUDIO_RATE, &made->resample);
		if (error != 0) {
			free(made);
			return error;
		}
		room = webaudio_resample_room(made->resample, WEBAUDIO_QUANTUM);
	}

	/* The quantum at the mixer's rate, before and after it is made into samples. */
	made->resampled = calloc(room * WB_AUDIO_CHANNELS, sizeof(float));
	if (made->resampled == NULL) {
		live_destroy(made);
		return ENOMEM;
	}
	made->held = calloc(room * WB_AUDIO_CHANNELS, sizeof(int16_t));
	if (made->held == NULL) {
		live_destroy(made);
		return ENOMEM;
	}

	/* The source of the mixer, held until the first turn that runs. */
	error = wb_audio_source_open(mixer, &made->source);
	if (error != 0) {
		live_destroy(made);
		return error;
	}

	/* The live keeps the context from here. */
	made->context = webaudio_context_keep(context);

	/* The lock every live shares. */
	error = wb_static_mutex_lock(&live_lock);
	if (error != 0) {
		live_destroy(made);
		return error;
	}

	/* A threaded live joins the list of the thread, started with the first one. */
	if ((flags & WEBAUDIO_LIVE_THREADED) != 0) {
		error = live_thread_ready();
		if (error != 0) {
			wb_static_mutex_unlock(&live_lock);
			live_destroy(made);
			return error;
		}
		made->next = live_list;
		live_list = made;
		live_stir_locked(made);
	}

	wb_static_mutex_unlock(&live_lock);

	/* Succeeded: the caller has a live. */
	*live = made;
	return 0;
}

/*
 * Plays or holds a live.
 */
void
webaudio_live_run(
	struct webaudio_live *live,
	int running)
{
	/* The next turn takes it up; the thread is stirred to give it at once. */
	(void)wb_static_mutex_lock(&live_lock);

	live->running = 0;
	if (running != 0)
		live->running = 1;
	live_stir_locked(live);

	wb_static_mutex_unlock(&live_lock);
}

/*
 * Reports where the sound of a live's context is.
 */
void
webaudio_live_position(
	struct webaudio_live *live,
	struct webaudio_live_position *position)
{
	uint64_t computed;
	uint64_t heard_frames;
	double rate;
	double heard;
	double total;

	(void)wb_static_mutex_lock(&live_lock);

	/* The frames computed, and those of the source that were heard, in the context's rate. */
	rate = live->context->rate;
	computed = webaudio_graph_frame(live->context->graph);
	total = (double)computed / rate;
	if (live->resting) {
		/* Everything computed while resting was thrown away as heard. */
		heard = total;
	} else {
		heard_frames = wb_audio_source_heard(live->source);
		heard = ((double)live->base_frame + (double)heard_frames * rate / (double)WB_AUDIO_RATE) / rate;
		if (heard > total)
			heard = total;
	}

	/* The heard time never goes back. */
	if (heard < live->heard_last)
		heard = live->heard_last;
	live->heard_last = heard;

	position->heard = heard;
	position->waiting = 0.0;
	if (total > heard)
		position->waiting = total - heard;

	/* A threaded live's time is now; the other's is that of its last turn. */
	position->time_ns = live->now_ns;
	if ((live->flags & WEBAUDIO_LIVE_THREADED) != 0)
		position->time_ns = wb_os_monotonic_ns();

	wb_static_mutex_unlock(&live_lock);
}

/*
 * Tells whether a live runs and something sounds.
 */
int
webaudio_live_sounding(
	struct webaudio_live *live)
{
	int sounding;
	int closing;
	int active;

	(void)wb_static_mutex_lock(&live_lock);

	/* A live held, closing or of a closing context makes no sound. */
	sounding = 0;
	closing = webaudio_context_closing(live->context);
	if (live->running && !live->closing && !closing) {
		active = webaudio_graph_active(live->context->graph);
		if (active)
			sounding = 1;
	}

	wb_static_mutex_unlock(&live_lock);

	/* Reports whether it sounds. */
	return sounding;
}

/*
 * Ends a live without a wait.
 */
void
webaudio_live_close(
	struct webaudio_live *live)
{
	unsigned threaded;

	/* Nothing to close. */
	if (live == NULL)
		return;

	(void)wb_static_mutex_lock(&live_lock);

	/* A threaded live is taken apart by the thread, which is stirred to do it now. */
	live->closing = 1;
	threaded = live->flags & WEBAUDIO_LIVE_THREADED;
	live_stir_locked(live);

	wb_static_mutex_unlock(&live_lock);

	/* One without a thread has nobody else turning it. */
	if (threaded == 0)
		live_destroy(live);
}

/*
 * Holds a threaded live.
 */
int
webaudio_live_keep(
	struct webaudio_live *live)
{
	/* One without a thread is taken apart by its close at once. */
	if (live == NULL || (live->flags & WEBAUDIO_LIVE_THREADED) == 0)
		return EINVAL;

	(void)wb_static_mutex_lock(&live_lock);

	live->holds++;

	wb_static_mutex_unlock(&live_lock);

	/* Succeeded: it stays until the drop. */
	return 0;
}

/*
 * Lets a hold of a live go; the last one of a closed live that the thread has
 * left takes it apart.
 */
void
webaudio_live_drop(
	struct webaudio_live *live)
{
	int last;

	/* Nothing held. */
	if (live == NULL)
		return;

	(void)wb_static_mutex_lock(&live_lock);

	/*
	 * One still on the list is the thread's to take apart; one it left has
	 * no turn under way and no taker, so nothing else reaches it.
	 */
	live->holds--;
	last = 0;
	if (live->holds == 0 && live->retired)
		last = 1;

	/* A closing one still on the list is looked at again, now that nothing holds it. */
	if (live->holds == 0 && live->closing && !live->retired)
		live_stir_locked(live);

	wb_static_mutex_unlock(&live_lock);

	/* Closing the source and the context, with no lock held. */
	if (last)
		live_destroy(live);
}

/*
 * Takes a threaded live over from the engine's thread.
 */
int
webaudio_live_take(
	struct webaudio_live *live,
	void (*wake)(void *owner),
	void *owner)
{
	/* Only a live with a thread is taken: one without is turned by its owner already. */
	if (live == NULL || wake == NULL || (live->flags & WEBAUDIO_LIVE_THREADED) == 0)
		return EINVAL;

	(void)wb_static_mutex_lock(&live_lock);

	/* One taker at a time. */
	if (live->taken) {
		wb_static_mutex_unlock(&live_lock);
		return EBUSY;
	}

	/* The thread passes over it from its next walk on. */
	live->taken = 1;
	live->wake = wake;
	live->owner = owner;

	wb_static_mutex_unlock(&live_lock);

	/* Succeeded: the caller turns it. */
	return 0;
}

/*
 * Gives a live taken one turn at a monotonic time.
 */
uint32_t
webaudio_live_turn(
	struct webaudio_live *live,
	uint64_t now_ns)
{
	uint32_t wait;

	(void)wb_static_mutex_lock(&live_lock);

	/*
	 * A closed one is given back; one the engine's thread is still turning
	 * is asked again shortly; else it has the thread's work.
	 */
	if (live->closing) {
		wait = WEBAUDIO_LIVE_OVER;
	} else if (live->turning) {
		wait = LIVE_WAIT_MIN_MS;
	} else {
		live->turning = 1;
		wait = live_turn(live, now_ns);
		live->turning = 0;
	}

	wb_static_mutex_unlock(&live_lock);

	/* Reports when the next turn is wanted. */
	return wait;
}

/*
 * Gives a live taken back to the engine's thread.
 */
void
webaudio_live_give(
	struct webaudio_live *live)
{
	(void)wb_static_mutex_lock(&live_lock);

	/* The thread goes on with it, or takes it apart when it was closed. */
	live->taken = 0;
	live->wake = NULL;
	live->owner = NULL;
	live_stir_locked(live);

	wb_static_mutex_unlock(&live_lock);
}

/*
 * Gives a live without a thread one turn at a monotonic time.
 */
void
webaudio_live_pump(
	struct webaudio_live *live,
	uint64_t now_ns)
{
	(void)wb_static_mutex_lock(&live_lock);

	(void)live_turn(live, now_ns);

	wb_static_mutex_unlock(&live_lock);
}

/* Makes the thread's wake and the thread, once each; the lock is held. */
static int
live_thread_ready(
	void)
{
	int error;

	/* The wake, before the thread that waits on it. */
	if (!live_wake_made) {
		error = wb_cond_init(&live_wake);
		if (error != 0)
			return error;
		live_wake_made = 1;
	}

	/* The thread, which stays as long as the process. */
	if (!live_thread_started) {
		error = wb_thread_start("browser-webaudio", 0, live_thread_run, NULL, &live_thread);
		if (error != 0)
			return error;
		live_thread_started = 1;
	}

	/* Succeeded: the thread is there. */
	return 0;
}

/* The thread: walks the threaded lives, then sleeps until the soonest needs a turn or a call stirs it. */
static void
live_thread_run(
	void *argument)
{
	uint32_t wait;

	(void)argument;

	/* The lock is held but while a quantum is computed, a live taken apart, or the thread sleeps. */
	(void)wb_static_mutex_lock(&live_lock);

	/* One walk after another, as long as the process. */
	for (;;) {
		wait = live_turns();

		/* A call during the walk asks for another at once. */
		if (live_stirred)
			continue;

		/* Sleeps until the soonest live needs a turn, or for good when none does. */
		if (wait == LIVE_WAIT_NONE) {
			wb_cond_wait(&live_wake, &live_lock.mutex);
		} else {
			(void)wb_cond_wait_for(&live_wake, &live_lock.mutex, wait);
		}
	}
}

/* Gives each threaded live a turn and takes apart the closing ones; reports the soonest wait.  The lock is held. */
static uint32_t
live_turns(
	void)
{
	struct webaudio_live *live;
	struct webaudio_live *next;
	uint64_t now;
	uint32_t wait;
	uint32_t one;

	/* What a call asks from now on is for the next walk. */
	live_stirred = 0;
	wait = LIVE_WAIT_NONE;

	/* Walks the list, which only this thread takes lives from. */
	for (live = live_list; live != NULL; live = next) {
		/* One taken over is its taker's to turn, and stays here until given back. */
		if (live->taken) {
			next = live->next;
			continue;
		}

		/* A closed one that is held is left to the last drop. */
		if (live->closing && live->holds != 0) {
			next = live->next;
			live_leave(live);
			continue;
		}

		/* A closed one that nothing holds is taken apart. */
		if (live->closing) {
			next = live->next;
			live_unlink(live);

			/* Closing the source and the context waits for no other live. */
			wb_static_mutex_unlock(&live_lock);
			live_destroy(live);
			(void)wb_static_mutex_lock(&live_lock);
			continue;
		}

		/* Gives it its turn and keeps the soonest wait asked. */
		now = wb_os_monotonic_ns();
		live->turning = 1;
		one = live_turn(live, now);
		live->turning = 0;
		if (one < wait)
			wait = one;
		next = live->next;
	}

	/* Reports the soonest. */
	return wait;
}

/* Takes a live off the list of the threaded ones; the lock is held. */
static void
live_unlink(
	const struct webaudio_live *live)
{
	struct webaudio_live **link;

	/* Finds the link that names it and passes over it. */
	link = &live_list;
	while (*link != NULL && *link != live)
		link = &(*link)->next;
	if (*link == live)
		*link = live->next;
}

/* Takes a closed live that is held off the list, its source held; the lock is held. */
static void
live_leave(
	struct webaudio_live *live)
{
	live_hold(live);
	live_unlink(live);
	live->retired = 1;
}

/* Closes a live's source, lets its context go and frees it; nothing else reaches it. */
static void
live_destroy(
	struct webaudio_live *live)
{
	/* The source first: its writer writes no more, and the context goes after it. */
	wb_audio_source_close(live->source);
	webaudio_resample_destroy(live->resample);
	webaudio_context_release(live->context);
	free(live->resampled);
	free(live->held);
	free(live);
}

/*
 * One turn of a live at a monotonic time: the thread's whole work for it.
 * Reports how long until the next turn is wanted (ms), or LIVE_WAIT_NONE.
 * The lock is held, and let go only while a quantum is computed.
 */
static uint32_t
live_turn(
	struct webaudio_live *live,
	uint64_t now_ns)
{
	uint64_t computed;
	uint32_t wait;
	int closing;
	int active;
	int blocked;

	/* The clock never goes back. */
	if (now_ns < live->now_ns)
		now_ns = live->now_ns;
	live->now_ns = now_ns;
	live->told = 0;

	/* A live held, or of a closing context, holds its source; its time stands still. */
	closing = webaudio_context_closing(live->context);
	if (!live->running || closing) {
		live_hold(live);
		return LIVE_WAIT_NONE;
	}

	/* How long nothing has run. */
	active = webaudio_graph_active(live->context->graph);
	if (active) {
		live->quiet = 0;
	} else if (!live->quiet) {
		live->quiet = 1;
		live->quiet_since_ns = now_ns;
	}

	/* A resting live goes on by the clock until something runs; then it writes from the next quantum. */
	if (live->resting) {
		if (!active) {
			live_rest_go_on(live);
			if (live->resting)
				return LIVE_WAIT_REST_MS;
		} else {
			computed = webaudio_graph_frame(live->context->graph);
			live_rest_end(live, computed);
		}
	} else if (live->quiet && now_ns - live->quiet_since_ns >= LIVE_QUIET_NS) {
		live_rest_begin(live);
		return LIVE_WAIT_REST_MS;
	}

	/* Writes what the mixer's taking calls for. */
	live_write(live, &blocked);

	/* Reports when the next turn is wanted. */
	wait = live_sleep(live, blocked);
	return wait;
}

/* Holds the source of a live that does not run; the lock is held. */
static void
live_hold(
	struct webaudio_live *live)
{
	uint64_t computed;

	/* A rest ends here, so that the time held is not computed later. */
	if (live->resting) {
		computed = webaudio_graph_frame(live->context->graph);
		live_rest_end(live, computed);
	}

	/* The source stands where it was heard. */
	if (live->playing) {
		wb_audio_source_play(live->source, 0);
		live->playing = 0;
	}
	live->writing = 0;
	live->quiet = 0;
}

/* Begins a rest: the source, which holds only silence by now, is held and emptied.  The lock is held. */
static void
live_rest_begin(
	struct webaudio_live *live)
{
	wb_audio_source_play(live->source, 0);
	wb_audio_source_flush(live->source);
	live->playing = 0;
	live->writing = 0;
	live->held_count = 0;

	/* The clock moves the context's time on from now. */
	live->resting = 1;
	live->rest_since_ns = live->now_ns;
	live->rest_frames = 0;
}

/* Ends a rest: what is written from here on begins at the frame given.  The lock is held. */
static void
live_rest_end(
	struct webaudio_live *live,
	uint64_t base_frame)
{
	live->resting = 0;
	live->quiet = 0;
	live->base_frame = base_frame;
	live->held_count = 0;

	/* The new sound does not follow what was thrown away. */
	if (live->resample != NULL)
		webaudio_resample_reset(live->resample);
}

/*
 * Computes what the clock has passed since a rest began, throwing the sound
 * away; a quantum in which something began to run is written, and ends the
 * rest.  The lock is held.
 */
static void
live_rest_go_on(
	struct webaudio_live *live)
{
	uint64_t due;
	uint64_t computed;
	double seconds;
	double rate;
	int active;
	int closing;

	/* The frames the clock has passed; a long stall is not computed for. */
	rate = live->context->rate;
	seconds = (double)(live->now_ns - live->rest_since_ns) / 1.0e9;
	due = (uint64_t)(seconds * rate);
	if (due > live->rest_frames + (uint64_t)rate)
		live->rest_frames = due - (uint64_t)rate;

	/* One quantum at a time, looking at what was asked in between. */
	while (live->rest_frames + WEBAUDIO_QUANTUM <= due) {
		live_compute(live);
		live->rest_frames += WEBAUDIO_QUANTUM;

		closing = webaudio_context_closing(live->context);
		if (closing || live->closing || !live->running)
			return;

		/* What began to run sounds in this quantum, which is kept. */
		active = webaudio_graph_active(live->context->graph);
		if (active) {
			computed = webaudio_graph_frame(live->context->graph);
			live_rest_end(live, computed - WEBAUDIO_QUANTUM);
			live_convert(live);
			return;
		}
	}
}

/*
 * Writes quanta until the source has its target of frames the mixer has not
 * taken; blocked says the source took less than it was given.  The lock is
 * held.
 */
static void
live_write(
	struct webaudio_live *live,
	int *blocked)
{
	size_t waiting;
	size_t goal;
	size_t produced;
	int flushed;
	int closing;

	*blocked = 0;

	/* A source found empty was a gap: more is kept ahead from now on. */
	if (live->writing && live->held_count == 0) {
		waiting = wb_audio_source_waiting(live->source);
		if (waiting == 0) {
			live->target *= 2U;
			if (live->target > LIVE_TARGET_MAX)
				live->target = LIVE_TARGET_MAX;
		}
	}

	/* A source that begins to play also gives the mixer its lead, which it takes at once. */
	goal = live->target;
	if (!live->playing)
		goal += WB_AUDIO_LEAD_FRAMES;

	/* What a source would not take before goes first; then a quantum at a time. */
	produced = 0;
	for (;;) {
		flushed = live_flush_held(live);
		if (!flushed) {
			*blocked = 1;
			break;
		}
		waiting = wb_audio_source_waiting(live->source);
		if (waiting >= goal || produced >= goal)
			break;

		live_compute(live);
		live_convert(live);
		produced += live->held_count;

		/* A hold or a close asked meanwhile is taken up at the next turn. */
		closing = webaudio_context_closing(live->context);
		if (closing || live->closing || !live->running)
			return;
	}

	/* The source plays once it has its sound. */
	if (!live->playing) {
		wb_audio_source_play(live->source, 1);
		live->playing = 1;
	}
	live->writing = 1;
}

/* Writes what is held to the source; 1 when all of it was taken.  The lock is held. */
static int
live_flush_held(
	struct webaudio_live *live)
{
	size_t taken;

	/* Nothing held. */
	if (live->held_count == 0)
		return 1;

	/* As many as the source has room for. */
	taken = wb_audio_source_write(live->source, live->held + live->held_start * WB_AUDIO_CHANNELS, live->held_count);
	live->held_start += taken;
	live->held_count -= taken;
	if (live->held_count != 0)
		return 0;

	/* Succeeded: the source has all of it. */
	return 1;
}

/*
 * Computes the next quantum into left and right with the lock let go, and
 * tells of a source that ended, once a turn, and of a script processor's
 * block that waits.  The lock is held before and after.
 */
static void
live_compute(
	struct webaudio_live *live)
{
	float *planes[2];
	uint64_t lead_ns;
	size_t ahead;
	int ended;
	int ready;

	/* The graph writes its two channels into the live's arrays. */
	planes[0] = live->left;
	planes[1] = live->right;

	/* This quantum is heard after what the source holds and what the mixer keeps ahead of the output. */
	ahead = wb_audio_source_waiting(live->source) + WB_AUDIO_LEAD_FRAMES;
	lead_ns = (uint64_t)ahead * 1000000000ULL / WB_AUDIO_RATE;

	wb_static_mutex_unlock(&live_lock);

	webaudio_graph_set_lead(live->context->graph, lead_ns);
	webaudio_graph_render(live->context->graph, planes);

	/* The thread of the scripts is told of the ended sources; told is this turn's alone. */
	if (!live->told) {
		ended = webaudio_graph_has_ended(live->context->graph);
		if (ended) {
			webaudio_context_tell(live->context, WEBAUDIO_NEWS_ENDED);
			live->told = 1;
		}
	}

	/* And of a block a script processor filled, which the computing does not wait for. */
	ready = webaudio_graph_script_ready(live->context->graph);
	if (ready)
		webaudio_context_tell(live->context, WEBAUDIO_NEWS_SCRIPT);

	(void)wb_static_mutex_lock(&live_lock);
}

/* Makes the quantum computed into samples of the mixer's rate, held to be written.  The lock is held. */
static void
live_convert(
	struct webaudio_live *live)
{
	size_t frames;
	size_t frame;

	/* At the mixer's rate the channels are put side by side; else the rate is changed. */
	if (live->resample != NULL) {
		frames = webaudio_resample_take(live->resample, live->left, live->right, WEBAUDIO_QUANTUM, live->resampled);
	} else {
		frames = WEBAUDIO_QUANTUM;
		for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++) {
			live->resampled[frame * 2U] = live->left[frame];
			live->resampled[frame * 2U + 1U] = live->right[frame];
		}
	}

	/* Each float becomes a sample. */
	for (frame = 0; frame < frames * WB_AUDIO_CHANNELS; frame++)
		live->held[frame] = live_sample(live->resampled[frame]);
	live->held_start = 0;
	live->held_count = frames;
}

/* A float as a 16-bit sample: cut at full scale, the nearest whole, a NaN silent. */
static int16_t
live_sample(
	float value)
{
	float scaled;

	/* A NaN is silence. */
	if (value != value)
		return 0;

	/* Cut at full scale. */
	if (value > 1.0f)
		value = 1.0f;
	if (value < -1.0f)
		value = -1.0f;

	/* Rounded to the nearest, halves away from zero. */
	scaled = value * LIVE_SAMPLE_MAX;
	if (scaled >= 0.0f)
		return (int16_t)(scaled + 0.5f);

	/* A negative value rounds the other way. */
	return (int16_t)(scaled - 0.5f);
}

/* Works out how long until a writing live wants its next turn: before half its target is taken.  The lock is held. */
static uint32_t
live_sleep(
	const struct webaudio_live *live,
	int blocked)
{
	size_t waiting;
	size_t half;
	uint32_t wait;

	/* A source that takes no more is asked again at the longest wait. */
	if (blocked)
		return LIVE_WAIT_MAX_MS;

	/* The time the mixer takes to get down to half the target. */
	waiting = wb_audio_source_waiting(live->source);
	half = live->target / 2U;
	wait = LIVE_WAIT_MIN_MS;
	if (waiting > half)
		wait = (uint32_t)((waiting - half) / LIVE_FRAMES_PER_MS);
	if (wait < LIVE_WAIT_MIN_MS)
		wait = LIVE_WAIT_MIN_MS;
	if (wait > LIVE_WAIT_MAX_MS)
		wait = LIVE_WAIT_MAX_MS;

	/* Reports the wait. */
	return wait;
}

/* Stirs the thread for a threaded live; the lock is held. */
static void
live_stir_locked(
	struct webaudio_live *live)
{
	/* A live without a thread is turned by its owner. */
	if ((live->flags & WEBAUDIO_LIVE_THREADED) == 0)
		return;

	/* One taken over is turned by its taker. */
	if (live->taken) {
		live->wake(live->owner);
		return;
	}

	live_stirred = 1;
	wb_cond_signal(&live_wake);
}
