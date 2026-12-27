/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of a long field text (a URL of the title bar's field) on its
 * way from libkeiland to the program: the input's own text is cut at
 * KL_WINDOW_TEXT_MAX, kl_window_control_text gives the whole of it, the
 * browser's titlebar (shell/titlebar.c) queues and hands it on byte for byte,
 * the file manager's (files/titlebar.c) takes it when its room does, and a
 * text that is gone or could not be kept is never opened cut.  The real
 * window-declare.c is included, so that the titlebar listener's calls can be
 * made; the only part of libkeiland it needs, the queueing of an input, is a
 * stub.  Built and run by keiland-field-text-host-test.sh.
 */

#include <stdlib.h>
#include <string.h>

#include "userland/desktop/libkeiland/ui/window-declare.c"

#include "shell/internal.h"
#include "userland/desktop/files/window.h"

/* The control the field is, in the test. */
#define TEST_CONTROL	4U

/* The longest text a test makes, with its NUL. */
#define TEST_ROOM	2048U

/* The window the texts are for, and the input the last delivery queued. */
static struct kl_window test_window;
static struct kl_window_event test_input;

/* Whether strdup finds no memory (volatile: the compiler takes strdup to read no variable), and how many checks failed. */
static volatile int test_no_memory;
static unsigned test_failures;

char *__real_strdup(const char *text);
char *__wrap_strdup(const char *text);
static void test_check(int ok, const char *what, size_t length);
static void test_url(char *url, size_t length, int wide);
static struct kl_window_event test_deliver(unsigned kind, const char *text);
static void test_library(size_t length, int wide, size_t cut);
static void test_browser(size_t length, int wide);
static void test_gone(void);
static void test_memory(void);
static void test_files(void);

int
main(void)
{
	unsigned slot;

	/* A text that fits, and longer ones up to the compositor's limit; the cut falls before a whole character of 3 bytes. */
	test_library(255U, 0, 255U);
	test_library(256U, 0, 255U);
	test_library(1000U, 0, 255U);
	test_library(1023U, 0, 255U);
	test_library(1022U, 1, 254U);

	/* The browser's queue hands on each byte. */
	test_browser(255U, 0);
	test_browser(256U, 0);
	test_browser(1000U, 0);
	test_browser(1023U, 0);
	test_browser(1022U, 1);

	/* A text that newer ones took the place of, one without memory, and the file manager's. */
	test_gone();
	test_memory();
	test_files();

	/* Nothing is left of the window's copies. */
	for (slot = 0U; slot < KEIUI_CONTROL_TEXTS; slot++)
		free(test_window.control_texts[slot].text);

	/* Succeeded or failed, as the last line. */
	if (test_failures != 0U) {
		printf("FAIL (%u checks)\n", test_failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}

/* The strdup of the code under test, which the test can make fail. */
char *
__wrap_strdup(
	const char *text)
{
	if (test_no_memory)
		return NULL;
	return __real_strdup(text);
}

/* The queueing of an input: one slot, cleared as the library clears it. */
struct kl_window_event *
keiui_window_push(
	struct kl_window *window,
	unsigned kind)
{
	(void)window;
	memset(&test_input, 0, sizeof(test_input));
	test_input.kind = kind;
	return &test_input;
}

/* Counts a check that failed, and says which. */
static void
test_check(
	int ok,
	const char *what,
	size_t length)
{
	/* Nothing is said of a check that holds. */
	if (ok)
		return;
	test_failures++;
	printf("check failed: %s (length %zu)\n", what, length);
}

/* Makes a URL of a length in bytes: an ASCII path, or one of 3-byte characters (the last bytes ASCII). */
static void
test_url(
	char *url,
	size_t length,
	int wide)
{
	static const char start[] = "https://example.com/";
	size_t at;

	strcpy(url, start);
	at = sizeof(start) - 1U;
	while (wide && at + 3U <= length) {
		memcpy(url + at, "\xe3\x81\x82", 3U);
		at += 3U;
	}
	while (at < length) {
		url[at] = (char)('a' + at % 26U);
		at++;
	}
	url[at] = '\0';
}

/* Gives a field's text to the window as the titlebar would, and returns the input queued. */
static struct kl_window_event
test_deliver(
	unsigned kind,
	const char *text)
{
	if (kind == KL_WINDOW_CONTROL_TEXT)
		declare_text_changed(&test_window, NULL, TEST_CONTROL, text);
	else
		declare_text_done(&test_window, NULL, TEST_CONTROL, text, KL_TEXT_SUBMITTED);
	return test_input;
}

/* The input's own text is cut where it must be, and the whole is had from the library. */
static void
test_library(
	size_t length,
	int wide,
	size_t cut)
{
	static const unsigned kinds[] = { KL_WINDOW_CONTROL_TEXT, KL_WINDOW_CONTROL_DONE };
	char url[TEST_ROOM];
	struct kl_window_event input;
	const char *text;
	unsigned kind;

	test_url(url, length, wide);
	test_check(strlen(url) == length, "the URL has its length", length);
	for (kind = 0U; kind < 2U; kind++) {
		input = test_deliver(kinds[kind], url);
		test_check(strlen(input.text) == cut, "the input's own text is cut where it must be", length);
		text = kl_window_control_text(&test_window, &input);
		test_check(text != NULL && strcmp(text, url) == 0, "the whole text", length);
	}

	/* Another kind of input has no field's text. */
	input.kind = KL_WINDOW_ACTION;
	test_check(kl_window_control_text(&test_window, &input) == NULL, "no text of an action", length);
}

/* The browser's titlebar queues the whole text and gives it out unchanged. */
static void
test_browser(
	size_t length,
	int wide)
{
	struct shell_titlebar titlebar;
	struct shell_titlebar_event event;
	struct kl_window_event input;
	char url[TEST_ROOM];
	int taken;

	memset(&titlebar, 0, sizeof(titlebar));
	titlebar.kui = &test_window;
	test_url(url, length, wide);
	input = test_deliver(KL_WINDOW_CONTROL_DONE, url);
	shell_titlebar_post(&titlebar, &input);
	taken = shell_titlebar_take(&titlebar, &event);
	test_check(taken == 1, "the browser queued the end of editing", length);
	if (taken != 1)
		return;
	test_check(event.kind == SHELL_TITLEBAR_DONE && event.id == TEST_CONTROL && event.detail == KL_TEXT_SUBMITTED, "the event", length);
	test_check(strcmp(event.text, url) == 0, "the browser's text is whole", length);
	free(event.text);

	/* What is not taken is freed with the titlebar. */
	shell_titlebar_post(&titlebar, &input);
	shell_titlebar_close(&titlebar);
}

/* An end of editing whose copy a newer one took is not opened; a text typed keeps only the latest. */
static void
test_gone(void)
{
	struct shell_titlebar titlebar;
	struct shell_titlebar_event event;
	struct kl_window_event ends[4];
	struct kl_window_event typed[2];
	char urls[4][TEST_ROOM];
	const char *text;
	unsigned number;

	for (number = 0U; number < 4U; number++) {
		test_url(urls[number], 600U + number, 0);
		ends[number] = test_deliver(KL_WINDOW_CONTROL_DONE, urls[number]);
	}
	test_check(kl_window_control_text(&test_window, &ends[0]) == NULL, "the oldest of four ends is gone", 600U);
	for (number = 1U; number < 4U; number++) {
		text = kl_window_control_text(&test_window, &ends[number]);
		test_check(text != NULL && strcmp(text, urls[number]) == 0, "the three newer ends are held", 600U + number);
	}
	memset(&titlebar, 0, sizeof(titlebar));
	titlebar.kui = &test_window;
	shell_titlebar_post(&titlebar, &ends[0]);
	test_check(shell_titlebar_take(&titlebar, &event) == 0, "a text that is gone is not queued", 600U);

	/* Typing: the latest only. */
	for (number = 0U; number < 2U; number++)
		typed[number] = test_deliver(KL_WINDOW_CONTROL_TEXT, urls[number]);
	test_check(kl_window_control_text(&test_window, &typed[0]) == NULL, "an older typed text is gone", 600U);
	text = kl_window_control_text(&test_window, &typed[1]);
	test_check(text != NULL && strcmp(text, urls[1]) == 0, "the latest typed text is held", 601U);
}

/* Without memory the input is marked as having no whole text, and nothing cut is opened. */
static void
test_memory(void)
{
	struct shell_titlebar titlebar;
	struct shell_titlebar_event event;
	struct kl_window_event input;
	char url[TEST_ROOM];

	memset(&titlebar, 0, sizeof(titlebar));
	titlebar.kui = &test_window;
	test_url(url, 1000U, 0);

	/* The library cannot keep the text. */
	test_no_memory = 1;
	input = test_deliver(KL_WINDOW_CONTROL_DONE, url);
	test_no_memory = 0;
	test_check(input.end == -1, "the input says its text was not kept", 1000U);
	test_check(kl_window_control_text(&test_window, &input) == NULL, "no text without memory", 1000U);
	shell_titlebar_post(&titlebar, &input);
	test_check(shell_titlebar_take(&titlebar, &event) == 0, "a text never kept is not queued", 1000U);

	/* The browser cannot copy the text. */
	input = test_deliver(KL_WINDOW_CONTROL_DONE, url);
	test_no_memory = 1;
	shell_titlebar_post(&titlebar, &input);
	test_no_memory = 0;
	test_check(shell_titlebar_take(&titlebar, &event) == 0, "no event without memory", 1000U);
	shell_titlebar_close(&titlebar);
}

/* The file manager takes a whole text that fits its room, and leaves the field for any other. */
static void
test_files(void)
{
	static struct fm_titlebar titlebar;
	static struct fm_window window;
	struct fm_titlebar_event event;
	struct kl_window_event input;
	struct kl_window_event old;
	char url[TEST_ROOM];
	int taken;

	memset(&titlebar, 0, sizeof(titlebar));
	window.kui = &test_window;
	titlebar.window = &window;

	/* Whole up to its room. */
	test_url(url, 1023U, 0);
	input = test_deliver(KL_WINDOW_CONTROL_DONE, url);
	fm_titlebar_input(&titlebar, &input);
	taken = fm_titlebar_take(&titlebar, &event);
	test_check(taken == 1 && event.kind == FM_TITLEBAR_DONE && event.detail == KL_TEXT_SUBMITTED && strcmp(event.text, url) == 0, "files: the whole text", 1023U);

	/* A longer one is as a field left, with no text. */
	test_url(url, 1024U, 0);
	input = test_deliver(KL_WINDOW_CONTROL_DONE, url);
	fm_titlebar_input(&titlebar, &input);
	taken = fm_titlebar_take(&titlebar, &event);
	test_check(taken == 1 && event.kind == FM_TITLEBAR_DONE && event.detail == KL_TEXT_LEFT && event.text[0] == '\0', "files: too long is left", 1024U);

	/* So is one that is gone. */
	test_url(url, 700U, 0);
	test_no_memory = 1;
	old = test_deliver(KL_WINDOW_CONTROL_DONE, url);
	test_no_memory = 0;
	fm_titlebar_input(&titlebar, &old);
	taken = fm_titlebar_take(&titlebar, &event);
	test_check(taken == 1 && event.detail == KL_TEXT_LEFT && event.text[0] == '\0', "files: a text that is gone is left", 700U);

	/* A typed text is taken whole, and one that is gone is left out. */
	input = test_deliver(KL_WINDOW_CONTROL_TEXT, url);
	fm_titlebar_input(&titlebar, &input);
	taken = fm_titlebar_take(&titlebar, &event);
	test_check(taken == 1 && event.kind == FM_TITLEBAR_CHANGED && strcmp(event.text, url) == 0, "files: a typed text", 700U);
	old = input;
	test_url(url, 800U, 0);
	(void)test_deliver(KL_WINDOW_CONTROL_TEXT, url);
	fm_titlebar_input(&titlebar, &old);
	test_check(fm_titlebar_take(&titlebar, &event) == 0, "files: an older typed text is left out", 700U);
}
