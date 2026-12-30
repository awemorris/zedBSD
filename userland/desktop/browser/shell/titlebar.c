/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The window's titlebar in the compositor: back,
 * forward, reload, and the location of the page: a box with its URL, which
 * the compositor turns into a field when it is pressed (KL_BREADCRUMB_BOXED;
 * the parts of its path with an older compositor).
 *
 * The compositor draws the controls and edits the field; this file declares
 * them on the window (libkeiland's controls; the compositor's titlebar object
 * in transactions before) with the browser's state, and queues what the
 * window hears from them (a control's KL_WINDOW_ACTION, the field's
 * KL_WINDOW_CONTROL_DONE) for the main loop.  A compositor without the
 * titlebar leaves the window with the compositor's plain titlebar and the
 * keyboard's shortcuts.
 *
 * What is typed into the location's field and left there, not opened, is
 * kept for its tab (struct shell_typed) and stands in the field in the URL's
 * place; Enter, Esc, a history button, a reload or another location shown
 * drops it.  It may be secret and goes into no line.
 *
 * While a sign-in code that came by mail is offered, a control at the front,
 * "Code 482913", types it into the page.  Once a file was downloaded, the
 * control "Downloads" at the end shows the folder of the downloads.
 */

#include "shell/internal.h"
#include "shell/log.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most parts of a path the location shows. */
#define TITLEBAR_PARTS		32U

/* The scheme put before the location's text when it is a file's path (a URL keeps its own). */
#define TITLEBAR_FILE_SCHEME	"file://"

/* The mark that ends a URL shown cut: an ellipsis (U+2026) in UTF-8. */
#define TITLEBAR_ELLIPSIS	"\xe2\x80\xa6"

/* What the location's field says while it is empty. */
#define TITLEBAR_PLACEHOLDER	"URL or file path"

/* The controls, in their order: ID, role, priority, group, label and action. */
static const struct kl_control_entry titlebar_controls[] = {
	{ SHELL_CONTROL_BACK, KL_CONTROL_BACK, KL_PRIORITY_PRIMARY, 0U, "Back", SHELL_TITLEBAR_ACTION + SHELL_CONTROL_BACK },
	{ SHELL_CONTROL_FORWARD, KL_CONTROL_FORWARD, KL_PRIORITY_PRIMARY, 0U, "Forward", SHELL_TITLEBAR_ACTION + SHELL_CONTROL_FORWARD },
	{ SHELL_CONTROL_RELOAD, KL_CONTROL_RELOAD, KL_PRIORITY_NORMAL, 0U, "Reload", SHELL_TITLEBAR_ACTION + SHELL_CONTROL_RELOAD },
	{ SHELL_CONTROL_LOCATION, KL_CONTROL_BREADCRUMB, KL_PRIORITY_NORMAL, 0U, "Location", SHELL_TITLEBAR_ACTION + SHELL_CONTROL_LOCATION }
};

/* The most controls: the browser's own, the sign-in code's before them and Downloads after them. */
#define TITLEBAR_CONTROLS_MAX	6U

/* The control of the downloads, put after the others once there is one. */
static const struct kl_control_entry titlebar_downloads =
	{ SHELL_CONTROL_DOWNLOADS, KL_CONTROL_GENERIC, KL_PRIORITY_NORMAL, 0U, "Downloads", SHELL_TITLEBAR_ACTION + SHELL_CONTROL_DOWNLOADS };

static int titlebar_declare(struct shell_titlebar *titlebar);
static void titlebar_queue(struct shell_titlebar *titlebar, int kind, uint32_t id, uint32_t detail, const char *text);
static int titlebar_state(struct shell_titlebar *titlebar, int can_back, int can_forward, const char *path, const char *typed);
static int titlebar_location(const char *path, char **url);
static int titlebar_show_url(struct shell_titlebar *titlebar, const char *url);
static char *titlebar_cut(const char *url, size_t most);
static size_t titlebar_scheme_length(const char *location);
static unsigned titlebar_box_value(const struct shell_titlebar *titlebar);
static int titlebar_is_system_path(const char *location, int *share);

/*
 * Declares the window's titlebar controls; the window gives the titlebar
 * what is done with them.
 *
 * Returns 0, or an errno value (ENOTSUP for a compositor without the
 * titlebar).
 */
int
shell_titlebar_open(
	struct shell_titlebar *titlebar,
	struct shell_window *window)
{
	int error;

