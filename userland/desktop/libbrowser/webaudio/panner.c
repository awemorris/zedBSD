/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The panner of Web Audio (effect.h): it places a mono or stereo input in
 * space around the graph's listener, between left and right with the
 * specification's equal-power gains, and turns it down with its distance and
 * with the cone it faces.  The listener is computed before every panner of a
 * quantum.  Where all the values are still, the gains are worked out again
 * only when a value, the settings or the input's channels changed.
 */

#include "webaudio/effect.h"
#include "webaudio/node.h"
#include "webaudio/param.h"

#include <errno.h>
#include <float.h>
#include <math.h>
#include <string.h>

/* The panner's own parameters, and the values of its own and the listener's together. */
#define PANNER_PARAMS		6
#define PANNER_VALUES		(PANNER_PARAMS + WEBAUDIO_LISTENER_PARAMS)

/* The places of the vectors in those values: the panner's, then the listener's. */
#define PANNER_AT_SOURCE	0
#define PANNER_AT_FACING	3
#define PANNER_AT_LISTENER	PANNER_PARAMS
#define PANNER_AT_FORWARD	(PANNER_PARAMS + 3)
#define PANNER_AT_UP		(PANNER_PARAMS + 6)

/* A half turn and a quarter of a turn in radians. */
#define PANNER_PI		3.14159265358979323846
#define PANNER_QUARTER_TURN	1.57079632679489661923

/* A point or a direction in space. */
struct panner_vector {
	double x;
	double y;
	double z;
};

/*
 * What one set of the values gives: the factor of the distance and the cone,
 * cos and sin of a part of a quarter turn, and which side a stereo input
 * moves toward.
 */
struct panner_place {
	float gain;
	float left;
	float right;
	int leftward;			/* the source is straight ahead or to the left */
};

/*
 * A panner: its settings and, for values that stay, what they gave.  The
 * settings are written with the graph's lock held; the rest is the
 * computing thread's.
 */
struct panner_node {
	struct webaudio_node node;
	struct webaudio_space space;
	uint32_t version;		/* counts the changes of space */
	struct panner_place place;	/* holds for seen, seen_version and seen_mono, while placed */
	float seen[PANNER_VALUES];
	uint32_t seen_version;
	int seen_mono;
	int placed;
};

static int panner_open(struct webaudio_node *node);
static void panner_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);
static void panner_still(struct panner_node *panner, const float *const *tables, int mono);
static void panner_gather(const float *const *tables, const int *steady, uint32_t frame, float *values);
static void panner_place_of(const float *values, const struct webaudio_space *space, int mono, struct panner_place *place);
static double panner_azimuth(const struct panner_vector *source, const struct panner_vector *listener, const struct panner_vector *forward, const struct panner_vector *up);
static double panner_distance_gain(const struct webaudio_space *space, double distance);
static double panner_cone_gain(const struct webaudio_space *space, const struct panner_vector *source, const struct panner_vector *facing, const struct panner_vector *listener);
static void panner_apply(const struct panner_place *place, const struct webaudio_bus *input, struct webaudio_bus *output, uint32_t first, uint32_t last);
static void panner_vector_of(const float *values, struct panner_vector *vector);
static void panner_subtract(const struct panner_vector *from, const struct panner_vector *take, struct panner_vector *result);
static double panner_dot(const struct panner_vector *first, const struct panner_vector *second);
static void panner_cross(const struct panner_vector *first, const struct panner_vector *second, struct panner_vector *result);
static int panner_normalize(struct panner_vector *vector);
static double panner_degrees_between(const struct panner_vector *first, const struct panner_vector *second);
static void panner_mute(struct webaudio_bus *output);

