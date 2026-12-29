/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the notes of a learned SKK candidate ("word;note"): the note
 * is neither shown nor put into the text, the word is learned as the entry
 * holds it, and the file keeps the lines and their notes.
 *
 *   sh tests/ime-annotation-host-test.sh
 */

#include "skk.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Path buffer length for temporary test dictionaries. */
#define TEST_PATH_MAX		1024U

/* The reading "kanji" in hiragana, and the words of the two dictionaries. */
#define YOMI			"\xe3\x81\x8b\xe3\x82\x93\xe3\x81\x98"
#define KANJI_FEELING		"\xe6\x84\x9f\xe3\x81\x98"
#define KANJI_LETTERS		"\xe6\xbc\xa2\xe5\xad\x97"
#define KANJI_MANAGER		"\xe5\xb9\xb9\xe4\xba\x8b"
#define KANJI_NEW		"\xe6\x96\xb0"
#define OKURI_UTSU		"\xe6\x89\x93"
#define KANA_UTSU_END		"\xe3\x81\xa4"
#define MARK_CHOOSING		"\xe2\x96\xbc"
#define MARK_REGISTER		"[\xe7\x99\xbb\xe9\x8c\xb2]"

/* The learned file: notes, a note without a word, and the same word twice. */
static const char test_user_body[] =
	YOMI " /" KANJI_FEELING ";feeling/" KANJI_LETTERS ";kanji/;only note/" KANJI_FEELING ";again/\n"
	"\xe3\x81\x86t /" OKURI_UTSU ";hit/\n";

/* The system dictionary. */
static const char test_dict_body[] =
	";; test dictionary\n"
	YOMI " /" KANJI_LETTERS ";letters/" KANJI_MANAGER "/\n";

static const char *test_workdir;
static unsigned test_checks;
static unsigned test_failures;

static void check(int condition, const char *what);
static int write_text_file(const char *path, const char *body);
static void send_keys(struct ime_engine *engine, const char *keys, struct ime_output *out);
static void check_candidates(struct ime_engine *engine, const char *const *order, size_t count, const char *what);
static int shows(const struct ime_output *out, const char *word);

/*
 * Runs the scenarios in order against one engine.
 */
