/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The types of the declarations of a WGSL module, and whether each may be so.
 *
 * The declarations are taken in the order names.h gives, in which each comes
 * after all it depends on.  The nodes of one declaration are a run of numbers
 * in which every node follows those below it, so one pass over the run types
 * the template arguments, the members and the parameters before whatever uses
 * them, without recursion.  The same pass types the expressions
 * (expression.c) and the NAMEs that name types (type-name.c), and checks what
 * the statements ask of their expressions (statement.c).  A function's result
 * comes before its body, and is remembered for its returns; whether its value
 * must be used is remembered for its callers, which come after it.
 */

#include "wgsl/check-internal.h"
#include "wgsl/internal.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

static int declare_run(struct wgsl_checker *checker);
static int declare_node(struct wgsl_checker *checker, uint32_t node, int module_scope);
static int declare_typed(struct wgsl_checker *checker, uint32_t node, uint32_t written);
static int declare_parameter(struct wgsl_checker *checker, uint32_t node);
static int declare_result(struct wgsl_checker *checker, uint32_t node);
static void declare_function(struct wgsl_checker *checker, uint32_t node);
static int declare_value(struct wgsl_checker *checker, uint32_t node);
static int declare_value_type(struct wgsl_checker *checker, uint32_t node, uint32_t type);
static int declare_let(struct wgsl_checker *checker, uint32_t node);
static int declare_constant(struct wgsl_checker *checker, uint32_t node);
static int declare_override(struct wgsl_checker *checker, uint32_t node);
static int declare_assert(struct wgsl_checker *checker, uint32_t node);
static int declare_variable(struct wgsl_checker *checker, uint32_t node, int module_scope);
static int declare_initial(struct wgsl_checker *checker, uint32_t node, enum wgsl_space space, enum wgsl_access access);
static int declare_variable_space(struct wgsl_checker *checker, uint32_t node, enum wgsl_space *space, enum wgsl_access *access);
static int declare_structure(struct wgsl_checker *checker, uint32_t node);
static int declare_member(struct wgsl_checker *checker, uint32_t structure, uint32_t node);
static int declare_attribute(struct wgsl_checker *checker, uint32_t node, uint32_t *value);
static int declare_opaque(const struct wgsl_checker *checker, uint32_t type);

/*
 * Works out the declarations of a module.
 *
 * Gives 0 and what they mean, to be freed with wgsl_checked_free, which needs
 * the module to live as long; EINVAL with the place and the text of the first
 * thing that is wrong in *error; or ENOMEM.  On a failure *checked is left
 * alone.
 */
int
wgsl_module_check(
	const struct wgsl_module *module,
	struct wgsl_checked **checked,
	struct wgsl_error *error)
{
	struct wgsl_checker checker;
	struct wgsl_checked *made;
	int status;

	/* Makes the result, which owns the names, the types and the arrays by node. */
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->module = module;
	wgsl_types_init(&made->types);
	wgsl_values_init(&made->values);

	/* The run works on it, with a list of members of its own. */
	memset(&checker, 0, sizeof(checker));
	checker.checked = made;
	checker.error = error;
	wb_vector_init(&checker.members, sizeof(struct wgsl_member));
	wb_vector_init(&checker.parts, sizeof(uint32_t));

	/* Resolves the names, whose errors come before any about a type. */
	status = wgsl_names_resolve(module, &made->names, error);
	if (status != 0)
		goto failed;

	/* One type, stage, use and value for each node, and the marks of the members' names. */
	status = ENOMEM;
	made->node_types = calloc(module->node_count, sizeof(*made->node_types));
	if (made->node_types == NULL)
		goto failed;
	made->node_stages = calloc(module->node_count, sizeof(*made->node_stages));
	if (made->node_stages == NULL)
		goto failed;
	made->node_uses = calloc(module->node_count, sizeof(*made->node_uses));
	if (made->node_uses == NULL)
		goto failed;
	made->node_constants = calloc(module->node_count, sizeof(*made->node_constants));
	if (made->node_constants == NULL)
		goto failed;
	checker.member_marks = calloc((size_t)made->names.symbol_count + 1U, sizeof(*checker.member_marks));
	if (checker.member_marks == NULL)
		goto failed;
	checker.must_use = calloc(module->node_count, sizeof(*checker.must_use));
	if (checker.must_use == NULL)
		goto failed;

