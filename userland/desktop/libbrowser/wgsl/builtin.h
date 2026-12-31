/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The calls of the built-in functions of WGSL: what each takes and gives, and
 * the structures that frexp, modf and atomicCompareExchangeWeak give.
 *
 * The functions of numbers, truth values, packed words and memory are in
 * builtin.c, one row for each; the texture functions have a table of their own
 * in builtin-texture.c.
 */

#ifndef KEILAND_BROWSER_WGSL_BUILTIN_H
#define KEILAND_BROWSER_WGSL_BUILTIN_H

#include <stddef.h>
#include <stdint.h>

#include "wgsl/check-internal.h"

/* How the arguments of a function and its result are shaped; T is a scalar or a vector, V a vector, S a scalar. */
enum wgsl_builtin_form {
	WGSL_BUILTIN_SAME,		/* (T, ...) gives T */
	WGSL_BUILTIN_MEASURE,		/* (T, ...) gives the S of T: length, distance */
	WGSL_BUILTIN_DOT,		/* (V, V) gives S */
	WGSL_BUILTIN_VECTOR,		/* (V, ...) gives V */
	WGSL_BUILTIN_CROSS,		/* two vec3 give a vec3 */
	WGSL_BUILTIN_SELECT,		/* (T, T, bool) or (V, V, vecN<bool>) gives T */
	WGSL_BUILTIN_MIX,		/* (T, T, T) or (V, V, S) gives T */
	WGSL_BUILTIN_REFRACT,		/* (V, V, S) gives V */
	WGSL_BUILTIN_LDEXP,		/* (T, an integer of the shape of T) gives T */
	WGSL_BUILTIN_EXTRACT,		/* (T, u32, u32) gives T */
	WGSL_BUILTIN_INSERT,		/* (T, T, u32, u32) gives T */
	WGSL_BUILTIN_SPLIT,		/* (T) gives the structure of frexp or modf */
	WGSL_BUILTIN_TRUTH,		/* (bool or vecN<bool>) gives bool */
	WGSL_BUILTIN_DETERMINANT,	/* (matCxC) gives S */
	WGSL_BUILTIN_TRANSPOSE,		/* (matCxR) gives matRxC */
	WGSL_BUILTIN_FIXED,		/* given types give a given type: the packing functions */
	WGSL_BUILTIN_ARRAY_LENGTH,
	WGSL_BUILTIN_ATOMIC_LOAD,
	WGSL_BUILTIN_ATOMIC_STORE,
	WGSL_BUILTIN_ATOMIC_UPDATE,	/* a read-modify-write of one value */
	WGSL_BUILTIN_ATOMIC_EXCHANGE,	/* atomicCompareExchangeWeak */
	WGSL_BUILTIN_BARRIER,
	WGSL_BUILTIN_UNIFORM_LOAD
};

/* The flags of a row. */
#define WGSL_BUILTIN_CONST		0x01U	/* it may be called in a constant expression */
#define WGSL_BUILTIN_MUST_USE		0x02U	/* its value may not be thrown away */

/* What a built-in function takes and gives.  One row for each function; the texture functions have their own table. */
struct wgsl_builtin {
	uint16_t name;		/* enum wgsl_predeclared */
	uint8_t form;		/* enum wgsl_builtin_form: how the arguments and the result are shaped */
	uint8_t count;		/* how many arguments */
	uint8_t kinds;		/* the scalar kinds T may be, a bit each */
	uint8_t flags;		/* WGSL_BUILTIN_CONST, WGSL_BUILTIN_MUST_USE */
};

/* The most arguments any built-in function takes. */
#define WGSL_BUILTIN_MOST		7U

/* A structure the language makes is named by a number that no declaration's node has. */
#define WGSL_BUILTIN_RESULT_NAME	0x80000000U

/* The texts of the refusals the built-in functions share. */
#define WGSL_BUILTIN_WRONG_COUNT	"the wrong number of arguments"
#define WGSL_BUILTIN_NOT_FIT		"these arguments do not fit the function"
#define WGSL_BUILTIN_NOT_CONSTANT	"this must be a constant expression"
#define WGSL_BUILTIN_NOT_VALUE		"this is not a value"

/* The row of a function, or NULL: a texture function and bitcast have none (builtin.c). */
const struct wgsl_builtin *wgsl_builtin_find(uint32_t name);

/* Whether a statement may not throw the value of a built-in function away (builtin.c). */
int wgsl_builtin_must_use(uint32_t name);

/* A call of a built-in function (builtin.c) and of a texture function (builtin-texture.c). */
int wgsl_builtin_call(struct wgsl_checker *checker, uint32_t node, uint32_t name);
int wgsl_builtin_texture(struct wgsl_checker *checker, uint32_t node, uint32_t name);

/* What the calls share (builtin.c): the argument nodes of a call, and taking one as a type. */
uint32_t wgsl_builtin_arguments(const struct wgsl_checker *checker, uint32_t node, uint32_t *arguments);
int wgsl_builtin_take(struct wgsl_checker *checker, uint32_t node, uint32_t argument, uint32_t type);

/*
 * The structures that frexp, modf and atomicCompareExchangeWeak give
 * (builtin.c): which of its members a name is, and the structure of f32 and
 * i32 that an abstract one becomes.
 */
int wgsl_builtin_member(uint32_t type_name, const char *text, size_t length, uint32_t *index);
int wgsl_builtin_concrete(struct wgsl_checker *checker, uint32_t node, uint32_t type, uint32_t *concrete);

#endif
