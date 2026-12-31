/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the files of the translation to SPIR-V share: the emitter of one
 * module and the steps they take in it.  Only the emit*.c files include it.
 *
 * The emitter writes the module with the builder libglesv2 shares
 * (module.h), whose memory is an arena.  A step that cannot go on jumps back
 * to wgsl_emit with wgsl_emit_refuse, so no step reports an error to its
 * caller.
 */

#ifndef KEILAND_BROWSER_WGSL_EMIT_INTERNAL_H
#define KEILAND_BROWSER_WGSL_EMIT_INTERNAL_H

#include <setjmp.h>
#include <stdint.h>

#include "../../libglesv2/glsl/module.h"

#include "base/base.h"
#include "wgsl/emit.h"
#include "wgsl/value.h"

/* The texts of the refusals that more than one file gives. */
#define WGSL_EMIT_UNAVAILABLE	"the shader needs a feature that is not available"
#define WGSL_EMIT_LARGE		"the shader is too large once its functions are inlined"
#define WGSL_EMIT_UNBOUND	"a resource of the shader has no binding"

/* The most scalars one load or store of a buffer may read or write (emit-memory.c). */
#define WGSL_EMIT_SCALARS	65536U

/* The most statements and expressions written, and the most of them open at once. */
#define WGSL_EMIT_STEPS		4194304U
#define WGSL_EMIT_DEPTH		768U

/* How a type is laid out where it is: a value and function memory, a uniform block, a storage block, workgroup memory. */
enum wgsl_form {
	WGSL_FORM_VALUE,
	WGSL_FORM_UNIFORM,
	WGSL_FORM_STORAGE,
	WGSL_FORM_WORKGROUP,
	WGSL_FORM_COUNT
};

/* The most steps from a variable to a scalar: the nesting of types, a component, and one to spare. */
#define WGSL_PATH_STEPS		18U

/* One step into a value: a member's number or an index already kept inside. */
struct wgsl_step {
	uint32_t id;		/* 0: the constant is the index */
	uint32_t constant;
};

/* A piece of memory: a variable and the way into it. */
struct wgsl_path {
	uint32_t variable;		/* the VAR node */
	uint32_t type;			/* the WGSL type of the piece */
	uint32_t count;
	struct wgsl_step steps[WGSL_PATH_STEPS];
};

/* What an expression or a statement does beside giving a value, as bits (emit-effect.c). */
#define WGSL_EFFECT_CALL	0x01U	/* it calls a function of the module */
#define WGSL_EFFECT_WRITE	0x02U	/* it writes memory outside of values: an atomic, a texture store */
#define WGSL_EFFECT_SAMPLE	0x04U	/* it reads a texture */
#define WGSL_EFFECT_BARRIER	0x08U	/* it, or a function it calls, waits for the workgroup */

/* One variable for a picture: a texture with a sampler, or alone, or a storage texture (emit-sample.c). */
struct wgsl_picture {
	uint32_t texture;	/* the VAR node */
	uint32_t sampler;	/* the VAR node, or 0 */
	uint32_t variable;	/* its OpVariable */
	uint32_t sampled;	/* the type of the sampled image, or 0 for a storage texture */
	uint32_t image;		/* the type of the image */
};

/* What a call's argument gives (emit-call.c). */
struct wgsl_argument;

/* A loop or switch that is open, the innermost first, so that break, continue and return know where to go. */
struct wgsl_target {
	struct wgsl_target *outer;
	uint32_t leave;			/* where a break goes */
	uint32_t again;			/* where a continue goes; 0 for a switch */
	uint64_t trips;			/* a loop's: the turns of it and of the loops around that count none, 1 when it counts turns */
};

/* The function being written: the entry point's own body or a call written in its place. */
struct wgsl_frame {
	struct wgsl_frame *outer;
	uint32_t function;		/* the FUNCTION node */
	uint32_t result;		/* the variable of the result, or 0 */
	uint32_t returned;		/* the variable that says it returned, or 0 when no loop needs it */
	uint32_t leave;			/* where a return goes, or 0 when only the last statement returns */
	uint32_t value;			/* the result's id when nothing returns early */
	struct wgsl_target *target;	/* the loop or switch that was open at the call */
};

/* The values an entry point's overrides make (override.c). */
struct wgsl_overridden {
	struct wgsl_values values;	/* the values made here: the module's are not changed */
	uint32_t *numbers;		/* by node: its value's number in values, or 0 */
};

