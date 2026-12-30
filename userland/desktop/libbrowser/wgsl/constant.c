/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The integer constants of a WGSL module whose values are known without
 * evaluating expressions: an integer literal, and the name of a const whose
 * value is one of these.  A const's value is noted once, when it is
 * declared, so a chain of consts costs one step each.
 */

#include "wgsl/check-internal.h"

#include <errno.h>

/*
 * Whether a node is an integer constant known so far; *constant is then its
 * type, which may be abstract, and its value.
 */
int
wgsl_constant_integer(
	const struct wgsl_checker *checker,
	uint32_t node,
	struct wgsl_constant *constant)
{
	const struct wgsl_module *module;
	const struct wgsl_node *found;
	const struct wgsl_token *token;
	uint32_t target;
	uint32_t index;

	/* A literal carries its value in its token, and its suffix says its type. */
	module = checker->checked->module;
	found = &module->nodes[node];
	if (found->kind == WGSL_NODE_LITERAL) {
		token = &module->tokens[found->token];
		if (token->kind != WGSL_TOKEN_INTEGER)
			return 0;
		constant->type = WGSL_TYPE_ABSTRACT_INT;
		if (token->suffix == WGSL_SUFFIX_I)
			constant->type = WGSL_TYPE_I32;
		else if (token->suffix == WGSL_SUFFIX_U)
			constant->type = WGSL_TYPE_U32;
		constant->value.integer = token->value.integer;
		return 1;
	}

	/* Otherwise only the name of a const whose value was noted. */
	if (found->kind != WGSL_NODE_NAME)
		return 0;
	target = checker->checked->names.targets[node];
	if ((target & WGSL_TARGET_PREDECLARED) != 0U || module->nodes[target].kind != WGSL_NODE_CONST)
		return 0;
	index = checker->checked->node_constants[target];
	if (index == 0)
		return 0;
	*constant = checker->checked->constants[index];

	/* Succeeded: the const's value. */
	return 1;
}

/*
 * Reads the value of a node that must be a constant integer of the kind i32 or
 * u32: an abstract one must fit an i32.
 */
int
wgsl_constant_required(
	struct wgsl_checker *checker,
	uint32_t node,
	int64_t *value)
{
	struct wgsl_constant constant;
	int known;
	int status;

	/* The node must be a constant integer. */
	known = wgsl_constant_integer(checker, node, &constant);
	if (known == 0) {
		status = wgsl_check_refuse(checker, node, "this must be a constant integer");
		return status;
	}

	/* A number without a suffix becomes an i32 here. */
	if (constant.type == WGSL_TYPE_ABSTRACT_INT && (constant.value.integer < INT32_MIN || constant.value.integer > INT32_MAX)) {
		status = wgsl_check_refuse(checker, node, "the value does not fit an i32");
		return status;
	}
	*value = constant.value.integer;

	/* Succeeded: the value is read. */
	return 0;
}

/*
 * Notes the value of a CONST whose value is a known integer constant.  One
 * with a written type keeps it only when the type is i32 or u32 and holds the
 * value; a later stage refuses the others.
 */
void
wgsl_constant_declare(
	struct wgsl_checker *checker,
	uint32_t node)
{
	struct wgsl_checked *checked;
	struct wgsl_constant constant;
	uint32_t written;
	int64_t value;
	int64_t least;
	int64_t most;
	int known;

	/* The value must be a constant known so far. */
	checked = checker->checked;
	known = wgsl_constant_integer(checker, checked->module->nodes[node].c, &constant);
	if (known == 0)
		return;

	/* A written type takes a value of its own kind or one without a kind, that it holds. */
	written = checked->node_types[node];
	if (written != 0) {
		if (written != WGSL_TYPE_I32 && written != WGSL_TYPE_U32)
			return;
		if (constant.type != WGSL_TYPE_ABSTRACT_INT && constant.type != written)
			return;
		least = INT32_MIN;
		most = INT32_MAX;
		if (written == WGSL_TYPE_U32) {
			least = 0;
			most = UINT32_MAX;
		}
		value = constant.value.integer;
		if (value < least || value > most)
			return;
		constant.type = written;
	}

	/* The constants are numbered from 1, one for each const at most. */
	checked->constant_count++;
	checked->constants[checked->constant_count] = constant;
	checked->node_constants[node] = checked->constant_count;
}