	/* Notes which && or || each node is on the right side of. */
	status = wgsl_expression_prepare(&checker);
	if (status != 0)
		goto failed;

	/* Types the declarations. */
	status = declare_run(&checker);
	if (status != 0)
		goto failed;

	/* The run's own arrays are done with. */
	free(checker.member_marks);
	free(checker.guards);
	free(checker.quiet);
	free(checker.must_use);
	wb_vector_release(&checker.members);
	wb_vector_release(&checker.parts);
	*checked = made;

	/* Succeeded: the caller owns the result. */
	return 0;

failed:
	/* Nothing is given to the caller. */
	free(checker.member_marks);
	free(checker.guards);
	free(checker.quiet);
	free(checker.must_use);
	wb_vector_release(&checker.members);
	wb_vector_release(&checker.parts);
	wgsl_checked_free(made);
	return status;
}

/*
 * Frees what the declarations of a module mean; NULL is nothing.  The module
 * is not freed.
 */
void
wgsl_checked_free(
	struct wgsl_checked *checked)
{
	/* Nothing was worked out. */
	if (checked == NULL)
		return;

	/* The names, the types, the values and the arrays by node go with it. */
	wgsl_names_free(&checked->names);
	wgsl_types_release(&checked->types);
	wgsl_values_release(&checked->values);
	free(checked->node_types);
	free(checked->node_stages);
	free(checked->node_uses);
	free(checked->node_constants);
	free(checked);
}

/*
 * Records a refusal about the bytes a node covers.  Gives EINVAL.
 */
int
wgsl_check_refuse(
	struct wgsl_checker *checker,
	uint32_t node,
	const char *text)
{
	/* The place is the node's. */
	wgsl_module_error(checker->checked->module, node, text, checker->error);

	/* The module is not one that may be. */
	return EINVAL;
}

/*
 * Gives a status of the type table, telling a refusal at a node with the
 * table's text.
 */
int
wgsl_check_made(
	struct wgsl_checker *checker,
	uint32_t node,
	int status,
	const char *why)
{
	/* A refusal is told where the type was to be made. */
	if (status == EINVAL)
		wgsl_module_error(checker->checked->module, node, why, checker->error);

	/* The table's status. */
	return status;
}

/* Types the nodes of each declaration in the order of dependence. */
static int
declare_run(
	struct wgsl_checker *checker)
{
	const struct wgsl_names *names;
	const struct wgsl_declared *declared;
	uint32_t index;
	uint32_t node;
	int module_scope;
	int status;

	/* Each declaration's nodes follow one another; the last one is the declaration itself. */
	names = &checker->checked->names;
	for (index = 0; index < names->order_count; index++) {
		declared = &names->order[index];
		checker->result = 0;
		for (node = declared->start; node <= declared->node; node++) {
			module_scope = 0;
			if (node == declared->node)
				module_scope = 1;
			status = declare_node(checker, node, module_scope);
			if (status != 0)
				return status;
		}
	}

	/* Succeeded: every declaration has its type. */
	return 0;
}

