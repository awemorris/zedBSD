/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The browser shell's resubmit card (prompt.c) with a real view of libbrowser
 * of its own threads, as the shell makes it: a reload of a page a form's POST
 * brought shows the card, and the server counts the POSTs.  Send again posts
 * the form again; Cancel, Esc, another tab coming to the front, a closed tab
 * and a page that goes send nothing.  The callback here does what the shell's
 * (shell.c) does: a page behind is not asked about.  The card in English,
 * Japanese and German, at the window's size and at 300 pixels wide, is kept as
 * PPM pictures.
 *
 *   browser-shell-resubmit-host-test BASE-URL COUNT-FILE PICTURE-DIRECTORY
 */

#include "shell/internal.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "userland/tests/browser-threads/threads-posix.h"

/* The window of the test, in pixels, and a narrow one. */
#define TEST_WIDTH		800U
#define TEST_HEIGHT		600U
#define TEST_NARROW		300U

/* How long a settle waits at most, in milliseconds. */
#define TEST_SETTLE_MS		5000.0

/* The console's lines kept. */
#define TEST_LOG		4096U

static struct shell_prompt prompt;
static struct shell_render render;
static struct browser_view *view;
static char console_log[TEST_LOG];
static const char *base;
static const char *count_path;
static const char *picture_path;
static int tab_front = 1;
static uint64_t now_us = 1000000U;
static uint64_t card_us;
static int card_given;
static uint32_t card_width;
static uint32_t card_height;
static const uint32_t *card_pixels;
static int failures;

static void check(int ok, const char *what);
static void turn(void);
static void wait_card(int shown);
static int posts(void);
static int logged(const char *text);
static void key(uint32_t code);
static void click(const struct kl_rect *button, uint64_t wait_us);
static void open_posted(void);
static void reload(void);
static void close_view(void);
static void ignore_answer(void *context, int error);
static void picture(const char *language, unsigned width, const char *name);
static void test_answers(void);
static void test_leaving(void);
static void test_pictures(void);

/* The card's copy to the drawing thread: kept for the pictures; a card after none is in the window at once. */
void
shell_render_overlay(
	struct shell_render *target,
	const uint32_t *pixels,
	uint32_t width,
	uint32_t height,
	int top)
{
	(void)target;
	(void)top;
	if (pixels != NULL && !card_given)
		card_us = now_us;
	card_given = pixels != NULL;
	card_pixels = pixels;
	card_width = width;
	card_height = height;
}

/* When the first frame with the card was shown. */
uint64_t
shell_render_card_us(
	struct shell_render *target)
{
	(void)target;
	return card_us;
}

/* The shell's clock, the test's time. */
uint64_t
shell_clock(void)
{
	return now_us / 1000U;
}

/* Counts a failed check. */
static void
check(
	int ok,
	const char *what)
{
	if (ok) {
		printf("PASS %s\n", what);
		return;
	}
	failures++;
	printf("FAIL %s\n", what);
}

/* A console line of the page. */
static void
test_console(
	void *context,
	struct browser_view *source,
	int level,
	const char *text,
	size_t length)
{
	size_t used;

	(void)context;
	(void)source;
	(void)level;
	used = strlen(console_log);
	if (used + length + 2U > sizeof(console_log))
		return;
	memcpy(console_log + used, text, length);
	console_log[used + length] = '\n';
	console_log[used + length + 1U] = '\0';
}

/* Lets every navigation of the page's scripts through. */
static enum browser_policy
test_link(
	void *context,
	struct browser_view *source,
	const char *href)
{
	(void)context;
	(void)source;
	(void)href;
	return BROWSER_POLICY_ALLOW;
}

/* The shell's resubmit callback (shell.c shell_resubmit), with the tab in front or behind as the test says. */
static int
test_resubmit(
	void *context,
	struct browser_view *source,
	uint64_t id)
{
	(void)context;

	/* The question taken back: its card goes, with no answer. */
	if (id == 0U) {
		shell_prompt_resubmit_dismiss(&prompt, &render, source, 1);
		return 0;
	}

	/* Only the page in front is asked about. */
	if (!tab_front)
		return EPERM;
	return shell_prompt_resubmit(&prompt, source, &render, id, shell_clock());
}

/* Lets the view come to rest and tell its callbacks. */
static void
turn(void)
{
	int round;

	for (round = 0; round < 3; round++) {
		(void)browser_view_settle(view, TEST_SETTLE_MS, 0U);
		browser_view_process(view);
		(void)usleep(30000);
	}
}

/* Waits until the card shows or has gone. */
static void
wait_card(
	int shown)
{
	int round;

	for (round = 0; round < 40; round++) {
		turn();
		if (prompt.shown == shown)
			return;
	}
}

/* The POSTs the server has seen. */
static int
posts(void)
{
	FILE *file;
	int count;

	count = -1;
	file = fopen(count_path, "r");
	if (file == NULL)
		return 0;
	if (fscanf(file, "%d", &count) != 1)
		count = -1;
	(void)fclose(file);
	return count;
}