/* The panner's parameters: where the source is and the direction it faces. */
static const struct webaudio_param_info panner_params[PANNER_PARAMS] = {
	{ "positionX", 0.0f, -FLT_MAX, FLT_MAX, 1 },
	{ "positionY", 0.0f, -FLT_MAX, FLT_MAX, 1 },
	{ "positionZ", 0.0f, -FLT_MAX, FLT_MAX, 1 },
	{ "orientationX", 1.0f, -FLT_MAX, FLT_MAX, 1 },
	{ "orientationY", 0.0f, -FLT_MAX, FLT_MAX, 1 },
	{ "orientationZ", 0.0f, -FLT_MAX, FLT_MAX, 1 }
};

const struct webaudio_kind webaudio_kind_panner = {
	"panner", 1, 1, sizeof(struct panner_node), 0, panner_open, NULL, panner_process, panner_params, PANNER_PARAMS, 0
};

/*
 * Gives a panner its distance model and cone.
 *
 * The next quantum works out the gains by them.
 */
int
webaudio_panner_set(
	struct webaudio_node *node,
	const struct webaudio_space *space)
{
	struct panner_node *panner;

	/* Only a panner has these settings. */
	if (node->kind != &webaudio_kind_panner)
		return EINVAL;
	panner = (struct panner_node *)node;

	/* Changes them with the computation held still, and marks what was worked out as old. */
	webaudio_graph_lock(node->graph);

	panner->space = *space;
	panner->version++;

	webaudio_graph_unlock(node->graph);

	/* Succeeded: the panner has its new settings. */
	return 0;
}

/* Takes at most two channels, hears the listener, and starts with the specification's settings. */
static int
panner_open(
	struct webaudio_node *node)
{
	struct panner_node *panner;

	node->channel_count = 2;
	node->count_mode = WEBAUDIO_COUNT_CLAMPED_MAX;
	node->interpretation = WEBAUDIO_SPEAKERS;
	node->hears = 1;

	/* The inverse model from 1, and a cone all round. */
	panner = (struct panner_node *)node;
	panner->space.model = WEBAUDIO_DISTANCE_INVERSE;
	panner->space.reference = 1.0;
	panner->space.most = 10000.0;
	panner->space.rolloff = 1.0;
	panner->space.inner = 360.0;
	panner->space.outer = 360.0;
	panner->space.outer_gain = 0.0;

	/* Succeeded: nothing to allocate. */
	return 0;
}

/* Places the input between the two channels of the output, by the values of the quantum. */
static void
panner_process(
	struct webaudio_node *node,
	const struct webaudio_quantum *quantum)
{
	struct panner_node *panner;
	struct webaudio_listener *listener;
	const struct webaudio_bus *input;
	struct webaudio_bus *output;
	const float *tables[PANNER_VALUES];
	int steady[PANNER_VALUES];
	float values[PANNER_VALUES];
	struct panner_place place;
	uint32_t index;
	uint32_t frame;
	int constant;
	int mono;
	int error;

	panner = (struct panner_node *)node;
	listener = (struct webaudio_listener *)webaudio_graph_listener(node->graph);

	/* The panner's values of the quantum, computed whatever comes in. */
	for (index = 0; index < PANNER_PARAMS; index++) {
		steady[index] = webaudio_param_compute(&node->params[index], quantum);
		tables[index] = node->params[index].values;
	}

	/* The listener's, which it computed before this node. */
	for (index = 0; index < WEBAUDIO_LISTENER_PARAMS; index++) {
		steady[PANNER_PARAMS + index] = listener->steady[index];
		tables[PANNER_PARAMS + index] = listener->node.params[index].values;
	}

	/* Silence in is one channel of silence out; there is no tail. */
	input = &node->inputs[0].bus;
	output = &node->outputs[0].bus;
	if (input->silent) {
		panner_mute(output);
		return;
	}

	/* The output is otherwise always two channels. */
	error = webaudio_bus_set(output, 2);
	if (error != 0) {
		panner_mute(output);
		return;
	}
	mono = 0;
	if (input->channels == 1)
		mono = 1;

	/* Whether every value holds for the whole quantum. */
	constant = 1;
	for (index = 0; index < PANNER_VALUES; index++) {
		if (!steady[index])
			constant = 0;
	}

	/* Still values give one place for the quantum, kept while nothing changes. */
	if (constant) {
		panner_still(panner, tables, mono);
		panner_apply(&panner->place, input, output, 0, WEBAUDIO_QUANTUM);
		output->silent = 0;
		return;
	}

	/* Changing values are followed frame by frame, and nothing is kept. */
	for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++) {
		panner_gather(tables, steady, frame, values);
		panner_place_of(values, &panner->space, mono, &place);
		panner_apply(&place, input, output, frame, frame + 1U);
	}
	panner->placed = 0;
	output->silent = 0;
}