	/* Nothing yet, and no load. */
	memset(titlebar, 0, sizeof(*titlebar));
	titlebar->progress = -1;

	/* The controls, in their order. */
	error = kl_window_set_controls(window->kui, titlebar_controls, sizeof(titlebar_controls) / sizeof(titlebar_controls[0]));
	if (error != 0)
		return error;

	/* Succeeded: the titlebar is the compositor's to show, and the window's inputs from it come here. */
	titlebar->kui = window->kui;
	window->titlebar = titlebar;
	return 0;
}

/*
 * Shows the browser's state: whether the history goes back and forward,
 * the path of the page shown, and what was typed into the field and left
 * there (NULL for none), which takes the URL's place in it.
 */
int
shell_titlebar_show(
	struct shell_titlebar *titlebar,
	int can_back,
	int can_forward,
	const char *path,
	const char *typed)
{
	int error;
	char url_room[SHELL_LOG_URL_ROOM];
	const char *said;

	/* Without a titlebar nothing is shown. */
	if (titlebar->kui == NULL)
		return 0;

	/* The state. */
	error = titlebar_state(titlebar, can_back, can_forward, path, typed);
	if (error != 0)
		return error;

	/* The line the tests read. */
	said = shell_log_url(url_room, path);
	printf("ZBROWSER TITLEBAR back=%d forward=%d path=%s\n", can_back, can_forward, said);
	fflush(stdout);

	/* Succeeded: the titlebar shows the state. */
	return 0;
}

/*
 * Shows how far a load has come in the location's box, in thousandths (-1
 * for none); the same value again changes nothing.
 */
void
shell_titlebar_progress(
	struct shell_titlebar *titlebar,
	int progress)
{
	int error;

	/* Without a titlebar, or with no change, nothing is done. */
	if (titlebar->kui == NULL || progress == titlebar->progress)
		return;
	titlebar->progress = progress;

	/* The box with its load (an older compositor shows the box alone; one without boxes, nothing). */
	error = kl_window_set_control_value(titlebar->kui, SHELL_CONTROL_LOCATION, titlebar_box_value(titlebar));
	if (error != 0 && error != ENOTSUP) {
		printf("ZBROWSER ERROR titlebar-progress error=%d\n", error);
		fflush(stdout);
	}

	/* The line the tests read. */
	printf("ZBROWSER PROGRESS value=%d\n", progress);
	fflush(stdout);
}

/*
 * Turns the location into a field for editing the URL, and gives it the
 * keyboard.
 */
int
shell_titlebar_edit_location(
	struct shell_titlebar *titlebar)
{
	int error;

	/* Without a titlebar there is no field. */
	if (titlebar->kui == NULL)
		return ENOTSUP;

	/* The field takes the keyboard. */
	error = kl_window_focus_control_mode(titlebar->kui, SHELL_CONTROL_LOCATION, KL_FOCUS_EDIT);
	if (error != 0)
		return error;

	/* Succeeded: the URL can be edited. */
	return 0;
}

/*
 * Offers a sign-in code as a control at the front of the titlebar with a
 * label, or (NULL) takes the offer away: the controls are declared again,
 * so the caller shows the browser's state after.
 *
 * Returns 0, or an errno value (ENOTSUP without a titlebar).
 */
int
shell_titlebar_offer_code(
	struct shell_titlebar *titlebar,
	const char *label)
{
	char held[sizeof(titlebar->code_label)];
	int offered;
	int error;

	/* Without a titlebar there is nowhere to offer it. */
	if (titlebar->kui == NULL)
		return ENOTSUP;

	/* What is offered now, kept in case the declaring fails. */
	offered = titlebar->code;
	memcpy(held, titlebar->code_label, sizeof(held));
	titlebar->code = 0;
	if (label != NULL) {
		(void)snprintf(titlebar->code_label, sizeof(titlebar->code_label), "%s", label);
		titlebar->code = 1;
	}

	/* Declared again. */
	error = titlebar_declare(titlebar);
	if (error != 0) {
		titlebar->code = offered;
		memcpy(titlebar->code_label, held, sizeof(held));
		return error;
	}

	/* The line the tests read (not the code). */
	printf("ZBROWSER TITLEBAR code=%d\n", label != NULL);
	fflush(stdout);
	return 0;
}