/* Whether the console said a text. */
static int
logged(
	const char *text)
{
	return strstr(console_log, text) != NULL;
}

/* A key pressed on the card. */
static void
key(
	uint32_t code)
{
	struct shell_event event;

	memset(&event, 0, sizeof(event));
	event.type = SHELL_EVENT_KEY;
	event.key = code;
	event.pressed = 1;
	(void)shell_prompt_input(&prompt, view, &render, &event, shell_clock());
}

/* The mouse's primary button pressed and let go over a button of the card, after a wait. */
static void
click(
	const struct kl_rect *button,
	uint64_t wait_us)
{
	struct shell_event event;

	now_us += wait_us;
	memset(&event, 0, sizeof(event));
	event.type = SHELL_EVENT_BUTTON;
	event.button = SHELL_BUTTON_LEFT;
	event.x = prompt.x + button->x + button->width / 2;
	event.y = prompt.y + button->y + button->height / 2;
	event.pressed = 1;
	(void)shell_prompt_input(&prompt, view, &render, &event, shell_clock());
	now_us += 10000U;
	event.pressed = 0;
	(void)shell_prompt_input(&prompt, view, &render, &event, shell_clock());
}

/* Makes a view as the shell's and posts the form of the server's page. */
static void
open_posted(void)
{
	static int stack;
	struct browser_callbacks callbacks;
	struct browser_view_options options;
	struct browser_fonts fonts;
	char location[512];
	int round;
	int before;
	int error;

	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.console = test_console;
	callbacks.link = test_link;
	callbacks.resubmit = test_resubmit;
	memset(&options, 0, sizeof(options));
	memset(&fonts, 0, sizeof(fonts));
	fonts.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fonts.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	fonts.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.callbacks = &callbacks;
	options.stack_base = &stack;
	options.width = 480U;
	options.height = 360U;
	options.threading = BROWSER_THREADING_OWN;
	options.fetch = BROWSER_FETCH_BACKGROUND;
	error = browser_view_create(&options, &view);
	if (error != 0) {
		printf("FAIL create: %d\n", error);
		exit(1);
	}

	/* The form, then the POST it sends on a key. */
	console_log[0] = '\0';
	before = posts();
	(void)snprintf(location, sizeof(location), "%s/form", base);
	(void)browser_view_load(view, location);
	for (round = 0; round < 40 && !logged("form"); round++)
		turn();
	(void)browser_view_key(view, "o", "KeyO", "o", 1, 0, 0U);
	(void)browser_view_key(view, "o", "KeyO", "o", 0, 0, 0U);
	for (round = 0; round < 40 && posts() == before; round++)
		turn();
	for (round = 0; round < 40 && !logged("posted"); round++)
		turn();
	check(posts() == before + 1 && logged("posted"), "the form is posted");
	console_log[0] = '\0';
}

/* Reloads, as Ctrl+R does. */
static void
reload(void)
{
	(void)browser_view_go(view, 0);
	turn();
}

/* Ends a view as a closed tab does: the card goes first. */
static void
close_view(void)
{
	shell_prompt_switch(&prompt, &render);
	turn();
	browser_view_destroy(view);
	view = NULL;
}

/* An answer of a card nobody waits for. */
static void
ignore_answer(
	void *context,
	int error)
{
	(void)context;
	(void)error;
}

/* The card's buttons and keys, and what they send. */
static void
test_answers(void)
{
	int count;

	open_posted();
	count = posts();

	/* The card asks, and nothing is sent until it is answered. */
	reload();
	wait_card(1);
	check(prompt.shown && prompt.kind == SHELL_PROMPT_RESUBMIT, "a reload shows the card");
	check(posts() == count, "nothing is sent while it asks");

	/* A press just after it came is not taken. */
	click(&prompt.wait, 100000U);
	turn();
	check(prompt.shown && posts() == count, "an early press does nothing");

	/* Send again posts the form again. */
	click(&prompt.wait, 600000U);
	wait_card(0);
	turn();
	check(!prompt.shown && posts() == count + 1, "Send again posts the form");
	count = posts();

	/* Cancel. */
	reload();
	wait_card(1);
	click(&prompt.stop, 600000U);
	wait_card(0);
	turn();
	check(!prompt.shown && posts() == count, "Cancel sends nothing");

	/* Enter chooses nothing; Esc closes. */
	reload();
	wait_card(1);
	now_us += 600000U;
	key(KL_KEY_ENTER);
	turn();
	check(prompt.shown && posts() == count, "Enter does nothing");
	key(KL_KEY_ESC);
	wait_card(0);
	turn();
	check(!prompt.shown && posts() == count, "Esc sends nothing");

	/* Another card has the place: nothing is asked, and the console says why. */
	console_log[0] = '\0';
	(void)shell_prompt_clipboard(&prompt, view, &render, ignore_answer, NULL, shell_clock());
	reload();
	turn();
	check(prompt.kind == SHELL_PROMPT_CLIPBOARD && logged("not sent again") && posts() == count, "another card refuses it");
	shell_prompt_dismiss(&prompt, &render);
	turn();

	close_view();
}