/* The state of one translation, from wgsl_emit until it returns. */
struct wgsl_emitter {
	const struct wgsl_emit_request *request;
	const struct wgsl_validated *validated;
	const struct wgsl_checked *checked;
	const struct wgsl_module *tree;
	struct wgsl_overridden overridden;	/* worked out before the translation */
	struct glsl_arena arena;
	struct glsl_module module;
	int status;			/* what wgsl_emit returns when the emitter gives up */
	uint32_t steps;			/* statements and expressions written */
	uint32_t depth;			/* how many of them are open */
	uint32_t block_open;		/* whether the current block still takes instructions */

	uint32_t *types[WGSL_FORM_COUNT];	/* by type number: its id in each form */
	uint32_t *variables;		/* by VAR node: its OpVariable */
	uint32_t *values;		/* by LET, PARAMETER node: its value's id in the call being written */
	struct wgsl_path **paths;	/* by LET, PARAMETER node: where a pointer points */
	uint32_t *handles;		/* by PARAMETER node: the VAR node of a texture or a sampler */
	struct wgsl_argument **arguments;	/* by CALL node of a function: what its arguments give, made at its first call */
	uint8_t *effects;		/* by node: WGSL_EFFECT_* of the expression or the statement and all below it */
	struct wgsl_frame *frame;	/* the function being written */
	struct wgsl_target *target;	/* the innermost loop or switch */
	struct glsl_words interface;	/* the ids OpEntryPoint lists */

	/* Where wgsl_emit's caller is returned to. */
	jmp_buf failure;

	/* The variable of the loops' turns left in this run, or 0 while no loop needed it. */
	uint32_t budget;

	/* The variable that says the invocation discarded, or 0 when it never can. */
	uint32_t discarded;

	/* The values the entry point takes and gives, struct wgsl_io, and the variable of each. */
	struct wb_vector inputs;
	struct wb_vector outputs;
	uint32_t *input_variables;
	uint32_t *output_variables;

	/* The variable of the point's size of a vertex shader that draws points, or 0. */
	uint32_t point_size;

	/* The id of main. */
	uint32_t main_id;

	/* By value number: the id of the constant written for it, or 0. */
	uint32_t *constants;

	/* By value number: the variable a constant value indexed by what is no constant is kept in, or 0 (made at the first). */
	uint32_t *constant_locals;

	/* By type number: how many scalars a value of it holds, or 0 where not counted yet. */
	uint64_t *widths;

	/*
	 * By type number of a structure: the number of each member in the structure's uniform form, and of the end of the
	 * last, made at the first (emit-type.c).
	 */
	uint32_t **uniform_members;

	/* The combined variables of the textures the entry point uses, and how many (emit-sample.c). */
	struct wgsl_picture *pictures;
	uint32_t picture_count;

	/* Whether the capabilities of 1D storage images and of the further storage formats are declared. */
	unsigned image_1d;
	unsigned extended_formats;

	/* The workgroup's size of a compute shader, all 0 for the other stages. */
	uint32_t size[3];

	/* The VAR nodes of the workgroup variables the entry point uses, how many, and their bytes. */
	uint32_t *workgroup;
	uint32_t workgroup_count;
	uint64_t shared;
};

/* The values of the overrides (override.c): 0, EINVAL or ENOTSUP with a static text in *why, or ENOMEM. */
int wgsl_override_evaluate(const struct wgsl_emit_request *request, struct wgsl_overridden *overridden, const char **why);
void wgsl_overridden_release(struct wgsl_overridden *overridden);

/* The instructions and the blocks (emit.c). */
PORTABLE_NORETURN void wgsl_emit_refuse(struct wgsl_emitter *emitter, int status, const char *why);
void wgsl_emit_count(struct wgsl_emitter *emitter);
void wgsl_emit_leave(struct wgsl_emitter *emitter);
uint32_t wgsl_emit_op(struct wgsl_emitter *emitter, uint32_t opcode, uint32_t type_id, const uint32_t *operands, uint32_t count);
void wgsl_emit_void(struct wgsl_emitter *emitter, uint32_t opcode, const uint32_t *operands, uint32_t count);
uint32_t wgsl_emit_ext(struct wgsl_emitter *emitter, uint32_t number, uint32_t type_id, const uint32_t *operands, uint32_t count);
void wgsl_emit_block(struct wgsl_emitter *emitter, uint32_t label);
void wgsl_emit_branch(struct wgsl_emitter *emitter, uint32_t label);
void wgsl_emit_fork(struct wgsl_emitter *emitter, uint32_t condition, uint32_t yes, uint32_t no);
void wgsl_emit_merge(struct wgsl_emitter *emitter, uint32_t label);
uint32_t wgsl_emit_local(struct wgsl_emitter *emitter, uint32_t type_id, uint32_t initial);

