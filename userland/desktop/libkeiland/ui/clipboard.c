/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The window's clipboard through the compositor's (ws090-p004, Text Editor's
 * clipboard.c moved here, itself Terminal's; its drag and drop since WS131
 * p018): kl_window_copy makes the application's text the selection (a
 * wl_data_source offering UTF-8 and plain text), and kl_window_paste
 * receives the selection's text through a pipe.  While the window's own
 * text is the selection, a paste takes it directly (asking itself to write
 * into a pipe it reads would wait on itself).  A new selection is told as
 * a KL_WINDOW_SELECTION input.
 *
 * A drag over the window is taken when it has a type the window accepts
 * (kl_window_accept_drops): file names ("text/uri-list") first, then text,
 * as a copy until the application answers otherwise
 * (kl_window_answer_drop: move, copy or ask, or nothing).  Its enter,
 * motions, leave, the compositor's choice of action and the drop are the
 * window's inputs; kl_window_receive_drop reads what was dropped through a
 * pipe, or the window's own drag's data directly (its source would be
 * asked to send in a dispatch the reader is waiting in), and
 * kl_window_finish_drop ends it (kl_window_take_drop does both, as a
 * copy).  kl_window_start_drag starts a drag out of the window of the data
 * of a few types (kl_window_drag_text: of text), whose end is an input.
 *
 * KL_VERSION 137: the names of the offer's types are told
 * (kl_window_drop_offer_types) and what was dropped is read by one of them
 * (kl_window_receive_drop_type); all the reads of one drop wait
 * CLIPBOARD_DROP_MS together for the source.
 *
 * KL_VERSION 136: a window that accepts KL_DROP_ANY takes a drag of any
 * type.  The names of the offer's types are the window's while the drag is
 * over it, and the offer is accepted by the first of them when it has none
 * the window reads; nothing of such a drop is read.
 *
 * ws189-p002: a picture ("image/png", KL_DROP_IMAGE) is taken after file
 * names and before text; the application answers for each place the drag
 * is over (a repeated answer is not sent again); a drag out of the window
 * may carry a picture under the pointer (kl_window_start_drag_icon), a
 * surface of no role placed by its attach offset; and a source's writes
 * to a reader that went away end with EPIPE, not the program.
 *
 * KL_VERSION 130: a copy offers every type it was given, each under its own
 * name, and a paste asks for any type the selection offers.  The window
 * keeps its items beside the text and sends each by its name; a copy without
 * a text offers no text type.  The primary selection has text alone.
 *
 * KL_VERSION 123: kl_window_copy_items copies by type and tells whether it
 * did; kl_window_paste_start reads a selection without waiting for its
 * owner: the pipe is read in the window's dispatches (at most
 * CLIPBOARD_PASTE_STEP bytes in one), a KL_WINDOW_PASTE input tells the
 * end, and kl_window_paste_data lends what came until
 * kl_window_paste_end.  A text sent to another program is written without
 * waiting for its reader either: what it does not take at once is kept and
 * written in later dispatches.  What is copied and pasted is never logged.
 *
 * A pipe ends the same way when its owner has written everything and when
 * its owner has died part of the way through.  After the end of a longer
 * text the compositor is therefore asked whether the selection still has an
 * owner (CLIPBOARD_ASKS); when it has none, nothing is pasted.
 *
 * The data device, the selection's offer and the types of an offer being
 * described are kept once for an application (struct keiui_data_device),
 * and once for a window without one: a compositor lets a source be read
 * from one device of a connection at a time.  A drag names a surface, which
 * picks the window it is told to.
 *
 * Without a data device manager (another compositor) the clipboard is the
 * window's own.
 */

#include "window.h"

#include <primary-selection-unstable-v1-client-protocol.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The text types the window offers and takes. */
#define CLIPBOARD_TYPE_UTF8	"text/plain;charset=utf-8"
#define CLIPBOARD_TYPE_PLAIN	"text/plain"
#define CLIPBOARD_TYPE_URIS	"text/uri-list"
#define CLIPBOARD_TYPE_PNG	"image/png"

/*
 * The type password managers mark a secret copy with, and what a reader
 * asking for it is sent.  The type's name tells nothing of the text; a
 * reader that does not know it takes the text types as before, and one that
 * does (the clipboard's history) keeps none of it.
 */
#define CLIPBOARD_TYPE_SECRET	"x-kde-passwordManagerHint"
#define CLIPBOARD_SECRET_ANSWER	"secret"

/* The most a drop's data may be, in bytes, by its type (WS131 p020: Files' file names; ws189: a picture, text). */
#define CLIPBOARD_URIS_MAX	((size_t)1024U * 1024U)
#define CLIPBOARD_IMAGE_MAX	((size_t)64U * 1024U * 1024U)
#define CLIPBOARD_TEXT_MAX	((size_t)16U * 1024U * 1024U)

/* The first room a drop's data is read into, in bytes (doubled as it grows). */
#define CLIPBOARD_DROP_CHUNK	((size_t)16384U)

/* What the drag's picture is shown at: its whole alpha in 255ths, its corner radius and its edge's alpha. */
#define CLIPBOARD_ICON_ALPHA	217U
#define CLIPBOARD_ICON_RADIUS	6
#define CLIPBOARD_ICON_EDGE	64U

/* The data device manager version the window uses, and how long a paste or drop waits. */
#define CLIPBOARD_VERSION	3U
#define CLIPBOARD_RECEIVE_MS	2000U
#define CLIPBOARD_DROP_MS	5000U

/* The most of a paste read in one dispatch, so that a long one does not hold the thread. */
#define CLIPBOARD_PASTE_STEP	((size_t)1048576U)

/* How long a paste waits for more and for all of it, and how long a reader of a text sent may take none of it (milliseconds). */
#define CLIPBOARD_PASTE_QUIET_MS	1000U
#define CLIPBOARD_PASTE_MS		10000U
#define CLIPBOARD_SENDING_MS		10000U

/*
 * The longest data, in bytes, that is whole without asking after its owner.
 * POSIX makes a write of up to this many bytes into a pipe all or nothing
 * (_POSIX_PIPE_BUF), so an owner that died left either all of it or none.
 */
#define CLIPBOARD_WHOLE_MAX	512U

/*
 * How many times the compositor is asked, one after the other, before the
 * selection is known to have kept its owner.  The first answer may come from
 * a pass that began before the owner went, and the second from the pass that
 * hears of it but answers this client first; the news is out by the third.
 */
#define CLIPBOARD_ASKS		3U

/*
 * A text sent ends at last even while its reader takes a little each time:
 * it has CLIPBOARD_SENDING_MS and a millisecond more for each of these bytes
 * (16 KB a second, so 16 MiB have under twenty minutes).  Else such a reader
 * holds the copy, and one of the window's places, for as long as it likes.
 */
#define CLIPBOARD_SENDING_BYTES_PER_MS	16U

/* The longest type name a source offers, in bytes (the compositor takes no longer). */
#define CLIPBOARD_TYPE_MAX	255U

static void clipboard_offer(void *data, struct wl_data_device *device, struct wl_data_offer *offer);
static void clipboard_enter(void *data, struct wl_data_device *device, uint32_t serial, struct wl_surface *surface, wl_fixed_t x, wl_fixed_t y, struct wl_data_offer *offer);
static void clipboard_refuse(struct keiui_data_device *record, uint32_t serial, struct wl_data_offer *offer);
static void clipboard_refused_end(struct keiui_data_device *record);
static void clipboard_leave(void *data, struct wl_data_device *device);
static void clipboard_motion(void *data, struct wl_data_device *device, uint32_t time, wl_fixed_t x, wl_fixed_t y);
static void clipboard_drop(void *data, struct wl_data_device *device);
static void clipboard_selection(void *data, struct wl_data_device *device, struct wl_data_offer *offer);
static void clipboard_type(void *data, struct wl_data_offer *offer, const char *mime_type);
static void clipboard_source_actions(void *data, struct wl_data_offer *offer, uint32_t actions);
static void clipboard_action(void *data, struct wl_data_offer *offer, uint32_t action);
static void clipboard_target(void *data, struct wl_data_source *source, const char *mime_type);
static void clipboard_send(void *data, struct wl_data_source *source, const char *mime_type, int32_t fd);
static void clipboard_cancelled(void *data, struct wl_data_source *source);
static void clipboard_dropped(void *data, struct wl_data_source *source);
static void clipboard_finished(void *data, struct wl_data_source *source);
static void clipboard_source_action(void *data, struct wl_data_source *source, uint32_t action);
static struct keiui_data_device *clipboard_device(const struct kl_window *window);
static struct kl_window *clipboard_next(const struct keiui_data_device *data, const struct kl_window *window);
static const struct kl_window *clipboard_copy_owner(const struct kl_window *window);
static void clipboard_copy_only(const struct kl_window *window);
static size_t clipboard_read(struct kl_window *window, struct wl_data_offer *offer, const char *type, char *text, size_t size);
static int clipboard_drop_read(int fd, size_t limit, uint64_t total_ms, char **data, size_t *length);
static int clipboard_drop_take(struct kl_window *window, const char *mime, size_t limit, char **data, size_t *length);
static void clipboard_drop_input(struct kl_window *window, unsigned kind, unsigned code, double x, double y);
static const char *clipboard_drop_type(const struct kl_window *window, unsigned *type);
static int clipboard_own_data(const struct kl_window *window, const char *type, const char **data, size_t *length);
static const struct kl_window *clipboard_drag_owner(const struct kl_window *window);
static void clipboard_drag_free(struct kl_window *window);
static void clipboard_drag_end(struct kl_window *window, unsigned dropped);
static size_t clipboard_drop_max(unsigned type);
static void clipboard_icon_make(struct kl_window *window, const struct kl_drag_icon *icon, int *hot_x, int *hot_y);
static void clipboard_icon_draw(uint32_t *out, int width, int height, const struct kl_drag_icon *icon);
static uint32_t clipboard_icon_edge(uint32_t pixel);
static void clipboard_icon_free(struct kl_window *window);
static void clipboard_source_offer(struct kl_window *window, struct wl_data_source *source, int secret);
static int clipboard_type_offered(const char *type);
static const struct keiui_copy_item *clipboard_copy_find(const struct keiui_copy_item *copies, unsigned count, const char *type);
static int clipboard_copy_add(struct keiui_copy_item *copies, unsigned *count, const struct kl_drag_data *item);
static void clipboard_copies_free(struct keiui_copy_item *copies, unsigned *count);
static int clipboard_type_listed(char *const *types, unsigned count, const char *type);
static void clipboard_types_free(char **types, unsigned *count);
static unsigned clipboard_paste_find(const struct kl_window *window, int32_t number);
static int clipboard_paste_own(const struct kl_window *window, struct keiui_paste *paste, unsigned selection, const char *type);
static int clipboard_paste_receive(struct kl_window *window, struct keiui_paste *paste, unsigned selection, const char *type);
static int clipboard_paste_pipe(int *pipes);
static void clipboard_paste_read(struct kl_window *window, struct keiui_paste *paste);
static void clipboard_paste_ask(struct kl_window *window, struct keiui_paste *paste);
static void clipboard_paste_settle(struct kl_window *window, struct keiui_paste *paste);
static void clipboard_paste_answered(void *data, struct wl_callback *callback, uint32_t serial);
static int clipboard_owner_gone(const struct kl_window *window, unsigned selection);
static int clipboard_paste_grow(struct keiui_paste *paste);
static void clipboard_paste_fail(struct keiui_paste *paste, int code);
static void clipboard_paste_tell(struct kl_window *window, struct keiui_paste *paste);
static void clipboard_paste_free(struct keiui_paste *paste);
static int clipboard_nonblocking(int fd);
static int clipboard_write(int fd, const char *data, size_t length, size_t *written);
static void clipboard_sending_end(struct keiui_sending *sending);
static int clipboard_sooner(int timeout_ms, uint64_t now, uint64_t due);

/* The data device's events. */
static const struct wl_data_device_listener device_listener = {
	clipboard_offer,
	clipboard_enter,
	clipboard_leave,
	clipboard_motion,
	clipboard_drop,
	clipboard_selection
};

/* Every offer's events. */
static const struct wl_data_offer_listener offer_listener = {
	clipboard_type,
	clipboard_source_actions,
	clipboard_action
};

/* The window's source's events. */
static const struct wl_data_source_listener source_listener = {
	clipboard_target,
	clipboard_send,
	clipboard_cancelled,
	clipboard_dropped,
	clipboard_finished,
	clipboard_source_action
};

/* The compositor's answer while a paste asks whether its owner is still there. */
static const struct wl_callback_listener paste_listener = {
	clipboard_paste_answered
};

/*
 * Binds the compositor's data device manager (from the registry).
 */
