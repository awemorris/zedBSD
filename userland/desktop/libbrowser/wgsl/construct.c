/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The value constructors of WGSL, such as vec3f(...), array(...), S(...) and
 * f32(...): the arguments each takes, the type it gives and, when every
 * argument is a constant, the value.
 *
 * A constructor with a written type takes its arguments as parts of that type;
 * a vecN, matCxR or array written without one chooses its component or element
 * type from the arguments.  The arguments are walked in passes, one to learn
 * their count, stage and shapes, and one to take each as the type decided, so
 * that nothing descends into an argument.
 */

#include "wgsl/builtin.h"
#include "wgsl/check-internal.h"

#include <errno.h>
#include <string.h>

/* The texts of the refusals. */
#define CONSTRUCT_NOT_MADE	"this type cannot be made from values"
#define CONSTRUCT_ARGUMENTS	"these arguments cannot make this type"
#define CONSTRUCT_ELEMENTS	"an array takes one value for each element"
#define CONSTRUCT_MEMBERS	"a structure takes one value for each member"
#define CONSTRUCT_ONE_TYPE	"these values do not have one type"
#define CONSTRUCT_MOST		"an array made from values has at most 2047 elements"

/* The most arguments of an array made from values, and the most scalars of a vector or matrix. */
#define CONSTRUCT_MOST_ELEMENTS	2047U
#define CONSTRUCT_SLOTS		16U

/* The most arrays one inside another that the walk down an element type goes. */
#define CONSTRUCT_DEPTH		16U

/* The scalar kinds a component may be, and those of a matrix, a bit for each. */
#define CONSTRUCT_SCALARS	((1U << WGSL_TYPE_BOOL) | (1U << WGSL_TYPE_I32) | (1U << WGSL_TYPE_U32) | (1U << WGSL_TYPE_F32) | (1U << WGSL_TYPE_F16) | (1U << WGSL_TYPE_ABSTRACT_INT) | (1U << WGSL_TYPE_ABSTRACT_FLOAT))
#define CONSTRUCT_FLOATS	((1U << WGSL_TYPE_F32) | (1U << WGSL_TYPE_F16) | (1U << WGSL_TYPE_ABSTRACT_FLOAT))

/* What the arguments of a constructor are together. */
struct construct_arguments {
	uint32_t first;		/* the node of the first argument, or 0 */
	uint32_t count;		/* how many there are */
	uint32_t stage;		/* the latest of their stages; a constant when there are none */
};

/* What a type is made of, as a constructor sees a scalar, a vector or a matrix. */
struct construct_shape {
	uint32_t kind;		/* the scalar kind, or 0 when the type is none of these */
	uint32_t columns;	/* 1 but for a matrix */
	uint32_t rows;		/* the components; 1 for a scalar */
};

static void construct_gather(const struct wgsl_checker *checker, uint32_t node, struct construct_arguments *arguments);
static int construct_load(struct wgsl_checker *checker, const struct construct_arguments *arguments);
static void construct_shape_of(const struct wgsl_types *types, uint32_t type, struct construct_shape *shape);
static int construct_argument_shape(struct wgsl_checker *checker, uint32_t argument, struct construct_shape *shape, uint32_t *type);
static int construct_refuse(struct wgsl_checker *checker, uint32_t node, const char *text);
static int construct_zero(struct wgsl_checker *checker, uint32_t node, uint32_t type);
static int construct_cast(struct wgsl_checker *checker, uint32_t node, const struct construct_arguments *arguments, uint32_t type);
static int construct_join(struct wgsl_checker *checker, uint32_t node, const struct construct_arguments *arguments, uint32_t type, uint32_t repeat);
static int construct_components(struct wgsl_checker *checker, uint32_t node, const struct construct_arguments *arguments, uint32_t type, uint32_t component, uint32_t repeat);
static int construct_scalar(struct wgsl_checker *checker, uint32_t node, const struct construct_arguments *arguments, uint32_t type);
static int construct_vector(struct wgsl_checker *checker, uint32_t node, const struct construct_arguments *arguments, uint32_t type);
static int construct_matrix(struct wgsl_checker *checker, uint32_t node, const struct construct_arguments *arguments, uint32_t type);
static int construct_array(struct wgsl_checker *checker, uint32_t node, const struct construct_arguments *arguments, uint32_t type);
static int construct_structure(struct wgsl_checker *checker, uint32_t node, const struct construct_arguments *arguments, uint32_t type);
static int construct_total(struct wgsl_checker *checker, const struct construct_arguments *arguments, uint32_t size, uint32_t *total);
static int construct_kind(struct wgsl_checker *checker, const struct construct_arguments *arguments, uint32_t allowed, uint32_t *kind);
static int construct_inferred_vector(struct wgsl_checker *checker, uint32_t node, const struct construct_arguments *arguments, uint32_t size);
static int construct_inferred_matrix(struct wgsl_checker *checker, uint32_t node, const struct construct_arguments *arguments, uint32_t columns, uint32_t rows);
static int construct_inferred_array(struct wgsl_checker *checker, uint32_t node, const struct construct_arguments *arguments);
static int construct_element_type(struct wgsl_checker *checker, uint32_t argument, uint32_t *type);
static uint32_t construct_leaf(const struct wgsl_checker *checker, uint32_t type);
static int construct_same_shape(const struct wgsl_checker *checker, uint32_t first, uint32_t second);
static int construct_retype(struct wgsl_checker *checker, uint32_t node, uint32_t type, uint32_t kind, uint32_t *made);