/* The types and the constants (emit-type.c). */
uint32_t wgsl_emit_type(struct wgsl_emitter *emitter, uint32_t type, enum wgsl_form form);
uint32_t wgsl_emit_vector_type(struct wgsl_emitter *emitter, uint32_t component, uint32_t count);
uint32_t wgsl_emit_array_length(struct wgsl_emitter *emitter, uint32_t type);
uint32_t wgsl_emit_uint(struct wgsl_emitter *emitter, uint32_t value);
uint32_t wgsl_emit_int(struct wgsl_emitter *emitter, int32_t value);
uint32_t wgsl_emit_float(struct wgsl_emitter *emitter, float value);
uint32_t wgsl_emit_bool(struct wgsl_emitter *emitter, int value);
uint32_t wgsl_emit_constant(struct wgsl_emitter *emitter, uint32_t number, uint32_t type);
uint32_t wgsl_emit_override_constant(struct wgsl_emitter *emitter, uint32_t number);
uint32_t wgsl_emit_zero(struct wgsl_emitter *emitter, uint32_t type);
uint32_t wgsl_emit_splat(struct wgsl_emitter *emitter, uint32_t id, uint32_t type);
uint32_t wgsl_emit_pointer_type(struct wgsl_emitter *emitter, uint32_t storage, uint32_t type_id);
uint32_t wgsl_emit_block_type(struct wgsl_emitter *emitter, uint32_t type, enum wgsl_form form);
uint64_t wgsl_emit_width(struct wgsl_emitter *emitter, uint32_t type);

/*
 * A uniform block's matrix of two rows is opened up into a vec2 member for
 * each column (emit-type.c): the columns of such a matrix type, or 0 for any
 * other type, and where a member of a structure is in its uniform form: the
 * first of its members there, and how many.
 */
uint32_t wgsl_emit_opened_columns(struct wgsl_emitter *emitter, uint32_t type);
uint32_t wgsl_uniform_member(struct wgsl_emitter *emitter, uint32_t structure, uint32_t member, uint32_t *count);

/* The ways into memory (emit-path.c). */
void wgsl_emit_path(struct wgsl_emitter *emitter, uint32_t node, struct wgsl_path *path);
uint32_t wgsl_emit_pointer(struct wgsl_emitter *emitter, const struct wgsl_path *path);
enum wgsl_form wgsl_emit_form(const struct wgsl_emitter *emitter, uint32_t variable, uint32_t *storage);
uint32_t wgsl_emit_pointer_to(struct wgsl_emitter *emitter, const struct wgsl_path *path, uint32_t type_id);
void wgsl_path_step(struct wgsl_emitter *emitter, struct wgsl_path *path, struct wgsl_step step, uint32_t type);
struct wgsl_step wgsl_emit_index(struct wgsl_emitter *emitter, uint32_t node, uint32_t length_id, uint32_t length);

/* The count of the run-time array a path ends at (emit-path.c). */
uint32_t wgsl_emit_path_length(struct wgsl_emitter *emitter, const struct wgsl_path *path);

/* Reads or writes a piece of memory of any type, a scalar or a vector at a time in shared memory (emit-memory.c). */
uint32_t wgsl_emit_load(struct wgsl_emitter *emitter, const struct wgsl_path *path);
void wgsl_emit_store(struct wgsl_emitter *emitter, const struct wgsl_path *path, uint32_t value);

/* The buffers and the workgroup variables (emit-resource.c). */
void wgsl_emit_resources(struct wgsl_emitter *emitter);

/*
 * The variables of the textures, the picture of a texture with a sampler (with
 * 0, any one of the texture), a picture's image and a capability declared once
 * (emit-sample.c).
 */
void wgsl_emit_pictures(struct wgsl_emitter *emitter);
const struct wgsl_picture *wgsl_emit_picture(struct wgsl_emitter *emitter, uint32_t texture, uint32_t sampler);
uint32_t wgsl_emit_image(struct wgsl_emitter *emitter, const struct wgsl_picture *picture);
void wgsl_emit_capability(struct wgsl_emitter *emitter, uint32_t capability, unsigned *declared);

/* The functions that take a sampler: the arguments are not written yet, for some are handles (emit-sample.c). */
uint32_t wgsl_emit_sample(struct wgsl_emitter *emitter, uint32_t node, uint32_t name);

/* The coordinates of a sample or a load with the layer after them (emit-sample.c). */
uint32_t wgsl_emit_coordinates(struct wgsl_emitter *emitter, uint32_t coordinates, uint32_t layer, uint32_t type);

/* textureLoad, textureStore and the questions about a texture, their arguments not written yet (emit-texel.c). */
uint32_t wgsl_emit_texel(struct wgsl_emitter *emitter, uint32_t node, uint32_t name);

