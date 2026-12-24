/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The clipboard on Windows: text as CF_UNICODETEXT (UTF-16 with its NUL,
 * in GMEM_MOVEABLE memory the clipboard then owns), converted from and to
 * UTF-8 with wide.h.  The window's frame owns what it copies.  Nothing past a
 * NUL is carried, by a copy or a paste (CF_UNICODETEXT ends at one).
 *
 * kl_window_paste_start reads the clipboard on a worker thread, one for
 * the process, made with the first paste: GetClipboardData may wait on the
 * owner's program (delayed rendering), and the window's thread must not.
 * The worker wakes the window's thread with a message, and the dispatch
 * takes its data.  Reads wait in a queue the worker takes them from in the
 * order asked.  A read that does not end cannot be stopped: its paste, and
 * each paste queued behind it, gives up CLIPBOARD_PASTE_MS after it was
 * started.  A paste let go takes its read out of the queue, so the queue
 * holds no more reads than the windows have pastes (KEIUI_WIN32_PASTES
 * each).
 *
 * Windows has no primary selection (the text last selected, pasted with
 * the middle button).  The application keeps its own: what one of its
 * windows selects is the primary selection of all of them, which the
 * others hear of (KL_WINDOW_SELECTION); other programs neither see it nor
 * set it.
 */

#include "apps/libkeiland/win32/window-win32.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The type kl_window_copy_items and kl_window_paste_start deal in. */
#define CLIPBOARD_TYPE_PLAIN		"text/plain"

/* The format that asks the clipboard's history and cloud not to keep what was copied. */
#define CLIPBOARD_SECRET_FORMAT		L"ExcludeClipboardContentFromMonitorProcessing"

/* How often the clipboard is opened before it is taken to be held by another program, and how long between (milliseconds). */
#define CLIPBOARD_OPEN_TRIES		5U
#define CLIPBOARD_OPEN_WAIT_MS		10U

/* How long a paste waits for the clipboard (milliseconds): the text comes whole or not at all. */
#define CLIPBOARD_PASTE_MS		1000U

/*
 * One read of the clipboard, made by the window's thread and filled by the
 * worker: the next read queued after it, the window woken when it is done,
 * the most its text may be, and what was read (data, length, code).  next,
 * done and abandoned are under clipboard_lock; the worker alone writes what
 * was read until done.  It is freed by the window's thread, or by the worker
 * when the window abandoned it while the worker read it.
 */
struct keiui_win32_paste_job {
	struct keiui_win32_paste_job *next;
	HWND frame;
	size_t limit;
	char *data;
	size_t length;
	int code;
	int done;
	int abandoned;
};

/*
 * The worker, shared by every window of the process: the lock of what
 * follows and of each job's next, done and abandoned, the condition
 * signalled with a new job, the queue of reads not started (its first and
 * last, NULL while empty), the job the worker reads (NULL while it waits)
 * and the thread itself (NULL before the first paste; it lives as long as
 * the process, for a read in the clipboard cannot be stopped).
 */
static SRWLOCK clipboard_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE clipboard_asked = CONDITION_VARIABLE_INIT;
static struct keiui_win32_paste_job *clipboard_first;
static struct keiui_win32_paste_job *clipboard_last;
static struct keiui_win32_paste_job *clipboard_reading;
static HANDLE clipboard_worker;

static BOOL clipboard_open(HWND owner);
static unsigned clipboard_paste_find(const struct kl_window *window, int32_t number);
static int clipboard_job_start(struct kl_window *window, struct keiui_win32_paste *paste);
static void clipboard_job_unqueue(struct keiui_win32_paste_job *job);
static DWORD WINAPI clipboard_work(LPVOID unused);
static void clipboard_job_read(struct keiui_win32_paste_job *job);
static void clipboard_job_convert(struct keiui_win32_paste_job *job, const uint16_t *units, size_t count);
static int clipboard_job_done(const struct keiui_win32_paste_job *job);
static int clipboard_job_take(struct keiui_win32_paste *paste);
static void clipboard_job_abandon(struct keiui_win32_paste *paste);

/*
 * Copies text to the clipboard.
 */
void
kl_window_copy(
	struct kl_window *window,
	const char *text,
	size_t length)
{
	/* A window and text. */
	if (window == NULL || (text == NULL && length != 0U))
		return;

	/* The text, put on the clipboard. */
	(void)keiui_win32_clipboard_put(window, text == NULL ? "" : text, length);
}

