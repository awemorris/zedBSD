/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pure rules of the security key requests: which program is refused a
 * new dialog, and the times of a request.  No state is kept here, no memory
 * is taken and no clock is read.
 */

#include "userland/desktop/wayland/key-ask-rules.h"
#include "userland/desktop/libkeiland/security-key/kl-security-key-protocol.h"

#include <stdio.h>
#include <string.h>

static void key_ask_program_key(const char *program, uint64_t client, char *key);
static unsigned key_ask_refusal_find(const struct kwl_key_ask_refusals *refusals, const char *key);

/*
 * Remembers that a program's dialog ended without success.  A program that
 * has a record keeps one, with the new time; a full table gives up its
 * oldest refusal.
 */
void
kwl_key_ask_refused_add(
	struct kwl_key_ask_refusals *refusals,
	const char *program,
	uint64_t client,
	uint64_t now_ms)
{
	char key[KWL_KEY_ASK_PROGRAM_SIZE];
	unsigned index;
	unsigned oldest;

	/* The name the program is remembered by, and its record when it has one. */
	key_ask_program_key(program, client, key);
	index = key_ask_refusal_find(refusals, key);
	if (index < refusals->count) {
		refusals->list[index].at_ms = now_ms;
		return;
	}

	/* A free record, while there is one. */
	if (refusals->count < KWL_KEY_ASK_REFUSED_MAX) {
		index = refusals->count;
		refusals->count++;
	} else {
		/* The oldest refusal gives up its record. */
		oldest = 0U;
		for (index = 1U;
		     index < KWL_KEY_ASK_REFUSED_MAX;
		     index++) {
			if (refusals->list[index].at_ms < refusals->list[oldest].at_ms)
				oldest = index;
		}

		/* Takes the oldest entry for the new one. */
		index = oldest;
	}

	/* The new record. */
	memcpy(refusals->list[index].program, key, sizeof(key));
	refusals->list[index].at_ms = now_ms;
}

/* Tells whether a program is refused a new dialog. */
int
kwl_key_ask_refused(
	const struct kwl_key_ask_refusals *refusals,
	const char *program,
	uint64_t client,
	uint64_t pressed_ms)
{
	char key[KWL_KEY_ASK_PROGRAM_SIZE];
	unsigned index;

	/* A program without a record is not refused. */
	key_ask_program_key(program, client, key);
	index = key_ask_refusal_find(refusals, key);
	if (index >= refusals->count)
		return 0;

	/* The person used its window after the refusal: it may ask again. */
	if (pressed_ms > refusals->list[index].at_ms)
		return 0;

	/* Succeeded: it is refused. */
	return 1;
}

/* The time of a request. */
uint32_t
kwl_key_ask_timeout(
	uint32_t asked_ms)
{
	/* None given. */
	if (asked_ms == 0U)
		return KL_SECURITY_KEY_WIRE_TIMEOUT_DEFAULT_MS;

	/* Within the limits. */
	if (asked_ms < KL_SECURITY_KEY_WIRE_TIMEOUT_MIN_MS)
		return KL_SECURITY_KEY_WIRE_TIMEOUT_MIN_MS;

	/* A longer time is held to the limit. */
	if (asked_ms > KL_SECURITY_KEY_WIRE_TIMEOUT_MAX_MS)
		return KL_SECURITY_KEY_WIRE_TIMEOUT_MAX_MS;

	/* Succeeded: the time asked for. */
	return asked_ms;
}

/* Tells whether a destroy at now_ms comes at the end of a request's time. */
int
kwl_key_ask_late(
	uint64_t due_ms,
	uint64_t now_ms)
{
	/* The client's own timer runs out a little before the compositor's. */
	if (now_ms + KWL_KEY_ASK_LATE_MS >= due_ms)
		return 1;

	/* Succeeded: it has time left. */
	return 0;
}

/* Writes the name a program is remembered by into key (KWL_KEY_ASK_PROGRAM_SIZE bytes, padded with NULs). */
static void
key_ask_program_key(
	const char *program,
	uint64_t client,
	char *key)
{
	/* The whole record is cleared, so that a copy of it holds nothing else. */
	memset(key, 0, KWL_KEY_ASK_PROGRAM_SIZE);

	/* Its path, or the connection for a program without one. */
	if (program != NULL && program[0] != '\0')
		(void)snprintf(key, KWL_KEY_ASK_PROGRAM_SIZE, "%s", program);
	else
		(void)snprintf(key, KWL_KEY_ASK_PROGRAM_SIZE, "client:%llu", (unsigned long long)client);
}

/* The record of a program by its name, or the table's count when it has none. */
static unsigned
key_ask_refusal_find(
	const struct kwl_key_ask_refusals *refusals,
	const char *key)
{
	unsigned index;
	int differs;

	/* Each record in turn. */
	for (index = 0U;
	     index < refusals->count;
	     index++) {
		differs = strcmp(refusals->list[index].program, key);
		if (differs == 0)
			break;
	}

	/* Succeeded: the record, or the count. */
	return index;
}