/* Types one node, whose parts have been typed; module_scope says whether it is a declaration of the module. */
static int
declare_node(
	struct wgsl_checker *checker,
	uint32_t node,
	int module_scope)
{
	const struct wgsl_node *nodes;
	int status;

	/* The kind of the node says what it asks of its parts. */
	nodes = checker->checked->module->nodes;
	status = 0;
	switch (nodes[node].kind) {
	case WGSL_NODE_NAME:
		/* A NAME may name a type, and otherwise is a value or what a call calls. */
		status = wgsl_type_name(checker, node);
		if (status == 0)
			status = wgsl_expression_node(checker, node);
		break;
	case WGSL_NODE_LITERAL:
	case WGSL_NODE_CALL:
	case WGSL_NODE_INDEX:
	case WGSL_NODE_ACCESS:
	case WGSL_NODE_UNARY:
	case WGSL_NODE_BINARY:
		status = wgsl_expression_node(checker, node);
		break;
	case WGSL_NODE_CONST_ASSERT:
		status = declare_assert(checker, node);
		break;
	case WGSL_NODE_ALIAS:
	case WGSL_NODE_MEMBER:
		status = declare_typed(checker, node, nodes[node].a);
		break;
	case WGSL_NODE_PARAMETER:
		status = declare_parameter(checker, node);
		break;
	case WGSL_NODE_RESULT:
		status = declare_result(checker, node);
		break;
	case WGSL_NODE_FUNCTION:
		declare_function(checker, node);
		break;
	case WGSL_NODE_STRUCT:
		status = declare_structure(checker, node);
		break;
	case WGSL_NODE_CONST:
	case WGSL_NODE_LET:
	case WGSL_NODE_OVERRIDE:
		status = declare_value(checker, node);
		break;
	case WGSL_NODE_VAR:
		status = declare_variable(checker, node, module_scope);
		break;
	case WGSL_NODE_ASSIGN:
	case WGSL_NODE_STEP:
	case WGSL_NODE_BRANCH:
	case WGSL_NODE_WHILE:
	case WGSL_NODE_FOR:
	case WGSL_NODE_BREAK_IF:
	case WGSL_NODE_SWITCH:
	case WGSL_NODE_RETURN:
	case WGSL_NODE_CALL_STATEMENT:
		status = wgsl_statement_node(checker, node);
		break;
	default:
		break;
	}

	/* A wrong declaration ends the run. */
	if (status != 0)
		return status;

	/* Succeeded: the node is done. */
	return 0;
}

/* Gives a node the type that the NAME written for it names. */
static int
declare_typed(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t written)
{
	uint32_t type;
	int status;

	/* The written type must be a type. */
	status = wgsl_type_required(checker, written, &type);
	if (status != 0)
		return status;
	checker->checked->node_types[node] = type;

	/* Succeeded: the node has its type. */
	return 0;
}

/* Types a parameter, which may be a value, a pointer, a texture or a sampler. */
static int
declare_parameter(
	struct wgsl_checker *checker,
	uint32_t node)
{
	const struct wgsl_type *type;
	uint32_t written;
	uint32_t made;
	int allowed;
	int opaque;
	int status;

	/* The written type is found first. */
	written = checker->checked->module->nodes[node].a;
	status = wgsl_type_required(checker, written, &made);
	if (status != 0)
		return status;

	/* Only types that can be passed to a function are taken. */
	type = wgsl_type_at(&checker->checked->types, made);
	allowed = 0;
	if ((type->flags & WGSL_TYPE_CONSTRUCTIBLE) != 0)
		allowed = 1;
	else if (type->kind == WGSL_TYPE_POINTER)
		allowed = 1;
	opaque = declare_opaque(checker, made);
	if (opaque != 0)
		allowed = 1;
	if (allowed == 0) {
		status = wgsl_check_refuse(checker, written, "a parameter cannot have this type");
		return status;
	}
	checker->checked->node_types[node] = made;

	/* Succeeded: the parameter has its type. */
	return 0;
}

/* Checks the result type of a function, which must be a value. */
static int
declare_result(
	struct wgsl_checker *checker,
	uint32_t node)
{
	const struct wgsl_type *type;
	uint32_t written;
	uint32_t made;
	int status;

	/* The written type is found first. */
	written = checker->checked->module->nodes[node].a;
	status = wgsl_type_required(checker, written, &made);
	if (status != 0)
		return status;

	/* A function returns a value. */
	type = wgsl_type_at(&checker->checked->types, made);
	if ((type->flags & WGSL_TYPE_CONSTRUCTIBLE) == 0) {
		status = wgsl_check_refuse(checker, written, "a function cannot return this type");
		return status;
	}
	checker->result = made;

	/* Succeeded: the function may return it. */
	return 0;
}

