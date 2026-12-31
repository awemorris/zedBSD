/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What an entry point of a WGSL module takes and gives (13.2, 13.3.1): the
 * values of its parameters and result, the built-in values each stage may
 * have, the locations, the position of a vertex shader and the flat
 * interpolation of integers.
 *
 * The inputs or the outputs of one entry point are first gathered into one
 * list, a structure taken apart into its members, in the order they are
 * written.  The checks and the list a later stage asks for both read that
 * list, which is made again for each entry point and never kept.
 */

#include "wgsl/validate-internal.h"

#include <errno.h>
#include <stdlib.h>

/* The texts of the refusals. */
#define ENTRY_NO_IO		"an input or output of an entry point needs a location or a built-in value"
#define ENTRY_BUILTIN_PLACE	"this built-in value cannot be used here"
#define ENTRY_BUILTIN_TYPE	"this built-in value has another type"
#define ENTRY_BUILTIN_USED	"the built-in value is already used"
#define ENTRY_LOCATION_USED	"the location is already used"
#define ENTRY_COMPUTE_LOCATION	"a compute shader has no inputs with a location"
#define ENTRY_COMPUTE_RESULT	"a compute shader returns nothing"
#define ENTRY_NO_POSITION	"a vertex shader must return the position"
#define ENTRY_NOT_FLAT		"an integer passed between shaders must have flat interpolation"

/* The steps counted for each location that is sorted, about the comparisons it takes. */
#define ENTRY_SORT_STEPS	16U

/* The bits of a stage and direction a built-in value may be used as. */
#define ENTRY_VERTEX_IN		0x01U
#define ENTRY_VERTEX_OUT	0x02U
#define ENTRY_FRAGMENT_IN	0x04U
#define ENTRY_FRAGMENT_OUT	0x08U
#define ENTRY_COMPUTE_IN	0x10U

/* Where one built-in value may be used and the type it must have. */
struct entry_builtin {
	uint32_t places;	/* the bits of the stages and directions */
	uint32_t component;	/* the scalar type */
	uint32_t count;		/* the components of a vector, 1 for a scalar */
};

/* One input location, as it is compared with the others of one entry point. */
struct entry_place {
	uint32_t location;
	uint32_t index;		/* the place of the value in the list */
};

/* One run over the entry points, whose lists are used again from one to the next. */
struct entry_check {
	struct wgsl_validator *validator;
	struct wb_vector values;	/* struct wgsl_io: the inputs or outputs of the entry point at hand */
	struct wb_vector places;	/* struct entry_place: its input locations */
};

/* The built-in values by their numbers; the first, which is none, is used nowhere. */
static const struct entry_builtin entry_builtins[WGSL_IO_COUNT] = {
	{ 0U, WGSL_TYPE_NONE, 0U },
	{ ENTRY_VERTEX_IN, WGSL_TYPE_U32, 1U },				/* vertex_index */
	{ ENTRY_VERTEX_IN, WGSL_TYPE_U32, 1U },				/* instance_index */
	{ ENTRY_VERTEX_OUT | ENTRY_FRAGMENT_IN, WGSL_TYPE_F32, 4U },	/* position */
	{ ENTRY_FRAGMENT_IN, WGSL_TYPE_BOOL, 1U },			/* front_facing */
	{ ENTRY_FRAGMENT_OUT, WGSL_TYPE_F32, 1U },			/* frag_depth */
	{ ENTRY_FRAGMENT_IN, WGSL_TYPE_U32, 1U },			/* sample_index */
	{ ENTRY_FRAGMENT_IN | ENTRY_FRAGMENT_OUT, WGSL_TYPE_U32, 1U },	/* sample_mask */
	{ ENTRY_COMPUTE_IN, WGSL_TYPE_U32, 3U },			/* local_invocation_id */
	{ ENTRY_COMPUTE_IN, WGSL_TYPE_U32, 1U },			/* local_invocation_index */
	{ ENTRY_COMPUTE_IN, WGSL_TYPE_U32, 3U },			/* global_invocation_id */
	{ ENTRY_COMPUTE_IN, WGSL_TYPE_U32, 3U },			/* workgroup_id */
	{ ENTRY_COMPUTE_IN, WGSL_TYPE_U32, 3U }				/* num_workgroups */
};

