/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The parts of values and of memory: a member of a structure or components of
 * a vector named after '.', an element or a column taken by '[]', and the
 * operators & and * that go between a reference and a pointer.
 *
 * A part of memory (through a reference or a pointer) is a reference to that
 * part in the same address space with the same access.  A part of a value is a
 * value, which is worked out when the value and the index are constants; an
 * index that is no constant takes a constant value in its concrete type.  The
 * members of the structures that built-in functions give are found by their
 * words.
 */

#include "wgsl/builtin.h"
#include "wgsl/check-internal.h"
#include "wgsl/internal.h"

#include <errno.h>
#include <string.h>

/* The texts of the refusals. */
#define ACCESS_NOT_VALUE	"this is not a value"
#define ACCESS_NOT_COMPONENT	"this is not a component of the vector"
#define ACCESS_NO_MEMBER	"the structure has no such member"
#define ACCESS_NOT_INDEX	"an index must be an i32 or a u32"
#define ACCESS_OUT_OF_RANGE	"the index is out of range"
#define ACCESS_NOT_POINTER	"this is not a pointer"
#define ACCESS_NO_ADDRESS	"this has no address"
#define ACCESS_NO_PART_ADDRESS	"a component of a vector has no address"
#define ACCESS_NO_NAMED_PARTS	"this type has no parts with names"
#define ACCESS_NOT_INDEXED	"this type cannot be indexed"

/* The letters that name a vector's components, two sets of four, and the most of one set that may be named. */
#define ACCESS_LETTERS		"xyzwrgba"
#define ACCESS_SET		4U
#define ACCESS_COMPONENTS	4U

/* What a part is taken from. */
struct access_base {
	uint32_t type;			/* the value's type, or what the memory holds */
	enum wgsl_space space;		/* of memory only */
	enum wgsl_access access;
	int memory;			/* a reference or a pointer */
	int pointer;
};

static int access_base(struct wgsl_checker *checker, uint32_t node, struct access_base *base);
static int access_swizzle(struct wgsl_checker *checker, uint32_t node, const struct access_base *base);
static int access_components(struct wgsl_checker *checker, uint32_t node, uint32_t count, uint32_t *components, uint32_t *length);
static int access_field(struct wgsl_checker *checker, uint32_t node, const struct access_base *base);
static uint32_t access_member_find(const struct wgsl_checker *checker, uint32_t node, uint32_t type);
static int access_element(struct wgsl_checker *checker, uint32_t node, const struct access_base *base);
static int access_index_type(struct wgsl_checker *checker, uint32_t node, uint32_t *type);
static int access_range(struct wgsl_checker *checker, uint32_t node, const struct wgsl_type *whole, int64_t *value);
static int access_reference(struct wgsl_checker *checker, uint32_t node, const struct access_base *base, uint32_t store);
static int access_component_of_vector(const struct wgsl_checker *checker, uint32_t node);
static int access_view(struct wgsl_checker *checker, uint32_t node, enum wgsl_type_kind kind, enum wgsl_space space, uint32_t store, enum wgsl_access access, uint32_t *view);
static int access_token_refuse(struct wgsl_checker *checker, uint32_t node, const char *text);

/*
 * Works out a member of a structure or the components of a vector named after
 * '.'.
 */
int
wgsl_access_member(
	struct wgsl_checker *checker,
	uint32_t node)
{
	const struct wgsl_node *expression;
	const struct wgsl_type *found;
	struct access_base base;
	int status;

	/* What the name is a part of. */
	expression = &checker->checked->module->nodes[node];
	status = access_base(checker, expression->a, &base);
	if (status != 0)
		return status;

	/* A vector's components and a structure's members are the parts with names. */
	found = wgsl_type_at(&checker->checked->types, base.type);
	if (found->kind == WGSL_TYPE_VECTOR)
		status = access_swizzle(checker, node, &base);
	else if (found->kind == WGSL_TYPE_STRUCT)
		status = access_field(checker, node, &base);
	else
		status = wgsl_check_refuse(checker, expression->a, ACCESS_NO_NAMED_PARTS);
	if (status != 0)
		return status;

	/* Succeeded: the part is worked out. */
	return 0;
}

