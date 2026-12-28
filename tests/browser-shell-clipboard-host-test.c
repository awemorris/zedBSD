/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A host test of the Browser App's clipboard reads and writes
 * (userland/desktop/browser/shell/clipboard.c) with stand-ins for
 * libkeiland's clipboard and the view's answer: a read asks for several
 * types, its pastes end in any order and some fail or cannot start, the
 * answer may ask for the next read, and a read that is given up lets every
 * paste go once.  A script's read waits for the person's answer before any
 * paste starts.  The stand-ins count each paste started and let go.
 *
 * Run it with browser-shell-clipboard-host-test.sh.
 */

#include "shell/internal.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most pastes one test starts. */
#define FAKE_PASTES	64

/* One paste the stand-in started: its type, how it is to end, what it lends and how often it was let go. */
struct fake_paste {
	char type[64];
	int code;
	const char *data;
	int ended;
};

/* What the last answer to the view was. */
struct fake_answer {
	uint64_t id;
	int error;
	size_t count;
	char types[SHELL_CLIPBOARD_TYPES][64];
	char data[SHELL_CLIPBOARD_TYPES][64];
};

static struct fake_paste fake_pastes[FAKE_PASTES];
static int fake_paste_count;
static struct fake_answer fake_last;
static int fake_answers;

/* The error kl_window_paste_start reports for a type, and what each type's paste ends with. */
static int fake_html_start;
static int fake_png_start;
static int fake_web_start;
static int fake_plain_start;

/* Set while an answer is to ask for another read from inside itself. */
static struct shell_clipboard *fake_again;
static uint64_t fake_again_id;

static struct kl_window *const fake_window = (struct kl_window *)&fake_pastes;
static struct browser_view *const fake_view = (struct browser_view *)&fake_last;
static struct browser_view *const fake_other_view = (struct browser_view *)&fake_answers;

static int checks;
static int failures;

static void reset(struct shell_clipboard *clipboard);
static void all_let_go(const char *what);
static void end(struct shell_clipboard *clipboard, const char *type, int code, const char *data);

/* The engine's types, in the order it likes them. */
static const struct browser_clipboard_item fake_wanted[] = {
	{ "text/html", NULL, 0U },
	{ "image/png", NULL, 0U },
	{ "application/x-keiland-web-data", NULL, 0U },
	{ "text/plain", NULL, 0U }
};

/* Notes one check. */
static void
check(
	int good,
	const char *what)
{
	checks++;
	if (good)
		return;
	failures++;
	printf("FAIL: %s\n", what);
}

/* The stand-in of kl_window_copy_items: every copy succeeds. */
int
kl_window_copy_items(
	struct kl_window *window,
	const struct kl_drag_data *items,
	size_t count,
	unsigned flags)
{
	(void)window;
	(void)items;
	(void)count;
	(void)flags;
	return 0;
}

/* The stand-in of kl_window_paste_start: a paste is recorded unless its type is set to fail. */
int
kl_window_paste_start(
	struct kl_window *window,
	unsigned selection,
	const char *type,
	size_t limit,
	int32_t *number)
{
	int error;

	(void)window;
	(void)selection;
	(void)limit;
	error = 0;
	if (strcmp(type, "text/html") == 0)
		error = fake_html_start;
	if (strcmp(type, "image/png") == 0)
		error = fake_png_start;
	if (strcmp(type, "application/x-keiland-web-data") == 0)
		error = fake_web_start;
	if (strcmp(type, "text/plain") == 0)
		error = fake_plain_start;
	if (error != 0)
		return error;
	if (fake_paste_count == FAKE_PASTES)
		return ENOMEM;
	memset(&fake_pastes[fake_paste_count], 0, sizeof(fake_pastes[0]));
	snprintf(fake_pastes[fake_paste_count].type, sizeof(fake_pastes[0].type), "%s", type);
	fake_paste_count++;
	*number = fake_paste_count;
	return 0;
}

/* The stand-in of kl_window_paste_data: what the paste was told to lend. */
int
kl_window_paste_data(
	const struct kl_window *window,
	int32_t number,
	const void **data,
	size_t *length)
{
	(void)window;
	if (number < 1 || number > fake_paste_count || fake_pastes[number - 1].ended != 0)
		return ENOENT;
	if (fake_pastes[number - 1].code != 0)
		return ENOENT;
	*data = fake_pastes[number - 1].data;
	*length = strlen(fake_pastes[number - 1].data);
	return 0;
}

