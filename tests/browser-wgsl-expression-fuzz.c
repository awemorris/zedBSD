/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Feeds one source to the checking of declarations and expressions
 * (libbrowser/wgsl/) and checks what comes out: an accepted module's types,
 * stages and values hold together, constructions and calls take their
 * arguments as they must, only a built-in function leaves a value not worked
 * out, and a refusal has a text and a place inside the source.  It serves libFuzzer and the mutation runs of the
 * expression host test.
 */

#include "wgsl/check.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* How the runs ended: not read, refused by the names, refused by the declarations, accepted. */
long wgsl_declare_fuzz_unparsed;
long wgsl_declare_fuzz_names_refused;
long wgsl_declare_fuzz_refused;
long wgsl_declare_fuzz_accepted;

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);
static void fuzz_require(int condition, const char *what);
static void fuzz_error(const char *source, size_t length, const struct wgsl_error *error);
static void fuzz_checked(const struct wgsl_checked *checked);
static int fuzz_type_exists(const struct wgsl_checked *checked, uint32_t type);
static void fuzz_named(const struct wgsl_checked *checked, uint32_t node);
static void fuzz_variable(const struct wgsl_checked *checked, uint32_t node);
static void fuzz_structure(const struct wgsl_checked *checked, uint32_t node);
static void fuzz_quiet(const struct wgsl_checked *checked, uint8_t *quiet);
static void fuzz_expression(const struct wgsl_checked *checked, uint32_t node, int quiet);
static void fuzz_declaration(const struct wgsl_checked *checked, uint32_t node);
static void fuzz_statement(const struct wgsl_checked *checked, uint32_t node);
static void fuzz_returns(const struct wgsl_checked *checked);
static void fuzz_call(const struct wgsl_checked *checked, uint32_t node);
static void fuzz_unworked(const struct wgsl_checked *checked);
static uint8_t fuzz_from(const struct wgsl_checked *checked, const uint8_t *unworked, uint32_t node);
static void fuzz_condition(const struct wgsl_checked *checked, uint32_t expression);
static void fuzz_place(const struct wgsl_checked *checked, uint32_t expression, int read);
static uint32_t fuzz_load(const struct wgsl_checked *checked, uint32_t type);
static int fuzz_abstract(const struct wgsl_checked *checked, uint32_t type);

int
LLVMFuzzerTestOneInput(
	const uint8_t *data,
	size_t size)
{
	struct wgsl_module *module;
	struct wgsl_names names;
	struct wgsl_checked *checked;
	struct wgsl_error error;
	int status;
	int named;

	/* A source that is not a module at all ends here. */
	module = NULL;
	status = wgsl_module_read((const char *)data, size, &module, &error);
	if (status != 0) {
		wgsl_declare_fuzz_unparsed++;
		return 0;
	}

	/* Tells apart what the names refuse from what the declarations refuse. */
	named = wgsl_names_resolve(module, &names, &error);
	if (named == 0)
		wgsl_names_free(&names);

	checked = NULL;
	memset(&error, 0, sizeof(error));
	status = wgsl_module_check(module, &checked, &error);
	if (status == EINVAL) {
		fuzz_require(checked == NULL, "a refusal gives nothing");
		fuzz_error(module->source, module->length, &error);
		if (named == 0)
			wgsl_declare_fuzz_refused++;
		else
			wgsl_declare_fuzz_names_refused++;
	} else if (status == 0) {
		fuzz_require(named == 0, "an accepted module has its names");
		fuzz_checked(checked);
		wgsl_declare_fuzz_accepted++;
		wgsl_checked_free(checked);
	}

	wgsl_module_free(module);
	return 0;
}

/* Stops the run at a property that does not hold. */
static void
fuzz_require(
	int condition,
	const char *what)
{
	if (condition != 0)
		return;

	fprintf(stderr, "a property does not hold: %s\n", what);
	abort();
}

/* A refusal has a text, lies inside the source and has a place. */
static void
fuzz_error(
	const char *source,
	size_t length,
	const struct wgsl_error *error)
{
	struct wgsl_place place;

	fuzz_require(error->text[0] != '\0', "a refusal has a text");
	fuzz_require((size_t)error->offset + error->length <= length, "a refusal lies in the source");
	wgsl_place_of(source, length, error->offset, error->length, &place);
	fuzz_require(place.line >= 1U && place.column >= 1U, "a refusal has a place");
}

