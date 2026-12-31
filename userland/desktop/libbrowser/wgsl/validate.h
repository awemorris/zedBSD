/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Whether a WGSL module obeys the rules that are not about types: how each
 * statement can end and where it may stand, what the attributes say, what each
 * entry point uses, how memory and handles are shared and which values are
 * uniform.
 *
 * A module is read (tree.h), checked (check.h) and then validated.  The
 * validation runs in steps, one after another, and gives the first thing that
 * is wrong.  The result is arrays indexed by the number of a node or of a
 * declaration; the tree and what the checking found are not changed.
 */

#ifndef KEILAND_BROWSER_WGSL_VALIDATE_H
#define KEILAND_BROWSER_WGSL_VALIDATE_H

#include <stdint.h>

#include "base/base.h"
#include "wgsl/check.h"

/* The shader stages an entry point can be of. */
enum wgsl_shader {
	WGSL_SHADER_VERTEX,
	WGSL_SHADER_FRAGMENT,
	WGSL_SHADER_COMPUTE,
	WGSL_SHADER_COUNT
};

/* How a statement can end, as bits of a set. */
#define WGSL_FLOW_NEXT		0x01U
#define WGSL_FLOW_BREAK		0x02U
#define WGSL_FLOW_CONTINUE	0x04U
#define WGSL_FLOW_RETURN	0x08U

/* How severe a diagnostic is, the most severe last. */
enum wgsl_severity {
	WGSL_SEVERITY_NONE,
	WGSL_SEVERITY_OFF,
	WGSL_SEVERITY_INFO,
	WGSL_SEVERITY_WARNING,
	WGSL_SEVERITY_ERROR
};

/* The triggering rules this browser knows by name. */
enum wgsl_rule {
	WGSL_RULE_UNKNOWN,
	WGSL_RULE_UNNAMED,
	WGSL_RULE_DERIVATIVE_UNIFORMITY
};

/* The built-in values an entry point can take or give; 0 is none. */
enum wgsl_builtin_value {
	WGSL_IO_NONE,
	WGSL_IO_VERTEX_INDEX,
	WGSL_IO_INSTANCE_INDEX,
	WGSL_IO_POSITION,
	WGSL_IO_FRONT_FACING,
	WGSL_IO_FRAG_DEPTH,
	WGSL_IO_SAMPLE_INDEX,
	WGSL_IO_SAMPLE_MASK,
	WGSL_IO_LOCAL_INVOCATION_ID,
	WGSL_IO_LOCAL_INVOCATION_INDEX,
	WGSL_IO_GLOBAL_INVOCATION_ID,
	WGSL_IO_WORKGROUP_ID,
	WGSL_IO_NUM_WORKGROUPS,
	WGSL_IO_COUNT
};

/* How a value is interpolated between the vertices; 0 when not written. */
enum wgsl_interpolation {
	WGSL_INTERPOLATION_NONE,
	WGSL_INTERPOLATION_PERSPECTIVE,
	WGSL_INTERPOLATION_LINEAR,
	WGSL_INTERPOLATION_FLAT
};

/* Where an interpolated value is sampled; 0 when not written. */
enum wgsl_sampling {
	WGSL_SAMPLING_NONE,
	WGSL_SAMPLING_CENTER,
	WGSL_SAMPLING_CENTROID,
	WGSL_SAMPLING_SAMPLE,
	WGSL_SAMPLING_FIRST,
	WGSL_SAMPLING_EITHER
};

/* The location of a value that has none. */
#define WGSL_NO_LOCATION	0xffffffffU

/* One entry point, and the arguments of its workgroup_size (0 where not written). */
struct wgsl_entry {
	uint32_t function;		/* the FUNCTION node */
	uint32_t shader;		/* enum wgsl_shader */
	uint32_t size[3];		/* the argument nodes of workgroup_size */
};

/* A warning or a note, which does not stop the shader; its text is static. */
struct wgsl_notice {
	enum wgsl_severity severity;
	enum wgsl_rule rule;
	uint32_t offset;		/* the bytes of the source it is about */
	uint32_t length;
	const char *text;
};

/* A resource variable and its place. */
struct wgsl_resource {
	uint32_t variable;		/* the VAR node */
	uint32_t group;
	uint32_t binding;
};

/* An override and its number. */
struct wgsl_override {
	uint32_t node;
	uint32_t id;
};