/* The stand-in of kl_window_paste_end: counts each time a paste is let go. */
void
kl_window_paste_end(
	struct kl_window *window,
	int32_t number)
{
	(void)window;
	if (number < 1 || number > fake_paste_count) {
		check(0, "a paste that was never started is let go");
		return;
	}
	fake_pastes[number - 1].ended++;
}

/* The stand-in of the view's answer: records it, and may ask for another read. */
int
browser_view_clipboard_answer(
	struct browser_view *view,
	uint64_t id,
	int error,
	const struct browser_clipboard_item *items,
	size_t count)
{
	struct browser_clipboard_request request;
	size_t index;
	int status;

	(void)view;
	memset(&fake_last, 0, sizeof(fake_last));
	fake_last.id = id;
	fake_last.error = error;
	fake_last.count = count;
	for (index = 0U; index < count && index < SHELL_CLIPBOARD_TYPES; index++) {
		snprintf(fake_last.types[index], sizeof(fake_last.types[0]), "%s", items[index].type);
		snprintf(fake_last.data[index], sizeof(fake_last.data[0]), "%.*s", (int)items[index].length, (const char *)items[index].data);
	}
	fake_answers++;

	if (fake_again != NULL) {
		memset(&request, 0, sizeof(request));
		request.operation = BROWSER_CLIPBOARD_READ;
		request.id = fake_again_id;
		request.items = fake_wanted;
		request.item_count = 4U;
		request.limit = 1000U;
		status = shell_clipboard_ask(fake_again, fake_window, fake_view, &request);
		check(status == 0, "a read asked from inside an answer");
		fake_again = NULL;
	}
	return 0;
}

/* Starts a read of the four types (or of the given ones) for a view. */
static int
ask(
	struct shell_clipboard *clipboard,
	struct browser_view *view,
	uint64_t id,
	const struct browser_clipboard_item *items,
	size_t count)
{
	struct browser_clipboard_request request;

	memset(&request, 0, sizeof(request));
	request.operation = BROWSER_CLIPBOARD_READ;
	request.id = id;
	request.items = items;
	request.item_count = count;
	request.limit = 1000U;
	return shell_clipboard_ask(clipboard, fake_window, view, &request);
}

/* Asks a script's read of the four types, which waits for the person. */
static int
ask_read(
	struct shell_clipboard *clipboard,
	struct browser_view *view,
	uint64_t id)
{
	struct browser_clipboard_request request;

	memset(&request, 0, sizeof(request));
	request.operation = BROWSER_CLIPBOARD_ASK_READ;
	request.id = id;
	request.items = fake_wanted;
	request.item_count = 4U;
	request.limit = 1000U;
	return shell_clipboard_ask(clipboard, fake_window, view, &request);
}

/* A script's read: asked, allowed, refused, given up, and the next one. */
static void
test_ask_read(
	struct shell_clipboard *clipboard)
{
	static const struct browser_clipboard_item unknown[] = { { "text/uri-list", NULL, 0U } };
	struct browser_clipboard_request request;
	int error;

	/* Nothing is pasted before the person says yes; then each type is. */
	reset(clipboard);
	error = ask_read(clipboard, fake_view, 1U);
	check(error == 0 && fake_paste_count == 0 && fake_answers == 0, "no paste before the answer");
	check(shell_clipboard_asking(clipboard), "the read waits for the person");
	error = ask_read(clipboard, fake_view, 2U);
	check(error == EPERM && fake_answers == 0, "a second question is not asked");
	shell_clipboard_permit(clipboard, fake_window, 0);
	check(!shell_clipboard_asking(clipboard) && fake_paste_count == 4, "allowed: a paste of each type");
	end(clipboard, "text/html", 0, "<b>w</b>");
	end(clipboard, "image/png", 0, "PNG");
	end(clipboard, "application/x-keiland-web-data", 0, "{}");
	end(clipboard, "text/plain", 0, "words");
	check(fake_last.id == 1U && fake_last.error == 0 && fake_last.count == 4U, "the answer of four");
	all_let_go("an allowed read's pastes let go");

	/* A refusal is the answer, and nothing was pasted. */
	reset(clipboard);
	(void)ask_read(clipboard, fake_view, 3U);
	shell_clipboard_permit(clipboard, fake_window, EACCES);
	check(fake_answers == 1 && fake_last.id == 3U && fake_last.error == EACCES && fake_paste_count == 0, "a refused read");
	check(!shell_clipboard_asking(clipboard), "nothing waits after it");
	shell_clipboard_permit(clipboard, fake_window, 0);
	check(fake_answers == 1 && fake_paste_count == 0, "no read waits: nothing happens");