/* The types of an accepted module hold together. */
static void
fuzz_checked(
	const struct wgsl_checked *checked)
{
	const struct wgsl_node *nodes;
	uint8_t *quiet;
	uint32_t node;
	uint32_t type;

	/* The nodes that are not evaluated, then what each expression and declaration got. */
	nodes = checked->module->nodes;
	quiet = calloc(checked->module->node_count, sizeof(*quiet));
	fuzz_require(quiet != NULL, "memory for the check");
	fuzz_quiet(checked, quiet);
	for (node = 1U; node < checked->module->node_count; node++) {
		if (nodes[node].kind >= WGSL_NODE_LITERAL) {
			fuzz_expression(checked, node, quiet[node]);
		} else {
			fuzz_declaration(checked, node);
			fuzz_statement(checked, node);
		}
	}
	free(quiet);
	fuzz_returns(checked);
	fuzz_unworked(checked);

	/* Every type a node has is one the table has. */
	for (node = 1U; node < checked->module->node_count; node++) {
		type = checked->node_types[node];
		if (type != 0U)
			fuzz_require(fuzz_type_exists(checked, type), "a node's type is in the table");

		/* What a declaration writes as a type is a NAME with a type. */
		switch (nodes[node].kind) {
		case WGSL_NODE_ALIAS:
		case WGSL_NODE_MEMBER:
		case WGSL_NODE_PARAMETER:
		case WGSL_NODE_RESULT:
			fuzz_named(checked, nodes[node].a);
			break;
		case WGSL_NODE_CONST:
		case WGSL_NODE_OVERRIDE:
		case WGSL_NODE_LET:
			if (nodes[node].b != 0U)
				fuzz_named(checked, nodes[node].b);
			break;
		case WGSL_NODE_VAR:
			if (nodes[node].b != 0U)
				fuzz_named(checked, nodes[node].b);
			fuzz_variable(checked, node);
			break;
		case WGSL_NODE_STRUCT:
			fuzz_structure(checked, node);
			break;
		default:
			break;
		}
	}
}

/* Whether a number is a type of the table. */
static int
fuzz_type_exists(
	const struct wgsl_checked *checked,
	uint32_t type)
{
	const struct wgsl_type *found;

	if (type >= WGSL_FIRST_MADE_TYPE + (uint32_t)checked->types.types.count)
		return 0;
	found = wgsl_type_at(&checked->types, type);

	/* The numbers below the first made one are no type when their row is empty. */
	return found->kind != WGSL_TYPE_NONE;
}

/* A NAME written as a type names a type. */
static void
fuzz_named(
	const struct wgsl_checked *checked,
	uint32_t node)
{
	fuzz_require(checked->module->nodes[node].kind == WGSL_NODE_NAME, "a written type is a NAME");
	fuzz_require(checked->node_types[node] != 0U, "a written type names a type");
}

/* A variable's type is a reference its space may hold. */
static void
fuzz_variable(
	const struct wgsl_checked *checked,
	uint32_t node)
{
	const struct wgsl_type *type;
	const char *why;
	enum wgsl_access access;
	uint32_t number;
	uint32_t value;
	int status;

	/* Without a written type, only a variable whose value is not known has none. */
	number = checked->node_types[node];
	value = checked->module->nodes[node].c;
	if (number == 0U) {
		fuzz_require(checked->module->nodes[node].b == 0U && checked->node_stages[value] == WGSL_STAGE_UNKNOWN,
			     "a variable of a known value has a type");
		return;
	}

	type = wgsl_type_at(&checked->types, number);
	fuzz_require(type->kind == WGSL_TYPE_REFERENCE, "a variable is a reference");

	/* Only the storage space may be written with an access mode. */
	access = WGSL_ACCESS_NONE;
	if (type->count == WGSL_SPACE_STORAGE)
		access = (enum wgsl_access)type->detail;
	status = wgsl_type_store_check(&checked->types, (enum wgsl_space)type->count, type->element, access, &why);
	fuzz_require(status == 0, "a variable's space holds its type");
}

