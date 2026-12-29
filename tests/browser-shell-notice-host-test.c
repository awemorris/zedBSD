/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The browser shell's notice of how to leave a page's full screen
 * (notice.c): when it shows and goes (shell_notice_step), and what its
 * round gives the drawing thread (shell_render_overlay, the test's, which
 * keeps the picture), with the origin of the view's location (the test's).
 * With an argument, the last card drawn is written there as a PPM picture.
 */

#include "shell/internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
static uint32_t *picture;
static uint32_t picture_width;
static uint32_t picture_height;
static int picture_top;
static int gives;
static const char *location;

static void check(int ok, const char *what);
static void test_rule(void);
static void test_round(const char *path);
static void write_picture(const char *path);

/* The drawing thread's picture, kept for the test. */
void
shell_render_overlay(
	struct shell_render *render,
	const uint32_t *pixels,
	uint32_t width,
	uint32_t height,
	int top)
{
	(void)render;
	gives++;
	picture_width = 0U;
	picture_height = 0U;
	picture_top = top;
	if (pixels == NULL)
		return;
	free(picture);
	picture = malloc((size_t)width * height * sizeof(uint32_t));
	if (picture == NULL)
		exit(1);
	memcpy(picture, pixels, (size_t)width * height * sizeof(uint32_t));
	picture_width = width;
	picture_height = height;
}

/* The view's location. */
const char *
browser_view_url(
	const struct browser_view *view)
{
	(void)view;
	return location;
}

