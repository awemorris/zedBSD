/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests of the words of libkeiland's own widgets (the file chooser and
 * the bar over a selection), which come from the shared catalog "keiland":
 * the chooser is drawn and its refusals are made, the strings it draws are
 * caught (kl_text_draw and kl_text_draw_fit are wrapped by the linker), and
 * they are compared with the catalog.  Every key of keiland.keys is checked
 * to keep its '%' conversions, in order, in all five catalogs.
 *
 *   keiland-words-host-test FONT FALLBACK WORK-FOLDER LOCALE-FOLDER
 */

#include <keiland/keiland.h>
#include "chooser.h"
#include "picker.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The window's size. */
#define TEST_WIDTH	700
#define TEST_HEIGHT	480

/* The strings one frame may draw, and each one's length. */
#define DRAWN_MAX	256
#define DRAWN_LENGTH	512

/* A catalog line's length and a conversion list's. */
#define LINE_LENGTH	2048
#define CONVERSIONS	64

/* The checks run and failed so far. */
static int test_count;
static int test_failed;

/* The strings the last frame drew. */
static char drawn[DRAWN_MAX][DRAWN_LENGTH];
static int drawn_count;

/* The text every frame draws with, and the tests' clock. */
static struct kl_text test_text;
static uint64_t test_now = 1000000U;

/* One frame's surface. */
struct surface {
	struct kl_ui *ui;
	struct kl_canvas canvas;
	struct kl_style style;
	uint32_t *pixels;
};

int __real_kl_text_draw(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, size_t length, unsigned pixels, int bold, kl_color color);
int __real_kl_text_draw_fit(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, unsigned pixels, int bold, int width, kl_color color);
int __wrap_kl_text_draw(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, size_t length, unsigned pixels, int bold, kl_color color);
int __wrap_kl_text_draw_fit(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, unsigned pixels, int bold, int width, kl_color color);

static void check(int condition, const char *what);
static void record(const char *string, size_t length);
static void check_drawn(const char *string);
static void check_part(const char *part);
static void surface_init(struct surface *surface);
static void surface_fini(struct surface *surface);
static void frame(struct keiui_chooser *chooser, struct surface *surface);
static void choose(struct keiui_chooser *chooser, struct surface *surface, unsigned mode, const char *folder);
static void test_english(const char *folder);
static void test_japanese(const char *folder, const char *empty, const char *locked, const char *locale);
static void test_bar(const char *locale);
static void test_picker(const char *locale);
static void test_catalogs(const char *keys, const char *locale);
static void conversions(const char *string, char *out, size_t size);
static void unescape(char *string);

/*
 * Runs the tests.
 */
int
main(
	int argc,
	char **argv)
{
	char home[1024];
	char folder[1100];
	char empty[1100];
	char locked[1100];
	char path[1200];
	char keys[1100];
	char real[1024];
	FILE *file;
	char *made;
	char *found;
	int error;

	/* The fonts, the test's folder and the catalogs. */
	if (argc != 5) {
		fprintf(stderr, "usage: keiland-words-host-test FONT FALLBACK WORK-FOLDER LOCALE-FOLDER\n");
		return 2;
	}

	/* The text every frame draws with. */
	error = kl_text_open(&test_text, argv[1], argv[2]);
	if (error != 0) {
		fprintf(stderr, "font %s: %s\n", argv[1], strerror(error));
		return 2;
	}

	/* A home with a folder of one file, an empty folder and one that cannot be read. */
	snprintf(home, sizeof(home), "%s/home-XXXXXX", argv[3]);
	made = mkdtemp(home);
	if (made == NULL) {
		perror("mkdtemp");
		return 2;
	}

	/* The real path, which the chooser shows. */
	found = realpath(home, real);
	if (found == NULL) {
		perror(home);
		return 2;
	}

	/* It is the home. */
	setenv("HOME", real, 1);
	unsetenv("XDG_DATA_HOME");
	unsetenv("XDG_CONFIG_HOME");
	snprintf(folder, sizeof(folder), "%s/list", real);
	snprintf(empty, sizeof(empty), "%s/empty", real);
	snprintf(locked, sizeof(locked), "%s/locked", real);
	mkdir(folder, 0755);
	mkdir(empty, 0755);
	mkdir(locked, 0755);
	snprintf(path, sizeof(path), "%s/a.txt", folder);
	file = fopen(path, "w");
	if (file == NULL) {
		perror(path);
		return 2;
	}

	/* A few bytes. */
	fputs("four", file);
	fclose(file);

	/* The catalog is checked first, then the drawing. */
	snprintf(keys, sizeof(keys), "%s/keiland.keys", argv[4]);
	test_catalogs(keys, argv[4]);
	test_english(folder);
	test_japanese(folder, empty, locked, argv[4]);
	test_bar(argv[4]);
	test_picker(argv[4]);
	kl_text_close(&test_text);

	/* The counts. */
	if (test_failed != 0) {
		printf("%d of %d checks failed\n", test_failed, test_count);
		printf("keiland-words-host-test: FAIL (%d)\n", test_failed);
		return 1;
	}

	/* Every check held. */
	printf("%d checks passed\n", test_count);
	printf("keiland-words-host-test: PASS\n");
	return 0;
}

