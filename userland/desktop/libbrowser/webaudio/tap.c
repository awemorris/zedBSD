/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The tap of a media element's sound and the node that plays it (tap.h).
 *
 * Each quantum the node takes frames at the mixer's rate from the element's
 * diverted source, 128 at a time, changes their rate to the graph's when it
 * differs, and gives two channels, or one of silence when there are none.
 * A shortage is silence, and nothing is taken twice to catch up.  While it
 * sounds and feeds something, it lingers, so that the graph counts as running
 * and its context goes on computing it.
 *
 * Locks: the graph's is held while the node works; the tap's is taken inside
 * it, and the source's inside the tap's.  The page's side takes the tap's
 * alone, so a source is never closed while the node reads it.
 */

#include "webaudio/tap.h"

#include "base/audio.h"
#include "base/thread.h"
#include "webaudio/node.h"
#include "webaudio/resample.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* Nanoseconds in a second. */
#define TAP_NS_PER_SECOND	1.0e9

/*
 * A tap: the source read now and whether a script may hear it.  It lives
 * while anything holds it.
 */
struct webaudio_tap {
	struct wb_mutex lock;			/* guards source and clean */
	int references;				/* atomic */
	struct wb_audio_source *source;		/* NULL between the element's engines */
	int clean;				/* else the frames are given as 0 */
};

/* The node of a tap: the frames of the graph's rate taken and not given yet. */
struct media_node {
	struct webaudio_node node;
	struct webaudio_tap *tap;		/* kept */
	struct webaudio_resample *resample;	/* NULL at the mixer's rate */
	float *held;				/* the frames, interleaved */
	size_t held_count;
};

static size_t tap_take(struct webaudio_tap *tap, float *frames, size_t count, uint64_t lead_ns);
static int media_open(struct webaudio_node *node);
static void media_close(struct webaudio_node *node);
static void media_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);
static size_t media_pull(struct media_node *media, const struct webaudio_quantum *quantum);
static void media_give(struct media_node *media, size_t frames);
static void media_silence(struct media_node *media);
static void media_linger(struct media_node *media, int sounding);

/* The node: no inputs, one output of what the element gives. */
const struct webaudio_kind webaudio_kind_media = {
	"media-source", 0, 1, sizeof(struct media_node), 0, media_open, media_close, media_process, NULL, 0, 0
};

/*
 * Makes a tap with no source, held once.
 *
 * Returns 0 with *tap, EINVAL, ENOMEM, or what the making of its lock
 * returned (ENOTSUP without the program's threads).
 */
int
webaudio_tap_create(
	struct webaudio_tap **tap)
{
	struct webaudio_tap *made;
	int error;

	/* A place for the result. */
	if (tap == NULL)
		return EINVAL;
	*tap = NULL;

	/* A tap with no source, whose sound no script hears until it is told so. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->references = 1;

	/* Makes its lock. */
	error = wb_mutex_init(&made->lock);
	if (error != 0) {
		free(made);
		return error;
	}

	/* Succeeded: the caller holds the tap. */
	*tap = made;
	return 0;
}

/*
 * Takes one more hold on a tap.
 */
struct webaudio_tap *
webaudio_tap_keep(
	struct webaudio_tap *tap)
{
	/* Nothing to hold. */
	if (tap == NULL)
		return NULL;

	(void)portable_atomic_add_fetch(&tap->references, 1, PORTABLE_RELAXED);

	/* The same tap, held once more. */
	return tap;
}

/*
 * Lets go of one hold; the last one frees the tap (not its source, which the
 * page's side closes).
 */
void
webaudio_tap_release(
	struct webaudio_tap *tap)
{
	int left;

	/* Nothing held. */
	if (tap == NULL)
		return;

	/* Another holder remains. */
	left = portable_atomic_sub_fetch(&tap->references, 1, PORTABLE_ACQ_REL);
	if (left != 0)
		return;