/*
 * Reads the clipboard's text into text (size bytes, NUL-terminated).
 * Returns its length, 0 when it has none.
 */
size_t
kl_window_paste(
	struct kl_window *window,
	char *text,
	size_t size)
{
	size_t length;

	/* A window and room. */
	if (window == NULL || text == NULL || size == 0U)
		return 0U;

	/* The text. */
	length = keiui_win32_clipboard_get(window, text, size);
	return length;
}

/*
 * Reports whether the clipboard has text.
 */
int
kl_window_can_paste(
	const struct kl_window *window)
{
	BOOL available;

	/* A window. */
	if (window == NULL)
		return 0;

	/* Text on the clipboard. */
	available = IsClipboardFormatAvailable(CF_UNICODETEXT);
	if (!available)
		return 0;
	return 1;
}

/*
 * Puts items on the clipboard and tells whether it did (KL_VERSION 123):
 * the first "text/plain" item, as CF_UNICODETEXT; the others are left out.
 * KL_COPY_SECRET also asks the clipboard's history not to keep it; where the
 * mark cannot be made the copy fails, so that a secret is never put without
 * it.
 *
 * Returns 0, EINVAL, ENOMEM, ENOTSUP without a text item, EBUSY when
 * another program holds the clipboard, or EIO.
 */
int
kl_window_copy_items(
	struct kl_window *window,
	const struct kl_drag_data *items,
	size_t count,
	unsigned flags)
{
	const struct kl_drag_data *text;
	HGLOBAL memory;
	HGLOBAL marker;
	HANDLE given;
	uint16_t *units;
	UINT format;
	size_t index;
	size_t written;
	BOOL opened;
	int error;
	int same;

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

	/* A length whose UTF-16 form and NUL cannot be asked for. */
	if (text->length >= SIZE_MAX / sizeof(uint16_t))
		return ENOMEM;

	/* The UTF-16 form, in memory the clipboard can own. */
	memory = GlobalAlloc(GMEM_MOVEABLE, (text->length + 1U) * sizeof(uint16_t));
	if (memory == NULL)
		return ENOMEM;
	units = GlobalLock(memory);
	if (units == NULL) {
		(void)GlobalFree(memory);
		return ENOMEM;
	}

	/* Converts the text into the memory. */
	error = keiui_win32_utf16_from_utf8(text->length != 0U ? text->data : "", text->length, units, text->length + 1U, &written);
	(void)GlobalUnlock(memory);
	if (error != 0) {
		(void)GlobalFree(memory);
		return error;
	}

	/* A secret's mark, had before the clipboard is emptied, so that a failure leaves the last copy. */
	format = 0U;
	marker = NULL;
	if ((flags & KL_COPY_SECRET) != 0U) {
		format = RegisterClipboardFormatW(CLIPBOARD_SECRET_FORMAT);
		if (format != 0U)
			marker = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DWORD));
		if (marker == NULL) {
			(void)GlobalFree(memory);
			return ENOMEM;
		}
	}

	/* The clipboard, emptied and given the text (it owns the memory then). */
	opened = clipboard_open(window->frame);
	if (!opened) {
		if (marker != NULL)
			(void)GlobalFree(marker);
		(void)GlobalFree(memory);
		return EBUSY;
	}
	(void)EmptyClipboard();

	/* A secret is marked first, so that the history never sees the text without the mark. */
	if (marker != NULL) {
		given = SetClipboardData(format, marker);
		if (given == NULL) {
			(void)CloseClipboard();
			(void)GlobalFree(marker);
			(void)GlobalFree(memory);
			return EIO;
		}
	}

	/* The text. */
	given = SetClipboardData(CF_UNICODETEXT, memory);
	(void)CloseClipboard();
	if (given == NULL) {
		(void)GlobalFree(memory);
		return EIO;
	}

	/* Succeeded: the clipboard has the text. */
	return 0;
}

/*
 * Starts a paste of a selection (KL_SELECTION_*) of at most limit bytes
 * (KL_VERSION 123) and gives its number; only "text/plain" is had.  The
 * application's primary selection is copied at once, the clipboard is read
 * by the worker; either way the end comes as a KL_WINDOW_PASTE input from a
 * later dispatch.
 *
 * Returns 0, EINVAL, ENOTSUP, ENOENT when the selection has no text, or
 * ENOMEM.
 */
