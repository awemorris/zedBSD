/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Bookmarking the front page (bookmark-add.c) with the shell's card (prompt.c)
 * and the real tree of bookmarks (bookmark.c).  The library's thread is the
 * test's: a change asked is kept, applied to the list with bookmark_apply, and
 * answered as the thread answers.  The card is pressed, dismissed and
 * replaced as the shell does it, and kept in three languages, wide and narrow,
 * as PPM pictures.
 *
 *   browser-shell-bookmark-host-test PICTURE-DIRECTORY
 */

#include "shell/internal.h"
#include "shell/library.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The window of the test, in pixels, and a narrow one. */
#define TEST_WIDTH		800U
#define TEST_HEIGHT		600U
#define TEST_NARROW		300U

static struct shell_prompt prompt;
static struct shell_render render;
static struct bookmark_list list;
static struct shell_bookmarking mark;
static const char *picture_path;
static uint64_t now_ms = 100000U;
static const uint32_t *card_pixels;
static uint32_t card_width;
static uint32_t card_height;
static int failures;

/* The changes asked of the library that wait for their answer, and what the queue answers. */
static struct bookmark_change asked_change;
static char *asked_url;
static char *asked_title;
static uint32_t asked_ticket;
static unsigned asked_count;
static int queue_error;

static void check(int ok, const char *what);
static void add(const char *url, const char *title);
static void deliver(int error);
static void key(uint32_t code);
static void click(const struct kl_rect *button);
static int card(const char *title, const char *body);
static void test_new(void);
static void test_dismissing(void);
static void test_known(void);
static void test_nothing(void);
static void test_failing(void);
static void test_other_card(void);
static void picture(const char *language, unsigned width, int failed, const char *name);
static void test_pictures(void);

/* The card's copy to the drawing thread, kept for the pictures. */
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
	return 0U;
}

/* The shell's clock, the test's time. */
uint64_t
shell_clock(void)
{
	return now_ms;
}

/* The time of a new bookmark. */
int64_t
shell_library_now(void)
{
	return 1700000000000LL;
}

/* The library's queue: the change is kept, unless the queue refuses it. */
int
shell_library_change(
	struct shell_library *library,
	const struct bookmark_change *change,
	uint32_t ticket)
{
	(void)library;
	if (queue_error != 0)
		return queue_error;
	asked_change = *change;
	free(asked_url);
	free(asked_title);
	asked_url = NULL;
	asked_title = NULL;
	if (change->url != NULL)
		asked_url = strdup(change->url);
	if (change->title != NULL)
		asked_title = strdup(change->title);
	asked_change.url = asked_url;
	asked_change.title = asked_title;
	asked_ticket = ticket;
	asked_count++;
	return 0;
}

/* Counts a failed check. */
static void
check(
	int ok,
	const char *what)
{
	if (ok) {
		printf("ok %s\n", what);
		return;
	}
	failures++;
	printf("FAIL %s\n", what);
}

/* Bookmarks a page, as Ctrl+D does. */
static void
add(
	const char *url,
	const char *title)
{
	shell_bookmark_add(&mark, url, title, now_ms);
}

/* Answers the change that waits: applied to the list when the write went well. */
static void
deliver(
	int error)
{
	uint32_t made;
	int applied;

	made = 0U;
	if (error == 0) {
		applied = bookmark_apply(&list, &asked_change);
		check(applied == 0, "the change applies");
		if (asked_change.kind == BOOKMARK_ADD)
			made = asked_change.id;
	}
	shell_bookmark_added(&mark, error, made, now_ms);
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
	(void)shell_prompt_input(&prompt, NULL, &render, &event, now_ms);
}