static int entry_point(struct entry_check *check, const struct wgsl_entry *entry);
static int entry_values(struct entry_check *check, const struct wgsl_entry *entry, int outputs, uint32_t *used);
static int entry_value(struct entry_check *check, uint32_t shader, int outputs, const struct wgsl_io *value, uint32_t *used);
static int entry_locations(struct entry_check *check, const struct wgsl_entry *entry);
static int entry_gather(const struct wgsl_validated *validated, const struct wgsl_entry *entry, int outputs, struct wb_vector *io);
static int entry_holder(const struct wgsl_validated *validated, uint32_t node, uint32_t type, uint32_t parameter, struct wb_vector *io);
static int entry_push(const struct wgsl_validated *validated, uint32_t node, uint32_t type, uint32_t parameter, uint32_t member, struct wb_vector *io);
static int entry_between(uint32_t shader, int outputs);
static int entry_type_is(const struct wgsl_types *types, uint32_t type, uint32_t component, uint32_t count);
static int entry_integers(const struct wgsl_types *types, uint32_t type);
static uint32_t entry_attribute(const struct wgsl_module *module, uint32_t node, enum wgsl_attribute attribute);
static int entry_compare_places(const void *left, const void *right);

/*
 * Checks what every entry point takes and gives, in the order of the source,
 * refusing the first that its stage does not allow.
 */
int
wgsl_entries_validate(
	struct wgsl_validator *validator)
{
	const struct wgsl_entry *entry;
	struct entry_check check;
	size_t index;
	int status;

	/* The two lists are made once and filled again for each entry point. */
	check.validator = validator;
	wb_vector_init(&check.values, sizeof(struct wgsl_io));
	wb_vector_init(&check.places, sizeof(struct entry_place));

	/* Looks at each entry point, stopping at the first that is refused. */
	status = 0;
	for (index = 0; index < validator->validated->entries.count && status == 0; index++) {
		entry = wb_vector_at(&validator->validated->entries, index);
		status = entry_point(&check, entry);
	}

	/* The lists are done with. */
	wb_vector_release(&check.values);
	wb_vector_release(&check.places);

	/* Reports why an entry point was not taken. */
	if (status != 0)
		return status;

	/* Succeeded: every entry point takes and gives what it may. */
	return 0;
}

/*
 * Lists the inputs or the outputs of an entry point, with what holds after the
 * defaults of the interpolation.
 *
 * The values, struct wgsl_io, are added to the vector in the order they are
 * written.  Gives 0 or ENOMEM.
 */
int
wgsl_entry_io(
	const struct wgsl_validated *validated,
	const struct wgsl_entry *entry,
	int outputs,
	struct wb_vector *io)
{
	struct wgsl_io *value;
	size_t index;
	int between;
	int status;

	/* Gathers the values after those the vector holds. */
	index = io->count;
	status = entry_gather(validated, entry, outputs, io);
	if (status != 0)
		return status;

	/* Only a location that goes between the stages is interpolated. */
	between = entry_between(entry->shader, outputs);
	for (; index < io->count; index++) {
		value = wb_vector_at(io, index);
		if (between == 0 || value->location == WGSL_NO_LOCATION) {
			value->interpolation = WGSL_INTERPOLATION_NONE;
			value->sampling = WGSL_SAMPLING_NONE;
			continue;
		}

		/* What is not written is perspective, at the center, or of the first vertex when flat. */
		if (value->interpolation == WGSL_INTERPOLATION_NONE)
			value->interpolation = WGSL_INTERPOLATION_PERSPECTIVE;
		if (value->sampling != WGSL_SAMPLING_NONE)
			continue;
		value->sampling = WGSL_SAMPLING_CENTER;
		if (value->interpolation == WGSL_INTERPOLATION_FLAT)
			value->sampling = WGSL_SAMPLING_FIRST;
	}

	/* Succeeded: the values are listed. */
	return 0;
}

