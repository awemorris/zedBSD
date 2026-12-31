/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reads the words of a module and checks that every index of an access chain
 * is a constant or held below a bound: the smaller, as unsigned integers, of
 * the index and either a constant or a run-time array's length made at least 1,
 * less 1.
 */

#include "browser-wgsl-emit-chain.h"

#include <stdlib.h>

/* The words of the header of a module, and where its bound of ids is. */
#define CHAIN_HEADER		5U
#define CHAIN_BOUND		3U

/* The instructions looked at. */
#define CHAIN_EXT_IMPORT	11U
#define CHAIN_EXT_INST		12U
#define CHAIN_CONSTANT		43U
#define CHAIN_ACCESS_CHAIN	65U
#define CHAIN_VECTOR_EXTRACT	77U
#define CHAIN_VECTOR_INSERT	78U
#define CHAIN_I_SUB		130U

/* GLSL.std.450's smaller and larger unsigned integer. */
#define CHAIN_UMIN		38U
#define CHAIN_UMAX		41U

/* What an id is made by; 0 for anything else. */
enum chain_kind {
	CHAIN_OTHER,
	CHAIN_IS_CONSTANT,
	CHAIN_IS_UMIN,
	CHAIN_IS_UMAX,
	CHAIN_IS_SUB
};

static const char *chain_walk(const uint32_t *words, size_t count, uint8_t *kinds, size_t *made, uint32_t bound);
static int chain_bound_index(const uint32_t *words, const uint8_t *kinds, const size_t *made, uint32_t bound, uint32_t id);

/*
 * Checks every access chain of a module.
 */
const char *
emit_chain_check(
	const uint32_t *words,
	size_t count)
{
	uint8_t *kinds;
	size_t *made;
	uint32_t bound;
	const char *why;

	/* What each id is, and where it was made. */
	if (count < CHAIN_HEADER)
		return "no header";
	bound = words[CHAIN_BOUND];
	kinds = calloc(bound, sizeof(*kinds));
	made = calloc(bound, sizeof(*made));
	why = "out of memory";
	if (kinds != NULL && made != NULL)
		why = chain_walk(words, count, kinds, made, bound);
	free(kinds);
	free(made);

	/* Succeeded or not: what was found. */
	return why;
}

/* Reads each instruction, noting what the ids are and judging the chains. */
static const char *
chain_walk(
	const uint32_t *words,
	size_t count,
	uint8_t *kinds,
	size_t *made,
	uint32_t bound)
{
	size_t at;
	size_t length;
	size_t index;
	uint32_t opcode;
	uint32_t id;
	uint32_t set;
	int held;

	/* The instructions, each as long as its first word says. */
	set = 0U;
	for (at = CHAIN_HEADER; at < count; at += length) {
		length = words[at] >> 16;
		opcode = words[at] & 0xffffU;
		if (length == 0U || at + length > count)
			return "an instruction of a wrong length";
		if (opcode == CHAIN_EXT_IMPORT)
			set = words[at + 1U];
		if (opcode == CHAIN_VECTOR_EXTRACT || opcode == CHAIN_VECTOR_INSERT)
			return "a vector indexed by a value of its own";

		/* What the result is. */
		id = 0U;
		if (opcode == CHAIN_CONSTANT) {
			id = words[at + 2U];
			if (id < bound)
				kinds[id] = CHAIN_IS_CONSTANT;
		} else if (opcode == CHAIN_I_SUB) {
			id = words[at + 2U];
			if (id < bound)
				kinds[id] = CHAIN_IS_SUB;
		} else if (opcode == CHAIN_EXT_INST && words[at + 3U] == set) {
			id = words[at + 2U];
			if (id < bound && words[at + 4U] == CHAIN_UMIN)
				kinds[id] = CHAIN_IS_UMIN;
			if (id < bound && words[at + 4U] == CHAIN_UMAX)
				kinds[id] = CHAIN_IS_UMAX;
		}
		if (id != 0U && id < bound)
			made[id] = at;

		/* Each index of a chain. */
		if (opcode != CHAIN_ACCESS_CHAIN)
			continue;
		for (index = 4U; index < length; index++) {
			held = chain_bound_index(words, kinds, made, bound, words[at + index]);
			if (!held)
				return "an index that is not held below a bound";
		}
	}

	/* Succeeded: every chain is held. */
	return NULL;
}

/* Whether an index is a constant or a value held below a bound. */
static int
chain_bound_index(
	const uint32_t *words,
	const uint8_t *kinds,
	const size_t *made,
	uint32_t bound,
	uint32_t id)
{
	size_t at;
	uint32_t limit;
	uint32_t length;

	/* A constant index is judged by the check. */
	if (id >= bound)
		return 0;
	if (kinds[id] == CHAIN_IS_CONSTANT)
		return 1;
	if (kinds[id] != CHAIN_IS_UMIN)
		return 0;

	/* The bound of the smaller: a constant, or a length made at least 1, less 1. */
	at = made[id];
	limit = words[at + 6U];
	if (limit >= bound)
		return 0;
	if (kinds[limit] == CHAIN_IS_CONSTANT)
		return 1;
	if (kinds[limit] != CHAIN_IS_SUB)
		return 0;
	length = words[made[limit] + 3U];
	if (length >= bound || kinds[length] != CHAIN_IS_UMAX)
		return 0;

	/* Succeeded: it is held. */
	return 1;
}