void
keiui_clipboard_bind(
	struct kl_window *window,
	struct wl_registry *registry,
	uint32_t name,
	uint32_t version)
{
	/* Version 3 is enough. */
	if (version > CLIPBOARD_VERSION)
		version = CLIPBOARD_VERSION;
	window->data_manager = wl_registry_bind(registry, name, &wl_data_device_manager_interface, version);
}

/*
 * Gets the seat's data device, once the globals are bound (without a
 * manager or a seat the clipboard stays the window's own).  The first
 * window of an application makes the application's; the later ones use it.
 */
void
keiui_clipboard_start(
	struct kl_window *window)
{
	struct keiui_data_device *data;

	/* The application's record, or the window's own without one. */
	data = &window->own_data;
	if (window->app != NULL)
		data = &window->app->data;

	/* Who the record belongs to. */
	window->data = data;
	data->app = window->app;
	data->window = NULL;
	if (window->app == NULL)
		data->window = window;

	/* Nothing to share through. */
	if (window->data_manager == NULL || window->seat == NULL)
		return;

	/* The record has its device already. */
	if (data->device != NULL)
		return;

	/* The device, and its events. */
	data->device = wl_data_device_manager_get_data_device(window->data_manager, window->seat);
	if (data->device != NULL)
		(void)wl_data_device_add_listener(data->device, &device_listener, data);
}

/*
 * Makes a text the selection (Copy, Cut).  The window keeps its own copy,
 * sent from there.
 */
void
kl_window_copy(
	struct kl_window *window,
	const char *text,
	size_t length)
{
	struct keiui_data_device *data;
	char *copy;

	/* The window's copy of the text; without memory the old one stays. */
	copy = malloc(length + 1U);
	if (copy == NULL)
		return;
	memcpy(copy, text, length);
	free(window->clipboard);
	window->clipboard = copy;
	window->clipboard_length = length;

	/* The items of the last copy go: this one is a text alone. */
	clipboard_copies_free(window->copies, &window->copy_count);
	data = clipboard_device(window);
	if (data == NULL)
		return;

	/* The last source goes. */
	if (window->data_source != NULL)
		wl_data_source_destroy(window->data_source);

	/* A source with the two text types, as the selection. */
	window->data_source = wl_data_device_manager_create_data_source(window->data_manager);
	if (window->data_source == NULL)
		return;
	clipboard_source_offer(window, window->data_source, 0);
	wl_data_device_set_selection(data->device, window->data_source, window->serial);
	clipboard_copy_only(window);
	(void)wl_display_flush(window->display);
}

/*
 * Receives the selection's text into a buffer (Paste): the program's own
 * directly, another client's through a pipe read until its end or
 * CLIPBOARD_RECEIVE_MS.  Returns the bytes (0 for none, and for a text that
 * did not come whole).
 */
size_t
kl_window_paste(
	struct kl_window *window,
	char *text,
	size_t size)
{
	struct keiui_data_device *data;
	const struct kl_window *owner;
	size_t length;

	/* The window's own text (the only one without the compositor's clipboard), or that of another window of the program which holds the selection. */
	data = clipboard_device(window);
	owner = window;
	if (data != NULL)
		owner = clipboard_copy_owner(window);

	/* Copied directly: a source of the program would be asked to send in a dispatch this read waits in. */
	if (owner != NULL) {
		length = owner->clipboard_length;
		if (length > size)
			length = size;
		if (length != 0U)
			memcpy(text, owner->clipboard, length);
		return length;
	}

	/* No text to receive, or asked from inside another paste's wait. */
	if (data->offer == NULL || !data->offer_text || window->paste_asking)
		return 0;

	/* The text, through a pipe. */
	length = clipboard_read(window, data->offer, CLIPBOARD_TYPE_UTF8, text, size);

	/* Succeeded: the bytes received. */
	return length;
}

/*
 * Tells whether the selection offers text to paste (the program's own
 * text, or another program's).
 */
int
kl_window_can_paste(
	const struct kl_window *window)
{
	const struct keiui_data_device *data;
	const struct kl_window *owner;

	/* The program's own text (the window's own without the compositor's clipboard, as kl_window_paste takes it). */
	data = clipboard_device(window);
	owner = window;
	if (data != NULL)
		owner = clipboard_copy_owner(window);
	if (owner != NULL && owner->clipboard_length != 0U)
		return 1;

	/* The program's own copy without a text: the offer the window still holds may be an older one. */
	if (owner != NULL && owner->clipboard == NULL)
		return 0;

	/* Another program's offer of text. */
	if (data != NULL && data->offer != NULL && data->offer_text)
		return 1;

	/* Nothing to paste. */
	return 0;
}

/*
 * Makes items the clipboard and tells whether it did (KL_VERSION 123): the
 * first "text/plain" item is offered as the text, and each other item under
 * its own type (KL_VERSION 130), the first of two of a type.  A type that is
 * empty or too long, the UTF-8 text's own name and the secret copy's hint,
 * and the items past KEIUI_COPY_ITEMS are left out.  A copy that fails
 * leaves the last one.  A KL_COPY_SECRET copy is also offered as the
 * password managers' hint, so that a clipboard's history does not keep it.
 *
 * Returns 0, EINVAL, ENOMEM, or ENOTSUP without an item to offer.
 */
int
kl_window_copy_items(
	struct kl_window *window,
	const struct kl_drag_data *items,
	size_t count,
	unsigned flags)
{
	const struct kl_drag_data *text;
	const struct keiui_copy_item *held;
	struct keiui_copy_item others[KEIUI_COPY_ITEMS];
	struct keiui_data_device *device;
	struct wl_data_source *source;
	unsigned other_count;
	size_t text_length;
	size_t index;
	char *copy;
	int offered;
	int error;
	int same;

	/* A window, some items, and only the flags known. */
	if (window == NULL || items == NULL || count == 0U || (flags & ~KL_COPY_SECRET) != 0U)
		return EINVAL;

	/* Every item has a type and its data; the first text item is the text offered. */
	text = NULL;
	for (index = 0; index < count; index++) {
		if (items[index].type == NULL)
			return EINVAL;
		if (items[index].data == NULL && items[index].length != 0U)
			return EINVAL;

		/* The first plain text. */
		same = strcmp(items[index].type, CLIPBOARD_TYPE_PLAIN);
		if (same == 0 && text == NULL)
			text = &items[index];
	}

	/* The window's copies of the items beside the text, before anything of the last copy goes. */
	other_count = 0U;
	for (index = 0; index < count; index++) {
		offered = clipboard_type_offered(items[index].type);
		if (!offered)
			continue;

		/* The first of a type counts, and there is room for a few. */
		held = clipboard_copy_find(others, other_count, items[index].type);
		if (held != NULL)
			continue;
		if (other_count == KEIUI_COPY_ITEMS)
			continue;

		/* The type and its bytes. */
		error = clipboard_copy_add(others, &other_count, &items[index]);
		if (error != 0) {
			clipboard_copies_free(others, &other_count);
			return error;
		}
	}

	/* Nothing that can be offered. */
	if (text == NULL && other_count == 0U)
		return ENOTSUP;

	/* The window's copy of the text, which a copy without one has not. */
	copy = NULL;
	text_length = 0U;
	if (text != NULL) {
		/* A length that leaves no room for the NUL after the copy. */
		if (text->length == SIZE_MAX) {
			clipboard_copies_free(others, &other_count);
			return ENOMEM;
		}

		/* The bytes, and a NUL after them. */
		copy = malloc(text->length + 1U);
		if (copy == NULL) {
			clipboard_copies_free(others, &other_count);
			return ENOMEM;
		}
		if (text->length != 0U)
			memcpy(copy, text->data, text->length);
		copy[text->length] = '\0';
		text_length = text->length;
	}

	/* The new source before anything goes, so that a failure leaves the last copy. */
	source = NULL;
	device = clipboard_device(window);
	if (device != NULL) {
		source = wl_data_device_manager_create_data_source(window->data_manager);
		if (source == NULL) {
			free(copy);
			clipboard_copies_free(others, &other_count);
			return ENOMEM;
		}
	}

	/* The text and the items in place of the last ones. */
	free(window->clipboard);
	window->clipboard = copy;
	window->clipboard_length = text_length;
	clipboard_copies_free(window->copies, &window->copy_count);
	memcpy(window->copies, others, sizeof(others[0]) * other_count);
	window->copy_count = other_count;

	/* Without the compositor's clipboard the window's own copy is all there is. */
	if (source == NULL)
		return 0;

	/* The last source goes, and the new one becomes the selection. */
	if (window->data_source != NULL)
		wl_data_source_destroy(window->data_source);
	window->data_source = source;
	clipboard_source_offer(window, source, (flags & KL_COPY_SECRET) != 0U);
	wl_data_device_set_selection(device->device, source, window->serial);
	clipboard_copy_only(window);
	(void)wl_display_flush(window->display);

	/* Succeeded: the compositor was given the items. */
	return 0;
}

/*
 * Starts a paste of a selection (KL_SELECTION_*) of at most limit bytes
 * (KL_VERSION 123) and gives its number; the clipboard is asked for any type
 * (KL_VERSION 130), the primary selection for "text/plain" only.  The
 * window's own selection is copied at once, another program's is asked for
 * through a pipe; either way the end comes as a KL_WINDOW_PASTE input from
 * a later dispatch.
 *
 * Returns 0, EINVAL, ENOTSUP, ENOENT when the selection has nothing of the
 * type, or ENOMEM (too many pastes under way, no memory or no pipe).
 */
int
kl_window_paste_start(
	struct kl_window *window,
	unsigned selection,
	const char *type,
	size_t limit,
	int32_t *number)
{
	struct keiui_paste *paste;
	unsigned index;
	int error;
	int same;
	int own;

	/* A window, a type, somewhere for the number and a limit. */
	if (window == NULL || type == NULL || number == NULL || limit == 0U)
		return EINVAL;

	/* The two selections; only the clipboard has a type beside plain text. */
	if (selection != KL_SELECTION_CLIPBOARD && selection != KL_SELECTION_PRIMARY)
		return ENOTSUP;
	same = strcmp(type, CLIPBOARD_TYPE_PLAIN);
	if (selection == KL_SELECTION_PRIMARY && same != 0)
		return ENOTSUP;

	/* A free place among the pastes. */
	for (index = 0; index < KEIUI_PASTES; index++) {
		if (window->pastes[index].state == KEIUI_PASTE_NONE)
			break;
	}

	/* All of them are under way or wait to be let go. */
	if (index == KEIUI_PASTES)
		return ENOMEM;

	/* The paste, with nothing read yet. */
	paste = &window->pastes[index];
	memset(paste, 0, sizeof(*paste));
	paste->fd = -1;
	paste->limit = limit;
	paste->selection = selection;

	/* The window's own data directly (asking itself would wait on itself), another program's through a pipe. */
	own = kl_window_selection_own(window, selection);
	if (own)
		error = clipboard_paste_own(window, paste, selection, type);
	else
		error = clipboard_paste_receive(window, paste, selection, type);
	if (error != 0)
		return error;

	/* Its number, never 0. */
	if (window->paste_number == INT32_MAX)
		window->paste_number = 0;
	window->paste_number++;
	paste->number = window->paste_number;
	paste->state = KEIUI_PASTE_READING;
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
	const struct keiui_paste *paste;
	unsigned index;

	/* A window and somewhere for the data. */
	if (window == NULL || data == NULL || length == NULL)
		return EINVAL;

	/* The paste of the number. */
	index = clipboard_paste_find(window, number);
	if (index == KEIUI_PASTES)
		return ENOENT;
	paste = &window->pastes[index];

	/* Not over, or its input not queued yet. */
	if (paste->state != KEIUI_PASTE_TOLD)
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
 * Lets a paste go, ended or not: its pipe and data go, and its input, if
 * it waits in the queue, is taken out.
 */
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
	if (index == KEIUI_PASTES)
		return;

	/* Its input, which the application must not see after this. */
	if (window->pastes[index].state == KEIUI_PASTE_TOLD)
		keiui_window_forget_paste(window, number);

	/* The pipe and the data. */
	clipboard_paste_free(&window->pastes[index]);
}

/*
 * Lists the pipes a dispatch waits for: each paste's that is read and each
 * text's that is still sent, at most room of them.  Returns their count.
 */
unsigned
keiui_clipboard_fds(
	struct kl_window *window,
	struct pollfd *fds,
	unsigned room)
{
	const struct keiui_paste *paste;
	const struct keiui_sending *sending;
	unsigned index;
	unsigned used;

	/* The pipes read. */
	used = 0U;
	for (index = 0; index < KEIUI_PASTES; index++) {
		paste = &window->pastes[index];
		if (paste->state != KEIUI_PASTE_READING || paste->fd < 0)
			continue;
		if (used == room)
			break;
		fds[used].fd = paste->fd;
		fds[used].events = POLLIN;
		fds[used].revents = 0;
		used++;
	}

	/* The pipes written. */
	for (index = 0; index < KEIUI_SENDINGS; index++) {
		sending = &window->sendings[index];
		if (sending->data == NULL)
			continue;
		if (used == room)
			break;
		fds[used].fd = sending->fd;
		fds[used].events = POLLOUT;
		fds[used].revents = 0;
		used++;
	}

	/* Succeeded: the descriptors listed. */
	return used;
}