	/* An empty clipboard: the start's failure is the answer. */
	reset(clipboard);
	fake_html_start = ENOENT;
	fake_png_start = ENOENT;
	fake_web_start = ENOENT;
	fake_plain_start = ENOENT;
	(void)ask_read(clipboard, fake_view, 4U);
	shell_clipboard_permit(clipboard, fake_window, 0);
	check(fake_answers == 1 && fake_last.error == ENOENT && !shell_clipboard_asking(clipboard), "an empty clipboard");

	/* The pastes of an allowed read fail with the errors that are the person's words: told as another, at the start, at the end and with the window. */
	reset(clipboard);
	fake_html_start = EACCES;
	fake_png_start = ENOENT;
	fake_web_start = ENOENT;
	fake_plain_start = ENOENT;
	(void)ask_read(clipboard, fake_view, 12U);
	shell_clipboard_permit(clipboard, fake_window, 0);
	check(fake_answers == 1 && fake_last.error == EIO, "a start refused by the system is no refusal of the person's");
	reset(clipboard);
	(void)ask_read(clipboard, fake_view, 13U);
	shell_clipboard_permit(clipboard, fake_window, 0);
	end(clipboard, "text/html", EACCES, NULL);
	end(clipboard, "image/png", EACCES, NULL);
	end(clipboard, "application/x-keiland-web-data", EACCES, NULL);
	end(clipboard, "text/plain", ECANCELED, NULL);
	check(fake_answers == 1 && fake_last.error == EIO, "a cancelled paste is no closed question");
	reset(clipboard);
	(void)ask_read(clipboard, fake_view, 14U);
	shell_clipboard_permit(clipboard, fake_window, 0);
	shell_clipboard_fail(clipboard, fake_window);
	check(fake_answers == 1 && fake_last.error == EIO, "a replaced window is no closed question");
	all_let_go("the failed reads' pastes let go");

	/* Given up while it waits: cancelled, the view's, the window's or the window's replaced; no paste is let go. */
	reset(clipboard);
	(void)ask_read(clipboard, fake_view, 5U);
	memset(&request, 0, sizeof(request));
	request.operation = BROWSER_CLIPBOARD_CANCEL;
	request.id = 5U;
	(void)shell_clipboard_ask(clipboard, fake_window, fake_view, &request);
	check(!shell_clipboard_asking(clipboard) && fake_answers == 0, "a cancel ends the question");
	(void)ask_read(clipboard, fake_view, 6U);
	shell_clipboard_drop(clipboard, fake_window, fake_view);
	check(!shell_clipboard_asking(clipboard) && fake_answers == 0, "a view that goes ends it");
	(void)ask_read(clipboard, fake_view, 7U);
	shell_clipboard_close(clipboard, fake_window);
	check(!shell_clipboard_asking(clipboard) && fake_answers == 0, "a window that closes ends it");
	(void)ask_read(clipboard, fake_view, 8U);
	shell_clipboard_fail(clipboard, fake_window);
	check(!shell_clipboard_asking(clipboard) && fake_answers == 1 && fake_last.error == ECANCELED, "a replaced window fails it");
	check(fake_paste_count == 0, "no paste for a read that was never allowed");

	/* A read the program takes no type of is not asked about. */
	reset(clipboard);
	memset(&request, 0, sizeof(request));
	request.operation = BROWSER_CLIPBOARD_ASK_READ;
	request.id = 9U;
	request.items = unknown;
	request.item_count = 1U;
	error = shell_clipboard_ask(clipboard, fake_window, fake_view, &request);
	check(error == ENOTSUP && !shell_clipboard_asking(clipboard), "no type to paste");

	/* The answer of a refusal asks for the next read, which runs on its own. */
	reset(clipboard);
	(void)ask_read(clipboard, fake_view, 10U);
	fake_again = clipboard;
	fake_again_id = 11U;
	shell_clipboard_permit(clipboard, fake_window, EACCES);
	check(fake_answers == 1 && fake_paste_count == 4, "the next read started from the answer");
	end(clipboard, "text/html", 0, "a");
	end(clipboard, "image/png", 0, "b");
	end(clipboard, "application/x-keiland-web-data", 0, "c");
	end(clipboard, "text/plain", 0, "d");
	check(fake_answers == 2 && fake_last.id == 11U, "the next read answered");
	all_let_go("the next read's pastes let go");
}

