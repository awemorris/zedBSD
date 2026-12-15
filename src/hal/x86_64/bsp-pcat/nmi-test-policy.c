/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Pure policy of the NMI test hook.
 */

#include "nmi-test-policy.h"

/* The name of the boot parameter, including its equals sign. */
static const char parameter_name[] = "amd64.nmi-test=";

static int is_separator(char c);
static int parse_number(const char *text, size_t capacity, size_t *position, uint32_t limit, uint32_t *value);

/*
 * Finds the token amd64.nmi-test=SECONDS,ROUNDS in the boot command line.
 */
int
amd64_nmi_test_parse(
	const char *text,
	size_t capacity,
	uint32_t *seconds,
	uint32_t *rounds)
{
	uint32_t parsed_seconds;
	uint32_t parsed_rounds;
	size_t position;
	size_t index;
	size_t name_length;
	int same;
	int ok;

	/* No line, no token. */
	if (text == NULL)
		return 0;

	/* Looks at every token start in the line. */
	name_length = sizeof(parameter_name) - 1U;
	position = 0;
	while (position < capacity && text[position] != '\0') {
		/* Skips the separators between tokens. */
		if (is_separator(text[position])) {
			position++;
			continue;
		}

		/* Compares the token's start with the parameter name. */
		same = 1;
		for (index = 0; index < name_length; index++) {
			if (position + index >= capacity || text[position + index] != parameter_name[index]) {
				same = 0;
				break;
			}
		}

		/* Reads SECONDS,ROUNDS of the matching token. */
		if (same) {
			position += name_length;
			ok = parse_number(text, capacity, &position, AMD64_NMI_TEST_SECONDS_MAX, &parsed_seconds);
			if (ok && position < capacity && text[position] == ',') {
				position++;
				ok = parse_number(text, capacity, &position, AMD64_NMI_TEST_ROUNDS_MAX, &parsed_rounds);
			} else {
				ok = 0;
			}

			/* The token must end here and ROUNDS must be at least 1. */
			if (ok && parsed_rounds >= 1U &&
			    position < capacity &&
			    (text[position] == '\0' || is_separator(text[position]))) {
				*seconds = parsed_seconds;
				*rounds = parsed_rounds;
				return 1;
			}

			/* A malformed token is not the one wanted; the line has no other. */
			return 0;
		}

		/* Passes over the rest of this token. */
		while (position < capacity && text[position] != '\0' && !is_separator(text[position]))
			position++;
	}

	/* No such token. */
	return 0;
}

/*
 * Reports whether round number fired (counted from 0) is due.
 */
int
amd64_nmi_test_due(
	uint32_t seconds,
	uint32_t rounds,
	uint32_t fired,
	uint64_t elapsed,
	uint64_t frequency)
{
	uint64_t target;

	/* Every round was sent already, or the counter has no rate. */
	if (fired >= rounds)
		return 0;
	if (frequency == 0U)
		return 0;

	/* Round r is due seconds + r seconds after the start; the product fits 64 bits for any accepted input. */
	target = ((uint64_t)seconds + (uint64_t)fired) * frequency;
	if (elapsed < target)
		return 0;

	/* Succeeded: the round is due. */
	return 1;
}

/*
 * Reports whether cpu may send round number fired.
 */
int
amd64_nmi_test_sender_ok(
	uint32_t fired,
	uint32_t cpu,
	uint32_t cpu_count)
{
	/* A single CPU sends every round, to itself. */
	if (cpu_count <= 1U)
		return cpu == 0U;

	/* Even rounds come from CPU 0, to reach every other CPU. */
	if ((fired & 1U) == 0U)
		return cpu == 0U;

	/* Odd rounds come from another CPU, to reach CPU 0. */
	return cpu != 0U;
}

/* Reports whether c separates tokens in the boot command line. */
static int
is_separator(
	char c)
{
	/* Space, tab and the line ends. */
	if (c == ' ' || c == '\t' || c == '\n' || c == '\r')
		return 1;

	/* Anything else is part of a token. */
	return 0;
}

/*
 * Reads a plain decimal number of at least one digit, at most limit, at *position.
 */
static int
parse_number(
	const char *text,
	size_t capacity,
	size_t *position,
	uint32_t limit,
	uint32_t *value)
{
	uint32_t number;
	uint32_t digit;
	size_t at;
	size_t digits;

	/* Reads digits, stopping the moment the value passes the limit. */
	number = 0;
	digits = 0;
	at = *position;
	while (at < capacity && text[at] >= '0' && text[at] <= '9') {
		digit = (uint32_t)(text[at] - '0');
		number = number * 10U + digit;
		if (number > limit)
			return 0;
		digits++;
		at++;
	}

	/* A number needs at least one digit. */
	if (digits == 0)
		return 0;

	/* Succeeded: hands back the value and where it ended. */
	*value = number;
	*position = at;
	return 1;
}
