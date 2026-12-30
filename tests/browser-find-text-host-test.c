/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the folding and matching of find in a page
 * (page/find-text.h): the cases of browser-find-text-cases.tsv read a few
 * units and keys at a time, the cap on the places kept, a long run of one
 * letter, empty texts and words, and the order of the folding table.
 */

#include "page/find-text.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The most bytes one line of the cases has. */
#define LINE_MAX_BYTES		1024

/* The most units a text or words of a case have. */
#define TEXT_MAX_UNITS		256

/* The most bytes the places of one case are written in. */
#define RESULT_MAX_BYTES	512

/* How many times "ab" is repeated for the cap. */
#define CAP_PAIRS		500000U

/* How long the text of one letter is, and how long the words looked for in it are before their last letter. */
#define RUN_LENGTH		1000000U
#define RUN_WORDS		200U

/* The most seconds the long run of one letter may take to fold and match. */
#define RUN_SECONDS		2.0

/* A count no step or unit limit reaches. */
#define ALL			((size_t)1 << 30)

/* How many checks failed, counted by check(). */
static unsigned failures;

static void check(int passed, const char *what);
static size_t unescape(const char *field, uint16_t *units, size_t room);
static void search(const uint16_t *text, uint32_t length, const uint16_t *words, uint32_t words_length, unsigned flags, size_t units,
    size_t steps, struct wb_vector *places, int *capped);
static void run_cases(const char *path);
static void run_cap(void);
static void run_long(void);
static void run_empty(void);
static void run_table(void);