/*
 * Gives a function its result's type, and remembers whether its value must be
 * used; the attributes are looked through once, here.
 */
static void
declare_function(
	struct wgsl_checker *checker,
	uint32_t node)
{
	const struct wgsl_node *nodes;
	const struct wgsl_node *attribute;
	uint32_t *types;
	uint32_t result;
	uint32_t index;

	/* A function's type is its result's. */
	nodes = checker->checked->module->nodes;
	types = checker->checked->node_types;
	result = nodes[node].b;
	if (result != 0)
		types[node] = types[nodes[result].a];

	/* A call of a function with must_use may not throw its value away. */
	for (index = nodes[node].attributes; index != 0; index = attribute->next) {
		attribute = &nodes[index];
		if (attribute->detail == WGSL_ATTRIBUTE_MUST_USE)
			checker->must_use[node] = 1;
	}
}

/*
 * Types a const, let or override by the type written for it and by its value;
 * a type that is not known yet is 0.
 */
static int
declare_value(
	struct wgsl_checker *checker,
	uint32_t node)
{
	const struct wgsl_node *declaration;
	uint32_t type;
	int status;

	/* The written type, when there is one, must be one the kind of declaration takes. */
	declaration = &checker->checked->module->nodes[node];
	type = 0;
	if (declaration->b != 0) {
		status = wgsl_type_required(checker, declaration->b, &type);
		if (status != 0)
			return status;
		status = declare_value_type(checker, node, type);
		if (status != 0)
			return status;
	}

	/* An override with neither a type nor a value has nothing to be. */
	if (declaration->kind == WGSL_NODE_OVERRIDE && declaration->b == 0 && declaration->c == 0) {
		status = wgsl_check_refuse(checker, node, "an override needs a type or a value");
		return status;
	}
	checker->checked->node_types[node] = type;

	/* A declaration takes its value. */
	status = 0;
	if (declaration->kind == WGSL_NODE_CONST)
		status = declare_constant(checker, node);
	else if (declaration->kind == WGSL_NODE_OVERRIDE && declaration->c != 0)
		status = declare_override(checker, node);
	else if (declaration->kind == WGSL_NODE_LET)
		status = declare_let(checker, node);
	if (status != 0)
		return status;

	/* Succeeded: the value has its type. */
	return 0;
}

/* Checks the type written for a const, let or override. */
static int
declare_value_type(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t type)
{
	const struct wgsl_node *declaration;
	const struct wgsl_type *written;
	const char *text;
	int fits;
	int status;

	/* Each kind of declaration takes some types. */
	declaration = &checker->checked->module->nodes[node];
	written = wgsl_type_at(&checker->checked->types, type);
	fits = 0;
	text = "a constant must have a constructible type";
	if ((written->flags & WGSL_TYPE_CONSTRUCTIBLE) != 0)
		fits = 1;
	if (declaration->kind == WGSL_NODE_LET) {
		text = "a let needs a constructible type or a pointer";
		if (written->kind == WGSL_TYPE_POINTER)
			fits = 1;
	}

	/* An override is a scalar, which is what a pipeline gives a value for. */
	if (declaration->kind == WGSL_NODE_OVERRIDE) {
		text = "an override must be a scalar";
		fits = 0;
		if (type >= WGSL_TYPE_BOOL && type <= WGSL_TYPE_F16)
			fits = 1;
	}

	/* Refuses at the written type. */
	if (fits == 0) {
		status = wgsl_check_refuse(checker, declaration->b, text);
		return status;
	}

	/* Succeeded: the declaration may have the type. */
	return 0;
}

