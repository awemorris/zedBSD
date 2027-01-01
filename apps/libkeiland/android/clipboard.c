/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The clipboard on Android: text.
 *
 * The program's paste (kl_window_paste) asks for the text and gets it at once,
 * but Android lets only an app that has the focus read the clipboard, and
 * only through Java.  So Java reads it whenever the window gains the focus
 * and whenever the clipboard changes, and tells it through the bridge
 * (android_clipboard_bridge); a paste is answered from the last text told,
 * which is also what a copy of this program set.  A copy is passed to Java to
 * put on the clipboard.
 *
 * kl_window_paste_start answers from the same text, copied at the call, and
 * the next dispatch tells the end.  An empty copy is no text here (Java is
 * told to empty the clipboard).  A KL_COPY_SECRET copy is marked as
 * sensitive, which Android 13 and later keep from showing; an earlier one
 * shows no copy.
 *
 * Android has no primary selection (the text last selected, pasted with the
 * middle button).  The program keeps its own, as the Windows backend does: what
 * one of its windows selects is the primary selection of all of them, which the
 * others hear of (KL_WINDOW_SELECTION).
 *
 * What was on the clipboard may be a private key, so a text is overwritten
 * with zeros before its memory is given back.
 */

#include "apps/libkeiland/android/android.h"

#include "apps/libkeiland/android/bridge-jni.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The type kl_window_copy_items and kl_window_paste_start deal in. */
#define CLIPBOARD_TYPE_PLAIN	"text/plain"

/* The clipboard's text as last told or copied (NULL when it is empty), and the program's primary selection. */
static char *clipboard_text;
static size_t clipboard_length;
static char *clipboard_primary;
static size_t clipboard_primary_length;

/* Writes zeros through a pointer the compiler cannot see through (the C library has no explicit_bzero). */
static void *(*volatile clipboard_memset)(void *, int, size_t) = memset;

static int clipboard_keep(char **kept, size_t *kept_length, const char *text, size_t length);
static unsigned clipboard_paste_find(const struct kl_window *window, int32_t number);
static void clipboard_paste_free(struct android_paste *paste);
static size_t clipboard_copy_out(const char *kept, size_t kept_length, char *text, size_t size);

/* Copies text to the clipboard (Java puts it there; this program's paste sees it at once). */
void
kl_window_copy(
	struct kl_window *window,
	const char *text,
	size_t length)
{
	int error;

	/* A window and text. */
	if (window == NULL || (text == NULL && length != 0U))
		return;

	/* The program's copy, then the system's. */
	error = clipboard_keep(&clipboard_text, &clipboard_length, text, length);
	if (error != 0)
		return;
	(void)keiland_java_clipboard_set(clipboard_text, clipboard_length, 0);
}

/* Reads the clipboard's text into text (size bytes, NUL-terminated, whole characters).  Returns its length, 0 when there is none. */
size_t
kl_window_paste(
	struct kl_window *window,
	char *text,
	size_t size)
{
	size_t copied;

	/* A window and room. */
	if (window == NULL || text == NULL || size == 0U)
		return 0U;

	/* The text last told. */
	copied = clipboard_copy_out(clipboard_text, clipboard_length, text, size - 1U);

	/* Succeeded: reports the byte length copied. */
	return copied;
}

/* Says whether the clipboard has text. */
int
kl_window_can_paste(
	const struct kl_window *window)
{
	/* A window, and the text last told. */
	if (window == NULL)
		return 0;
	return clipboard_length != 0U;
}

/*
 * Puts items on the clipboard and tells whether it did (KL_VERSION 123):
 * the first "text/plain" item; the others are left out.  KL_COPY_SECRET
 * marks it as sensitive.  Returns 0, EINVAL,
 * ENOMEM, ENOTSUP without a text item, or what Java's call reports.
 */
int
kl_window_copy_items(
	struct kl_window *window,
	const struct kl_drag_data *items,
	size_t count,
	unsigned flags)
{
	const struct kl_drag_data *text;
	char *kept;
	size_t kept_length;
	size_t index;
	int error;
	int same;
	int secret;

	/* A window, some items, and only the flags known. */
	if (window == NULL || items == NULL || count == 0U || (flags & ~KL_COPY_SECRET) != 0U)
		return EINVAL;

	/* Every item has a type and its data; the first text item is the one offered. */
	text = NULL;
	for (index = 0U; index < count; index++) {
		if (items[index].type == NULL)
			return EINVAL;
		if (items[index].data == NULL && items[index].length != 0U)
			return EINVAL;

		/* The first plain text. */
		same = strcmp(items[index].type, CLIPBOARD_TYPE_PLAIN);
		if (same == 0 && text == NULL)
			text = &items[index];
	}

	/* Nothing that can be offered. */
	if (text == NULL)
		return ENOTSUP;

	/* Whether Android is asked not to show it. */
	secret = 0;
	if ((flags & KL_COPY_SECRET) != 0U)
		secret = 1;

	/* The new copy, given to Java; the last one stays where either fails. */
	kept = NULL;
	kept_length = 0U;
	error = clipboard_keep(&kept, &kept_length, text->data, text->length);
	if (error != 0)
		return error;
	error = keiland_java_clipboard_set(kept, kept_length, secret);
	if (error != 0) {
		(void)clipboard_keep(&kept, &kept_length, NULL, 0U);
		return error;
	}

	/* The program's copy takes its place, the old one wiped. */
	(void)clipboard_keep(&clipboard_text, &clipboard_length, NULL, 0U);
	clipboard_text = kept;
	clipboard_length = kept_length;

	/* Succeeded: the clipboard is on its way. */
	return 0;
}