/*
 * Works out a CALL node that constructs a value of a written type: a type, an
 * alias, a structure or a type generator with its template list.
 */
int
wgsl_construct_typed(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t type)
{
	const struct wgsl_type *found;
	struct construct_arguments arguments;
	uint32_t callee;
	int status;

	/* The arguments are counted first. */
	construct_gather(checker, node, &arguments);

	/* Only a constructible type has values of its own. */
	callee = checker->checked->module->nodes[node].a;
	found = wgsl_type_at(&checker->checked->types, type);
	if ((found->flags & WGSL_TYPE_CONSTRUCTIBLE) == 0) {
		status = wgsl_check_refuse(checker, callee, CONSTRUCT_NOT_MADE);
		return status;
	}

	/* Every argument is a value. */
	status = construct_load(checker, &arguments);
	if (status != 0)
		return status;

	/* Without arguments every constructible type is its zero value. */
	if (arguments.count == 0U) {
		status = construct_zero(checker, node, type);
		return status;
	}

	/* Each kind of type takes its arguments its own way. */
	switch (found->kind) {
	case WGSL_TYPE_VECTOR:
		status = construct_vector(checker, node, &arguments, type);
		break;
	case WGSL_TYPE_MATRIX:
		status = construct_matrix(checker, node, &arguments, type);
		break;
	case WGSL_TYPE_ARRAY:
		status = construct_array(checker, node, &arguments, type);
		break;
	case WGSL_TYPE_STRUCT:
		status = construct_structure(checker, node, &arguments, type);
		break;
	default:
		status = construct_scalar(checker, node, &arguments, type);
		break;
	}
	if (status != 0)
		return status;

	/* Succeeded: the value is constructed. */
	return 0;
}

/*
 * Works out a CALL node of vecN, matCxR or array written without a template
 * list, which takes its component or element type from the arguments.
 */
int
wgsl_construct_inferred(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t generator)
{
	struct construct_arguments arguments;
	uint32_t index;
	int status;

	/* Every argument is a value. */
	construct_gather(checker, node, &arguments);
	status = construct_load(checker, &arguments);
	if (status != 0)
		return status;

	/* The generator says the shape; the vectors and the matrices are numbered in the order of their sizes. */
	if (generator == WGSL_NAME_ARRAY) {
		status = construct_inferred_array(checker, node, &arguments);
	} else if (generator >= WGSL_NAME_VEC2 && generator <= WGSL_NAME_VEC4) {
		status = construct_inferred_vector(checker, node, &arguments, generator - WGSL_NAME_VEC2 + 2U);
	} else {
		index = generator - WGSL_NAME_MAT2X2;
		status = construct_inferred_matrix(checker, node, &arguments, index / 3U + 2U, index % 3U + 2U);
	}
	if (status != 0)
		return status;

	/* Succeeded: the value is constructed. */
	return 0;
}

/* Counts the arguments of a CALL node and finds the latest of their stages. */
static void
construct_gather(
	const struct wgsl_checker *checker,
	uint32_t node,
	struct construct_arguments *arguments)
{
	const struct wgsl_node *nodes;
	uint32_t argument;
	uint32_t stage;

	/* A call without arguments is a constant. */
	nodes = checker->checked->module->nodes;
	arguments->first = nodes[node].b;
	arguments->count = 0;
	arguments->stage = WGSL_STAGE_CONST;

	/* The stages are in the order in which the values become known. */
	for (argument = arguments->first; argument != 0U; argument = nodes[argument].next) {
		arguments->count++;
		stage = checker->checked->node_stages[argument];
		if (stage > arguments->stage)
			arguments->stage = stage;
	}
}

/* Refuses an argument that is no value or cannot be read. */
static int
construct_load(
	struct wgsl_checker *checker,
	const struct construct_arguments *arguments)
{
	const struct wgsl_node *nodes;
	uint32_t argument;
	uint32_t type;
	int status;

	/* Each argument is taken from its reference, if it is one. */
	nodes = checker->checked->module->nodes;
	for (argument = arguments->first; argument != 0U; argument = nodes[argument].next) {
		status = wgsl_expression_value(checker, argument, &type);
		if (status != 0)
			return status;
	}

	/* Succeeded: every argument is a value. */
	return 0;
}

/* Reads what a type is made of. */
static void
construct_shape_of(
	const struct wgsl_types *types,
	uint32_t type,
	struct construct_shape *shape)
{
	const struct wgsl_type *found;