/* Takes the value of a const, which must be a constant expression, into its declaration. */
static int
declare_constant(
	struct wgsl_checker *checker,
	uint32_t node)
{
	const struct wgsl_type *found;
	uint32_t expression;
	uint32_t written;
	uint32_t type;
	int status;

	/* The value is loaded; one this stage does not type leaves the const without a value. */
	expression = checker->checked->module->nodes[node].c;
	status = wgsl_expression_value(checker, expression, &type);
	if (status != 0)
		return status;
	if (type == 0)
		return 0;
	status = wgsl_expression_need(checker, expression, WGSL_STAGE_CONST, "this must be a constant expression");
	if (status != 0)
		return status;

	/* Without a written type the const has the value's, which may be abstract but must be constructible. */
	written = checker->checked->node_types[node];
	if (written == 0) {
		written = type;
		found = wgsl_type_at(&checker->checked->types, type);
		if ((found->flags & WGSL_TYPE_CONSTRUCTIBLE) == 0) {
			status = wgsl_check_refuse(checker, expression, "a constant must have a constructible type");
			return status;
		}
	}

	/* The declaration keeps the value converted to its type. */
	status = wgsl_expression_use(checker, expression, written);
	if (status != 0)
		return status;
	checker->checked->node_types[node] = written;
	checker->checked->node_constants[node] = checker->checked->node_constants[expression];

	/* Succeeded: the const has its type and value. */
	return 0;
}

/*
 * Takes the value of a let, converted to its written type or in its concrete
 * type, which must be constructible or a pointer.
 */
static int
declare_let(
	struct wgsl_checker *checker,
	uint32_t node)
{
	const struct wgsl_type *found;
	uint32_t expression;
	uint32_t written;
	uint32_t type;
	int status;

	/* The value is loaded; one that is not known leaves the let as written. */
	expression = checker->checked->module->nodes[node].c;
	status = wgsl_expression_value(checker, expression, &type);
	if (status != 0)
		return status;
	if (type == 0)
		return 0;

	/* Without a written type the let has the value's concrete one. */
	written = checker->checked->node_types[node];
	if (written == 0) {
		status = wgsl_expression_concrete(checker, expression, type, &written);
		if (status != 0)
			return status;
		found = wgsl_type_at(&checker->checked->types, written);
		if ((found->flags & WGSL_TYPE_CONSTRUCTIBLE) == 0 && found->kind != WGSL_TYPE_POINTER) {
			status = wgsl_check_refuse(checker, expression, "a let needs a constructible type or a pointer");
			return status;
		}
	}

	/* The value is converted to the let's type. */
	status = wgsl_expression_use(checker, expression, written);
	if (status != 0)
		return status;
	checker->checked->node_types[node] = written;

	/* Succeeded: the let has its type. */
	return 0;
}

/* Takes the default value of an override, which a pipeline may replace. */
static int
declare_override(
	struct wgsl_checker *checker,
	uint32_t node)
{
	uint32_t expression;
	uint32_t written;
	uint32_t type;
	int status;

	/* The value is loaded; one this stage does not type leaves the override as written. */
	expression = checker->checked->module->nodes[node].c;
	status = wgsl_expression_value(checker, expression, &type);
	if (status != 0)
		return status;
	if (type == 0)
		return 0;
	status = wgsl_expression_need(checker, expression, WGSL_STAGE_OVERRIDE, "this must be a constant or an override expression");
	if (status != 0)
		return status;

	/* Without a written type the override has the value's concrete type, which must be a scalar. */
	written = checker->checked->node_types[node];
	if (written == 0) {
		if (type > WGSL_TYPE_ABSTRACT_FLOAT) {
			status = wgsl_check_refuse(checker, expression, "an override must be a scalar");
			return status;
		}
		status = wgsl_expression_concrete(checker, expression, type, &written);
		if (status != 0)
			return status;
	}

	/* The value is converted to the override's type. */
	status = wgsl_expression_use(checker, expression, written);
	if (status != 0)
		return status;
	checker->checked->node_types[node] = written;

	/* Succeeded: the override has its type. */
	return 0;
}