/* Checks the inputs and the outputs of one entry point. */
static int
entry_point(
	struct entry_check *check,
	const struct wgsl_entry *entry)
{
	const struct wgsl_node *function;
	uint32_t used;
	int status;

	/* One step for the entry point itself. */
	status = wgsl_validate_steps(check->validator, 1U);
	if (status != 0)
		return status;

	/* The inputs, and the locations two parameters may share. */
	used = 0;
	status = entry_values(check, entry, 0, &used);
	if (status != 0)
		return status;
	status = entry_locations(check, entry);
	if (status != 0)
		return status;

	/* A compute shader has no result at all. */
	function = &check->validator->module->nodes[entry->function];
	if (entry->shader == WGSL_SHADER_COMPUTE && function->b != 0U) {
		status = wgsl_validate_refuse(check->validator, function->b, ENTRY_COMPUTE_RESULT);
		return status;
	}

	/* The outputs, whose built-in values are counted apart from the inputs'. */
	used = 0;
	status = entry_values(check, entry, 1, &used);
	if (status != 0)
		return status;

	/* A vertex shader says where its vertex is. */
	if (entry->shader == WGSL_SHADER_VERTEX && (used & (1U << WGSL_IO_POSITION)) == 0U) {
		status = wgsl_validate_refuse_token(check->validator, function->token, ENTRY_NO_POSITION);
		return status;
	}

	/* Succeeded: the entry point takes and gives what its stage allows. */
	return 0;
}

/* Gathers the inputs or the outputs of an entry point and checks each value. */
static int
entry_values(
	struct entry_check *check,
	const struct wgsl_entry *entry,
	int outputs,
	uint32_t *used)
{
	const struct wgsl_io *value;
	size_t index;
	int status;

	/* The list is filled again from its beginning. */
	check->values.count = 0;
	status = entry_gather(check->validator->validated, entry, outputs, &check->values);
	if (status != 0)
		return status;

	/* One step for each value, since many entry points may share one structure. */
	status = wgsl_validate_steps(check->validator, (uint32_t)check->values.count);
	if (status != 0)
		return status;

	/* Checks each value in the order it is written. */
	for (index = 0; index < check->values.count; index++) {
		value = wb_vector_at(&check->values, index);
		status = entry_value(check, entry->shader, outputs, value, used);
		if (status != 0)
			return status;
	}

	/* Succeeded: every value may be where it stands. */
	return 0;
}

/* Checks one value against the stage and direction it is used in; *used has a bit for each built-in value seen. */
static int
entry_value(
	struct entry_check *check,
	uint32_t shader,
	int outputs,
	const struct wgsl_io *value,
	uint32_t *used)
{
	const struct entry_builtin *rule;
	const struct wgsl_module *module;
	const struct wgsl_types *types;
	uint32_t attribute;
	uint32_t place;
	int between;
	int fits;
	int status;

	/* A value is found one way or the other. */
	module = check->validator->module;
	types = &check->validator->checked->types;
	if (value->builtin == WGSL_IO_NONE && value->location == WGSL_NO_LOCATION) {
		status = wgsl_validate_refuse(check->validator, value->node, ENTRY_NO_IO);
		return status;
	}

	/* A built-in value belongs to some stages and directions, and has one type. */
	if (value->builtin != WGSL_IO_NONE) {
		rule = &entry_builtins[value->builtin];
		attribute = entry_attribute(module, value->node, WGSL_ATTRIBUTE_BUILTIN);
		place = 1U << (shader * 2U + (uint32_t)outputs);
		if ((rule->places & place) == 0U) {
			status = wgsl_validate_refuse(check->validator, attribute, ENTRY_BUILTIN_PLACE);
			return status;
		}

		/* The type is the one the built-in value has. */
		fits = entry_type_is(types, value->type, rule->component, rule->count);
		if (fits == 0) {
			status = wgsl_validate_refuse(check->validator, value->node, ENTRY_BUILTIN_TYPE);
			return status;
		}

		/* It is taken or given once. */
		if ((*used & (1U << value->builtin)) != 0U) {
			status = wgsl_validate_refuse(check->validator, attribute, ENTRY_BUILTIN_USED);
			return status;
		}
		*used |= 1U << value->builtin;
		return 0;
	}

	/* A compute shader has no input with a location; its result is refused before. */
	if (shader == WGSL_SHADER_COMPUTE) {
		attribute = entry_attribute(module, value->node, WGSL_ATTRIBUTE_LOCATION);
		status = wgsl_validate_refuse(check->validator, attribute, ENTRY_COMPUTE_LOCATION);
		return status;
	}

	/* What goes between the stages and is an integer is not interpolated. */
	between = entry_between(shader, outputs);
	if (between == 0 || value->interpolation == WGSL_INTERPOLATION_FLAT)
		return 0;
	fits = entry_integers(types, value->type);
	if (fits != 0) {
		status = wgsl_validate_refuse(check->validator, value->node, ENTRY_NOT_FLAT);
		return status;
	}

	/* Succeeded: the value's location may be used here. */
	return 0;
}