int
kl_window_paste_start(
	struct kl_window *window,
	unsigned selection,
	const char *type,
	size_t limit,
	int32_t *number)
{
	struct keiui_win32_paste *paste;
	struct kl_app *app;
	unsigned index;
	BOOL available;
	char *copy;
	int error;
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

	/* A free place among the pastes. */
	for (index = 0U; index < KEIUI_WIN32_PASTES; index++) {
		if (window->pastes[index].state == KEIUI_WIN32_PASTE_NONE)
			break;
	}

	/* All of them are under way or wait to be let go. */
	if (index == KEIUI_WIN32_PASTES)
		return ENOMEM;

	/* The paste, with nothing read yet. */
	paste = &window->pastes[index];
	memset(paste, 0, sizeof(*paste));
	paste->limit = limit;

	/* The application's primary selection is its own: copied at once. */
	if (selection == KL_SELECTION_PRIMARY) {
		app = window->app;
		if (app->primary == NULL)
			return ENOENT;
		if (app->primary_length > limit) {
			paste->code = EFBIG;
		} else {
			copy = malloc(app->primary_length + 1U);
			if (copy == NULL)
				return ENOMEM;
			if (app->primary_length != 0U)
				memcpy(copy, app->primary, app->primary_length);
			paste->data = copy;
			paste->length = app->primary_length;
		}
	} else {
		/* The clipboard: read by the worker. */
		available = IsClipboardFormatAvailable(CF_UNICODETEXT);
		if (!available)
			return ENOENT;
		error = clipboard_job_start(window, paste);
		if (error != 0)
			return error;
	}

	/* Its number, never 0. */
	if (window->paste_number == INT32_MAX)
		window->paste_number = 0;
	window->paste_number++;
	paste->number = window->paste_number;
	paste->state = KEIUI_WIN32_PASTE_READING;
	*number = paste->number;

	/* Succeeded: the paste is under way. */
	return 0;
}

/*
 * Lends the data of a paste that ended well, until kl_window_paste_end.
 *
 * Returns 0, EAGAIN before the paste's input was queued, ENOENT for
 * another number or a paste that failed, or EINVAL.
 */
int
kl_window_paste_data(
	const struct kl_window *window,
	int32_t number,
	const void **data,
	size_t *length)
{
	const struct keiui_win32_paste *paste;
	unsigned index;

	/* A window and somewhere for the data. */
	if (window == NULL || data == NULL || length == NULL)
		return EINVAL;

	/* The paste of the number. */
	index = clipboard_paste_find(window, number);
	if (index == KEIUI_WIN32_PASTES)
		return ENOENT;
	paste = &window->pastes[index];

	/* Not over, or its input not queued yet. */
	if (paste->state != KEIUI_WIN32_PASTE_TOLD)
		return EAGAIN;

	/* A paste that failed has no data. */
	if (paste->code != 0)
		return ENOENT;

	/* Succeeded: the data, which stays the paste's. */
	*data = paste->data;
	*length = paste->length;
	return 0;
}

/*
 * Lets a paste go, ended or not: its read is given up, its data goes, and
 * its input, if it waits in the queue, is taken out.
 */
void
kl_window_paste_end(
	struct kl_window *window,
	int32_t number)
{
	struct keiui_win32_paste *paste;
	unsigned index;

	/* A window and a paste of the number. */
	if (window == NULL)
		return;
	index = clipboard_paste_find(window, number);
	if (index == KEIUI_WIN32_PASTES)
		return;
	paste = &window->pastes[index];

	/* Its input, which the application must not see after this. */
	if (paste->state == KEIUI_WIN32_PASTE_TOLD)
		keiui_win32_forget_paste(window, number);

	/* The read, the data and the place. */
	clipboard_job_abandon(paste);
	free(paste->data);
	memset(paste, 0, sizeof(*paste));
}

/*
 * Takes what the worker read, gives up the reads that waited too long and
 * queues the input of each paste that is over (from the dispatch).
 */
void
keiui_win32_pastes_step(
	struct kl_app *app)
{
	struct keiui_win32_paste *paste;
	struct kl_window_event *input;
	struct kl_window *window;
	uint64_t now;
	unsigned index;
	int taken;

