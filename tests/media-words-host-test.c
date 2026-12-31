/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for the words of Music's and Photos' views in Japanese.
 *
 * Compiled twice (with MEDIA_WORDS_MUSIC or MEDIA_WORDS_PHOTOS).  Every word
 * of the app's .keys file has a Japanese translation; one frame of the view
 * drawn in Japanese differs from the same frame in English; and a notice is
 * kept in Japanese.
 *
 *     media-words-host-test FONT FALLBACK LOCALE_DIR
 */

#if defined(MEDIA_WORDS_MUSIC)
#include "userland/desktop/music/music.h"
#define TEST_APP		"music"
#elif defined(MEDIA_WORDS_PHOTOS)
#include "userland/desktop/photos/app.h"
#define TEST_APP		"photos"
#else
#error "Define MEDIA_WORDS_MUSIC or MEDIA_WORDS_PHOTOS"
#endif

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

#if defined(MEDIA_WORDS_MUSIC)
static char test_log[1024];
static struct mu_album test_album;
static struct mu_song test_song;
static char test_title[] = "Album";
static char test_artist[] = "Artist";
static char test_path[] = "/music/song.m4a";
#else
static struct ph_photo test_photo;
static struct ph_album test_album;
static char test_path[] = "/pictures/photo.png";
#endif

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

#if defined(MEDIA_WORDS_MUSIC)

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

#else

/*
 * Splits a mock UTC timestamp into civil year, month, and day.
 */