/* Checks a const_assert, whose expression must be a constant true. */
static int
declare_assert(
	struct wgsl_checker *checker,
	uint32_t node)
{
	union wgsl_slot slot;
	uint32_t expression;
	uint32_t number;
	uint32_t type;
	int status;

	/* The expression is loaded; one this stage does not type is not judged. */
	expression = checker->checked->module->nodes[node].a;
	status = wgsl_expression_value(checker, expression, &type);
	if (status != 0)
		return status;
	if (type == 0)
		return 0;

	/* It must be a bool that is known now. */
	if (type != WGSL_TYPE_BOOL) {
		status = wgsl_check_refuse(checker, expression, "the value does not have the type needed here");
		return status;
	}
	status = wgsl_expression_need(checker, expression, WGSL_STAGE_CONST, "this must be a constant expression");
	if (status != 0)
		return status;
	status = wgsl_expression_use(checker, expression, WGSL_TYPE_BOOL);
	if (status != 0)
		return status;

	/* And it must be true. */
	number = checker->checked->node_constants[expression];
	slot = wgsl_value_slot(&checker->checked->values, number, 0U);
	if (slot.integer == 0) {
		status = wgsl_check_refuse(checker, node, "the assertion is false");
		return status;
	}

	/* Succeeded: the assertion holds. */
	return 0;
}

/*
 * Types a variable, whose type is a reference in its address space to the type
 * written, or else to the concrete type of its value; one whose value is not
 * known gets 0.
 */
static int
declare_variable(
	struct wgsl_checker *checker,
	uint32_t node,
	int module_scope)
{
	const struct wgsl_node *declaration;
	enum wgsl_space space;
	enum wgsl_access access;
	const char *why;
	uint32_t type;
	uint32_t made;
	uint32_t place;
	int opaque;
	int status;

	/* The template list says the address space and the access mode. */
	declaration = &checker->checked->module->nodes[node];
	status = declare_variable_space(checker, node, &space, &access);
	if (status != 0)
		return status;

	/* The written type must be a type. */
	type = 0;
	if (declaration->b != 0) {
		status = wgsl_type_required(checker, declaration->b, &type);
		if (status != 0)
			return status;
	}

	/* A variable in a function is in its space, written or not. */
	if (module_scope != 0 && space == WGSL_SPACE_FUNCTION) {
		status = wgsl_check_refuse(checker, declaration->a, "a variable at module scope cannot be in the function address space");
		return status;
	}
	if (module_scope == 0 && space != WGSL_SPACE_NONE && space != WGSL_SPACE_FUNCTION) {
		status = wgsl_check_refuse(checker, declaration->a, "a variable in a function must be in the function address space");
		return status;
	}
	if (module_scope == 0)
		space = WGSL_SPACE_FUNCTION;

	/* A variable needs something to have a type from. */
	if (declaration->b == 0 && declaration->c == 0) {
		status = wgsl_check_refuse(checker, node, "a variable needs a type or a value");
		return status;
	}

	/* Only textures and samplers go without a written space; theirs is the handle space. */
	if (space == WGSL_SPACE_NONE && type != 0) {
		opaque = declare_opaque(checker, type);
		if (opaque != 0)
			space = WGSL_SPACE_HANDLE;
	}
	if (space == WGSL_SPACE_NONE) {
		place = node;
		if (declaration->b != 0)
			place = declaration->b;
		status = wgsl_check_refuse(checker, place, "a variable at module scope needs an address space");
		return status;
	}

	/* The space must take the type, and the access written. */
	made = 0;
	if (type != 0) {
		why = "";
		status = wgsl_type_view(&checker->checked->types, WGSL_TYPE_REFERENCE, space, type, access, &made, &why);
		status = wgsl_check_made(checker, declaration->b, status, why);
		if (status != 0)
			return status;
	}

	/* Only the invocation's own memory may begin with a value. */
	if (declaration->c != 0 && space != WGSL_SPACE_FUNCTION && space != WGSL_SPACE_PRIVATE) {
		status = wgsl_check_refuse(checker, declaration->c, "a variable in this address space cannot have a value");
		return status;
	}
	checker->checked->node_types[node] = made;

	/* The value it begins with is taken as the type it holds. */
	if (declaration->c != 0) {
		status = declare_initial(checker, node, space, access);
		if (status != 0)
			return status;
	}

	/* Succeeded: the variable has its type. */
	return 0;
}

