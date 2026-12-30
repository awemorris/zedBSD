/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The signal buses of Web Audio and how their channels are mixed (node.h).
 *
 * A bus keeps its channels one after another in one block, so that every
 * inner loop runs over one plain array.  The mixing rules are those of the
 * specification: "speakers" knows mono, stereo, quad (L R SL SR) and 5.1
 * (L R C LFE SL SR); every other pair, and "discrete", copies the channels of
 * the same number.
 */

#include "webaudio/node.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The square root of one half, the weight the specification gives a channel shared by two speakers. */
#define BUS_HALF_ROOT	0.70710678118654752f

/*
 * One speakers rule: a weighted sum of channels of the source, added to one
 * channel of the destination.
 */
struct bus_term {
	uint8_t to;
	uint8_t from;
	float weight;
};

/* The speakers rules of one pair of layouts, as a list of terms. */
struct bus_rule {
	uint32_t from;
	uint32_t to;
	uint32_t count;
	const struct bus_term *terms;
};

/* Mono to stereo and to quad: the front pair takes it. */
static const struct bus_term mono_to_front[] = {
	{ 0, 0, 1.0f },
	{ 1, 0, 1.0f }
};

/* Mono to 5.1: the centre takes it. */
static const struct bus_term mono_to_surround[] = {
	{ 2, 0, 1.0f }
};

/* Stereo to quad and to 5.1: the front pair. */
static const struct bus_term stereo_to_wide[] = {
	{ 0, 0, 1.0f },
	{ 1, 1, 1.0f }
};

/* Quad to 5.1: L R stay, SL SR move to their places. */
static const struct bus_term quad_to_surround[] = {
	{ 0, 0, 1.0f },
	{ 1, 1, 1.0f },
	{ 4, 2, 1.0f },
	{ 5, 3, 1.0f }
};

/* Stereo to mono: half of each. */
static const struct bus_term stereo_to_mono[] = {
	{ 0, 0, 0.5f },
	{ 0, 1, 0.5f }
};

/* Quad to mono: a quarter of each. */
static const struct bus_term quad_to_mono[] = {
	{ 0, 0, 0.25f },
	{ 0, 1, 0.25f },
	{ 0, 2, 0.25f },
	{ 0, 3, 0.25f }
};

/* Quad to stereo: half of the front and of the side of each side. */
static const struct bus_term quad_to_stereo[] = {
	{ 0, 0, 0.5f },
	{ 0, 2, 0.5f },
	{ 1, 1, 0.5f },
	{ 1, 3, 0.5f }
};

/* 5.1 to mono: the fronts at the square root of one half, the centre whole, the sides at half. */
static const struct bus_term surround_to_mono[] = {
	{ 0, 0, BUS_HALF_ROOT },
	{ 0, 1, BUS_HALF_ROOT },
	{ 0, 2, 1.0f },
	{ 0, 4, 0.5f },
	{ 0, 5, 0.5f }
};

/* 5.1 to stereo: the centre and the side at the square root of one half. */
static const struct bus_term surround_to_stereo[] = {
	{ 0, 0, 1.0f },
	{ 0, 2, BUS_HALF_ROOT },
	{ 0, 4, BUS_HALF_ROOT },
	{ 1, 1, 1.0f },
	{ 1, 2, BUS_HALF_ROOT },
	{ 1, 5, BUS_HALF_ROOT }
};

/* 5.1 to quad: the centre shared by the fronts, the sides as they are. */
static const struct bus_term surround_to_quad[] = {
	{ 0, 0, 1.0f },
	{ 0, 2, BUS_HALF_ROOT },
	{ 1, 1, 1.0f },
	{ 1, 2, BUS_HALF_ROOT },
	{ 2, 4, 1.0f },
	{ 3, 5, 1.0f }
};

/* Every speakers pair that is not a plain copy. */
static const struct bus_rule bus_rules[] = {
	{ 1, 2, 2, mono_to_front },
	{ 1, 4, 2, mono_to_front },
	{ 1, 6, 1, mono_to_surround },
	{ 2, 4, 2, stereo_to_wide },
	{ 2, 6, 2, stereo_to_wide },
	{ 4, 6, 4, quad_to_surround },
	{ 2, 1, 2, stereo_to_mono },
	{ 4, 1, 4, quad_to_mono },
	{ 4, 2, 4, quad_to_stereo },
	{ 6, 1, 5, surround_to_mono },
	{ 6, 2, 6, surround_to_stereo },
	{ 6, 4, 6, surround_to_quad }
};