/* What the attributes of a PARAMETER, a RESULT or a MEMBER say of input and output. */
struct wgsl_io_attributes {
	uint32_t node;
	uint32_t location;		/* WGSL_NO_LOCATION when it has none */
	uint8_t builtin;		/* enum wgsl_builtin_value, or 0 */
	uint8_t interpolation;		/* enum wgsl_interpolation, or 0 when not written */
	uint8_t sampling;		/* enum wgsl_sampling, or 0 when not written */
	uint8_t invariant;
};

/* One value an entry point takes or gives. */
struct wgsl_io {
	uint32_t node;			/* the PARAMETER, the RESULT or the MEMBER */
	uint32_t type;
	uint32_t parameter;		/* the place of the parameter it is in, from 0; 0 for an output */
	uint32_t member;		/* the place of the member, from 0, or WGSL_NO_MEMBER */
	uint32_t location;		/* WGSL_NO_LOCATION for a built-in value */
	uint8_t builtin;		/* enum wgsl_builtin_value */
	uint8_t interpolation;		/* what holds after the defaults; NONE where nothing is interpolated */
	uint8_t sampling;
	uint8_t invariant;
};

/* The place of a value that is no member of a structure. */
#define WGSL_NO_MEMBER		0xffffffffU

/* Where a statement writes a variable of the function or what a parameter points at. */
struct wgsl_write {
	uint32_t node;
	uint32_t root;
};

/* A texture and a sampler used together: each a VAR of the module or a PARAMETER. */
struct wgsl_pair {
	uint32_t texture;
	uint32_t sampler;
};

/* A run of an array that belongs to one declaration. */
struct wgsl_run {
	uint32_t first;
	uint32_t count;
};

/* What the validation of a module found.  It never changes once made, so any thread may use it. */
struct wgsl_validated {
	const struct wgsl_checked *checked;	/* it must live as long as this */

	/* Flow. */
	uint8_t *flows;				/* by node: how a statement, a BLOCK, a CASE, a BRANCH or a FUNCTION's body can end */
	struct wb_vector entries;		/* struct wgsl_entry, in the order of the source */
	struct wb_vector notices;		/* struct wgsl_notice */

	/* The attributes. */
	struct wb_vector resources;		/* struct wgsl_resource, by group, binding and node */
	struct wb_vector overrides;		/* struct wgsl_override: those with an id, by id */
	struct wb_vector io;			/* struct wgsl_io_attributes, by node */

	/* The uses. */
	uint32_t *positions;			/* by node: one more than a module declaration's place in names.order, or 0 */
	struct wgsl_run *use_runs;		/* by place in names.order: the declarations it names */
	struct wb_vector uses;			/* uint32_t: the declarations' nodes */

	/* The memory and the handles. */
	uint32_t *roots;			/* by node: the VAR or PARAMETER an expression of memory begins at, or 0 */
	uint8_t *wholes;			/* by node: whether that expression is the whole of its root */
	struct wb_vector writes;		/* struct wgsl_write, by node */
	struct wgsl_run *pair_runs;		/* by place in names.order */
	struct wb_vector pairs;			/* struct wgsl_pair */
};

/* Validating a checked module (validate.c). */
int wgsl_module_validate(const struct wgsl_checked *checked, struct wgsl_validated **validated, struct wgsl_error *error);
void wgsl_validated_free(struct wgsl_validated *validated);

/* What the attributes of a PARAMETER, a RESULT or a MEMBER say, or NULL when it has none of input and output (attribute-io.c). */
const struct wgsl_io_attributes *wgsl_io_attributes_of(const struct wgsl_validated *validated, uint32_t node);

/* The inputs or the outputs of an entry point, struct wgsl_io, added to the vector in the order they are written: 0 or ENOMEM (entry.c). */
int wgsl_entry_io(const struct wgsl_validated *validated, const struct wgsl_entry *entry, int outputs, struct wb_vector *io);

/*
 * The variables and overrides an entry point's shader uses, the nodes of their
 * declarations, uint32_t, added to the vector in the order of the source: 0 or
 * ENOMEM (uses.c).
 */
int wgsl_entry_interface(const struct wgsl_validated *validated, const struct wgsl_entry *entry, struct wb_vector *declarations);

/* The pairs of an entry point: both sides are variables of the module (handles.c). */
const struct wgsl_pair *wgsl_entry_pairs(const struct wgsl_validated *validated, const struct wgsl_entry *entry, uint32_t *count);

#endif
