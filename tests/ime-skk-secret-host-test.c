/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for SKK engine secret-field learning and memory wiping.
 *
 * Exercises transitions between secret and plain fields while choosing a
 * candidate, typing a reading, registering an unknown word, holding pending
 * romaji letters, canceling, and resetting, and verifies that secret bytes
 * do not stay in frames or romaji after a composition ends.
 */

#include "skk.h"

#include "userland/desktop/artwork/compose.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* Path buffer length for temporary test dictionaries. */
#define TEST_PATH_MAX		1024U

/* Small SKK dictionary used by every test case. */
static const char test_dict_body[] =
	";; test dictionary\n"
	"\xe3\x81\x8b\xe3\x82\x93\xe3\x81\x98 /\xe6\xbc\xa2\xe5\xad\x97/\xe5\xb9\xb9\xe4\xba\x8b/\xe6\x84\x9f\xe3\x81\x98/\n"
	"\xe3\x81\xb2\xe3\x81\xbf\xe3\x81\xa4 /\xe7\xa7\x98\xe5\xaf\x86/\xe7\xa7\x98\xe8\x9c\x9c/\n"
	"\xe3\x81\xab\xe3\x81\xbb\xe3\x82\x93 /\xe6\x97\xa5\xe6\x9c\xac/\xe4\xba\x8c\xe6\x9c\xac/\n"
	"\xe3\x81\x8bk /\xe6\x9b\xb8/\xe6\x8f\x8f/\n";

/* Working directory passed by the runner script for temporary test files. */
static const char *test_workdir;

/* Path of the small system dictionary written in the working directory. */
static char test_dict_path[TEST_PATH_MAX];

/* Counter used to give each test case its own fresh user dictionary path. */
static unsigned test_case_serial;

/* Total assertions checked and total assertions failed across the run. */
static unsigned test_checks;
static unsigned test_failures;

static void check(bool condition, const char *what);
static bool write_text_file(const char *path, const char *body);
static bool open_engine(struct ime_engine *engine, char *user_path, size_t user_path_size);
static void send_key(struct ime_engine *engine, uint32_t code, uint32_t character, uint32_t modifiers, struct ime_output *out);
static void send_keys(struct ime_engine *engine, const char *keys, struct ime_output *out);
static bool user_has(const struct ime_engine *engine, const char *reading);
static bool state_has_bytes(const struct skk_state *state, const char *needle);
static void case_no_ground(void);
static void case_secret_choosing_then_plain(void);
static void case_secret_reading_then_plain(void);
static void case_secret_register_then_plain(void);
static void case_plain_then_secret_commit(void);
static void case_plain_secret_plain_commit(void);
static void case_secret_commit_in_place(void);
static void case_secret_cancel_then_plain(void);
static void case_reset_paths(void);
static void case_pending_implicit_backspace(void);
static void case_disk_persistence(void);

/*
 * Runs all SKK secret-field host test cases.
 */
int
main(
	int argc,
	char **argv)
{
	int written;
	bool ok;

	/* Requires a working directory for temporary dictionary files. */
	if (argc < 2 || argv[1][0] == '\0') {
		fprintf(stderr, "usage: %s WORKDIR\n", argv[0]);
		return 2;
	}

	/* Prepares the small test dictionary inside the working directory. */
	test_workdir = argv[1];
	written = snprintf(test_dict_path, sizeof(test_dict_path), "%s/dict.skk", test_workdir);
	if (written <= 0 || (size_t)written >= sizeof(test_dict_path)) {
		fprintf(stderr, "FAIL workdir path too long\n");
		return 2;
	}

	ok = write_text_file(test_dict_path, test_dict_body);
	check(ok, "test dictionary written");
	if (!ok)
		return 1;

	/* What SKK composes stands on no ground. */
	case_no_ground();

	/* Runs every secret-field learning and wiping scenario. */
	case_secret_choosing_then_plain();
	case_secret_reading_then_plain();
	case_secret_register_then_plain();
	case_plain_then_secret_commit();
	case_plain_secret_plain_commit();
	case_secret_commit_in_place();
	case_secret_cancel_then_plain();
	case_reset_paths();
	case_pending_implicit_backspace();
	case_disk_persistence();

	/* Reports the summary and exits with failure if any check failed. */
	fprintf(stderr, "ime-skk-secret host test: %u checks, %u failures\n", test_checks, test_failures);
	if (test_failures != 0U)
		return 1;

	/* Succeeded: every check passed. */
	return 0;
}

/*
 * Every composed text SKK shows (a consonant, a reading, a candidate) says
 * its cursor is at the end on no ground; with nothing composed the offsets
 * are zero.
 */
