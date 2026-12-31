/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The statements of a translated shader, written in order into the current
 * block.
 *
 * So far: blocks, let (a value or a pointer), const and const_assert, the
 * discarding assignment, the assignment to memory and a return.  Nothing here
 * forks, so a return ends the function and the statements after it are never
 * run.
 */

#include "wgsl/emit-internal.h"

#include <errno.h>

static void statement_one(struct wgsl_emitter *emitter, uint32_t node);
static void statement_let(struct wgsl_emitter *emitter, uint32_t node);
static void statement_pointer(struct wgsl_emitter *emitter, uint32_t node);
static int statement_is_pointer(const struct wgsl_emitter *emitter, uint32_t type);
static void statement_assign(struct wgsl_emitter *emitter, uint32_t node);
static void statement_return(struct wgsl_emitter *emitter, uint32_t node);

/*
 * Writes a list of statements, from its first node, until one returns.
 */
void
wgsl_emit_statements(
	struct wgsl_emitter *emitter,
	uint32_t first)
{
	uint32_t node;

	/* Each statement, until the function has returned. */
	for (node = first; node != 0U && emitter->returned == 0U; node = emitter->tree->nodes[node].next) {
		wgsl_emit_count(emitter);
		statement_one(emitter, node);
		wgsl_emit_leave(emitter);
	}
}

/* Writes one statement. */
static void
statement_one(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	const struct wgsl_node *statement;

	/* Each kind of statement is written its own way. */
	statement = &emitter->tree->nodes[node];
	switch (statement->kind) {
	case WGSL_NODE_BLOCK:
		wgsl_emit_statements(emitter, statement->a);
		break;
	case WGSL_NODE_LET:
		statement_let(emitter, node);
		break;
	case WGSL_NODE_CONST:
	case WGSL_NODE_CONST_ASSERT:
		break;
	case WGSL_NODE_ASSIGN:
		statement_assign(emitter, node);
		break;
	case WGSL_NODE_RETURN:
		statement_return(emitter, node);
		break;
	default:
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LATER);
	}
}

/* A let is the value of its expression, or for a pointer the way it points. */
static void
statement_let(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	uint32_t type;
	int pointer;

	/* A pointer let names a piece of memory. */
	type = emitter->checked->node_types[node];
	pointer = statement_is_pointer(emitter, type);
	if (pointer != 0) {
		statement_pointer(emitter, node);
		return;
	}

	/* The value's id stands for the name. */
	emitter->values[node] = wgsl_emit_value(emitter, emitter->tree->nodes[node].c);
}

/* The path of a pointer let is worked out where the let stands, its indexes evaluated once. */
static void
statement_pointer(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	struct wgsl_path *path;

	/* One path for each let, written again when the let is met again. */
	path = emitter->paths[node];
	if (path == NULL) {
		path = glsl_alloc(&emitter->arena, sizeof(*path));
		emitter->paths[node] = path;
	}
	wgsl_emit_path(emitter, emitter->tree->nodes[node].c, path);
}

/* Whether a type is a pointer's. */
static int
statement_is_pointer(
	const struct wgsl_emitter *emitter,
	uint32_t type)
{
	const struct wgsl_type *found;

	/* Only its kind says. */
	found = wgsl_type_at(&emitter->checked->types, type);
	if (found->kind == WGSL_TYPE_POINTER)
		return 1;

	/* Succeeded: it is a value's. */
	return 0;
}

/*
 * "_ = e" works out e and keeps nothing.  "a = e" makes the way into the left
 * side, then works out the right side, then writes it; the compound
 * assignments come later.
 */
static void
statement_assign(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	const struct wgsl_node *statement;
	struct wgsl_path *path;
	uint32_t type;
	uint32_t value;
	int pointer;

	/* A discarded pointer has its indexes evaluated, and nothing to keep. */
	statement = &emitter->tree->nodes[node];
	if (statement->a == 0U) {
		type = emitter->checked->node_types[statement->b];
		pointer = statement_is_pointer(emitter, type);
		if (pointer != 0) {
			path = glsl_alloc(&emitter->arena, sizeof(*path));
			wgsl_emit_path(emitter, statement->b, path);
			return;
		}

		/* A value the check worked out has nothing to compute. */
		if (emitter->checked->node_constants[statement->b] != 0U)
			return;
		(void)wgsl_emit_value(emitter, statement->b);
		return;
	}

	/* The assignment alone is translated; the compound operators come later. */
	if (statement->detail != WGSL_TOKEN_ASSIGN)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LATER);

	/* The left side's path, the right side's value, the write. */
	path = glsl_alloc(&emitter->arena, sizeof(*path));
	wgsl_emit_path(emitter, statement->a, path);
	value = wgsl_emit_value(emitter, statement->b);
	wgsl_emit_store(emitter, path, value);
}

/* A return gives the value the outputs are written from at the end. */
static void
statement_return(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	uint32_t value;

	/* The value, where the function gives one. */
	value = emitter->tree->nodes[node].a;
	if (value != 0U)
		emitter->result = wgsl_emit_value(emitter, value);
	emitter->returned = 1U;
}