/* Takes the value a variable begins with, which gives the type of one written without one. */
static int
declare_initial(
	struct wgsl_checker *checker,
	uint32_t node,
	enum wgsl_space space,
	enum wgsl_access access)
{
	const struct wgsl_type *found;
	const char *why;
	uint32_t expression;
	uint32_t type;
	uint32_t store;
	uint32_t made;
	int status;

	/* The value is loaded; one that is not known leaves the variable as written. */
	expression = checker->checked->module->nodes[node].c;
	status = wgsl_expression_value(checker, expression, &type);
	if (status != 0)
		return status;
	if (type == 0)
		return 0;

	/* Without a written type it holds the value's concrete type, if the space takes it. */
	made = checker->checked->node_types[node];
	if (made == 0) {
		status = wgsl_expression_concrete(checker, expression, type, &store);
		if (status != 0)
			return status;
		why = "";
		status = wgsl_type_view(&checker->checked->types, WGSL_TYPE_REFERENCE, space, store, access, &made, &why);
		if (status != 0)
			return wgsl_check_made(checker, expression, status, why);
		checker->checked->node_types[node] = made;
	}

	/* A module's variable is made before the shader runs. */
	if (space == WGSL_SPACE_PRIVATE) {
		status = wgsl_expression_need(checker, expression, WGSL_STAGE_OVERRIDE, "this must be a constant or an override expression");
		if (status != 0)
			return status;
	}

	/* The value is converted to what the variable holds. */
	found = wgsl_type_at(&checker->checked->types, made);
	status = wgsl_expression_use(checker, expression, found->element);
	if (status != 0)
		return status;

	/* Succeeded: the variable has its value. */
	return 0;
}

/* Reads the address space and access mode of a variable's template list; NONE for what is not written. */
static int
declare_variable_space(
	struct wgsl_checker *checker,
	uint32_t node,
	enum wgsl_space *space,
	enum wgsl_access *access)
{
	const struct wgsl_node *nodes;
	uint32_t first;
	uint32_t second;
	uint32_t third;
	uint32_t number;
	int status;

	/* The list holds the space and after it the access mode. */
	nodes = checker->checked->module->nodes;
	first = nodes[node].a;
	second = 0;
	third = 0;
	if (first != 0)
		second = nodes[first].next;
	if (second != 0)
		third = nodes[second].next;
	if (third != 0) {
		status = wgsl_check_refuse(checker, third, "the wrong number of arguments in '<' and '>'");
		return status;
	}

	/* The spaces and access modes are numbered as the predeclared names are. */
	*space = WGSL_SPACE_NONE;
	*access = WGSL_ACCESS_NONE;
	if (first != 0) {
		status = wgsl_type_enumerant(checker, first, WGSL_NAME_FUNCTION, WGSL_NAME_STORAGE, "an address space is expected", &number);
		if (status != 0)
			return status;
		*space = (enum wgsl_space)(number - WGSL_NAME_FUNCTION + (uint32_t)WGSL_SPACE_FUNCTION);
	}
	if (second != 0) {
		status = wgsl_type_enumerant(checker, second, WGSL_NAME_READ, WGSL_NAME_READ_WRITE, "an access mode is expected", &number);
		if (status != 0)
			return status;
		*access = (enum wgsl_access)(number - WGSL_NAME_READ + (uint32_t)WGSL_ACCESS_READ);
	}

	/* Succeeded: the space and the access are read. */
	return 0;
}