/*
 * Refuses a location that two inputs share.  The values are those of the
 * inputs; the members of one structure were compared when it was read, so one
 * parameter needs nothing more.
 */
static int
entry_locations(
	struct entry_check *check,
	const struct wgsl_entry *entry)
{
	const struct wgsl_node *nodes;
	const struct entry_place *items;
	const struct wgsl_io *value;
	struct entry_place place;
	uint32_t parameter;
	uint32_t attribute;
	uint32_t used;
	size_t index;
	int found;
	int status;

	/* With fewer than two parameters there is nothing to compare. */
	nodes = check->validator->module->nodes;
	parameter = nodes[entry->function].a;
	if (parameter == 0U || nodes[parameter].next == 0U)
		return 0;

	/* Gathers the location of every input that has one. */
	check->places.count = 0;
	for (index = 0; index < check->values.count; index++) {
		value = wb_vector_at(&check->values, index);
		if (value->location == WGSL_NO_LOCATION)
			continue;
		place.location = value->location;
		place.index = (uint32_t)index;
		status = wb_vector_push(&check->places, &place);
		if (status != 0)
			return status;
	}

	/* Many entry points may sort the locations of the same large structures. */
	status = wgsl_validate_steps(check->validator, (uint32_t)check->places.count * ENTRY_SORT_STEPS);
	if (status != 0)
		return status;

	/* Sorted, the inputs of one location are next to each other. */
	if (check->places.count > 1U)
		qsort(check->places.items, check->places.count, sizeof(struct entry_place), entry_compare_places);

	/* Finds the first value written that takes a location already taken. */
	items = check->places.items;
	found = 0;
	used = 0;
	for (index = 1U; index < check->places.count; index++) {
		if (items[index].location != items[index - 1U].location)
			continue;
		if (found == 0 || items[index].index < used)
			used = items[index].index;
		found = 1;
	}

	/* Refuses it at its location attribute. */
	if (found != 0) {
		value = wb_vector_at(&check->values, used);
		attribute = entry_attribute(check->validator->module, value->node, WGSL_ATTRIBUTE_LOCATION);
		status = wgsl_validate_refuse(check->validator, attribute, ENTRY_LOCATION_USED);
		return status;
	}

	/* Succeeded: each location is taken once. */
	return 0;
}

/* Adds the inputs or the outputs of an entry point, as their attributes say, to the vector. */
static int
entry_gather(
	const struct wgsl_validated *validated,
	const struct wgsl_entry *entry,
	int outputs,
	struct wb_vector *io)
{
	const struct wgsl_node *nodes;
	const uint32_t *types;
	uint32_t result;
	uint32_t parameter;
	uint32_t type;
	uint32_t place;
	int status;

	/* The outputs are what the result holds, and a function without one gives nothing. */
	nodes = validated->checked->module->nodes;
	types = validated->checked->node_types;
	if (outputs != 0) {
		result = nodes[entry->function].b;
		if (result == 0U)
			return 0;
		type = types[nodes[result].a];
		status = entry_holder(validated, result, type, 0U, io);
		if (status != 0)
			return status;
		return 0;
	}

	/* The inputs are what each parameter holds, in their order. */
	place = 0;
	for (parameter = nodes[entry->function].a; parameter != 0U; parameter = nodes[parameter].next) {
		type = types[parameter];
		status = entry_holder(validated, parameter, type, place, io);
		if (status != 0)
			return status;
		place++;
	}

	/* Succeeded: the values are gathered. */
	return 0;
}

/*
 * Adds what one parameter or result holds: the members of a structure that
 * has no attribute of its own, or else the parameter or result itself.
 */
static int
entry_holder(
	const struct wgsl_validated *validated,
	uint32_t node,
	uint32_t type,
	uint32_t parameter,
	struct wb_vector *io)
{
	const struct wgsl_io_attributes *attributes;
	const struct wgsl_module *module;
	const struct wgsl_type *found;
	uint32_t member;
	uint32_t place;
	uint32_t member_type;
	int status;