	/* What is no scalar, vector or matrix has no kind. */
	found = wgsl_type_at(types, type);
	shape->kind = 0;
	shape->columns = 1;
	shape->rows = 1;
	switch (found->kind) {
	case WGSL_TYPE_BOOL:
	case WGSL_TYPE_I32:
	case WGSL_TYPE_U32:
	case WGSL_TYPE_F32:
	case WGSL_TYPE_F16:
	case WGSL_TYPE_ABSTRACT_INT:
	case WGSL_TYPE_ABSTRACT_FLOAT:
		shape->kind = found->kind;
		break;
	case WGSL_TYPE_VECTOR:
		shape->kind = found->element;
		shape->rows = found->count;
		break;
	case WGSL_TYPE_MATRIX:
		shape->kind = found->element;
		shape->columns = found->count;
		shape->rows = found->detail;
		break;
	default:
		break;
	}
}

/* Gives the loaded type of an argument and what it is made of. */
static int
construct_argument_shape(
	struct wgsl_checker *checker,
	uint32_t argument,
	struct construct_shape *shape,
	uint32_t *type)
{
	int status;

	/* The load was checked before; its type is read again here. */
	status = wgsl_expression_value(checker, argument, type);
	if (status != 0)
		return status;
	construct_shape_of(&checker->checked->types, *type, shape);

	/* Succeeded: the shape is read. */
	return 0;
}

/* Refuses a constructor at the whole of its call. */
static int
construct_refuse(
	struct wgsl_checker *checker,
	uint32_t node,
	const char *text)
{
	int status;

	/* The refusal is the whole call's. */
	status = wgsl_check_refuse(checker, node, text);
	return status;
}

/* Gives a node the zero value of a type, which is a constant. */
static int
construct_zero(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t type)
{
	const char *why;
	uint32_t made;
	int status;

	/* A zero value takes no scalars of its own. */
	why = NULL;
	status = wgsl_value_zero(&checker->checked->values, &checker->checked->types, type, &made);
	if (status != 0)
		return wgsl_check_made(checker, node, status, why);
	wgsl_expression_give(checker, node, type, WGSL_STAGE_CONST, made);

	/* Succeeded: the zero value. */
	return 0;
}

/*
 * Converts the one argument, a scalar, vector or matrix, to a type of the same
 * shape, component by component.  The argument is taken as it is, in its
 * concrete type when it is no constant, and the call makes the value.
 */
static int
construct_cast(
	struct wgsl_checker *checker,
	uint32_t node,
	const struct construct_arguments *arguments,
	uint32_t type)
{
	const char *why;
	uint32_t argument;
	uint32_t taken;
	uint32_t number;
	uint32_t made;
	int quiet;
	int status;

	/* What the argument is taken as. */
	argument = arguments->first;
	status = wgsl_expression_value(checker, argument, &taken);
	if (status != 0)
		return status;
	if (arguments->stage != WGSL_STAGE_CONST) {
		status = wgsl_expression_concrete(checker, argument, taken, &taken);
		if (status != 0)
			return status;
	}
	status = wgsl_expression_use(checker, argument, taken);
	if (status != 0)
		return status;

	/* A constant argument that is evaluated gives a value. */
	number = checker->checked->node_constants[argument];
	quiet = wgsl_expression_quiet(checker, node);
	made = 0;
	if (arguments->stage == WGSL_STAGE_CONST && quiet == 0 && number != 0U) {
		why = NULL;
		status = wgsl_construct_cast_value(&checker->checked->values, &checker->checked->types, number, type, &made, &why);
		if (status != 0)
			return wgsl_check_made(checker, node, status, why);
	}
	wgsl_expression_give(checker, node, type, (enum wgsl_stage)arguments->stage, made);

	/* Succeeded: the converted value. */
	return 0;
}

/*
 * Makes the value of a scalar, vector or matrix converted component by
 * component to a type, as a value constructor converts it; a value of the type
 * already is itself.
 */
int
wgsl_construct_cast_value(
	struct wgsl_values *values,
	const struct wgsl_types *types,
	uint32_t argument,
	uint32_t type,
	uint32_t *number,
	const char **why)
{
	const struct wgsl_value *value;
	struct construct_shape from;
	struct construct_shape to;
	union wgsl_slot slots[CONSTRUCT_SLOTS];
	union wgsl_slot slot;
	uint32_t index;
	uint32_t width;
	int status;

	/* The same type keeps the value. */
	value = wgsl_value_at(values, argument);
	if (value->type == type) {
		*number = argument;
		return 0;
	}
	construct_shape_of(types, value->type, &from);
	construct_shape_of(types, type, &to);

	/* Each component is converted as a scalar constructor converts it. */
	width = to.columns * to.rows;
	for (index = 0; index < width; index++) {
		slot = wgsl_value_slot(values, argument, index);
		status = wgsl_scalar_cast(from.kind, to.kind, slot, &slots[index], why);
		if (status != 0)
			return status;
	}
	status = wgsl_value_make(values, types, type, slots, number, why);
	if (status != 0)
		return status;

	/* Succeeded: the converted value. */
	return 0;
}

/*
 * Gives a node the value put together from the arguments, each taken repeat
 * times (more than once only for one scalar that fills a vector).
 */