/* A structure's members follow one another and fit in it, with the types their MEMBER nodes have. */
static void
fuzz_structure(
	const struct wgsl_checked *checked,
	uint32_t node)
{
	const struct wgsl_node *nodes;
	const struct wgsl_type *type;
	const struct wgsl_type *item;
	const struct wgsl_member *member;
	uint64_t end;
	uint32_t number;
	uint32_t child;
	uint32_t index;
	uint32_t size;

	nodes = checked->module->nodes;
	number = checked->node_types[node];
	type = wgsl_type_at(&checked->types, number);
	fuzz_require(type->kind == WGSL_TYPE_STRUCT, "a structure has a structure type");

	end = 0;
	index = 0;
	for (child = nodes[node].a; child != 0U; child = nodes[child].next) {
		member = wgsl_member_at(&checked->types, number, index);
		item = wgsl_type_at(&checked->types, member->type);
		size = member->size;
		if (size == 0U)
			size = item->size;
		fuzz_require(member->offset >= end, "a member follows the one before");
		end = (uint64_t)member->offset + size;
		fuzz_require(end <= type->size, "a member fits in the structure");
		fuzz_require(member->type == checked->node_types[child], "a MEMBER has the table's type");
		index++;
	}
	fuzz_require(index == type->member_count, "a structure has all its members");
}

/*
 * Marks the nodes that are not evaluated: the right side of a && with a
 * constant false left side, of a || with a constant true one, and everything
 * in them but the lists of a type's template arguments.  A parent has a larger
 * number than its parts, so one walk from the last node down reaches all.
 */
static void
fuzz_quiet(
	const struct wgsl_checked *checked,
	uint8_t *quiet)
{
	const struct wgsl_node *nodes;
	const struct wgsl_node *node;
	union wgsl_slot slot;
	uint32_t index;
	uint32_t child;
	uint32_t left;
	uint8_t right;

	nodes = checked->module->nodes;
	for (index = checked->module->node_count - 1U; index >= 1U; index--) {
		node = &nodes[index];
		switch (node->kind) {
		case WGSL_NODE_BINARY:
			right = quiet[index];
			left = node->a;
			if (right == 0 && (node->detail == WGSL_TOKEN_AND_AND || node->detail == WGSL_TOKEN_OR_OR) &&
			    checked->node_stages[left] == WGSL_STAGE_CONST && checked->node_constants[left] != 0U &&
			    checked->node_types[left] == WGSL_TYPE_BOOL) {
				slot = wgsl_value_slot(&checked->values, checked->node_constants[left], 0);
				if ((slot.integer != 0) == (node->detail == WGSL_TOKEN_OR_OR))
					right = 1;
			}
			quiet[left] = quiet[index];
			quiet[node->b] = right;
			break;
		case WGSL_NODE_UNARY:
		case WGSL_NODE_ACCESS:
			quiet[node->a] = quiet[index];
			break;
		case WGSL_NODE_INDEX:
			quiet[node->a] = quiet[index];
			quiet[node->b] = quiet[index];
			break;
		case WGSL_NODE_CALL:
			quiet[node->a] = quiet[index];
			for (child = node->b; child != 0U; child = nodes[child].next)
				quiet[child] = quiet[index];
			break;
		case WGSL_NODE_NAME:
			for (child = node->a; child != 0U; child = nodes[child].next)
				quiet[child] = 0;
			break;
		default:
			break;
		}
	}
}