/*
 * Works out an element of an array or a vector, or a column of a matrix, taken
 * by '[]'.
 */
int
wgsl_access_index(
	struct wgsl_checker *checker,
	uint32_t node)
{
	const struct wgsl_node *expression;
	const struct wgsl_type *found;
	struct access_base base;
	int status;

	/* What the index takes a part of. */
	expression = &checker->checked->module->nodes[node];
	status = access_base(checker, expression->a, &base);
	if (status != 0)
		return status;

	/* Only vectors, matrices and arrays have elements. */
	found = wgsl_type_at(&checker->checked->types, base.type);
	if (found->kind != WGSL_TYPE_VECTOR && found->kind != WGSL_TYPE_MATRIX && found->kind != WGSL_TYPE_ARRAY) {
		status = wgsl_check_refuse(checker, expression->a, ACCESS_NOT_INDEXED);
		return status;
	}
	status = access_element(checker, node, &base);
	if (status != 0)
		return status;

	/* Succeeded: the element is worked out. */
	return 0;
}

/*
 * Makes the pointer of a reference.
 */
int
wgsl_access_address(
	struct wgsl_checker *checker,
	uint32_t node)
{
	const struct wgsl_type *found;
	uint32_t operand;
	uint32_t stage;
	uint32_t store;
	uint32_t view;
	enum wgsl_space space;
	enum wgsl_access access;
	int component;
	int status;

	/* A type or a function is no value. */
	operand = checker->checked->module->nodes[node].a;
	stage = checker->checked->node_stages[operand];
	if (stage == WGSL_STAGE_NONE) {
		status = wgsl_check_refuse(checker, operand, ACCESS_NOT_VALUE);
		return status;
	}

	/* Only memory has an address, and the handles of textures and samplers have none. */
	found = wgsl_type_at(&checker->checked->types, checker->checked->node_types[operand]);
	if (found->kind != WGSL_TYPE_REFERENCE || found->count == (uint32_t)WGSL_SPACE_HANDLE) {
		status = wgsl_check_refuse(checker, operand, ACCESS_NO_ADDRESS);
		return status;
	}
	store = found->element;
	space = (enum wgsl_space)found->count;
	access = (enum wgsl_access)found->detail;

	/* A pointer may not point into a vector. */
	component = access_component_of_vector(checker, operand);
	if (component != 0) {
		status = wgsl_check_refuse(checker, operand, ACCESS_NO_PART_ADDRESS);
		return status;
	}

	/* The pointer is to the same memory. */
	status = access_view(checker, node, WGSL_TYPE_POINTER, space, store, access, &view);
	if (status != 0)
		return status;
	wgsl_expression_give(checker, node, view, WGSL_STAGE_RUNTIME, 0U);

	/* Succeeded: the pointer. */
	return 0;
}

/*
 * Makes the reference of a pointer.
 */
int
wgsl_access_indirection(
	struct wgsl_checker *checker,
	uint32_t node)
{
	const struct wgsl_type *found;
	uint32_t operand;
	uint32_t stage;
	uint32_t pointer;
	uint32_t store;
	uint32_t view;
	enum wgsl_space space;
	enum wgsl_access access;
	int status;

	/* A type or a function is no value. */
	operand = checker->checked->module->nodes[node].a;
	stage = checker->checked->node_stages[operand];
	if (stage == WGSL_STAGE_NONE) {
		status = wgsl_check_refuse(checker, operand, ACCESS_NOT_VALUE);
		return status;
	}

	/* Only a pointer has something behind it; a reference is not loaded to find one. */
	pointer = checker->checked->node_types[operand];
	found = wgsl_type_at(&checker->checked->types, pointer);
	if (found->kind != WGSL_TYPE_POINTER) {
		status = wgsl_check_refuse(checker, operand, ACCESS_NOT_POINTER);
		return status;
	}
	store = found->element;
	space = (enum wgsl_space)found->count;
	access = (enum wgsl_access)found->detail;
	status = wgsl_expression_use(checker, operand, pointer);
	if (status != 0)
		return status;

	/* The reference is to the same memory. */
	status = access_view(checker, node, WGSL_TYPE_REFERENCE, space, store, access, &view);
	if (status != 0)
		return status;
	wgsl_expression_give(checker, node, view, WGSL_STAGE_RUNTIME, 0U);

	/* Succeeded: the reference. */
	return 0;
}

