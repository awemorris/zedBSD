/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The attributes of input and output of a WGSL module: the built-in values,
 * the locations, the interpolation and invariant of the parameters and results
 * of entry points and of the members of structures, and the locations that may
 * not be shared inside one structure.
 */

#include "wgsl/validate-internal.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The texts of the refusals. */
#define IO_NOT_KNOWN		"this built-in value is not known"
#define IO_BUILTIN_EXTENSION	"this built-in value needs an extension that is not available"
#define IO_BOTH			"a value has either a location or a built-in value"
#define IO_INTERPOLATION	"the interpolation must be perspective, linear or flat"
#define IO_SAMPLING		"this sampling does not fit the interpolation"
#define IO_NOT_LOCATED		"only a value with a location can be interpolated"
#define IO_NOT_POSITION		"only the position can be invariant"
#define IO_TYPE			"a value with a location must be a number or a vector of numbers"
#define IO_USED			"the location is already used"

/* The largest location kept, one below the number that says there is none. */
#define IO_MAX_LOCATION		(WGSL_NO_LOCATION - 1U)

/* A name of the source and the number it stands for. */
struct io_word {
	const char *word;
	uint8_t value;
};

/* One location of a structure's member, as it is compared with the others. */
struct io_place {
	int64_t location;
	uint32_t attribute;
};

/* The built-in values there are. */
static const struct io_word io_builtins[] = {
	{ "vertex_index", WGSL_IO_VERTEX_INDEX },
	{ "instance_index", WGSL_IO_INSTANCE_INDEX },
	{ "position", WGSL_IO_POSITION },
	{ "front_facing", WGSL_IO_FRONT_FACING },
	{ "frag_depth", WGSL_IO_FRAG_DEPTH },
	{ "sample_index", WGSL_IO_SAMPLE_INDEX },
	{ "sample_mask", WGSL_IO_SAMPLE_MASK },
	{ "local_invocation_id", WGSL_IO_LOCAL_INVOCATION_ID },
	{ "local_invocation_index", WGSL_IO_LOCAL_INVOCATION_INDEX },
	{ "global_invocation_id", WGSL_IO_GLOBAL_INVOCATION_ID },
	{ "workgroup_id", WGSL_IO_WORKGROUP_ID },
	{ "num_workgroups", WGSL_IO_NUM_WORKGROUPS }
};

/* The built-in values that need an extension this browser does not have. */
static const char *const io_extension_builtins[] = {
	"clip_distances",
	"primitive_index",
	"global_invocation_index",
	"workgroup_index",
	"subgroup_invocation_id",
	"subgroup_size",
	"subgroup_id",
	"num_subgroups"
};

/* The kinds of interpolation. */
static const struct io_word io_interpolations[] = {
	{ "perspective", WGSL_INTERPOLATION_PERSPECTIVE },
	{ "linear", WGSL_INTERPOLATION_LINEAR },
	{ "flat", WGSL_INTERPOLATION_FLAT }
};

/* Where an interpolated value may be sampled. */
static const struct io_word io_samplings[] = {
	{ "center", WGSL_SAMPLING_CENTER },
	{ "centroid", WGSL_SAMPLING_CENTROID },
	{ "sample", WGSL_SAMPLING_SAMPLE },
	{ "first", WGSL_SAMPLING_FIRST },
	{ "either", WGSL_SAMPLING_EITHER }
};

static int io_builtin(struct wgsl_validator *validator, uint32_t attribute, struct wgsl_io_attributes *io);
static int io_interpolate(struct wgsl_validator *validator, uint32_t attribute, struct wgsl_io_attributes *io);
static uint8_t io_look_up(const struct wgsl_module *module, uint32_t word, const struct io_word *words, size_t count);
static int io_word_is(const struct wgsl_module *module, uint32_t word, const char *text);
static int io_numbers(const struct wgsl_types *types, uint32_t type);
static int io_compare_places(const void *left, const void *right);

/*
 * Reads the attributes of input and output of a parameter, result or member of
 * a type, checking that they fit one another and the type, and lists what they
 * say.  The nodes are given in the order of their numbers, which keeps the
 * list sorted.
 */