static void
case_no_ground(void)
{
	struct ime_engine engine;
	struct ime_output out;
	char user_path[TEST_PATH_MAX];
	bool ok;

	ok = open_engine(&engine, user_path, sizeof(user_path));
	check(ok, "no ground: engine");
	if (!ok)
		return;

	/* A consonant, then its kana committed. */
	send_keys(&engine, "k", &out);
	check(out.preedit_length == 1U && out.cursor_begin == 1 && out.cursor_end == KA_COMPOSE_BARE, "no ground: a consonant");
	send_keys(&engine, "a", &out);
	check(out.preedit_length == 0U && out.cursor_begin == 0 && out.cursor_end == 0, "no ground: nothing composed");

	/* A reading, then a candidate. */
	send_keys(&engine, "Kanji", &out);
	check(out.preedit_length != 0U && out.cursor_begin == (int32_t)out.preedit_length && out.cursor_end == KA_COMPOSE_BARE, "no ground: a reading");
	send_keys(&engine, " ", &out);
	check(out.preedit_length != 0U && out.cursor_end == KA_COMPOSE_BARE, "no ground: a candidate");
	engine.ops->destroy(&engine);
}

/*
 * Records one assertion result and prints a line on failure.
 */
static void
check(
	bool condition,
	const char *what)
{
	/* Counts the check and reports any failure immediately. */
	test_checks++;
	if (!condition) {
		test_failures++;
		fprintf(stderr, "FAIL %s\n", what);
	}
}

/*
 * Writes a NUL-terminated text body to a file path.
 */
static bool
write_text_file(
	const char *path,
	const char *body)
{
	FILE *file;
	size_t length;
	size_t wrote;
	int closed;

	/* Opens the file for binary writing. */
	file = fopen(path, "wb");
	if (file == NULL)
		return false;

	/* Writes the entire body and closes the stream. */
	length = strlen(body);
	wrote = fwrite(body, 1, length, file);
	closed = fclose(file);
	if (wrote != length || closed != 0)
		return false;

	/* Succeeded: the file holds the body. */
	return true;
}

/*
 * Creates a fresh SKK engine instance with its own empty user dictionary path.
 */
static bool
open_engine(
	struct ime_engine *engine,
	char *user_path,
	size_t user_path_size)
{
	struct skk_config config;
	int written;
	int error;

	/* Assigns a unique user dictionary path under the working directory. */
	test_case_serial++;
	written = snprintf(user_path, user_path_size, "%s/user-%u.skk", test_workdir, test_case_serial);
	if (written <= 0 || (size_t)written >= user_path_size)
		return false;

	/* Opens the engine against the small test dictionary and fresh user path. */
	memset(&config, 0, sizeof(config));
	config.dictionaries[0] = test_dict_path;
	config.dictionaries[1] = NULL;
	config.user_dictionary = user_path;
	error = skk_engine_create(engine, &config);
	if (error != 0)
		return false;

	/* Succeeded: the engine is ready. */
	return true;
}

/*
 * Delivers one synthetic key event to the engine.
 */
static void
send_key(
	struct ime_engine *engine,
	uint32_t code,
	uint32_t character,
	uint32_t modifiers,
	struct ime_output *out)
{
	struct ime_key key;

	/* Builds and dispatches the key event. */
	memset(&key, 0, sizeof(key));
	key.code = code;
	key.character = character;
	key.modifiers = modifiers;
	engine->ops->key(engine, &key, out);
}

/*
 * Types a compact sequence of ASCII keys: space, newline (Enter), backspace,
 * or printable characters.
 */
static void
send_keys(
	struct ime_engine *engine,
	const char *keys,
	struct ime_output *out)
{
	size_t i;
	unsigned char ch;

	/* Translates each character into the matching IME key event. */
	for (i = 0; keys[i] != '\0'; i++) {
		ch = (unsigned char)keys[i];
		if (ch == ' ') {
			send_key(engine, IME_KEY_SPACE, ' ', 0U, out);
		} else if (ch == '\n') {
			send_key(engine, IME_KEY_ENTER, 0U, 0U, out);
		} else if (ch == '\b') {
			send_key(engine, IME_KEY_BACKSPACE, 0U, 0U, out);
		} else {
			send_key(engine, 0U, (uint32_t)ch, 0U, out);
		}
	}
}

/*
 * Tells whether the user dictionary contains a reading.
 */