/*
 * Tells what a part is taken from: a value, or the memory of a reference or a
 * pointer.  A pointer's part is as that of what it points at, and the pointer
 * is taken as it is.
 */
static int
access_base(
	struct wgsl_checker *checker,
	uint32_t node,
	struct access_base *base)
{
	const struct wgsl_type *found;
	uint32_t stage;
	uint32_t type;
	int status;

	/* A type or a function has no parts. */
	memset(base, 0, sizeof(*base));
	stage = checker->checked->node_stages[node];
	if (stage == WGSL_STAGE_NONE) {
		status = wgsl_check_refuse(checker, node, ACCESS_NOT_VALUE);
		return status;
	}

	/* A view's parts are those of what it holds. */
	type = checker->checked->node_types[node];
	found = wgsl_type_at(&checker->checked->types, type);
	base->type = type;
	if (found->kind == WGSL_TYPE_REFERENCE || found->kind == WGSL_TYPE_POINTER) {
		base->memory = 1;
		base->type = found->element;
		base->space = (enum wgsl_space)found->count;
		base->access = (enum wgsl_access)found->detail;
	}

	/* A pointer is used as a pointer; a reference is left as it is. */
	if (found->kind == WGSL_TYPE_POINTER) {
		base->pointer = 1;
		status = wgsl_expression_use(checker, node, type);
		if (status != 0)
			return status;
	}

	/* Succeeded: what the part is taken from. */
	return 0;
}

/*
 * Takes the components of a vector that the letters after '.' name: one of
 * memory is a reference to it, and several of memory are loaded from the whole
 * vector.
 */
static int
access_swizzle(
	struct wgsl_checker *checker,
	uint32_t node,
	const struct access_base *base)
{
	const struct wgsl_node *expression;
	const struct wgsl_type *found;
	union wgsl_slot slots[ACCESS_COMPONENTS];
	const char *why;
	uint32_t components[ACCESS_COMPONENTS];
	uint32_t length;
	uint32_t element;
	uint32_t type;
	uint32_t number;
	uint32_t made;
	uint32_t stage;
	uint32_t index;
	int quiet;
	int status;

	/* The letters say which components, and how many. */
	expression = &checker->checked->module->nodes[node];
	found = wgsl_type_at(&checker->checked->types, base->type);
	element = found->element;
	status = access_components(checker, node, found->count, components, &length);
	if (status != 0)
		return status;

	/* One component of memory is a part of the memory. */
	if (base->memory != 0 && length == 1U) {
		status = access_reference(checker, node, base, element);
		return status;
	}

	/* One is of the component's type, more are a vector of it. */
	type = element;
	why = NULL;
	if (length > 1U) {
		status = wgsl_type_vector(&checker->checked->types, element, length, &type, &why);
		if (status != 0)
			return wgsl_check_made(checker, node, status, why);
	}

	/* Several components of memory are loaded from the whole vector. */
	if (base->memory != 0) {
		if (base->pointer == 0) {
			status = wgsl_expression_use(checker, expression->a, base->type);
			if (status != 0)
				return status;
		}
		wgsl_expression_give(checker, node, type, WGSL_STAGE_RUNTIME, 0U);
		return 0;
	}

	/* A value's components are those of it. */
	status = wgsl_expression_use(checker, expression->a, base->type);
	if (status != 0)
		return status;
	stage = checker->checked->node_stages[expression->a];
	number = checker->checked->node_constants[expression->a];
	quiet = wgsl_expression_quiet(checker, node);
	made = 0;
	if (stage == WGSL_STAGE_CONST && quiet == 0 && number != 0U) {
		for (index = 0; index < length; index++)
			slots[index] = wgsl_value_slot(&checker->checked->values, number, components[index]);
		status = wgsl_value_make(&checker->checked->values, &checker->checked->types, type, slots, &made, &why);
		if (status != 0)
			return wgsl_check_made(checker, node, status, why);
	}
	wgsl_expression_give(checker, node, type, (enum wgsl_stage)stage, made);

	/* Succeeded: the components. */
	return 0;
}