/* Catches a string drawn, then draws it. */
int
__wrap_kl_text_draw(
	struct kl_text *text,
	struct kl_canvas *canvas,
	int x,
	int baseline,
	const char *string,
	size_t length,
	unsigned pixels,
	int bold,
	kl_color color)
{
	/* Kept for the checks. */
	record(string, length);
	return __real_kl_text_draw(text, canvas, x, baseline, string, length, pixels, bold, color);
}

/* Catches a string drawn cut to a width, then draws it. */
int
__wrap_kl_text_draw_fit(
	struct kl_text *text,
	struct kl_canvas *canvas,
	int x,
	int baseline,
	const char *string,
	unsigned pixels,
	int bold,
	int width,
	kl_color color)
{
	/* Kept for the checks. */
	record(string, strlen(string));
	return __real_kl_text_draw_fit(text, canvas, x, baseline, string, pixels, bold, width, color);
}

/* The appearance the theme asks for: the light one (there is no compositor to ask here). */
unsigned
kl_appearance_get(
	const struct kl_appearance *appearance)
{
	(void)appearance;

	/* The light appearance. */
	return KL_APPEARANCE_LIGHT;
}

/* Records one check. */
static void
check(
	int condition,
	const char *what)
{
	/* Counted, and a failure said. */
	test_count++;
	if (condition)
		return;
	test_failed++;
	printf("FAIL: %s\n", what);
}

/* Keeps one drawn string. */
static void
record(
	const char *string,
	size_t length)
{
	/* As many as there is room for. */
	if (drawn_count >= DRAWN_MAX)
		return;
	if (length >= DRAWN_LENGTH)
		length = DRAWN_LENGTH - 1U;
	memcpy(drawn[drawn_count], string, length);
	drawn[drawn_count][length] = '\0';
	drawn_count++;
}

/* Checks that the last frame drew exactly a string. */
static void
check_drawn(
	const char *string)
{
	char what[DRAWN_LENGTH + 32];
	int index;
	int same;

	/* Any of them. */
	snprintf(what, sizeof(what), "draws \"%s\"", string);
	for (index = 0; index < drawn_count; index++) {
		same = strcmp(drawn[index], string);
		if (same == 0) {
			check(1, what);
			return;
		}
	}

	/* None of them. */
	check(0, what);
}

/* Checks that some drawn string holds a part. */
static void
check_part(
	const char *part)
{
	char what[DRAWN_LENGTH + 32];
	const char *found;
	int index;

	/* Any of them. */
	snprintf(what, sizeof(what), "draws a string with \"%s\"", part);
	for (index = 0; index < drawn_count; index++) {
		found = strstr(drawn[index], part);
		if (found != NULL) {
			check(1, what);
			return;
		}
	}

	/* None of them. */
	check(0, what);
}

/* Makes the input, the frame and the style. */
static void
surface_init(
	struct surface *surface)
{
	/* A frame of the window's size. */
	memset(surface, 0, sizeof(*surface));
	surface->ui = kl_ui_create();
	surface->pixels = calloc((size_t)TEST_WIDTH * (size_t)TEST_HEIGHT, sizeof(surface->pixels[0]));
	(void)kl_canvas_init(&surface->canvas, surface->pixels, (size_t)TEST_WIDTH, TEST_WIDTH, TEST_HEIGHT);
	surface->style.canvas = &surface->canvas;
	surface->style.text = &test_text;
	surface->style.theme = kl_theme_default();
	surface->style.glass = 0;
}