static bool
user_has(
	const struct ime_engine *engine,
	const char *reading)
{
	const struct skk_state *state;
	const struct ja_user_entry *entry;

	/* Looks up the reading in the in-memory user dictionary. */
	state = engine->state;
	entry = ja_user_find(&state->user, reading, strlen(reading));
	if (entry != NULL)
		return true;

	/* The reading is absent. */
	return false;
}

/*
 * Tells whether a byte sequence still appears anywhere inside frames or romaji.
 */
static bool
state_has_bytes(
	const struct skk_state *state,
	const char *needle)
{
	size_t length;
	void *found;

	/* Searches the raw frame array for the byte sequence. */
	length = strlen(needle);
	found = memmem(state->frames, sizeof(state->frames), needle, length);
	if (found != NULL)
		return true;

	/* Searches the romaji state for the byte sequence. */
	found = memmem(&state->romaji, sizeof(state->romaji), needle, length);
	if (found != NULL)
		return true;

	/* Neither buffer contains the byte sequence. */
	return false;
}

/*
 * Verifies that choosing a candidate started in a password field is not
 * learned after switching to a plain field, and that the next plain
 * conversion is learned.
 */
static void
case_secret_choosing_then_plain(void)
{
	struct ime_engine engine;
	struct ime_output *out;
	struct skk_state *state;
	char user_path[TEST_PATH_MAX];
	bool opened;
	bool has_entry;
	bool leaked;
	int differs;

	/* Allocates output and creates the engine. */
	out = malloc(sizeof(*out));
	check(out != NULL, "choosing: output memory");
	if (out == NULL)
		return;

	opened = open_engine(&engine, user_path, sizeof(user_path));
	check(opened, "choosing: engine created");
	if (!opened) {
		free(out);
		return;
	}

	/* Starts candidate selection in a password field, then moves to a plain field and commits. */
	state = engine.state;
	engine.ops->content_type(&engine, 0U, IME_PURPOSE_PASSWORD);
	send_keys(&engine, "Kanji ", out);
	engine.ops->content_type(&engine, 0U, 0U);
	send_keys(&engine, "\n", out);

	/* The candidate text is committed normally, without learning or leftover secret bytes. */
	differs = strcmp(out->commit, "\xe6\xbc\xa2\xe5\xad\x97");
	check(differs == 0, "choosing: secret candidate still commits");
	check(!state->user_unsaved, "choosing: secret candidate is not marked unsaved");
	has_entry = user_has(&engine, "\xe3\x81\x8b\xe3\x82\x93\xe3\x81\x98");
	check(!has_entry, "choosing: secret reading is not in user dictionary");
	leaked = state_has_bytes(state, "\xe3\x81\x8b\xe3\x82\x93\xe3\x81\x98");
	check(!leaked, "choosing: secret reading bytes wiped from state");
	leaked = state_has_bytes(state, "\xe6\xbc\xa2\xe5\xad\x97");
	check(!leaked, "choosing: secret candidate bytes wiped from state");

	/* A subsequent conversion in the plain field learns normally. */
	send_keys(&engine, "Nihon \n", out);
	differs = strcmp(out->commit, "\xe6\x97\xa5\xe6\x9c\xac");
	check(differs == 0, "choosing: next plain conversion commits");
	check(state->user_unsaved, "choosing: next plain conversion is learned");
	has_entry = user_has(&engine, "\xe3\x81\xab\xe3\x81\xbb\xe3\x82\x93");
	check(has_entry, "choosing: next plain reading recorded in user dictionary");

	/* Cleans up without saving test junk unnecessarily. */
	state->user_unsaved = false;
	engine.ops->destroy(&engine);
	free(out);
}

/*
 * Verifies that a reading begun in a sensitive field is not learned when
 * converted and committed after switching to a plain field.
 */
