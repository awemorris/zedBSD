/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What a translated entry point takes and gives, and how it runs: the Input
 * and Output variables of its parameters and result with their decorations,
 * the values of its parameters at the start of main, the zeroing of the
 * workgroup's memory after them, the writes of its result at the end, and the
 * entry point with its execution modes.
 *
 * A vertex shader's position is written with its y turned over, for the y of
 * WebGPU goes up and Vulkan's goes down.
 */

#include "wgsl/emit-internal.h"

#include <errno.h>
#include <stdint.h>
#include <string.h>

/* The name of the one function a module has. */
#define STAGE_MAIN		"main"

/* The words the name takes: its four letters and the zero after them. */
#define STAGE_MAIN_WORDS	2U

/* The most values a built-in value of an array has. */
#define STAGE_SAMPLE_WORDS	1U

/* The text of the refusal of a workgroup of more invocations than 32 bits count. */
#define STAGE_WORKGROUP_TOO_LARGE	"the workgroup has more invocations than a u32 counts"

/* The SPIR-V built-in number of each built-in value; position is chosen by the stage. */
static const uint32_t stage_builtins[WGSL_IO_COUNT] = {
	0U,
	SPV_BUILT_IN_VERTEX_INDEX,
	SPV_BUILT_IN_INSTANCE_INDEX,
	SPV_BUILT_IN_POSITION,
	SPV_BUILT_IN_FRONT_FACING,
	SPV_BUILT_IN_FRAG_DEPTH,
	SPV_BUILT_IN_SAMPLE_ID,
	SPV_BUILT_IN_SAMPLE_MASK,
	SPV_BUILT_IN_LOCAL_INVOCATION_ID,
	SPV_BUILT_IN_LOCAL_INVOCATION_INDEX,
	SPV_BUILT_IN_GLOBAL_INVOCATION_ID,
	SPV_BUILT_IN_WORKGROUP_ID,
	SPV_BUILT_IN_NUM_WORKGROUPS
};

static uint32_t stage_type(struct wgsl_emitter *emitter, const struct wgsl_io *value);
static uint32_t stage_variable(struct wgsl_emitter *emitter, uint32_t storage, uint32_t type_id);
static void stage_input_variable(struct wgsl_emitter *emitter, const struct wgsl_io *value, size_t index);
static void stage_output_variable(struct wgsl_emitter *emitter, const struct wgsl_io *value, size_t index);
static void stage_interpolation(struct wgsl_emitter *emitter, const struct wgsl_io *value, uint32_t variable);
static void stage_builtin_decoration(struct wgsl_emitter *emitter, uint32_t variable, uint32_t builtin);
static void stage_capability_sample_rate(struct wgsl_emitter *emitter);
static void stage_interface_add(struct wgsl_emitter *emitter, uint32_t id);
static uint32_t stage_load(struct wgsl_emitter *emitter, size_t index);
static void stage_parameter(struct wgsl_emitter *emitter, uint32_t node, size_t first, size_t count);
static void stage_store(struct wgsl_emitter *emitter, const struct wgsl_io *value, size_t index, uint32_t id);
static uint32_t stage_flip(struct wgsl_emitter *emitter, uint32_t id);
static uint32_t stage_element_zero(struct wgsl_emitter *emitter, uint32_t variable, uint32_t storage);
static void stage_point_size(struct wgsl_emitter *emitter);
static void stage_workgroup_size(struct wgsl_emitter *emitter);
static void stage_mode(struct wgsl_emitter *emitter, uint32_t mode, const uint32_t *literals, uint32_t count);

/*
 * Declares the variables of what the entry point takes and writes, at the
 * start of main, the value of each of its parameters; a compute shader's
 * workgroup memory is then made zero.
 */
void
wgsl_emit_inputs(
	struct wgsl_emitter *emitter)
{
	const struct wgsl_entry *entry;
	const struct wgsl_node *nodes;
	const struct wgsl_io *value;
	uint32_t parameter;
	uint32_t place;
	size_t first;
	size_t count;
	size_t index;
	int status;

	/* What a discard of the run needs, before any statement. */
	wgsl_emit_flow_start(emitter);

	/* The values the entry point takes, in the order of its parameters and their members. */
	entry = emitter->request->entry;
	status = wgsl_entry_io(emitter->validated, entry, 0, &emitter->inputs);
	if (status != 0)
		glsl_give_up(&emitter->arena, NULL);