	/* The last holder frees it. */
	wb_mutex_destroy(&tap->lock);
	free(tap);
}

/*
 * Sets the source the node reads, or none.
 */
void
webaudio_tap_source(
	struct webaudio_tap *tap,
	struct wb_audio_source *source)
{
	/* A read under way ends before this returns, so the old source may then be closed. */
	wb_mutex_lock(&tap->lock);

	tap->source = source;

	wb_mutex_unlock(&tap->lock);
}

/*
 * Tells whether a script may hear the sound.
 */
void
webaudio_tap_clean(
	struct webaudio_tap *tap,
	int clean)
{
	wb_mutex_lock(&tap->lock);

	tap->clean = 0;
	if (clean != 0)
		tap->clean = 1;

	wb_mutex_unlock(&tap->lock);
}

/* Takes up to count frames of the tap's source, as 0 when no script may hear them; 0 frames without a source. */
static size_t
tap_take(
	struct webaudio_tap *tap,
	float *frames,
	size_t count,
	uint64_t lead_ns)
{
	size_t taken;

	wb_mutex_lock(&tap->lock);

	/* The source's frames, which go on whether they may be heard or not. */
	taken = 0;
	if (tap->source != NULL)
		taken = wb_audio_source_take(tap->source, frames, count, lead_ns);
	if (taken > 0 && !tap->clean)
		memset(frames, 0, taken * WB_AUDIO_CHANNELS * sizeof(float));

	wb_mutex_unlock(&tap->lock);

	/* Reports the frames taken. */
	return taken;
}

/* Prepares a node over its tap: the change of rate where the graph's differs, and room for the frames. */
static int
media_open(
	struct webaudio_node *node)
{
	struct media_node *media;
	size_t room;
	double rate;
	int error;

	/* A tap to read. */
	media = (struct media_node *)node;
	if (node->setting == NULL)
		return EINVAL;

	/* The change from the mixer's rate, when the graph's differs. */
	rate = webaudio_graph_rate(node->graph);
	room = WEBAUDIO_QUANTUM;
	if (rate != (double)WB_AUDIO_RATE) {
		error = webaudio_resample_create((double)WB_AUDIO_RATE, rate, &media->resample);
		if (error != 0)
			return error;
		room = webaudio_resample_room(media->resample, WEBAUDIO_QUANTUM);
	}

	/* Less than a quantum is held when more is taken, so one quantum more than one take gives is enough. */
	media->held = calloc((room + WEBAUDIO_QUANTUM) * WB_AUDIO_CHANNELS, sizeof(float));
	if (media->held == NULL) {
		webaudio_resample_destroy(media->resample);
		media->resample = NULL;
		return ENOMEM;
	}

	/* The node holds the tap from here. */
	media->tap = webaudio_tap_keep((struct webaudio_tap *)node->setting);

	/* Succeeded: the node reads the tap. */
	return 0;
}

/* Lets go of what a node holds. */
static void
media_close(
	struct webaudio_node *node)
{
	struct media_node *media;

	media = (struct media_node *)node;
	webaudio_tap_release(media->tap);
	webaudio_resample_destroy(media->resample);
	free(media->held);
}

/* Gives the next quantum of the element's sound. */
static void
media_process(
	struct webaudio_node *node,
	const struct webaudio_quantum *quantum)
{
	struct media_node *media;
	size_t taken;
	size_t frames;

	/* Takes frames until a quantum is there or the source has no more. */
	media = (struct media_node *)node;
	taken = media_pull(media, quantum);

	/* What is there, a quantum of it at most. */
	frames = media->held_count;
	if (frames > WEBAUDIO_QUANTUM)
		frames = WEBAUDIO_QUANTUM;

	/* Nothing is silence, after which the change of rate starts afresh. */
	if (frames == 0) {
		media_silence(media);
		if (taken == 0 && media->resample != NULL)
			webaudio_resample_reset(media->resample);
		media_linger(media, 0);
		return;
	}

	/* The frames go out, and the node is kept computing while it sounds. */
	media_give(media, frames);
	media_linger(media, 1);
}

