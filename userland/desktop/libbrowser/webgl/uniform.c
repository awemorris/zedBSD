/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The uniforms of the programs, and the names of attributes and uniforms: the
 * places a page asks for, the values it sets and reads, and which names it may
 * give.  Every check is made against the table the last link left, so that
 * nothing the page gives reaches OpenGL ES unchecked: a place belongs to one
 * link of one program, and an array ends where the table says it does.
 */

#include "webgl/internal.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The most characters of a name WebGL takes. */
#define UNIFORM_NAME_CHARACTERS		256U

/* The largest element number a name may carry. */
#define UNIFORM_ELEMENT_MAX		0x7fffffffU

/*
 * Where a uniform is.  program holds it; serial is the link the place is of;
 * entry is the uniform's index in that link's table and element the one of an
 * array.
 */
struct webgl_uniform_location {
	struct webgl_object *program;
	uint64_t serial;
	unsigned entry;
	GLint element;
};

/* What numbers a uniform takes. */
enum uniform_base {
	UNIFORM_FLOAT,
	UNIFORM_INT,
	UNIFORM_BOOL,
	UNIFORM_SAMPLER
};

/* What one GL type of a uniform is: the components of a column, the columns and the numbers it takes. */
struct uniform_type {
	GLenum type;
	unsigned components;
	unsigned columns;
	enum uniform_base base;
};

/* The types of WebGL 1's uniforms. */
static const struct uniform_type uniform_types[] = {
	{ GL_FLOAT, 1U, 1U, UNIFORM_FLOAT },
	{ GL_FLOAT_VEC2, 2U, 1U, UNIFORM_FLOAT },
	{ GL_FLOAT_VEC3, 3U, 1U, UNIFORM_FLOAT },
	{ GL_FLOAT_VEC4, 4U, 1U, UNIFORM_FLOAT },
	{ GL_INT, 1U, 1U, UNIFORM_INT },
	{ GL_INT_VEC2, 2U, 1U, UNIFORM_INT },
	{ GL_INT_VEC3, 3U, 1U, UNIFORM_INT },
	{ GL_INT_VEC4, 4U, 1U, UNIFORM_INT },
	{ GL_BOOL, 1U, 1U, UNIFORM_BOOL },
	{ GL_BOOL_VEC2, 2U, 1U, UNIFORM_BOOL },
	{ GL_BOOL_VEC3, 3U, 1U, UNIFORM_BOOL },
	{ GL_BOOL_VEC4, 4U, 1U, UNIFORM_BOOL },
	{ GL_FLOAT_MAT2, 2U, 2U, UNIFORM_FLOAT },
	{ GL_FLOAT_MAT3, 3U, 3U, UNIFORM_FLOAT },
	{ GL_FLOAT_MAT4, 4U, 4U, UNIFORM_FLOAT },
	{ GL_SAMPLER_2D, 1U, 1U, UNIFORM_SAMPLER },
	{ GL_SAMPLER_CUBE, 1U, 1U, UNIFORM_SAMPLER }
};

/* The count of the types. */
#define UNIFORM_TYPES		(sizeof(uniform_types) / sizeof(uniform_types[0]))

static const struct webgl_uniform *uniform_target(struct webgl_context *context, const char *function, const struct webgl_uniform_location *location);
static int uniform_count_check(struct webgl_context *context, const char *function, unsigned per, int one, size_t count);
static GLsizei uniform_elements(struct webgl_context *context, const char *function, const struct webgl_uniform *uniform, const struct webgl_uniform_location *location, size_t elements);
static GLint *uniform_units_copy(struct webgl_context *context, const char *function, const GLint *values, size_t count, GLsizei elements);
static const struct uniform_type *uniform_type_find(GLenum type);
static int uniform_name_split(const char *name, size_t *length, GLint *element, int *indexed);
static void uniform_answer(struct webgl_value *value, const struct uniform_type *type, const GLint *integers, const GLfloat *floats);
static int uniform_name_character(unsigned char character);

/*
 * Lets a location go, and its hold of the program.
 */
void
webgl_uniform_location_free(
	struct webgl_uniform_location *location)
{
	/* No location. */
	if (location == NULL)
		return;

	webgl_object_drop(location->program);
	free(location);
}

/*
 * Makes the location of a uniform of a linked program, also of one element
 * named "name[n]".
 */
