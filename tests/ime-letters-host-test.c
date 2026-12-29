/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of F9 and F10 after part of a spelling is deleted: the characters
 * left of that spelling are written as their kana, and characters typed by
 * other spellings keep their letters.  The expected texts are worked out from
 * the romaji of each key sequence.
 *
 *   sh tests/ime-letters-host-test.sh
 */

#include "ja.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Path buffer length for temporary test dictionaries. */
#define TEST_PATH_MAX		1024U

/* The kana the cases expect: ki and the small ya. */
#define KI			"\xe3\x81\x8d"
#define SMALL_YA		"\xe3\x82\x83"

/* One case: the keys, the text expected after them, and its name. */
struct test_case {
	const char *keys;
	const char *expected;
	const char *name;
};

/*
 * The cases.  Lower case letters are typed; B is Backspace, D Delete, S
 * Space, < Left, R Shift+Right, X Shift+Delete, 9 F9, 0 F10.
 */
static const struct test_case test_cases[] = {
	{ "kyaB0", KI, "kya, Backspace, F10" },
	{ "kyaB9", KI, "kya, Backspace, F9" },
	{ "kyaku<<D0", KI "ku", "kyaku, Delete of the small ya, F10" },
	{ "kyaBya0", KI "ya", "kya, Backspace, ya, F10" },
	{ "kya<iu>B0", KI "iu", "kya with iu inside, the small ya deleted, F10" },
	{ "kyakuS<<RX0", KI, "conversion, the second segment deleted, F10" },
	{ "kya<<D0", SMALL_YA, "kya, Delete of the ki, F10" },
	{ "kakiB0", "ka", "kaki, Backspace, F10" },
};

/* The working directory passed by the runner script. */
static const char *test_workdir;

static int write_text_file(const char *path, const char *body);
static void send_key(struct ime_engine *engine, uint32_t code, uint32_t character, uint32_t modifiers, struct ime_output *out);
static void send_keys(struct ime_engine *engine, const char *keys, struct ime_output *out);

/*
 * Runs each case against one engine with an empty dictionary and no learning.
 */
int
main(
	int argc,
	char **argv)
{
	static struct ime_output out;
	struct ime_engine engine;
	struct ja_config config;
	char system_path[TEST_PATH_MAX];
	char user_path[TEST_PATH_MAX];
	unsigned checks;
	unsigned failures;
	unsigned index;
	int written;
	int differs;
	int error;

	/* Requires a working directory for the temporary dictionary files. */
	if (argc < 2 || argv[1][0] == '\0') {
		fprintf(stderr, "usage: %s WORKDIR\n", argv[0]);
		return 2;
	}
	test_workdir = argv[1];

	/* An empty system dictionary, and a user dictionary not yet there. */
	written = snprintf(system_path, sizeof(system_path), "%s/empty.dict", test_workdir);
	if (written <= 0 || (size_t)written >= sizeof(system_path))
		return 2;
	written = snprintf(user_path, sizeof(user_path), "%s/none.dict", test_workdir);
	if (written <= 0 || (size_t)written >= sizeof(user_path))
		return 2;
	error = write_text_file(system_path, ";; test\n");
	if (error != 0)
		return 2;
	memset(&config, 0, sizeof(config));
	config.system_dictionary = system_path;
	config.user_dictionary = user_path;
	error = ja_engine_create(&engine, &config);
	if (error != 0)
		return 2;
	ja_core_set_learning(engine.state, false);

	/* Each case, from nothing composed. */
	checks = 0U;
	failures = 0U;
	for (index = 0U; index < sizeof(test_cases) / sizeof(test_cases[0]); index++) {
		engine.ops->reset(&engine, false, &out);
		send_keys(&engine, test_cases[index].keys, &out);
		differs = strcmp(out.preedit, test_cases[index].expected);
		checks++;
		if (differs != 0) {
			failures++;
			fprintf(stderr, "FAIL %s: \"%s\", expected \"%s\"\n", test_cases[index].name, out.preedit, test_cases[index].expected);
		}
	}
	/* The Japanese engine's reading keeps its ground: a cursor, its offsets the same. */
	engine.ops->reset(&engine, false, &out);
	send_keys(&engine, "ka", &out);
	checks++;
	if (out.cursor_begin != out.cursor_end || out.cursor_end < 0) {
		failures++;
		fprintf(stderr, "FAIL the reading keeps its ground: %d %d\n", (int)out.cursor_begin, (int)out.cursor_end);
	}

	engine.ops->destroy(&engine);

	/* Reports the summary and exits with failure if any case failed. */
	fprintf(stderr, "ime-letters host test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;

	/* Succeeded: every case passed. */
	return 0;
}

/* Writes a NUL-terminated text body to a file path; returns 0, or -1. */
static int
write_text_file(
	const char *path,
	const char *body)
{
	FILE *file;
	size_t length;
	size_t wrote;
	int closed;

	file = fopen(path, "wb");
	if (file == NULL)
		return -1;
	length = strlen(body);
	wrote = fwrite(body, 1, length, file);
	closed = fclose(file);
	if (wrote != length || closed != 0)
		return -1;

	/* Succeeded: the file holds the body. */
	return 0;
}

/* Delivers one synthetic key event to the engine. */
static void
send_key(
	struct ime_engine *engine,
	uint32_t code,
	uint32_t character,
	uint32_t modifiers,
	struct ime_output *out)
{
	struct ime_key key;

	memset(&key, 0, sizeof(key));
	key.code = code;
	key.character = character;
	key.modifiers = modifiers;
	engine->ops->key(engine, &key, out);
}

/* Types a case's keys. */
static void
send_keys(
	struct ime_engine *engine,
	const char *keys,
	struct ime_output *out)
{
	size_t i;
	unsigned char ch;

	for (i = 0; keys[i] != '\0'; i++) {
		ch = (unsigned char)keys[i];
		switch (ch) {
		case 'B':
			send_key(engine, IME_KEY_BACKSPACE, 0U, 0U, out);
			break;
		case 'D':
			send_key(engine, IME_KEY_DELETE, 0U, 0U, out);
			break;
		case 'S':
			send_key(engine, IME_KEY_SPACE, ' ', 0U, out);
			break;
		case '<':
			send_key(engine, IME_KEY_LEFT, 0U, 0U, out);
			break;
		case '>':
			send_key(engine, IME_KEY_RIGHT, 0U, 0U, out);
			break;
		case 'R':
			send_key(engine, IME_KEY_RIGHT, 0U, IME_MOD_SHIFT, out);
			break;
		case 'X':
			send_key(engine, IME_KEY_DELETE, 0U, IME_MOD_SHIFT, out);
			break;
		case '9':
			send_key(engine, IME_KEY_F9, 0U, 0U, out);
			break;
		case '0':
			send_key(engine, IME_KEY_F10, 0U, 0U, out);
			break;
		default:
			send_key(engine, 30U, (uint32_t)ch, 0U, out);
			break;
		}
	}
}
