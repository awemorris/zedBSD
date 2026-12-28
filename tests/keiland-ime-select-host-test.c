/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the input method program's answer to a select
 * (userland/desktop/ime/method.c): each select is answered with exactly one
 * language -- the one chosen, a mode of an engine, and also for an ID it
 * does not have and for the language it has already.  The engines and the
 * status are faked.
 *
 *   sh tests/wayland-input-mode-host-test.sh
 */

#include "userland/desktop/ime/method.c"

#include <stdio.h>
#include <string.h>

/* The languages told, and the last. */
static unsigned test_told;
static char test_last[32];

/* The mode of the second engine. */
static const char *test_mode;

/* The checks done and failed. */
static unsigned test_checks;
static unsigned test_failures;

/* The compositor hears a language. */
void
kl_ime_status_v1_language(
	struct kl_ime_status_v1 *status,
	const char *id,
	const char *label)
{
	(void)status;
	(void)label;
	test_told++;
	snprintf(test_last, sizeof(test_last), "%s", id);
}

/* Nothing is composed to commit. */
static void
fake_reset(
	struct ime_engine *engine,
	bool commit,
	struct ime_output *out)
{
	(void)engine;
	(void)commit;
	(void)out;
}

/* The mode the second engine is in. */
static const char *
fake_mode(
	struct ime_engine *engine,
	const char **label)
{
	(void)engine;
	*label = "m";
	return test_mode;
}

/* The second engine's modes. */
static bool
fake_select(
	struct ime_engine *engine,
	const char *id)
{
	(void)engine;
	if (strcmp(id, "skk") == 0) {
		test_mode = "skk";
		return true;
	}
	if (strcmp(id, "skk-katakana") == 0) {
		test_mode = "skk-katakana";
		return true;
	}

	return false;
}

/* Checks that one select tells one language, and leaves an engine chosen. */
static void
expect(
	struct program *program,
	const char *id,
	const char *told,
	unsigned current)
{
	unsigned before;

	before = test_told;
	status_select(program, NULL, id);
	test_checks++;
	if (test_told != before + 1U || strcmp(test_last, told) != 0 || program->current != current) {
		test_failures++;
		fprintf(stderr, "FAIL select %s: %u told, last %s, engine %u\n", id, test_told - before, test_last, program->current);
	}
}

int
main(void)
{
	static const struct ime_engine_ops direct_ops = { .id = "direct", .label = "A", .reset = fake_reset };
	static const struct ime_engine_ops skk_ops = { .id = "skk", .label = "k", .reset = fake_reset, .mode = fake_mode, .select = fake_select };
	static struct program program;
	static struct ime_output out;

	/* Direct input and one engine with modes, direct input chosen. */
	program.out = &out;
	program.engine_count = 2U;
	program.engines[0].ops = &direct_ops;
	program.engines[1].ops = &skk_ops;
	test_mode = "skk";

	expect(&program, "direct", "direct", 0U);
	expect(&program, "skk", "skk", 1U);
	expect(&program, "skk", "skk", 1U);
	expect(&program, "skk-katakana", "skk-katakana", 1U);
	expect(&program, "direct", "direct", 0U);
	expect(&program, "skk-katakana", "skk-katakana", 1U);
	expect(&program, "ja", "skk-katakana", 1U);
	expect(&program, "zh", "skk-katakana", 1U);

	/* The engine's own ID names its first mode: asked for from another mode, and from direct input. */
	expect(&program, "skk", "skk", 1U);
	expect(&program, "skk-katakana", "skk-katakana", 1U);
	expect(&program, "direct", "direct", 0U);
	expect(&program, "skk", "skk", 1U);

	fprintf(stderr, "ime-select host test: %u checks, %u failures\n", test_checks, test_failures);
	return test_failures == 0U ? 0 : 1;
}