/*
 * Reads the letters of a swizzle: at most four, all of one of the two sets and
 * within the vector's count.
 */
static int
access_components(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t count,
	uint32_t *components,
	uint32_t *length)
{
	const struct wgsl_module *module;
	const char *text;
	const char *at;
	size_t bytes;
	uint32_t position;
	uint32_t set;
	uint32_t index;
	int status;

	/* A name of more letters than a vector has components names none. */
	module = checker->checked->module;
	text = wgsl_module_text(module, module->nodes[node].token, &bytes);
	if (bytes > ACCESS_COMPONENTS) {
		status = access_token_refuse(checker, node, ACCESS_NOT_COMPONENT);
		return status;
	}

	/* Each letter is one component of the vector, in the set of the first. */
	set = 0;
	for (index = 0; index < (uint32_t)bytes; index++) {
		at = strchr(ACCESS_LETTERS, text[index]);
		if (at == NULL) {
			status = access_token_refuse(checker, node, ACCESS_NOT_COMPONENT);
			return status;
		}
		position = (uint32_t)(at - ACCESS_LETTERS);
		if (index == 0U)
			set = position / ACCESS_SET;
		components[index] = position % ACCESS_SET;
		if (position / ACCESS_SET != set || components[index] >= count) {
			status = access_token_refuse(checker, node, ACCESS_NOT_COMPONENT);
			return status;
		}
	}
	*length = (uint32_t)bytes;

	/* Succeeded: the components are named. */
	return 0;
}

/* Takes the member of a structure that the name after '.' says. */
static int
access_field(
	struct wgsl_checker *checker,
	uint32_t node,
	const struct access_base *base)
{
	const struct wgsl_node *expression;
	const struct wgsl_type *found;
	const struct wgsl_member *members;
	const char *why;
	uint32_t count;
	uint32_t index;
	uint32_t type;
	uint32_t number;
	uint32_t made;
	uint32_t stage;
	int quiet;
	int status;

	/* The members are looked through for the name. */
	expression = &checker->checked->module->nodes[node];
	found = wgsl_type_at(&checker->checked->types, base->type);
	count = found->member_count;
	index = access_member_find(checker, node, base->type);
	if (index == count) {
		status = access_token_refuse(checker, node, ACCESS_NO_MEMBER);
		return status;
	}
	members = wgsl_member_at(&checker->checked->types, base->type, index);
	type = members->type;

	/* A member of memory is a part of it. */
	if (base->memory != 0) {
		status = access_reference(checker, node, base, type);
		return status;
	}

	/* A value's member is a value. */
	status = wgsl_expression_use(checker, expression->a, base->type);
	if (status != 0)
		return status;
	stage = checker->checked->node_stages[expression->a];
	number = checker->checked->node_constants[expression->a];
	quiet = wgsl_expression_quiet(checker, node);
	made = 0;
	why = NULL;
	if (stage == WGSL_STAGE_CONST && quiet == 0 && number != 0U) {
		status = wgsl_value_part(&checker->checked->values, &checker->checked->types, number, index, &made, &why);
		if (status != 0)
			return wgsl_check_made(checker, node, status, why);
	}
	wgsl_expression_give(checker, node, type, (enum wgsl_stage)stage, made);

	/* Succeeded: the member. */
	return 0;
}

/*
 * Gives which member of a structure the name after '.' says, or how many
 * members it has when none does.
 */