/* The mouse's primary button pressed and let go over a button of the card. */
static void
click(
	const struct kl_rect *button)
{
	struct shell_event event;

	now_ms += 10U;
	memset(&event, 0, sizeof(event));
	event.type = SHELL_EVENT_BUTTON;
	event.button = SHELL_BUTTON_LEFT;
	event.x = prompt.x + button->x + button->width / 2;
	event.y = prompt.y + button->y + button->height / 2;
	event.pressed = 1;
	(void)shell_prompt_input(&prompt, NULL, &render, &event, now_ms);
	now_ms += 10U;
	event.pressed = 0;
	(void)shell_prompt_input(&prompt, NULL, &render, &event, now_ms);
}

/* Whether the bookmark card shows with a title and a body. */
static int
card(
	const char *title,
	const char *body)
{
	if (!prompt.shown || prompt.kind != SHELL_PROMPT_BOOKMARK)
		return 0;
	if (strcmp(prompt.title, title) != 0)
		return 0;
	return strcmp(prompt.body, body) == 0;
}

/* A new page: added once at the end of the last folder, then the card, and Done. */
static void
test_new(void)
{
	const struct bookmark *kept;

	add("http://example.test/a", "Page A");
	check(asked_count == 1U && asked_change.kind == BOOKMARK_ADD && asked_change.parent == list.last_folder &&
	    asked_change.before == 0U, "one addition at the end of the last folder");
	check(asked_url != NULL && strcmp(asked_url, "http://example.test/a") == 0 && asked_title != NULL &&
	    strcmp(asked_title, "Page A") == 0, "the page's URL and title");
	check(asked_ticket == mark.ticket, "the window's ticket");
	check(!prompt.shown, "no card before the answer");

	/* Pressed again while it is on its way. */
	add("http://example.test/a", "Page A");
	check(asked_count == 1U, "a second press before the answer adds nothing");

	deliver(0);
	check(card("Bookmark added", "Page A"), "the card says it was added");
	check(prompt.wait.width > 0 && strcmp(prompt.wait_label, "Done") == 0 && strcmp(prompt.stop_label, "Remove") == 0,
	    "Done and Remove");

	/* While the card shows, nothing more. */
	add("http://example.test/a", "Page A");
	check(asked_count == 1U && card("Bookmark added", "Page A"), "a press while the card shows does nothing");

	/* Done keeps it. */
	click(&prompt.wait);
	check(!prompt.shown && asked_count == 1U, "Done takes the card away and keeps it");
	kept = bookmark_of_url(&list, "http://example.test/a");
	check(kept != NULL && list.count == 1U, "the list has it");

	/* The title is the URL where the page has none; the user's name and password are left out. */
	add("http://name:secret@example.test/b", "");
	check(asked_count == 2U && asked_url != NULL && strcmp(asked_url, "http://example.test/b") == 0,
	    "the user's name and password are left out");
	check(asked_title != NULL && strcmp(asked_title, "http://example.test/b") == 0, "an empty title is the URL");
	deliver(0);
	check(card("Bookmark added", "http://example.test/b"), "the card names it");
}

/* Enter, Esc, another tab and a page that goes take the card away, and keep the bookmark. */
static void
test_dismissing(void)
{
	static const char *const urls[] = {
		"http://example.test/enter", "http://example.test/esc", "http://example.test/tab", "http://example.test/page",
	};
	size_t before;
	unsigned changes;
	unsigned i;

	shell_prompt_switch(&prompt, &render);
	for (i = 0U; i < 4U; i++) {
		before = list.count;
		add(urls[i], "Another");
		deliver(0);
		changes = asked_count;
		check(card("Bookmark added", "Another"), "the card shows");
		if (i == 0U)
			key(KL_KEY_ENTER);
		if (i == 1U)
			key(KL_KEY_ESC);
		if (i == 2U)
			shell_prompt_switch(&prompt, &render);
		if (i == 3U)
			shell_prompt_bookmark_dismiss(&prompt, &render);
		check(!prompt.shown && asked_count == changes && list.count == before + 1U, "it goes and keeps the bookmark");
	}

	/* The page going takes only the bookmark card. */
	(void)shell_prompt_quit(&prompt, &render, NULL, now_ms);
	shell_prompt_bookmark_dismiss(&prompt, &render);
	check(prompt.shown && prompt.kind == SHELL_PROMPT_QUIT, "a page going leaves the quit card");
	click(&prompt.wait);
}