static void
case_secret_reading_then_plain(void)
{
	struct ime_engine engine;
	struct ime_output *out;
	struct skk_state *state;
	char user_path[TEST_PATH_MAX];
	bool opened;
	bool has_entry;
	bool leaked;
	int differs;

	/* Allocates output and creates the engine. */
	out = malloc(sizeof(*out));
	check(out != NULL, "reading: output memory");
	if (out == NULL)
		return;

	opened = open_engine(&engine, user_path, sizeof(user_path));
	check(opened, "reading: engine created");
	if (!opened) {
		free(out);
		return;
	}

	/* Types a reading in a sensitive field, then switches to plain before converting and committing. */
	state = engine.state;
	engine.ops->content_type(&engine, IME_HINT_SENSITIVE_DATA, 0U);
	send_keys(&engine, "Kanji", out);
	engine.ops->content_type(&engine, 0U, 0U);
	send_keys(&engine, " \n", out);

	/* The text commits normally, is not learned, and leaves no bytes in state. */
	differs = strcmp(out->commit, "\xe6\xbc\xa2\xe5\xad\x97");
	check(differs == 0, "reading: secret reading converts and commits");
	check(!state->user_unsaved, "reading: secret reading is not marked unsaved");
	has_entry = user_has(&engine, "\xe3\x81\x8b\xe3\x82\x93\xe3\x81\x98");
	check(!has_entry, "reading: secret reading is not in user dictionary");
	leaked = state_has_bytes(state, "\xe3\x81\x8b\xe3\x82\x93\xe3\x81\x98");
	check(!leaked, "reading: secret reading bytes wiped from state");
	leaked = state_has_bytes(state, "\xe6\xbc\xa2\xe5\xad\x97");
	check(!leaked, "reading: secret candidate bytes wiped from state");

	/* The next plain conversion learns normally. */
	send_keys(&engine, "Nihon \n", out);
	check(state->user_unsaved, "reading: next plain conversion is learned");
	has_entry = user_has(&engine, "\xe3\x81\xab\xe3\x81\xbb\xe3\x82\x93");
	check(has_entry, "reading: next plain reading recorded");

	/* Destroys the engine and releases output. */
	state->user_unsaved = false;
	engine.ops->destroy(&engine);
	free(out);
}

/*
 * Verifies that word registration started in a hidden-text field teaches
 * neither the inner conversion nor the registered word after switching to a
 * plain field.
 */
static void
case_secret_register_then_plain(void)
{
	struct ime_engine engine;
	struct ime_output *out;
	struct skk_state *state;
	char user_path[TEST_PATH_MAX];
	bool opened;
	bool has_entry;
	bool leaked;
	int differs;

	/* Allocates output and creates the engine. */
	out = malloc(sizeof(*out));
	check(out != NULL, "register: output memory");
	if (out == NULL)
		return;

	opened = open_engine(&engine, user_path, sizeof(user_path));
	check(opened, "register: engine created");
	if (!opened) {
		free(out);
		return;
	}

	/* Enters registration for an unknown reading in a hidden field, then finishes in a plain field. */
	state = engine.state;
	engine.ops->content_type(&engine, IME_HINT_HIDDEN_TEXT, 0U);
	send_keys(&engine, "Mikuru ", out);
	check(state->depth == 1U, "register: unknown word enters registration");
	engine.ops->content_type(&engine, 0U, 0U);
	send_keys(&engine, "Himitu \n", out);
	check(state->depth == 1U, "register: inner commit stays inside registration");
	check(!state->user_unsaved, "register: inner conversion is not learned");
	send_keys(&engine, "\n", out);

	/* The registered word commits, neither reading is learned, and all frames are wiped. */
	differs = strcmp(out->commit, "\xe7\xa7\x98\xe5\xaf\x86");
	check(differs == 0, "register: registered word commits");
	check(!state->user_unsaved, "register: registration is not learned");
	has_entry = user_has(&engine, "\xe3\x81\xbf\xe3\x81\x8f\xe3\x82\x8b");
	check(!has_entry, "register: outer reading is not in user dictionary");
	has_entry = user_has(&engine, "\xe3\x81\xb2\xe3\x81\xbf\xe3\x81\xa4");
	check(!has_entry, "register: inner reading is not in user dictionary");
	leaked = state_has_bytes(state, "\xe3\x81\xbf\xe3\x81\x8f\xe3\x82\x8b");
	check(!leaked, "register: outer reading bytes wiped from state");
	leaked = state_has_bytes(state, "\xe3\x81\xb2\xe3\x81\xbf\xe3\x81\xa4");
	check(!leaked, "register: inner reading bytes wiped from state");
	leaked = state_has_bytes(state, "\xe7\xa7\x98\xe5\xaf\x86");
	check(!leaked, "register: registered word bytes wiped from state");

	/* The next plain conversion learns normally. */
	send_keys(&engine, "Nihon \n", out);
	check(state->user_unsaved, "register: next plain conversion is learned");

	/* Destroys the engine and releases output. */
	state->user_unsaved = false;
	engine.ops->destroy(&engine);
	free(out);
}

/*
 * Verifies that a composition started in a plain field and finished after
 * entering a PIN field is not learned and leaves no bytes in state.
 */