int
main(
	int argc,
	char **argv)
{
	static struct ime_output out;
	static const char *const first_order[] = {
		KANJI_LETTERS ";kanji", KANJI_FEELING ";feeling", ";only note", KANJI_FEELING ";again",
	};
	static const char *const second_order[] = {
		KANJI_MANAGER, KANJI_LETTERS ";kanji", KANJI_FEELING ";feeling", ";only note", KANJI_FEELING ";again",
	};
	static const char *const okuri_order[] = { OKURI_UTSU ";hit" };
	struct ime_engine engine;
	struct skk_config config;
	struct skk_state *state;
	struct ja_user user;
	const struct ja_user_entry *entry;
	char dict_path[TEST_PATH_MAX];
	char user_path[TEST_PATH_MAX];
	char file[1024];
	FILE *stream;
	size_t got;
	int written;
	int error;
	int found;

	/* Requires a working directory for the temporary dictionary files. */
	if (argc < 2 || argv[1][0] == '\0') {
		fprintf(stderr, "usage: %s WORKDIR\n", argv[0]);
		return 2;
	}
	test_workdir = argv[1];

	/* The two dictionaries. */
	written = snprintf(dict_path, sizeof(dict_path), "%s/system.skk", test_workdir);
	if (written <= 0 || (size_t)written >= sizeof(dict_path))
		return 2;
	written = snprintf(user_path, sizeof(user_path), "%s/user.skk", test_workdir);
	if (written <= 0 || (size_t)written >= sizeof(user_path))
		return 2;
	error = write_text_file(dict_path, test_dict_body);
	if (error != 0)
		return 2;
	error = write_text_file(user_path, test_user_body);
	if (error != 0)
		return 2;
	memset(&config, 0, sizeof(config));
	config.dictionaries[0] = dict_path;
	config.user_dictionary = user_path;
	error = skk_engine_create(&engine, &config);
	if (error != 0)
		return 2;
	state = engine.state;

	/* The candidates are the words alone, each once; the fourth Space registers. */
	send_keys(&engine, "Kanji ", &out);
	found = shows(&out, KANJI_FEELING);
	check(found, "first candidate without its note");
	send_keys(&engine, " ", &out);
	found = shows(&out, KANJI_LETTERS);
	check(found, "second candidate without its note");
	send_keys(&engine, " ", &out);
	found = shows(&out, KANJI_MANAGER);
	check(found, "third candidate, the note-only one left out");
	send_keys(&engine, " ", &out);
	check(strncmp(out.preedit, MARK_REGISTER, strlen(MARK_REGISTER)) == 0, "fourth Space registers");
	engine.ops->reset(&engine, false, &out);

	/* Choosing the second puts the word alone, and moves its line, note and all, to the front. */
	send_keys(&engine, "Kanji  \n", &out);
	check(strcmp(out.commit, KANJI_LETTERS) == 0, "the word alone is committed");
	check_candidates(&engine, first_order, 4U, "the chosen line moves to the front");

	/* A word from the system dictionary is added in front. */
	send_keys(&engine, "Kanji   \n", &out);
	check(strcmp(out.commit, KANJI_MANAGER) == 0, "the system dictionary's word is committed");
	check_candidates(&engine, second_order, 5U, "a new word is added in front");

	/* A reading with okurigana learns the entry as it is held. */
	send_keys(&engine, "UTu", &out);
	check(strcmp(out.preedit, MARK_CHOOSING OKURI_UTSU KANA_UTSU_END) == 0, "okurigana: the candidate without its note");
	send_keys(&engine, "\n", &out);
	check(strcmp(out.commit, OKURI_UTSU KANA_UTSU_END) == 0, "okurigana: committed without the note");
	entry = ja_user_find(&state->user, "\xe3\x81\x86t", strlen("\xe3\x81\x86t"));
	check(entry != NULL && entry->candidate_count == 1U && strcmp(entry->candidates[0], okuri_order[0]) == 0, "okurigana: the one line stays");

	/* A password field teaches nothing. */
	engine.ops->content_type(&engine, 0U, IME_PURPOSE_PASSWORD);
	send_keys(&engine, "Kanji  \n", &out);
	check(out.commit_length != 0U, "password: the word is committed");
	check_candidates(&engine, second_order, 5U, "password: nothing is learned");
	engine.ops->content_type(&engine, 0U, 0U);
	engine.ops->destroy(&engine);

	/* The file keeps the lines and their notes. */
	memset(file, 0, sizeof(file));
	stream = fopen(user_path, "rb");
	got = 0U;
	if (stream != NULL) {
		got = fread(file, 1, sizeof(file) - 1U, stream);
		(void)fclose(stream);
	}
	check(got != 0U, "the file is read");
	check(strstr(file, KANJI_LETTERS ";kanji") != NULL, "the file keeps the kanji note");
	check(strstr(file, KANJI_FEELING ";feeling") != NULL, "the file keeps the feeling note");
	check(strstr(file, ";only note") != NULL, "the file keeps the note without a word");

	/* A note is only accepted on a candidate the entry already holds. */
	error = ja_user_open(&user, user_path);
	check(error == 0, "the file opens again");
	if (error == 0) {
		error = ja_user_learn(&user, YOMI, strlen(YOMI), KANJI_NEW ";x", NULL);
		check(error == EINVAL, "a new candidate with a note is refused");
		error = ja_user_learn(&user, YOMI, strlen(YOMI), KANJI_LETTERS ";kanji", NULL);
		check(error == 0, "a held candidate with a note is accepted");
		ja_user_free(&user);
	}

	/* Reports the summary and exits with failure if any check failed. */
	fprintf(stderr, "ime-annotation host test: %u checks, %u failures\n", test_checks, test_failures);
	if (test_failures != 0U)
		return 1;

	/* Succeeded: every check passed. */
	return 0;
}

/* Records one assertion result and prints a line on failure. */
static void
check(
	int condition,
	const char *what)
{
	test_checks++;
	if (!condition) {
		test_failures++;
		fprintf(stderr, "FAIL %s\n", what);
	}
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

/* Types ASCII keys: space, newline for Enter, anything else a letter. */
static void
send_keys(
	struct ime_engine *engine,
	const char *keys,
	struct ime_output *out)
{
	struct ime_key key;
	size_t i;
	unsigned char ch;

	for (i = 0; keys[i] != '\0'; i++) {
		ch = (unsigned char)keys[i];
		memset(&key, 0, sizeof(key));
		if (ch == ' ') {
			key.code = IME_KEY_SPACE;
			key.character = ' ';
		} else if (ch == '\n') {
			key.code = IME_KEY_ENTER;
		} else {
			key.character = ch;
		}
		engine->ops->key(engine, &key, out);
	}
}

/* Checks the reading's learned candidates, in order. */
static void
check_candidates(
	struct ime_engine *engine,
	const char *const *order,
	size_t count,
	const char *what)
{
	const struct skk_state *state;
	const struct ja_user_entry *entry;
	size_t i;
	int same;

	state = engine->state;
	entry = ja_user_find(&state->user, YOMI, strlen(YOMI));
	same = entry != NULL && entry->candidate_count == count;
	for (i = 0; same && i < count; i++) {
		if (strcmp(entry->candidates[i], order[i]) != 0)
			same = 0;
	}
	check(same, what);
}

/* Whether the composition shows exactly a candidate being chosen. */
static int
shows(
	const struct ime_output *out,
	const char *word)
{
	char expected[64];

	snprintf(expected, sizeof(expected), "%s%s", MARK_CHOOSING, word);
	return strcmp(out->preedit, expected) == 0;
}
