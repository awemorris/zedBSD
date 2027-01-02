/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test that the search of Settings speaks the user's language: the line
 * under "Search Results" for none, one and more results, and the name of
 * every page and setting it lists, in each language's catalog; and that the
 * page of the cloud accounts is found by its name and by its former one.
 *
 * Run by tests/settings-search-words-host-test.sh from the top of the tree,
 * which has the page header's drawing go through this file.
 */

#include "settings.h"

#include <keiland/keiland.h>

#include <stdio.h>
#include <string.h>

/* The catalogs' directory, from the top of the tree. */
#define TEST_CATALOGS		"userland/desktop/locale"

/* The window drawn into. */
#define TEST_WIDTH		800
#define TEST_HEIGHT		600

/* What a query's line says in a language. */
struct test_line {
	const char *language;
	const char *none;
	const char *one;
	const char *more;
};

/* The lines of a query that finds nothing, one that finds a setting, and one that finds two pages and two settings. */
static const struct test_line test_lines[] = {
	{ "en", "Nothing matches \"zzzz\".", "1 result for \"netmask\".", "4 results for \"acceleration\"." },
	{ "ja", "「zzzz」に一致する項目はありません。", "「netmask」の検索結果: 1 件", "「acceleration」の検索結果: 4 件" },
	{ "de", "Keine Treffer für „zzzz“.", "1 Treffer für „netmask“.", "4 Treffer für „acceleration“." },
	{ "fr", "Aucun résultat pour \"zzzz\".", "1 résultat pour \"netmask\".", "4 résultats pour \"acceleration\"." },
	{ "es", "Nada coincide con \"zzzz\".", "1 resultado para \"netmask\".", "4 resultados para \"acceleration\"." },
	{ "zh", "没有与“zzzz”匹配的结果。", "“netmask”的搜索结果：1 项", "“acceleration”的搜索结果：4 项" }
};

/* A query in a language that must find the page of the cloud accounts. */
struct test_cloud {
	const char *language;
	const char *query;
};

/* The page's name and the former name of it, in each language. */
static const struct test_cloud test_clouds[] = {
	{ "en", "cloud" },
	{ "en", "online accounts" },
	{ "ja", "クラウド" },
	{ "ja", "外部アカウント" },
	{ "de", "online-accounts" },
	{ "fr", "comptes en ligne" },
	{ "es", "cuentas en línea" },
	{ "zh", "在线账户" }
};

/* Application state, its font, the window's pixels, the last header's line, and check counters. */
static struct se_app test_app;
static struct kl_text test_text;
static uint32_t test_pixels[TEST_WIDTH * TEST_HEIGHT];
static char test_summary[512];
static unsigned test_checks;
static unsigned test_failures;

int __real_kl_header(const struct kl_style *style, int x, int y, int width, const char *title, const char *summary);
int __wrap_kl_header(const struct kl_style *style, int x, int y, int width, const char *title, const char *summary);
static void check(int passed, const char *what);
static void case_line(const char *language, const char *query, unsigned count, const char *line);
static void case_names(const char *language);
static void case_cloud(const char *language);

/*
 * Runs the checks of the search's words.
 */
int
main(void)
{
	size_t index;
	int error;
	int other;

	/* The font and Settings' state, without a display server. */
	error = kl_text_open(&test_text, "userland/desktop/fonts/mahora/Mahora-Regular.ttf", NULL);
	check(error == 0, "the font opens");
	if (error != 0)
		return 1;
	se_ui_init(&test_app, &test_text, SE_PAGE_HOME);

	/* The page of the cloud accounts has its short name. */
	other = strcmp(se_pages[SE_PAGE_CLOUD].name, "Cloud");
	check(other == 0, "the page is named Cloud");

	/* Each language: the line of none, one and more results, and the names listed. */
	for (index = 0; index < sizeof(test_lines) / sizeof(test_lines[0]); index++) {
		error = kl_tr_open_directory(TEST_CATALOGS, "settings", test_lines[index].language);
		check(error == 0 || index == 0U, "the catalog opens");
		case_line(test_lines[index].language, "zzzz", 0U, test_lines[index].none);
		case_line(test_lines[index].language, "netmask", 1U, test_lines[index].one);
		case_line(test_lines[index].language, "acceleration", 4U, test_lines[index].more);
		if (index != 0U)
			case_names(test_lines[index].language);
		case_cloud(test_lines[index].language);
		kl_tr_close();
	}

	/* Reports the summary and exit status. */
	printf("%u checks, %u failures\n", test_checks, test_failures);
	if (test_failures != 0U) {
		printf("settings-search-words-host-test: FAIL\n");
		return 1;
	}

	/* Succeeded: all checks passed. */
	printf("settings-search-words-host-test: PASS\n");
	return 0;
}