static void
case_plain_then_secret_commit(void)
{
	struct ime_engine engine;
	struct ime_output *out;
	struct skk_state *state;
	char user_path[TEST_PATH_MAX];
	bool opened;
	bool has_entry;
	bool leaked;
	int differs;

	/* Allocates output and creates the engine. */
	out = malloc(sizeof(*out));
	check(out != NULL, "plain-secret: output memory");
	if (out == NULL)
		return;

	opened = open_engine(&engine, user_path, sizeof(user_path));
	check(opened, "plain-secret: engine created");
	if (!opened) {
		free(out);
		return;
	}

	/* Begins a reading in a plain field, enters a PIN field, and finishes there. */
	state = engine.state;
	engine.ops->content_type(&engine, 0U, 0U);
	send_keys(&engine, "Kan", out);
	engine.ops->content_type(&engine, 0U, IME_PURPOSE_PIN);
	send_keys(&engine, "ji \n", out);

	/* Nothing is learned and secret bytes are wiped even while staying in the secret field. */
	differs = strcmp(out->commit, "\xe6\xbc\xa2\xe5\xad\x97");
	check(differs == 0, "plain-secret: conversion commits");
	check(!state->user_unsaved, "plain-secret: not learned in PIN field");
	has_entry = user_has(&engine, "\xe3\x81\x8b\xe3\x82\x93\xe3\x81\x98");
	check(!has_entry, "plain-secret: reading absent from user dictionary");
	leaked = state_has_bytes(state, "\xe3\x81\x8b\xe3\x82\x93\xe3\x81\x98");
	check(!leaked, "plain-secret: reading bytes wiped from state");
	leaked = state_has_bytes(state, "\xe6\xbc\xa2\xe5\xad\x97");
	check(!leaked, "plain-secret: candidate bytes wiped from state");

	/* Destroys the engine and releases output. */
	engine.ops->destroy(&engine);
	free(out);
}

/*
 * Verifies that a composition started in a plain field, touched by a secret
 * field, and committed back in a plain field is not learned.
 */
static void
case_plain_secret_plain_commit(void)
{
	struct ime_engine engine;
	struct ime_output *out;
	struct skk_state *state;
	char user_path[TEST_PATH_MAX];
	bool opened;
	bool has_entry;
	bool leaked;
	int differs;

	/* Allocates output and creates the engine. */
	out = malloc(sizeof(*out));
	check(out != NULL, "plain-secret-plain: output memory");
	if (out == NULL)
		return;

	opened = open_engine(&engine, user_path, sizeof(user_path));
	check(opened, "plain-secret-plain: engine created");
	if (!opened) {
		free(out);
		return;
	}

	/* Starts in plain, adds characters in password field, returns to plain, and commits. */
	state = engine.state;
	engine.ops->content_type(&engine, 0U, 0U);
	send_keys(&engine, "Kan", out);
	engine.ops->content_type(&engine, 0U, IME_PURPOSE_PASSWORD);
	send_keys(&engine, "ji", out);
	engine.ops->content_type(&engine, 0U, 0U);
	send_keys(&engine, " \n", out);

	/* The composition touched by a secret field is not learned and is wiped. */
	differs = strcmp(out->commit, "\xe6\xbc\xa2\xe5\xad\x97");
	check(differs == 0, "plain-secret-plain: conversion commits");
	check(!state->user_unsaved, "plain-secret-plain: not learned");
	has_entry = user_has(&engine, "\xe3\x81\x8b\xe3\x82\x93\xe3\x81\x98");
	check(!has_entry, "plain-secret-plain: reading absent from user dictionary");
	leaked = state_has_bytes(state, "\xe3\x81\x8b\xe3\x82\x93\xe3\x81\x98");
	check(!leaked, "plain-secret-plain: reading bytes wiped from state");

	/* The next plain conversion learns normally. */
	send_keys(&engine, "Nihon \n", out);
	check(state->user_unsaved, "plain-secret-plain: next plain conversion learns");

	/* Destroys the engine and releases output. */
	state->user_unsaved = false;
	engine.ops->destroy(&engine);
	free(out);
}

/*
 * Verifies that committing inside a secret field (both okuri-nashi and
 * okuri-ari) neither learns nor leaves bytes behind in state.
 */