/*
 * Takes frames of the mixer's rate and keeps them at the graph's rate until a
 * quantum is held or a take comes short.  Returns the frames taken.
 */
static size_t
media_pull(
	struct media_node *media,
	const struct webaudio_quantum *quantum)
{
	float taken_frames[WEBAUDIO_QUANTUM * WB_AUDIO_CHANNELS];
	float left[WEBAUDIO_QUANTUM];
	float right[WEBAUDIO_QUANTUM];
	uint64_t lead_ns;
	size_t count;
	size_t total;
	size_t frame;
	size_t made;
	float *to;

	total = 0;
	while (media->held_count < WEBAUDIO_QUANTUM) {
		/* What is taken now is heard after what is held already. */
		lead_ns = quantum->lead_ns + (uint64_t)((double)media->held_count * TAP_NS_PER_SECOND / quantum->rate);
		count = tap_take(media->tap, taken_frames, WEBAUDIO_QUANTUM, lead_ns);
		total += count;

		/* Kept as they are at the mixer's rate, else at the graph's. */
		to = media->held + media->held_count * WB_AUDIO_CHANNELS;
		if (media->resample == NULL) {
			memcpy(to, taken_frames, count * WB_AUDIO_CHANNELS * sizeof(float));
			made = count;
		} else {
			for (frame = 0; frame < count; frame++) {
				left[frame] = taken_frames[frame * WB_AUDIO_CHANNELS];
				right[frame] = taken_frames[frame * WB_AUDIO_CHANNELS + 1U];
			}
			made = webaudio_resample_take(media->resample, left, right, count, to);
		}
		media->held_count += made;

		/* A short take is all there is now. */
		if (count < WEBAUDIO_QUANTUM)
			break;
	}

	/* Reports the frames taken. */
	return total;
}

/* Gives the first frames held in two channels, the rest of the quantum silence, and drops them. */
static void
media_give(
	struct media_node *media,
	size_t frames)
{
	struct webaudio_bus *output;
	size_t frame;
	size_t kept;
	int error;

	/* Two channels; without memory for them the quantum is silent and the frames go all the same. */
	output = &media->node.outputs[0].bus;
	error = webaudio_bus_set(output, WB_AUDIO_CHANNELS);
	if (error != 0) {
		media_silence(media);
	} else {
		webaudio_bus_silence(output);
		for (frame = 0; frame < frames; frame++) {
			output->samples[frame] = media->held[frame * WB_AUDIO_CHANNELS];
			output->samples[WEBAUDIO_QUANTUM + frame] = media->held[frame * WB_AUDIO_CHANNELS + 1U];
		}
		output->silent = 0;
	}

	/* What was not given waits for the next quantum. */
	kept = media->held_count - frames;
	memmove(media->held, media->held + frames * WB_AUDIO_CHANNELS, kept * WB_AUDIO_CHANNELS * sizeof(float));
	media->held_count = kept;
}

/* Makes the output one channel of silence, which every bus holds from the start. */
static void
media_silence(
	struct media_node *media)
{
	struct webaudio_bus *output;
	int error;

	output = &media->node.outputs[0].bus;
	error = webaudio_bus_set(output, 1);
	if (error != 0)
		return;
	webaudio_bus_silence(output);
}

/* Keeps the node computed while it sounds and feeds something, and lets it stop otherwise. */
static void
media_linger(
	struct media_node *media,
	int sounding)
{
	/* A node with a sound and a connection runs, as a source does. */
	if (sounding && media->node.outputs[0].first != NULL) {
		webaudio_graph_linger(&media->node);
		return;
	}

	/* A lingering one that has no more ends; its end is told to nobody. */
	if (media->node.lingering)
		webaudio_graph_finish(&media->node);
}