static int
construct_join(
	struct wgsl_checker *checker,
	uint32_t node,
	const struct construct_arguments *arguments,
	uint32_t type,
	uint32_t repeat)
{
	const struct wgsl_node *nodes;
	const char *why;
	uint32_t argument;
	uint32_t number;
	uint32_t made;
	uint32_t time;
	int known;
	int quiet;
	int status;

	/* Only constants that are evaluated have parts to put together. */
	made = 0;
	quiet = wgsl_expression_quiet(checker, node);
	if (arguments->stage == WGSL_STAGE_CONST && quiet == 0) {
		nodes = checker->checked->module->nodes;
		wb_vector_clear(&checker->parts);
		known = 1;
		for (argument = arguments->first; argument != 0U; argument = nodes[argument].next) {
			number = checker->checked->node_constants[argument];
			if (number == 0U)
				known = 0;
			for (time = 0; time < repeat; time++) {
				status = wb_vector_push(&checker->parts, &number);
				if (status != 0)
					return status;
			}
		}
		if (known != 0) {
			why = NULL;
			status = wgsl_value_join(&checker->checked->values, &checker->checked->types, type, checker->parts.items,
						 (uint32_t)checker->parts.count, &made, &why);
			if (status != 0)
				return wgsl_check_made(checker, node, status, why);
		}
	}
	wgsl_expression_give(checker, node, type, (enum wgsl_stage)arguments->stage, made);

	/* Succeeded: the whole. */
	return 0;
}

/*
 * Takes each argument, a scalar or a vector, as parts of a vector or matrix of
 * a component kind, which each argument's kind must convert to, and puts them
 * together.
 */
static int
construct_components(
	struct wgsl_checker *checker,
	uint32_t node,
	const struct construct_arguments *arguments,
	uint32_t type,
	uint32_t component,
	uint32_t repeat)
{
	const struct wgsl_node *nodes;
	struct construct_shape shape;
	const char *why;
	uint32_t argument;
	uint32_t from;
	uint32_t taken;
	int converts;
	int status;

	/* Every kind converts, or the arguments as a whole do not fit. */
	nodes = checker->checked->module->nodes;
	for (argument = arguments->first; argument != 0U; argument = nodes[argument].next) {
		status = construct_argument_shape(checker, argument, &shape, &from);
		if (status != 0)
			return status;
		converts = wgsl_type_converts(&checker->checked->types, shape.kind, component);
		if (converts == 0) {
			status = construct_refuse(checker, node, CONSTRUCT_ARGUMENTS);
			return status;
		}
	}

	/* Each argument is taken as the component, or as a vector of it of its own size. */
	for (argument = arguments->first; argument != 0U; argument = nodes[argument].next) {
		status = construct_argument_shape(checker, argument, &shape, &from);
		if (status != 0)
			return status;
		taken = component;
		if (shape.rows > 1U) {
			why = NULL;
			status = wgsl_type_vector(&checker->checked->types, component, shape.rows, &taken, &why);
			if (status != 0)
				return wgsl_check_made(checker, node, status, why);
		}
		status = wgsl_expression_use(checker, argument, taken);
		if (status != 0)
			return status;
	}
	status = construct_join(checker, node, arguments, type, repeat);
	if (status != 0)
		return status;

	/* Succeeded: the parts make the whole. */
	return 0;
}

/* T(e): one scalar, converted as the language's conversion of a value does. */
static int
construct_scalar(
	struct wgsl_checker *checker,
	uint32_t node,
	const struct construct_arguments *arguments,
	uint32_t type)
{
	struct construct_shape shape;
	uint32_t from;
	int status;

	/* One argument, and it is a scalar. */
	if (arguments->count != 1U) {
		status = construct_refuse(checker, node, CONSTRUCT_ARGUMENTS);
		return status;
	}
	status = construct_argument_shape(checker, arguments->first, &shape, &from);
	if (status != 0)
		return status;
	if (shape.kind == 0U || shape.columns != 1U || shape.rows != 1U) {
		status = construct_refuse(checker, node, CONSTRUCT_ARGUMENTS);
		return status;
	}
	status = construct_cast(checker, node, arguments, type);
	if (status != 0)
		return status;

	/* Succeeded: the converted scalar. */
	return 0;
}

/*
 * vecN<T>(...): one scalar in every component, one vector of N converted, or
 * scalars and smaller vectors whose components number exactly N.
 */
static int
construct_vector(
	struct wgsl_checker *checker,
	uint32_t node,
	const struct construct_arguments *arguments,
	uint32_t type)
{
	struct construct_shape shape;
	const struct wgsl_type *found;
	uint32_t component;
	uint32_t size;
	uint32_t from;
	uint32_t total;
	int status;

	/* The component and the size, read before a new type moves the table. */
	found = wgsl_type_at(&checker->checked->types, type);
	component = found->element;
	size = found->count;

	/* One argument is a scalar that fills the vector, or a vector to convert. */
	if (arguments->count == 1U) {
		status = construct_argument_shape(checker, arguments->first, &shape, &from);
		if (status != 0)
			return status;
		if (shape.kind != 0U && shape.columns == 1U && shape.rows == 1U) {
			status = construct_components(checker, node, arguments, type, component, size);
			return status;
		}
		if (shape.kind != 0U && shape.columns == 1U && shape.rows == size) {
			status = construct_cast(checker, node, arguments, type);
			return status;
		}
		status = construct_refuse(checker, node, CONSTRUCT_ARGUMENTS);
		return status;
	}

	/* Several arguments fill exactly N components. */
	status = construct_total(checker, arguments, size, &total);
	if (status != 0)
		return status;
	if (total != size) {
		status = construct_refuse(checker, node, CONSTRUCT_ARGUMENTS);
		return status;
	}
	status = construct_components(checker, node, arguments, type, component, 1U);
	if (status != 0)
		return status;

	/* Succeeded: the vector. */
	return 0;
}