static void
case_secret_commit_in_place(void)
{
	struct ime_engine engine;
	struct ime_output *out;
	struct skk_state *state;
	char user_path[TEST_PATH_MAX];
	bool opened;
	bool has_entry;
	bool leaked;
	int differs;

	/* Allocates output and creates the engine. */
	out = malloc(sizeof(*out));
	check(out != NULL, "in-secret: output memory");
	if (out == NULL)
		return;

	opened = open_engine(&engine, user_path, sizeof(user_path));
	check(opened, "in-secret: engine created");
	if (!opened) {
		free(out);
		return;
	}

	/* Converts and commits an okuri-nashi word inside a password field. */
	state = engine.state;
	engine.ops->content_type(&engine, 0U, IME_PURPOSE_PASSWORD);
	send_keys(&engine, "Kanji \n", out);
	differs = strcmp(out->commit, "\xe6\xbc\xa2\xe5\xad\x97");
	check(differs == 0, "in-secret: okuri-nashi commits");
	check(!state->user_unsaved, "in-secret: okuri-nashi is not learned");
	leaked = state_has_bytes(state, "\xe3\x81\x8b\xe3\x82\x93\xe3\x81\x98");
	check(!leaked, "in-secret: okuri-nashi reading bytes wiped");
	leaked = state_has_bytes(state, "\xe6\xbc\xa2\xe5\xad\x97");
	check(!leaked, "in-secret: okuri-nashi candidate bytes wiped");

	/* Converts and commits an okuri-ari word inside a password field. */
	send_keys(&engine, "KaKu\n", out);
	differs = strcmp(out->commit, "\xe6\x9b\xb8\xe3\x81\x8f");
	check(differs == 0, "in-secret: okuri-ari commits");
	check(!state->user_unsaved, "in-secret: okuri-ari is not learned");
	has_entry = user_has(&engine, "\xe3\x81\x8bk");
	check(!has_entry, "in-secret: okuri-ari absent from user dictionary");
	leaked = state_has_bytes(state, "\xe3\x81\x8b");
	check(!leaked, "in-secret: okuri-ari reading bytes wiped");
	leaked = state_has_bytes(state, "\xe3\x81\x8f");
	check(!leaked, "in-secret: okuri-ari okuri bytes wiped");
	leaked = state_has_bytes(state, "\xe6\x9b\xb8");
	check(!leaked, "in-secret: okuri-ari candidate bytes wiped");

	/* Destroys the engine and releases output. */
	engine.ops->destroy(&engine);
	free(out);
}

/*
 * Verifies that canceling a secret-field composition with C-g wipes state and
 * allows the next plain-field conversion to learn.
 */
static void
case_secret_cancel_then_plain(void)
{
	struct ime_engine engine;
	struct ime_output *out;
	struct skk_state *state;
	char user_path[TEST_PATH_MAX];
	bool opened;
	bool leaked;
	int differs;

	/* Allocates output and creates the engine. */
	out = malloc(sizeof(*out));
	check(out != NULL, "cancel: output memory");
	if (out == NULL)
		return;

	opened = open_engine(&engine, user_path, sizeof(user_path));
	check(opened, "cancel: engine created");
	if (!opened) {
		free(out);
		return;
	}

	/* Starts choosing in a password field, cancels twice with C-g, then converts in plain. */
	state = engine.state;
	engine.ops->content_type(&engine, 0U, IME_PURPOSE_PASSWORD);
	send_keys(&engine, "Kanji ", out);
	send_key(&engine, 0U, 'g', IME_MOD_CTRL, out);
	send_key(&engine, 0U, 'g', IME_MOD_CTRL, out);
	leaked = state_has_bytes(state, "\xe3\x81\x8b\xe3\x82\x93\xe3\x81\x98");
	check(!leaked, "cancel: reading wiped after C-g in secret field");
	engine.ops->content_type(&engine, 0U, 0U);
	send_keys(&engine, "Kanji \n", out);
	differs = strcmp(out->commit, "\xe6\xbc\xa2\xe5\xad\x97");
	check(differs == 0, "cancel: plain conversion commits after C-g");
	check(state->user_unsaved, "cancel: plain conversion learns after C-g");
	state->user_unsaved = false;

	/* Also checks C-g pressed after moving to a plain field. */
	engine.ops->content_type(&engine, 0U, IME_PURPOSE_PASSWORD);
	send_keys(&engine, "Himitu", out);
	engine.ops->content_type(&engine, 0U, 0U);
	send_key(&engine, 0U, 'g', IME_MOD_CTRL, out);
	leaked = state_has_bytes(state, "\xe3\x81\xb2\xe3\x81\xbf\xe3\x81\xa4");
	check(!leaked, "cancel: reading wiped after C-g in plain field");
	send_keys(&engine, "Nihon \n", out);
	check(state->user_unsaved, "cancel: next plain conversion learns after late C-g");

	/* Destroys the engine and releases output. */
	state->user_unsaved = false;
	engine.ops->destroy(&engine);
	free(out);
}

/*
 * Verifies both engine_reset paths: focus loss (commit=false) and engine
 * switch (commit=true), ensuring learning does not stay stale.
 */
