/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What Settings' search finds in English and in another language, with the
 * matching cut out of search.c and a small catalog in place of the
 * desktop's.
 */

#include <ctype.h>
#include <stdio.h>
#include <string.h>

/* The languages of the test's catalog. */
#define LANGUAGE_ENGLISH	0
#define LANGUAGE_JAPANESE	1
#define LANGUAGE_FRENCH		2

static const char *kl_tr(const char *english);

#include "settings-search.inc"

/* One text of the catalog in each language. */
struct catalog_entry {
	const char *english;
	const char *japanese;
	const char *french;
};

/* One query, and whether it finds the wallpaper's page. */
struct search_case {
	int language;
	const char *query;
	int found;
};

/* The language kl_tr answers in. */
static int language;

/* The texts the page has. */
static const struct catalog_entry catalog[] = {
	{ "Wallpaper", "壁紙", "Fond d'écran" },
	{ "The picture behind your windows.", "ウインドウの後ろの画像。", "L'image derrière vos fenêtres." }
};

/* The queries. */
static const struct search_case cases[] = {
	{ LANGUAGE_ENGLISH, "wall", 1 },
	{ LANGUAGE_ENGLISH, "WALL desk", 1 },
	{ LANGUAGE_ENGLISH, "paper", 0 },
	{ LANGUAGE_ENGLISH, "behind", 0 },
	{ LANGUAGE_ENGLISH, "壁紙", 0 },
	{ LANGUAGE_JAPANESE, "壁紙", 1 },
	{ LANGUAGE_JAPANESE, "紙", 1 },
	{ LANGUAGE_JAPANESE, "画像", 1 },
	{ LANGUAGE_JAPANESE, "壁紙 画像", 1 },
	{ LANGUAGE_JAPANESE, "wallpaper", 1 },
	{ LANGUAGE_JAPANESE, "壁紙 音", 0 },
	{ LANGUAGE_FRENCH, "fond", 1 },
	{ LANGUAGE_FRENCH, "Fond image", 1 },
	{ LANGUAGE_FRENCH, "ond", 0 },
	{ LANGUAGE_FRENCH, "souris", 0 }
};

/*
 * Runs the queries.
 */
int
main(void)
{
	struct search_words words;
	size_t index;
	int found;
	int failed;

	/* Each query in its language. */
	failed = 0;
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		language = cases[index].language;
		search_split(cases[index].query, &words);
		found = search_matches(&words, "Wallpaper", "wallpaper background picture desktop", "The picture behind your windows.");
		if (found != cases[index].found) {
			printf("language=%d query=\"%s\" found=%d\n", language, cases[index].query, found);
			failed = 1;
		}
	}

	/* A setting has no summary. */
	language = LANGUAGE_JAPANESE;
	search_split("画像", &words);
	found = search_matches(&words, "Wallpaper", "background", NULL);
	if (found != 0)
		failed = 1;

	/* The last line the test's caller reads. */
	if (failed != 0) {
		printf("settings-search-host-test: FAIL\n");
		return 1;
	}

	/* Succeeded: every query found what it should. */
	printf("settings-search-host-test: PASS\n");
	return 0;
}

/* The catalog's text in the language, or the English itself. */
static const char *
kl_tr(
	const char *english)
{
	size_t index;
	int differs;

	/* English has no catalog. */
	if (language == LANGUAGE_ENGLISH)
		return english;

	/* The text's entry. */
	for (index = 0; index < sizeof(catalog) / sizeof(catalog[0]); index++) {
		differs = strcmp(catalog[index].english, english);
		if (differs != 0)
			continue;
		if (language == LANGUAGE_JAPANESE)
			return catalog[index].japanese;
		return catalog[index].french;
	}

	/* None. */
	return english;
}