/* Works out the panner's place again, unless the values, the settings and the channels are those it has it for. */
static void
panner_still(
	struct panner_node *panner,
	const float *const *tables,
	int mono)
{
	float values[PANNER_VALUES];
	uint32_t index;
	int differ;

	/* The first value of each parameter is its value for the quantum. */
	for (index = 0; index < PANNER_VALUES; index++)
		values[index] = tables[index][0];

	/* What was worked out last still holds. */
	if (panner->placed && panner->seen_version == panner->version && panner->seen_mono == mono) {
		differ = memcmp(values, panner->seen, sizeof(values));
		if (differ == 0)
			return;
	}

	panner_place_of(values, &panner->space, mono, &panner->place);
	memcpy(panner->seen, values, sizeof(values));
	panner->seen_version = panner->version;
	panner->seen_mono = mono;
	panner->placed = 1;
}

/* Takes the values of one frame: a parameter that holds has one for them all. */
static void
panner_gather(
	const float *const *tables,
	const int *steady,
	uint32_t frame,
	float *values)
{
	uint32_t index;

	for (index = 0; index < PANNER_VALUES; index++) {
		if (steady[index]) {
			values[index] = tables[index][0];
		} else {
			values[index] = tables[index][frame];
		}
	}
}

/* Works out the gains of one set of values, for a mono or a stereo input. */
static void
panner_place_of(
	const float *values,
	const struct webaudio_space *space,
	int mono,
	struct panner_place *place)
{
	struct panner_vector source;
	struct panner_vector facing;
	struct panner_vector listener;
	struct panner_vector forward;
	struct panner_vector up;
	struct panner_vector offset;
	double azimuth;
	double distance;
	double away;
	double cone;
	double part;

	/* The points and directions of the values. */
	panner_vector_of(values + PANNER_AT_SOURCE, &source);
	panner_vector_of(values + PANNER_AT_FACING, &facing);
	panner_vector_of(values + PANNER_AT_LISTENER, &listener);
	panner_vector_of(values + PANNER_AT_FORWARD, &forward);
	panner_vector_of(values + PANNER_AT_UP, &up);

	/* Where the source is heard from, and how much the distance and the cone turn it down. */
	azimuth = panner_azimuth(&source, &listener, &forward, &up);
	panner_subtract(&source, &listener, &offset);
	distance = sqrt(panner_dot(&offset, &offset));
	away = panner_distance_gain(space, distance);
	cone = panner_cone_gain(space, &source, &facing, &listener);
	place->gain = (float)(away * cone);

	/* Which way a stereo input moves. */
	place->leftward = 0;
	if (azimuth <= 0.0)
		place->leftward = 1;

	/* The part of a quarter turn: over the whole range for mono, over one side for stereo. */
	if (mono) {
		part = (azimuth + 90.0) / 180.0;
	} else if (place->leftward) {
		part = (azimuth + 90.0) / 90.0;
	} else {
		part = azimuth / 90.0;
	}

	/* The equal-power pair. */
	place->left = (float)cos(part * PANNER_QUARTER_TURN);
	place->right = (float)sin(part * PANNER_QUARTER_TURN);
}