/*
 * Shortens a dispatch's wait (milliseconds, -1 for ever) to the times of
 * the window's pastes and sendings; no wait while a paste's end waits to
 * be told.
 */
int
keiui_clipboard_wait(
	const struct kl_window *window,
	int timeout_ms)
{
	const struct keiui_paste *paste;
	const struct keiui_sending *sending;
	uint64_t now;
	unsigned index;

	/* Each paste: its end to tell now, or the sooner of its two times. */
	now = keiui_clock_ms();
	for (index = 0; index < KEIUI_PASTES; index++) {
		paste = &window->pastes[index];
		if (paste->state == KEIUI_PASTE_ENDED)
			return 0;

		/* The compositor's answer, which its own descriptor wakes the wait for. */
		if (paste->state == KEIUI_PASTE_ASKING)
			timeout_ms = clipboard_sooner(timeout_ms, now, paste->due_ms);
		if (paste->state != KEIUI_PASTE_READING)
			continue;

		/* The window's own text ends at the next dispatch. */
		if (paste->fd < 0)
			return 0;
		timeout_ms = clipboard_sooner(timeout_ms, now, paste->quiet_due_ms);
		timeout_ms = clipboard_sooner(timeout_ms, now, paste->due_ms);
	}

	/* Each text still sent: when it is given up. */
	for (index = 0; index < KEIUI_SENDINGS; index++) {
		sending = &window->sendings[index];
		if (sending->data == NULL)
			continue;
		timeout_ms = clipboard_sooner(timeout_ms, now, sending->due_ms);
		timeout_ms = clipboard_sooner(timeout_ms, now, sending->end_ms);
	}

	/* Succeeded: the wait. */
	return timeout_ms;
}

/*
 * Moves the window's pastes and texts sent on after a dispatch's wait, gives
 * up what ran out of time, and queues the input of each paste that is over.
 * Each pipe is tried whether or not the wait woke for it: after a busy spell
 * the answer is in the pipe already, and a pipe the wait had no room for
 * moves on too.  An input the full queue has no room for is queued by a
 * later call.
 */
void
keiui_clipboard_step(
	struct kl_window *window)
{
	struct keiui_sending *sending;
	struct keiui_paste *paste;
	uint64_t now;
	size_t written;
	unsigned index;
	int error;

	/* Each paste: read what came, give up what waited too long, tell what is over. */
	now = keiui_clock_ms();
	for (index = 0; index < KEIUI_PASTES; index++) {
		paste = &window->pastes[index];
		if (paste->state == KEIUI_PASTE_READING && paste->fd < 0)
			paste->state = KEIUI_PASTE_ENDED;
		if (paste->state == KEIUI_PASTE_READING)
			clipboard_paste_read(window, paste);

		/* Still being read past one of its times. */
		if (paste->state == KEIUI_PASTE_READING) {
			if (now >= paste->quiet_due_ms || now >= paste->due_ms)
				clipboard_paste_fail(paste, ETIMEDOUT);
		}

		/* Read to its end, the compositor asked whether the owner is still there. */
		if (paste->state == KEIUI_PASTE_ASKING)
			clipboard_paste_settle(window, paste);

		/* Over, its input not queued yet. */
		if (paste->state == KEIUI_PASTE_ENDED)
			clipboard_paste_tell(window, paste);
	}

	/* Each text still sent: more of it, until it is all written, fails or is given up. */
	for (index = 0; index < KEIUI_SENDINGS; index++) {
		sending = &window->sendings[index];
		if (sending->data == NULL)
			continue;
		written = sending->written;
		error = clipboard_write(sending->fd, sending->data, sending->length, &sending->written);

		/* The reader's time starts again while it takes some. */
		if (sending->written != written)
			sending->due_ms = now + CLIPBOARD_SENDING_MS;

		if (error != EAGAIN || now >= sending->due_ms || now >= sending->end_ms)
			clipboard_sending_end(sending);
	}
}

/*
 * Writes a text into another program's descriptor without waiting for the
 * reader, and closes it when all is written; what is not taken at once is
 * written by later dispatches from a copy.  A place among the texts on their
 * way and the copy are had before anything is written: without them the
 * descriptor is closed with nothing, never part of the way through.
 */
void
keiui_clipboard_send_text(
	struct kl_window *window,
	int fd,
	const char *text,
	size_t length)
{
	struct keiui_sending *sending;
	uint64_t now;
	unsigned index;
	size_t written;
	char *copy;
	int error;

	/* A descriptor that does not block. */
	error = clipboard_nonblocking(fd);
	if (error != 0) {
		close(fd);
		return;
	}

	/* A free place for it; too many on their way leave none. */
	for (index = 0; index < KEIUI_SENDINGS; index++) {
		if (window->sendings[index].data == NULL)
			break;
	}
	if (index == KEIUI_SENDINGS) {
		close(fd);
		return;
	}

	/* An empty text is sent by the end alone. */
	if (length == 0U) {
		close(fd);
		return;
	}

	/* A copy of it (the window's text may change before it is written). */
	copy = malloc(length);
	if (copy == NULL) {
		close(fd);
		return;
	}
	memcpy(copy, text, length);

	/* As much as the reader takes now; all of it, or a failure, ends here. */
	written = 0;
	error = clipboard_write(fd, copy, length, &written);
	if (error != EAGAIN) {
		free(copy);
		close(fd);
		return;
	}

	/* Kept until it is written or given up. */
	now = keiui_clock_ms();
	sending = &window->sendings[index];
	sending->fd = fd;
	sending->data = copy;
	sending->length = length;
	sending->written = written;
	sending->due_ms = now + CLIPBOARD_SENDING_MS;
	sending->end_ms = sending->due_ms + length / CLIPBOARD_SENDING_BYTES_PER_MS;
}

/*
 * Reads a selection's data from a pipe into a buffer, waiting for it, until
 * its end, a full buffer or CLIPBOARD_RECEIVE_MS.  Data that did not come
 * whole (the time is up, a read failed, the owner died part of the way
 * through) is none at all; what is longer than the buffer is cut.  The
 * caller closes fd.  Returns the bytes read.
 */
size_t
keiui_clipboard_receive(
	struct kl_window *window,
	int fd,
	unsigned selection,
	char *text,
	size_t size)
{
	struct pollfd descriptor;
	uint64_t deadline;
	uint64_t now;
	size_t length;
	ssize_t got;
	unsigned asked;
	int ready;
	int gone;

	/* The data, until the writer closes or the buffer is full. */
	length = 0;
	deadline = keiui_clock_ms() + CLIPBOARD_RECEIVE_MS;
	while (length < size) {
		/* The time is up: what came so far is not the whole. */
		now = keiui_clock_ms();
		if (now >= deadline)
			return 0;

		/* The pipe becomes readable. */
		descriptor.fd = fd;
		descriptor.events = POLLIN;
		descriptor.revents = 0;
		ready = poll(&descriptor, 1, 100);
		if (ready <= 0)
			continue;

		/* What came. */
		got = read(fd, text + length, size - length);
		if (got < 0 && errno == EINTR)
			continue;
		if (got < 0)
			return 0;

		/* The writer closed. */
		if (got == 0)
			break;
		length += (size_t)got;
	}

	/* A full buffer, or data too short to have come in part. */
	if (length == size || length <= CLIPBOARD_WHOLE_MAX)
		return length;

	/*
	 * Asks the compositor whether the owner is still there.  A listener run
	 * meanwhile may ask for a paste of its own, into the same buffer of the
	 * application's: it gets nothing.
	 */
	window->paste_asking = 1;
	for (asked = 0; asked < CLIPBOARD_ASKS; asked++) {
		ready = wl_display_roundtrip(window->display);
		if (ready < 0)
			break;
	}

	window->paste_asking = 0;

	/* A broken connection tells nothing of the owner. */
	if (ready < 0)
		return 0;

	/* An owner that went may have left a part. */
	gone = clipboard_owner_gone(window, selection);
	if (gone)
		return 0;

	/* Succeeded: the bytes read, all of them. */
	return length;
}

/*
 * Tells whether the window's own text is a selection (KL_SELECTION_*): a
 * paste then takes it directly.  Without the compositor's selection the
 * window's own is the only one.
 */
int
kl_window_selection_own(
	const struct kl_window *window,
	unsigned which)
{
	const struct keiui_data_device *data;

	/* The primary selection's source. */
	if (which == KL_SELECTION_PRIMARY) {
		if (window->primary_device == NULL || window->primary_source != NULL)
			return 1;
		return 0;
	}

	/* The clipboard's source, while it is the selection (it goes when cancelled). */
	data = clipboard_device(window);
	if (data == NULL || window->data_source != NULL)
		return 1;

	/* Another program's. */
	return 0;
}

/*
 * Takes the drags of some types (KL_DROP_*; 0 refuses every drag).
 * Returns 0, or EINVAL for another type.
 */
int
kl_window_accept_drops(
	struct kl_window *window,
	unsigned types)
{
	/* A window, and only the types known. */
	if (window == NULL || (types & ~(KL_DROP_TEXT | KL_DROP_URIS | KL_DROP_IMAGE | KL_DROP_ANY)) != 0U)
		return EINVAL;

	/* Taken from the next drag that comes over the window. */
	window->drop_types = types;
	return 0;
}

/*
 * Answers the compositor for the drag over the window (KL_VERSION 46): the
 * actions taken (KL_DND_*; 0 takes nothing) and the one preferred.  Until
 * the application answers, a drag it accepts is taken as a copy.
 */
void
kl_window_answer_drop(
	struct kl_window *window,
	unsigned actions,
	unsigned preferred)
{
	const char *mime;
	unsigned type;
	uint32_t version;

	/* Only a drag over the window. */
	if (window->drop_offer == NULL)
		return;

	/* The same answer as the last one is not sent again (an application answers at each motion). */
	if (window->drop_answered &&
	    window->drop_answer_actions == actions &&
	    window->drop_answer_preferred == preferred)
		return;

	/* Remembers what was answered, so the next motion's identical answer is skipped. */
	window->drop_answered = 1;
	window->drop_answer_actions = actions;
	window->drop_answer_preferred = preferred;

	/* Its type taken, or none. */
	mime = clipboard_drop_type(window, &type);

	/* A drag of no type the window reads, taken as any, is accepted by its first name. */
	if (mime == NULL &&
	    (window->drop_offered & KL_DROP_ANY) != 0U &&
	    window->drop_name_count != 0U)
		mime = window->drop_names[0];

	/* A refusal, with no action, accepts no type. */
	if (actions == 0U)
		mime = NULL;
	wl_data_offer_accept(window->drop_offer, window->drop_serial, mime);

	/* The actions taken and the one preferred (version 3). */
	version = wl_proxy_get_version((struct wl_proxy *)window->drop_offer);
	if (version >= CLIPBOARD_VERSION)
		wl_data_offer_set_actions(window->drop_offer, actions, preferred);
	(void)wl_display_flush(window->display);
}

/*
 * Reads what was dropped on the window into memory of its own (the caller
 * frees it): the file names ("text/uri-list" as it is), the picture (a
 * PNG) or the text, and tells which (KL_DROP_*).  The drop waits for
 * kl_window_finish_drop.  Returns 0, ENOENT without a drop, ENOMEM, E2BIG
 * past the type's limit (clipboard_drop_max), ETIMEDOUT when the source
 * takes too long, or the poll or read error.
 */
int
kl_window_receive_drop(
	struct kl_window *window,
	char **data,
	size_t *length,
	unsigned *type)
{
	const char *mime;
	size_t limit;
	int error;

	/* Nothing yet. */
	*data = NULL;
	*length = 0;
	*type = 0U;
	if (window->drop_offer == NULL)
		return ENOENT;

	/* The type it is read as. */
	mime = clipboard_drop_type(window, type);
	if (mime == NULL)
		return ENOENT;

	/* The most of that type that is read. */
	limit = clipboard_drop_max(*type);

	/* The data of that type. */
	error = clipboard_drop_take(window, mime, limit, data, length);
	return error;
}

/*
 * Gives the names of every type the drag over the window offers, in the
 * source's order, and how many (KL_VERSION 137); NULL and 0 without a drag.
 * The names are the window's until it takes its next input.
 */
const char *const *
kl_window_drop_offer_types(
	struct kl_window *window,
	size_t *count)
{
	/* No drag, or no name kept of it. */
	*count = 0U;
	if (window->drop_offer == NULL || window->drop_name_count == 0U)
		return NULL;

	/* Succeeded: the names themselves. */
	*count = window->drop_name_count;
	return (const char *const *)window->drop_names;
}