/*
 * Puts the Downloads control at the end of the titlebar; nothing changes
 * when it is there.  The controls are declared again, so the caller shows
 * the browser's state after.
 *
 * Returns 0, or an errno value (ENOTSUP without a titlebar).
 */
int
shell_titlebar_offer_downloads(
	struct shell_titlebar *titlebar)
{
	int error;

	/* Without a titlebar there is nowhere to put it. */
	if (titlebar->kui == NULL)
		return ENOTSUP;

	/* Once is enough. */
	if (titlebar->downloads)
		return 0;

	/* Declared again with it. */
	titlebar->downloads = 1;
	error = titlebar_declare(titlebar);
	if (error != 0) {
		titlebar->downloads = 0;
		return error;
	}

	/* The line the tests read. */
	printf("ZBROWSER TITLEBAR downloads=1\n");
	fflush(stdout);
	return 0;
}

/*
 * Takes the oldest thing done with the titlebar and not yet carried out;
 * returns 1, or 0 when nothing waits.  The event's text is the caller's to
 * free.
 */
int
shell_titlebar_take(
	struct shell_titlebar *titlebar,
	struct shell_titlebar_event *event)
{
	/* Nothing waits. */
	if (titlebar->event_count == 0U)
		return 0;

	/* The oldest leaves the queue. */
	*event = titlebar->events[0];
	titlebar->event_count--;
	memmove(titlebar->events, titlebar->events + 1, titlebar->event_count * sizeof(titlebar->events[0]));

	/* Succeeded: an event to carry out. */
	return 1;
}

/*
 * Takes the oldest thing done with the titlebar when it is the location
 * field's (its text changed, or its editing ended), before the page's inputs
 * are carried out; returns 1, or 0 when the queue is empty or starts with a
 * control chosen.  The event's text is the caller's to free.
 */
int
shell_titlebar_take_field(
	struct shell_titlebar *titlebar,
	struct shell_titlebar_event *event)
{
	int taken;

	/* Nothing waits, or a control chosen is first: it waits for the page's inputs. */
	if (titlebar->event_count == 0U)
		return 0;
	if (titlebar->events[0].kind == SHELL_TITLEBAR_ACTIVATED)
		return 0;

	/* The field's event leaves the queue. */
	taken = shell_titlebar_take(titlebar, event);

	/* Succeeded: whether there was one. */
	return taken;
}

/*
 * Notes that the field's text changed while a tab was in front: the first
 * change of an editing names the tab the editing's end belongs to.
 */
void
shell_titlebar_typing(
	struct shell_titlebar *titlebar,
	struct shell_tab *tab)
{
	/* A later change of the same editing keeps the tab it began on. */
	if (titlebar->typing)
		return;

	/* The editing is under way, on this tab. */
	titlebar->typing = 1;
	titlebar->typing_tab = tab;
}

/*
 * Ends the note of the editing under way and returns the tab it belongs to:
 * the one its text first changed on (NULL once that tab is closed), or
 * front when the text never changed.
 */
struct shell_tab *
shell_titlebar_typing_end(
	struct shell_titlebar *titlebar,
	struct shell_tab *front)
{
	struct shell_tab *tab;

	/* A text that never changed belongs to the tab in front. */
	tab = front;
	if (titlebar->typing)
		tab = titlebar->typing_tab;

	/* No editing is under way any more. */
	titlebar->typing = 0;
	titlebar->typing_tab = NULL;

	/* Succeeded: the editing's tab. */
	return tab;
}

/*
 * Forgets a tab that closes: an editing that began on it stays under way,
 * so that the text its end brings goes to no other tab.
 */
void
shell_titlebar_tab_gone(
	struct shell_titlebar *titlebar,
	const struct shell_tab *tab)
{
	/* Another tab's editing is left alone. */
	if (titlebar->typing_tab != tab)
		return;

	/* The editing has no tab to give its text to. */
	titlebar->typing_tab = NULL;
}

/*
 * Keeps what was typed into the location's field and left there, over the
 * location it was typed over; what was held before is dropped.  Nothing is
 * held for a NULL text, for the very URL the field shows for that location,
 * or without memory.
 *
 * Returns 1 when what the field shows may have changed (something was held
 * before or is now), else 0.
 */