static uint32_t
access_member_find(
	const struct wgsl_checker *checker,
	uint32_t node,
	uint32_t type)
{
	const struct wgsl_node *expression;
	const struct wgsl_type *found;
	const struct wgsl_member *members;
	const char *text;
	size_t length;
	uint32_t name;
	uint32_t index;
	int known;

	/* A structure a built-in function gives names its members by words. */
	expression = &checker->checked->module->nodes[node];
	found = wgsl_type_at(&checker->checked->types, type);
	if (found->count >= WGSL_BUILTIN_RESULT_NAME) {
		text = wgsl_module_text(checker->checked->module, expression->token, &length);
		known = wgsl_builtin_member(found->count, text, length, &index);
		if (known == 0)
			index = found->member_count;
		return index;
	}

	/* A declared structure's members are known by their names' numbers. */
	members = wgsl_member_at(&checker->checked->types, type, 0U);
	name = checker->checked->names.symbols[expression->token];
	for (index = 0; index < found->member_count; index++) {
		if (members[index].name == name)
			break;
	}

	/* Succeeded: the member, or the count of them. */
	return index;
}

/* Takes an element of a vector or an array, or a column of a matrix. */
static int
access_element(
	struct wgsl_checker *checker,
	uint32_t node,
	const struct access_base *base)
{
	const struct wgsl_node *expression;
	const struct wgsl_type *found;
	const char *why;
	int64_t value;
	uint32_t whole;
	uint32_t element;
	uint32_t type;
	uint32_t number;
	uint32_t base_number;
	uint32_t made;
	uint32_t stage;
	uint32_t index_stage;
	int quiet;
	int status;

	/* The index is an i32 or a u32, and a constant one is within what is indexed. */
	expression = &checker->checked->module->nodes[node];
	status = access_index_type(checker, expression->b, &type);
	if (status != 0)
		return status;
	value = 0;
	found = wgsl_type_at(&checker->checked->types, base->type);
	status = access_range(checker, expression->b, found, &value);
	if (status != 0)
		return status;
	index_stage = checker->checked->node_stages[expression->b];

	/* A constant value indexed by what is no constant is a value of its concrete type. */
	whole = base->type;
	stage = WGSL_STAGE_RUNTIME;
	if (base->memory == 0) {
		stage = checker->checked->node_stages[expression->a];
		if (stage == WGSL_STAGE_CONST && index_stage != WGSL_STAGE_CONST) {
			status = wgsl_expression_concrete(checker, expression->a, whole, &whole);
			if (status != 0)
				return status;
		}
		status = wgsl_expression_use(checker, expression->a, whole);
		if (status != 0)
			return status;
		if (index_stage > stage)
			stage = index_stage;
	}

	/* The element's type, a matrix's being a column of it. */
	found = wgsl_type_at(&checker->checked->types, whole);
	element = found->element;
	why = NULL;
	if (found->kind == WGSL_TYPE_MATRIX) {
		status = wgsl_type_vector(&checker->checked->types, element, found->detail, &element, &why);
		if (status != 0)
			return wgsl_check_made(checker, node, status, why);
	}

	/* An element of memory is a part of it. */
	if (base->memory != 0) {
		status = access_reference(checker, node, base, element);
		return status;
	}

	/* A constant element of a constant value is worked out. */
	number = checker->checked->node_constants[expression->b];
	base_number = checker->checked->node_constants[expression->a];
	quiet = wgsl_expression_quiet(checker, node);
	made = 0;
	if (stage == WGSL_STAGE_CONST && quiet == 0 && base_number != 0U && number != 0U) {
		status = wgsl_value_part(&checker->checked->values, &checker->checked->types, base_number, (uint32_t)value, &made,
					 &why);
		if (status != 0)
			return wgsl_check_made(checker, node, status, why);
	}
	wgsl_expression_give(checker, node, element, (enum wgsl_stage)stage, made);

	/* Succeeded: the element. */
	return 0;
}

/* Takes an index as the i32 or u32 it must be, an abstract integer as an i32. */
static int
access_index_type(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t *type)
{
	int status;

	/* The index is loaded. */
	status = wgsl_expression_value(checker, node, type);
	if (status != 0)
		return status;

	/* Only the integers index. */
	if (*type == WGSL_TYPE_ABSTRACT_INT)
		*type = WGSL_TYPE_I32;
	if (*type != WGSL_TYPE_I32 && *type != WGSL_TYPE_U32) {
		status = wgsl_check_refuse(checker, node, ACCESS_NOT_INDEX);
		return status;
	}
	status = wgsl_expression_use(checker, node, *type);
	if (status != 0)
		return status;

	/* Succeeded: the index has its type. */
	return 0;
}