	/* One variable for each value. */
	emitter->input_variables = glsl_alloc(&emitter->arena, (emitter->inputs.count + 1U) * sizeof(uint32_t));
	for (index = 0U; index < emitter->inputs.count; index++) {
		value = wb_vector_at(&emitter->inputs, index);
		stage_input_variable(emitter, value, index);
	}

	/* The value of each parameter, from the values that are in it. */
	nodes = emitter->tree->nodes;
	place = 0U;
	first = 0U;
	for (parameter = nodes[entry->function].a; parameter != 0U; parameter = nodes[parameter].next) {
		/* The values of this parameter follow one another. */
		count = 0U;
		while (first + count < emitter->inputs.count) {
			value = wb_vector_at(&emitter->inputs, first + count);
			if (value->parameter != place)
				break;
			count++;
		}
		stage_parameter(emitter, parameter, first, count);
		first += count;
		place++;
	}

	/* A compute shader has the size of its workgroup, and its shared memory starts at zero. */
	if (entry->shader == WGSL_SHADER_COMPUTE) {
		stage_workgroup_size(emitter);
		wgsl_emit_clear(emitter);
	}
}

/*
 * Gives the value of the invocation's index within its workgroup, from the
 * input the entry point takes it in, or from an input made for it.
 */
uint32_t
wgsl_emit_local_index(
	struct wgsl_emitter *emitter)
{
	const struct wgsl_io *value;
	uint32_t type_id;
	uint32_t variable;
	uint32_t id;
	size_t index;

	/* The entry point's own input, when it takes the index. */
	variable = 0U;
	for (index = 0U; index < emitter->inputs.count; index++) {
		value = wb_vector_at(&emitter->inputs, index);
		if (value->builtin == WGSL_IO_LOCAL_INVOCATION_INDEX)
			variable = emitter->input_variables[index];
	}

	/* Else one of its own, one built-in value having one variable. */
	type_id = wgsl_emit_type(emitter, WGSL_TYPE_U32, WGSL_FORM_VALUE);
	if (variable == 0U) {
		variable = stage_variable(emitter, SPV_STORAGE_INPUT, type_id);
		stage_builtin_decoration(emitter, variable, SPV_BUILT_IN_LOCAL_INVOCATION_INDEX);
	}
	id = wgsl_emit_op(emitter, SPV_OP_LOAD, type_id, &variable, 1U);

	/* Succeeded: the index. */
	return id;
}

/*
 * Declares the variables of what the entry point gives and writes them from
 * the value main returns.
 */
void
wgsl_emit_outputs(
	struct wgsl_emitter *emitter,
	uint32_t result)
{
	const struct wgsl_io *value;
	uint32_t operands[2];
	uint32_t type_id;
	uint32_t id;
	size_t index;
	int status;

	/* A fragment that discarded gives nothing. */
	wgsl_emit_kill(emitter);

	/* The values the entry point gives, in the order of its result's members. */
	status = wgsl_entry_io(emitter->validated, emitter->request->entry, 1, &emitter->outputs);
	if (status != 0)
		glsl_give_up(&emitter->arena, NULL);

	/* The validation lets only a function that returns a value have outputs. */
	if (emitter->outputs.count != 0U && result == 0U)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);

	/* One variable for each value, and the write of its part of the result. */
	emitter->output_variables = glsl_alloc(&emitter->arena, (emitter->outputs.count + 1U) * sizeof(uint32_t));
	for (index = 0U; index < emitter->outputs.count; index++) {
		value = wb_vector_at(&emitter->outputs, index);
		stage_output_variable(emitter, value, index);
		id = result;
		if (value->member != WGSL_NO_MEMBER) {
			type_id = wgsl_emit_type(emitter, value->type, WGSL_FORM_VALUE);
			operands[0] = result;
			operands[1] = value->member;
			id = wgsl_emit_op(emitter, SPV_OP_COMPOSITE_EXTRACT, type_id, operands, 2U);
		}
		stage_store(emitter, value, index, id);
	}

	/* A vertex shader that draws points writes their size. */
	stage_point_size(emitter);
}

/*
 * Writes the entry point, main, with what it takes and gives, and the modes it
 * runs in.
 */
void
wgsl_emit_entry(
	struct wgsl_emitter *emitter)
{
	const struct wgsl_entry *entry;
	const struct wgsl_io *value;
	uint32_t *operands;
	uint32_t model;
	uint32_t mode[3];
	size_t count;
	size_t index;