/* What an expression got holds together. */
static void
fuzz_expression(
	const struct wgsl_checked *checked,
	uint32_t node,
	int quiet)
{
	const struct wgsl_value *value;
	uint32_t type;
	uint32_t use;
	uint32_t number;
	uint32_t stage;

	type = checked->node_types[node];
	use = checked->node_uses[node];
	number = checked->node_constants[node];
	stage = checked->node_stages[node];
	fuzz_require(stage <= WGSL_STAGE_UNKNOWN, "a stage is one of the stages");
	if (use != 0U)
		fuzz_require(fuzz_type_exists(checked, use), "a use is in the table");
	if (stage != WGSL_STAGE_UNKNOWN && checked->module->nodes[node].kind == WGSL_NODE_CALL)
		fuzz_call(checked, node);
	if (stage == WGSL_STAGE_NONE || stage == WGSL_STAGE_UNKNOWN) {
		fuzz_require(number == 0U && use == 0U, "what is not a value has none and is not taken");
		return;
	}
	fuzz_require(type != 0U, "a value has a type");
	if (use != 0U)
		fuzz_require(wgsl_type_converts(&checked->types, fuzz_load(checked, type), use), "a use converts from the type");
	if (stage == WGSL_STAGE_CONST && quiet == 0)
		fuzz_require(number != 0U, "an evaluated constant has a value");
	if (number != 0U) {
		fuzz_require(stage == WGSL_STAGE_CONST, "only a constant has a value");
		value = wgsl_value_at(&checked->values, number);
		if (use != 0U)
			fuzz_require(value->type == use, "a value has the type it is taken as");
		else
			fuzz_require(value->type == type, "a value has the type of its expression");
	}
	if (fuzz_abstract(checked, type))
		fuzz_require(stage == WGSL_STAGE_CONST, "an abstract value is a constant");

	/* An index is an i32 or a u32 once it is taken. */
	if (checked->module->nodes[node].kind == WGSL_NODE_INDEX) {
		use = checked->node_uses[checked->module->nodes[node].b];
		if (use != 0U)
			fuzz_require(use == WGSL_TYPE_I32 || use == WGSL_TYPE_U32, "an index is an i32 or a u32");
	}
}

/* What a statement asks of its expressions holds. */
static void
fuzz_statement(
	const struct wgsl_checked *checked,
	uint32_t node)
{
	const struct wgsl_node *statement;
	const struct wgsl_type *found;
	uint32_t value;
	uint32_t use;

	statement = &checked->module->nodes[node];
	switch (statement->kind) {
	case WGSL_NODE_VAR:
		/* A variable is a reference, and its value is taken as what it holds. */
		if (checked->node_types[node] == 0U)
			return;
		found = wgsl_type_at(&checked->types, checked->node_types[node]);
		fuzz_require(found->kind == WGSL_TYPE_REFERENCE, "a variable is a reference");
		if (statement->c != 0U && checked->node_uses[statement->c] != 0U)
			fuzz_require(checked->node_uses[statement->c] == found->element, "a variable's value has its store type");
		break;
	case WGSL_NODE_LET:
		if (checked->node_types[node] != 0U && checked->node_uses[statement->c] != 0U)
			fuzz_require(checked->node_uses[statement->c] == checked->node_types[node], "a let's value has its type");
		break;
	case WGSL_NODE_ASSIGN:
		if (statement->a == 0U)
			return;
		if (checked->node_stages[statement->a] == WGSL_STAGE_UNKNOWN)
			return;
		fuzz_place(checked, statement->a, statement->detail != WGSL_TOKEN_ASSIGN);
		if (statement->detail == WGSL_TOKEN_ASSIGN) {
			value = statement->b;
			use = checked->node_uses[value];
			found = wgsl_type_at(&checked->types, checked->node_types[statement->a]);
			if (use != 0U)
				fuzz_require(use == found->element, "a value stored has the store type");
		}
		break;
	case WGSL_NODE_STEP:
		if (checked->node_stages[statement->a] == WGSL_STAGE_UNKNOWN)
			return;
		fuzz_place(checked, statement->a, 1);
		found = wgsl_type_at(&checked->types, checked->node_types[statement->a]);
		fuzz_require(found->element == WGSL_TYPE_I32 || found->element == WGSL_TYPE_U32, "a step is of an integer");
		break;
	case WGSL_NODE_BRANCH:
	case WGSL_NODE_WHILE:
	case WGSL_NODE_BREAK_IF:
		if (statement->a != 0U)
			fuzz_condition(checked, statement->a);
		break;
	case WGSL_NODE_FOR:
		if (statement->b != 0U)
			fuzz_condition(checked, statement->b);
		break;
	default:
		break;
	}
}

/* A condition is taken as a bool. */
static void
fuzz_condition(
	const struct wgsl_checked *checked,
	uint32_t expression)
{
	if (checked->node_stages[expression] == WGSL_STAGE_UNKNOWN)
		return;
	fuzz_require(checked->node_uses[expression] == WGSL_TYPE_BOOL, "a condition is a bool");
}