	/* A structure without an attribute of its own stands for its members. */
	module = validated->checked->module;
	attributes = wgsl_io_attributes_of(validated, node);
	found = wgsl_type_at(&validated->checked->types, type);
	if (attributes != NULL || found->kind != WGSL_TYPE_STRUCT || found->count >= module->node_count) {
		status = entry_push(validated, node, type, parameter, WGSL_NO_MEMBER, io);
		if (status != 0)
			return status;
		return 0;
	}

	/* A structure's number is its declaration's node, whose members follow. */
	place = 0;
	for (member = module->nodes[found->count].a; member != 0U; member = module->nodes[member].next) {
		member_type = validated->checked->node_types[member];
		status = entry_push(validated, member, member_type, parameter, place, io);
		if (status != 0)
			return status;
		place++;
	}

	/* Succeeded: the members are added. */
	return 0;
}

/* Adds one value with what its attributes say, or with neither a location nor a built-in value. */
static int
entry_push(
	const struct wgsl_validated *validated,
	uint32_t node,
	uint32_t type,
	uint32_t parameter,
	uint32_t member,
	struct wb_vector *io)
{
	const struct wgsl_io_attributes *attributes;
	struct wgsl_io value;
	int status;

	/* What holds without attributes. */
	value.node = node;
	value.type = type;
	value.parameter = parameter;
	value.member = member;
	value.location = WGSL_NO_LOCATION;
	value.builtin = WGSL_IO_NONE;
	value.interpolation = WGSL_INTERPOLATION_NONE;
	value.sampling = WGSL_SAMPLING_NONE;
	value.invariant = 0;

	/* What the attributes say. */
	attributes = wgsl_io_attributes_of(validated, node);
	if (attributes != NULL) {
		value.location = attributes->location;
		value.builtin = attributes->builtin;
		value.interpolation = attributes->interpolation;
		value.sampling = attributes->sampling;
		value.invariant = attributes->invariant;
	}

	/* Adds the value to the list. */
	status = wb_vector_push(io, &value);
	if (status != 0)
		return status;

	/* Succeeded: the value is listed. */
	return 0;
}

/* Whether the values of a stage and direction go between the vertex and the fragment shader. */
static int
entry_between(
	uint32_t shader,
	int outputs)
{
	/* A vertex shader gives them. */
	if (shader == WGSL_SHADER_VERTEX && outputs != 0)
		return 1;

	/* A fragment shader takes them. */
	if (shader == WGSL_SHADER_FRAGMENT && outputs == 0)
		return 1;

	/* The others are at an end of the pipeline. */
	return 0;
}

/* Whether a type is a scalar of a kind, when count is 1, or a vector of count of it. */
static int
entry_type_is(
	const struct wgsl_types *types,
	uint32_t type,
	uint32_t component,
	uint32_t count)
{
	const struct wgsl_type *found;

	/* The number of a scalar type is its kind. */
	if (count == 1U) {
		if (type != component)
			return 0;
		return 1;
	}

	/* A vector is judged by its components and how many there are. */
	found = wgsl_type_at(types, type);
	if (found->kind != WGSL_TYPE_VECTOR)
		return 0;
	if (found->element != component)
		return 0;
	if (found->count != count)
		return 0;

	/* Succeeded: the type is that vector. */
	return 1;
}

/* Whether a type is an integer or a vector of integers. */
static int
entry_integers(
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
	if (component == WGSL_TYPE_I32)
		return 1;
	if (component == WGSL_TYPE_U32)
		return 1;

	/* The others are not integers. */
	return 0;
}

/* The first attribute of one kind a node has, or 0. */
static uint32_t
entry_attribute(
	const struct wgsl_module *module,
	uint32_t node,
	enum wgsl_attribute attribute)
{
	uint32_t found;

	/* Looks through the list. */
	for (found = module->nodes[node].attributes; found != 0U; found = module->nodes[found].next) {
		if (module->nodes[found].detail == attribute)
			return found;
	}

	/* The node has none. */
	return 0;
}

/* Orders two places by location, and those of one location by where they are in the list. */
static int
entry_compare_places(
	const void *left,
	const void *right)
{
	const struct entry_place *first;
	const struct entry_place *second;

	/* The location, then the order of the source. */
	first = left;
	second = right;
	if (first->location < second->location)
		return -1;
	if (first->location > second->location)
		return 1;
	if (first->index < second->index)
		return -1;
	if (first->index > second->index)
		return 1;

	/* Succeeded: the two are one. */
	return 0;
}