	/* The execution model of the stage. */
	entry = emitter->request->entry;
	model = SPV_MODEL_GL_COMPUTE;
	if (entry->shader == WGSL_SHADER_VERTEX)
		model = SPV_MODEL_VERTEX;
	if (entry->shader == WGSL_SHADER_FRAGMENT)
		model = SPV_MODEL_FRAGMENT;

	/* OpEntryPoint: the model, main, its name and the variables it takes and gives. */
	count = 2U + STAGE_MAIN_WORDS + emitter->interface.count;
	operands = glsl_alloc(&emitter->arena, count * sizeof(*operands));
	operands[0] = model;
	operands[1] = emitter->main_id;
	memcpy(operands + 2, STAGE_MAIN, sizeof(STAGE_MAIN));
	if (emitter->interface.count != 0U)
		memcpy(operands + 2U + STAGE_MAIN_WORDS, emitter->interface.data, emitter->interface.count * sizeof(*operands));
	glsl_words_add(&emitter->module, &emitter->module.entry_points, SPV_OP_ENTRY_POINT, operands, (unsigned)count);

	/* A fragment shader's y goes down, and it says when it writes the depth. */
	if (entry->shader == WGSL_SHADER_FRAGMENT) {
		stage_mode(emitter, SPV_MODE_ORIGIN_UPPER_LEFT, NULL, 0U);
		for (index = 0U; index < emitter->outputs.count; index++) {
			value = wb_vector_at(&emitter->outputs, index);
			if (value->builtin == WGSL_IO_FRAG_DEPTH)
				stage_mode(emitter, SPV_MODE_DEPTH_REPLACING, NULL, 0U);
		}
	}

	/* A compute shader's mode says the size of its workgroup, worked out before its statements. */
	if (entry->shader == WGSL_SHADER_COMPUTE) {
		mode[0] = emitter->size[0];
		mode[1] = emitter->size[1];
		mode[2] = emitter->size[2];
		stage_mode(emitter, SPV_MODE_LOCAL_SIZE, mode, 3U);
	}
}

/* The type of the variable of one value: the one SPIR-V gives a built-in value, or the value's own. */
static uint32_t
stage_type(
	struct wgsl_emitter *emitter,
	const struct wgsl_io *value)
{
	uint32_t operands[3];
	uint32_t type_id;
	uint32_t length;

	/* The values that go between stages keep their types, and so do most built-in values. */
	if (value->builtin != WGSL_IO_SAMPLE_MASK) {
		type_id = wgsl_emit_type(emitter, value->type, WGSL_FORM_VALUE);
		return type_id;
	}

	/* The mask of the samples is an array of one word. */
	type_id = wgsl_emit_type(emitter, WGSL_TYPE_U32, WGSL_FORM_VALUE);
	length = wgsl_emit_uint(emitter, STAGE_SAMPLE_WORDS);
	operands[0] = 0U;
	operands[1] = type_id;
	operands[2] = length;
	type_id = glsl_module_declare(&emitter->module, SPV_OP_TYPE_ARRAY, operands, 3U, 0);

	/* Succeeded: the array. */
	return type_id;
}

/* Declares a variable of the module in a storage class. */
static uint32_t
stage_variable(
	struct wgsl_emitter *emitter,
	uint32_t storage,
	uint32_t type_id)
{
	uint32_t operands[3];
	uint32_t pointer;
	uint32_t id;

	/* The pointer type, declared once, then the variable. */
	operands[0] = 0U;
	operands[1] = storage;
	operands[2] = type_id;
	pointer = glsl_module_declare(&emitter->module, SPV_OP_TYPE_POINTER, operands, 3U, 0);
	id = glsl_module_id(&emitter->module);
	operands[0] = pointer;
	operands[1] = id;
	operands[2] = storage;
	glsl_words_add(&emitter->module, &emitter->module.globals, SPV_OP_VARIABLE, operands, 3U);
	stage_interface_add(emitter, id);

	/* Succeeded: the variable. */
	return id;
}