int
shell_typed_keep(
	struct shell_typed *typed,
	const char *location,
	const char *text)
{
	char *url;
	int held;
	int differs;
	int error;

	/* What was held goes first; whether there was anything is told. */
	held = 0;
	if (typed->text != NULL)
		held = 1;
	shell_typed_drop(typed);

	/* Nothing to keep. */
	if (text == NULL)
		return held;

	/* The URL the field shows for the location; without memory nothing is held. */
	error = titlebar_location(location, &url);
	if (error != 0)
		return held;

	/* The very URL is not a text of the user's own. */
	differs = strcmp(text, url);
	free(url);
	if (differs == 0)
		return held;

	/* Copies of the text and of the location it was typed over. */
	typed->text = strdup(text);
	if (typed->text == NULL)
		return held;
	typed->location = strdup(location);
	if (typed->location == NULL) {
		shell_typed_drop(typed);
		return held;
	}

	/* Succeeded: the text is held, so the field shows it. */
	return 1;
}

/*
 * Returns the text to show in the field of a tab at a location: what is
 * held when it was typed over that location, else NULL, and a text typed
 * over another location is dropped.  The text is lent until the tab's
 * struct shell_typed is changed.
 */
const char *
shell_typed_shown(
	struct shell_typed *typed,
	const char *location)
{
	int differs;

	/* Nothing is held. */
	if (typed->text == NULL)
		return NULL;

	/* A page that moved on leaves what was typed over it behind. */
	differs = strcmp(typed->location, location);
	if (differs != 0) {
		shell_typed_drop(typed);
		return NULL;
	}

	/* Succeeded: the held text. */
	return typed->text;
}

/*
 * Frees what was typed and left, and leaves nothing held.
 */
void
shell_typed_drop(
	struct shell_typed *typed)
{
	/* The copies go; none is left to free again. */
	free(typed->text);
	free(typed->location);
	typed->text = NULL;
	typed->location = NULL;
}

/*
 * Queues what the window heard from the titlebar: a control chosen (its
 * action, with a breadcrumb's part in begin), a change of the location
 * field's text, or the end of the location's editing (how in code, with its
 * text).
 */
void
shell_titlebar_post(
	struct shell_titlebar *titlebar,
	const struct kl_window_event *event)
{
	const char *text;
	const struct shell_titlebar_event *last;
	uint32_t detail;

	/* A control chosen: its ID from its action. */
	if (event->kind == KL_WINDOW_ACTION) {
		if (event->code <= SHELL_TITLEBAR_ACTION)
			return;
		titlebar_queue(titlebar, SHELL_TITLEBAR_ACTIVATED, event->code - SHELL_TITLEBAR_ACTION, (uint32_t)event->begin, "");
		return;
	}

	/* The field's text changed: only that it did is queued (the text comes when the editing ends). */
	if (event->kind == KL_WINDOW_CONTROL_TEXT) {
		/* One waiting at the end says it already: keys typed do not fill the queue. */
		if (titlebar->event_count != 0U) {
			last = &titlebar->events[titlebar->event_count - 1U];
			if (last->kind == SHELL_TITLEBAR_TYPED && last->id == (uint32_t)event->id)
				return;
		}

		/* Queued with no text. */
		titlebar_queue(titlebar, SHELL_TITLEBAR_TYPED, (uint32_t)event->id, 0U, "");
		return;
	}

	/* The field's editing ended, and how: its whole text, which the input's own may have cut. */
	if (event->kind == KL_WINDOW_CONTROL_DONE) {
		text = kl_window_control_text(titlebar->kui, event);
		if (text == NULL) {
			/* A text that is gone is left alone: a cut URL would open another page. */
			printf("ZBROWSER ERROR titlebar-text lost\n");
			fflush(stdout);
			return;
		}

		/* The cut URL left as it was shown opens nothing (it is not the page's URL): its end is told as one given up. */
		detail = event->code;
		if (titlebar->cut != NULL && strcmp(text, titlebar->cut) == 0)
			detail = KL_TEXT_CANCELLED;

		/* The event with the text. */
		titlebar_queue(titlebar, SHELL_TITLEBAR_DONE, (uint32_t)event->id, detail, text);
	}
}

/*
 * Takes the controls away (before the window goes).
 */
void
shell_titlebar_close(
	struct shell_titlebar *titlebar)
{
	unsigned index;

	/* The texts of the events not taken. */
	for (index = 0U; index < titlebar->event_count; index++)
		free(titlebar->events[index].text);

	/* The cut URL the field was given. */
	free(titlebar->cut);