/* Frees them. */
static void
surface_fini(
	struct surface *surface)
{
	/* Everything it holds. */
	kl_ui_destroy(surface->ui);
	kl_canvas_release(&surface->canvas);
	free(surface->pixels);
}

/* Draws the chooser until nothing moves, keeping the last frame's strings. */
static void
frame(
	struct keiui_chooser *chooser,
	struct surface *surface)
{
	int again;
	int count;

	/* Within reason. */
	for (count = 0; count < 120; count++) {
		drawn_count = 0;
		test_now += 16667U;
		again = keiui_chooser_frame(chooser, surface->ui, &surface->style, TEST_WIDTH, TEST_HEIGHT, test_now);
		if (!again)
			break;
	}
}

/* Makes a chooser of a mode at a folder and draws it. */
static void
choose(
	struct keiui_chooser *chooser,
	struct surface *surface,
	unsigned mode,
	const char *folder)
{
	struct kl_file_chooser_options options;
	int error;

	/* The model. */
	memset(&options, 0, sizeof(options));
	options.mode = mode;
	options.folder = folder;
	error = keiui_chooser_init(chooser, &options);
	check(error == 0, "the chooser is made");

	/* A frame of its own. */
	surface_init(surface);
	frame(chooser, surface);
}

/* Without a catalog, every word is the English one. */
static void
test_english(
	const char *folder)
{
	struct keiui_chooser chooser;
	struct surface surface;

	/* The chooser of Open. */
	choose(&chooser, &surface, KL_FILE_CHOOSER_OPEN, folder);
	check(strcmp(chooser.title, "Open") == 0, "English title Open");
	check_drawn("Places");
	check_drawn("Home");
	check_drawn("Computer");
	check_drawn("Name");
	check_drawn("Size");
	check_drawn("4 bytes");
	check_drawn("Cancel");
	check_drawn("Open");
	keiui_chooser_fini(&chooser);
	surface_fini(&surface);

	/* The chooser of Save. */
	choose(&chooser, &surface, KL_FILE_CHOOSER_SAVE, folder);
	check(strcmp(chooser.title, "Save As") == 0, "English title Save As");
	check_drawn("Save");
	check_drawn("New Folder");
	keiui_chooser_fini(&chooser);
	surface_fini(&surface);
}

/* With the Japanese catalog, the chooser's words and its refusals are Japanese. */
static void
test_japanese(
	const char *folder,
	const char *empty,
	const char *locked,
	const char *locale)
{
	struct keiui_chooser chooser;
	struct surface surface;
	int error;
	int root;

	/* The language, read for a program with no catalog of its own. */
	error = kl_tr_open_directory(locale, "none", "ja");
	check(error == 0, "the Japanese catalog is read");
	check(strcmp(kl_tr("Places"), "場所") == 0, "kl_tr(\"Places\") is Japanese");

	/* Open: the title, the sidebar, the headers, a size and the buttons. */
	choose(&chooser, &surface, KL_FILE_CHOOSER_OPEN, folder);
	check(strcmp(chooser.title, "開く") == 0, "Japanese title of Open");
	check_drawn("場所");
	check_drawn("ホーム");
	check_drawn("コンピュータ");
	check_drawn("名前");
	check_drawn("サイズ");
	check_drawn("4 バイト");
	check_drawn("キャンセル");
	check_drawn("開く");
	check_part("ホーム \xe2\x80\xba list");

	/* An empty folder says so. */
	(void)keiui_chooser_go(&chooser, empty);
	frame(&chooser, &surface);
	check_drawn("このフォルダは空です");

	/* A folder that cannot be read says why (a user who is root reads it anyway). */
	root = geteuid() == 0;
	if (!root) {
		chmod(locked, 0000);
		(void)keiui_chooser_go(&chooser, locked);
		frame(&chooser, &surface);
		check_drawn("このフォルダを開けません: 許可がありません");
		chmod(locked, 0755);
	}

	/* Recent is its own name. */
	keiui_chooser_go_recent(&chooser);
	frame(&chooser, &surface);
	check_drawn("最近使った項目");
	check_drawn("最近使ったファイルはありません");
	keiui_chooser_fini(&chooser);
	surface_fini(&surface);

	/* Save: a name with a slash is refused in Japanese. */
	choose(&chooser, &surface, KL_FILE_CHOOSER_SAVE, folder);
	check(strcmp(chooser.title, "別名で保存") == 0, "Japanese title of Save As");
	check_drawn("保存");
	check_drawn("新規フォルダ");
	kl_field_set(&chooser.name, "a/b");
	keiui_chooser_accept(&chooser);
	frame(&chooser, &surface);
	check_drawn("名前に「/」は使えません。");

	/* A name already there asks before it is replaced. */
	kl_field_set(&chooser.name, "a.txt");
	keiui_chooser_accept(&chooser);
	frame(&chooser, &surface);
	check(chooser.confirm, "the question is asked");
	check_drawn("「a.txt」を置き換えますか？");
	check_drawn("置き換える");
	keiui_chooser_fini(&chooser);
	surface_fini(&surface);

	/* A folder's choice, and a new folder's name being typed. */
	choose(&chooser, &surface, KL_FILE_CHOOSER_FOLDER, folder);
	check_drawn("フォルダを選択");
	keiui_chooser_open_new(&chooser);
	frame(&chooser, &surface);
	kl_field_set(&chooser.new_name, "");
	frame(&chooser, &surface);
	check_drawn("新しいフォルダの名前");
	keiui_chooser_fini(&chooser);
	surface_fini(&surface);
	kl_tr_close();
}