int
wgsl_attribute_io(
	struct wgsl_validator *validator,
	uint32_t node,
	uint32_t type)
{
	const struct wgsl_node *nodes;
	struct wgsl_io_attributes io;
	uint32_t attribute;
	uint32_t builtin;
	uint32_t location;
	uint32_t interpolate;
	uint32_t invariant;
	uint32_t later;
	int64_t value;
	int numbers;
	int status;

	/* Nothing is said yet. */
	memset(&io, 0, sizeof(io));
	io.node = node;
	io.location = WGSL_NO_LOCATION;
	builtin = 0;
	location = 0;
	interpolate = 0;
	invariant = 0;

	/* Reads each attribute of input and output. */
	nodes = validator->module->nodes;
	for (attribute = nodes[node].attributes; attribute != 0U; attribute = nodes[attribute].next) {
		status = 0;
		switch (nodes[attribute].detail) {
		case WGSL_ATTRIBUTE_BUILTIN:
			builtin = attribute;
			status = io_builtin(validator, attribute, &io);
			break;
		case WGSL_ATTRIBUTE_LOCATION:
			location = attribute;
			status = wgsl_attribute_index(validator, attribute, &value);
			if (status != 0)
				break;
			if (value > (int64_t)IO_MAX_LOCATION)
				value = (int64_t)IO_MAX_LOCATION;
			io.location = (uint32_t)value;
			break;
		case WGSL_ATTRIBUTE_INTERPOLATE:
			interpolate = attribute;
			status = io_interpolate(validator, attribute, &io);
			break;
		case WGSL_ATTRIBUTE_INVARIANT:
			invariant = attribute;
			io.invariant = 1;
			break;
		default:
			break;
		}
		if (status != 0)
			return status;
	}

	/* A value with none of them is not listed. */
	if (builtin == 0U && location == 0U && interpolate == 0U && invariant == 0U)
		return 0;

	/* A value is found one way or the other. */
	if (builtin != 0U && location != 0U) {
		later = builtin;
		if (location > later)
			later = location;
		status = wgsl_validate_refuse(validator, later, IO_BOTH);
		return status;
	}

	/* Only what goes between the stages is interpolated. */
	if (interpolate != 0U && location == 0U) {
		status = wgsl_validate_refuse(validator, interpolate, IO_NOT_LOCATED);
		return status;
	}

	/* Only the position may be made the same in every run. */
	if (invariant != 0U && io.builtin != WGSL_IO_POSITION) {
		status = wgsl_validate_refuse(validator, invariant, IO_NOT_POSITION);
		return status;
	}

	/* A location holds numbers. */
	if (location != 0U) {
		numbers = io_numbers(&validator->checked->types, type);
		if (numbers == 0) {
			status = wgsl_validate_refuse(validator, location, IO_TYPE);
			return status;
		}
	}

	/* Lists what was said. */
	status = wb_vector_push(&validator->validated->io, &io);
	if (status != 0)
		return status;

	/* Succeeded: the value's input and output are listed. */
	return 0;
}

/*
 * Refuses a location that two members of one structure share.  The members
 * have been read already.
 */
int
wgsl_attribute_locations(
	struct wgsl_validator *validator,
	uint32_t structure)
{
	const struct wgsl_node *nodes;
	const struct io_place *items;
	struct wb_vector places;
	struct io_place place;
	uint32_t member;
	uint32_t attribute;
	uint32_t used;
	size_t index;
	int status;

	/* Gathers the location of every member that has one. */
	nodes = validator->module->nodes;
	wb_vector_init(&places, sizeof(struct io_place));
	status = 0;
	for (member = nodes[structure].a; member != 0U && status == 0; member = nodes[member].next) {
		for (attribute = nodes[member].attributes; attribute != 0U && status == 0; attribute = nodes[attribute].next) {
			if (nodes[attribute].detail != WGSL_ATTRIBUTE_LOCATION)
				continue;
			status = wgsl_attribute_index(validator, attribute, &place.location);
			if (status != 0)
				break;
			place.attribute = attribute;
			status = wb_vector_push(&places, &place);
		}
	}

	/* A failure leaves no list behind. */
	if (status != 0) {
		wb_vector_release(&places);
		return status;
	}

	/* Sorted, the members of one location are next to each other. */
	if (places.count > 1U)
		qsort(places.items, places.count, sizeof(struct io_place), io_compare_places);
	items = places.items;
	used = 0;
	for (index = 1U; index < places.count; index++) {
		if (items[index].location != items[index - 1U].location)
			continue;
		if (used == 0U || items[index].attribute < used)
			used = items[index].attribute;
	}
	wb_vector_release(&places);

	/* Refuses the first in the source that takes a location already taken. */
	if (used != 0U) {
		status = wgsl_validate_refuse(validator, nodes[used].a, IO_USED);
		return status;
	}

	/* Succeeded: each location is used once. */
	return 0;
}

/*
 * What the attributes of a PARAMETER, a RESULT or a MEMBER say, or NULL when it
 * has none of input and output.
 */
const struct wgsl_io_attributes *
wgsl_io_attributes_of(
	const struct wgsl_validated *validated,
	uint32_t node)
{
	const struct wgsl_io_attributes *items;
	size_t low;
	size_t high;
	size_t middle;

	/* The list is sorted by node. */
	items = validated->io.items;
	low = 0;
	high = validated->io.count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (items[middle].node == node)
			return &items[middle];

		/* Takes the half the node may be in. */
		if (items[middle].node < node)
			low = middle + 1U;
		else
			high = middle;
	}

	/* The node has none of them. */
	return NULL;
}

/* Reads the name of a builtin attribute. */
static int
io_builtin(
	struct wgsl_validator *validator,
	uint32_t attribute,
	struct wgsl_io_attributes *io)
{
	const struct wgsl_module *module;
	uint32_t word;
	size_t index;
	int matches;
	int status;

