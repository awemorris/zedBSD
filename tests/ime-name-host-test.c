/*
 * zedBSD
 * Copyright (C) 2027 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of names that end with 野 against an everyday word with the
 * particle の after it: 中野です and 中のです are read alike.  The words, and
 * the costs that decide which of the two is written, are those of
 * tests/ime-name-model.txt; the runner builds the table and the dictionaries
 * in the working directory.
 */

#include "ja.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Path buffer length for the files of the working directory, and room for one conversion. */
#define TEST_PATH_MAX		1024U
#define TEST_TEXT_MAX		256U

/* One case: what is typed, and the clauses it is converted to with a bar between them. */
struct name_case {
	const char *letters;
	const char *expected;
};

static struct ja_core test_core;
static unsigned test_failures;

static const struct name_case test_cases[] = {
	/* The table reads a name, and a word that belongs to it follows. */
	{ "nakanodesu", "中野です" },
	{ "nakanosann", "中野さん" },

	/* The table reads the particle. */
	{ "nakanohou", "中の|方" },

	/* Nothing after the name tells it: the everyday word stays. */
	{ "nakano", "中の" },

	/* A longer word of the dictionary keeps its の, though the table reads 日野 in it. */
	{ "hahanohahanohinodesu", "母の|母の日のです" },
};

static void convert_case(const struct name_case *example);

/*
 * Converts each case with the table and the dictionaries of the
 * working directory; the exit status is 0 when all of them passed.
 */
int
main(
	int argc,
	char **argv)
{
	static char dictionary[TEST_PATH_MAX];
	static char supplement[TEST_PATH_MAX];
	static char table[TEST_PATH_MAX];
	static char user[TEST_PATH_MAX];
	struct ja_config config;
	size_t index;
	int error;

	if (argc != 2) {
		fprintf(stderr, "usage: %s WORKDIR\n", argv[0]);
		return EXIT_FAILURE;
	}

	/* The files the runner made; the user dictionary does not exist. */
	(void)snprintf(dictionary, sizeof(dictionary), "%s/dict.skk", argv[1]);
	(void)snprintf(supplement, sizeof(supplement), "%s/supplement.skk", argv[1]);
	(void)snprintf(table, sizeof(table), "%s/table.model", argv[1]);
	(void)snprintf(user, sizeof(user), "%s/user.dict", argv[1]);
	memset(&config, 0, sizeof(config));
	config.system_dictionary = dictionary;
	config.supplement_dictionary = supplement;
	config.model = table;
	config.user_dictionary = user;

	error = ja_core_open(&test_core, &config);
	if (error != 0 || test_core.convert == NULL) {
		fprintf(stderr, "the engine does not open: %d, table %d\n", error, test_core.model_error);
		return EXIT_FAILURE;
	}
	ja_core_set_learning(&test_core, false);

	for (index = 0; index < sizeof(test_cases) / sizeof(test_cases[0]); index++)
		convert_case(&test_cases[index]);

	/* Failed: some case has another conversion. */
	if (test_failures != 0U)
		return EXIT_FAILURE;

	/* Succeeded: every case is as expected. */
	return EXIT_SUCCESS;
}

/* Types the letters of a case, converts them and compares the first candidates. */
static void
convert_case(
	const struct name_case *example)
{
	char text[TEST_TEXT_MAX];
	const struct ja_segment *segment;
	const char *letter;
	size_t index;
	size_t length;

	ja_core_clear(&test_core);
	for (letter = example->letters; *letter != '\0'; letter++)
		(void)ja_core_type(&test_core, *letter);
	(void)ja_core_convert(&test_core);

	/* The clauses, a bar between them. */
	text[0] = '\0';
	length = 0;
	for (index = 0; index < test_core.segment_count && length < sizeof(text); index++) {
		segment = &test_core.segments[index];
		length += (size_t)snprintf(text + length, sizeof(text) - length, "%s%s", index == 0U ? "" : "|",
					   segment->candidates[segment->selected]);
	}

	if (strcmp(text, example->expected) == 0) {
		printf("ok %s\n", example->letters);
	} else {
		printf("FAIL %s: %s, not %s\n", example->letters, text, example->expected);
		test_failures++;
	}
}