/*
 * matCxR<T>(...): one matrix of the same shape converted, C vectors of R, or
 * C times R scalars.
 */
static int
construct_matrix(
	struct wgsl_checker *checker,
	uint32_t node,
	const struct construct_arguments *arguments,
	uint32_t type)
{
	const struct wgsl_node *nodes;
	const struct wgsl_type *found;
	struct construct_shape shape;
	uint32_t component;
	uint32_t columns;
	uint32_t rows;
	uint32_t argument;
	uint32_t from;
	uint32_t wanted;
	int status;

	/* The component and the size, read before a new type moves the table. */
	found = wgsl_type_at(&checker->checked->types, type);
	component = found->element;
	columns = found->count;
	rows = found->detail;

	/* One matrix of the shape is converted. */
	if (arguments->count == 1U) {
		status = construct_argument_shape(checker, arguments->first, &shape, &from);
		if (status != 0)
			return status;
		if (shape.kind != 0U && shape.columns == columns && shape.rows == rows) {
			status = construct_cast(checker, node, arguments, type);
			return status;
		}
		status = construct_refuse(checker, node, CONSTRUCT_ARGUMENTS);
		return status;
	}

	/* Else C columns, or C times R scalars, all of one form. */
	wanted = 0;
	if (arguments->count == columns)
		wanted = rows;
	if (arguments->count == columns * rows)
		wanted = 1U;
	if (wanted == 0U) {
		status = construct_refuse(checker, node, CONSTRUCT_ARGUMENTS);
		return status;
	}
	nodes = checker->checked->module->nodes;
	for (argument = arguments->first; argument != 0U; argument = nodes[argument].next) {
		status = construct_argument_shape(checker, argument, &shape, &from);
		if (status != 0)
			return status;
		if (shape.kind == 0U || shape.columns != 1U || shape.rows != wanted) {
			status = construct_refuse(checker, node, CONSTRUCT_ARGUMENTS);
			return status;
		}
	}
	status = construct_components(checker, node, arguments, type, component, 1U);
	if (status != 0)
		return status;

	/* Succeeded: the matrix. */
	return 0;
}

/* array<T, N>(e...): one value of the element for each element. */
static int
construct_array(
	struct wgsl_checker *checker,
	uint32_t node,
	const struct construct_arguments *arguments,
	uint32_t type)
{
	const struct wgsl_node *nodes;
	const struct wgsl_type *found;
	uint32_t element;
	uint32_t count;
	uint32_t argument;
	int status;

	/* A longer list than the language takes is refused first. */
	if (arguments->count > CONSTRUCT_MOST_ELEMENTS) {
		status = construct_refuse(checker, node, CONSTRUCT_MOST);
		return status;
	}

	/* The count of the arguments is that of the elements. */
	found = wgsl_type_at(&checker->checked->types, type);
	element = found->element;
	count = found->count;
	if (arguments->count != count) {
		status = construct_refuse(checker, node, CONSTRUCT_ELEMENTS);
		return status;
	}

	/* Each is converted to the element's type, and refused where it cannot be. */
	nodes = checker->checked->module->nodes;
	for (argument = arguments->first; argument != 0U; argument = nodes[argument].next) {
		status = wgsl_expression_use(checker, argument, element);
		if (status != 0)
			return status;
	}
	status = construct_join(checker, node, arguments, type, 1U);
	if (status != 0)
		return status;

	/* Succeeded: the array. */
	return 0;
}

/* S(e...): one value for each member, in order. */
static int
construct_structure(
	struct wgsl_checker *checker,
	uint32_t node,
	const struct construct_arguments *arguments,
	uint32_t type)
{
	const struct wgsl_node *nodes;
	const struct wgsl_type *found;
	const struct wgsl_member *member;
	uint32_t member_type;
	uint32_t members;
	uint32_t argument;
	uint32_t index;
	int status;

	/* The count of the arguments is that of the members. */
	found = wgsl_type_at(&checker->checked->types, type);
	members = found->member_count;
	if (arguments->count != members) {
		status = construct_refuse(checker, node, CONSTRUCT_MEMBERS);
		return status;
	}

	/* Each is converted to the member's type; the member is found again, as a conversion may move the table. */
	nodes = checker->checked->module->nodes;
	index = 0;
	for (argument = arguments->first; argument != 0U; argument = nodes[argument].next) {
		member = wgsl_member_at(&checker->checked->types, type, index);
		member_type = member->type;
		status = wgsl_expression_use(checker, argument, member_type);
		if (status != 0)
			return status;
		index++;
	}
	status = construct_join(checker, node, arguments, type, 1U);
	if (status != 0)
		return status;

	/* Succeeded: the structure. */
	return 0;
}