	/* The name is one of the built-in values. */
	module = validator->module;
	word = module->nodes[attribute].a;
	io->builtin = io_look_up(module, word, io_builtins, sizeof(io_builtins) / sizeof(io_builtins[0]));
	if (io->builtin != WGSL_IO_NONE)
		return 0;

	/* One of an extension is told apart from a name that is none. */
	for (index = 0; index < sizeof(io_extension_builtins) / sizeof(io_extension_builtins[0]); index++) {
		matches = io_word_is(module, word, io_extension_builtins[index]);
		if (matches != 0) {
			status = wgsl_validate_refuse(validator, word, IO_BUILTIN_EXTENSION);
			return status;
		}
	}

	/* Refuses a name that is none. */
	status = wgsl_validate_refuse(validator, word, IO_NOT_KNOWN);
	return status;
}

/* Reads the interpolation and the sampling of an interpolate attribute. */
static int
io_interpolate(
	struct wgsl_validator *validator,
	uint32_t attribute,
	struct wgsl_io_attributes *io)
{
	const struct wgsl_module *module;
	uint32_t first;
	uint32_t second;
	uint8_t sampling;
	int fits;
	int status;

	/* The first name is the interpolation. */
	module = validator->module;
	first = module->nodes[attribute].a;
	io->interpolation = io_look_up(module, first, io_interpolations, sizeof(io_interpolations) / sizeof(io_interpolations[0]));
	if (io->interpolation == WGSL_INTERPOLATION_NONE) {
		status = wgsl_validate_refuse(validator, first, IO_INTERPOLATION);
		return status;
	}

	/* The second, when there is one, is the sampling. */
	second = module->nodes[first].next;
	if (second == 0U)
		return 0;
	sampling = io_look_up(module, second, io_samplings, sizeof(io_samplings) / sizeof(io_samplings[0]));

	/* A flat value takes first or either; the others center, centroid or sample. */
	fits = 0;
	if (io->interpolation == WGSL_INTERPOLATION_FLAT) {
		if (sampling == WGSL_SAMPLING_FIRST || sampling == WGSL_SAMPLING_EITHER)
			fits = 1;
	} else if (sampling == WGSL_SAMPLING_CENTER || sampling == WGSL_SAMPLING_CENTROID || sampling == WGSL_SAMPLING_SAMPLE) {
		fits = 1;
	}
	if (fits == 0) {
		status = wgsl_validate_refuse(validator, second, IO_SAMPLING);
		return status;
	}
	io->sampling = sampling;

	/* Succeeded: both names are read. */
	return 0;
}

/* The number a WORD stands for in a table, or 0 when it is none of its names. */
static uint8_t
io_look_up(
	const struct wgsl_module *module,
	uint32_t word,
	const struct io_word *words,
	size_t count)
{
	size_t index;
	int matches;

	/* Compares the word with each name. */
	for (index = 0; index < count; index++) {
		matches = io_word_is(module, word, words[index].word);
		if (matches != 0)
			return words[index].value;
	}

	/* None of them is this. */
	return 0;
}

/* Whether the token of a WORD node is spelled as a text. */
static int
io_word_is(
	const struct wgsl_module *module,
	uint32_t word,
	const char *text)
{
	const char *spelled;
	size_t length;
	size_t wanted;
	int order;

	/* A word of another length is another word. */
	spelled = wgsl_module_text(module, module->nodes[word].token, &length);
	wanted = strlen(text);
	if (length != wanted)
		return 0;

	/* The bytes of one of the same length decide. */
	order = memcmp(spelled, text, wanted);
	if (order != 0)
		return 0;

	/* Succeeded: the word is the text. */
	return 1;
}

/* Whether a type is a number or a vector of numbers. */
static int
io_numbers(
	const struct wgsl_types *types,
	uint32_t type)
{
	const struct wgsl_type *found;
	uint32_t component;

	/* A vector is judged by its components. */
	found = wgsl_type_at(types, type);
	component = type;
	if (found->kind == WGSL_TYPE_VECTOR)
		component = found->element;
	if (component == WGSL_TYPE_I32 || component == WGSL_TYPE_U32)
		return 1;
	if (component == WGSL_TYPE_F32 || component == WGSL_TYPE_F16)
		return 1;

	/* Booleans and composites have no location. */
	return 0;
}

/* Orders two places by location, and those of one location by their attributes. */
static int
io_compare_places(
	const void *left,
	const void *right)
{
	const struct io_place *first;
	const struct io_place *second;

	/* The location, then the order of the source. */
	first = left;
	second = right;
	if (first->location < second->location)
		return -1;
	if (first->location > second->location)
		return 1;
	if (first->attribute < second->attribute)
		return -1;
	if (first->attribute > second->attribute)
		return 1;

	/* Succeeded: the two are one. */
	return 0;
}