/*
 * Starts a paste of a selection (KL_SELECTION_*) of at most limit bytes
 * (KL_VERSION 123) and gives its number; only "text/plain" is had.  The text
 * is copied at once and the end comes as a KL_WINDOW_PASTE input at the next
 * dispatch.  Returns 0, EINVAL, ENOTSUP, ENOENT or ENOMEM.
 */
int
kl_window_paste_start(
	struct kl_window *window,
	unsigned selection,
	const char *type,
	size_t limit,
	int32_t *number)
{
	struct android_paste *paste;
	const char *text;
	size_t length;
	unsigned index;
	char *copy;
	int same;

	/* A window, a type, somewhere for the number and a limit. */
	if (window == NULL || type == NULL || number == NULL || limit == 0U)
		return EINVAL;

	/* Only plain text is had, from the two selections. */
	same = strcmp(type, CLIPBOARD_TYPE_PLAIN);
	if (same != 0)
		return ENOTSUP;
	if (selection != KL_SELECTION_CLIPBOARD && selection != KL_SELECTION_PRIMARY)
		return ENOTSUP;

	/* The selection's text. */
	text = clipboard_text;
	length = clipboard_length;
	if (selection == KL_SELECTION_PRIMARY) {
		text = clipboard_primary;
		length = clipboard_primary_length;
	}

	/* None. */
	if (text == NULL)
		return ENOENT;

	/* A free place among the pastes. */
	for (index = 0U; index < ANDROID_PASTES; index++) {
		if (window->pastes[index].state == ANDROID_PASTE_NONE)
			break;
	}

	/* All of them wait to be told or let go. */
	if (index == ANDROID_PASTES)
		return ENOMEM;

	/* Its data, or that it is too long. */
	paste = &window->pastes[index];
	memset(paste, 0, sizeof(*paste));
	if (length > limit) {
		paste->code = EFBIG;
	} else {
		copy = malloc(length + 1U);
		if (copy == NULL)
			return ENOMEM;
		memcpy(copy, text, length);
		paste->data = copy;
		paste->length = length;
	}

	/* Its number, never 0. */
	if (window->paste_number == INT32_MAX)
		window->paste_number = 0;
	window->paste_number++;
	paste->number = window->paste_number;
	paste->state = ANDROID_PASTE_ENDED;
	*number = paste->number;

	/* Succeeded: it ends at the next dispatch. */
	return 0;
}

/*
 * Lends the data of a paste that ended well, until kl_window_paste_end.
 * Returns 0, EAGAIN before its input, ENOENT for another number or a paste
 * that failed, or EINVAL.
 */
int
kl_window_paste_data(
	const struct kl_window *window,
	int32_t number,
	const void **data,
	size_t *length)
{
	const struct android_paste *paste;
	unsigned index;

	/* A window and somewhere for the data. */
	if (window == NULL || data == NULL || length == NULL)
		return EINVAL;

	/* The paste of the number. */
	index = clipboard_paste_find(window, number);
	if (index == ANDROID_PASTES)
		return ENOENT;
	paste = &window->pastes[index];

	/* Its input not queued yet. */
	if (paste->state != ANDROID_PASTE_TOLD)
		return EAGAIN;

	/* A paste that failed has no data. */
	if (paste->code != 0)
		return ENOENT;

	/* Succeeded: the data, which stays the paste's. */
	*data = paste->data;
	*length = paste->length;
	return 0;
}

/* Lets a paste go, ended or not; its input, if it waits in the ring, is taken out. */
void
kl_window_paste_end(
	struct kl_window *window,
	int32_t number)
{
	unsigned index;

	/* A window and a paste of the number. */
	if (window == NULL)
		return;
	index = clipboard_paste_find(window, number);
	if (index == ANDROID_PASTES)
		return;

	/* Its input, which the program must not see after this. */
	if (window->pastes[index].state == ANDROID_PASTE_TOLD)
		android_app_forget_paste(window->app, window, number);

	/* The data and the place. */
	clipboard_paste_free(&window->pastes[index]);
}

/* Queues the inputs of the pastes answered; one that cannot be queued waits for the next dispatch. */
void
android_clipboard_step(
	struct kl_app *app)
{
	struct kl_window_event input;
	struct android_paste *paste;
	struct kl_window *window;
	unsigned index;
	int error;

	/* Each window's pastes. */
	for (window = app->windows; window != NULL; window = window->next) {
		/* Each paste of the window. */
		for (index = 0U; index < ANDROID_PASTES; index++) {
			paste = &window->pastes[index];
			if (paste->state != ANDROID_PASTE_ENDED)
				continue;
			memset(&input, 0, sizeof(input));
			input.kind = KL_WINDOW_PASTE;
			input.id = paste->number;
			input.code = (uint32_t)paste->code;
			error = android_window_queue(window, &input);
			if (error == 0)
				paste->state = ANDROID_PASTE_TOLD;
		}
	}
}