	/* Each window's pastes. */
	now = kl_clock_us() / 1000U;
	for (window = app->windows; window != NULL; window = window->next) {
		/* Each paste of the window. */
		for (index = 0U; index < KEIUI_WIN32_PASTES; index++) {
			paste = &window->pastes[index];

			/* A read that is done is taken; one that waited too long is given up. */
			if (paste->state == KEIUI_WIN32_PASTE_READING && paste->job != NULL) {
				taken = clipboard_job_take(paste);
				if (!taken && now >= paste->due_ms) {
					clipboard_job_abandon(paste);
					paste->code = ETIMEDOUT;
				}
			}

			/* Nothing is read any more: over. */
			if (paste->state == KEIUI_WIN32_PASTE_READING && paste->job == NULL)
				paste->state = KEIUI_WIN32_PASTE_ENDED;

			/* Its input; a full queue keeps it for a later dispatch. */
			if (paste->state != KEIUI_WIN32_PASTE_ENDED)
				continue;
			input = keiui_win32_push(window, KL_WINDOW_PASTE);
			if (input == NULL)
				continue;
			input->id = paste->number;
			input->code = (uint32_t)paste->code;
			paste->state = KEIUI_WIN32_PASTE_TOLD;
		}
	}
}

/*
 * Shortens a dispatch's wait to the times of the pastes under way; none
 * while one is over and its input waits to be queued.
 */
DWORD
keiui_win32_pastes_wait(
	const struct kl_app *app,
	DWORD wait)
{
	const struct keiui_win32_paste *paste;
	const struct kl_window *window;
	uint64_t now;
	uint64_t left;
	unsigned index;
	int done;

	/* Each window's pastes. */
	now = kl_clock_us() / 1000U;
	for (window = app->windows; window != NULL; window = window->next) {
		/* Each paste of the window. */
		for (index = 0U; index < KEIUI_WIN32_PASTES; index++) {
			paste = &window->pastes[index];
			if (paste->state == KEIUI_WIN32_PASTE_ENDED)
				return 0U;
			if (paste->state != KEIUI_WIN32_PASTE_READING)
				continue;

			/* Answered already (the worker's message may have gone to another loop, a menu's or a drag's): it ends at this dispatch. */
			if (paste->job == NULL)
				return 0U;
			done = clipboard_job_done(paste->job);
			if (done)
				return 0U;

			/* No longer than until it is given up (INFINITE is the longest of all). */
			left = 0U;
			if (paste->due_ms > now)
				left = paste->due_ms - now;
			if (left < (uint64_t)wait)
				wait = (DWORD)left;
		}
	}

	/* Succeeded: the wait. */
	return wait;
}

/*
 * Lets go of a closing window's pastes.
 */
void
keiui_win32_pastes_close(
	struct kl_window *window)
{
	unsigned index;

	/* Each paste's read and data. */
	for (index = 0U; index < KEIUI_WIN32_PASTES; index++) {
		clipboard_job_abandon(&window->pastes[index]);
		free(window->pastes[index].data);
		memset(&window->pastes[index], 0, sizeof(window->pastes[index]));
	}
}

/*
 * Makes the selected text the application's primary selection (its own
 * copy); without memory the old one stays.
 */
void
kl_window_select(
	struct kl_window *window,
	const char *text,
	size_t length)
{
	struct kl_window_event *input;
	struct kl_window *other;
	struct kl_app *app;
	char *copy;

	/* A window, and text. */
	if (window == NULL ||
	    (text == NULL &&
	     length != 0U))
		return;
	app = window->app;

	/* The copy, which replaces the old one. */
	copy = malloc(length + 1U);
	if (copy == NULL)
		return;
	if (length != 0U)
		memcpy(copy, text, length);
	copy[length] = '\0';
	free(app->primary);
	app->primary = copy;
	app->primary_length = length;

	/* The application's other windows hear that it changed, and that it has text. */
	for (other = app->windows; other != NULL; other = other->next) {
		if (other == window)
			continue;

		/* The change, as the compositor would tell it. */
		input = keiui_win32_push(other, KL_WINDOW_SELECTION);
		if (input == NULL)
			continue;
		input->code = KL_SELECTION_PRIMARY;
		input->pressed = 1;
	}
}

