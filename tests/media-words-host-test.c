/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for the words of Music's view in Japanese.
 *
 * Every word of the app's .keys file has a Japanese translation; one frame of
 * the view drawn in Japanese differs from the same frame in English; and a
 * notice is kept in Japanese while the log gets the English.
 *
 *     media-words-host-test FONT FALLBACK LOCALE_DIR
 */

#include "userland/desktop/music/music.h"

#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The window of the frame drawn. */
#define TEST_WIDTH	900
#define TEST_HEIGHT	600

/* A time past any fade. */
#define TEST_NOW_US	1000000000ULL

static unsigned test_checks;
static unsigned test_failures;
static char test_log[1024];

static struct mu_album test_album;
static struct mu_song test_song;
static char test_title[] = "Album";
static char test_artist[] = "Artist";
static char test_path[] = "/music/song.m4a";

static void test_expect(const char *name, int ok);
static void test_keys(const char *path);
static void test_frame(struct kl_text *text, uint32_t *pixels);
static void test_view(struct kl_text *text, const char *locale);

/* The desktop's appearance: light. */
unsigned
kl_appearance_get(
	const struct kl_appearance *appearance)
{
	(void)appearance;
	return 0U;
}

/* The collection the view asks: one album of one song. */
const struct mu_song *
mu_songs(
	size_t *count)
{
	*count = 1U;
	return &test_song;
}

struct mu_album *
mu_albums(
	size_t *count)
{
	*count = 1U;
	return &test_album;
}

size_t
mu_library_list(
	long album,
	const char *search,
	size_t *indices,
	size_t capacity)
{
	(void)album;
	(void)search;
	if (capacity == 0U)
		return 0U;
	indices[0] = 0U;
	return 1U;
}

int
mu_library_cover_load(
	size_t album)
{
	(void)album;
	return ENOENT;
}

int
mu_cover_picture(
	const unsigned char *data,
	size_t size,
	int side,
	struct kl_image *image)
{
	(void)data;
	(void)size;
	(void)side;
	(void)image;
	return ENOENT;
}

/* The last log line. */
void
mu_log(
	const char *format,
	...)
{
	va_list arguments;

	va_start(arguments, format);
	(void)vsnprintf(test_log, sizeof(test_log), format, arguments);
	va_end(arguments);
}

int
main(
	int argc,
	char **argv)
{
	struct kl_text text;
	int error;

	if (argc != 4) {
		fprintf(stderr, "usage: %s FONT FALLBACK LOCALE_DIR\n", argv[0]);
		return 2;
	}
	test_song.path = test_path;
	test_song.title = test_title;
	test_song.artist = test_artist;
	test_song.duration_ms = 200000;
	test_album.title = test_title;
	test_album.artist = test_artist;
	error = kl_text_open(&text, argv[1], argv[2]);
	if (error != 0) {
		fprintf(stderr, "kl_text_open failed: %d\n", error);
		return 2;
	}

	test_view(&text, argv[3]);

	kl_text_close(&text);
	if (test_failures != 0U) {
		printf("media-words-host-test: FAIL (%u of %u)\n", test_failures, test_checks);
		return 1;
	}
	printf("media-words-host-test: PASS (%u checks)\n", test_checks);
	return 0;
}

/* Records one check, printing a line when it fails. */
static void
test_expect(
	const char *name,
	int ok)
{
	test_checks++;
	if (ok)
		return;
	test_failures++;
	printf("FAIL %s\n", name);
}

/* Every msg of a .keys file is translated by the loaded catalog. */
static void
test_keys(
	const char *path)
{
	char line[1024];
	const char *english;
	const char *words;
	FILE *file;
	size_t length;
	unsigned count;
	int same;

	file = fopen(path, "r");
	test_expect(path, file != NULL);
	if (file == NULL)
		return;
	count = 0U;
	while (fgets(line, sizeof(line), file) != NULL) {
		length = strcspn(line, "\n");
		line[length] = '\0';
		if (strncmp(line, "msg\t", 4U) != 0)
			continue;
		english = line + 4;
		words = kl_tr(english);
		same = strcmp(words, english);
		if (same == 0)
			printf("untranslated: %s\n", english);
		test_expect("key translated", same != 0);
		count++;
	}
	(void)fclose(file);
	test_expect("keys read", count > 0U);
}

/* Draws one frame of the view. */
static void
test_frame(
	struct kl_text *text,
	uint32_t *pixels)
{
	struct mu_view view;
	struct kl_canvas canvas;
	struct kl_style style;
	struct kl_ui *ui;
	int error;

	error = mu_view_init(&view);
	test_expect("view init", error == 0);
	(void)snprintf(view.problem, sizeof(view.problem), "No sound: the sound service is not running.");
	error = kl_canvas_init(&canvas, pixels, TEST_WIDTH, TEST_WIDTH, TEST_HEIGHT);
	test_expect("canvas init", error == 0);
	ui = kl_ui_create();
	test_expect("ui create", ui != NULL);
	memset(&style, 0, sizeof(style));
	style.canvas = &canvas;
	style.text = text;
	style.theme = kl_theme_default();
	kl_ui_begin(ui, TEST_NOW_US);
	mu_view_draw(&view, ui, &style, TEST_WIDTH, TEST_HEIGHT, TEST_NOW_US);
	(void)kl_ui_end(ui, TEST_NOW_US);
	kl_ui_destroy(ui);
	kl_canvas_release(&canvas);
	mu_view_release(&view);
}

/* The view in English, then in Japanese. */
static void
test_view(
	struct kl_text *text,
	const char *locale)
{
	static uint32_t english[TEST_WIDTH * TEST_HEIGHT];
	static uint32_t japanese[TEST_WIDTH * TEST_HEIGHT];
	struct mu_view view;
	int error;
	int same;

	test_frame(text, english);
	error = kl_tr_open_directory(locale, "music", "ja");
	test_expect("open ja", error == 0);
	test_keys("userland/desktop/locale/music.keys");
	test_frame(text, japanese);
	test_expect("frame differs in Japanese", memcmp(english, japanese, sizeof(english)) != 0);

	error = mu_view_init(&view);
	test_expect("view init", error == 0);
	mu_view_notice(&view, "This song cannot be played.", TEST_NOW_US);
	same = strcmp(view.notice, "この曲は再生できません。");
	test_expect("notice in Japanese", same == 0);
	same = strcmp(test_log, "NOTICE text=This song cannot be played.");
	test_expect("log in English", same == 0);
	mu_view_notice_refused(&view, 3U, TEST_NOW_US);
	same = strcmp(view.notice, "3 個のファイルを追加できませんでした。");
	test_expect("count notice in Japanese", same == 0);
	same = strcmp(test_log, "NOTICE text=3 files could not be added.");
	test_expect("count log in English", same == 0);
	mu_view_release(&view);
}