struct webgl_uniform_location *
webgl_get_uniform_location(
	struct webgl_context *context,
	struct webgl_object *object,
	const char *name)
{
	struct webgl_uniform_location *location;
	const struct webgl_uniform *uniform;
	struct webgl_link *link;
	size_t length;
	size_t known;
	unsigned index;
	GLint element;
	int indexed;
	int split;
	int allowed;
	int reserved;
	int differs;

	/* A program that is there, and a name a page may give. */
	link = webgl_program_link(context, object, "getUniformLocation");
	if (link == NULL)
		return NULL;
	allowed = webgl_name_check(context, name, "getUniformLocation");
	if (!allowed)
		return NULL;

	/* Of a linked program. */
	if (!link->linked) {
		webgl_error(context, "getUniformLocation", GL_INVALID_OPERATION, "the program is not linked");
		return NULL;
	}

	/* A reserved name, or one whose element is not a number, has none. */
	reserved = webgl_name_reserved(name);
	split = uniform_name_split(name, &length, &element, &indexed);
	if (reserved || !split)
		return NULL;

	/* The uniform of the name, if it has that element; a built-in one has no place. */
	for (index = 0U; index < link->uniform_count; index++) {
		uniform = &link->uniforms[index];
		known = strlen(uniform->name);
		if (known != length || uniform->location < 0)
			continue;
		differs = memcmp(uniform->name, name, length);
		if (differs == 0)
			break;
	}
	if (index == link->uniform_count)
		return NULL;
	if (indexed && !uniform->array)
		return NULL;
	if (element >= uniform->size)
		return NULL;

	/* The place, which holds the program. */
	location = malloc(sizeof(*location));
	if (location == NULL) {
		webgl_error(context, "getUniformLocation", GL_OUT_OF_MEMORY, "no memory");
		return NULL;
	}
	webgl_object_retain(object);
	location->program = object;
	location->serial = link->serial;
	location->entry = index;
	location->element = element;

	/* Succeeded: the place. */
	return location;
}

/*
 * Reads a uniform's value, as its type has it.
 */
void
webgl_get_uniform(
	struct webgl_context *context,
	struct webgl_object *object,
	const struct webgl_uniform_location *location,
	struct webgl_value *value)
{
	const struct webgl_uniform *uniform;
	const struct uniform_type *type;
	struct webgl_link *link;
	GLint integers[16];
	GLfloat floats[16];
	GLint place;

	memset(value, 0, sizeof(*value));

	/* A program that is there. */
	link = webgl_program_link(context, object, "getUniform");
	if (link == NULL)
		return;

	/* A place of this link of this program. */
	if (location == NULL || location->program != object || location->serial != link->serial) {
		webgl_error(context, "getUniform", GL_INVALID_OPERATION, "the location is not of this program's link");
		return;
	}
	uniform = &link->uniforms[location->entry];
	type = uniform_type_find(uniform->type);
	if (type == NULL) {
		webgl_error(context, "getUniform", GL_INVALID_OPERATION, "a uniform of this type cannot be read");
		return;
	}

	/* The numbers of the element, floats or the others. */
	memset(integers, 0, sizeof(integers));
	memset(floats, 0, sizeof(floats));
	place = uniform->location + location->element;
	if (type->base == UNIFORM_FLOAT)
		glGetUniformfv(object->name, place, floats);
	else
		glGetUniformiv(object->name, place, integers);
	uniform_answer(value, type, integers, floats);
}

/*
 * Sets the floats of a uniform of the program in use: a float, vec or bool one.
 */
void
webgl_uniform_floats(
	struct webgl_context *context,
	const char *function,
	const struct webgl_uniform_location *location,
	unsigned components,
	int one,
	const GLfloat *values,
	size_t count)
{
	const struct webgl_uniform *uniform;
	const struct uniform_type *type;
	GLsizei elements;
	GLint place;
	int counted;
	int begun;

	/* The place of the program in use, and whole elements. */
	uniform = uniform_target(context, function, location);
	if (uniform == NULL)
		return;
	counted = uniform_count_check(context, function, components, one, count);
	if (!counted)
		return;

	/* A float or a bool of as many components. */
	type = uniform_type_find(uniform->type);
	if (type == NULL ||
	    type->columns != 1U ||
	    type->components != components ||
	    (type->base != UNIFORM_FLOAT && type->base != UNIFORM_BOOL)) {
		webgl_error(context, function, GL_INVALID_OPERATION, "the call does not fit the uniform's type");
		return;
	}

	/* The elements the array has. */
	elements = uniform_elements(context, function, uniform, location, count / components);
	if (elements == 0)
		return;
	begun = webgl_context_begin(context);
	if (begun != 0)
		return;

	/* The call of the size. */
	place = uniform->location + location->element;
	switch (components) {
	case 1U:
		glUniform1fv(place, elements, values);
		break;
	case 2U:
		glUniform2fv(place, elements, values);
		break;
	case 3U:
		glUniform3fv(place, elements, values);
		break;
	default:
		glUniform4fv(place, elements, values);
		break;
	}
}