/*
 * Reads the application's primary selection into text (size bytes, not
 * ended with a NUL).  Returns its length, 0 when there is none.
 */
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
	length = window->app->primary_length;
	if (length > size)
		length = size;
	if (length != 0U)
		memcpy(text, window->app->primary, length);

	/* Succeeded: the bytes copied. */
	return length;
}

/*
 * Tells whether the window's own text is a selection (KL_SELECTION_*): the
 * primary selection always is (it is the application's), the clipboard
 * when the window's frame put the text there last.
 */
int
kl_window_selection_own(
	const struct kl_window *window,
	unsigned which)
{
	HWND owner;

	/* A window. */
	if (window == NULL)
		return 0;

	/* The application's own primary selection. */
	if (which == KL_SELECTION_PRIMARY)
		return 1;

	/* The clipboard's owner. */
	owner = GetClipboardOwner();
	if (owner != window->frame)
		return 0;

	/* Succeeded: the window copied what the clipboard has. */
	return 1;
}

/* Puts UTF-8 text on the clipboard as CF_UNICODETEXT; 0, or an errno value. */
int
keiui_win32_clipboard_put(
	struct kl_window *window,
	const char *text,
	size_t length)
{
	HGLOBAL memory;
	HANDLE given;
	uint16_t *units;
	size_t count;
	int error;
	BOOL opened;

	/* The UTF-16 form, in memory the clipboard can own. */
	memory = GlobalAlloc(GMEM_MOVEABLE, (length + 1U) * sizeof(uint16_t));
	if (memory == NULL)
		return ENOMEM;
	units = GlobalLock(memory);
	if (units == NULL) {
		(void)GlobalFree(memory);
		return ENOMEM;
	}

	/* Converts the text into the memory. */
	error = keiui_win32_utf16_from_utf8(text, length, units, length + 1U, &count);
	(void)GlobalUnlock(memory);
	if (error != 0) {
		(void)GlobalFree(memory);
		return error;
	}

	/* The clipboard, emptied and given the text (it owns the memory then), waited for a little: the paste's worker may hold it. */
	opened = clipboard_open(window->frame);
	if (!opened) {
		(void)GlobalFree(memory);
		return EBUSY;
	}

	/* Empties the clipboard. */
	(void)EmptyClipboard();
	given = SetClipboardData(CF_UNICODETEXT, memory);
	(void)CloseClipboard();
	if (given == NULL) {
		(void)GlobalFree(memory);
		return EIO;
	}

	/* Succeeded. */
	return 0;
}

/* Reads the clipboard's CF_UNICODETEXT as UTF-8 (whole characters that fit); its length, 0 without text. */
size_t
keiui_win32_clipboard_get(
	struct kl_window *window,
	char *text,
	size_t size)
{
	const uint16_t *units;
	HANDLE memory;
	SIZE_T bytes;
	size_t count;
	BOOL opened;
	size_t result;

	/* Nothing yet. */
	text[0] = '\0';
	opened = OpenClipboard(window->frame);
	if (!opened)
		return 0U;

	/* The text, converted. */
	memory = GetClipboardData(CF_UNICODETEXT);
	if (memory != NULL) {
		units = GlobalLock(memory);
		if (units != NULL) {
			bytes = GlobalSize(memory);
			count = (size_t)bytes / sizeof(uint16_t);
			(void)keiui_win32_utf8_from_utf16(units, count, text, size, NULL);
			(void)GlobalUnlock(memory);
		}
	}

	/* Closes the clipboard. */
	(void)CloseClipboard();

	/* Its length. */
	result = strlen(text);
	return result;
}

/* Opens the clipboard, trying again a few times while another program holds it. */
static BOOL
clipboard_open(
	HWND owner)
{
	unsigned attempt;
	BOOL opened;

	/* A few tries, a short wait between them. */
	for (attempt = 0U; attempt < CLIPBOARD_OPEN_TRIES; attempt++) {
		if (attempt != 0U)
			Sleep(CLIPBOARD_OPEN_WAIT_MS);
		opened = OpenClipboard(owner);
		if (opened)
			return TRUE;
	}

	/* Held all that time. */
	return FALSE;
}