/* Declares the Input variable of one value the entry point takes, with its decorations. */
static void
stage_input_variable(
	struct wgsl_emitter *emitter,
	const struct wgsl_io *value,
	size_t index)
{
	uint32_t type_id;
	uint32_t variable;
	uint32_t builtin;
	uint32_t shader;

	/* The variable. */
	type_id = stage_type(emitter, value);
	variable = stage_variable(emitter, SPV_STORAGE_INPUT, type_id);
	emitter->input_variables[index] = variable;

	/* A value with a location goes between stages. */
	shader = emitter->request->entry->shader;
	if (value->builtin == WGSL_IO_NONE) {
		glsl_module_decorate(&emitter->module, variable, SPV_DECORATION_LOCATION, &value->location, 1U);
		if (shader == WGSL_SHADER_FRAGMENT)
			stage_interpolation(emitter, value, variable);
		return;
	}

	/* A position a fragment shader takes is where the fragment is. */
	builtin = stage_builtins[value->builtin];
	if (value->builtin == WGSL_IO_POSITION)
		builtin = SPV_BUILT_IN_FRAG_COORD;
	stage_builtin_decoration(emitter, variable, builtin);

	/* An integer a fragment shader takes is not interpolated, and the sample's number shades each sample. */
	if (value->builtin == WGSL_IO_SAMPLE_INDEX) {
		glsl_module_decorate(&emitter->module, variable, SPV_DECORATION_FLAT, NULL, 0U);
		stage_capability_sample_rate(emitter);
	}
	if (value->builtin == WGSL_IO_SAMPLE_MASK)
		glsl_module_decorate(&emitter->module, variable, SPV_DECORATION_FLAT, NULL, 0U);
}

/* Declares the Output variable of one value the entry point gives, with its decorations. */
static void
stage_output_variable(
	struct wgsl_emitter *emitter,
	const struct wgsl_io *value,
	size_t index)
{
	uint32_t type_id;
	uint32_t variable;
	uint32_t shader;

	/* The variable. */
	type_id = stage_type(emitter, value);
	variable = stage_variable(emitter, SPV_STORAGE_OUTPUT, type_id);
	emitter->output_variables[index] = variable;

	/* A value with a location goes between stages; a fragment shader's colour is not interpolated. */
	shader = emitter->request->entry->shader;
	if (value->builtin == WGSL_IO_NONE) {
		glsl_module_decorate(&emitter->module, variable, SPV_DECORATION_LOCATION, &value->location, 1U);
		if (shader == WGSL_SHADER_VERTEX)
			stage_interpolation(emitter, value, variable);
		return;
	}

	/* A built-in value, and a position computed the same way in every program. */
	stage_builtin_decoration(emitter, variable, stage_builtins[value->builtin]);
	if (value->invariant != 0U)
		glsl_module_decorate(&emitter->module, variable, SPV_DECORATION_INVARIANT, NULL, 0U);
}

/*
 * Decorates a value that goes between stages with how it is interpolated; the
 * places within a pixel are said on the fragment shader's side alone.
 */
static void
stage_interpolation(
	struct wgsl_emitter *emitter,
	const struct wgsl_io *value,
	uint32_t variable)
{
	/* Perspective is the default, and a flat value takes the first vertex's. */
	if (value->interpolation == WGSL_INTERPOLATION_FLAT)
		glsl_module_decorate(&emitter->module, variable, SPV_DECORATION_FLAT, NULL, 0U);
	if (value->interpolation == WGSL_INTERPOLATION_LINEAR)
		glsl_module_decorate(&emitter->module, variable, SPV_DECORATION_NO_PERSPECTIVE, NULL, 0U);
	if (emitter->request->entry->shader != WGSL_SHADER_FRAGMENT)
		return;

	/* Where in the pixel it is taken. */
	if (value->sampling == WGSL_SAMPLING_CENTROID)
		glsl_module_decorate(&emitter->module, variable, SPV_DECORATION_CENTROID, NULL, 0U);
	if (value->sampling == WGSL_SAMPLING_SAMPLE) {
		glsl_module_decorate(&emitter->module, variable, SPV_DECORATION_SAMPLE, NULL, 0U);
		stage_capability_sample_rate(emitter);
	}
}

/* Decorates a variable as a built-in value of SPIR-V. */
static void
stage_builtin_decoration(
	struct wgsl_emitter *emitter,
	uint32_t variable,
	uint32_t builtin)
{
	/* OpDecorate variable BuiltIn number. */
	glsl_module_decorate(&emitter->module, variable, SPV_DECORATION_BUILT_IN, &builtin, 1U);
}

/* Declares the capability to shade each sample, once. */
static void
stage_capability_sample_rate(
	struct wgsl_emitter *emitter)
{
	uint32_t capability;

	/* It was declared already. */
	if (emitter->module.sample_rate_shading != 0U)
		return;