/* What takes the card away: the tab left, closed or behind, and the page gone. */
static void
test_leaving(void)
{
	char location[512];
	int count;
	int round;

	/* The tab leaves. */
	open_posted();
	count = posts();
	reload();
	wait_card(1);
	shell_prompt_switch(&prompt, &render);
	turn();
	check(!prompt.shown && posts() == count, "another tab sends nothing");

	/* A page behind is not asked about. */
	tab_front = 0;
	console_log[0] = '\0';
	reload();
	turn();
	check(!prompt.shown && logged("not sent again") && posts() == count, "a page behind is refused");
	tab_front = 1;

	/* The page goes: the view takes its question back. */
	reload();
	wait_card(1);
	(void)snprintf(location, sizeof(location), "%s/other", base);
	console_log[0] = '\0';
	(void)browser_view_load(view, location);
	for (round = 0; round < 40 && !logged("other"); round++)
		turn();
	wait_card(0);
	check(!prompt.shown && posts() == count, "a page that goes takes the card with it");
	close_view();

	/* The tab is closed while it asks. */
	open_posted();
	count = posts();
	reload();
	wait_card(1);
	check(prompt.shown, "the card shows before the tab closes");
	close_view();
	(void)usleep(200000);
	check(!prompt.shown && posts() == count, "a closed tab sends nothing");
}

/* Keeps the card shown in a language at a window's width as a picture, and checks that its words are in it. */
static void
picture(
	const char *language,
	unsigned width,
	const char *name)
{
	char path[1024];
	FILE *file;
	size_t index;
	size_t length;
	size_t done;
	uint32_t pixel;
	int lines;
	int error;

	error = kl_tr_open_directory("userland/desktop/locale", "browser", language);
	check(error == 0 || strcmp(language, "en") == 0, "the translations are read");
	shell_prompt_resize(&prompt, &render, width, TEST_HEIGHT, KL_SCALE_BASE, shell_clock());
	(void)shell_prompt_resubmit(&prompt, view, &render, 1U, shell_clock());
	check(prompt.shown && card_pixels != NULL, "the card shows for the picture");

	/* Every line of the explanation fits in the card, and both buttons. */
	done = 0U;
	for (lines = 0; lines < prompt.lines; lines++) {
		length = kl_text_break(&prompt.text, prompt.body + done, 14U, 0, prompt.width - 40);
		done += length;
		while (prompt.body[done] == ' ')
			done++;
	}
	check(prompt.body[done] == '\0', "the whole explanation is shown");
	check(prompt.stop.x >= 0 && prompt.wait.x + prompt.wait.width <= prompt.width, "the buttons are in the card");
	check(prompt.stop.width == kl_button_width(&(struct kl_style){ .text = &prompt.text, .theme = kl_theme_default() }, prompt.stop_label),
	    "the second button is not cut");

	(void)snprintf(path, sizeof(path), "%s/%s.ppm", picture_path, name);
	file = fopen(path, "wb");
	if (file != NULL) {
		(void)fprintf(file, "P6\n%u %u\n255\n", card_width, card_height);
		for (index = 0U; index < (size_t)card_width * card_height; index++) {
			pixel = card_pixels[index];
			(void)fputc((int)((pixel >> 16) & 0xffU), file);
			(void)fputc((int)((pixel >> 8) & 0xffU), file);
			(void)fputc((int)(pixel & 0xffU), file);
		}
		(void)fclose(file);
	}

	/* Taken away with no answer. */
	shell_prompt_resubmit_dismiss(&prompt, &render, view, 1);
}

/* The card's words in three languages, wide and narrow. */
static void
test_pictures(void)
{
	open_posted();
	picture("en", TEST_WIDTH, "en");
	picture("ja", TEST_WIDTH, "ja");
	picture("de", TEST_WIDTH, "de");
	picture("en", TEST_NARROW, "en-narrow");
	picture("ja", TEST_NARROW, "ja-narrow");
	picture("de", TEST_NARROW, "de-narrow");
	close_view();
}

/* Runs the checks. */
int
main(
	int argc,
	char **argv)
{
	struct browser_fonts fonts;
	int error;

	if (argc != 4) {
		fprintf(stderr, "usage: %s BASE-URL COUNT-FILE PICTURE-DIRECTORY\n", argv[0]);
		return 2;
	}
	base = argv[1];
	count_path = argv[2];
	picture_path = argv[3];

	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL threads: %d\n", error);
		return 1;
	}

	memset(&fonts, 0, sizeof(fonts));
	fonts.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fonts.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";
	shell_prompt_open(&prompt, &fonts);
	shell_prompt_resize(&prompt, &render, TEST_WIDTH, TEST_HEIGHT, KL_SCALE_BASE, shell_clock());

	test_answers();
	test_leaving();
	test_pictures();
	shell_prompt_close(&prompt);

	if (failures != 0) {
		printf("browser-shell-resubmit: FAIL (%d)\n", failures);
		return 1;
	}
	return 0;
}