/*
 * Reads what was dropped on the window as one of the types it offers, up to
 * limit bytes, into memory the caller frees (KL_VERSION 137), a NUL after
 * them.  The drop waits for kl_window_finish_drop.  Returns 0, ENOENT
 * without a drop or for a type it does not offer, EINVAL without a type or
 * with a limit of 0, E2BIG past the limit, ETIMEDOUT once the drop's reads
 * have waited CLIPBOARD_DROP_MS, ENOMEM, or the poll or read error.
 */
int
kl_window_receive_drop_type(
	struct kl_window *window,
	const char *type,
	size_t limit,
	char **data,
	size_t *length)
{
	unsigned index;
	int same;
	int error;

	/* Nothing yet. */
	*data = NULL;
	*length = 0;
	if (type == NULL || limit == 0U)
		return EINVAL;
	if (window->drop_offer == NULL)
		return ENOENT;

	/* A type the drag offers. */
	for (index = 0; index < window->drop_name_count; index++) {
		same = strcmp(window->drop_names[index], type);
		if (same == 0)
			break;
	}
	if (index == window->drop_name_count)
		return ENOENT;

	/* Its data. */
	error = clipboard_drop_take(window, type, limit, data, length);
	if (error != 0)
		return error;

	/* The program's own drag's data comes whole: the limit is kept here. */
	if (*length > limit) {
		free(*data);
		*data = NULL;
		*length = 0;
		return E2BIG;
	}

	/* Succeeded: the data, ended by a NUL. */
	return 0;
}

/*
 * Ends the drop on the window: finished with the action carried out
 * (KL_DND_*), or given up with 0 (the source's drag is then cancelled).
 */
void
kl_window_finish_drop(
	struct kl_window *window,
	unsigned action)
{
	uint32_t version;

	/* Only a drop. */
	window->drop_pending = 0;
	if (window->drop_offer == NULL)
		return;

	/* The action carried out, then finished (version 3). */
	version = wl_proxy_get_version((struct wl_proxy *)window->drop_offer);
	if (action != 0U && version >= CLIPBOARD_VERSION) {
		wl_data_offer_set_actions(window->drop_offer, action, action);
		wl_data_offer_finish(window->drop_offer);
	}

	/* The offer and its types' names go either way. */
	wl_data_offer_destroy(window->drop_offer);
	window->drop_offer = NULL;
	clipboard_types_free(window->drop_names, &window->drop_name_count);
	(void)wl_display_flush(window->display);
}

/*
 * Reads what was dropped on the window into a buffer and finishes the drop
 * as a copy: the file names ("text/uri-list" as it is) or the text, and
 * tells which (KL_DROP_*, 0 with nothing).  Returns the bytes.
 */
size_t
kl_window_take_drop(
	struct kl_window *window,
	char *text,
	size_t size,
	unsigned *type)
{
	char *data;
	size_t length;
	int error;

	/* Only a drop waiting, taken once. */
	*type = 0U;
	if (!window->drop_pending)
		return 0;

	/* What was dropped, as much as the buffer holds. */
	length = 0;
	error = kl_window_receive_drop(window, &data, &length, type);
	if (error == 0) {
		if (length > size)
			length = size;
		if (length != 0U)
			memcpy(text, data, length);
		free(data);
	}

	/* The drop is finished as a copy. */
	kl_window_finish_drop(window, KL_DND_COPY);

	/* Succeeded: the bytes. */
	return length;
}

/*
 * Starts a drag out of the window from the press with the serial
 * (KL_VERSION 46): a source offering each type's data (copied), with the
 * actions it allows (KL_DND_*).  Its end comes as KL_WINDOW_DRAG_DONE.
 * Returns 0, EINVAL, ENOTSUP without the compositor's drag and drop, EBUSY
 * while a drag goes on, or ENOMEM.
 */
int
kl_window_start_drag(
	struct kl_window *window,
	const struct kl_drag_data *data,
	size_t count,
	unsigned actions,
	uint32_t serial)
{
	int error;

	/* The same drag without a picture. */
	error = kl_window_start_drag_icon(window, data, count, actions, serial, NULL);
	if (error != 0)
		return error;

	/* Succeeded: the drag starts from the window. */
	return 0;
}

/*
 * Starts a drag out of the window as kl_window_start_drag does, carrying a
 * picture under the pointer (KL_VERSION 70; NULL for none): shrunk to
 * KL_DRAG_ICON_MAX on its longer side, a little see-through, with its hot
 * point under the pointer.  A picture that cannot be made (no shared
 * memory) leaves the drag without it.  Returns as kl_window_start_drag does.
 */
int
kl_window_start_drag_icon(
	struct kl_window *window,
	const struct kl_drag_data *data,
	size_t count,
	unsigned actions,
	uint32_t serial,
	const struct kl_drag_icon *icon)
{
	struct keiui_data_device *device;
	uint32_t version;
	size_t index;
	int hot_x;
	int hot_y;

	/* Some types, as many as are kept. */
	if (window == NULL ||
	    data == NULL ||
	    count == 0U ||
	    count > KEIUI_DRAG_TYPES)
		return EINVAL;

	/* Only with the compositor's drag and drop, and one drag at a time. */
	device = clipboard_device(window);
	if (device == NULL)
		return ENOTSUP;
	if (window->drag_source != NULL)
		return EBUSY;

	/* A copy of each type and its data. */
	for (index = 0; index < count; index++) {
		window->drag_types[index] = strdup(data[index].type);
		window->drag_data[index] = malloc(data[index].length + 1U);
		window->drag_count = (unsigned)index + 1U;
		if (window->drag_types[index] == NULL || window->drag_data[index] == NULL) {
			clipboard_drag_free(window);
			return ENOMEM;
		}

		/* The data copied, kept until the drag ends (a type without data yet is filled later, kl_window_drag_fill). */
		if (data[index].data != NULL && data[index].length != 0U)
			memcpy(window->drag_data[index], data[index].data, data[index].length);
		window->drag_lengths[index] = data[index].length;
		if (data[index].data == NULL)
			window->drag_lengths[index] = 0;
	}

	/* The source, offering the types. */
	window->drag_source = wl_data_device_manager_create_data_source(window->data_manager);
	if (window->drag_source == NULL) {
		clipboard_drag_free(window);
		return ENOMEM;
	}

	/* Its events, and each type offered. */
	(void)wl_data_source_add_listener(window->drag_source, &source_listener, window);
	for (index = 0; index < count; index++)
		wl_data_source_offer(window->drag_source, data[index].type);

	/* Its actions (version 3). */
	window->drag_action = 0U;
	version = wl_proxy_get_version((struct wl_proxy *)window->drag_source);
	if (version >= CLIPBOARD_VERSION)
		wl_data_source_set_actions(window->drag_source, actions);

	/* The picture's surface. */
	hot_x = 0;
	hot_y = 0;
	if (icon != NULL)
		clipboard_icon_make(window, icon, &hot_x, &hot_y);

	/* The drag starts from the window. */
	wl_data_device_start_drag(device->device, window->drag_source, window->surface, window->drag_icon, serial);

	/*
	 * Its picture's corner starts at the pointer; attached after the drag
	 * names it, its offset puts the hot point under the pointer (Wayland's
	 * rule for a drag's icon).
	 */
	if (window->drag_icon != NULL) {
		wl_surface_attach(window->drag_icon, window->drag_icon_buffer.buffer, -hot_x, -hot_y);
		wl_surface_damage(window->drag_icon, 0, 0, window->drag_icon_buffer.width, window->drag_icon_buffer.height);
		wl_surface_commit(window->drag_icon);
	}

	/* Succeeded: the drag goes on. */
	(void)wl_display_flush(window->display);
	return 0;
}

/*
 * Gives the data of a type of the window's drag that started without it
 * (KL_VERSION 70): a program that must make it (a picture encoded) starts
 * the drag first, while the button is still held, and fills it before it
 * dispatches again -- the compositor asks for the data only after a drop,
 * which the program hears in a later dispatch.  Returns 0, ENOENT without
 * the drag or the type, or ENOMEM.
 */
int
kl_window_drag_fill(
	struct kl_window *window,
	const char *type,
	const void *data,
	size_t length)
{
	char *copy;
	unsigned index;
	int same;

	/* Only the window's own drag. */
	if (window == NULL || type == NULL || window->drag_source == NULL)
		return ENOENT;

	/* The type among the drag's. */
	for (index = 0; index < window->drag_count; index++) {
		same = strcmp(window->drag_types[index], type);
		if (same == 0)
			break;
	}

	/* Not one of the drag's types. */
	if (index == window->drag_count)
		return ENOENT;

	/* A copy of the data, in place of what was there. */
	copy = malloc(length + 1U);
	if (copy == NULL)
		return ENOMEM;
	if (data != NULL && length != 0U)
		memcpy(copy, data, length);
	free(window->drag_data[index]);
	window->drag_data[index] = copy;
	window->drag_lengths[index] = length;
	if (data == NULL)
		window->drag_lengths[index] = 0;

	/* Succeeded: a drop reads it. */
	return 0;
}

/*
 * Starts a drag of text out of the window, from the press with the serial:
 * the two text types, as a copy.  Returns as kl_window_start_drag does.
 */
int
kl_window_drag_text(
	struct kl_window *window,
	const char *text,
	size_t length,
	uint32_t serial)
{
	struct kl_drag_data data[2];
	int error;

	/* UTF-8 and plain text, the same bytes. */
	data[0].type = CLIPBOARD_TYPE_UTF8;
	data[0].data = text;
	data[0].length = length;
	data[1].type = CLIPBOARD_TYPE_PLAIN;
	data[1].data = text;
	data[1].length = length;

	/* The drag, which copies. */
	error = kl_window_start_drag(window, data, 2U, KL_DND_COPY, serial);
	return error;
}

/*
 * Destroys the clipboard's objects (before the seat they belong to), and
 * lets go of the pastes and the texts still on their way.  An application's
 * data device stays for its other windows.
 */
void
keiui_clipboard_close(
	struct kl_window *window)
{
	unsigned index;

	/* The pastes under way, then the texts not all written (their readers see the end). */
	for (index = 0; index < KEIUI_PASTES; index++)
		clipboard_paste_free(&window->pastes[index]);
	for (index = 0; index < KEIUI_SENDINGS; index++) {
		if (window->sendings[index].data != NULL)
			clipboard_sending_end(&window->sendings[index]);
	}

	/* A drag is over this window no more. */
	if (window->data != NULL && window->data->over == window)
		window->data->over = NULL;

	/* The offers, the sources, the drag's picture, the window's own device and the manager. */
	if (window->drop_offer != NULL)
		wl_data_offer_destroy(window->drop_offer);
	if (window->drag_source != NULL)
		wl_data_source_destroy(window->drag_source);
	window->drop_offer = NULL;
	window->drag_source = NULL;
	clipboard_types_free(window->drop_names, &window->drop_name_count);
	clipboard_drag_free(window);
	clipboard_icon_free(window);
	clipboard_copies_free(window->copies, &window->copy_count);
	if (window->data_source != NULL)
		wl_data_source_destroy(window->data_source);
	if (window->data == &window->own_data)
		keiui_clipboard_device_close(&window->own_data);
	if (window->data_manager != NULL)
		wl_data_device_manager_destroy(window->data_manager);
	window->data_source = NULL;
	window->data = NULL;
	window->data_manager = NULL;
}

/*
 * Destroys the data device of a record and the selection's offer it holds,
 * and empties the record.  The connection must still be open.
 */
void
keiui_clipboard_device_close(
	struct keiui_data_device *data)
{
	/* The offers, then the device that gave them. */
	clipboard_refused_end(data);
	if (data->offer != NULL)
		wl_data_offer_destroy(data->offer);
	if (data->device != NULL)
		wl_data_device_release(data->device);

	/* The names of the types heard. */
	clipboard_types_free(data->offer_types, &data->offer_type_count);
	clipboard_types_free(data->pending_types, &data->pending_type_count);

	/* Nothing is held. */
	memset(data, 0, sizeof(*data));
}

/* Takes a new offer: its types are heard next. */
static void
clipboard_offer(
	void *data,
	struct wl_data_device *device,
	struct wl_data_offer *offer)
{
	struct keiui_data_device *record;

	/* The offer being described, with no type yet. */
	(void)device;
	record = data;
	record->pending_text = 0;
	record->pending_uris = 0;
	record->pending_image = 0;
	record->pending_utf8 = 0;
	clipboard_types_free(record->pending_types, &record->pending_type_count);
	(void)wl_data_offer_add_listener(offer, &offer_listener, record);
}

/*
 * A drag comes over a window of the program, named by its surface: taken as
 * a copy when it has a type the window accepts (file names first, then a
 * picture, then text, or any type for KL_DROP_ANY), refused otherwise; the
 * window hears it came (whether it is its own drag in pressed).
 */
static void
clipboard_enter(
	void *data,
	struct wl_data_device *device,
	uint32_t serial,
	struct wl_surface *surface,
	wl_fixed_t x,
	wl_fixed_t y,
	struct wl_data_offer *offer)
{
	struct kl_window_event *event;
	struct keiui_data_device *record;
	struct kl_window *window;
	unsigned offered;