	/* OpCapability SampleRateShading. */
	capability = SPV_CAPABILITY_SAMPLE_RATE_SHADING;
	glsl_words_add(&emitter->module, &emitter->module.capabilities, SPV_OP_CAPABILITY, &capability, 1U);
	emitter->module.sample_rate_shading = 1U;
}

/* Adds a variable to those the entry point lists. */
static void
stage_interface_add(
	struct wgsl_emitter *emitter,
	uint32_t id)
{
	uint32_t *grown;
	size_t capacity;

	/* Grows the list in the arena (the old one stays there unused). */
	if (emitter->interface.count == emitter->interface.capacity) {
		capacity = emitter->interface.capacity * 2U + 16U;
		grown = glsl_alloc(&emitter->arena, capacity * sizeof(*grown));
		if (emitter->interface.count != 0U)
			memcpy(grown, emitter->interface.data, emitter->interface.count * sizeof(*grown));
		emitter->interface.data = grown;
		emitter->interface.capacity = capacity;
	}
	emitter->interface.data[emitter->interface.count] = id;
	emitter->interface.count++;
}

/* Loads the value of an input variable, of the value's WGSL type. */
static uint32_t
stage_load(
	struct wgsl_emitter *emitter,
	size_t index)
{
	const struct wgsl_io *value;
	uint32_t variable;
	uint32_t type_id;
	uint32_t id;

	/* The mask of the samples is the one element of its array. */
	value = wb_vector_at(&emitter->inputs, index);
	variable = emitter->input_variables[index];
	if (value->builtin == WGSL_IO_SAMPLE_MASK)
		variable = stage_element_zero(emitter, variable, SPV_STORAGE_INPUT);
	type_id = wgsl_emit_type(emitter, value->type, WGSL_FORM_VALUE);
	id = wgsl_emit_op(emitter, SPV_OP_LOAD, type_id, &variable, 1U);

	/* Succeeded: the value. */
	return id;
}

/* Puts together the value of a parameter from the input values that are in it. */
static void
stage_parameter(
	struct wgsl_emitter *emitter,
	uint32_t node,
	size_t first,
	size_t count)
{
	const struct wgsl_io *value;
	uint32_t *parts;
	uint32_t type_id;
	size_t index;

	/* A parameter that is one value is that value. */
	value = wb_vector_at(&emitter->inputs, first);
	if (count == 1U && value->member == WGSL_NO_MEMBER) {
		emitter->values[node] = stage_load(emitter, first);
		return;
	}

	/* A structure is put together from its members. */
	parts = glsl_alloc(&emitter->arena, (count + 1U) * sizeof(*parts));
	for (index = 0U; index < count; index++)
		parts[index] = stage_load(emitter, first + index);
	type_id = wgsl_emit_type(emitter, emitter->checked->node_types[node], WGSL_FORM_VALUE);
	emitter->values[node] = wgsl_emit_op(emitter, SPV_OP_COMPOSITE_CONSTRUCT, type_id, parts, (uint32_t)count);
}

/* Writes one value the entry point gives into its variable. */
static void
stage_store(
	struct wgsl_emitter *emitter,
	const struct wgsl_io *value,
	size_t index,
	uint32_t id)
{
	uint32_t operands[2];
	uint32_t variable;

	/* A vertex shader's position has its y turned over. */
	variable = emitter->output_variables[index];
	if (value->builtin == WGSL_IO_POSITION)
		id = stage_flip(emitter, id);

	/* The mask of the samples is the one element of its array. */
	if (value->builtin == WGSL_IO_SAMPLE_MASK)
		variable = stage_element_zero(emitter, variable, SPV_STORAGE_OUTPUT);
	operands[0] = variable;
	operands[1] = id;
	wgsl_emit_void(emitter, SPV_OP_STORE, operands, 2U);
}

/* A position with the sign of its y turned over. */
static uint32_t
stage_flip(
	struct wgsl_emitter *emitter,
	uint32_t id)
{
	uint32_t operands[3];
	uint32_t scalar;
	uint32_t vector;
	uint32_t y;
	uint32_t turned;
	uint32_t flipped;

	/* The y, negated, put back into the vector. */
	scalar = wgsl_emit_type(emitter, WGSL_TYPE_F32, WGSL_FORM_VALUE);
	vector = wgsl_emit_vector_type(emitter, WGSL_TYPE_F32, 4U);
	operands[0] = id;
	operands[1] = 1U;
	y = wgsl_emit_op(emitter, SPV_OP_COMPOSITE_EXTRACT, scalar, operands, 2U);
	turned = wgsl_emit_op(emitter, SPV_OP_F_NEGATE, scalar, &y, 1U);
	operands[0] = turned;
	operands[1] = id;
	operands[2] = 1U;
	flipped = wgsl_emit_op(emitter, SPV_OP_COMPOSITE_INSERT, vector, operands, 3U);

	/* Succeeded: the position. */
	return flipped;
}