static const struct bus_rule *bus_rule_find(uint32_t from, uint32_t to);
static void bus_term_add(struct webaudio_bus *to, uint32_t to_channel, const struct webaudio_bus *from, uint32_t from_channel, float weight);

/*
 * Gives a bus room for that many channels and that number of channels.
 *
 * The samples are not cleared: a bus whose number of channels changed is
 * not silent, and the caller clears it or writes it whole.
 */
int
webaudio_bus_set(
	struct webaudio_bus *bus,
	uint32_t channels)
{
	float *samples;
	size_t bytes;

	/* A signal has at least one channel and no more than the most. */
	if (channels == 0 || channels > WEBAUDIO_CHANNELS_MAX)
		return EINVAL;

	/* Grows the block where the channels do not fit; the old block stays on failure. */
	if (channels > bus->room) {
		bytes = (size_t)channels * WEBAUDIO_QUANTUM * sizeof(float);
		samples = realloc(bus->samples, bytes);
		if (samples == NULL)
			return ENOMEM;
		bus->samples = samples;
		bus->room = channels;
	}

	/* A new number of channels means the samples are not known to be silence. */
	if (channels != bus->channels) {
		bus->channels = channels;
		bus->silent = 0;
	}

	/* Succeeded: the bus carries that many channels. */
	return 0;
}

/*
 * Makes every sample of a bus 0 and marks it silent.
 */
void
webaudio_bus_silence(
	struct webaudio_bus *bus)
{
	size_t bytes;

	/* A silent bus holds zeros already. */
	if (bus->silent)
		return;

	bytes = (size_t)bus->channels * WEBAUDIO_QUANTUM * sizeof(float);
	memset(bus->samples, 0, bytes);
	bus->silent = 1;
}

/*
 * Adds one signal into another, mixing its channels to the other's number.
 */
void
webaudio_bus_add(
	struct webaudio_bus *to,
	const struct webaudio_bus *from,
	enum webaudio_interpretation how)
{
	const struct bus_rule *rule;
	const struct bus_term *term;
	uint32_t channel;
	uint32_t index;

	/* Silence adds nothing. */
	if (from->silent)
		return;
	to->silent = 0;

	/* A speakers pair with a rule of its own is mixed by its terms. */
	rule = NULL;
	if (how == WEBAUDIO_SPEAKERS)
		rule = bus_rule_find(from->channels, to->channels);
	if (rule != NULL) {
		/* Adds each weighted channel the rule names. */
		for (index = 0; index < rule->count; index++) {
			term = &rule->terms[index];
			bus_term_add(to, term->to, from, term->from, term->weight);
		}
		return;
	}

	/* Discrete: the channels of the same number; the rest is dropped or left. */
	for (channel = 0; channel < to->channels && channel < from->channels; channel++)
		bus_term_add(to, channel, from, channel, 1.0f);
}

/*
 * Frees the samples of a bus.
 */
void
webaudio_bus_release(
	struct webaudio_bus *bus)
{
	free(bus->samples);
	bus->samples = NULL;
	bus->channels = 0;
	bus->room = 0;
	bus->silent = 0;
}

/* Finds the speakers rule of a pair of numbers of channels, or NULL. */
static const struct bus_rule *
bus_rule_find(
	uint32_t from,
	uint32_t to)
{
	size_t index;

	/* Looks through the rules. */
	for (index = 0; index < sizeof(bus_rules) / sizeof(bus_rules[0]); index++) {
		if (bus_rules[index].from == from && bus_rules[index].to == to)
			return &bus_rules[index];
	}

	/* No rule: the pair is mixed as discrete. */
	return NULL;
}

/* Adds one channel, weighted, to another. */
static void
bus_term_add(
	struct webaudio_bus *to,
	uint32_t to_channel,
	const struct webaudio_bus *from,
	uint32_t from_channel,
	float weight)
{
	float *into;
	const float *source;
	uint32_t frame;

	into = to->samples + (size_t)to_channel * WEBAUDIO_QUANTUM;
	source = from->samples + (size_t)from_channel * WEBAUDIO_QUANTUM;

	/* A plain copy adds without a multiplication. */
	if (weight == 1.0f) {
		for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++)
			into[frame] += source[frame];
		return;
	}

	/* The float product, as the comparisons with the specification expect. */
	for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++)
		into[frame] += source[frame] * weight;
}