/* A URL bookmarked already: not added again; Remove takes the one there away. */
static void
test_known(void)
{
	const struct bookmark *kept;
	uint32_t id;
	unsigned changes;
	size_t before;

	kept = bookmark_of_url(&list, "http://example.test/a");
	check(kept != NULL, "the bookmark to remove is there");
	id = 0U;
	if (kept != NULL)
		id = kept->id;
	changes = asked_count;
	add("http://example.test/a", "A later title");
	check(asked_count == changes, "a known URL is not added again");
	check(card("Already a bookmark", "Page A"), "the card says so, with its title");
	check(strcmp(prompt.wait_label, "Done") == 0 && strcmp(prompt.stop_label, "Remove") == 0, "the same buttons");

	/* Remove takes it away. */
	before = list.count;
	click(&prompt.stop);
	check(!prompt.shown, "Remove takes the card away");
	check(asked_count == changes + 1U && asked_change.kind == BOOKMARK_REMOVE && asked_change.id == id, "a removal of that id");

	/* Nothing is added while the removal is on its way. */
	add("http://example.test/a", "Page A");
	check(asked_count == changes + 1U, "a press before the removal answers does nothing");
	deliver(0);
	check(!prompt.shown && list.count == before - 1U && bookmark_of_url(&list, "http://example.test/a") == NULL,
	    "it is gone, with no card");

	/* Done on a known one keeps it. */
	add("http://example.test/enter", "x");
	click(&prompt.wait);
	check(!prompt.shown && bookmark_of_url(&list, "http://example.test/enter") != NULL, "Done keeps a known one");

	/* One already removed by another writer is no error. */
	add("http://example.test/esc", "x");
	click(&prompt.stop);
	shell_bookmark_added(&mark, ENOENT, 0U, now_ms);
	check(!prompt.shown, "a removal of one that is gone says nothing");
}

/* Pages that are not kept: nothing at all. */
static void
test_nothing(void)
{
	unsigned changes;

	changes = asked_count;
	add("about:blank", "Blank");
	add("data:text/html,x", "Data");
	add(NULL, "A failure page");
	check(asked_count == changes && !prompt.shown, "about:, data: and a failed page do nothing");
}

/* A write that fails, or a queue that refuses: the card says so, with one button. */
static void
test_failing(void)
{
	unsigned changes;
	size_t before;

	before = list.count;
	add("http://example.test/full", "Full disk");
	deliver(ENOSPC);
	check(card("The bookmark could not be saved.", ""), "the card says it was not saved");
	check(strcmp(prompt.wait_label, "OK") == 0 && list.count == before, "one button, OK");
	changes = asked_count;
	click(&prompt.stop);
	check(asked_count == changes, "the second button is not there");
	key(KL_KEY_ENTER);
	check(!prompt.shown, "OK takes it away");

	/* It can be tried again. */
	queue_error = ENOMEM;
	add("http://example.test/full", "Full disk");
	check(card("The bookmark could not be saved.", ""), "a queue that refuses says the same");
	queue_error = 0;
	click(&prompt.wait);
	add("http://example.test/full", "Full disk");
	check(asked_count == changes + 1U, "and the next press asks again");
	deliver(0);
	click(&prompt.wait);

	/* A removal that fails says so too. */
	add("http://example.test/full", "Full disk");
	click(&prompt.stop);
	deliver(EIO);
	check(card("The bookmark could not be saved.", ""), "a removal that fails says so");
	click(&prompt.wait);
}