/*
 * Adds up the components of scalars and of vectors smaller than size; *total
 * is past size when an argument is none of those or they are too many.
 */
static int
construct_total(
	struct wgsl_checker *checker,
	const struct construct_arguments *arguments,
	uint32_t size,
	uint32_t *total)
{
	const struct wgsl_node *nodes;
	struct construct_shape shape;
	uint32_t argument;
	uint32_t from;
	int status;

	/* The walk stops once the arguments cannot fit, so a long list costs little. */
	nodes = checker->checked->module->nodes;
	*total = 0;
	for (argument = arguments->first; argument != 0U && *total <= size; argument = nodes[argument].next) {
		status = construct_argument_shape(checker, argument, &shape, &from);
		if (status != 0)
			return status;
		if (shape.kind == 0U || shape.columns != 1U || shape.rows >= size) {
			*total = size + 1U;
			break;
		}
		*total += shape.rows;
	}

	/* Succeeded: the components are counted. */
	return 0;
}

/*
 * Chooses the one scalar kind the arguments convert to among those allowed, an
 * abstract one only when every argument is a constant; *kind is 0 when there is
 * none.
 */
static int
construct_kind(
	struct wgsl_checker *checker,
	const struct construct_arguments *arguments,
	uint32_t allowed,
	uint32_t *kind)
{
	const struct wgsl_node *nodes;
	struct construct_shape shape;
	struct wgsl_share share;
	uint32_t argument;
	uint32_t from;
	int constant;
	int status;

	/* Every argument adds its kind to the choice. */
	nodes = checker->checked->module->nodes;
	wgsl_share_begin(&share, allowed);
	for (argument = arguments->first; argument != 0U; argument = nodes[argument].next) {
		status = construct_argument_shape(checker, argument, &shape, &from);
		if (status != 0)
			return status;
		wgsl_share_add(&share, shape.kind);
	}
	constant = 0;
	if (arguments->stage == WGSL_STAGE_CONST)
		constant = 1;
	*kind = wgsl_share_choose(&share, constant);

	/* Succeeded: the kind, or none. */
	return 0;
}

/*
 * vecN(...): nothing gives abstract integer zeros; one vector of N is taken as
 * it is; else the arguments choose the component and fill the vector as vecN<T>
 * does.
 */
static int
construct_inferred_vector(
	struct wgsl_checker *checker,
	uint32_t node,
	const struct construct_arguments *arguments,
	uint32_t size)
{
	struct construct_shape shape;
	const char *why;
	uint32_t type;
	uint32_t from;
	uint32_t kind;
	uint32_t total;
	int status;

	/* No arguments make abstract integer zeros. */
	why = NULL;
	if (arguments->count == 0U) {
		status = wgsl_type_vector(&checker->checked->types, WGSL_TYPE_ABSTRACT_INT, size, &type, &why);
		if (status != 0)
			return wgsl_check_made(checker, node, status, why);
		status = construct_zero(checker, node, type);
		return status;
	}

	/* One argument is a vector of the size, taken as it is, or a scalar to fill it. */
	if (arguments->count == 1U) {
		status = construct_argument_shape(checker, arguments->first, &shape, &from);
		if (status != 0)
			return status;
		if (shape.kind != 0U && shape.columns == 1U && shape.rows == size) {
			type = from;
			if (arguments->stage != WGSL_STAGE_CONST) {
				status = wgsl_expression_concrete(checker, arguments->first, type, &type);
				if (status != 0)
					return status;
			}
			status = construct_cast(checker, node, arguments, type);
			return status;
		}
		if (shape.kind == 0U || shape.columns != 1U || shape.rows != 1U) {
			status = construct_refuse(checker, node, CONSTRUCT_ARGUMENTS);
			return status;
		}
	} else {
		status = construct_total(checker, arguments, size, &total);
		if (status != 0)
			return status;
		if (total != size) {
			status = construct_refuse(checker, node, CONSTRUCT_ARGUMENTS);
			return status;
		}
	}

	/* The kinds of the arguments choose the component. */
	status = construct_kind(checker, arguments, CONSTRUCT_SCALARS, &kind);
	if (status != 0)
		return status;
	if (kind == 0U) {
		status = construct_refuse(checker, node, CONSTRUCT_ARGUMENTS);
		return status;
	}
	status = wgsl_type_vector(&checker->checked->types, kind, size, &type, &why);
	if (status != 0)
		return wgsl_check_made(checker, node, status, why);
	status = construct_vector(checker, node, arguments, type);
	if (status != 0)
		return status;

	/* Succeeded: the vector. */
	return 0;
}

/*
 * matCxR(...): one matrix of the shape is taken as it is; else the arguments,
 * floating point ones, choose the component and fill the matrix as
 * matCxR<T> does.
 */
