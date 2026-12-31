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
 * So far: blocks, let, const and const_assert, the discarding assignment and a
 * return.  Nothing here forks, so a return ends the function and the
 * statements after it are never run.
 */

#include "wgsl/emit-internal.h"

#include <errno.h>

static void statement_one(struct wgsl_emitter *emitter, uint32_t node);
static void statement_let(struct wgsl_emitter *emitter, uint32_t node);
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

/* A let is the value of its expression; a pointer is not translated yet. */
static void
statement_let(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	const struct wgsl_type *found;
	uint32_t type;

	/* A pointer let names a piece of memory. */
	type = emitter->checked->node_types[node];
	found = wgsl_type_at(&emitter->checked->types, type);
	if (found->kind == WGSL_TYPE_POINTER)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LATER);

	/* The value's id stands for the name. */
	emitter->values[node] = wgsl_emit_value(emitter, emitter->tree->nodes[node].c);
}

/* "_ = e" works out e and keeps nothing; other assignments write memory, which comes later. */
static void
statement_assign(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	const struct wgsl_node *statement;

	/* Only the discarding assignment is translated so far. */
	statement = &emitter->tree->nodes[node];
	if (statement->a != 0U)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LATER);

	/* A value the check worked out has nothing to compute. */
	if (emitter->checked->node_constants[statement->b] != 0U)
		return;
	(void)wgsl_emit_value(emitter, statement->b);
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