/* The page header's drawing, whose line is kept. */
int
__wrap_kl_header(
	const struct kl_style *style,
	int x,
	int y,
	int width,
	const char *title,
	const char *summary)
{
	int bottom;

	(void)snprintf(test_summary, sizeof(test_summary), "%s", summary);
	bottom = __real_kl_header(style, x, y, width, title, summary);
	return bottom;
}

/* Counts a check and prints a failure line when it does not hold. */
static void
check(
	int passed,
	const char *what)
{
	test_checks++;

	/* Records a failed assertion. */
	if (!passed) {
		test_failures++;
		printf("FAIL %s\n", what);
	}
}

/* Searches for a query and checks how many things it finds and the line drawn. */
static void
case_line(
	const char *language,
	const char *query,
	unsigned count,
	const char *line)
{
	struct kl_canvas canvas;
	int error;
	int same;
	char what[1200];

	/* The results drawn. */
	error = kl_canvas_init(&canvas, test_pixels, TEST_WIDTH, TEST_WIDTH, TEST_HEIGHT);
	check(error == 0, "the canvas is made");
	se_search_set(&test_app, query);
	(void)se_search_draw(&test_app, &canvas, 20, 20, TEST_WIDTH - 40);

	/* How many, and the line. */
	(void)snprintf(what, sizeof(what), "%s: \"%s\" finds %u", language, query, test_app.search.count);
	check(test_app.search.count == count, what);
	same = strcmp(test_summary, line);
	(void)snprintf(what, sizeof(what), "%s: the line is \"%s\", not \"%s\"", language, test_summary, line);
	check(same == 0, what);
	se_search_end(&test_app);
	kl_canvas_release(&canvas);
}

/* Lists everything a query of one letter finds, letter by letter: the catalog has each name. */
static void
case_names(
	const char *language)
{
	const char *name;
	const char *shown;
	unsigned index;
	char query[2];
	char what[256];

	/* Each letter. */
	query[1] = '\0';
	for (query[0] = 'a'; query[0] <= 'z'; query[0]++) {
		se_search_set(&test_app, query);

		/* Each result's name; a text the catalog lacks comes back itself. */
		for (index = 0U; index < test_app.search.count; index++) {
			name = test_app.search.results[index].setting;
			if (name == NULL)
				name = se_pages[test_app.search.results[index].page].name;
			shown = kl_tr(name);
			(void)snprintf(what, sizeof(what), "%s: \"%s\" is in the catalog", language, name);
			check(shown != name, what);
		}
	}
	se_search_end(&test_app);
}

/* Searches for each query of a language and checks the cloud accounts' page is among the results. */
static void
case_cloud(
	const char *language)
{
	size_t index;
	unsigned result;
	int found;
	int other;
	char what[256];

	/* Each query of the language. */
	for (index = 0; index < sizeof(test_clouds) / sizeof(test_clouds[0]); index++) {
		other = strcmp(test_clouds[index].language, language);
		if (other != 0)
			continue;
		se_search_set(&test_app, test_clouds[index].query);

		/* The page itself, not one of its settings. */
		found = 0;
		for (result = 0U; result < test_app.search.count; result++) {
			if (test_app.search.results[result].page == SE_PAGE_CLOUD &&
			    test_app.search.results[result].setting == NULL)
				found = 1;
		}
		(void)snprintf(what, sizeof(what), "%s: \"%s\" finds the cloud page", language, test_clouds[index].query);
		check(found, what);
		se_search_end(&test_app);
	}
}