	/* The window whose surface the drag came over. */
	(void)device;
	record = data;
	record->over = NULL;
	clipboard_refused_end(record);
	for (window = clipboard_next(record, NULL); window != NULL; window = clipboard_next(record, window)) {
		if (surface != NULL && window->surface == surface)
			break;
	}

	/* A drag over another surface of the program is refused. */
	if (window == NULL) {
		if (offer != NULL)
			clipboard_refuse(record, serial, offer);
		return;
	}

	/* An offer left from an earlier drag goes. */
	if (window->drop_offer != NULL && window->drop_offer != offer)
		wl_data_offer_destroy(window->drop_offer);
	window->drop_offer = NULL;
	window->drop_pending = 0;
	window->drop_answered = 0;
	clipboard_types_free(window->drop_names, &window->drop_name_count);
	if (offer == NULL)
		return;

	/* A drag of nothing the window takes is refused. */
	offered = 0U;
	if (record->pending_uris)
		offered |= KL_DROP_URIS;
	if (record->pending_image)
		offered |= KL_DROP_IMAGE;
	if (record->pending_text)
		offered |= KL_DROP_TEXT;
	if (record->pending_type_count != 0U)
		offered |= KL_DROP_ANY;
	offered &= window->drop_types;
	if (offered == 0U) {
		clipboard_refuse(record, serial, offer);
		return;
	}

	/* The drag's offer and place, taken as a copy until the application answers. */
	record->over = window;
	window->drop_offer = offer;
	window->drop_serial = serial;
	window->drop_offered = offered;
	window->drop_utf8 = record->pending_utf8;
	window->drop_x = keiui_window_pixels(window, wl_fixed_to_double(x));
	window->drop_y = keiui_window_pixels(window, wl_fixed_to_double(y));

	/* The names of the offer's types move to the window, before the answer names one. */
	memcpy(window->drop_names, record->pending_types, sizeof(record->pending_types[0]) * record->pending_type_count);
	window->drop_name_count = record->pending_type_count;
	record->pending_type_count = 0U;
	window->drop_read_ms = 0U;
	kl_window_answer_drop(window, KL_DND_COPY, KL_DND_COPY);

	/* Succeeded: the window hears it came, and whether it is its own. */
	event = keiui_window_push(window, KL_WINDOW_DROP_ENTER);
	if (event == NULL)
		return;
	event->code = offered;
	event->x = window->drop_x;
	event->y = window->drop_y;
	if (window->drag_source != NULL)
		event->pressed = 1;
}

/*
 * Refuses a drag where it is now.  Its offer is kept until the drag leaves:
 * a compositor may take the end of the offer for the end of the drag, which
 * would then not reach the next window.
 */
static void
clipboard_refuse(
	struct keiui_data_device *record,
	uint32_t serial,
	struct wl_data_offer *offer)
{
	/* No type of it is taken. */
	wl_data_offer_accept(offer, serial, NULL);
	record->refused = offer;
}

/* Destroys the offer of a drag refused, once the drag has left (nothing without one). */
static void
clipboard_refused_end(
	struct keiui_data_device *record)
{
	/* The offer goes. */
	if (record->refused != NULL)
		wl_data_offer_destroy(record->refused);
	record->refused = NULL;
}

/* The drag left the window: its offer goes (not one that was dropped and waits to be taken). */
static void
clipboard_leave(
	void *data,
	struct wl_data_device *device)
{
	struct keiui_data_device *record;
	struct kl_window *window;

	/* The drag is over no window any more. */
	(void)device;
	record = data;
	window = record->over;
	record->over = NULL;
	clipboard_refused_end(record);

	/* Nothing over a window, or a drop waiting. */
	if (window == NULL)
		return;
	if (window->drop_offer == NULL || window->drop_pending)
		return;

	/* The offer and its types' names, and the window hears the drag went. */
	wl_data_offer_destroy(window->drop_offer);
	window->drop_offer = NULL;
	clipboard_types_free(window->drop_names, &window->drop_name_count);
	clipboard_drop_input(window, KL_WINDOW_DROP_LEAVE, 0U, window->drop_x, window->drop_y);
}

/* A drag moves over the window: its place is kept for the drop, and the window hears it. */
static void
clipboard_motion(
	void *data,
	struct wl_data_device *device,
	uint32_t time,
	wl_fixed_t x,
	wl_fixed_t y)
{
	struct keiui_data_device *record;
	struct kl_window *window;

	/* The place, while the window takes the drag. */
	(void)device;
	(void)time;
	record = data;
	window = record->over;
	if (window == NULL || window->drop_offer == NULL)
		return;
	window->drop_x = keiui_window_pixels(window, wl_fixed_to_double(x));
	window->drop_y = keiui_window_pixels(window, wl_fixed_to_double(y));
	clipboard_drop_input(window, KL_WINDOW_DROP_MOTION, window->drop_offered, window->drop_x, window->drop_y);
}

/* The drag was dropped on the window: it waits for the application (a context menu now opens for it). */
static void
clipboard_drop(
	void *data,
	struct wl_data_device *device)
{
	struct keiui_data_device *record;
	struct kl_window *window;
	unsigned type;

	/* Only a drag a window took. */
	(void)device;
	record = data;
	window = record->over;
	if (window == NULL || window->drop_offer == NULL)
		return;

	/* The type it is read as, or any when the window reads none of them. */
	(void)clipboard_drop_type(window, &type);
	if (type == 0U && (window->drop_offered & KL_DROP_ANY) != 0U)
		type = KL_DROP_ANY;

	/* Succeeded: it waits, the drop's serial stands for the press, and the window hears it. */
	window->drop_pending = 1;
	window->press_serial = window->drop_serial;
	clipboard_drop_input(window, KL_WINDOW_DROP, type, window->drop_x, window->drop_y);
}

/* Takes the selection: the offer a paste receives from (the last one goes); each window of the record hears it changed. */
static void
clipboard_selection(
	void *data,
	struct wl_data_device *device,
	struct wl_data_offer *offer)
{
	struct kl_window_event *event;
	struct keiui_data_device *record;
	struct kl_window *window;
	struct wl_data_offer *previous;

	/* The last offer goes. */
	(void)device;
	record = data;
	previous = record->offer;
	if (record->offer != NULL && record->offer != offer)
		wl_data_offer_destroy(record->offer);

	/* The new one, with or without text. */
	record->offer = offer;
	record->offer_text = 0;
	record->offer_utf8 = 0;
	if (offer != NULL) {
		record->offer_text = record->pending_text;
		record->offer_utf8 = record->pending_utf8;
	}

	/* A new offer's type names move to the selection, which a later offer of a drag does not touch. */
	if (offer != previous) {
		clipboard_types_free(record->offer_types, &record->offer_type_count);
		if (offer != NULL) {
			memcpy(record->offer_types, record->pending_types, sizeof(record->pending_types[0]) * record->pending_type_count);
			record->offer_type_count = record->pending_type_count;
			record->pending_type_count = 0U;
		}
	}

	/* Each window's input. */
	for (window = clipboard_next(record, NULL); window != NULL; window = clipboard_next(record, window)) {
		event = keiui_window_push(window, KL_WINDOW_SELECTION);
		if (event != NULL) {
			event->code = KL_SELECTION_CLIPBOARD;
			event->pressed = record->offer_text;
		}
	}
}

/* Notes a type of the offer being described: its name, and whether it is either text type, file names, or a picture. */
static void
clipboard_type(
	void *data,
	struct wl_data_offer *offer,
	const char *mime_type)
{
	struct keiui_data_device *record;
	int utf8;
	int plain;
	int uris;
	int png;
	char *name;

	/* The name, for a paste by type; past the room, or without memory, it is left out. */
	(void)offer;
	record = data;
	if (record->pending_type_count < KEIUI_OFFER_TYPES) {
		name = strdup(mime_type);
		if (name != NULL) {
			record->pending_types[record->pending_type_count] = name;
			record->pending_type_count++;
		}
	}

	/* The UTF-8 text type, or plain text. */
	utf8 = strcmp(mime_type, CLIPBOARD_TYPE_UTF8);
	plain = strcmp(mime_type, CLIPBOARD_TYPE_PLAIN);
	if (utf8 == 0 || plain == 0)
		record->pending_text = 1;

	/* Which of the two (a drop reads the one the source has, ws189-p002). */
	if (utf8 == 0)
		record->pending_utf8 = 1;

	/* File names. */
	uris = strcmp(mime_type, CLIPBOARD_TYPE_URIS);
	if (uris == 0)
		record->pending_uris = 1;

	/* A picture. */
	png = strcmp(mime_type, CLIPBOARD_TYPE_PNG);
	if (png == 0)
		record->pending_image = 1;
}

/* The actions the drag's source offers are not needed (the compositor chooses). */
static void
clipboard_source_actions(
	void *data,
	struct wl_data_offer *offer,
	uint32_t actions)
{
	/* Nothing to do. */
	(void)data;
	(void)offer;
	(void)actions;
}

/* The compositor's choice of action for a drag over a window: that window hears it (after a drop, the drag may have left it). */
static void
clipboard_action(
	void *data,
	struct wl_data_offer *offer,
	uint32_t action)
{
	struct keiui_data_device *record;
	struct kl_window *window;

	/* The window whose drag offer this is. */
	record = data;
	for (window = clipboard_next(record, NULL); window != NULL; window = clipboard_next(record, window)) {
		if (window->drop_offer == offer)
			break;
	}

	/* Only a drag a window holds. */
	if (window == NULL)
		return;
	clipboard_drop_input(window, KL_WINDOW_DROP_ACTION, action, window->drop_x, window->drop_y);
}

/* A drop target took a type of the window's source: nothing to do. */
static void
clipboard_target(
	void *data,
	struct wl_data_source *source,
	const char *mime_type)
{
	/* Nothing to do. */
	(void)data;
	(void)source;
	(void)mime_type;
}

/* Writes the window's data of a type (the drag's, the copied text or an item beside it) into the descriptor another client reads, and closes it. */
static void
clipboard_send(
	void *data,
	struct wl_data_source *source,
	const char *mime_type,
	int32_t fd)
{
	const struct keiui_copy_item *item;
	struct kl_window *window;
	const char *text;
	size_t length;
	int plain;
	int utf8;
	int own;
	int secret;

	/* The copied item of the type (nothing of a type not offered), the text for either of its names. */
	window = data;
	text = NULL;
	length = 0;
	item = clipboard_copy_find(window->copies, window->copy_count, mime_type);
	if (item != NULL) {
		text = item->data;
		length = item->length;
	}

	/* The two names of the text. */
	plain = strcmp(mime_type, CLIPBOARD_TYPE_PLAIN);
	utf8 = strcmp(mime_type, CLIPBOARD_TYPE_UTF8);
	if (plain == 0 || utf8 == 0) {
		text = window->clipboard;
		length = window->clipboard_length;
	}

	/* The hint of a secret copy is a word of its own, never the text. */
	secret = strcmp(mime_type, CLIPBOARD_TYPE_SECRET);
	if (secret == 0 && source != window->drag_source) {
		text = CLIPBOARD_SECRET_ANSWER;
		length = sizeof(CLIPBOARD_SECRET_ANSWER) - 1U;
	}

	if (source == window->drag_source) {
		own = clipboard_own_data(window, mime_type, &text, &length);
		if (!own) {
			text = NULL;
			length = 0;
		}
	}

	/* All of it, without waiting for the reader; then its end. */
	keiui_clipboard_send_text(window, fd, text, length);
}

/* A source is not the selection any more, or a drag ended without a drop: the source goes. */
static void
clipboard_cancelled(
	void *data,
	struct wl_data_source *source)
{
	struct kl_window *window;

	/* A drag ends not dropped. */
	window = data;
	if (window->drag_source == source) {
		clipboard_drag_end(window, 0U);
		return;
	}

	/* The selection's source is destroyed; a paste now takes the other client's selection. */
	wl_data_source_destroy(source);
	if (window->data_source == source)
		window->data_source = NULL;
}

/* A drop of the window's drag: its end comes with finished. */
static void
clipboard_dropped(
	void *data,
	struct wl_data_source *source)
{
	/* Nothing to do. */
	(void)data;
	(void)source;
}

/* The window's drag ended dropped. */
static void
clipboard_finished(
	void *data,
	struct wl_data_source *source)
{
	struct kl_window *window;

	/* Only the drag's source. */
	window = data;
	if (window->drag_source != source)
		return;
	clipboard_drag_end(window, 1U);
}

/* The compositor's choice of action for the window's drag, told with its end. */
static void
clipboard_source_action(
	void *data,
	struct wl_data_source *source,
	uint32_t action)
{
	struct kl_window *window;

	/* Only the drag's source. */
	window = data;
	if (window->drag_source != source)
		return;
	window->drag_action = action;
}