static void
case_reset_paths(void)
{
	struct ime_engine engine;
	struct ime_output *out;
	struct skk_state *state;
	char user_path[TEST_PATH_MAX];
	bool opened;
	bool has_entry;
	bool leaked;
	int differs;

	/* Allocates output and creates the engine. */
	out = malloc(sizeof(*out));
	check(out != NULL, "reset: output memory");
	if (out == NULL)
		return;

	opened = open_engine(&engine, user_path, sizeof(user_path));
	check(opened, "reset: engine created");
	if (!opened) {
		free(out);
		return;
	}

	/* Path 1: focus lost after moving to plain drops composition and restores learning. */
	state = engine.state;
	engine.ops->content_type(&engine, 0U, IME_PURPOSE_PASSWORD);
	send_keys(&engine, "Kanji ", out);
	engine.ops->content_type(&engine, 0U, 0U);
	engine.ops->reset(&engine, false, out);
	check(!state->user_unsaved, "reset-drop: dropped secret composition is not learned");
	check(state->learning, "reset-drop: learning restored for plain field");
	leaked = state_has_bytes(state, "\xe3\x81\x8b\xe3\x82\x93\xe3\x81\x98");
	check(!leaked, "reset-drop: secret reading wiped");
	send_keys(&engine, "Nihon \n", out);
	check(state->user_unsaved, "reset-drop: subsequent plain conversion learns");
	state->user_unsaved = false;

	/* Path 2: focus lost while secret, then activated on plain field. */
	engine.ops->content_type(&engine, 0U, IME_PURPOSE_PASSWORD);
	send_keys(&engine, "Himitu ", out);
	engine.ops->reset(&engine, false, out);
	check(!state->learning, "reset-secret: learning stays off while field is secret");
	leaked = state_has_bytes(state, "\xe3\x81\xb2\xe3\x81\xbf\xe3\x81\xa4");
	check(!leaked, "reset-secret: secret reading wiped immediately on reset");
	engine.ops->content_type(&engine, 0U, 0U);
	check(state->learning, "reset-secret: learning restored on plain content_type");
	send_keys(&engine, "Nihon \n", out);
	check(state->user_unsaved, "reset-secret: plain conversion learns afterwards");
	state->user_unsaved = false;

	/* Path 3: engine switch (commit=true) commits without learning and restores learning. */
	engine.ops->content_type(&engine, 0U, IME_PURPOSE_PASSWORD);
	send_keys(&engine, "Kanji ", out);
	engine.ops->content_type(&engine, 0U, 0U);
	engine.ops->reset(&engine, true, out);
	differs = strcmp(out->commit, "\xe6\xbc\xa2\xe5\xad\x97");
	check(differs == 0, "reset-commit: engine switch still commits candidate");
	check(!state->user_unsaved, "reset-commit: committed secret candidate is not learned");
	has_entry = user_has(&engine, "\xe3\x81\x8b\xe3\x82\x93\xe3\x81\x98");
	check(!has_entry, "reset-commit: secret reading absent from user dictionary");
	check(state->learning, "reset-commit: learning restored after engine switch");
	leaked = state_has_bytes(state, "\xe3\x81\x8b\xe3\x82\x93\xe3\x81\x98");
	check(!leaked, "reset-commit: secret reading wiped after engine switch");
	send_keys(&engine, "Nihon \n", out);
	check(state->user_unsaved, "reset-commit: next plain conversion learns");

	/* Destroys the engine and releases output. */
	state->user_unsaved = false;
	engine.ops->destroy(&engine);
	free(out);
}

/*
 * Verifies pending romaji letters, implicit commit by typing the next word,
 * and emptying a secret reading with Backspace.
 */
