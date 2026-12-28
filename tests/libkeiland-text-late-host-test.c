/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of what libkeiland's text input does with an input method's text
 * that was on its way while the program moved to another field: the real
 * text-input.c, with a stand-in of the compositor that counts the commits it
 * has read, as the protocol asks, and names that count in each done.  The
 * composed text, the commit and the deletion made for the field before are
 * dropped; the ones made for the field that has the text input now are given,
 * also when the program told it new states in between.
 *
 *   sh tests/libkeiland-text-late-host-test.sh
 */

#include "window.h"
#include "internal.h"

#include <wayland/text-input-unstable-v3-client-protocol.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most bytes of a case's inputs written as one text, and the commits typed in a row. */
#define SAID_MAX	512
#define TYPED		40

/* The window, its surface, and the text input's events. */
static struct kl_window window;
static int surface_object;
static const struct zwp_text_input_v3_listener *listener;

/* The commits the program sent, and how many of them the compositor has read. */
static uint32_t sent;
static uint32_t seen;

/* The checks done and failed. */
static unsigned checks;
static unsigned failures;

static void start(uint32_t commits);
static void ordinary(const char *text);
static void secret(void);
static void compose(const char *text);
static void commit(const char *text);
static void remove_before(uint32_t bytes);
static void gives(const char *expected, const char *what);
static void case_fields(void);
static void case_same_field(void);
static void case_typing(void);
static void case_secret(void);
static void case_focus(void);
static void case_wrap(void);
static void case_other_compositor(void);

/* The text input protocol's requests: only the commits count. */
void
zwp_text_input_v3_enable(struct zwp_text_input_v3 *input)
{
	(void)input;
}

void
zwp_text_input_v3_disable(struct zwp_text_input_v3 *input)
{
	(void)input;
}

void
zwp_text_input_v3_set_surrounding_text(struct zwp_text_input_v3 *input, const char *text, int32_t cursor, int32_t anchor)
{
	(void)input;
	(void)text;
	(void)cursor;
	(void)anchor;
}

void
zwp_text_input_v3_set_content_type(struct zwp_text_input_v3 *input, uint32_t hint, uint32_t purpose)
{
	(void)input;
	(void)hint;
	(void)purpose;
}

void
zwp_text_input_v3_set_cursor_rectangle(struct zwp_text_input_v3 *input, int32_t x, int32_t y, int32_t width, int32_t height)
{
	(void)input;
	(void)x;
	(void)y;
	(void)width;
	(void)height;
}

void
zwp_text_input_v3_commit(struct zwp_text_input_v3 *input)
{
	(void)input;
	sent++;
}

struct zwp_text_input_v3 *
zwp_text_input_manager_v3_get_text_input(struct zwp_text_input_manager_v3 *manager, struct wl_seat *seat)
{
	(void)manager;
	(void)seat;
	return (struct zwp_text_input_v3 *)&window;
}

int
zwp_text_input_v3_add_listener(struct zwp_text_input_v3 *input, const struct zwp_text_input_v3_listener *given, void *data)
{
	(void)input;
	(void)data;
	listener = given;
	return 0;
}

/* The window's units are its pixels here. */
void
keiui_window_units_rect(const struct kl_window *w, int32_t *x, int32_t *y, int32_t *width, int32_t *height)
{
	(void)w;
	(void)x;
	(void)y;
	(void)width;
	(void)height;
}

/* The part of a text that is told is all of it here. */
size_t
keiui_text_cut(const char *text, size_t *cursor, char *part, size_t size, size_t *length)
{
	(void)cursor;
	snprintf(part, size, "%s", text);
	*length = strlen(part);
	return 0;
}

/* The window's queue of inputs, as the window keeps it. */
struct kl_window_event *
keiui_window_push(struct kl_window *w, unsigned kind)
{
	struct kl_window_event *event;

	if (w->event_count == KEIUI_WINDOW_EVENTS)
		return NULL;
	event = &w->events[(w->event_first + w->event_count) % KEIUI_WINDOW_EVENTS];
	memset(event, 0, sizeof(*event));
	event->kind = kind;
	w->event_count++;
	return event;
}

int
main(void)
{
	/* The cases, each with a window of its own. */
	case_fields();
	case_same_field();
	case_typing();
	case_secret();
	case_focus();
	case_wrap();
	case_other_compositor();

	/* Reports the counts and the exit status. */
	printf("libkeiland-text-late-host-test: %u checks, %u failed\n", checks, failures);
	if (failures != 0U)
		return 1;

	/* Succeeded: every check passed. */
	return 0;
}