/* Gives the data device record the window uses, or NULL when it has none to share through. */
static struct keiui_data_device *
clipboard_device(
	const struct kl_window *window)
{
	/* A window that shares nothing, or a record without a device. */
	if (window->data == NULL || window->data->device == NULL)
		return NULL;

	/* Succeeded: the record. */
	return window->data;
}

/* Walks the windows of a data device record: the first for NULL, the one after window else; NULL at the end. */
static struct kl_window *
clipboard_next(
	const struct keiui_data_device *data,
	const struct kl_window *window)
{
	/* The first: the application's list, or the window of a record of its own. */
	if (window == NULL) {
		if (data->app != NULL)
			return data->app->windows;
		return data->window;
	}

	/* A window alone has no other. */
	if (data->app == NULL)
		return NULL;

	/* Succeeded: the next of the application's. */
	return window->app_next;
}

/*
 * Finds the window of the program whose source holds the selection: the
 * window itself, or another window of its application; NULL when none does.
 */
static const struct kl_window *
clipboard_copy_owner(
	const struct kl_window *window)
{
	const struct kl_window *other;

	/* The window's own source. */
	if (window->data_source != NULL)
		return window;

	/* A window alone has no other. */
	if (window->app == NULL)
		return NULL;

	/* Another window of the application. */
	for (other = window->app->windows; other != NULL; other = other->app_next) {
		if (other->data_source != NULL)
			return other;
	}

	/* None holds it. */
	return NULL;
}

/*
 * Destroys the sources of the other windows of the window's record, after a
 * copy: the program has one source of the selection, the last copy's.
 */
static void
clipboard_copy_only(
	const struct kl_window *window)
{
	struct kl_window *other;

	/* Each window of the record but the one that copied. */
	for (other = clipboard_next(window->data, NULL); other != NULL; other = clipboard_next(window->data, other)) {
		if (other == window || other->data_source == NULL)
			continue;
		wl_data_source_destroy(other->data_source);
		other->data_source = NULL;
	}
}

/*
 * Reads a type of an offer of the clipboard through a pipe.  Returns the
 * bytes read (0 for none).
 */
static size_t
clipboard_read(
	struct kl_window *window,
	struct wl_data_offer *offer,
	const char *type,
	char *text,
	size_t size)
{
	size_t length;
	int pipes[2];
	int error;

	/* The pipe; its writing end goes to the offer's client. */
	error = pipe(pipes);
	if (error != 0)
		return 0;
	wl_data_offer_receive(offer, type, pipes[1]);
	close(pipes[1]);
	(void)wl_display_flush(window->display);

	/* The data, and the reading end goes. */
	length = keiui_clipboard_receive(window, pipes[0], KL_SELECTION_CLIPBOARD, text, size);
	close(pipes[0]);

	/* Succeeded: the bytes read. */
	return length;
}

/*
 * Reads dropped data from a pipe up to EOF, limit bytes, or the time allowed:
 * total_ms in total and CLIPBOARD_RECEIVE_MS before the first byte
 * or between chunks.  When the sender goes away before finishing, the end of
 * the pipe cannot be distinguished from a normal end, so whatever arrived
 * until then succeeds.  Returns 0, ENOMEM, E2BIG, ETIMEDOUT, or the poll or
 * read error; the caller closes fd and frees *data on failure.
 */
static int
clipboard_drop_read(
	int fd,
	size_t limit,
	uint64_t total_ms,
	char **data,
	size_t *length)
{
	struct pollfd descriptor;
	uint64_t start;
	uint64_t end;
	uint64_t quiet;
	uint64_t now;
	uint64_t due;
	uint64_t left;
	size_t capacity;
	size_t room;
	char *grown;
	ssize_t got;
	int wait_ms;
	int status;

	/* Sets the total and idle deadlines from when the read starts. */
	start = keiui_clock_ms();
	end = start + total_ms;
	quiet = start + CLIPBOARD_RECEIVE_MS;

	/* Reads everything the sender writes until EOF, the limit, or a deadline. */
	capacity = 0;
	for (;;) {
		/* Gives up once either the total time or the idle time has elapsed. */
		now = keiui_clock_ms();
		if (now >= end || now >= quiet)
			return ETIMEDOUT;

		/* Computes the wait up to the closer of the two deadlines. */
		due = end;
		if (quiet < due)
			due = quiet;
		left = due - now;
		wait_ms = (int)left;

		/* Waits for the pipe to become readable or reach EOF. */
		descriptor.fd = fd;
		descriptor.events = POLLIN;
		descriptor.revents = 0;
		status = poll(&descriptor, 1, wait_ms);
		if (status == 0)
			continue;
		if (status < 0) {
			/* Retries when a signal interrupts the wait. */
			if (errno == EINTR)
				continue;

			/* Reports the poll failure to the caller. */
			return errno;
		}

		/* Ensures room for more bytes and a trailing NUL, doubling on each growth. */
		if (*length + 1U >= capacity) {
			if (capacity == 0U) {
				capacity = CLIPBOARD_DROP_CHUNK;
			} else if (capacity <= (SIZE_MAX - 2U) / 2U) {
				capacity = capacity * 2U;
			} else {
				capacity = SIZE_MAX;
			}

			/* Never allocates past one byte over the limit and the trailing NUL. */
			if (limit <= SIZE_MAX - 2U && capacity > limit + 2U)
				capacity = limit + 2U;

			/* Grows the destination buffer. */
			grown = realloc(*data, capacity);
			if (grown == NULL)
				return ENOMEM;

			/* Records the grown buffer. */
			*data = grown;
		}

		/* Reads as many bytes as fit into the remaining buffer room. */
		room = capacity - *length - 1U;
		got = read(fd, *data + *length, room);
		if (got < 0) {
			/* Retries when a signal interrupts the read. */
			if (errno == EINTR)
				continue;

			/* Reports the read failure to the caller. */
			return errno;
		}

		/* Stops on end of pipe when the sender closes its write end. */
		if (got == 0)
			break;

		/* Accounts for the received bytes and rejects data past the limit. */
		*length += (size_t)got;
		if (*length > limit)
			return E2BIG;

		/* Resets the idle deadline after receiving bytes. */
		quiet = keiui_clock_ms() + CLIPBOARD_RECEIVE_MS;
	}

	/* Succeeded: all bytes written by the sender have been read. */
	return 0;
}

/*
 * Reads one type of the drop on the window into memory the caller frees, a
 * NUL after it: the program's own drag's data at once, else what the source
 * writes, up to the limit and in what is left of the drop's time.  *data and
 * *length are NULL and 0 on the way in, and stay so on a failure.
 */
static int
clipboard_drop_take(
	struct kl_window *window,
	const char *mime,
	size_t limit,
	char **data,
	size_t *length)
{
	const char *own;
	size_t own_length;
	uint64_t before;
	uint64_t after;
	int pipes[2];
	int status;
	int error;

	/*
	 * The window's own drag's data is taken as it is: reading it through
	 * the pipe would wait for the send this same dispatch has not run yet.
	 */
	status = clipboard_own_data(window, mime, &own, &own_length);
	if (status) {
		*data = malloc(own_length + 1U);
		if (*data == NULL)
			return ENOMEM;
		memcpy(*data, own, own_length);
		(*data)[own_length] = '\0';
		*length = own_length;
		return 0;
	}

	/* A source that has had all of the drop's time is not asked again. */
	if (window->drop_read_ms >= CLIPBOARD_DROP_MS)
		return ETIMEDOUT;

	/* The pipe the source writes into; the window closes its write end. */
	status = pipe(pipes);
	if (status != 0)
		return errno;
	wl_data_offer_receive(window->drop_offer, mime, pipes[1]);
	close(pipes[1]);
	(void)wl_display_flush(window->display);

	/* Reads everything the source writes up to EOF, the limit, or the deadlines, and counts the wait. */
	before = keiui_clock_ms();
	error = clipboard_drop_read(pipes[0], limit, CLIPBOARD_DROP_MS - window->drop_read_ms, data, length);
	after = keiui_clock_ms();
	window->drop_read_ms += after - before;

	/* Closes the read end of the pipe. */
	close(pipes[0]);

	/* An empty type is an empty text too. */
	if (error == 0 && *data == NULL) {
		*data = malloc(1U);
		if (*data == NULL)
			error = ENOMEM;
	}

	/* A failure keeps nothing. */
	if (error != 0) {
		free(*data);
		*data = NULL;
		*length = 0;
		return error;
	}

	/* Succeeded: the data, ended by a NUL. */
	(*data)[*length] = '\0';
	return 0;
}

/* Queues a drag's input of the window at a place (surface pixels). */
static void
clipboard_drop_input(
	struct kl_window *window,
	unsigned kind,
	unsigned code,
	double x,
	double y)
{
	struct kl_window_event *event;

	/* The input; a full queue drops it. */
	event = keiui_window_push(window, kind);
	if (event == NULL)
		return;
	event->code = code;
	event->x = x;
	event->y = y;
}

/* The type the drag over the window is read as (file names first, then a picture, then text), and which (KL_DROP_*); NULL for none. */
static const char *
clipboard_drop_type(
	const struct kl_window *window,
	unsigned *type)
{
	/* File names. */
	if ((window->drop_offered & KL_DROP_URIS) != 0U) {
		*type = KL_DROP_URIS;
		return CLIPBOARD_TYPE_URIS;
	}

	/* A picture. */
	if ((window->drop_offered & KL_DROP_IMAGE) != 0U) {
		*type = KL_DROP_IMAGE;
		return CLIPBOARD_TYPE_PNG;
	}

	/* Text. */
	if ((window->drop_offered & KL_DROP_TEXT) != 0U) {
		*type = KL_DROP_TEXT;
		if (window->drop_utf8)
			return CLIPBOARD_TYPE_UTF8;
		return CLIPBOARD_TYPE_PLAIN;
	}

	/* Nothing the window takes. */
	*type = 0U;
	return NULL;
}

/* Finds the data of a type of the drag of the window or of another window of its program (1), or tells there is none (0). */
static int
clipboard_own_data(
	const struct kl_window *window,
	const char *type,
	const char **data,
	size_t *length)
{
	const struct kl_window *owner;
	unsigned index;
	int same;

	/* No drag of the window's own, or of another window of its program (whose source it cannot wait on in this dispatch, ws189-p002). */
	owner = clipboard_drag_owner(window);
	if (owner == NULL)
		return 0;

	/* The type among the drag's. */
	for (index = 0; index < owner->drag_count; index++) {
		same = strcmp(owner->drag_types[index], type);
		if (same != 0)
			continue;
		*data = owner->drag_data[index];
		*length = owner->drag_lengths[index];
		return 1;
	}

	/* Not one of the drag's. */
	return 0;
}

/* Frees the window's own drag's types and data. */
static void
clipboard_drag_free(
	struct kl_window *window)
{
	unsigned index;

	/* Each type's copies. */
	for (index = 0; index < window->drag_count; index++) {
		free(window->drag_types[index]);
		free(window->drag_data[index]);
		window->drag_types[index] = NULL;
		window->drag_data[index] = NULL;
		window->drag_lengths[index] = 0;
	}

	/* Resets the drag type count. */
	window->drag_count = 0;
}

/* Ends the window's own drag: the source and its data go, and the window hears whether it was dropped and with which action. */
static void
clipboard_drag_end(
	struct kl_window *window,
	unsigned dropped)
{
	struct kl_window_event *event;

	/* The source, its data and its picture. */
	wl_data_source_destroy(window->drag_source);
	window->drag_source = NULL;
	clipboard_drag_free(window);
	clipboard_icon_free(window);

	/* The window's input. */
	event = keiui_window_push(window, KL_WINDOW_DRAG_DONE);
	if (event == NULL)
		return;
	event->code = dropped;
	event->begin = (int32_t)window->drag_action;
}

/* The most a drop's data may be for its type (KL_DROP_*). */
static size_t
clipboard_drop_max(
	unsigned type)
{
	/* File names are short lines. */
	if (type == KL_DROP_URIS)
		return CLIPBOARD_URIS_MAX;

	/* A picture is the largest. */
	if (type == KL_DROP_IMAGE)
		return CLIPBOARD_IMAGE_MAX;

	/* Text. */
	return CLIPBOARD_TEXT_MAX;
}

/*
 * Makes the surface of the picture a drag carries: a buffer of the
 * picture shrunk to KL_DRAG_ICON_MAX on its longer side, and its hot
 * point shrunk with it.  Without shared memory or a surface the drag has
 * no picture (window->drag_icon stays NULL).
 */