static int
construct_inferred_matrix(
	struct wgsl_checker *checker,
	uint32_t node,
	const struct construct_arguments *arguments,
	uint32_t columns,
	uint32_t rows)
{
	const struct wgsl_node *nodes;
	struct construct_shape shape;
	const char *why;
	uint32_t type;
	uint32_t from;
	uint32_t kind;
	uint32_t argument;
	uint32_t wanted;
	int status;

	/* One matrix of the shape is taken as it is. */
	if (arguments->count == 1U) {
		status = construct_argument_shape(checker, arguments->first, &shape, &from);
		if (status != 0)
			return status;
		if (shape.kind != 0U && shape.columns == columns && shape.rows == rows) {
			type = from;
			if (arguments->stage != WGSL_STAGE_CONST) {
				status = wgsl_expression_concrete(checker, arguments->first, type, &type);
				if (status != 0)
					return status;
			}
			status = construct_cast(checker, node, arguments, type);
			return status;
		}
		status = construct_refuse(checker, node, CONSTRUCT_ARGUMENTS);
		return status;
	}

	/* Else C columns, or C times R scalars, all of one form. */
	wanted = 0;
	if (arguments->count == columns)
		wanted = rows;
	if (arguments->count == columns * rows)
		wanted = 1U;
	if (wanted == 0U) {
		status = construct_refuse(checker, node, CONSTRUCT_ARGUMENTS);
		return status;
	}
	nodes = checker->checked->module->nodes;
	for (argument = arguments->first; argument != 0U; argument = nodes[argument].next) {
		status = construct_argument_shape(checker, argument, &shape, &from);
		if (status != 0)
			return status;
		if (shape.kind == 0U || shape.columns != 1U || shape.rows != wanted) {
			status = construct_refuse(checker, node, CONSTRUCT_ARGUMENTS);
			return status;
		}
	}

	/* The kinds of the arguments choose the floating point component. */
	status = construct_kind(checker, arguments, CONSTRUCT_FLOATS, &kind);
	if (status != 0)
		return status;
	if (kind == 0U) {
		status = construct_refuse(checker, node, CONSTRUCT_ARGUMENTS);
		return status;
	}
	why = NULL;
	status = wgsl_type_matrix(&checker->checked->types, kind, columns, rows, &type, &why);
	if (status != 0)
		return wgsl_check_made(checker, node, status, why);
	status = construct_matrix(checker, node, arguments, type);
	if (status != 0)
		return status;

	/* Succeeded: the matrix. */
	return 0;
}

/*
 * array(e...): the element is the one type every argument converts to, of one
 * shape and one scalar kind, and the count is that of the arguments.
 */
static int
construct_inferred_array(
	struct wgsl_checker *checker,
	uint32_t node,
	const struct construct_arguments *arguments)
{
	const struct wgsl_node *nodes;
	struct wgsl_share share;
	const char *why;
	uint32_t argument;
	uint32_t base;
	uint32_t type;
	uint32_t element;
	uint32_t leaf;
	uint32_t kind;
	uint32_t made;
	int same;
	int constant;
	int status;

	/* At least one value, and no more than the language takes. */
	if (arguments->count == 0U) {
		status = construct_refuse(checker, node, CONSTRUCT_ELEMENTS);
		return status;
	}
	if (arguments->count > CONSTRUCT_MOST_ELEMENTS) {
		status = construct_refuse(checker, node, CONSTRUCT_MOST);
		return status;
	}

	/* The first argument gives the shape; every argument has it and adds its scalar kind. */
	status = construct_element_type(checker, arguments->first, &base);
	if (status != 0)
		return status;
	wgsl_share_begin(&share, CONSTRUCT_SCALARS);
	nodes = checker->checked->module->nodes;
	for (argument = arguments->first; argument != 0U; argument = nodes[argument].next) {
		status = construct_element_type(checker, argument, &type);
		if (status != 0)
			return status;
		same = construct_same_shape(checker, base, type);
		if (same == 0) {
			status = construct_refuse(checker, node, CONSTRUCT_ONE_TYPE);
			return status;
		}
		leaf = construct_leaf(checker, type);
		if (leaf >= WGSL_TYPE_BOOL && leaf <= WGSL_TYPE_ABSTRACT_FLOAT)
			wgsl_share_add(&share, leaf);
	}

	/* The element is the shape with the chosen kind; a structure is its own type. */
	element = base;
	leaf = construct_leaf(checker, base);
	if (leaf >= WGSL_TYPE_BOOL && leaf <= WGSL_TYPE_ABSTRACT_FLOAT) {
		constant = 0;
		if (arguments->stage == WGSL_STAGE_CONST)
			constant = 1;
		kind = wgsl_share_choose(&share, constant);
		if (kind == 0U) {
			status = construct_refuse(checker, node, CONSTRUCT_ONE_TYPE);
			return status;
		}
		status = construct_retype(checker, node, base, kind, &element);
		if (status != 0)
			return status;
	}

	/* The table refuses an element an array cannot hold, and too deep a type. */
	why = NULL;
	status = wgsl_type_array(&checker->checked->types, element, WGSL_COUNT_FIXED, arguments->count, &made, &why);
	if (status != 0)
		return wgsl_check_made(checker, node, status, why);
	status = construct_array(checker, node, arguments, made);
	if (status != 0)
		return status;

	/* Succeeded: the array. */
	return 0;
}

/*
 * Gives the type of an argument as an element of an array takes it: an abstract
 * structure that a built-in function gives is that of f32 and i32.
 */