/* Ends the paste of a type that was last started, with data or a failure. */
static void
end(
	struct shell_clipboard *clipboard,
	const char *type,
	int code,
	const char *data)
{
	int index;

	for (index = fake_paste_count - 1; index >= 0; index--) {
		if (strcmp(fake_pastes[index].type, type) == 0 && fake_pastes[index].ended == 0)
			break;
	}
	check(index >= 0, "a paste of the type is under way");
	if (index < 0)
		return;
	fake_pastes[index].code = code;
	fake_pastes[index].data = data;
	shell_clipboard_paste(clipboard, fake_window, index + 1, code);
}

/* Checks that every paste started was let go once. */
static void
all_let_go(
	const char *what)
{
	int index;

	for (index = 0; index < fake_paste_count; index++) {
		if (fake_pastes[index].ended != 1) {
			check(0, what);
			return;
		}
	}
	check(1, what);
}

/* Starts over with no pastes, no answers and every start succeeding. */
static void
reset(
	struct shell_clipboard *clipboard)
{
	memset(clipboard, 0, sizeof(*clipboard));
	memset(&fake_last, 0, sizeof(fake_last));
	fake_paste_count = 0;
	fake_answers = 0;
	fake_html_start = 0;
	fake_png_start = 0;
	fake_web_start = 0;
	fake_plain_start = 0;
	fake_again = NULL;
}