/* The pointer to the first element of a variable that is an array of words. */
static uint32_t
stage_element_zero(
	struct wgsl_emitter *emitter,
	uint32_t variable,
	uint32_t storage)
{
	uint32_t operands[3];
	uint32_t type_id;
	uint32_t pointer;
	uint32_t zero;
	uint32_t id;

	/* The pointer to a word of the storage class, then the access chain to element 0. */
	type_id = wgsl_emit_type(emitter, WGSL_TYPE_U32, WGSL_FORM_VALUE);
	operands[0] = 0U;
	operands[1] = storage;
	operands[2] = type_id;
	pointer = glsl_module_declare(&emitter->module, SPV_OP_TYPE_POINTER, operands, 3U, 0);
	zero = wgsl_emit_uint(emitter, 0U);
	operands[0] = variable;
	operands[1] = zero;
	id = wgsl_emit_op(emitter, SPV_OP_ACCESS_CHAIN, pointer, operands, 2U);

	/* Succeeded: the element. */
	return id;
}

/* Writes the size of a point, 1, when the vertex shader draws points. */
static void
stage_point_size(
	struct wgsl_emitter *emitter)
{
	uint32_t operands[2];
	uint32_t type_id;
	uint32_t builtin;

	/* Only a vertex shader of points has a size of them. */
	if ((emitter->request->flags & WGSL_EMIT_POINTS) == 0U)
		return;
	if (emitter->request->entry->shader != WGSL_SHADER_VERTEX)
		return;

	/* The variable, and the write of 1. */
	type_id = wgsl_emit_type(emitter, WGSL_TYPE_F32, WGSL_FORM_VALUE);
	emitter->point_size = stage_variable(emitter, SPV_STORAGE_OUTPUT, type_id);
	builtin = SPV_BUILT_IN_POINT_SIZE;
	stage_builtin_decoration(emitter, emitter->point_size, builtin);
	operands[0] = emitter->point_size;
	operands[1] = wgsl_emit_float(emitter, 1.0f);
	wgsl_emit_void(emitter, SPV_OP_STORE, operands, 2U);
}

/* Works out the size of the workgroup from the arguments of workgroup_size; one not written is 1. */
static void
stage_workgroup_size(
	struct wgsl_emitter *emitter)
{
	const struct wgsl_entry *entry;
	union wgsl_slot slot;
	uint64_t invocations;
	uint32_t node;
	uint32_t number;
	uint32_t index;

	/* Each of the three ways. */
	entry = emitter->request->entry;
	for (index = 0U; index < 3U; index++) {
		node = entry->size[index];
		emitter->size[index] = 1U;
		if (node == 0U)
			continue;

		/* A constant's value is in the module, an override expression's was worked out. */
		number = emitter->checked->node_constants[node];
		if (number != 0U) {
			slot = wgsl_value_slot(&emitter->checked->values, number, 0U);
		} else {
			number = emitter->overridden.numbers[node];
			if (number == 0U)
				wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);
			slot = wgsl_value_slot(&emitter->overridden.values, number, 0U);
		}
		emitter->size[index] = (uint32_t)slot.integer;
	}

	/* SPIR-V counts the invocations in 32 bits, far above any limit of WebGPU. */
	invocations = (uint64_t)emitter->size[0] * emitter->size[1];
	if (invocations <= UINT32_MAX)
		invocations *= emitter->size[2];
	if (invocations > UINT32_MAX)
		wgsl_emit_refuse(emitter, EINVAL, STAGE_WORKGROUP_TOO_LARGE);
}

/* Writes one execution mode of main. */
static void
stage_mode(
	struct wgsl_emitter *emitter,
	uint32_t mode,
	const uint32_t *literals,
	uint32_t count)
{
	uint32_t operands[5];

	/* OpExecutionMode main mode literals... */
	operands[0] = emitter->main_id;
	operands[1] = mode;
	if (count != 0U)
		memcpy(operands + 2, literals, (size_t)count * sizeof(uint32_t));
	glsl_words_add(&emitter->module, &emitter->module.modes, SPV_OP_EXECUTION_MODE, operands, count + 2U);
}