/*
 * Sets the integers of a uniform of the program in use: an int, ivec, bool or
 * sampler one.
 */
void
webgl_uniform_integers(
	struct webgl_context *context,
	const char *function,
	const struct webgl_uniform_location *location,
	unsigned components,
	int one,
	const GLint *values,
	size_t count)
{
	const struct webgl_uniform *uniform;
	const struct uniform_type *type;
	const GLint *given;
	GLint *units;
	GLsizei elements;
	GLint place;
	int counted;
	int begun;

	/* The place of the program in use, and whole elements. */
	uniform = uniform_target(context, function, location);
	if (uniform == NULL)
		return;
	counted = uniform_count_check(context, function, components, one, count);
	if (!counted)
		return;

	/* An int, a bool or a sampler of as many components. */
	type = uniform_type_find(uniform->type);
	if (type == NULL ||
	    type->columns != 1U ||
	    type->components != components ||
	    type->base == UNIFORM_FLOAT) {
		webgl_error(context, function, GL_INVALID_OPERATION, "the call does not fit the uniform's type");
		return;
	}

	/* The elements the array has. */
	elements = uniform_elements(context, function, uniform, location, count / components);
	if (elements == 0)
		return;

	/* A sampler's units must be units; none is written when one is not, and the copy checked is what is written. */
	units = NULL;
	given = values;
	if (type->base == UNIFORM_SAMPLER) {
		units = uniform_units_copy(context, function, values, count, elements);
		if (units == NULL)
			return;
		given = units;
	}
	begun = webgl_context_begin(context);
	if (begun != 0) {
		free(units);
		return;
	}

	/* The call of the size. */
	place = uniform->location + location->element;
	switch (components) {
	case 1U:
		glUniform1iv(place, elements, given);
		break;
	case 2U:
		glUniform2iv(place, elements, given);
		break;
	case 3U:
		glUniform3iv(place, elements, given);
		break;
	default:
		glUniform4iv(place, elements, given);
		break;
	}

	/* A sampler's units are kept for the checks of the draws. */
	if (uniform->units != NULL)
		memcpy(uniform->units + location->element, given, (size_t)elements * sizeof(*given));
	free(units);
}

/*
 * Sets the square matrices of a uniform of the program in use.  WebGL 1 does
 * not transpose.
 */
void
webgl_uniform_matrix(
	struct webgl_context *context,
	const char *function,
	const struct webgl_uniform_location *location,
	unsigned columns,
	int transpose,
	const GLfloat *values,
	size_t count)
{
	const struct webgl_uniform *uniform;
	const struct uniform_type *type;
	GLboolean turned;
	GLsizei elements;
	GLint place;
	int counted;
	int begun;

	/* The place of the program in use. */
	uniform = uniform_target(context, function, location);
	if (uniform == NULL)
		return;

	/* Turned matrices are WebGL 2's. */
	turned = GL_FALSE;
	if (transpose)
		turned = GL_TRUE;
	if (transpose && context->version == 1U) {
		webgl_error(context, function, GL_INVALID_VALUE, "transpose must be false");
		return;
	}

	/* Whole matrices, into a matrix of that size. */
	counted = uniform_count_check(context, function, columns * columns, 0, count);
	if (!counted)
		return;
	type = uniform_type_find(uniform->type);
	if (type == NULL ||
	    type->columns != columns ||
	    type->components != columns ||
	    columns == 1U ||
	    type->base != UNIFORM_FLOAT) {
		webgl_error(context, function, GL_INVALID_OPERATION, "the call does not fit the uniform's type");
		return;
	}

	/* The elements the array has. */
	elements = uniform_elements(context, function, uniform, location, count / ((size_t)columns * columns));
	if (elements == 0)
		return;
	begun = webgl_context_begin(context);
	if (begun != 0)
		return;

	/* The call of the size. */
	place = uniform->location + location->element;
	switch (columns) {
	case 2U:
		glUniformMatrix2fv(place, elements, turned, values);
		break;
	case 3U:
		glUniformMatrix3fv(place, elements, turned, values);
		break;
	default:
		glUniformMatrix4fv(place, elements, turned, values);
		break;
	}
}