/* Makes a window whose text input has the keyboard, after a number of commits, with an ordinary field told to the compositor. */
static void
start(
	uint32_t commits)
{
	/* A window on its surface, its text input heard. */
	memset(&window, 0, sizeof(window));
	window.surface = (struct wl_surface *)&surface_object;
	window.seat = (struct wl_seat *)&window;
	window.text_manager = (struct zwp_text_input_manager_v3 *)&window;

	/* Keiland's own compositor, told by its input mode. */
	window.input_mode = (void *)&window;
	window.text_commits = commits;
	sent = commits;
	keiui_text_input_start(&window);
	listener->enter(&window, NULL, window.surface);

	/* The first field, which the compositor has read. */
	ordinary("one");
	seen = sent;
	gives("", "a new field gives nothing");
}

/* Moves to another ordinary field as a program does: the text input off, the field told, and on. */
static void
ordinary(
	const char *text)
{
	kl_window_text_input(&window, 0);
	kl_window_text_context(&window, text, strlen(text), strlen(text), 0U, KL_TEXT_PURPOSE_NORMAL);
	kl_window_text_input(&window, 1);
}

/* Moves to a password field as a program does: told with its content type, without turning the text input off. */
static void
secret(void)
{
	kl_window_text_context(&window, NULL, 0U, 0U, KL_TEXT_HINT_HIDDEN | KL_TEXT_HINT_SENSITIVE, KL_TEXT_PURPOSE_PASSWORD);
	kl_window_text_input(&window, 1);
}

/* The compositor sends a composed text, for the commits it has read. */
static void
compose(
	const char *text)
{
	int32_t length;

	length = (int32_t)strlen(text);
	listener->preedit_string(&window, NULL, text, length, length);
	listener->done(&window, NULL, seen);
}

/* The compositor sends a text to commit, with nothing composed after it. */
static void
commit(
	const char *text)
{
	listener->preedit_string(&window, NULL, NULL, 0, 0);
	listener->commit_string(&window, NULL, text);
	listener->done(&window, NULL, seen);
}

/* The compositor sends a deletion before the caret. */
static void
remove_before(
	uint32_t bytes)
{
	listener->preedit_string(&window, NULL, NULL, 0, 0);
	listener->delete_surrounding_text(&window, NULL, bytes, 0U);
	listener->done(&window, NULL, seen);
}

/* Takes the inputs queued for the program and compares them with the expected ones. */
static void
gives(
	const char *expected,
	const char *what)
{
	char said[SAID_MAX];
	const struct kl_window_event *event;
	size_t used;
	int order;

	/* Each input as a word. */
	said[0] = '\0';
	while (window.event_count > 0U) {
		event = &window.events[window.event_first % KEIUI_WINDOW_EVENTS];
		used = strlen(said);
		if (event->kind == KL_WINDOW_TEXT_PREEDIT)
			snprintf(said + used, sizeof(said) - used, "compose(%s)", event->text);
		else if (event->kind == KL_WINDOW_TEXT_COMMIT)
			snprintf(said + used, sizeof(said) - used, "commit(%s)", event->text);
		else if (event->kind == KL_WINDOW_TEXT_DELETE)
			snprintf(said + used, sizeof(said) - used, "delete(%u)", (unsigned)event->before);
		window.event_first = (window.event_first + 1U) % KEIUI_WINDOW_EVENTS;
		window.event_count--;
	}

	/* The same, or a failure that says both. */
	checks++;
	order = strcmp(said, expected);
	if (order == 0)
		return;
	failures++;
	printf("FAIL: %s\n  given    \"%s\"\n  expected \"%s\"\n", what, said, expected);
}

/* What was made for the field before is dropped; what is made for the new one is given. */
static void
case_fields(void)
{
	start(0U);
	compose("ka");
	gives("compose(ka)", "a composed text of the field");

	/* The program moves on; the compositor has not read it yet. */
	ordinary("two");
	compose("kan");
	gives("", "a composed text for the field before");
	commit("KAN");
	gives("", "a commit for the field before");
	remove_before(3U);
	gives("", "a deletion for the field before");

	/* It has read that the text input went off, and not yet that it is on again. */
	seen = sent - 1U;
	commit("KAN");
	gives("", "a commit from between the fields");

	/* It has read all: a dropped text leaves nothing behind. */
	seen = sent;
	compose("");
	gives("", "no composed text left to end");
	compose("ji");
	gives("compose(ji)", "a composed text of the new field");
	commit("JI");
	gives("commit(JI)compose()", "a commit of the new field");
	remove_before(2U);
	gives("delete(2)", "a deletion in the new field");
}