/* The bar over a selection draws the language's words, each within its button. */
static void
test_bar(
	const char *locale)
{
	static const char *const languages[] = { "ja", "de", "es", "fr", "zh" };
	static const char *const keys[] = { "Cut", "Copy", "Paste", "Select All" };
	struct kl_rect selection;
	struct kl_rect bounds;
	struct kl_text_bar bar;
	struct surface surface;
	const char *word;
	size_t language;
	size_t index;
	int differs;
	int error;
	int width;
	int fits;

	/* A selection in the middle of a window. */
	selection.x = 200;
	selection.y = 200;
	selection.width = 100;
	selection.height = 20;
	bounds.x = 0;
	bounds.y = 0;
	bounds.width = TEST_WIDTH;
	bounds.height = TEST_HEIGHT;
	for (language = 0; language < sizeof(languages) / sizeof(languages[0]); language++) {
		error = kl_tr_open_directory(locale, "none", languages[language]);
		check(error == 0, "the catalog is read");
		surface_init(&surface);
		drawn_count = 0;
		(void)kl_text_bar_layout(&bar, &test_text, KL_TEXT_BAR_CUT | KL_TEXT_BAR_COPY | KL_TEXT_BAR_PASTE | KL_TEXT_BAR_SELECT_ALL, &selection, &bounds, &bounds);
		check(bar.count == 4U, "four buttons");
		kl_text_bar_draw(&bar, &surface.style, 0U);
		for (index = 0; index < bar.count; index++) {
			word = kl_tr(keys[index]);
			differs = strcmp(word, keys[index]) != 0;
			check(differs, "the word is translated");
			check_drawn(word);
			width = kl_text_width(&test_text, word, strlen(word), 13U, 0);
			fits = bar.cells[index].width >= width + 2 * KL_TEXT_BAR_MARGIN;
			check(fits, "the word is within its button");
		}

		/* The frame goes. */
		surface_fini(&surface);
		kl_tr_close();
	}
}

/* The media picker's words are the language's. */
static void
test_picker(
	const char *locale)
{
	struct keiui_picker picker;
	struct surface surface;
	int error;

	/* Japanese. */
	error = kl_tr_open_directory(locale, "none", "ja");
	check(error == 0, "the catalog is read");
	error = keiui_picker_init(&picker, NULL);
	check(error == 0, "the picker is made");
	check(strcmp(picker.title, "写真とビデオ") == 0, "Japanese title of the picker");
	surface_init(&surface);
	drawn_count = 0;
	test_now += 16667U;
	(void)keiui_picker_frame(&picker, surface.ui, &surface.style, TEST_WIDTH, TEST_HEIGHT, test_now);
	check_drawn("1項目を選択");
	check_drawn("写真やビデオはありません");
	check_drawn("写真アプリでライブラリに読み込んでください。");
	check_drawn("キャンセル");
	check_drawn("追加");
	keiui_picker_fini(&picker);
	surface_fini(&surface);
	kl_tr_close();
}