/*
 * Tells whether a name may be given to a call: no longer than WebGL takes, and
 * only of the characters GLSL has.  Else records INVALID_VALUE.
 */
int
webgl_name_check(
	struct webgl_context *context,
	const char *name,
	const char *function)
{
	size_t length;
	size_t index;
	int allowed;

	/* Held to the length. */
	length = strlen(name);
	if (length > UNIFORM_NAME_CHARACTERS) {
		webgl_error(context, function, GL_INVALID_VALUE, "the name is longer than 256 characters");
		return 0;
	}

	/* Each character must be one of GLSL's. */
	for (index = 0U; index < length; index++) {
		allowed = uniform_name_character((unsigned char)name[index]);
		if (!allowed) {
			webgl_error(context, function, GL_INVALID_VALUE, "the name has a character GLSL has not");
			return 0;
		}
	}

	/* Succeeded: the name may be given. */
	return 1;
}

/*
 * Tells whether a name starts with one of the prefixes kept from pages.
 */
int
webgl_name_reserved(
	const char *name)
{
	int differs;

	/* OpenGL ES's. */
	differs = strncmp(name, "gl_", 3U);
	if (differs == 0)
		return 1;

	/* WebGL's two. */
	differs = strncmp(name, "webgl_", 6U);
	if (differs == 0)
		return 1;
	differs = strncmp(name, "_webgl_", 7U);
	if (differs == 0)
		return 1;

	/* Not reserved. */
	return 0;
}

/*
 * The uniform a set call writes: of the program in use, at this link.  NULL
 * when there is nothing to do, the error recorded when the call is refused.
 */
static const struct webgl_uniform *
uniform_target(
	struct webgl_context *context,
	const char *function,
	const struct webgl_uniform_location *location)
{
	struct webgl_link *link;
	int lost;

	/* A lost context, or no location, does nothing. */
	lost = webgl_context_lost(context);
	if (lost || location == NULL)
		return NULL;

	/* A place of the program in use, at its last link. */
	link = webgl_program_current_link(context);
	if (link == NULL ||
	    location->program != context->bindings.program ||
	    location->serial != link->serial) {
		webgl_error(context, function, GL_INVALID_OPERATION, "the location is not of the program in use");
		return NULL;
	}

	/* Succeeded: the uniform. */
	return &link->uniforms[location->entry];
}

/* Whether the numbers given make whole elements of per numbers each, at least one; else records INVALID_VALUE. */
static int
uniform_count_check(
	struct webgl_context *context,
	const char *function,
	unsigned per,
	int one,
	size_t count)
{
	/* Calls that take their numbers one by one give one element. */
	if (count == 0U ||
	    count % per != 0U ||
	    (one && count != per)) {
		webgl_error(context, function, GL_INVALID_VALUE, "the count of numbers is not a whole number of elements");
		return 0;
	}

	/* Succeeded: whole elements. */
	return 1;
}

/*
 * How many elements to write: at most those left in the array from the place
 * on.  0 with INVALID_OPERATION when the uniform is no array and more than one
 * is given.
 */
static GLsizei
uniform_elements(
	struct webgl_context *context,
	const char *function,
	const struct webgl_uniform *uniform,
	const struct webgl_uniform_location *location,
	size_t elements)
{
	size_t left;

	/* One value for one that is no array. */
	if (!uniform->array && elements > 1U) {
		webgl_error(context, function, GL_INVALID_OPERATION, "the uniform is not an array");
		return 0;
	}

	/* The rest of an array is dropped. */
	left = (size_t)(uniform->size - location->element);
	if (elements > left)
		elements = left;

	/* Succeeded: what to write. */
	return (GLsizei)elements;
}

/*
 * A copy of the units a sampler's call gives: every one of the count given must
 * be a unit, and the first elements of them, which are those of the uniform's
 * array, are copied first and checked in the copy, so that the units checked
 * are the units written.  NULL with INVALID_VALUE when one is no unit, or with
 * OUT_OF_MEMORY.
 */