static int
construct_element_type(
	struct wgsl_checker *checker,
	uint32_t argument,
	uint32_t *type)
{
	const struct wgsl_type *found;
	int status;

	/* The argument is loaded. */
	status = wgsl_expression_value(checker, argument, type);
	if (status != 0)
		return status;

	/* Only a structure that a function gives is changed. */
	found = wgsl_type_at(&checker->checked->types, *type);
	if (found->kind != WGSL_TYPE_STRUCT || found->count < WGSL_BUILTIN_RESULT_NAME)
		return 0;
	status = wgsl_expression_concrete(checker, argument, *type, type);
	if (status != 0)
		return status;

	/* Succeeded: the concrete structure. */
	return 0;
}

/* Gives what is at the bottom of the arrays of a type: the component of a vector or matrix, else the type. */
static uint32_t
construct_leaf(
	const struct wgsl_checker *checker,
	uint32_t type)
{
	const struct wgsl_type *found;
	uint32_t depth;

	/* The arrays are walked down, as many as types may nest. */
	found = wgsl_type_at(&checker->checked->types, type);
	for (depth = 0; depth < CONSTRUCT_DEPTH && found->kind == WGSL_TYPE_ARRAY; depth++) {
		type = found->element;
		found = wgsl_type_at(&checker->checked->types, type);
	}
	if (found->kind == WGSL_TYPE_VECTOR || found->kind == WGSL_TYPE_MATRIX)
		return found->element;

	/* Succeeded: a scalar's number is its kind. */
	return type;
}

/* Whether two types differ in nothing but the scalar kind at their bottom. */
static int
construct_same_shape(
	const struct wgsl_checker *checker,
	uint32_t first,
	uint32_t second)
{
	const struct wgsl_type *left;
	const struct wgsl_type *right;
	uint32_t depth;
	int left_scalar;
	int right_scalar;

	/* The arrays are walked down together, as many as types may nest. */
	for (depth = 0; depth < CONSTRUCT_DEPTH; depth++) {
		if (first == second)
			return 1;
		left = wgsl_type_at(&checker->checked->types, first);
		right = wgsl_type_at(&checker->checked->types, second);
		if (left->kind != WGSL_TYPE_ARRAY)
			break;
		if (right->kind != WGSL_TYPE_ARRAY || left->detail != WGSL_COUNT_FIXED || right->detail != WGSL_COUNT_FIXED)
			return 0;
		if (left->count != right->count)
			return 0;
		first = left->element;
		second = right->element;
	}

	/* A vector with a vector of its size, a matrix with a matrix of its shape, a scalar with a scalar. */
	left = wgsl_type_at(&checker->checked->types, first);
	right = wgsl_type_at(&checker->checked->types, second);
	if (left->kind == WGSL_TYPE_VECTOR)
		return right->kind == WGSL_TYPE_VECTOR && right->count == left->count;
	if (left->kind == WGSL_TYPE_MATRIX)
		return right->kind == WGSL_TYPE_MATRIX && right->count == left->count && right->detail == left->detail;
	left_scalar = 0;
	if (left->kind >= WGSL_TYPE_BOOL && left->kind <= WGSL_TYPE_ABSTRACT_FLOAT)
		left_scalar = 1;
	right_scalar = 0;
	if (right->kind >= WGSL_TYPE_BOOL && right->kind <= WGSL_TYPE_ABSTRACT_FLOAT)
		right_scalar = 1;

	/* Succeeded: whether both are scalars. */
	return left_scalar != 0 && right_scalar != 0;
}

/* Gives a type with the scalar kind at its bottom replaced by another. */
static int
construct_retype(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t type,
	uint32_t kind,
	uint32_t *made)
{
	const struct wgsl_type *found;
	const char *why;
	uint32_t counts[CONSTRUCT_DEPTH];
	uint32_t depth;
	uint32_t columns;
	uint32_t rows;
	uint32_t shape;
	int status;

	/* The arrays around the leaf are counted on the way down to it. */
	found = wgsl_type_at(&checker->checked->types, type);
	depth = 0;
	while (found->kind == WGSL_TYPE_ARRAY && depth < CONSTRUCT_DEPTH) {
		counts[depth] = found->count;
		depth++;
		type = found->element;
		found = wgsl_type_at(&checker->checked->types, type);
	}

	/* The shape is read before a new type moves the table. */
	shape = found->kind;
	columns = found->count;
	rows = found->detail;
	*made = kind;
	why = NULL;
	status = 0;
	if (shape == WGSL_TYPE_VECTOR)
		status = wgsl_type_vector(&checker->checked->types, kind, columns, made, &why);
	else if (shape == WGSL_TYPE_MATRIX)
		status = wgsl_type_matrix(&checker->checked->types, kind, columns, rows, made, &why);
	if (status != 0)
		return wgsl_check_made(checker, node, status, why);

	/* And the arrays of it again, from the innermost. */
	while (depth > 0U) {
		depth--;
		status = wgsl_type_array(&checker->checked->types, *made, WGSL_COUNT_FIXED, counts[depth], made, &why);
		if (status != 0)
			return wgsl_check_made(checker, node, status, why);
	}

	/* Succeeded: the type of the new kind. */
	return 0;
}