/* The azimuth of a source in degrees, from -90 (left) to 90 (right), folding what is behind to the front. */
static double
panner_azimuth(
	const struct panner_vector *source,
	const struct panner_vector *listener,
	const struct panner_vector *forward,
	const struct panner_vector *up)
{
	struct panner_vector toward;
	struct panner_vector right;
	struct panner_vector ahead;
	struct panner_vector above;
	struct panner_vector flat;
	double along;
	double azimuth;
	double front;
	int length;

	/* The direction from the listener to the source. */
	panner_subtract(source, listener, &toward);
	panner_normalize(&toward);

	/* The listener's right; forward and up along one line give none, and the source is in the middle. */
	panner_cross(forward, up, &right);
	length = panner_normalize(&right);
	if (!length)
		return 0.0;

	/* The listener's true up, at right angles to right and forward. */
	ahead = *forward;
	panner_normalize(&ahead);
	panner_cross(&right, &ahead, &above);

	/* The direction with its height taken out; straight above or below is the middle. */
	along = panner_dot(&toward, &above);
	flat.x = toward.x - above.x * along;
	flat.y = toward.y - above.y * along;
	flat.z = toward.z - above.z * along;
	length = panner_normalize(&flat);
	if (!length)
		return 0.0;

	/* The angle from the right, taken round to the back where it is behind. */
	azimuth = panner_degrees_between(&flat, &right);
	front = panner_dot(&flat, &ahead);
	if (front < 0.0)
		azimuth = 360.0 - azimuth;

	/* From the direction ahead instead. */
	if (azimuth >= 0.0 && azimuth <= 270.0) {
		azimuth = 90.0 - azimuth;
	} else {
		azimuth = 450.0 - azimuth;
	}

	/* A source behind sounds as its reflection in front. */
	if (azimuth < -180.0)
		azimuth = -180.0;
	if (azimuth > 180.0)
		azimuth = 180.0;
	if (azimuth < -90.0) {
		azimuth = -180.0 - azimuth;
	} else if (azimuth > 90.0) {
		azimuth = 180.0 - azimuth;
	}

	/* Reports the azimuth. */
	return azimuth;
}

/* How much a distance turns a sound down, by the model; a reference of 0 gives silence in the last two. */
static double
panner_distance_gain(
	const struct webaudio_space *space,
	double distance)
{
	double nearest;
	double farthest;
	double rolloff;
	double held;

	/* The straight line from the reference to the most, whichever is the smaller first. */
	if (space->model == WEBAUDIO_DISTANCE_LINEAR) {
		nearest = space->reference;
		farthest = space->most;
		if (nearest > farthest) {
			nearest = space->most;
			farthest = space->reference;
		}
		rolloff = space->rolloff;
		if (rolloff < 0.0)
			rolloff = 0.0;
		if (rolloff > 1.0)
			rolloff = 1.0;
		if (nearest == farthest)
			return 1.0 - rolloff;
		held = distance;
		if (held < nearest)
			held = nearest;
		if (held > farthest)
			held = farthest;
		return 1.0 - rolloff * (held - nearest) / (farthest - nearest);
	}

	/* The other two turn nothing down within the reference, and give nothing without one. */
	if (space->reference <= 0.0)
		return 0.0;
	held = distance;
	if (held < space->reference)
		held = space->reference;

	/* The exponential falls with a power of the ratio, the inverse with the distance past the reference. */
	if (space->model == WEBAUDIO_DISTANCE_EXPONENTIAL)
		return pow(held / space->reference, -space->rolloff);
	return space->reference / (space->reference + space->rolloff * (held - space->reference));
}

/* How much the cone turns a source down for where the listener is. */
static double
panner_cone_gain(
	const struct webaudio_space *space,
	const struct panner_vector *source,
	const struct panner_vector *facing,
	const struct panner_vector *listener)
{
	struct panner_vector toward;
	struct panner_vector front;
	double angle;
	double inner;
	double outer;
	double part;
	int length;

	/* No direction, or a cone all round, turns nothing down. */
	front = *facing;
	length = panner_normalize(&front);
	if (!length)
		return 1.0;
	if (space->inner == 360.0 && space->outer == 360.0)
		return 1.0;

	/* The angle between the source's direction and the way to the listener. */
	panner_subtract(listener, source, &toward);
	panner_normalize(&toward);
	angle = fabs(panner_degrees_between(&toward, &front));

	/* Within the inner cone, beyond the outer one, or in between. */
	inner = fabs(space->inner) / 2.0;
	outer = fabs(space->outer) / 2.0;
	if (angle <= inner)
		return 1.0;
	if (angle >= outer)
		return space->outer_gain;
	part = (angle - inner) / (outer - inner);

	/* Reports the gain between the two. */
	return (1.0 - part) + space->outer_gain * part;
}