int
main(
	int argc,
	char **argv)
{
	test_rule();
	test_round(argc > 1 ? argv[1] : NULL);
	free(picture);
	if (failures != 0) {
		printf("browser-shell-notice-host-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("browser-shell-notice-host-test: PASS\n");
	return 0;
}

/* Counts and names a check that fails. */
static void
check(
	int ok,
	const char *what)
{
	if (ok)
		return;
	failures++;
	printf("FAIL: %s\n", what);
}

/* The rule: in, out, a card, a tab switched, a clock gone back. */
static void
test_rule(void)
{
	struct shell_notice_rule rule;
	enum shell_notice_change change;
	int timeout;

	memset(&rule, 0, sizeof(rule));

	/* Not fullscreen: nothing. */
	change = shell_notice_step(&rule, 0, 0, 1000U, &timeout);
	check(change == SHELL_NOTICE_NONE && timeout == -1, "windowed does nothing");

	/* In: it shows for four seconds, then goes and stays gone. */
	change = shell_notice_step(&rule, 1, 0, 1000U, &timeout);
	check(change == SHELL_NOTICE_SHOW && timeout == 4000, "in shows");
	change = shell_notice_step(&rule, 1, 0, 3000U, &timeout);
	check(change == SHELL_NOTICE_NONE && timeout == 2000, "it waits for its time");
	change = shell_notice_step(&rule, 1, 0, 5000U, &timeout);
	check(change == SHELL_NOTICE_HIDE && timeout == -1, "four seconds hide it");
	change = shell_notice_step(&rule, 1, 0, 9000U, &timeout);
	check(change == SHELL_NOTICE_NONE && timeout == -1, "it does not come back while fullscreen");

	/* Out and in again: it shows again, and leaving (or a tab switched, which ends the full screen) takes it away. */
	change = shell_notice_step(&rule, 0, 0, 9100U, &timeout);
	check(change == SHELL_NOTICE_NONE, "out after it went");
	change = shell_notice_step(&rule, 1, 0, 9200U, &timeout);
	check(change == SHELL_NOTICE_SHOW, "in again shows again");
	change = shell_notice_step(&rule, 0, 0, 9300U, &timeout);
	check(change == SHELL_NOTICE_HIDE && timeout == -1, "out takes it away");

	/* A card comes: it gives way, and the card's picture is left. */
	(void)shell_notice_step(&rule, 1, 0, 10000U, &timeout);
	change = shell_notice_step(&rule, 1, 1, 10100U, &timeout);
	check(change == SHELL_NOTICE_GIVE_WAY && timeout == -1, "a card takes its place");
	change = shell_notice_step(&rule, 1, 0, 10200U, &timeout);
	check(change == SHELL_NOTICE_NONE, "it does not come back after the card");
	(void)shell_notice_step(&rule, 0, 0, 10300U, &timeout);

	/* In while a card shows: nothing, then or later. */
	change = shell_notice_step(&rule, 1, 1, 11000U, &timeout);
	check(change == SHELL_NOTICE_NONE && timeout == -1, "no notice over a card");
	change = shell_notice_step(&rule, 1, 0, 11100U, &timeout);
	check(change == SHELL_NOTICE_NONE, "nor after it");
	(void)shell_notice_step(&rule, 0, 0, 11200U, &timeout);

	/* A clock that goes back: it does not stay longer than four seconds from then. */
	(void)shell_notice_step(&rule, 1, 0, 20000U, &timeout);
	change = shell_notice_step(&rule, 1, 0, 15000U, &timeout);
	check(change == SHELL_NOTICE_NONE && timeout == 4000, "a clock gone back starts the time again");
	change = shell_notice_step(&rule, 1, 0, 19000U, &timeout);
	check(change == SHELL_NOTICE_HIDE, "and hides four seconds after");
}

/* The round: the card drawn at the top, its origin, and what is taken off. */
static void
test_round(
	const char *path)
{
	struct shell_notice notice;
	struct kl_text text;
	struct browser_view *view;
	char fonts[1024];
	char primary[1100];
	char fallback[1100];
	uint32_t first_width;
	int timeout;
	int error;

	error = kl_data_directory(fonts, sizeof(fonts));
	check(error == 0, "data directory");
	(void)snprintf(primary, sizeof(primary), "%s/fonts/keiland.ttf", fonts);
	(void)snprintf(fallback, sizeof(fallback), "%s/fonts/keiland-fallback.ttf", fonts);
	error = kl_text_open(&text, primary, fallback);
	check(error == 0, "fonts");
	if (error != 0)
		return;
	memset(&notice, 0, sizeof(notice));
	view = NULL;

	/* In: drawn near the top, in the window, naming the origin without the user's name and the path. */
	location = "https://someone@www.example.test:8443/watch?v=1";
	timeout = shell_notice_round(&notice, &text, view, NULL, 1, 0, 0, 1280U, 96U, 1000U);
	check(timeout == 4000 && picture_width != 0U && picture_width <= 1280U, "a card is drawn");
	check(picture_top == 16, "near the top");
	check(strcmp(notice.origin, "https://www.example.test:8443") == 0, "the origin");
	write_picture(path);
	first_width = picture_width;

	/* A narrower window: drawn again, within it. */
	gives = 0;
	(void)shell_notice_round(&notice, &text, view, NULL, 1, 0, 0, 220U, 96U, 1100U);
	check(gives == 1 && picture_width <= 220U - 32U && picture_width < first_width, "drawn again for a narrower window");

	/* Its time over: taken off the frame. */
	gives = 0;
	(void)shell_notice_round(&notice, &text, view, NULL, 1, 0, 0, 220U, 96U, 5100U);
	check(gives == 1 && picture_width == 0U, "taken off after four seconds");

	/* A card comes over it: nothing is taken off, for the card's picture is there. */
	(void)shell_notice_round(&notice, &text, view, NULL, 0, 0, 0, 1280U, 96U, 6000U);
	(void)shell_notice_round(&notice, &text, view, NULL, 1, 0, 1, 1280U, 96U, 6100U);
	gives = 0;
	(void)shell_notice_round(&notice, &text, view, NULL, 1, 1, 1, 1280U, 96U, 6200U);
	check(gives == 0, "giving way leaves the card");

	/* A file has no host, and a long host keeps both ends within the window. */
	(void)shell_notice_round(&notice, &text, view, NULL, 0, 0, 0, 1280U, 96U, 7000U);
	location = "file:///home/x/page.html";
	(void)shell_notice_round(&notice, &text, view, NULL, 1, 0, 0, 1280U, 192U, 7100U);
	check(strcmp(notice.origin, "file://") == 0 && picture_width != 0U && picture_top == 32, "a file, at 200 %");
	(void)shell_notice_round(&notice, &text, view, NULL, 0, 0, 0, 1280U, 96U, 8000U);
	location = "https://aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
	    "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb.example.test/";
	(void)shell_notice_round(&notice, &text, view, NULL, 1, 0, 0, 480U, 96U, 8100U);
	check(picture_width != 0U && picture_width <= 480U - 32U && strlen(notice.origin) < SHELL_NOTICE_ORIGIN_MAX,
	    "a long host within the window");

	/* A location with no authority names no origin. */
	(void)shell_notice_round(&notice, &text, view, NULL, 0, 0, 0, 1280U, 96U, 9000U);
	location = "about:blank";
	(void)shell_notice_round(&notice, &text, view, NULL, 1, 0, 0, 1280U, 96U, 9100U);
	check(notice.origin[0] == '\0' && picture_width != 0U, "no origin to name");

	shell_notice_close(&notice);
	kl_text_close(&text);
}

/* Writes the picture kept as a PPM, when asked. */
static void
write_picture(
	const char *path)
{
	FILE *file;
	size_t index;

	if (path == NULL || picture_width == 0U)
		return;
	file = fopen(path, "wb");
	if (file == NULL)
		return;
	fprintf(file, "P6\n%u %u\n255\n", (unsigned)picture_width, (unsigned)picture_height);
	for (index = 0; index < (size_t)picture_width * picture_height; index++) {
		fputc((int)((picture[index] >> 16) & 0xffU), file);
		fputc((int)((picture[index] >> 8) & 0xffU), file);
		fputc((int)(picture[index] & 0xffU), file);
	}
	(void)fclose(file);
}