/* Lets go of a closing window's pastes. */
void
android_clipboard_close(
	struct kl_window *window)
{
	unsigned index;

	/* Each paste's data. */
	for (index = 0U; index < ANDROID_PASTES; index++)
		clipboard_paste_free(&window->pastes[index]);
}

/* Makes the selected text the program's primary selection; without memory the old one stays. */
void
kl_window_select(
	struct kl_window *window,
	const char *text,
	size_t length)
{
	struct kl_window_event input;
	struct kl_window *other;
	int error;

	/* A window, and text. */
	if (window == NULL || (text == NULL && length != 0U))
		return;

	/* The copy, which replaces the old one. */
	error = clipboard_keep(&clipboard_primary, &clipboard_primary_length, text, length);
	if (error != 0)
		return;

	/* The program's other windows hear that it changed, and that it has text. */
	if (window->app == NULL)
		return;
	for (other = window->app->windows; other != NULL; other = other->next) {
		if (other == window)
			continue;
		memset(&input, 0, sizeof(input));
		input.kind = KL_WINDOW_SELECTION;
		input.code = KL_SELECTION_PRIMARY;
		input.pressed = (length != 0U);
		(void)android_window_queue(other, &input);
	}
}

/* Reads the program's primary selection into text (size bytes, not ended with a NUL).  Returns its length, 0 when there is none. */
size_t
kl_window_paste_primary(
	struct kl_window *window,
	char *text,
	size_t size)
{
	size_t length;

	/* A window and room. */
	if (window == NULL || text == NULL)
		return 0U;

	/* As much of the selection as fits. */
	length = clipboard_primary_length;
	if (length > size)
		length = size;
	if (length != 0U)
		memcpy(text, clipboard_primary, length);
	return length;
}

/*
 * Tells whether the window's own text is a selection: the primary selection
 * always is (it is the program's), the clipboard when this program copied
 * what it has (the text told by Java is another program's, or this one's).
 */
int
kl_window_selection_own(
	const struct kl_window *window,
	unsigned which)
{
	/* A window. */
	if (window == NULL)
		return 0;

	/* The program's own primary selection; the clipboard's owner is the system's. */
	return which == KL_SELECTION_PRIMARY;
}

/* Keeps the clipboard's text the system told (a NULL text is an empty clipboard). */
void
android_clipboard_bridge(
	struct kl_app *app,
	const struct keiland_bridge_event *event)
{
	const char *text;
	size_t length;

	(void)app;

	/* The text told; none empties the clipboard. */
	text = event->text;
	length = text != NULL ? strlen(text) : 0U;
	(void)clipboard_keep(&clipboard_text, &clipboard_length, text, length);
}

/* Replaces a kept text with a copy of the text, wiping the old one.  Returns 0 or ENOMEM (the old one stays). */
static int
clipboard_keep(
	char **kept,
	size_t *kept_length,
	const char *text,
	size_t length)
{
	char *copy;

	/* The copy, ended by a NUL (none for an empty text). */
	copy = NULL;
	if (length != 0U) {
		copy = malloc(length + 1U);
		if (copy == NULL)
			return ENOMEM;
		memcpy(copy, text, length);
		copy[length] = '\0';
	}

	/* The old text goes, wiped. */
	if (*kept != NULL) {
		(void)clipboard_memset(*kept, 0, *kept_length);
		free(*kept);
	}

	*kept = copy;
	*kept_length = length;
	return 0;
}

/* Copies a kept text into text (at most room bytes, never half a character) and ends it with a NUL.  Returns the length copied. */
static size_t
clipboard_copy_out(
	const char *kept,
	size_t kept_length,
	char *text,
	size_t room)
{
	size_t length;

	/* As much as fits, cut at a character's start. */
	length = kept_length;
	if (length > room) {
		length = room;
		while (length > 0U && ((unsigned char)kept[length] & 0xc0U) == 0x80U)
			length--;
	}

	if (length != 0U)
		memcpy(text, kept, length);
	text[length] = '\0';
	return length;
}

/* Finds the paste of a number; ANDROID_PASTES for none. */
static unsigned
clipboard_paste_find(
	const struct kl_window *window,
	int32_t number)
{
	unsigned index;

	/* Among the places in use. */
	for (index = 0U; index < ANDROID_PASTES; index++) {
		if (window->pastes[index].state == ANDROID_PASTE_NONE)
			continue;
		if (window->pastes[index].number == number)
			break;
	}

	/* Succeeded: the place, or none. */
	return index;
}

/* Wipes and lets go of a paste's data; its place is free. */
static void
clipboard_paste_free(
	struct android_paste *paste)
{
	/* The data may be a private key: wiped first. */
	if (paste->data != NULL) {
		(void)clipboard_memset(paste->data, 0, paste->length);
		free(paste->data);
	}
	memset(paste, 0, sizeof(*paste));
}