/* The inputs, the outputs and the entry point (emit-stage.c). */
void wgsl_emit_inputs(struct wgsl_emitter *emitter);
void wgsl_emit_outputs(struct wgsl_emitter *emitter, uint32_t result);
void wgsl_emit_entry(struct wgsl_emitter *emitter);
uint32_t wgsl_emit_local_index(struct wgsl_emitter *emitter);

/* The atomics, the barriers and arrayLength (emit-sync.c): the arguments are not written yet, for one of them is a pointer. */
uint32_t wgsl_emit_synchronize(struct wgsl_emitter *emitter, uint32_t node, uint32_t name);

/* Makes the workgroup's memory zero before the shader begins (emit-sync.c). */
void wgsl_emit_clear(struct wgsl_emitter *emitter);

/* The effects of each node (emit-effect.c). */
void wgsl_emit_effects(struct wgsl_emitter *emitter);

/* The expressions, the types they are taken as (emit-expression.c) and the statements (emit-statement.c). */
uint32_t wgsl_emit_value(struct wgsl_emitter *emitter, uint32_t node);
uint32_t wgsl_emit_type_of(struct wgsl_emitter *emitter, uint32_t node);
uint32_t wgsl_emit_component_type(struct wgsl_emitter *emitter, uint32_t type);
uint32_t wgsl_emit_component_count(struct wgsl_emitter *emitter, uint32_t type);
void wgsl_emit_statements(struct wgsl_emitter *emitter, uint32_t first);
void wgsl_emit_choice(struct wgsl_emitter *emitter, uint32_t condition, uint32_t then, uint32_t other);

/*
 * The calls of the module's functions, the bodies written in place and the
 * variables of the functions (emit-call.c).
 */
uint32_t wgsl_emit_call(struct wgsl_emitter *emitter, uint32_t node);
uint32_t wgsl_emit_body(struct wgsl_emitter *emitter, uint32_t function);
void wgsl_emit_variable(struct wgsl_emitter *emitter, uint32_t node);
void wgsl_emit_privates(struct wgsl_emitter *emitter);

/* The module variable a texture or a sampler argument is (emit-call.c). */
uint32_t wgsl_emit_handle(struct wgsl_emitter *emitter, uint32_t node);

/*
 * The loops, the switches, the ways out of them, discard and the writes it
 * stops (emit-flow.c).
 */
void wgsl_emit_flow_start(struct wgsl_emitter *emitter);
void wgsl_emit_kill(struct wgsl_emitter *emitter);
void wgsl_emit_loop(struct wgsl_emitter *emitter, uint32_t node);
void wgsl_emit_switch(struct wgsl_emitter *emitter, uint32_t node);
void wgsl_emit_break(struct wgsl_emitter *emitter);
void wgsl_emit_continue(struct wgsl_emitter *emitter);
void wgsl_emit_return(struct wgsl_emitter *emitter);
void wgsl_emit_frame_returned(struct wgsl_emitter *emitter, struct wgsl_frame *frame);
void wgsl_emit_discard(struct wgsl_emitter *emitter);
uint32_t wgsl_emit_guard(struct wgsl_emitter *emitter);
void wgsl_emit_guard_end(struct wgsl_emitter *emitter, uint32_t merge);

/* The operators on values of whole scalars and vectors (emit-operator.c), used again by the built-in functions. */
uint32_t wgsl_emit_operator(struct wgsl_emitter *emitter, uint32_t node);
uint32_t wgsl_emit_unary(struct wgsl_emitter *emitter, uint32_t operator, uint32_t type, uint32_t value);
uint32_t wgsl_emit_binary(struct wgsl_emitter *emitter, uint32_t operator, uint32_t type, uint32_t left, uint32_t right, int safe);
uint32_t wgsl_emit_compound(struct wgsl_emitter *emitter, uint32_t node, uint32_t type, uint32_t left);

/* The calls of the built-in functions (emit-builtin.c). */
uint32_t wgsl_emit_builtin(struct wgsl_emitter *emitter, uint32_t node, uint32_t name);

/* The calls of the built-in functions of bits, packed words, values in two parts and derivatives (emit-pack.c). */
uint32_t wgsl_emit_bits(struct wgsl_emitter *emitter, uint32_t node, uint32_t name, const uint32_t *arguments);

/* The conversions, the constructors of scalars, vectors and matrices and bitcast (emit-convert.c). */
uint32_t wgsl_emit_filled(struct wgsl_emitter *emitter, uint32_t component, uint32_t count, uint32_t bits);
uint32_t wgsl_emit_convert(struct wgsl_emitter *emitter, uint32_t value, uint32_t from, uint32_t to);
uint32_t wgsl_emit_construct(struct wgsl_emitter *emitter, uint32_t node, uint32_t type);
uint32_t wgsl_emit_bitcast(struct wgsl_emitter *emitter, uint32_t node);

#endif