/* What is written to is a reference that may be written (and read, for a compound or a step), and is not loaded. */
static void
fuzz_place(
	const struct wgsl_checked *checked,
	uint32_t expression,
	int read)
{
	const struct wgsl_type *found;

	found = wgsl_type_at(&checked->types, checked->node_types[expression]);
	fuzz_require(found->kind == WGSL_TYPE_REFERENCE, "what is written is a reference");
	if (read)
		fuzz_require(found->detail == WGSL_ACCESS_READ_WRITE, "what is read and written may be both");
	else
		fuzz_require(found->detail == WGSL_ACCESS_READ_WRITE || found->detail == WGSL_ACCESS_WRITE, "what is written may be written");
	fuzz_require(checked->node_uses[expression] == 0U, "what is written is not loaded");
}

/* The value a function returns is taken as its result's type; a function follows all its statements. */
static void
fuzz_returns(
	const struct wgsl_checked *checked)
{
	const struct wgsl_node *nodes;
	uint32_t function;
	uint32_t node;
	uint32_t value;

	nodes = checked->module->nodes;
	function = 0;
	for (node = checked->module->node_count - 1U; node >= 1U; node--) {
		if (nodes[node].kind == WGSL_NODE_FUNCTION)
			function = node;
		if (nodes[node].kind != WGSL_NODE_RETURN)
			continue;
		value = nodes[node].a;
		if (value != 0U && checked->node_uses[value] != 0U)
			fuzz_require(checked->node_uses[value] == checked->node_types[function], "a return takes the result's type");
	}
}

/* A const or an override has no type only when its value is not known yet. */
static void
fuzz_declaration(
	const struct wgsl_checked *checked,
	uint32_t node)
{
	const struct wgsl_node *declaration;

	declaration = &checked->module->nodes[node];
	if (declaration->kind != WGSL_NODE_CONST && declaration->kind != WGSL_NODE_OVERRIDE)
		return;
	if (checked->node_types[node] != 0U)
		return;
	fuzz_require(declaration->b == 0U && declaration->c != 0U, "a written type gives its type");
	fuzz_require(checked->node_stages[declaration->c] == WGSL_STAGE_UNKNOWN, "a value that is known gives its type");
}

/* The type a value of a reference type is loaded as. */
static uint32_t
fuzz_load(
	const struct wgsl_checked *checked,
	uint32_t type)
{
	const struct wgsl_type *found;

	found = wgsl_type_at(&checked->types, type);
	if (found->kind == WGSL_TYPE_REFERENCE)
		return found->element;
	return type;
}

/* Whether a type is an abstract number or holds some. */
static int
fuzz_abstract(
	const struct wgsl_checked *checked,
	uint32_t type)
{
	const struct wgsl_type *found;
	uint32_t depth;

	for (depth = 0; depth < 16U; depth++) {
		found = wgsl_type_at(&checked->types, type);
		if (found->kind == WGSL_TYPE_ABSTRACT_INT || found->kind == WGSL_TYPE_ABSTRACT_FLOAT)
			return 1;
		if (found->kind != WGSL_TYPE_VECTOR && found->kind != WGSL_TYPE_MATRIX && found->kind != WGSL_TYPE_ARRAY)
			return 0;
		type = found->element;
	}
	return 0;
}

/* A construction makes a constructible value from parts of its types; a call takes its parameters' types. */
static void
fuzz_call(
	const struct wgsl_checked *checked,
	uint32_t node)
{
	const struct wgsl_node *nodes;
	const struct wgsl_predeclared_name *row;
	const struct wgsl_type *made;
	const struct wgsl_member *member;
	uint32_t callee;
	uint32_t target;
	uint32_t argument;
	uint32_t parameter;
	uint32_t index;
	uint32_t use;
	int constructs;

	nodes = checked->module->nodes;
	callee = nodes[node].a;
	target = checked->names.targets[callee];
	constructs = 0;
	if ((target & WGSL_TARGET_PREDECLARED) != 0U) {
		row = wgsl_predeclared_at(target & ~WGSL_TARGET_PREDECLARED);
		if (row->kind == WGSL_PREDECLARED_TYPE || row->kind == WGSL_PREDECLARED_ALIAS || row->kind == WGSL_PREDECLARED_GENERATOR)
			constructs = 1;
	} else if (nodes[target].kind == WGSL_NODE_ALIAS || nodes[target].kind == WGSL_NODE_STRUCT) {
		constructs = 1;
	}

	if (constructs != 0) {
		made = wgsl_type_at(&checked->types, checked->node_types[node]);
		fuzz_require((made->flags & WGSL_TYPE_CONSTRUCTIBLE) != 0U, "a construction is of a constructible type");
		if (made->kind != WGSL_TYPE_ARRAY && made->kind != WGSL_TYPE_STRUCT)
			return;
		index = 0;
		for (argument = nodes[node].b; argument != 0U; argument = nodes[argument].next) {
			use = checked->node_uses[argument];
			if (made->kind == WGSL_TYPE_ARRAY) {
				fuzz_require(use == made->element, "an element is taken as the element's type");
			} else {
				member = wgsl_member_at(&checked->types, checked->node_types[node], index);
				fuzz_require(use == member->type, "a member is taken as the member's type");
			}
			index++;
		}
		return;
	}

	if ((target & WGSL_TARGET_PREDECLARED) != 0U || nodes[target].kind != WGSL_NODE_FUNCTION)
		return;
	parameter = nodes[target].a;
	for (argument = nodes[node].b; argument != 0U; argument = nodes[argument].next) {
		fuzz_require(parameter != 0U, "a call has an argument for each parameter");
		if (checked->node_stages[argument] != WGSL_STAGE_UNKNOWN)
			fuzz_require(checked->node_uses[argument] == checked->node_types[parameter], "an argument is taken as its parameter's type");
		parameter = nodes[parameter].next;
	}
	fuzz_require(parameter == 0U, "a call has all its arguments");
}