/* Runs every check against the cases file named by the first argument. */
int
main(
	int argc,
	char **argv)
{
	/* The cases file is the only argument. */
	if (argc != 2) {
		fprintf(stderr, "usage: browser-find-text-host-test CASES\n");
		return 2;
	}

	/* The checks. */
	run_cases(argv[1]);
	run_cap();
	run_long();
	run_empty();
	run_table();

	/* What failed, if anything did. */
	if (failures != 0) {
		printf("%u checks failed\n", failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	return 0;
}

/* Counts and reports a check that did not pass. */
static void
check(
	int passed,
	const char *what)
{
	/* A passed check is silent. */
	if (passed)
		return;

	/* A failed one is named. */
	printf("FAIL: %s\n", what);
	failures++;
}

/* Turns a field of the cases file, with its \uXXXX, \n and \t, into UTF-16 units. */
static size_t
unescape(
	const char *field,
	uint16_t *units,
	size_t room)
{
	size_t count;
	unsigned value;
	char hex[5];

	/* One unit at a time: an escape or an ASCII byte. */
	count = 0;
	while (*field != '\0' && count < room) {
		if (field[0] == '\\' && field[1] == 'u') {
			memcpy(hex, field + 2, 4);
			hex[4] = '\0';
			value = (unsigned)strtoul(hex, NULL, 16);
			field += 6;
		} else if (field[0] == '\\' && field[1] == 'n') {
			value = '\n';
			field += 2;
		} else if (field[0] == '\\' && field[1] == 't') {
			value = '\t';
			field += 2;
		} else {
			value = (unsigned char)*field;
			field++;
		}
		units[count] = (uint16_t)value;
		count++;
	}

	/* The units written. */
	return count;
}

/* Folds a text and words and finds the words, `units` units and `steps` keys at a time. */
static void
search(
	const uint16_t *text,
	uint32_t length,
	const uint16_t *words,
	uint32_t words_length,
	unsigned flags,
	size_t units,
	size_t steps,
	struct wb_vector *places,
	int *capped)
{
	struct find_folding folding;
	struct find_keys keys;
	struct find_words looked;
	struct find_matching matching;
	int done;
	int error;

	/* Fold the text, a part at a time. */
	memset(&keys, 0, sizeof(keys));
	find_text_begin(&folding, text, length, flags);
	done = 0;
	error = 0;
	while (!done && error == 0)
		error = find_text_fold(&folding, &keys, (uint32_t)units, &done);
	check(error == 0, "fold");

	/* Make the words. */
	error = find_words_make(&looked, words, words_length, flags);
	check(error == 0, "words");

	/* Match a part at a time until the end of the keys or the cap. */
	memset(&matching, 0, sizeof(matching));
	while (matching.at < keys.count && matching.capped == 0 && error == 0)
		error = find_text_match(&matching, &keys, &looked, steps, places);
	check(error == 0, "match");

	/* Whether the cap stopped it. */
	*capped = matching.capped;
	find_words_release(&looked);
	find_keys_release(&keys);
}

/* Runs the cases of the file, each a part of one, of seven and all at a time. */
static void
run_cases(
	const char *path)
{
	static const size_t parts[3] = { 1, 7, ALL };
	FILE *stream;
	char line[LINE_MAX_BYTES];
	char result[RESULT_MAX_BYTES];
	char one[64];
	char *fields[4];
	uint16_t text[TEXT_MAX_UNITS];
	uint16_t words[TEXT_MAX_UNITS];
	struct wb_vector places;
	const struct find_place *place;
	size_t length;
	size_t words_length;
	size_t i;
	size_t j;
	size_t number;
	unsigned cases;
	int capped;
	char *tab;

	/* The file. */
	stream = fopen(path, "r");
	if (stream == NULL) {
		check(0, "cannot open the cases");
		return;
	}

	/* One line at a time: text, words, flags and the places expected. */
	cases = 0;
	number = 0;
	while (fgets(line, sizeof(line), stream) != NULL) {
		number++;
		line[strcspn(line, "\n")] = '\0';
		if (line[0] == '#' || line[0] == '\0')
			continue;

		/* Split the four fields at the tabs. */
		fields[0] = line;
		for (i = 1; i < 4; i++) {
			tab = strchr(fields[i - 1], '\t');
			if (tab == NULL)
				break;
			*tab = '\0';
			fields[i] = tab + 1;
		}
		if (i != 4) {
			check(0, "a line without four fields");
			continue;
		}
		cases++;
		length = unescape(fields[0], text, TEXT_MAX_UNITS);
		words_length = unescape(fields[1], words, TEXT_MAX_UNITS);

		/* The same places a part at a time and at once. */
		for (i = 0; i < 3; i++) {
			wb_vector_init(&places, sizeof(struct find_place));
			search(text, (uint32_t)length, words, (uint32_t)words_length, (unsigned)strtoul(fields[2], NULL, 10), parts[i], parts[i],
			    &places, &capped);
			result[0] = '\0';
			for (j = 0; j < places.count; j++) {
				place = wb_vector_at(&places, j);
				snprintf(one, sizeof(one), "%s%u-%u", j == 0 ? "" : " ", place->from, place->to);
				strncat(result, one, sizeof(result) - strlen(result) - 1);
			}
			if (places.count == 0)
				strcpy(result, "-");
			if (strcmp(result, fields[3]) != 0) {
				printf("line %zu (part %zu): got %s, expected %s\n", number, parts[i], result, fields[3]);
				check(0, "case");
			}
			wb_vector_release(&places);
		}
	}
	fclose(stream);
	printf("%u cases\n", cases);
}

/* Checks that the places stop at the cap. */
static void
run_cap(void)
{
	static const uint16_t words[2] = { 'a', 'b' };
	uint16_t *text;
	struct wb_vector places;
	size_t i;
	int capped;

	/* A text of pairs. */
	text = malloc(CAP_PAIRS * 2U * sizeof(*text));
	if (text == NULL) {
		check(0, "memory");
		return;
	}
	for (i = 0; i < CAP_PAIRS; i++) {
		text[2 * i] = 'a';
		text[2 * i + 1] = 'b';
	}

	/* Every pair is a place, and only the cap's number are kept. */
	wb_vector_init(&places, sizeof(struct find_place));
	search(text, CAP_PAIRS * 2U, words, 2, 0, ALL, ALL, &places, &capped);
	check(places.count == FIND_TEXT_PLACES_MAX, "the cap's count");
	check(capped == 1, "capped");
	printf("cap: %zu places, capped %d\n", places.count, capped);
	wb_vector_release(&places);
	free(text);
}

/* Checks that a long run of one letter that nearly matches everywhere takes time in proportion to it. */
static void
run_long(void)
{
	uint16_t *text;
	uint16_t words[RUN_WORDS + 1U];
	struct wb_vector places;
	struct timespec start;
	struct timespec end;
	double seconds;
	size_t i;
	int capped;

	/* The text and the words. */
	text = malloc(RUN_LENGTH * sizeof(*text));
	if (text == NULL) {
		check(0, "memory");
		return;
	}
	for (i = 0; i < RUN_LENGTH; i++)
		text[i] = 'a';
	for (i = 0; i < RUN_WORDS; i++)
		words[i] = 'a';
	words[RUN_WORDS] = 'b';

	/* Fold and match, timed. */
	wb_vector_init(&places, sizeof(struct find_place));
	clock_gettime(CLOCK_MONOTONIC, &start);
	search(text, RUN_LENGTH, words, RUN_WORDS + 1U, 0, ALL, ALL, &places, &capped);
	clock_gettime(CLOCK_MONOTONIC, &end);
	seconds = (double)(end.tv_sec - start.tv_sec) + (double)(end.tv_nsec - start.tv_nsec) / 1e9;
	check(places.count == 0, "no place in the run");
	check(seconds < RUN_SECONDS, "the run's time");
	printf("long run: %.3f s\n", seconds);
	wb_vector_release(&places);
	free(text);
}

/* Checks empty texts, empty words and words of only what cannot be seen. */
static void
run_empty(void)
{
	static const uint16_t unseen[1] = { 0x200b };
	static const uint16_t text[2] = { 'a', 'b' };
	struct wb_vector places;
	int capped;

	/* An empty text. */
	wb_vector_init(&places, sizeof(struct find_place));
	search(NULL, 0, text, 2, 0, ALL, ALL, &places, &capped);
	check(places.count == 0, "empty text");

	/* Empty words. */
	search(text, 2, NULL, 0, 0, ALL, ALL, &places, &capped);
	check(places.count == 0, "empty words");

	/* Words of a zero width space only. */
	search(text, 2, unseen, 1, 0, ALL, ALL, &places, &capped);
	check(places.count == 0, "words that cannot be seen");
	wb_vector_release(&places);
}

/* Checks that the folding table is in order of what it folds, with none twice. */
static void
run_table(void)
{
	size_t i;

	/* Each row's character after the last. */
	for (i = 1; i < find_fold_table_count; i++) {
		if (find_fold_table[i].from <= find_fold_table[i - 1].from) {
			check(0, "the table's order");
			return;
		}
	}
	printf("table: %zu rows in order\n", find_fold_table_count);
}