	/* The controls go with the window; nothing is left here. */
	memset(titlebar, 0, sizeof(*titlebar));
}

/* Declares the controls the titlebar has now; returns 0 or an errno value. */
static int
titlebar_declare(
	struct shell_titlebar *titlebar)
{
	struct kl_control_entry entries[TITLEBAR_CONTROLS_MAX];
	size_t count;
	size_t index;
	int error;

	/* The code's control first, while there is one. */
	count = 0;
	if (titlebar->code) {
		memset(&entries[count], 0, sizeof(entries[count]));
		entries[count].id = SHELL_CONTROL_CODE;
		entries[count].role = KL_CONTROL_GENERIC;
		entries[count].priority = KL_PRIORITY_PRIMARY;
		entries[count].label = titlebar->code_label;
		entries[count].action = SHELL_TITLEBAR_ACTION + SHELL_CONTROL_CODE;
		count++;
	}

	/* The browser's own controls. */
	for (index = 0; index < sizeof(titlebar_controls) / sizeof(titlebar_controls[0]); index++) {
		entries[count] = titlebar_controls[index];
		count++;
	}

	/* The downloads' last, once there is one. */
	if (titlebar->downloads) {
		entries[count] = titlebar_downloads;
		count++;
	}

	/* Declared. */
	error = kl_window_set_controls(titlebar->kui, entries, count);
	if (error != 0)
		return error;

	/* Succeeded: the controls are these. */
	return 0;
}

/* Puts an event at the end of the queue; a full queue drops it. */
static void
titlebar_queue(
	struct shell_titlebar *titlebar,
	int kind,
	uint32_t id,
	uint32_t detail,
	const char *text)
{
	struct shell_titlebar_event *event;
	char *copy;

	/* A full queue drops the event (sixteen in one round). */
	if (titlebar->event_count == SHELL_TITLEBAR_EVENTS)
		return;

	/* The event's own copy of the text; without memory the event is dropped. */
	copy = strdup(text);
	if (copy == NULL) {
		printf("ZBROWSER ERROR titlebar-event error=%d\n", ENOMEM);
		fflush(stdout);
		return;
	}

	/* The event. */
	event = &titlebar->events[titlebar->event_count];
	event->kind = kind;
	event->id = id;
	event->detail = detail;
	event->text = copy;
	titlebar->event_count++;
}

/* Shows the history's steps and the page's location; returns 0 or an errno value. */
static int
titlebar_state(
	struct shell_titlebar *titlebar,
	int can_back,
	int can_forward,
	const char *path,
	const char *typed)
{
	const char *parts[TITLEBAR_PARTS];
	const char *shown;
	char copy[SHELL_TITLEBAR_PARTS_TEXT];
	char *url;
	size_t scheme_length;
	size_t count;
	size_t index;
	int share;
	unsigned back;
	unsigned forward;
	char *part;
	char *next;
	int error;

	/* The URL the field edits, whole. */
	error = titlebar_location(path, &url);
	if (error != 0)
		return error;

	/*
	 * The parts are made from a copy of the location cut to what parts
	 * take: a Windows path with its separators turned, and a URL's scheme
	 * left out.
	 */
	snprintf(copy, sizeof(copy), "%s", path);
	if (titlebar_is_system_path(path, &share)) {
		scheme_length = 0;
		for (index = 0; copy[index] != '\0'; index++) {
			if (copy[index] == '\\')
				copy[index] = '/';
		}
	} else {
		scheme_length = titlebar_scheme_length(path);
	}

	/* The parts after the scheme, between the slashes (the first ones give way when there are too many): a URL's host, then its path's. */
	memmove(copy, copy + scheme_length, strlen(copy + scheme_length) + 1U);
	count = 0;
	part = copy;
	while (part != NULL && *part != '\0') {
		next = strchr(part, '/');
		if (next != NULL) {
			*next = '\0';
			next++;
		}

		/* A part that is not empty is shown, the first one giving way when the list is full. */
		if (*part != '\0') {
			if (count == TITLEBAR_PARTS) {
				memmove(parts, parts + 1, (TITLEBAR_PARTS - 1U) * sizeof(parts[0]));
				count--;
			}

			/* The part goes at the end. */
			parts[count] = part;
			count++;
		}

		/* The part after it. */
		part = next;
	}

	/* The history's steps. */
	back = KL_ACTION_DISABLED;
	if (can_back)
		back = 0U;
	forward = KL_ACTION_DISABLED;
	if (can_forward)
		forward = 0U;
	error = kl_window_set_action_state(titlebar->kui, SHELL_TITLEBAR_ACTION + SHELL_CONTROL_BACK, back);
	if (error == 0)
		error = kl_window_set_action_state(titlebar->kui, SHELL_TITLEBAR_ACTION + SHELL_CONTROL_FORWARD, forward);

	/* The field takes the URL, or what was typed and left in its place. */
	shown = url;
	if (typed != NULL)
		shown = typed;

	/* The location's parts and the field's text. */
	if (error == 0)
		error = kl_window_set_control_parts(titlebar->kui, SHELL_CONTROL_LOCATION, parts, count);
	if (error == 0)
		error = titlebar_show_url(titlebar, shown);
	free(url);
	if (error != 0)
		return error;

	/*
	 * The location is always a box with the URL, which a press edits, as
	 * a browser's address field; an older
	 * compositor (ENOTSUP) shows the parts.
	 */
	error = kl_window_set_control_value(titlebar->kui, SHELL_CONTROL_LOCATION, titlebar_box_value(titlebar));
	if (error != 0 && error != ENOTSUP)
		return error;

	/* Succeeded: the titlebar shows the state. */
	return 0;
}