/* Within one field a text for an older state is taken. */
static void
case_same_field(void)
{
	start(0U);
	kl_window_text_cursor(&window, 10, 10, 1, 16);
	kl_window_text_context(&window, "onek", 4U, 4U, 0U, KL_TEXT_PURPOSE_NORMAL);
	compose("ka");
	gives("compose(ka)", "a composed text after a new caret and text");
	kl_window_text_context(&window, "oneK", 4U, 4U, 0U, KL_TEXT_PURPOSE_URL);
	commit("KA");
	gives("commit(KA)compose()", "a commit after the field was told as another kind of text");
	kl_window_text_input(&window, 1);
	remove_before(2U);
	gives("delete(2)", "asking again for what is on moves nothing");
}

/* A fast typist in one field: the program answers each text with a new state, which the compositor reads much later. */
static void
case_typing(void)
{
	char text[TYPED + 1];
	char expected[SAID_MAX];
	int index;

	start(0U);
	for (index = 0; index < TYPED; index++) {
		compose("n");
		gives("compose(n)", "a composed text of a fast typist");
		commit("N");
		gives("commit(N)compose()", "a commit of a fast typist");

		/* The program's answer: the text with one more character, and the caret after it. */
		memset(text, 'N', (size_t)index + 1U);
		text[index + 1] = '\0';
		kl_window_text_context(&window, text, (size_t)index + 1U, (size_t)index + 1U, 0U, KL_TEXT_PURPOSE_NORMAL);
		kl_window_text_cursor(&window, 10 + index, 10, 1, 16);
	}

	/* The compositor is all those states behind, and two texts in one go lose nothing either. */
	checks++;
	if (sent - seen != 2U * TYPED) {
		failures++;
		printf("FAIL: the states told while typing: %u\n", (unsigned)(sent - seen));
	}
	commit("A");
	commit("B");
	snprintf(expected, sizeof(expected), "commit(A)commit(B)");
	gives(expected, "two commits before the program reads one");
}

/* Into a password field and out of it, where the text input is not turned off. */
static void
case_secret(void)
{
	start(0U);
	compose("hi");
	gives("compose(hi)", "a composed text before the password");
	secret();
	commit("HI");
	gives("", "a commit for the field before the password");
	seen = sent;
	kl_window_text_cursor(&window, 20, 10, 1, 16);
	commit("p");
	gives("commit(p)compose()", "a commit in the password field, after its caret moved");

	/* Out again: the content type is told anew, and the text input stays on. */
	kl_window_text_context(&window, "two", 3U, 3U, 0U, KL_TEXT_PURPOSE_NORMAL);
	commit("q");
	gives("", "a commit for the password field");
	seen = sent;
	compose("a");
	gives("compose(a)", "a composed text after the password");
}

/* The window loses the keyboard: what is composed is committed to its field before it leaves. */
static void
case_focus(void)
{
	start(0U);
	compose("ka");
	gives("compose(ka)", "a composed text before the window loses the keyboard");
	kl_window_text_cursor(&window, 20, 10, 1, 16);
	commit("ka");
	listener->leave(&window, NULL, window.surface);
	gives("commit(ka)compose()", "the commit sent before the leave");
	listener->enter(&window, NULL, window.surface);
	seen = sent;
	compose("n");
	gives("compose(n)", "a composed text after the keyboard is back");
}

/* The count of the commits goes round. */
static void
case_wrap(void)
{
	/* A field before the end of the count, whose states go past it. */
	start(UINT32_MAX - 3U);
	kl_window_text_cursor(&window, 10, 10, 1, 16);
	kl_window_text_cursor(&window, 11, 10, 1, 16);
	kl_window_text_cursor(&window, 12, 10, 1, 16);
	seen = sent;
	commit("a");
	gives("commit(a)", "a commit of the field, the count gone round");

	/* A field that ends before it, the next one after it. */
	start(UINT32_MAX - 2U);
	ordinary("two");
	commit("KA");
	gives("", "a commit for the field before, the count gone round");
	seen = sent;
	commit("n");
	gives("commit(n)", "a commit of the new field, the count gone round");
}

/* Another compositor, which does not count what a window commits after it lost the keyboard: its texts are still taken. */
static void
case_other_compositor(void)
{
	start(0U);
	window.input_mode = NULL;
	listener->leave(&window, NULL, window.surface);

	/* The commits made at the leave are never counted. */
	seen = sent;
	if (seen > 0U)
		seen--;
	gives("", "nothing composed when the window lost the keyboard");
	listener->enter(&window, NULL, window.surface);
	compose("n");
	gives("compose(n)", "a composed text on a compositor that counts fewer commits");
	commit("N");
	gives("commit(N)compose()", "a commit on a compositor that counts fewer commits");
}
