/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The GLSL compiler's back end: the SPIR-V module builder (module.c),
 * the emitter of a checked shader (emit.c, emit-builtin.c) and what the
 * link (link.c) hands the emitter.
 *
 * The module is SPIR-V 1.0 in the shape i915's native compiler takes
 * (see plan/ws068/glsl-design.md section 5): every user function is
 * inlined into main, every variable is a Function variable of main that
 * is stored before it is read, control flow is structured selections and
 * loops only, and the default uniform block holds only the uniforms the
 * stage uses.
 */

#ifndef GLSL_EMIT_H
#define GLSL_EMIT_H

#include "internal.h"
#include "module.h"

/* GLSL.std.450's interpolation instructions (GL_ARB_gpu_shader5's interpolateAt*). */
#define EMIT_INTERPOLATE_AT_CENTROID	76U
#define EMIT_INTERPOLATE_AT_SAMPLE	77U
#define EMIT_INTERPOLATE_AT_OFFSET	78U

/* The most levels of expressions and statements a web page's shader emits, one inside another, its functions inlined. */
#define GLSL_WEBGL_EMIT_DEPTH		256U

/* The most indices a path's access chain has, and what a link's log says of one that needs more. */
#define EMIT_PATH_LEVELS		16U
#define GLSL_TOO_DEEP_PATH		"a member is reached through more than 16 levels"

/* The room the interface and the break targets start with (each doubles when full). */
#define EMIT_FIRST_INTERFACE		32U
#define EMIT_FIRST_TARGETS		16U

/*
 * A value an expression computed: its id and its GLSL type.
 */
struct emit_value {
	uint32_t id;
	const struct glsl_type *type;
};

/*
 * Where an lvalue (or a variable read through a path) is: a variable, an
 * access chain into it, a swizzle of the vector at the end, and a
 * component of that swizzle picked at run time.
 */
struct emit_path {
	/*
	 * The variable, its storage class, and the layout its memory has:
	 * EMIT_LAYOUT_STD140 (a uniform block, the default one or a named
	 * one), EMIT_LAYOUT_STD430 (a shader storage block, ws101-p008), 0
	 * (a variable of the local types).
	 */
	uint32_t base;
	unsigned storage;
	int block;

	/* The access chain's index ids, and the GLSL type they reach. */
	uint32_t indices[EMIT_PATH_LEVELS];
	unsigned index_count;
	const struct glsl_type *type;

	/* A swizzle of that vector (count 0: none), and the vector's type. */
	unsigned swizzle[4];
	unsigned swizzle_count;
	const struct glsl_type *vector;

	/*
	 * A computed subscript of the swizzle (v.zyx[i]): its id, brought
	 * inside the swizzle, 0 for none.  It ends the path.
	 */
	uint32_t picked;

	/* A sampler of an array at a computed subscript: how many the array has, 0 otherwise. */
	unsigned samplers;

	/* A struct with samplers in it (or an array of them): the program's uniform of the first sampler (0: none). */
	unsigned leaf;

	/*
	 * When computed subscripts of arrays of structs led here: how far each
	 * sampler they can name is from leaf (offsets, offset_count of them; 0:
	 * none did), and the id of the number, a uint, of the one they name.
	 */
	const unsigned *offsets;
	unsigned offset_count;
	uint32_t offset_choice;
};

/* The layouts of emit_path.block. */
#define EMIT_LAYOUT_STD140	1
#define EMIT_LAYOUT_STD430	2

/*
 * A construct break and continue can leave: a loop, a switch (a loop
 * that runs once), or an inlined function with early returns (also a
 * loop that runs once), and the inlined function it belongs to.
 */
struct emit_target {
	uint32_t merge;
	uint32_t continue_label;
	unsigned kind;
	struct emit_frame *frame;
};

/* The kinds of break targets. */
#define EMIT_TARGET_LOOP	1U
#define EMIT_TARGET_SWITCH	2U
#define EMIT_TARGET_FRAME	3U

/*
 * A function being inlined: the variable its return value goes to, and
 * for a function with early returns the flag that says it returned.
 */
struct emit_frame {
	struct glsl_function *function;
	uint32_t result;
	uint32_t returned;
	unsigned target;
	struct emit_frame *outer;
};

/* One link of an else-if chain being emitted: its merge block and what its then branch did. */
struct emit_branch_end {
	uint32_t merge;
	int then_ended;
	int has_else;
};

/*
 * One uniform of a program as the link laid it out: the name, the type,
 * its offset in the default uniform block or its sampler binding.
 */
struct glsl_link_uniform {
	const char *name;
	const struct glsl_type *type;
	uint32_t offset;
	uint32_t binding;
	unsigned sampler;

	/* GLSL_PRECISION_* of the first stage that uses it (a web page's shaders must agree on it). */
	unsigned precision;

	/*
	 * A struct (or an array of them) with samplers in it: the index of the
	 * first of the uniforms its samplers are, one after another in the
	 * order of the members (0: none).  Whether this is one of those.
	 */
	unsigned first_leaf;
	unsigned leaf;
};