static GLint *
uniform_units_copy(
	struct webgl_context *context,
	const char *function,
	const GLint *values,
	size_t count,
	GLsizei elements)
{
	GLint *units;
	GLint unit;
	size_t index;

	/* A place for each element that is written. */
	units = malloc((size_t)elements * sizeof(*units));
	if (units == NULL) {
		webgl_error(context, function, GL_OUT_OF_MEMORY, "no memory for the texture units");
		return NULL;
	}

	/* The elements that are written, taken from the caller's memory in one copy. */
	memcpy(units, values, (size_t)elements * sizeof(*units));

	/* Each one, those past the array's end too, which are not written. */
	for (index = 0U; index < count; index++) {
		if (index < (size_t)elements) {
			unit = units[index];
		} else {
			unit = values[index];
		}
		if (unit < 0 || unit >= context->limits.combined_units) {
			free(units);
			webgl_error(context, function, GL_INVALID_VALUE, "no such texture unit");
			return NULL;
		}
	}

	/* Succeeded: the units. */
	return units;
}

/* What a GL type is, or NULL for a type WebGL 1 has not. */
static const struct uniform_type *
uniform_type_find(
	GLenum type)
{
	size_t index;

	/* Each type of the table. */
	for (index = 0U; index < UNIFORM_TYPES; index++) {
		if (uniform_types[index].type == type)
			return &uniform_types[index];
	}

	/* Not one. */
	return NULL;
}

/*
 * Splits "name[n]" into the name and n.  indexed is 0 and the whole name is
 * taken when it does not end with ']'.  0 when what is in the brackets is not
 * a number below 2^31 made of digits alone.
 */
static int
uniform_name_split(
	const char *name,
	size_t *length,
	GLint *element,
	int *indexed)
{
	size_t total;
	size_t start;
	size_t index;
	uint64_t number;

	/* Without brackets at the end, the whole name. */
	total = strlen(name);
	*length = total;
	*element = 0;
	*indexed = 0;
	if (total == 0U || name[total - 1U] != ']')
		return 1;

	/* The digits before the ']', with a '[' before them. */
	start = total - 1U;
	while (start > 0U && name[start - 1U] >= '0' && name[start - 1U] <= '9')
		start--;
	if (start == total - 1U || start == 0U || name[start - 1U] != '[')
		return 0;

	/* The number, which must fit. */
	number = 0U;
	for (index = start; index < total - 1U; index++) {
		number = number * 10U + (uint64_t)(name[index] - '0');
		if (number > UNIFORM_ELEMENT_MAX)
			return 0;
	}
	*length = start - 1U;
	*element = (GLint)number;
	*indexed = 1;

	/* Succeeded: split. */
	return 1;
}

/* The answer of getUniform: a number, or an array of them, of the uniform's kind. */
static void
uniform_answer(
	struct webgl_value *value,
	const struct uniform_type *type,
	const GLint *integers,
	const GLfloat *floats)
{
	unsigned count;
	unsigned index;

	/* The numbers of one element. */
	count = type->components * type->columns;
	value->count = count;

	/* Floats. */
	if (type->base == UNIFORM_FLOAT) {
		value->kind = WEBGL_VALUE_FLOATS;
		if (count == 1U)
			value->kind = WEBGL_VALUE_FLOAT;
		for (index = 0U; index < count; index++)
			value->as.floats[index] = floats[index];
		return;
	}

	/* Truth values, kept as 0 or 1. */
	if (type->base == UNIFORM_BOOL) {
		value->kind = WEBGL_VALUE_BOOLS;
		if (count == 1U)
			value->kind = WEBGL_VALUE_BOOL;
		for (index = 0U; index < count; index++) {
			value->as.integers[index] = 0;
			if (integers[index] != 0)
				value->as.integers[index] = 1;
		}
		return;
	}

	/* Integers, a sampler's unit among them. */
	value->kind = WEBGL_VALUE_INTS;
	if (count == 1U)
		value->kind = WEBGL_VALUE_INT;
	for (index = 0U; index < count; index++)
		value->as.integers[index] = integers[index];
}

/* Whether a byte is of GLSL's character set: printable ASCII but six marks, or a white space. */
static int
uniform_name_character(
	unsigned char character)
{
	/* Tab, the line ends, vertical tab and form feed. */
	if (character >= 9U && character <= 13U)
		return 1;

	/* Other control characters and everything past ASCII. */
	if (character < 32U || character > 126U)
		return 0;

	/* The marks GLSL has no use for. */
	if (character == '"' ||
	    character == '$' ||
	    character == '`' ||
	    character == '@' ||
	    character == '\\' ||
	    character == '\'')
		return 0;

	/* Succeeded: one of GLSL's. */
	return 1;
}