/* Writes the frames from first up to last of the output by one place. */
static void
panner_apply(
	const struct panner_place *place,
	const struct webaudio_bus *input,
	struct webaudio_bus *output,
	uint32_t first,
	uint32_t last)
{
	const float *one;
	const float *two;
	float *left;
	float *right;
	uint32_t frame;

	/* A mono input is spread; a stereo one moves the far side toward the near one. */
	one = input->samples;
	left = output->samples;
	right = output->samples + WEBAUDIO_QUANTUM;
	if (input->channels == 1) {
		for (frame = first; frame < last; frame++) {
			left[frame] = one[frame] * place->left * place->gain;
			right[frame] = one[frame] * place->right * place->gain;
		}
		return;
	}
	two = input->samples + WEBAUDIO_QUANTUM;
	for (frame = first; frame < last; frame++) {
		if (place->leftward) {
			left[frame] = (one[frame] + two[frame] * place->left) * place->gain;
			right[frame] = two[frame] * place->right * place->gain;
		} else {
			left[frame] = one[frame] * place->left * place->gain;
			right[frame] = (one[frame] * place->right + two[frame]) * place->gain;
		}
	}
}

/* Reads a point or direction from three values. */
static void
panner_vector_of(
	const float *values,
	struct panner_vector *vector)
{
	vector->x = values[0];
	vector->y = values[1];
	vector->z = values[2];
}

/* The difference of two vectors. */
static void
panner_subtract(
	const struct panner_vector *from,
	const struct panner_vector *take,
	struct panner_vector *result)
{
	result->x = from->x - take->x;
	result->y = from->y - take->y;
	result->z = from->z - take->z;
}

/* The dot product of two vectors. */
static double
panner_dot(
	const struct panner_vector *first,
	const struct panner_vector *second)
{
	/* Reports the sum of the products. */
	return first->x * second->x + first->y * second->y + first->z * second->z;
}

/* The cross product of two vectors. */
static void
panner_cross(
	const struct panner_vector *first,
	const struct panner_vector *second,
	struct panner_vector *result)
{
	result->x = first->y * second->z - first->z * second->y;
	result->y = first->z * second->x - first->x * second->z;
	result->z = first->x * second->y - first->y * second->x;
}

/* Makes a vector of length 1; 0 and the vector as it is where it has no length. */
static int
panner_normalize(
	struct panner_vector *vector)
{
	double length;

	length = sqrt(panner_dot(vector, vector));
	if (length == 0.0)
		return 0;
	vector->x /= length;
	vector->y /= length;
	vector->z /= length;

	/* It has a direction. */
	return 1;
}

/* The angle in degrees, 0 to 180, between two vectors of length 1 or 0. */
static double
panner_degrees_between(
	const struct panner_vector *first,
	const struct panner_vector *second)
{
	double cosine;

	/* Rounding may carry the product just past the range of acos. */
	cosine = panner_dot(first, second);
	if (cosine > 1.0)
		cosine = 1.0;
	if (cosine < -1.0)
		cosine = -1.0;

	/* Reports the angle in degrees. */
	return 180.0 * acos(cosine) / PANNER_PI;
}

/* Makes an output one channel of silence. */
static void
panner_mute(
	struct webaudio_bus *output)
{
	int error;

	/* One channel always fits, as every bus holds one from the start. */
	error = webaudio_bus_set(output, 1);
	if (error != 0)
		return;
	webaudio_bus_silence(output);
}