/*
 * Gives in *url the URL the location's field edits, whole; the caller frees
 * it.  A location with a scheme (https:, about:, file:) is a URL, edited as
 * it is; any other is a file's path, edited as a file: URL (an https:
 * page's URL takes no file:// before it).  A Windows path (a drive's,
 * "Z:\x", or a network share's) is also a file's path, shown as the URL it
 * opens as: file:///Z:/x, with the separators turned (file://host/x for a
 * share).  A page with no location yet (a new tab's) has none to show, not
 * a scheme alone.  Returns 0 or ENOMEM.
 */
static int
titlebar_location(
	const char *path,
	char **url)
{
	size_t size;
	size_t index;
	char *whole;
	int share;
	int system_path;

	/* Room for the location, the scheme and a slash. */
	size = strlen(path) + sizeof(TITLEBAR_FILE_SCHEME) + 1U;
	whole = malloc(size);
	if (whole == NULL)
		return ENOMEM;

	/* The URL the location is edited as. */
	system_path = titlebar_is_system_path(path, &share);
	if (system_path && share) {
		snprintf(whole, size, "file:%s", path);
	} else if (system_path) {
		snprintf(whole, size, "%s/%s", TITLEBAR_FILE_SCHEME, path);
	} else if (path[0] == '\0' || titlebar_scheme_length(path) != 0U) {
		snprintf(whole, size, "%s", path);
	} else {
		snprintf(whole, size, "%s%s", TITLEBAR_FILE_SCHEME, path);
	}

	/* A Windows path's separators are turned. */
	for (index = 0; system_path && whole[index] != '\0'; index++) {
		if (whole[index] == '\\')
			whole[index] = '/';
	}

	/* Succeeded: the URL, whole. */
	*url = whole;
	return 0;
}

/*
 * Shows the location's URL in its field.  A URL the field does not take
 * whole (longer than SHELL_TITLEBAR_TEXT holds, or than
 * SHELL_TITLEBAR_TEXT_OLD holds with an older compositor) is shown cut at a
 * character, ending in an ellipsis, and that text is kept in cut, so that
 * an editing that did not change it opens nothing.  Returns 0 or an errno
 * value.
 */