void
ph_time_split(
	ph_time when,
	int *year,
	int *month,
	int *day)
{
	int64_t days;
	int64_t era;
	int64_t of_era;
	int64_t year_of_era;
	int64_t day_of_year;
	int64_t shifted;
	int64_t civil;

	/* Computes whole days since 1970-01-01. */
	days = when / 86400;
	if (when % 86400 < 0)
		days--;

	/* Converts the day count into Gregorian year, month, and day. */
	days += 719468;
	era = days / 146097;
	if (days < 0 && days % 146097 != 0)
		era--;
	of_era = days - era * 146097;
	year_of_era = (of_era - of_era / 1460 + of_era / 36524 - of_era / 146096) / 365;
	day_of_year = of_era - (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
	shifted = (5 * day_of_year + 2) / 153;
	*day = (int)(day_of_year - (153 * shifted + 2) / 5 + 1);
	civil = shifted + 3;
	if (shifted >= 10)
		civil = shifted - 9;
	*month = (int)civil;
	*year = (int)(year_of_era + era * 400);
	if (civil <= 2)
		*year += 1;
}

/* The library the view asks: one photo and one album. */
struct ph_photo *
ph_photos(
	size_t *count)
{
	*count = 1U;
	return &test_photo;
}

struct ph_album *
ph_albums(
	size_t *count)
{
	*count = 1U;
	return &test_album;
}

size_t
ph_library_list(
	int list,
	size_t album,
	size_t *indices,
	size_t capacity)
{
	(void)list;
	(void)album;
	if (capacity == 0U)
		return 0U;
	indices[0] = 0U;
	return 1U;
}

long
ph_library_find_id(
	const char *id)
{
	(void)id;
	return -1;
}

int
ph_album_create(
	const char *name,
	size_t *album)
{
	(void)name;
	(void)album;
	return ENOSPC;
}

int
ph_album_add(
	size_t album,
	const char *id)
{
	(void)album;
	(void)id;
	return 0;
}

int
ph_album_rename(
	size_t album,
	const char *name)
{
	(void)album;
	(void)name;
	return ENOENT;
}

int
ph_album_drop(
	size_t album,
	const char *id)
{
	(void)album;
	(void)id;
	return ENOENT;
}

int
ph_album_delete(
	size_t album)
{
	(void)album;
	return ENOENT;
}

int
ph_turn(
	const struct kl_image *picture,
	int turns,
	struct kl_image *turned)
{
	(void)picture;
	(void)turns;
	(void)turned;
	return ENOTSUP;
}

void
ph_log(
	const char *format,
	...)
{
	(void)format;
}

#endif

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
#if defined(MEDIA_WORDS_MUSIC)
	test_song.path = test_path;
	test_song.title = test_title;
	test_song.artist = test_artist;
	test_song.duration_ms = 200000;
	test_album.title = test_title;
	test_album.artist = test_artist;
#else
	(void)snprintf(test_photo.id, sizeof(test_photo.id), "1");
	test_photo.path = test_path;
	test_photo.name = "photo.png";
	test_photo.taken = 1750000000;
	test_photo.width = 640;
	test_photo.height = 480;
	(void)snprintf(test_album.id, sizeof(test_album.id), "a");
	(void)snprintf(test_album.name, sizeof(test_album.name), "Trip");
	test_album.count = 1U;
#endif
	error = kl_text_open(&text, argv[1], argv[2]);
	if (error != 0) {
		fprintf(stderr, "kl_text_open failed: %d\n", error);
		return 2;
	}

	test_view(&text, argv[3]);

	kl_text_close(&text);
	if (test_failures != 0U) {
		printf("media-words-host-test-" TEST_APP ": FAIL (%u of %u)\n", test_failures, test_checks);
		return 1;
	}
	printf("media-words-host-test-" TEST_APP ": PASS (%u checks)\n", test_checks);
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

/* Every msg and ctx of a .keys file is translated by the loaded catalog. */
static void
test_keys(
	const char *path)
{
	char line[1024];
	const char *english;
	const char *words;
	char *tab;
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
		if (strncmp(line, "msg\t", 4U) == 0) {
			english = line + 4;
			words = kl_tr(english);
		} else if (strncmp(line, "ctx\t", 4U) == 0) {
			tab = strchr(line + 4, '\t');
			if (tab == NULL)
				continue;
			*tab = '\0';
			english = tab + 1;
			words = kl_trc(line + 4, english);
		} else {
			continue;
		}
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
#if defined(MEDIA_WORDS_MUSIC)
	struct mu_view view;
#else
	struct ph_view view;
#endif
	struct kl_canvas canvas;
	struct kl_style style;
	struct kl_ui *ui;
	int error;

#if defined(MEDIA_WORDS_MUSIC)
	error = mu_view_init(&view);
	(void)snprintf(view.problem, sizeof(view.problem), "No sound: the sound service is not running.");
#else
	error = ph_view_init(&view);
#endif
	test_expect("view init", error == 0);
	error = kl_canvas_init(&canvas, pixels, TEST_WIDTH, TEST_WIDTH, TEST_HEIGHT);
	test_expect("canvas init", error == 0);
	ui = kl_ui_create();
	test_expect("ui create", ui != NULL);
	memset(&style, 0, sizeof(style));
	style.canvas = &canvas;
	style.text = text;
	style.theme = kl_theme_default();
	kl_ui_begin(ui, TEST_NOW_US);
#if defined(MEDIA_WORDS_MUSIC)
	mu_view_draw(&view, ui, &style, TEST_WIDTH, TEST_HEIGHT, TEST_NOW_US);
#else
	ph_view_draw(&view, ui, &style, TEST_WIDTH, TEST_HEIGHT, TEST_NOW_US);
#endif
	(void)kl_ui_end(ui, TEST_NOW_US);
	kl_ui_destroy(ui);
	kl_canvas_release(&canvas);
#if defined(MEDIA_WORDS_MUSIC)
	mu_view_release(&view);
#else
	ph_view_release(&view);
#endif
}

/* The view in English, then in Japanese. */
static void
test_view(
	struct kl_text *text,
	const char *locale)
{
	static uint32_t english[TEST_WIDTH * TEST_HEIGHT];
	static uint32_t japanese[TEST_WIDTH * TEST_HEIGHT];
#if defined(MEDIA_WORDS_MUSIC)
	struct mu_view view;
#else
	struct ph_view view;
#endif
	int error;
	int same;

	test_frame(text, english);
	error = kl_tr_open_directory(locale, TEST_APP, "ja");
	test_expect("open ja", error == 0);
	test_keys("userland/desktop/locale/" TEST_APP ".keys");
	test_frame(text, japanese);
	test_expect("frame differs in Japanese", memcmp(english, japanese, sizeof(english)) != 0);

#if defined(MEDIA_WORDS_MUSIC)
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
#else
	error = ph_view_init(&view);
	test_expect("view init", error == 0);
	ph_view_notice(&view, "The media library is unavailable.", TEST_NOW_US);
	same = strcmp(view.notice, "メディアライブラリを利用できません。");
	test_expect("notice in Japanese", same == 0);
	ph_view_notice(&view, "メディアを読み込みました。", TEST_NOW_US);
	same = strcmp(view.notice, "メディアを読み込みました。");
	test_expect("translated notice stays", same == 0);
	ph_view_release(&view);
#endif
}