/* While another card shows, the page is added and no card comes. */
static void
test_other_card(void)
{
	unsigned changes;
	size_t before;

	(void)shell_prompt_quit(&prompt, &render, NULL, now_ms);
	before = list.count;
	changes = asked_count;
	add("http://example.test/quiet", "Quiet");
	check(asked_count == changes + 1U, "added under another card");
	deliver(0);
	check(list.count == before + 1U && prompt.kind == SHELL_PROMPT_QUIT, "the other card stays");

	/* A known one says nothing either, and takes nothing away. */
	add("http://example.test/quiet", "Quiet");
	check(prompt.kind == SHELL_PROMPT_QUIT && asked_count == changes + 1U, "a known one stays quiet too");
	click(&prompt.wait);
}

/* Keeps the card shown in a language at a window's width as a picture, and checks that its words are in it. */
static void
picture(
	const char *language,
	unsigned width,
	int failed,
	const char *name)
{
	char path[1024];
	struct kl_style style;
	FILE *file;
	size_t index;
	size_t length;
	size_t done;
	uint32_t pixel;
	int lines;
	int error;

	error = kl_tr_open_directory("userland/desktop/locale", "browser", language);
	check(error == 0 || strcmp(language, "en") == 0, "the translations are read");
	shell_prompt_resize(&prompt, &render, width, TEST_HEIGHT, KL_SCALE_BASE, now_ms);
	error = shell_prompt_bookmark(&prompt, &render, "A rather long title of a page about many things that does not fit one line",
	    0, failed, NULL, NULL, now_ms);
	check(error == 0 && prompt.shown && card_pixels != NULL, "the card shows for the picture");

	/* The title's lines and the buttons are in the card. */
	done = 0U;
	for (lines = 0; lines < prompt.title_lines; lines++) {
		length = kl_text_break(&prompt.text, prompt.title + done, 17U, 1, prompt.width - 40);
		done += length;
		while (prompt.title[done] == ' ')
			done++;
	}
	check(prompt.title[done] == '\0', "the whole title is shown");
	memset(&style, 0, sizeof(style));
	style.text = &prompt.text;
	style.theme = kl_theme_default();
	check(prompt.wait.x + prompt.wait.width <= prompt.width, "the first button is in the card");
	if (!failed) {
		check(prompt.stop.x >= 0 && prompt.stop.width == kl_button_width(&style, prompt.stop_label),
		    "the second button is not cut");
	}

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
	shell_prompt_switch(&prompt, &render);
}

/* The card's words in three languages, wide and narrow. */
static void
test_pictures(void)
{
	static const char *const languages[] = { "en", "ja", "de", "es", "fr", "zh" };
	char name[64];
	unsigned i;

	for (i = 0U; i < 6U; i++) {
		(void)snprintf(name, sizeof(name), "%s", languages[i]);
		picture(languages[i], TEST_WIDTH, 0, name);
		(void)snprintf(name, sizeof(name), "%s-narrow", languages[i]);
		picture(languages[i], TEST_NARROW, 0, name);
		(void)snprintf(name, sizeof(name), "%s-failed", languages[i]);
		picture(languages[i], TEST_NARROW, EIO, name);
	}
}

/* Runs the checks. */
int
main(
	int argc,
	char **argv)
{
	struct browser_fonts fonts;

	if (argc != 2) {
		fprintf(stderr, "usage: %s PICTURE-DIRECTORY\n", argv[0]);
		return 2;
	}
	picture_path = argv[1];

	memset(&fonts, 0, sizeof(fonts));
	fonts.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fonts.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";
	shell_prompt_open(&prompt, &fonts);
	shell_prompt_resize(&prompt, &render, TEST_WIDTH, TEST_HEIGHT, KL_SCALE_BASE, now_ms);
	mark.bookmarks = &list;
	mark.prompt = &prompt;
	mark.render = &render;
	mark.ticket = 7U;

	test_new();
	test_dismissing();
	test_known();
	test_nothing();
	test_failing();
	test_other_card();
	test_pictures();
	shell_prompt_close(&prompt);
	bookmark_release(&list);
	free(asked_url);
	free(asked_title);

	if (failures != 0) {
		printf("browser-shell-bookmark: FAIL (%d)\n", failures);
		return 1;
	}
	return 0;
}