static int
titlebar_show_url(
	struct shell_titlebar *titlebar,
	const char *url)
{
	size_t length;
	size_t most;
	char *shown;
	int error;

	/* Nothing is shown cut yet. */
	free(titlebar->cut);
	titlebar->cut = NULL;

	/* A URL the field takes is shown whole. */
	length = strlen(url);
	error = E2BIG;
	if (length < SHELL_TITLEBAR_TEXT)
		error = kl_window_set_control_text(titlebar->kui, SHELL_CONTROL_LOCATION, url, TITLEBAR_PLACEHOLDER);
	if (error != E2BIG || length < SHELL_TITLEBAR_TEXT_OLD)
		return error;

	/* Else it is cut to the field's length, or to an older compositor's when the whole URL was within the field's. */
	most = SHELL_TITLEBAR_TEXT - 1U;
	if (length <= most)
		most = SHELL_TITLEBAR_TEXT_OLD - 1U;
	shown = titlebar_cut(url, most);
	if (shown == NULL)
		return ENOMEM;
	error = kl_window_set_control_text(titlebar->kui, SHELL_CONTROL_LOCATION, shown, TITLEBAR_PLACEHOLDER);

	/* An older compositor refused the field's length too: cut to its own. */
	if (error == E2BIG && most >= SHELL_TITLEBAR_TEXT_OLD) {
		free(shown);
		shown = titlebar_cut(url, SHELL_TITLEBAR_TEXT_OLD - 1U);
		if (shown == NULL)
			return ENOMEM;
		error = kl_window_set_control_text(titlebar->kui, SHELL_CONTROL_LOCATION, shown, TITLEBAR_PLACEHOLDER);
	}

	/* A refused text is not kept. */
	if (error != 0) {
		free(shown);
		return error;
	}

	/* Succeeded: the field shows the cut text. */
	titlebar->cut = shown;
	return 0;
}

/*
 * A URL longer than most bytes cut to most bytes: cut at a character, with
 * an ellipsis at the end.  The caller frees it; NULL without memory.
 */
static char *
titlebar_cut(
	const char *url,
	size_t most)
{
	size_t kept;
	char *cut;

	/* The bytes kept, with room left for the ellipsis, ending between characters. */
	kept = most - (sizeof(TITLEBAR_ELLIPSIS) - 1U);
	while (kept > 0U && ((unsigned char)url[kept] & 0xc0U) == 0x80U)
		kept--;

	/* The text and its mark. */
	cut = malloc(kept + sizeof(TITLEBAR_ELLIPSIS));
	if (cut == NULL)
		return NULL;
	memcpy(cut, url, kept);
	memcpy(cut + kept, TITLEBAR_ELLIPSIS, sizeof(TITLEBAR_ELLIPSIS));

	/* Succeeded: the caller's. */
	return cut;
}

/* The location's value: always a box, with the load under way when there is one. */
static unsigned
titlebar_box_value(
	const struct shell_titlebar *titlebar)
{
	unsigned value;

	/* The box, and its load. */
	value = KL_BREADCRUMB_BOXED;
	if (titlebar->progress >= 0)
		value |= KL_BREADCRUMB_PROGRESS((unsigned)(titlebar->progress > 1000 ? 1000 : titlebar->progress));
	return value;
}

/*
 * Tells whether a location is a Windows file path: a drive's ("Z:\x" or
 * "Z:/x", a letter, a colon and a separator, which a URL's scheme is never
 * followed by) or a network share's ("\\host\x"); *share says which.
 */
static int
titlebar_is_system_path(
	const char *location,
	int *share)
{
	char c;

	/* A network share: two backslashes. */
	*share = 0;
	if (location[0] == '\\' && location[1] == '\\') {
		*share = 1;
		return 1;
	}

	/* A drive: a letter, a colon and a separator. */
	c = location[0];
	if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')))
		return 0;
	if (location[1] != ':')
		return 0;
	if (location[2] != '\\' && location[2] != '/')
		return 0;

	/* Succeeded: a drive's path. */
	return 1;
}

/*
 * Reports the length of the scheme a location starts with, with its colon
 * ("https:" is 6), or 0 when it has none (a file's path): a letter, then
 * letters, digits, "+", "-" and ".", then a colon (RFC 3986).
 */
static size_t
titlebar_scheme_length(
	const char *location)
{
	size_t length;
	int letter;
	char c;

	/* A scheme starts with a letter. */
	c = location[0];
	letter = 0;
	if (c >= 'a' && c <= 'z')
		letter = 1;
	else if (c >= 'A' && c <= 'Z')
		letter = 1;
	if (!letter)
		return 0;

	/* The scheme's characters, up to the colon that ends it. */
	for (length = 1; location[length] != '\0'; length++) {
		c = location[length];

		/* The colon ends the scheme. */
		if (c == ':')
			return length + 1U;

		/* A letter, a digit, "+", "-" and "." go on with it; anything else means there is no scheme. */
		if (c >= 'a' && c <= 'z')
			continue;
		if (c >= 'A' && c <= 'Z')
			continue;
		if (c >= '0' && c <= '9')
			continue;
		if (c == '+' || c == '-' || c == '.')
			continue;
		return 0;
	}

	/* No colon: a file's path. */
	return 0;
}