static void
clipboard_icon_make(
	struct kl_window *window,
	const struct kl_drag_icon *icon,
	int *hot_x,
	int *hot_y)
{
	int longer;
	int width;
	int height;
	int error;

	/* A picture, and the means to show one. */
	if (window->compositor == NULL || window->shm == NULL)
		return;
	if (icon->pixels == NULL || icon->width <= 0 || icon->height <= 0)
		return;

	/* Its size, the longer side at most KL_DRAG_ICON_MAX. */
	width = icon->width;
	height = icon->height;
	longer = width;
	if (height > longer)
		longer = height;
	if (longer > KL_DRAG_ICON_MAX) {
		width = (int)(((long)icon->width * KL_DRAG_ICON_MAX + longer / 2) / longer);
		height = (int)(((long)icon->height * KL_DRAG_ICON_MAX + longer / 2) / longer);
	}

	/* A thin picture keeps a pixel of each side. */
	if (width < 1)
		width = 1;
	if (height < 1)
		height = 1;

	/* The buffer, drawn from the picture. */
	error = keiui_shm_make(window, &window->drag_icon_buffer, width, height);
	if (error != 0)
		return;
	clipboard_icon_draw(window->drag_icon_buffer.pixels, width, height, icon);

	/* The surface it is shown on. */
	window->drag_icon = wl_compositor_create_surface(window->compositor);
	if (window->drag_icon == NULL) {
		keiui_shm_free(&window->drag_icon_buffer);
		return;
	}

	/* The hot point at the same share of the shrunk picture, inside it. */
	*hot_x = (int)(((long)icon->hot_x * width) / icon->width);
	*hot_y = (int)(((long)icon->hot_y * height) / icon->height);
	if (*hot_x < 0)
		*hot_x = 0;
	if (*hot_x >= width)
		*hot_x = width - 1;
	if (*hot_y < 0)
		*hot_y = 0;
	if (*hot_y >= height)
		*hot_y = height - 1;
}

/*
 * Draws the drag's picture into its buffer: each pixel the average of the
 * picture's pixels it covers (premultiplied, so averaging keeps the
 * colours right), the whole at CLIPBOARD_ICON_ALPHA, a faint dark edge,
 * and the corners rounded off.
 */
static void
clipboard_icon_draw(
	uint32_t *out,
	int width,
	int height,
	const struct kl_drag_icon *icon)
{
	unsigned long sums[4];
	unsigned long count;
	uint32_t pixel;
	unsigned channel;
	unsigned value;
	int source_x0;
	int source_x1;
	int source_y0;
	int source_y1;
	int corner_x;
	int corner_y;
	int x;
	int y;
	int sx;
	int sy;

	/* Each pixel of the buffer, row by row. */
	for (y = 0; y < height; y++) {
		/* The rows of the picture this row covers (at least one). */
		source_y0 = (int)(((long)y * icon->height) / height);
		source_y1 = (int)(((long)(y + 1) * icon->height) / height);
		if (source_y1 <= source_y0)
			source_y1 = source_y0 + 1;

		/* Each pixel of the row. */
		for (x = 0; x < width; x++) {
			/* The columns it covers (at least one). */
			source_x0 = (int)(((long)x * icon->width) / width);
			source_x1 = (int)(((long)(x + 1) * icon->width) / width);
			if (source_x1 <= source_x0)
				source_x1 = source_x0 + 1;

			/* The average of the covered pixels, channel by channel. */
			memset(sums, 0, sizeof(sums));
			count = 0;
			for (sy = source_y0; sy < source_y1; sy++) {
				/* Each covered pixel of the picture's row. */
				for (sx = source_x0; sx < source_x1; sx++) {
					pixel = icon->pixels[(size_t)sy * (size_t)icon->width + (size_t)sx];
					sums[0] += (pixel >> 24) & 0xffU;
					sums[1] += (pixel >> 16) & 0xffU;
					sums[2] += (pixel >> 8) & 0xffU;
					sums[3] += pixel & 0xffU;
					count++;
				}
			}

			/* Each channel averaged, then made a little see-through (premultiplied: every channel scales). */
			pixel = 0;
			for (channel = 0; channel < 4U; channel++) {
				value = (unsigned)(sums[channel] / count);
				value = (value * CLIPBOARD_ICON_ALPHA + 127U) / 255U;
				pixel |= (uint32_t)value << (24U - channel * 8U);
			}

			/* The edge: a faint black laid over the outermost pixels. */
			if (x == 0 || y == 0 || x == width - 1 || y == height - 1)
				pixel = clipboard_icon_edge(pixel);

			/* The distance into a corner's square, from its outer edges. */
			corner_x = CLIPBOARD_ICON_RADIUS - x;
			if (width - 1 - x < x)
				corner_x = CLIPBOARD_ICON_RADIUS - (width - 1 - x);
			corner_y = CLIPBOARD_ICON_RADIUS - y;
			if (height - 1 - y < y)
				corner_y = CLIPBOARD_ICON_RADIUS - (height - 1 - y);

			/* A pixel in a corner's square, outside its quarter circle, is clear. */
			if (corner_x > 0 &&
			    corner_y > 0 &&
			    corner_x * corner_x + corner_y * corner_y > CLIPBOARD_ICON_RADIUS * CLIPBOARD_ICON_RADIUS)
				pixel = 0;

			/* The pixel into the buffer. */
			out[(size_t)y * (size_t)width + (size_t)x] = pixel;
		}
	}
}

/* Lays the drag's picture's faint black edge over one premultiplied pixel, as strong as the pixel is opaque (a cut-out has no frame). */
static uint32_t
clipboard_icon_edge(
	uint32_t pixel)
{
	unsigned edge;
	unsigned keep;
	unsigned channel;
	unsigned value;
	uint32_t blended;

	/* What shows through the edge's black: the pixel scaled by what the edge leaves. */
	edge = (CLIPBOARD_ICON_EDGE * (unsigned)(pixel >> 24) + 127U) / 255U;
	keep = 255U - edge;
	blended = 0;
	for (channel = 0; channel < 4U; channel++) {
		value = (unsigned)((pixel >> (24U - channel * 8U)) & 0xffU);
		value = (value * keep + 127U) / 255U;
		blended |= (uint32_t)value << (24U - channel * 8U);
	}

	/* Succeeded: the edge's own alpha added (its colour is black). */
	return blended + ((uint32_t)edge << 24);
}

/* Frees the drag's picture: its surface and its buffer. */
static void
clipboard_icon_free(
	struct kl_window *window)
{
	/* The surface first, then the buffer it showed. */
	if (window->drag_icon != NULL)
		wl_surface_destroy(window->drag_icon);
	window->drag_icon = NULL;
	keiui_shm_free(&window->drag_icon_buffer);
}

/*
 * Finds the window of the program whose drag goes on: the window itself,
 * or another window of its application (one drag at a time); NULL when
 * none of them drags.
 */
static const struct kl_window *
clipboard_drag_owner(
	const struct kl_window *window)
{
	const struct kl_window *other;

	/* The window's own drag. */
	if (window->drag_source != NULL)
		return window;

	/* A window alone has no other. */
	if (window->app == NULL)
		return NULL;

	/* Another window of the application. */
	for (other = window->app->windows; other != NULL; other = other->app_next) {
		if (other->drag_source != NULL)
			return other;
	}

	/* None drags. */
	return NULL;
}

/* Offers the window's copy on a source of its own (the two text types with a text, each item's type, the hint of a secret one) and hears its events. */
static void
clipboard_source_offer(
	struct kl_window *window,
	struct wl_data_source *source,
	int secret)
{
	unsigned index;

	/* The events, then the types. */
	(void)wl_data_source_add_listener(source, &source_listener, window);
	if (window->clipboard != NULL) {
		wl_data_source_offer(source, CLIPBOARD_TYPE_UTF8);
		wl_data_source_offer(source, CLIPBOARD_TYPE_PLAIN);
	}

	/* The items beside the text, each under its own name. */
	for (index = 0; index < window->copy_count; index++)
		wl_data_source_offer(source, window->copies[index].type);

	/* The hint a password manager reads. */
	if (secret)
		wl_data_source_offer(source, CLIPBOARD_TYPE_SECRET);
}

/* Tells whether a type of a copy's item is offered beside the text (1), or not (0): not the text's own names, the secret's hint, nor a name a source cannot have. */
static int
clipboard_type_offered(
	const char *type)
{
	size_t length;
	int same;

	/* An empty name, or one too long for a source. */
	length = strlen(type);
	if (length == 0U || length > CLIPBOARD_TYPE_MAX)
		return 0;

	/* The text is offered from the window's text, not as an item. */
	same = strcmp(type, CLIPBOARD_TYPE_PLAIN);
	if (same == 0)
		return 0;
	same = strcmp(type, CLIPBOARD_TYPE_UTF8);
	if (same == 0)
		return 0;

	/* The hint is the secret flag's alone. */
	same = strcmp(type, CLIPBOARD_TYPE_SECRET);
	if (same == 0)
		return 0;

	/* Succeeded: an item of this type is offered. */
	return 1;
}

/* Finds the copy of a type among some copies; NULL for none. */
static const struct keiui_copy_item *
clipboard_copy_find(
	const struct keiui_copy_item *copies,
	unsigned count,
	const char *type)
{
	unsigned index;
	int same;

	/* Each copy's type. */
	for (index = 0; index < count; index++) {
		same = strcmp(copies[index].type, type);
		if (same == 0)
			return &copies[index];
	}

	/* None of the type. */
	return NULL;
}

/* Adds a copy of an item's type and bytes after the others (there is room); ENOMEM. */
static int
clipboard_copy_add(
	struct keiui_copy_item *copies,
	unsigned *count,
	const struct kl_drag_data *item)
{
	char *type;
	char *data;

	/* A length that leaves no room for the byte after the copy. */
	if (item->length == SIZE_MAX)
		return ENOMEM;

	/* The type's name. */
	type = strdup(item->type);
	if (type == NULL)
		return ENOMEM;

	/* The bytes, of which there may be none. */
	data = malloc(item->length + 1U);
	if (data == NULL) {
		free(type);
		return ENOMEM;
	}
	if (item->length != 0U)
		memcpy(data, item->data, item->length);
	data[item->length] = '\0';

	/* The next place holds them. */
	copies[*count].type = type;
	copies[*count].data = data;
	copies[*count].length = item->length;
	(*count)++;

	/* Succeeded: the item is copied. */
	return 0;
}

/* Frees some copies and leaves none. */
static void
clipboard_copies_free(
	struct keiui_copy_item *copies,
	unsigned *count)
{
	unsigned index;

	/* Each copy's type and bytes. */
	for (index = 0; index < *count; index++) {
		free(copies[index].type);
		free(copies[index].data);
		copies[index].type = NULL;
		copies[index].data = NULL;
		copies[index].length = 0;
	}

	/* None is held. */
	*count = 0U;
}

/* Tells whether an offer's type names hold a type (1), or not (0). */
static int
clipboard_type_listed(
	char *const *types,
	unsigned count,
	const char *type)
{
	unsigned index;
	int same;

	/* Each name heard. */
	for (index = 0; index < count; index++) {
		same = strcmp(types[index], type);
		if (same == 0)
			return 1;
	}

	/* Not one of them. */
	return 0;
}

/* Frees an offer's type names and leaves none. */
static void
clipboard_types_free(
	char **types,
	unsigned *count)
{
	unsigned index;

	/* Each name. */
	for (index = 0; index < *count; index++) {
		free(types[index]);
		types[index] = NULL;
	}

	/* None is held. */
	*count = 0U;
}

/* Finds the paste of a number; KEIUI_PASTES for none. */
static unsigned
clipboard_paste_find(
	const struct kl_window *window,
	int32_t number)
{
	unsigned index;

	/* Among the places in use. */
	for (index = 0; index < KEIUI_PASTES; index++) {
		if (window->pastes[index].state == KEIUI_PASTE_NONE)
			continue;
		if (window->pastes[index].number == number)
			break;
	}

	/* Succeeded: the place, or none. */
	return index;
}

/*
 * Takes the window's own selection of a type as a paste's data (too long:
 * EFBIG, told with the paste's end); ENOENT when there is none, ENOMEM.
 */
static int
clipboard_paste_own(
	const struct kl_window *window,
	struct keiui_paste *paste,
	unsigned selection,
	const char *type)
{
	const struct keiui_copy_item *item;
	const char *text;
	size_t length;
	char *copy;
	int plain;

	/* The selection's text. */
	text = window->clipboard;
	length = window->clipboard_length;
	if (selection == KL_SELECTION_PRIMARY) {
		text = window->primary_text;
		length = window->primary_length;
	}

	/* Another type of the clipboard is an item beside the text. */
	plain = strcmp(type, CLIPBOARD_TYPE_PLAIN);
	if (plain != 0) {
		text = NULL;
		length = 0;
		item = clipboard_copy_find(window->copies, window->copy_count, type);
		if (item != NULL) {
			text = item->data;
			length = item->length;
		}
	}

	/* Nothing was copied or selected. */
	if (text == NULL)
		return ENOENT;

	/* Longer than the paste may be: nothing of it. */
	if (length > paste->limit) {
		paste->code = EFBIG;
		return 0;
	}

	/* The paste's copy (the window's text may change before it is read). */
	copy = malloc(length + 1U);
	if (copy == NULL)
		return ENOMEM;
	if (length != 0U)
		memcpy(copy, text, length);
	paste->data = copy;
	paste->length = length;

	/* Succeeded: it ends at the next dispatch. */
	return 0;
}