/* Makes the type of a structure from its members, refusing a second member of one name. */
static int
declare_structure(
	struct wgsl_checker *checker,
	uint32_t node)
{
	const struct wgsl_node *nodes;
	const char *why;
	uint32_t member;
	uint32_t made;
	uint32_t at;
	uint32_t place;
	uint32_t index;
	uint32_t count;
	int status;

	/* Gathers the members, with what their attributes ask. */
	nodes = checker->checked->module->nodes;
	wb_vector_clear(&checker->members);
	for (member = nodes[node].a; member != 0; member = nodes[member].next) {
		status = declare_member(checker, node, member);
		if (status != 0)
			return status;
	}

	/* The table takes a copy of them; the structure is named by its node. */
	why = "";
	at = 0;
	made = 0;
	count = (uint32_t)checker->members.count;
	status = wgsl_type_struct(&checker->checked->types, node, checker->members.items, count, &made, &at, &why);
	if (status == EINVAL) {
		/* A full table refuses the structure itself; anything else is about the member at. */
		place = node;
		if (checker->checked->types.types.count < WGSL_MAX_TYPES) {
			place = nodes[node].a;
			for (index = 0; index < at; index++)
				place = nodes[place].next;
		}
		status = wgsl_check_refuse(checker, place, why);
		return status;
	}
	if (status != 0)
		return status;
	checker->checked->node_types[node] = made;

	/* Succeeded: the structure has its type. */
	return 0;
}

/* Adds one member of a structure to the ones being gathered. */
static int
declare_member(
	struct wgsl_checker *checker,
	uint32_t structure,
	uint32_t node)
{
	const struct wgsl_module *module;
	const struct wgsl_token *token;
	const struct wgsl_node *attribute;
	struct wgsl_member member;
	uint32_t symbol;
	uint32_t index;
	int status;

	/* The later of two members of one name is refused at its name. */
	module = checker->checked->module;
	symbol = checker->checked->names.symbols[module->nodes[node].token];
	if (checker->member_marks[symbol] == structure) {
		token = &module->tokens[module->nodes[node].token];
		wgsl_error_set(checker->error, token->offset, token->length, "the member is already in this structure");
		return EINVAL;
	}
	checker->member_marks[symbol] = structure;

	/* The member's type was found when its node was typed. */
	memset(&member, 0, sizeof(member));
	member.name = symbol;
	member.type = checker->checked->node_types[node];

	/* Its alignment and size are the ones written, if any. */
	for (index = module->nodes[node].attributes; index != 0; index = attribute->next) {
		attribute = &module->nodes[index];
		status = 0;
		if (attribute->detail == WGSL_ATTRIBUTE_ALIGN)
			status = declare_attribute(checker, index, &member.align);
		else if (attribute->detail == WGSL_ATTRIBUTE_SIZE)
			status = declare_attribute(checker, index, &member.size);
		if (status != 0)
			return status;
	}

	/* Adds it to the ones gathered. */
	status = wb_vector_push(&checker->members, &member);
	if (status != 0)
		return status;

	/* Succeeded: the member is gathered. */
	return 0;
}

/* Reads the positive integer constant of an attribute of one value. */
static int
declare_attribute(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t *value)
{
	uint32_t argument;
	int64_t integer;
	int status;

	/* A value this stage does not work out cannot set a layout, so it is refused. */
	argument = checker->checked->module->nodes[node].a;
	if (checker->checked->node_stages[argument] == WGSL_STAGE_UNKNOWN) {
		status = wgsl_check_refuse(checker, argument, "this must be a constant expression");
		return status;
	}

	/* The one argument must be a constant i32 or u32. */
	status = wgsl_constant_required(checker, argument, &integer);
	if (status != 0)
		return status;

	/* An alignment or a size of nothing means nothing. */
	if (integer < 1) {
		status = wgsl_check_refuse(checker, argument, "the value must be positive");
		return status;
	}
	*value = (uint32_t)integer;

	/* Succeeded: the value is read. */
	return 0;
}

/* Whether a type is a texture or a sampler. */
static int
declare_opaque(
	const struct wgsl_checker *checker,
	uint32_t type)
{
	const struct wgsl_type *found;

	/* The kinds of the textures and samplers follow one another. */
	found = wgsl_type_at(&checker->checked->types, type);
	if (found->kind < WGSL_TYPE_SAMPLER || found->kind > WGSL_TYPE_TEXTURE_EXTERNAL)
		return 0;

	/* Succeeded: it is one. */
	return 1;
}