/*
 * Marks the nodes that hold a call of a built-in function, or a name of a
 * declaration that does, and requires that only they are not worked out.  The
 * declarations are walked in the order of dependence, and parts come before
 * what they are part of.
 */
static void
fuzz_unworked(
	const struct wgsl_checked *checked)
{
	const struct wgsl_declared *declared;
	uint8_t *unworked;
	uint32_t index;
	uint32_t node;

	unworked = calloc(checked->module->node_count, sizeof(*unworked));
	fuzz_require(unworked != NULL, "memory for the check");
	for (index = 0; index < checked->names.order_count; index++) {
		declared = &checked->names.order[index];
		for (node = declared->start; node <= declared->node; node++) {
			unworked[node] = fuzz_from(checked, unworked, node);
			if (checked->module->nodes[node].kind >= WGSL_NODE_LITERAL && checked->node_stages[node] == WGSL_STAGE_UNKNOWN)
				fuzz_require(unworked[node] != 0U, "only a built-in function leaves a value not worked out");
		}
	}
	free(unworked);
}

/* Whether a node takes anything from a built-in function, given its parts. */
static uint8_t
fuzz_from(
	const struct wgsl_checked *checked,
	const uint8_t *unworked,
	uint32_t node)
{
	const struct wgsl_node *nodes;
	const struct wgsl_node *found;
	uint32_t target;
	uint32_t number;
	uint32_t child;
	uint8_t from;

	nodes = checked->module->nodes;
	found = &nodes[node];
	from = 0;
	switch (found->kind) {
	case WGSL_NODE_CALL:
		target = checked->names.targets[found->a];
		number = target & ~WGSL_TARGET_PREDECLARED;
		if ((target & WGSL_TARGET_PREDECLARED) != 0U && wgsl_predeclared_at(number)->kind == WGSL_PREDECLARED_FUNCTION &&
		    number != WGSL_NAME_BITCAST)
			from = 1;
		from |= unworked[found->a];
		for (child = found->b; child != 0U; child = nodes[child].next)
			from |= unworked[child];
		break;
	case WGSL_NODE_NAME:
		target = checked->names.targets[node];
		if (target != 0U && (target & WGSL_TARGET_PREDECLARED) == 0U)
			from = unworked[target];
		for (child = found->a; child != 0U; child = nodes[child].next)
			from |= unworked[child];
		break;
	case WGSL_NODE_BINARY:
	case WGSL_NODE_INDEX:
		from = unworked[found->a] | unworked[found->b];
		break;
	case WGSL_NODE_UNARY:
	case WGSL_NODE_ACCESS:
		from = unworked[found->a];
		break;
	case WGSL_NODE_CONST:
	case WGSL_NODE_OVERRIDE:
	case WGSL_NODE_LET:
	case WGSL_NODE_VAR:
		if (found->b != 0U)
			from = unworked[found->b];
		if (found->c != 0U)
			from |= unworked[found->c];
		break;
	default:
		break;
	}
	return from;
}