/* Asks another program for its selection's data of a type through a pipe, read by later dispatches; ENOENT, ENOMEM. */
static int
clipboard_paste_receive(
	struct kl_window *window,
	struct keiui_paste *paste,
	unsigned selection,
	const char *type)
{
	const struct keiui_data_device *data;
	const char *mime;
	uint64_t now;
	int pipes[2];
	int listed;
	int plain;
	int error;

	/* The offer must have text, or the type asked for. */
	data = clipboard_device(window);
	plain = strcmp(type, CLIPBOARD_TYPE_PLAIN);
	if (selection == KL_SELECTION_PRIMARY) {
		if (window->primary_offer == NULL || !window->primary_offer_text)
			return ENOENT;
	} else {
		if (data == NULL || data->offer == NULL)
			return ENOENT;
		if (plain == 0 && !data->offer_text)
			return ENOENT;

		/* A type beside the text is asked for by its name. */
		if (plain != 0) {
			listed = clipboard_type_listed(data->offer_types, data->offer_type_count, type);
			if (!listed)
				return ENOENT;
		}
	}

	/* The pipe, whose reading end does not block. */
	error = clipboard_paste_pipe(pipes);
	if (error != 0)
		return error;

	/* The UTF-8 type where the owner has it for text, else the type asked for; its writing end goes to the owner. */
	mime = type;
	if (selection == KL_SELECTION_PRIMARY) {
		if (window->primary_offer_utf8)
			mime = CLIPBOARD_TYPE_UTF8;
		zwp_primary_selection_offer_v1_receive(window->primary_offer, mime, pipes[1]);
	} else {
		if (plain == 0 && data->offer_utf8)
			mime = CLIPBOARD_TYPE_UTF8;
		wl_data_offer_receive(data->offer, mime, pipes[1]);
	}

	/* The writing end is the owner's now. */
	close(pipes[1]);
	(void)wl_display_flush(window->display);

	/* Its times. */
	now = keiui_clock_ms();
	paste->fd = pipes[0];
	paste->quiet_due_ms = now + CLIPBOARD_PASTE_QUIET_MS;
	paste->due_ms = now + CLIPBOARD_PASTE_MS;

	/* Succeeded: it is read as it comes. */
	return 0;
}

/* Makes a paste's pipe, both ends closed in a program started and the reading end not blocking; ENOMEM when it cannot. */
static int
clipboard_paste_pipe(
	int *pipes)
{
	int status;
	int error;

	/* The pipe. */
	status = pipe(pipes);
	if (status != 0)
		return ENOMEM;

	/* Neither end goes to a program the application starts. */
	(void)fcntl(pipes[0], F_SETFD, FD_CLOEXEC);
	(void)fcntl(pipes[1], F_SETFD, FD_CLOEXEC);

	/* The reading end does not block. */
	error = clipboard_nonblocking(pipes[0]);
	if (error != 0) {
		close(pipes[0]);
		close(pipes[1]);
		return ENOMEM;
	}

	/* Succeeded: the two ends. */
	return 0;
}

/* Reads what a paste's pipe has, up to one step's bytes; too long or a failure end the paste, and its end does once the owner was asked after. */
static void
clipboard_paste_read(
	struct kl_window *window,
	struct keiui_paste *paste)
{
	size_t done;
	size_t room;
	ssize_t got;
	int error;

	/* Until the pipe is empty or the step is full. */
	done = 0;
	while (done < CLIPBOARD_PASTE_STEP) {
		/* Room for more. */
		if (paste->length == paste->room) {
			error = clipboard_paste_grow(paste);
			if (error != 0) {
				clipboard_paste_fail(paste, error);
				return;
			}
		}

		/* As much as there is room and step for. */
		room = paste->room - paste->length;
		if (room > CLIPBOARD_PASTE_STEP - done)
			room = CLIPBOARD_PASTE_STEP - done;
		got = read(paste->fd, paste->data + paste->length, room);
		if (got < 0 && errno == EINTR)
			continue;
		if (got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
			break;
		if (got < 0) {
			clipboard_paste_fail(paste, errno);
			return;
		}

		/* The owner closed: all of it came, or the owner died part of the way through. */
		if (got == 0) {
			close(paste->fd);
			paste->fd = -1;
			paste->state = KEIUI_PASTE_ENDED;
			if (paste->length > CLIPBOARD_WHOLE_MAX)
				clipboard_paste_ask(window, paste);
			return;
		}

		/* What came, which must not pass the limit (nothing is cut). */
		paste->length += (size_t)got;
		done += (size_t)got;
		if (paste->length > paste->limit) {
			clipboard_paste_fail(paste, EFBIG);
			return;
		}
	}

	/* Something came: the wait for more starts again. */
	if (done != 0U)
		paste->quiet_due_ms = keiui_clock_ms() + CLIPBOARD_PASTE_QUIET_MS;
}

/* Asks the compositor once more about a paste read to its end; its answer comes in a later dispatch. */
static void
clipboard_paste_ask(
	struct kl_window *window,
	struct keiui_paste *paste)
{
	int status;

	/* The question, whose answer comes after the news the compositor had before it. */
	paste->state = KEIUI_PASTE_ASKING;
	paste->question = wl_display_sync(window->display);
	if (paste->question == NULL) {
		clipboard_paste_fail(paste, ENOMEM);
		return;
	}

	/* Its answer moves the paste on. */
	status = wl_callback_add_listener(paste->question, &paste_listener, paste);
	if (status != 0) {
		clipboard_paste_fail(paste, ENOMEM);
		return;
	}

	/* One question more on its way. */
	paste->asked++;
	(void)wl_display_flush(window->display);
}

/* Moves a paste that asks after its owner on: the next question, or its end, well or not. */
static void
clipboard_paste_settle(
	struct kl_window *window,
	struct keiui_paste *paste)
{
	uint64_t now;
	int gone;

	/* No answer yet: given up at the paste's last time. */
	if (paste->question != NULL) {
		now = keiui_clock_ms();
		if (now >= paste->due_ms)
			clipboard_paste_fail(paste, ETIMEDOUT);
		return;
	}

	/* The news of an owner that went may still be on its way. */
	if (paste->asked < CLIPBOARD_ASKS) {
		clipboard_paste_ask(window, paste);
		return;
	}

	/* An owner that went may have left a part. */
	gone = clipboard_owner_gone(window, paste->selection);
	if (gone) {
		clipboard_paste_fail(paste, ECONNRESET);
		return;
	}

	/* Succeeded: all of it came. */
	paste->state = KEIUI_PASTE_ENDED;
}

/* Hears the compositor's answer to a paste's question. */
static void
clipboard_paste_answered(
	void *data,
	struct wl_callback *callback,
	uint32_t serial)
{
	struct keiui_paste *paste;

	/* Answered: the dispatch's step moves the paste on. */
	(void)serial;
	paste = data;
	wl_callback_destroy(callback);
	paste->question = NULL;
}

/* Tells whether a selection has no owner any more: the compositor empties it when the owner's connection ends. */
static int
clipboard_owner_gone(
	const struct kl_window *window,
	unsigned selection)
{
	const struct keiui_data_device *data;

	/* The primary selection's offer is the window's. */
	if (selection == KL_SELECTION_PRIMARY) {
		if (window->primary_offer == NULL)
			return 1;
		return 0;
	}

	/* The clipboard's is the data device's. */
	data = clipboard_device(window);
	if (data == NULL || data->offer == NULL)
		return 1;

	/* Succeeded: it has one, this one or a newer. */
	return 0;
}

/* Doubles a paste's room, never past one byte more than its limit (which tells it was passed); ENOMEM. */
static int
clipboard_paste_grow(
	struct keiui_paste *paste)
{
	size_t most;
	size_t room;
	char *grown;

	/* The most room a paste of this limit needs. */
	most = paste->limit;
	if (most < SIZE_MAX)
		most++;

	/* The first chunk, then twice what there was. */
	room = CLIPBOARD_DROP_CHUNK;
	if (paste->room != 0U) {
		room = most;
		if (paste->room <= most / 2U)
			room = paste->room * 2U;
	}
	if (room > most)
		room = most;

	/* The data lives in the grown room. */
	grown = realloc(paste->data, room);
	if (grown == NULL)
		return ENOMEM;
	paste->data = grown;
	paste->room = room;

	/* Succeeded. */
	return 0;
}

/* Ends a paste with a failure: its pipe and data go. */
static void
clipboard_paste_fail(
	struct keiui_paste *paste,
	int code)
{
	/* The pipe, and the question after the owner. */
	if (paste->fd >= 0)
		close(paste->fd);
	paste->fd = -1;
	if (paste->question != NULL)
		wl_callback_destroy(paste->question);
	paste->question = NULL;

	/* What came is never given in part. */
	free(paste->data);
	paste->data = NULL;
	paste->length = 0;
	paste->room = 0;

	/* Over, to be told. */
	paste->code = code;
	paste->state = KEIUI_PASTE_ENDED;
}

/* Queues the input of a paste that is over; with a full queue it stays to be told later. */
static void
clipboard_paste_tell(
	struct kl_window *window,
	struct keiui_paste *paste)
{
	struct kl_window_event *event;

	/* The input. */
	event = keiui_window_push(window, KL_WINDOW_PASTE);
	if (event == NULL)
		return;
	event->id = paste->number;
	event->code = (uint32_t)paste->code;

	/* Told once. */
	paste->state = KEIUI_PASTE_TOLD;
}

/* Lets a paste's pipe and data go; its place is free. */
static void
clipboard_paste_free(
	struct keiui_paste *paste)
{
	/* The pipe of a paste still read. */
	if (paste->state == KEIUI_PASTE_READING && paste->fd >= 0)
		close(paste->fd);

	/* The question after its owner, whose answer must not reach the place. */
	if (paste->question != NULL)
		wl_callback_destroy(paste->question);

	/* The data, and the place. */
	free(paste->data);
	memset(paste, 0, sizeof(*paste));
}

/* Sets a descriptor not to block; 0 or an errno value. */
static int
clipboard_nonblocking(
	int fd)
{
	int flags;
	int status;

	/* Its flags, with O_NONBLOCK added. */
	flags = fcntl(fd, F_GETFL);
	if (flags < 0)
		return errno;
	status = fcntl(fd, F_SETFL, flags | O_NONBLOCK);
	if (status < 0)
		return errno;

	/* Succeeded. */
	return 0;
}

/*
 * Writes into a descriptor that does not block, from *written on, until all
 * is written (0), the reader has no room now (EAGAIN) or it fails (the
 * errno value; a reader that went away is EPIPE, not the program's end).
 */
static int
clipboard_write(
	int fd,
	const char *data,
	size_t length,
	size_t *written)
{
	struct sigaction quiet;
	struct sigaction before;
	ssize_t count;
	int ignored;
	int error;

	/* A reader that goes away ends the writing with EPIPE, not the program. */
	memset(&quiet, 0, sizeof(quiet));
	quiet.sa_handler = SIG_IGN;
	(void)sigemptyset(&quiet.sa_mask);
	ignored = sigaction(SIGPIPE, &quiet, &before);

	/* As much as the reader takes now. */
	error = 0;
	while (*written < length) {
		count = write(fd, data + *written, length - *written);
		if (count < 0 && errno == EINTR)
			continue;
		if (count < 0) {
			error = errno;
			break;
		}

		/* Nothing taken and no error: the descriptor takes no more. */
		if (count == 0) {
			error = EIO;
			break;
		}
		*written += (size_t)count;
	}

	/* SIGPIPE is handled as before again. */
	if (ignored == 0)
		(void)sigaction(SIGPIPE, &before, NULL);

	/* The two names of a full pipe are one answer. */
	if (error == EWOULDBLOCK)
		error = EAGAIN;

	/* Succeeded: 0, or why it stopped. */
	return error;
}

/* Ends a text's sending: its reader sees the end, its copy goes. */
static void
clipboard_sending_end(
	struct keiui_sending *sending)
{
	/* The descriptor and the copy; the place is free. */
	close(sending->fd);
	free(sending->data);
	memset(sending, 0, sizeof(*sending));
	sending->fd = -1;
}

/* Reports the wait (milliseconds, -1 for ever) shortened to end at a time. */
static int
clipboard_sooner(
	int timeout_ms,
	uint64_t now,
	uint64_t due)
{
	uint64_t left;

	/* The time left, 0 once it passed. */
	left = 0U;
	if (due > now)
		left = due - now;

	/* The shorter of the two. */
	if (timeout_ms < 0 || left < (uint64_t)timeout_ms)
		return (int)left;

	/* Succeeded: the wait as it was. */
	return timeout_ms;
}