/* Finds the paste of a number; KEIUI_WIN32_PASTES for none. */
static unsigned
clipboard_paste_find(
	const struct kl_window *window,
	int32_t number)
{
	unsigned index;

	/* Among the places in use. */
	for (index = 0U; index < KEIUI_WIN32_PASTES; index++) {
		if (window->pastes[index].state == KEIUI_WIN32_PASTE_NONE)
			continue;
		if (window->pastes[index].number == number)
			break;
	}

	/* Succeeded: the place, or none. */
	return index;
}

/*
 * Queues a paste's read for the worker (making the worker at the first).
 * Returns 0 or ENOMEM.
 */
static int
clipboard_job_start(
	struct kl_window *window,
	struct keiui_win32_paste *paste)
{
	struct keiui_win32_paste_job *job;

	/* The read. */
	job = calloc(1U, sizeof(*job));
	if (job == NULL)
		return ENOMEM;
	job->frame = window->frame;
	job->limit = paste->limit;

	/* The worker, made once, and the read behind those that wait. */
	AcquireSRWLockExclusive(&clipboard_lock);

	if (clipboard_worker == NULL)
		clipboard_worker = CreateThread(NULL, 0U, clipboard_work, NULL, 0U, NULL);
	if (clipboard_worker != NULL) {
		if (clipboard_last != NULL)
			clipboard_last->next = job;
		else
			clipboard_first = job;
		clipboard_last = job;
		paste->job = job;
		WakeConditionVariable(&clipboard_asked);
	}

	ReleaseSRWLockExclusive(&clipboard_lock);

	/* No thread could be made. */
	if (paste->job == NULL) {
		free(job);
		return ENOMEM;
	}

	/* Succeeded: given up at its time, waiting in the queue included. */
	paste->due_ms = kl_clock_us() / 1000U + CLIPBOARD_PASTE_MS;
	return 0;
}

/* Takes a read not started out of the queue (under clipboard_lock). */
static void
clipboard_job_unqueue(
	struct keiui_win32_paste_job *job)
{
	struct keiui_win32_paste_job **link;
	struct keiui_win32_paste_job *before;

	/* The link that leads to it, and the read before it. */
	before = NULL;
	for (link = &clipboard_first; *link != NULL; link = &(*link)->next) {
		if (*link == job)
			break;
		before = *link;
	}

	/* Not queued. */
	if (*link == NULL)
		return;

	/* Out, the queue's last moving back when it was the last. */
	*link = job->next;
	if (clipboard_last == job)
		clipboard_last = before;
	job->next = NULL;
}

/* The worker: reads the clipboard for each job in the queue, in turn, and wakes the job's window. */
static DWORD WINAPI
clipboard_work(
	LPVOID unused)
{
	struct keiui_win32_paste_job *job;
	HWND frame;
	int abandoned;

	/* Job after job, for as long as the process runs. */
	(void)unused;
	for (;;) {
		/* Waits for one and takes the first. */
		AcquireSRWLockExclusive(&clipboard_lock);

		while (clipboard_first == NULL)
			(void)SleepConditionVariableSRW(&clipboard_asked, &clipboard_lock, INFINITE, 0U);
		job = clipboard_first;
		clipboard_job_unqueue(job);
		clipboard_reading = job;

		ReleaseSRWLockExclusive(&clipboard_lock);

		/* Reads, which may wait on the owner's program. */
		clipboard_job_read(job);

		/* Done: from here the window's thread may free it. */
		AcquireSRWLockExclusive(&clipboard_lock);

		job->done = 1;
		frame = job->frame;
		abandoned = job->abandoned;
		clipboard_reading = NULL;

		ReleaseSRWLockExclusive(&clipboard_lock);

		/* A job no one waits for goes; else its window is woken (a window that is gone takes no message). */
		if (abandoned) {
			free(job->data);
			free(job);
		} else {
			(void)PostMessageW(frame, KEIUI_WIN32_PASTE_MESSAGE, 0, 0);
		}
	}

	/* The loop never ends: this only gives the thread's function the value a compiler asks for. */
	return 0U;
}

/* Reads the clipboard's text into a job (the worker's thread). */
static void
clipboard_job_read(
	struct keiui_win32_paste_job *job)
{
	const uint16_t *units;
	HANDLE memory;
	SIZE_T bytes;
	BOOL available;
	BOOL opened;

	/* The clipboard, which another program may hold. */
	opened = clipboard_open(NULL);
	if (!opened) {
		job->code = EBUSY;
		return;
	}