/* Every key of keiland.keys has a translation with the same conversions in the same order in each catalog. */
static void
test_catalogs(
	const char *keys,
	const char *locale)
{
	static const char *const languages[] = { "ja", "de", "es", "fr", "zh" };
	char line[LINE_LENGTH];
	char entry[LINE_LENGTH];
	char path[1200];
	char what[LINE_LENGTH + 64];
	char wanted[CONVERSIONS];
	char given[CONVERSIONS];
	FILE *key_file;
	FILE *catalog;
	char *key;
	char *got;
	char *tab;
	char *answer;
	char *end;
	size_t language;
	int found;
	int count;
	int same;

	/* The keys. */
	key_file = fopen(keys, "r");
	check(key_file != NULL, "keiland.keys opens");
	if (key_file == NULL)
		return;
	count = 0;
	for (;;) {
		got = fgets(line, sizeof(line), key_file);
		if (got == NULL)
			break;
		same = strncmp(line, "msg\t", 4U);
		if (same != 0)
			continue;
		key = line + 4;
		end = strchr(key, '\n');
		if (end != NULL)
			*end = '\0';
		unescape(key);
		conversions(key, wanted, sizeof(wanted));
		count++;

		/* In each language. */
		for (language = 0; language < sizeof(languages) / sizeof(languages[0]); language++) {
			snprintf(path, sizeof(path), "%s/%s/keiland.tr", locale, languages[language]);
			catalog = fopen(path, "r");
			found = 0;
			while (catalog != NULL) {
				got = fgets(entry, sizeof(entry), catalog);
				if (got == NULL)
					break;
				same = strncmp(entry, "msg\t", 4U);
				if (same != 0)
					continue;
				tab = strchr(entry + 4, '\t');
				if (tab == NULL)
					continue;
				*tab = '\0';
				answer = tab + 1;
				end = strchr(answer, '\n');
				if (end != NULL)
					*end = '\0';
				unescape(entry + 4);
				same = strcmp(entry + 4, key);
				if (same != 0)
					continue;
				unescape(answer);
				conversions(answer, given, sizeof(given));
				same = strcmp(wanted, given);
				found = answer[0] != '\0' && same == 0;
				break;
			}

			/* The catalog is closed. */
			if (catalog != NULL)
				fclose(catalog);
			snprintf(what, sizeof(what), "%s has \"%s\" with the same conversions", languages[language], key);
			check(found, what);
		}
	}

	/* The list was not empty. */
	fclose(key_file);
	check(count > 0, "keiland.keys holds keys");
}

/* Writes the '%' conversions of a string, in order ("%s%zu" gives "s;zu;"). */
static void
conversions(
	const char *string,
	char *out,
	size_t size)
{
	size_t used;
	size_t skip;
	size_t span;

	/* Each '%' and what follows it, up to the letter that ends it. */
	used = 0;
	out[0] = '\0';
	while (*string != '\0') {
		if (*string != '%') {
			string++;
			continue;
		}

		/* "%%" is a sign, not a conversion. */
		string++;
		if (*string == '%') {
			string++;
			continue;
		}

		/* Flags, width, precision and length, then the letter. */
		skip = strspn(string, "-+ #0123456789.hlzjt");
		span = skip;
		if (string[skip] != '\0')
			span = skip + 1U;
		if (used + span + 2U >= size)
			return;
		memcpy(out + used, string, span);
		used += span;
		out[used++] = ';';
		out[used] = '\0';
		string += span;
	}
}

/* Reads a catalog field's escapes (\t, \n and \\) in place. */
static void
unescape(
	char *string)
{
	char *out;

	/* One character at a time. */
	out = string;
	while (*string != '\0') {
		if (string[0] == '\\' && string[1] == 't') {
			*out++ = '\t';
			string += 2;
		} else if (string[0] == '\\' && string[1] == 'n') {
			*out++ = '\n';
			string += 2;
		} else if (string[0] == '\\' && string[1] == '\\') {
			*out++ = '\\';
			string += 2;
		} else {
			*out++ = *string++;
		}
	}

	/* The end. */
	*out = '\0';
}