int
main(void)
{
	static struct shell_clipboard clipboard;
	static const struct browser_clipboard_item unknown[] = { { "text/uri-list", NULL, 0U } };
	static const struct browser_clipboard_item text_only[] = { { "text/plain", NULL, 0U } };
	struct browser_clipboard_request cancel;
	int error;

	/* Four types, ending out of order; the answer waits for the last and lists them in the table's order. */
	reset(&clipboard);
	error = ask(&clipboard, fake_view, 1U, fake_wanted, 4U);
	check(error == 0 && fake_paste_count == 4, "a paste of each type");
	end(&clipboard, "text/plain", 0, "words");
	end(&clipboard, "application/x-keiland-web-data", 0, "{}");
	end(&clipboard, "text/html", 0, "<b>w</b>");
	check(fake_answers == 0, "no answer before the last paste");
	end(&clipboard, "image/png", 0, "PNG");
	check(fake_answers == 1 && fake_last.id == 1U && fake_last.error == 0 && fake_last.count == 4U, "one answer of four");
	check(strcmp(fake_last.types[0], "text/html") == 0 && strcmp(fake_last.data[0], "<b>w</b>") == 0, "html first");
	check(strcmp(fake_last.types[1], "image/png") == 0 && strcmp(fake_last.data[1], "PNG") == 0, "the picture");
	check(strcmp(fake_last.types[3], "text/plain") == 0 && strcmp(fake_last.data[3], "words") == 0, "the text");
	all_let_go("four pastes let go");

	/* Some fail: the rest are answered. */
	reset(&clipboard);
	(void)ask(&clipboard, fake_view, 2U, fake_wanted, 4U);
	end(&clipboard, "text/html", ETIMEDOUT, NULL);
	end(&clipboard, "image/png", EFBIG, NULL);
	end(&clipboard, "application/x-keiland-web-data", 0, "{}");
	end(&clipboard, "text/plain", 0, "words");
	check(fake_last.error == 0 && fake_last.count == 2U, "two came");
	check(strcmp(fake_last.types[0], "application/x-keiland-web-data") == 0, "the web data came");
	all_let_go("failed pastes let go too");

	/* All fail: the text's failure; a type that could not start is left out. */
	reset(&clipboard);
	fake_web_start = ENOENT;
	(void)ask(&clipboard, fake_view, 3U, fake_wanted, 4U);
	check(fake_paste_count == 3, "the type that cannot start is left out");
	end(&clipboard, "text/html", ETIMEDOUT, NULL);
	end(&clipboard, "image/png", EFBIG, NULL);
	end(&clipboard, "text/plain", EBUSY, NULL);
	check(fake_last.error == EBUSY && fake_last.count == 0U, "the text's failure is told");
	all_let_go("all failed pastes let go");

	/* All fail without a text: the first type's failure. */
	reset(&clipboard);
	fake_plain_start = ENOENT;
	fake_web_start = ENOENT;
	(void)ask(&clipboard, fake_view, 4U, fake_wanted, 4U);
	end(&clipboard, "image/png", EFBIG, NULL);
	end(&clipboard, "text/html", ETIMEDOUT, NULL);
	check(fake_last.error == ETIMEDOUT, "the first type's failure is told");
	all_let_go("pastes without a text let go");

	/* Only the text starts. */
	reset(&clipboard);
	fake_html_start = ENOENT;
	fake_png_start = ENOTSUP;
	fake_web_start = ENOENT;
	(void)ask(&clipboard, fake_view, 5U, fake_wanted, 4U);
	end(&clipboard, "text/plain", 0, "words");
	check(fake_last.error == 0 && fake_last.count == 1U, "the text alone");
	all_let_go("the one paste let go");

	/* Nothing starts, and a type the program does not paste: reported, not answered. */
	reset(&clipboard);
	fake_html_start = ENOMEM;
	fake_png_start = ENOENT;
	fake_web_start = ENOENT;
	fake_plain_start = ENOENT;
	error = ask(&clipboard, fake_view, 6U, fake_wanted, 4U);
	check(error == ENOMEM && fake_answers == 0, "the first start failure is reported");
	error = ask(&clipboard, fake_view, 6U, unknown, 1U);
	check(error == ENOTSUP && fake_answers == 0, "a type the program does not paste");

	/* Only the text asked for, as an engine that takes text alone does. */
	reset(&clipboard);
	(void)ask(&clipboard, fake_view, 7U, text_only, 1U);
	check(fake_paste_count == 1, "one paste for the text alone");
	end(&clipboard, "text/plain", 0, "words");
	check(fake_last.count == 1U && strcmp(fake_last.data[0], "words") == 0, "the text answered");
	all_let_go("the text paste let go");

	/* The answer asks for the next read, which runs on its own. */
	reset(&clipboard);
	fake_again = &clipboard;
	fake_again_id = 9U;
	(void)ask(&clipboard, fake_view, 8U, text_only, 1U);
	end(&clipboard, "text/plain", 0, "words");
	check(fake_answers == 1 && fake_paste_count == 5, "the next read started from the answer");
	end(&clipboard, "text/html", 0, "a");
	end(&clipboard, "image/png", 0, "b");
	end(&clipboard, "application/x-keiland-web-data", 0, "c");
	end(&clipboard, "text/plain", 0, "d");
	check(fake_answers == 2 && fake_last.id == 9U && fake_last.count == 4U, "the next read answered");
	all_let_go("both reads let go");

	/* Cancel after some ends: every paste let go once, no answer, later inputs ignored. */
	reset(&clipboard);
	(void)ask(&clipboard, fake_view, 10U, fake_wanted, 4U);
	end(&clipboard, "text/html", 0, "a");
	memset(&cancel, 0, sizeof(cancel));
	cancel.operation = BROWSER_CLIPBOARD_CANCEL;
	cancel.id = 10U;
	error = shell_clipboard_ask(&clipboard, fake_window, fake_view, &cancel);
	check(error == 0 && fake_answers == 0, "cancel answers nothing");
	all_let_go("a cancelled read lets every paste go");
	shell_clipboard_paste(&clipboard, fake_window, 2, 0);
	check(fake_answers == 0, "an input after the cancel is ignored");
	shell_clipboard_paste(&clipboard, fake_window, 50, 0);
	check(fake_answers == 0, "another paste's input is ignored");

	/* Another view's reads stay when one view goes; the window's close lets all go. */
	reset(&clipboard);
	(void)ask(&clipboard, fake_view, 11U, fake_wanted, 4U);
	(void)ask(&clipboard, fake_other_view, 11U, text_only, 1U);
	end(&clipboard, "image/png", 0, "b");
	shell_clipboard_drop(&clipboard, fake_window, fake_view);
	check(fake_pastes[4].ended == 0, "the other view's read stays");
	shell_clipboard_close(&clipboard, fake_window);
	check(fake_answers == 0, "close answers nothing");
	all_let_go("drop and close let every paste go");

	/* The window is replaced: each read fails once. */
	reset(&clipboard);
	(void)ask(&clipboard, fake_view, 12U, fake_wanted, 4U);
	end(&clipboard, "text/plain", 0, "words");
	shell_clipboard_fail(&clipboard, fake_window);
	check(fake_answers == 1 && fake_last.error == ECANCELED && fake_last.id == 12U, "a replaced window's read fails");
	all_let_go("a failed read lets every paste go");

	/* A script's read. */
	test_ask_read(&clipboard);

	printf("browser-shell-clipboard-host-test: %d checks, %d failures\n", checks, failures);
	if (failures != 0) {
		printf("browser-shell-clipboard-host-test: FAIL\n");
		return 1;
	}
	printf("browser-shell-clipboard-host-test: PASS\n");
	return 0;
}