/*
 * Refuses a constant index that is negative or, of a count known when the
 * shader is made, past the last element, and gives its value.
 */
static int
access_range(
	struct wgsl_checker *checker,
	uint32_t node,
	const struct wgsl_type *whole,
	int64_t *value)
{
	union wgsl_slot slot;
	uint32_t number;
	int past;
	int status;

	/* Only a constant index that is worked out is judged. */
	number = checker->checked->node_constants[node];
	if (checker->checked->node_stages[node] != WGSL_STAGE_CONST || number == 0U)
		return 0;
	slot = wgsl_value_slot(&checker->checked->values, number, 0U);
	*value = slot.integer;

	/* An array sized by an override or at run time has no count to be past here. */
	past = 0;
	if (slot.integer >= (int64_t)whole->count)
		past = 1;
	if (whole->kind == WGSL_TYPE_ARRAY && whole->detail != WGSL_COUNT_FIXED)
		past = 0;
	if (slot.integer < 0 || past != 0) {
		status = wgsl_check_refuse(checker, node, ACCESS_OUT_OF_RANGE);
		return status;
	}

	/* Succeeded: the index is in range. */
	return 0;
}

/* Gives a node the reference to a part of the memory a part is taken from. */
static int
access_reference(
	struct wgsl_checker *checker,
	uint32_t node,
	const struct access_base *base,
	uint32_t store)
{
	uint32_t view;
	int status;

	/* The part is in the same space with the same access. */
	status = access_view(checker, node, WGSL_TYPE_REFERENCE, base->space, store, base->access, &view);
	if (status != 0)
		return status;
	wgsl_expression_give(checker, node, view, WGSL_STAGE_RUNTIME, 0U);

	/* Succeeded: the reference. */
	return 0;
}

/*
 * Whether a reference is to a component of a vector: an element of a vector,
 * or the one letter taken from it, of its memory or through a pointer.
 */
static int
access_component_of_vector(
	const struct wgsl_checker *checker,
	uint32_t node)
{
	const struct wgsl_node *expression;
	const struct wgsl_type *found;

	/* Only the two ways of taking a part can take a component. */
	expression = &checker->checked->module->nodes[node];
	if (expression->kind != WGSL_NODE_INDEX && expression->kind != WGSL_NODE_ACCESS)
		return 0;

	/* It is one when what it is taken from holds a vector. */
	found = wgsl_type_at(&checker->checked->types, checker->checked->node_types[expression->a]);
	if (found->kind == WGSL_TYPE_REFERENCE || found->kind == WGSL_TYPE_POINTER)
		found = wgsl_type_at(&checker->checked->types, found->element);
	return found->kind == WGSL_TYPE_VECTOR;
}

/* Gives the pointer or reference of a type in a space; only the storage space writes its access. */
static int
access_view(
	struct wgsl_checker *checker,
	uint32_t node,
	enum wgsl_type_kind kind,
	enum wgsl_space space,
	uint32_t store,
	enum wgsl_access access,
	uint32_t *view)
{
	const char *why;
	int status;

	/* The other spaces have one access each, which the table gives. */
	if (space != WGSL_SPACE_STORAGE)
		access = WGSL_ACCESS_NONE;
	why = NULL;
	status = wgsl_type_view(&checker->checked->types, kind, space, store, access, view, &why);
	if (status != 0)
		return wgsl_check_made(checker, node, status, why);

	/* Succeeded: the view. */
	return 0;
}

/* Refuses at the name after '.', a smaller place than the node's. */
static int
access_token_refuse(
	struct wgsl_checker *checker,
	uint32_t node,
	const char *text)
{
	const struct wgsl_module *module;
	const struct wgsl_token *token;

	/* The place is the name's. */
	module = checker->checked->module;
	token = &module->tokens[module->nodes[node].token];
	wgsl_error_set(checker->error, token->offset, token->length, text);

	/* The module is not one that may be. */
	return EINVAL;
}