/*
 * One output a vertex shader captures (transform feedback): its variable,
 * and its first word in a vertex's record.
 */
struct glsl_link_capture {
	struct glsl_symbol *symbol;
	unsigned offset;
};

/*
 * The emitter's state for one stage.
 */
struct emit_state {
	/* The shader, the module, and the link's uniforms. */
	struct glsl_shader *shader;
	struct glsl_module *module;
	struct glsl_link_uniform *uniforms;
	unsigned uniform_count;

	/* The GLSL types given ids so far: plain ones, the std140 laid-out ones and the std430 ones (ws101-p008). */
	const struct glsl_type **type_keys;
	uint32_t *type_ids;
	uint32_t *layout_ids;
	uint32_t *layout430_ids;
	unsigned type_count;
	unsigned type_capacity;

	/* The block, its type, and each uniform's member in it (-1 when the stage does not use it). */
	uint32_t block;
	int *members;

	/* The variable of each uniform that is a struct's sampler (0: the stage has not used it yet). */
	uint32_t *leaves;

	/* The interface variables of the entry point. */
	uint32_t *interface;
	unsigned interface_count;
	unsigned interface_capacity;

	/* The current block: whether it ended with a branch, return or kill. */
	int terminated;

	/* A node of a web page's long chain emitted before the node above it, and its value. */
	const struct glsl_node *prepared_node;
	struct emit_value prepared_value;

	/* The break targets and the inlined functions. */
	struct emit_target *targets;
	unsigned target_count;
	unsigned target_capacity;
	struct emit_frame *frame;

	/* The expressions and statements being emitted one inside another. */
	unsigned depth;

	/* Whether the shader writes gl_FragDepth. */
	unsigned depth_written;

	/* The draw buffers a broadcasting gl_FragColor is copied to where main ends (0: none). */
	uint32_t broadcast_output;

	/*
	 * The outputs a vertex shader captures (none: 0), the words of a
	 * vertex's record, the storage buffer they go into, and the vertex's
	 * and the instance's numbers they are placed by.
	 */
	const struct glsl_link_capture *captures;
	unsigned capture_count;
	unsigned capture_stride;
	uint32_t capture_buffer;
	struct glsl_symbol *vertex_id;
	struct glsl_symbol *instance_id;

	/*
	 * A geometry shader that captures or emits on a stream other than 0
	 * (glsl.h; capture_geometry nonzero): its input primitive's and
	 * invocation's numbers (NULL: 0), main's variables of the invocation's
	 * number, the next vertex's place, the streams whose next vertex
	 * starts a strip (bit i stream i) and each stream's vertices in its
	 * strip, and the vertices of a primitive it outputs.
	 */
	int capture_geometry;
	struct glsl_symbol *primitive_id;
	struct glsl_symbol *invocation_id;
	uint32_t capture_token;
	uint32_t capture_sequence;
	uint32_t capture_starts;
	uint32_t capture_strip[4];
	unsigned capture_primitive_vertices;
};

/* emit.c: the emitter. */
uint32_t *glsl_emit(struct glsl_shader *shader, struct glsl_arena *arena, struct glsl_link_uniform *uniforms, unsigned uniform_count, const struct glsl_link_capture *captures, unsigned capture_count, unsigned capture_stride, size_t *words);
uint32_t glsl_emit_type(struct emit_state *state, const struct glsl_type *type);
uint32_t glsl_emit_pointer(struct emit_state *state, unsigned storage, uint32_t type);
uint32_t glsl_emit_image_type(struct emit_state *state, const struct glsl_type *type);
void glsl_emit_capability(struct emit_state *state, uint32_t capability, unsigned *declared);
uint32_t glsl_emit_int(struct emit_state *state, int32_t value);
uint32_t glsl_emit_float(struct emit_state *state, float value);
uint32_t glsl_emit_floating(struct emit_state *state, unsigned base, double value);
uint32_t glsl_emit_splat(struct emit_state *state, uint32_t scalar, const struct glsl_type *type);
uint32_t glsl_emit_op(struct emit_state *state, uint32_t opcode, uint32_t result_type, const uint32_t *operands, unsigned count);
uint32_t glsl_emit_extract(struct emit_state *state, struct emit_value value, unsigned index);
struct emit_value glsl_emit_expression(struct emit_state *state, struct glsl_node *node);
struct emit_value glsl_emit_convert(struct emit_state *state, struct emit_value value, const struct glsl_type *target);
uint32_t glsl_emit_all(struct emit_state *state, uint32_t vector, unsigned components, int any);
int glsl_capture_counted(const struct glsl_shader *shader, unsigned capture_count);
void glsl_emit_capture_vertex(struct emit_state *state, unsigned stream);
void glsl_emit_capture_end(struct emit_state *state, unsigned stream);

/* emit-builtin.c: built-in functions. */
struct emit_value glsl_emit_builtin(struct emit_state *state, struct glsl_node *node, struct emit_value *arguments, unsigned count);

#endif