static void
case_pending_implicit_backspace(void)
{
	struct ime_engine engine;
	struct ime_output *out;
	struct skk_state *state;
	char user_path[TEST_PATH_MAX];
	bool opened;
	bool has_entry;
	bool leaked;
	int differs;

	/* Allocates output and creates the engine. */
	out = malloc(sizeof(*out));
	check(out != NULL, "edge: output memory");
	if (out == NULL)
		return;

	opened = open_engine(&engine, user_path, sizeof(user_path));
	check(opened, "edge: engine created");
	if (!opened) {
		free(out);
		return;
	}

	/* Pending romaji letter keeps learning off until completed, then wipes romaji. */
	state = engine.state;
	engine.ops->content_type(&engine, 0U, IME_PURPOSE_PASSWORD);
	send_keys(&engine, "k", out);
	engine.ops->content_type(&engine, 0U, 0U);
	check(!state->learning, "edge-romaji: pending letter defers learning restore");
	send_keys(&engine, "a", out);
	check(state->learning, "edge-romaji: completing kana restores learning");
	leaked = state_has_bytes(state, "k");
	check(!leaked, "edge-romaji: pending letter wiped from romaji");

	/* Shifted romaji tail bytes left behind after Backspace are wiped on settle. */
	engine.ops->content_type(&engine, 0U, IME_PURPOSE_PASSWORD);
	send_keys(&engine, "shz", out);
	engine.ops->content_type(&engine, 0U, 0U);
	send_keys(&engine, "\b", out);
	check(state->learning, "edge-romaji-drop: Backspace restores learning");
	leaked = state_has_bytes(state, "z");
	check(!leaked, "edge-romaji-drop: tail byte wiped from romaji");

	/* Committing a secret candidate by typing the next plain word does not learn the secret one. */
	engine.ops->content_type(&engine, 0U, IME_PURPOSE_PASSWORD);
	send_keys(&engine, "Kanji ", out);
	engine.ops->content_type(&engine, 0U, 0U);
	send_keys(&engine, "N", out);
	differs = strcmp(out->commit, "\xe6\xbc\xa2\xe5\xad\x97");
	check(differs == 0, "edge-implicit: secret word commits on next key");
	send_keys(&engine, "ihon \n", out);
	differs = strcmp(out->commit, "\xe6\x97\xa5\xe6\x9c\xac");
	check(differs == 0, "edge-implicit: next word commits");
	has_entry = user_has(&engine, "\xe3\x81\x8b\xe3\x82\x93\xe3\x81\x98");
	check(!has_entry, "edge-implicit: secret word not learned on implicit commit");
	has_entry = user_has(&engine, "\xe3\x81\xab\xe3\x81\xbb\xe3\x82\x93");
	check(has_entry, "edge-implicit: next plain word is learned");
	leaked = state_has_bytes(state, "\xe3\x81\x8b\xe3\x82\x93\xe3\x81\x98");
	check(!leaked, "edge-implicit: secret reading bytes wiped");
	state->user_unsaved = false;

	/* Emptying a secret reading with Backspace after moving to plain wipes and restores learning. */
	engine.ops->content_type(&engine, 0U, IME_PURPOSE_PASSWORD);
	send_keys(&engine, "Ka", out);
	engine.ops->content_type(&engine, 0U, 0U);
	send_keys(&engine, "\b", out);
	check(state->learning, "edge-bs: learning restored after Backspace empties reading");
	leaked = state_has_bytes(state, "\xe3\x81\x8b");
	check(!leaked, "edge-bs: secret kana wiped after Backspace");
	send_keys(&engine, "Himitu \n", out);
	check(state->user_unsaved, "edge-bs: plain conversion learns after Backspace");

	/* Destroys the engine and releases output. */
	state->user_unsaved = false;
	engine.ops->destroy(&engine);
	free(out);
}

/*
 * Verifies that saving and destroying after secret-then-plain commits does not
 * create a user dictionary file on disk.
 */
static void
case_disk_persistence(void)
{
	struct ime_engine engine;
	struct ime_output *out;
	struct stat st;
	char user_path[TEST_PATH_MAX];
	bool opened;
	int status;

	/* Allocates output and creates the engine. */
	out = malloc(sizeof(*out));
	check(out != NULL, "disk: output memory");
	if (out == NULL)
		return;

	opened = open_engine(&engine, user_path, sizeof(user_path));
	check(opened, "disk: engine created");
	if (!opened) {
		free(out);
		return;
	}

	/* Performs all three secret-then-plain flows, saves, and closes. */
	engine.ops->content_type(&engine, 0U, IME_PURPOSE_PASSWORD);
	send_keys(&engine, "Kanji ", out);
	engine.ops->content_type(&engine, 0U, 0U);
	send_keys(&engine, "\n", out);

	engine.ops->content_type(&engine, 0U, IME_PURPOSE_PASSWORD);
	send_keys(&engine, "Himitu", out);
	engine.ops->content_type(&engine, 0U, 0U);
	send_keys(&engine, " \n", out);

	engine.ops->content_type(&engine, 0U, IME_PURPOSE_PASSWORD);
	send_keys(&engine, "Mikuru ", out);
	engine.ops->content_type(&engine, 0U, 0U);
	send_keys(&engine, "Himitu \n\n", out);

	engine.ops->save(&engine);
	engine.ops->destroy(&engine);

	/* Verifies that no user dictionary file was created on disk. */
	status = stat(user_path, &st);
	check(status != 0 && errno == ENOENT, "disk: no user dictionary written for secret commits");

	/* Releases output. */
	free(out);
}