	/* Its text; none now is ENOENT, one that could not be had is EIO. */
	memory = GetClipboardData(CF_UNICODETEXT);
	if (memory == NULL) {
		available = IsClipboardFormatAvailable(CF_UNICODETEXT);
		job->code = EIO;
		if (!available)
			job->code = ENOENT;
		(void)CloseClipboard();
		return;
	}

	/* Converted while the memory is locked. */
	units = GlobalLock(memory);
	if (units == NULL) {
		job->code = EIO;
		(void)CloseClipboard();
		return;
	}
	bytes = GlobalSize(memory);
	clipboard_job_convert(job, units, (size_t)bytes / sizeof(uint16_t));
	(void)GlobalUnlock(memory);
	(void)CloseClipboard();
}

/* Converts the clipboard's UTF-16 (ending at its NUL) to the job's UTF-8, or says why not. */
static void
clipboard_job_convert(
	struct keiui_win32_paste_job *job,
	const uint16_t *units,
	size_t count)
{
	size_t used;
	size_t size;
	size_t length;
	char *data;
	char *shrunk;
	int error;

	/* The units up to the NUL that ends CF_UNICODETEXT (the memory may be longer than the text). */
	for (used = 0U; used < count; used++) {
		if (units[used] == 0U)
			break;
	}

	/* Each unit is at least one byte of UTF-8: too many units cannot fit. */
	if (used > job->limit) {
		job->code = EFBIG;
		return;
	}

	/* Room for the longest form, three bytes a unit, and the NUL. */
	if (used >= (SIZE_MAX - 1U) / 3U) {
		job->code = ENOMEM;
		return;
	}
	size = used * 3U + 1U;
	data = malloc(size);
	if (data == NULL) {
		job->code = ENOMEM;
		return;
	}

	/* The whole text fits, so the conversion cannot stop short. */
	error = keiui_win32_utf8_from_utf16(units, used, data, size, NULL);
	if (error != 0) {
		free(data);
		job->code = error;
		return;
	}

	/* The bytes the conversion wrote (it holds no NUL: the units had none). */
	length = strlen(data);
	if (length > job->limit) {
		free(data);
		job->code = EFBIG;
		return;
	}

	/* The room for the longest form given back (the paste holds the text until it is let go). */
	shrunk = realloc(data, length + 1U);
	if (shrunk != NULL)
		data = shrunk;

	/* Succeeded: the job's text. */
	job->data = data;
	job->length = length;
}

/* Tells whether the worker is done with a read, as it said under the lock. */
static int
clipboard_job_done(
	const struct keiui_win32_paste_job *job)
{
	int done;

	/* The worker's word. */
	AcquireSRWLockShared(&clipboard_lock);

	done = job->done;

	ReleaseSRWLockShared(&clipboard_lock);

	/* Succeeded: done or not. */
	return done;
}

/* Takes a done read into its paste: 1 taken, 0 while the worker reads. */
static int
clipboard_job_take(
	struct keiui_win32_paste *paste)
{
	struct keiui_win32_paste_job *job;
	int done;

	/* Done or not, as the worker said. */
	job = paste->job;
	done = clipboard_job_done(job);
	if (!done)
		return 0;

	/* What was read becomes the paste's. */
	paste->data = job->data;
	paste->length = job->length;
	paste->code = job->code;
	paste->job = NULL;
	free(job);

	/* Succeeded: taken. */
	return 1;
}

/*
 * Lets a paste's read go: one still queued or done is freed now, one the
 * worker reads is freed by the worker when it is done.
 */
static void
clipboard_job_abandon(
	struct keiui_win32_paste *paste)
{
	struct keiui_win32_paste_job *job;
	int reading;

	/* Nothing is read. */
	job = paste->job;
	if (job == NULL)
		return;
	paste->job = NULL;

	/* The worker's read is its to free; a queued one never reaches the worker. */
	AcquireSRWLockExclusive(&clipboard_lock);

	reading = 0;
	if (job == clipboard_reading) {
		job->abandoned = 1;
		reading = 1;
	} else if (!job->done) {
		clipboard_job_unqueue(job);
	}

	ReleaseSRWLockExclusive(&clipboard_lock);

	/* Freed here unless the worker reads it. */
	if (!reading) {
		free(job->data);
		free(job);
	}
}
