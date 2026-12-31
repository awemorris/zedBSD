/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The clipboard's history: the text of the last KWL_CLIPBOARD_HISTORY
 * selections, newest first, in memory only.
 *
 * When a client sets a selection with a text type, the compositor reads the text
 * from it as any client would (wl_data_source.send into a pipe, read
 * without waiting in each pass of the event loop) and puts it first in the
 * history; the same text already there moves up instead.  Nothing is kept
 * of a selection made while the focused field is secret (the source marked
 * with the x-kde-passwordManagerHint type, the convention password
 * managers use), of an empty one, or of one larger than
 * KWL_CLIPBOARD_TEXT_MAX.  The lock screen and Log Out empty the history
 * (the texts are wiped before they are freed).
 *
 * The title bar's text field (titlebar-shell.c) copies, cuts and pastes here
 * too.  A copy or cut puts its text first in the history and makes it the
 * compositor's own selection, which needs no client.  A paste takes the
 * selection's text where it already is (the compositor's own, or the history's
 * first item when that is the selection's), and otherwise reads it from the
 * source through a pipe of its own, without waiting; a secret selection is
 * read so too, and is wiped after use.  The lock screen empties the history
 * but keeps the compositor's text while it is the selection, as a client's
 * selection stays; Log Out wipes it.
 *
 * kwl_clipboard_history_paste makes an item the selection -- the compositor's
 * own, offered as text (data.c) -- and sends the focused window the paste
 * operation (edit.c).  A client that receives that text gets it written
 * into its descriptor without waiting, as much as fits in each pass of the
 * event loop, until it is all written or the reader has taken too long.
 *
 * The on-screen keyboard's history tab lists the items with
 * kwl_clipboard_history_count and _get.  Super+Alt+H logs the history and
 * Super+Alt+1 ... 0 pastes an item (edit.c).  The log says how many items
 * there are and an item's place among them, and nothing made from a text:
 * its length and checksum, which narrow down a short secret, are written
 * only when the environment asks for the typed texts (typed-log.h).
 */

#include "data.h"
#include "rdp-headless.h"
#include "titlebar.h"

#include "userland/desktop/typed-log.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* How long a source may take to write its text before the read is given up, in milliseconds. */
#define CLIPBOARD_READ_MS	2000U

/* The memory a read's text starts with, doubled when it is full, and the most reads of a source in one pass. */
#define CLIPBOARD_READ_ROOM		4096U
#define CLIPBOARD_READS_PER_PASS	64U

/* How long a reader may take to read the offered text before the write is given up, in milliseconds. */
#define CLIPBOARD_WRITE_MS	2000U

/* How many writes of the offered text may be under way at once. */
#define CLIPBOARD_WRITES	8U

/* The text types read, in the order they are preferred. */
static const char *const clipboard_types[] = {
	"text/plain;charset=utf-8",
	"text/plain",
	"UTF8_STRING",
	"TEXT",
	"STRING",
};

/* The type a source marks secret text with (password managers' convention). */
#define CLIPBOARD_SECRET_TYPE	"x-kde-passwordManagerHint"

/* One item of the history: its text (not NUL-terminated) and its length. */
struct clipboard_item {
	char *text;
	size_t length;
};

/*
 * The history, newest first, and how many items it has; the event loop
 * alone touches it.
 */
static struct clipboard_item clipboard_history[KWL_CLIPBOARD_HISTORY];
static unsigned clipboard_count;

/*
 * One read of a source's text through a pipe: the end the compositor reads
 * (-1 for none under way), the text so far, its length and the bytes its
 * memory holds, when the read began, and whether it is for the title bar's
 * field (field 1) rather than for the history.
 */
struct clipboard_reader {
	int fd;
	char *text;
	size_t length;
	size_t room;
	uint64_t started;
	unsigned field;
};

/* The history's read of a new selection; the event loop's alone. */
static struct clipboard_reader clipboard_read = { -1, NULL, 0U, 0U, 0U, 0U };

/*
 * The read for a paste into the title bar's field, when the selection's text
 * is not at hand; the event loop's alone.  At most one runs: the field waits
 * for one paste at a time.
 */
static struct clipboard_reader clipboard_field = { -1, NULL, 0U, 0U, 0U, 1U };

/*
 * Whether the history's first item is the text of the selection a client set
 * last (the history read it to the end).  A new selection, the compositor's
 * own text, an emptied history and a source that goes clear it; a read that
 * ends after its source went sets it again, which does no harm, as a paste
 * asks for the source first.
 */
static unsigned clipboard_held;

/*
 * The text the compositor offers while its own text is the selection (an
 * item of the history, or what the title bar's field copied), a copy of its
 * own, and its length.
 */
static char *clipboard_offered;
static size_t clipboard_offered_length;

/*
 * The writes of the offered text under way, the event loop's alone: each
 * one's descriptor (-1 for a free slot), its copy of the text (the offer
 * may change meanwhile), the text's length, how much is written, and when
 * the write began.
 */
static struct clipboard_write {
	int fd;
	char *text;
	size_t length;
	size_t written;
	uint64_t started;
} clipboard_writes[CLIPBOARD_WRITES] = {
	{ -1, NULL, 0U, 0U, 0U }, { -1, NULL, 0U, 0U, 0U }, { -1, NULL, 0U, 0U, 0U }, { -1, NULL, 0U, 0U, 0U },
	{ -1, NULL, 0U, 0U, 0U }, { -1, NULL, 0U, 0U, 0U }, { -1, NULL, 0U, 0U, 0U }, { -1, NULL, 0U, 0U, 0U }
};

/*
 * The timer of the read's and the writes' time limits: armed while one is
 * under way, for the earliest end of a time; the event loop's alone.
 * Readied by the first that starts.
 */
static struct kwl_timer clipboard_timer;

static const char *clipboard_source_type(const struct kwl_object *source);
static int clipboard_reader_start(struct kwl_server *server, struct clipboard_reader *reader, struct kwl_object *source, const char *type);
static void clipboard_reader_step(struct kwl_server *server, struct clipboard_reader *reader);
static void clipboard_reader_end(struct kwl_server *server, struct clipboard_reader *reader, int error);
static void clipboard_reader_drop(struct clipboard_reader *reader);
static void clipboard_offer(struct kwl_server *server, char *copy, size_t length);
static void clipboard_erase(char *bytes, size_t length);
static void clipboard_pace(struct kwl_server *server);
static void clipboard_due_fired(void *context, struct kwl_timer *timer);
static void clipboard_write_step(struct clipboard_write *write_job);
static void clipboard_write_end(struct clipboard_write *write_job);
static void clipboard_add(char *text, size_t length);
static void clipboard_wipe(char *text, size_t length);
static uint32_t clipboard_sum(const char *text, size_t length);
static void clipboard_reader_gone(int signal_number);

/*
 * Hears a new selection a client set (data.c): its text is read into the
 * history, unless it is secret or has no text type.  NULL (an empty
 * clipboard) changes nothing but the reads of the selection before.
 */
void
kwl_clipboard_selected(
	struct kwl_server *server,
	struct kwl_object *source)
{
	const char *type;
	unsigned index;
	int error;
	int same;

	/* The history's first item is not this selection's text until it is read. */
	clipboard_held = 0U;

	/* A read still under way is given up: the new selection replaces it. */
	if (clipboard_read.fd >= 0)
		clipboard_reader_end(server, &clipboard_read, ECANCELED);
	if (clipboard_field.fd >= 0)
		clipboard_reader_end(server, &clipboard_field, ECANCELED);

	/* An empty clipboard, or a source that went. */
	if (source == NULL || source->dead || source->client->fatal)
		return;

	/* A secret selection is not kept. */
	for (index = 0; index < source->mime_count; index++) {
		same = strcmp(source->mime_types[index], CLIPBOARD_SECRET_TYPE);
		if (same == 0) {
			printf("KWL CLIP skip reason=secret client=%llu\n", (unsigned long long)source->client->number);
			return;
		}
	}

	/* The text type the source has, the most preferred. */
	type = clipboard_source_type(source);
	if (type == NULL) {
		printf("KWL CLIP skip reason=no-text client=%llu\n", (unsigned long long)source->client->number);
		return;
	}

	/* The source writes its text into a pipe the event loop reads. */
	error = clipboard_reader_start(server, &clipboard_read, source, type);
	if (error != 0)
		return;

	/* Succeeded: the text comes through the pipe. */
	printf("KWL CLIP read client=%llu mime=%s\n", (unsigned long long)source->client->number, type);
}

/*
 * Reads what the source wrote so far (the pipe was readable); at the end
 * of the text it joins the history.  Called each pass of the event loop,
 * which also waits for the pipes; a read or a write that takes too long is
 * given up by the timer (clipboard_due_fired).
 */
void
kwl_clipboard_poll(
	struct kwl_server *server)
{
	unsigned index;

	/* The writes under way go on with what fits now, the read with what came. */
	for (index = 0U; index < CLIPBOARD_WRITES; index++) {
		if (clipboard_writes[index].fd >= 0)
			clipboard_write_step(&clipboard_writes[index]);
	}

	/* The reads go on with what came. */
	clipboard_reader_step(server, &clipboard_read);
	clipboard_reader_step(server, &clipboard_field);

	/* What is still under way wakes the loop with its pipe (its time is the timer's). */
	for (index = 0U; index < CLIPBOARD_WRITES; index++) {
		if (clipboard_writes[index].fd < 0)
			continue;
		kwl_watch(server, clipboard_writes[index].fd, POLLOUT);
	}

	/* The reads under way, likewise. */
	if (clipboard_read.fd >= 0)
		kwl_watch(server, clipboard_read.fd, POLLIN);
	if (clipboard_field.fd >= 0)
		kwl_watch(server, clipboard_field.fd, POLLIN);
}

/*
 * Reports how many items the history has.
 */
unsigned
kwl_clipboard_history_count(
	struct kwl_server *server)
{
	/* Succeeded: the count. */
	(void)server;
	return clipboard_count;
}

/*
 * Gives an item of the history (0: the newest): its text, not
 * NUL-terminated, and its length; NULL past the last.  The text stays the
 * history's (valid until the history changes).
 */
const char *
kwl_clipboard_history_get(
	struct kwl_server *server,
	unsigned index,
	size_t *length)
{
	/* Past the last. */
	(void)server;
	*length = 0U;
	if (index >= clipboard_count)
		return NULL;

	/* Succeeded: the item. */
	*length = clipboard_history[index].length;
	return clipboard_history[index].text;
}

/*
 * Pastes an item of the history into the focused window: it becomes the
 * selection (the compositor's own, first in the history again) and the window
 * is sent the paste operation.  Returns 0, ENOENT for no such item,
 * ENOMEM, or the paste's error (edit.c).
 */
int
kwl_clipboard_history_paste(
	struct kwl_server *server,
	unsigned index)
{
	struct clipboard_item item;
	char *copy;
	unsigned slot;
	int error;
	int shown;

	/* No such item. */
	if (index >= clipboard_count)
		return ENOENT;

	/* The text the compositor will offer, a copy of its own. */
	item = clipboard_history[index];
	copy = malloc(item.length + 1U);
	if (copy == NULL)
		return ENOMEM;
	memcpy(copy, item.text, item.length);

	/* The item comes first. */
	for (slot = index; slot > 0; slot--)
		clipboard_history[slot] = clipboard_history[slot - 1U];
	clipboard_history[0] = item;

	/* It is the selection, and the focused window pastes it. */
	clipboard_offer(server, copy, item.length);

	/* The log line the tests read: how long a text is and its sum only when the texts are asked for. */
	shown = typed_log_shown();
	if (shown) {
		printf("KWL CLIP paste index=%u length=%zu sum=%08x\n", index, item.length, clipboard_sum(item.text, item.length));
	} else {
		printf("KWL CLIP paste index=%u\n", index);
	}

	error = kwl_edit_action(server, KWL_EDIT_PASTE);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Writes the text the compositor offers into a descriptor a client reads
 * (data.c, a receive of the compositor's selection), and closes it at the
 * end: what fits now is written at once, the rest in the next passes of
 * the event loop (kwl_clipboard_poll).  A reader that does not take it all
 * within CLIPBOARD_WRITE_MS gets what fitted.
 */
void
kwl_clipboard_offer_write(
	struct kwl_server *server,
	int descriptor)
{
	struct clipboard_write *write_job;
	struct clipboard_write spare;
	int flags;
	unsigned index;

	/* The descriptor must not hold the event loop. */
	flags = fcntl(descriptor, F_GETFL);
	if (flags >= 0)
		(void)fcntl(descriptor, F_SETFL, flags | O_NONBLOCK);

	/* A free slot (all of them busy: the spare, and what fits now is all the reader gets). */
	write_job = &spare;
	for (index = 0U; index < CLIPBOARD_WRITES; index++) {
		if (clipboard_writes[index].fd < 0) {
			write_job = &clipboard_writes[index];
			break;
		}
	}

	/* The write and its own copy of the text (nothing offered, or no memory: the reader gets nothing). */
	memset(write_job, 0, sizeof(*write_job));
	write_job->fd = descriptor;
	write_job->started = kwl_milliseconds();
	if (clipboard_offered != NULL && clipboard_offered_length > 0U) {
		write_job->text = malloc(clipboard_offered_length);
		if (write_job->text != NULL) {
			memcpy(write_job->text, clipboard_offered, clipboard_offered_length);
			write_job->length = clipboard_offered_length;
		}
	}

	/* What fits now; the rest in the next passes (the spare: none). */
	clipboard_write_step(write_job);
	if (write_job == &spare && write_job->fd >= 0)
		clipboard_write_end(write_job);

	/* A write still under way has its time limit on the timer. */
	if (write_job->fd >= 0)
		clipboard_pace(server);
}

/*
 * Keeps a reader that closed its end of a pipe from ending the compositor:
 * the write then fails with EPIPE and only that paste ends.  A handler goes
 * back to the default at exec, so a started program behaves as before; an
 * ignored signal is inherited, so the compositor never ignores it itself,
 * and one already ignored is left alone.  Returns 0 or an errno value.
 */
int
kwl_clipboard_pipe_guard(
	void)
{
	struct sigaction action;
	int status;

	/* What the compositor was started with. */
	status = sigaction(SIGPIPE, NULL, &action);
	if (status != 0)
		return errno;

	/* Ignored already: the writes fail with EPIPE as they are. */
	if (action.sa_handler == SIG_IGN)
		return 0;

	/* A handler that does nothing, with interrupted calls restarted. */
	memset(&action, 0, sizeof(action));
	action.sa_handler = clipboard_reader_gone;
	(void)sigemptyset(&action.sa_mask);
	action.sa_flags = SA_RESTART;
	status = sigaction(SIGPIPE, &action, NULL);
	if (status != 0)
		return errno;

	/* Succeeded: a closed reader ends one write. */
	return 0;
}

/*
 * Empties the history, wiping each text (the lock screen, Log Out).  The
 * compositor's own text stays while it is the selection (a client's selection
 * stays over a lock too); Log Out wipes it (kwl_clipboard_offer_clear).
 */
void
kwl_clipboard_history_clear(
	struct kwl_server *server,
	const char *reason)
{
	unsigned index;
	unsigned count;

	/* The reads under way are given up too. */
	clipboard_held = 0U;
	if (clipboard_read.fd >= 0)
		clipboard_reader_end(server, &clipboard_read, ECANCELED);
	if (clipboard_field.fd >= 0)
		clipboard_reader_end(server, &clipboard_field, ECANCELED);

	/* Each item. */
	count = clipboard_count;
	for (index = 0; index < clipboard_count; index++) {
		clipboard_wipe(clipboard_history[index].text, clipboard_history[index].length);
		clipboard_history[index].text = NULL;
		clipboard_history[index].length = 0U;
	}
	clipboard_count = 0U;

	/* The writes under way end with what they wrote. */
	for (index = 0U; index < CLIPBOARD_WRITES; index++) {
		if (clipboard_writes[index].fd >= 0)
			clipboard_write_end(&clipboard_writes[index]);
	}

	/* A text the compositor no longer offers is wiped too. */
	if (server->selection_offered == 0U)
		kwl_clipboard_offer_clear(server);

	/* Succeeded: the log line the tests read. */
	printf("KWL CLIP clear reason=%s count=%u\n", reason, count);
}

/*
 * Gives the text a paste into the title bar's field takes.  Returns 0 with
 * the text at hand (the compositor's own selection, or the history's first
 * item when it is the selection's), valid until the clipboard changes; or
 * EINPROGRESS when it is being read from the source, which hands it to
 * kwl_titlebar_field_pasted later; or ENOENT when there is no text to paste,
 * or the error of the read's start.
 */
int
kwl_clipboard_field_start(
	struct kwl_server *server,
	const char **text,
	size_t *length)
{
	struct kwl_object *source;
	const char *type;
	int error;

	/* No text until one of the cases below gives it. */
	*text = NULL;
	*length = 0U;

	/* The compositor's own selection is used where it is. */
	source = server->selection;
	if (source == NULL &&
	    server->selection_offered != 0U &&
	    clipboard_offered != NULL) {
		*text = clipboard_offered;
		*length = clipboard_offered_length;
		return 0;
	}

	/* No selection a source still answers for. */
	if (source == NULL || source->dead || source->client->fatal)
		return ENOENT;

	/* The history's first item is this selection's text: used where it is. */
	if (clipboard_held != 0U && clipboard_count != 0U) {
		*text = clipboard_history[0].text;
		*length = clipboard_history[0].length;
		return 0;
	}

	/* A selection without a text type has nothing to paste. */
	type = clipboard_source_type(source);
	if (type == NULL)
		return ENOENT;

	/* The source writes its text into a pipe of the field's own. */
	clipboard_reader_drop(&clipboard_field);
	error = clipboard_reader_start(server, &clipboard_field, source, type);
	if (error != 0)
		return error;

	/* Succeeded: the text comes through the pipe. */
	return EINPROGRESS;
}

/*
 * Gives up the field's read, if one is under way, telling nobody (the field's
 * editing ended).
 */
void
kwl_clipboard_field_cancel(
	struct kwl_server *server)
{
	/* The timer finds nothing to do when it fires. */
	(void)server;
	clipboard_reader_drop(&clipboard_field);
}

/*
 * Makes a copy of a text the compositor's own selection and the history's
 * first item (the title bar field's copy and cut).  Returns 0, EINVAL for an
 * empty or too large text, or ENOMEM with nothing changed.
 */
int
kwl_clipboard_offer_text(
	struct kwl_server *server,
	const char *text,
	size_t length)
{
	char *offered;
	char *kept;

	/* An empty text is no selection, and the history takes no larger one. */
	if (length == 0U || length > KWL_CLIPBOARD_TEXT_MAX)
		return EINVAL;

	/* The copy the compositor offers. */
	offered = malloc(length);
	if (offered == NULL)
		return ENOMEM;

	/* The copy the history keeps. */
	kept = malloc(length);
	if (kept == NULL) {
		free(offered);
		return ENOMEM;
	}

	/* Both are filled before anything changes. */
	memcpy(offered, text, length);
	memcpy(kept, text, length);

	/* The text comes first in the history and is the selection. */
	clipboard_add(kept, length);
	clipboard_offer(server, offered, length);

	/* Succeeded. */
	return 0;
}

/*
 * Wipes the text the compositor offers (Log Out: the next session must not
 * find it).
 */
void
kwl_clipboard_offer_clear(
	struct kwl_server *server)
{
	/* The text, if there is one. */
	(void)server;
	clipboard_wipe(clipboard_offered, clipboard_offered_length);
	clipboard_offered = NULL;
	clipboard_offered_length = 0U;
}

/*
 * Hears that the selection's source went (data.c): the history's first item
 * is no longer the selection's text, and a paste waiting on that source gets
 * nothing.
 */
void
kwl_clipboard_gone(
	struct kwl_server *server)
{
	/* The selection is empty now. */
	clipboard_held = 0U;

	/* The source cannot finish the field's read. */
	if (clipboard_field.fd >= 0)
		clipboard_reader_end(server, &clipboard_field, ECANCELED);
}

/*
 * Logs how many items the history has (Super+Alt+H, edit.c), and each one's
 * length and checksum, newest first, when the texts are asked for.
 */
void
kwl_clipboard_history_log(
	struct kwl_server *server)
{
	unsigned index;
	int shown;

	/* The count. */
	(void)server;
	printf("KWL CLIP history count=%u", clipboard_count);

	/* Each item's length and sum, only when the texts are asked for. */
	shown = typed_log_shown();
	if (shown) {
		for (index = 0; index < clipboard_count; index++)
			printf(" %u:%zu:%08x", index, clipboard_history[index].length, clipboard_sum(clipboard_history[index].text, clipboard_history[index].length));
	}

	/* The line's end. */
	printf("\n");
}

/* Gives the text type a source offers that the compositor prefers, or NULL when it has none. */
static const char *
clipboard_source_type(
	const struct kwl_object *source)
{
	unsigned kind;
	unsigned index;
	int same;

	/* Each type read, the most preferred first. */
	for (kind = 0; kind < sizeof(clipboard_types) / sizeof(clipboard_types[0]); kind++) {
		for (index = 0; index < source->mime_count; index++) {
			same = strcmp(source->mime_types[index], clipboard_types[kind]);
			if (same == 0)
				return clipboard_types[kind];
		}
	}

	/* Succeeded: no text type. */
	return NULL;
}

/*
 * Asks a source to write a type into a pipe the event loop reads without
 * waiting, for a reader that has none under way.  Returns 0 or the error,
 * with nothing left under way.
 */
static int
clipboard_reader_start(
	struct kwl_server *server,
	struct clipboard_reader *reader,
	struct kwl_object *source,
	const char *type)
{
	int pipes[2];
	int flags;
	int error;

	/* The pipe: the source writes into one end, the event loop reads the other without waiting. */
	error = pipe(pipes);
	if (error != 0)
		return errno;
	(void)fcntl(pipes[0], F_SETFD, FD_CLOEXEC);
	flags = fcntl(pipes[0], F_GETFL);
	(void)fcntl(pipes[0], F_SETFL, flags | O_NONBLOCK);
	(void)fcntl(pipes[1], F_SETFD, FD_CLOEXEC);

	/* The source is asked for the text (the event takes the writing end with it). */
	reader->fd = pipes[0];
	reader->text = NULL;
	reader->length = 0U;
	reader->room = 0U;
	reader->started = kwl_milliseconds();
	error = kwl_data_send(source, type, pipes[1]);
	if (error != 0) {
		clipboard_reader_drop(reader);
		return error;
	}

	/* The read's time limit is the timer's. */
	clipboard_pace(server);

	/* Succeeded: the text comes through the pipe. */
	return 0;
}

/*
 * Reads what the source of a read under way wrote so far; at the end of the
 * text, or a failure, the read ends.
 */
static void
clipboard_reader_step(
	struct kwl_server *server,
	struct clipboard_reader *reader)
{
	char chunk[1024];
	char *grown;
	size_t room;
	ssize_t got;
	unsigned reads;
	int more;
	int error;

	/* No read under way. */
	if (reader->fd < 0)
		return;

	/* What the pipe has now, until the end of the text or a failure. */
	more = 0;
	error = 0;
	for (reads = 0U;; reads++) {
		/* Enough for one pass (a source may write a byte at a time): the pipe stays readable, and the next pass goes on. */
		if (reads == CLIPBOARD_READS_PER_PASS) {
			more = 1;
			break;
		}

		got = read(reader->fd, chunk, sizeof(chunk));

		/* Nothing more for now: another pass (the timer gives up one that takes too long). */
		if (got < 0 && (errno == EAGAIN || errno == EINTR)) {
			more = 1;
			break;
		}

		/* A failed read gives up. */
		if (got < 0) {
			error = errno;
			break;
		}

		/* The end of the text. */
		if (got == 0)
			break;

		/* Too much text is not taken. */
		if (reader->length + (size_t)got > KWL_CLIPBOARD_TEXT_MAX) {
			error = EMSGSIZE;
			break;
		}

		/* A full text moves to memory twice as large, and the old is wiped (the text may be secret). */
		if (reader->length + (size_t)got > reader->room) {
			room = reader->room;
			if (room == 0U)
				room = CLIPBOARD_READ_ROOM;
			while (room < reader->length + (size_t)got)
				room *= 2U;
			grown = malloc(room);
			if (grown == NULL) {
				error = ENOMEM;
				break;
			}
			if (reader->length != 0U)
				memcpy(grown, reader->text, reader->length);
			clipboard_wipe(reader->text, reader->length);
			reader->text = grown;
			reader->room = room;
		}

		/* The chunk joins the text. */
		memcpy(reader->text + reader->length, chunk, (size_t)got);
		reader->length += (size_t)got;
	}

	/* The chunk on the stack held the text. */
	clipboard_erase(chunk, sizeof(chunk));

	/* More is to come: the read stays. */
	if (more != 0)
		return;

	/* The size limit is logged here for the history's read (the field's reader says so itself). */
	if (error == EMSGSIZE && reader->field == 0U)
		printf("KWL CLIP skip reason=size\n");

	/* The read is over. */
	clipboard_reader_end(server, reader, error);
}

/*
 * Ends a read under way, error 0 for a text read to its end: the history's
 * takes a whole text first, the field's hands it to the title bar, and what
 * is not kept is wiped.
 */
static void
clipboard_reader_end(
	struct kwl_server *server,
	struct clipboard_reader *reader,
	int error)
{
	char *text;
	size_t length;

	/* The pipe goes, and the reader is empty before anyone hears of the text. */
	close(reader->fd);
	reader->fd = -1;
	text = reader->text;
	length = reader->length;
	reader->text = NULL;
	reader->length = 0U;
	reader->room = 0U;

	/* The field's read: the title bar takes what it needs, then the text is wiped. */
	if (reader->field != 0U) {
		kwl_titlebar_field_pasted(server, text, length, error);
		clipboard_wipe(text, length);
		return;
	}

	/* The history's read: a whole text (an empty one is not kept) joins the history and is the selection's. */
	if (error == 0 && length > 0U) {
		/* A Remote Desktop session's client hears of it too. */
		kwl_rdp_clip_changed(server, text, length);
		clipboard_add(text, length);
		clipboard_held = 1U;
	} else {
		clipboard_wipe(text, length);
	}
}

/* Ends a read under way, if there is one, telling nobody, and wipes what it read. */
static void
clipboard_reader_drop(
	struct clipboard_reader *reader)
{
	/* No read under way. */
	if (reader->fd < 0)
		return;

	/* The pipe and the text go. */
	close(reader->fd);
	reader->fd = -1;
	clipboard_wipe(reader->text, reader->length);
	reader->text = NULL;
	reader->length = 0U;
	reader->room = 0U;
}

/*
 * Makes a text (taking it) the compositor's own selection: the reads of the
 * selection replaced are given up, and the text offered before is wiped.
 */
static void
clipboard_offer(
	struct kwl_server *server,
	char *copy,
	size_t length)
{
	/* The reads of the selection replaced are given up. */
	if (clipboard_read.fd >= 0)
		clipboard_reader_end(server, &clipboard_read, ECANCELED);
	if (clipboard_field.fd >= 0)
		clipboard_reader_end(server, &clipboard_field, ECANCELED);
	clipboard_held = 0U;

	/* The new text takes the old one's place. */
	clipboard_wipe(clipboard_offered, clipboard_offered_length);
	clipboard_offered = copy;
	clipboard_offered_length = length;

	/* It is the selection. */
	kwl_data_select_offered(server);

	/* A Remote Desktop session's client hears of it too. */
	kwl_rdp_clip_changed(server, copy, length);
}

/*
 * Writes what fits now of a write of the offered text; it ends when all is
 * written, the reader is gone, or it took too long.
 */
static void
clipboard_write_step(
	struct clipboard_write *write_job)
{
	ssize_t count;

	/* As much as the descriptor takes now. */
	while (write_job->written < write_job->length) {
		count = write(write_job->fd, write_job->text + write_job->written, write_job->length - write_job->written);
		if (count > 0) {
			write_job->written += (size_t)count;
			continue;
		}

		/* Full for now: another pass (the timer gives up one that takes too long). */
		if (count < 0 && (errno == EAGAIN || errno == EINTR))
			return;

		/* The reader is gone. */
		break;
	}

	/* Done, or given up. */
	clipboard_write_end(write_job);
}

/* Ends a write of the offered text: the reader sees the end, and the copy is wiped. */
static void
clipboard_write_end(
	struct clipboard_write *write_job)
{
	int shown;

	/* The descriptor goes, then the copy. */
	close(write_job->fd);

	/* The log line the tests read: how much was written only when the texts are asked for. */
	shown = typed_log_shown();
	if (shown) {
		printf("KWL CLIP offer bytes=%zu\n", write_job->written);
	} else {
		printf("KWL CLIP offer\n");
	}

	if (write_job->text != NULL)
		clipboard_wipe(write_job->text, write_job->length);

	/* Succeeded: the slot is free. */
	write_job->fd = -1;
	write_job->text = NULL;
	write_job->length = 0U;
	write_job->written = 0U;
}

/* Puts a text first in the history (taking it); the same text already there moves up, the oldest item goes when it is full. */
static void
clipboard_add(
	char *text,
	size_t length)
{
	unsigned index;
	unsigned last;
	int same;
	int shown;

	/* The same text already there leaves its place (it comes first below). */
	last = clipboard_count;
	for (index = 0; index < clipboard_count; index++) {
		if (clipboard_history[index].length != length)
			continue;
		same = memcmp(clipboard_history[index].text, text, length);
		if (same == 0) {
			clipboard_wipe(clipboard_history[index].text, length);
			last = index;
			clipboard_count--;
			break;
		}
	}

	/* A full history lets its oldest item go. */
	if (last == clipboard_count && clipboard_count == KWL_CLIPBOARD_HISTORY) {
		clipboard_wipe(clipboard_history[KWL_CLIPBOARD_HISTORY - 1U].text, clipboard_history[KWL_CLIPBOARD_HISTORY - 1U].length);
		clipboard_count--;
		last = clipboard_count;
	}

	/* The items before the gap move down one, and the text comes first. */
	for (index = last; index > 0; index--)
		clipboard_history[index] = clipboard_history[index - 1U];
	clipboard_history[0].text = text;
	clipboard_history[0].length = length;
	clipboard_count++;

	/* Succeeded: the log line the tests read, the text's length and sum only when the texts are asked for. */
	shown = typed_log_shown();
	if (shown) {
		printf("KWL CLIP add length=%zu sum=%08x count=%u\n", length, clipboard_sum(text, length), clipboard_count);
	} else {
		printf("KWL CLIP add count=%u\n", clipboard_count);
	}
}

/* Overwrites a text before it is freed, so that a copied secret does not stay in freed memory. */
static void
clipboard_wipe(
	char *text,
	size_t length)
{
	/* Nothing to wipe. */
	if (text == NULL)
		return;

	/* Each byte, then the memory. */
	clipboard_erase(text, length);
	free(text);
}

/* Zeroes bytes that held a text. */
static void
clipboard_erase(
	char *bytes,
	size_t length)
{
	volatile char *byte;
	size_t index;

	/* Each byte, through a volatile pointer (not optimized away). */
	byte = bytes;
	for (index = 0; index < length; index++)
		byte[index] = 0;
}

/* The FNV-1a checksum of a text (the log names items by it, never by their text). */
static uint32_t
clipboard_sum(
	const char *text,
	size_t length)
{
	uint32_t sum;
	size_t index;

	/* Each byte. */
	sum = 2166136261U;
	for (index = 0; index < length; index++) {
		sum ^= (unsigned char)text[index];
		sum *= 16777619U;
	}

	/* Succeeded: the checksum. */
	return sum;
}

/*
 * Arms the timer for the earliest end of the time the read and the writes
 * under way have, or disarms it when none is under way.
 */
static void
clipboard_pace(
	struct kwl_server *server)
{
	uint64_t earliest;
	uint64_t due;
	unsigned index;

	/* The timer is readied once. */
	if (clipboard_timer.fire == NULL)
		kwl_timer_init(&clipboard_timer, "clipboard", clipboard_due_fired);

	/* Each write under way: its time ends a millisecond after CLIPBOARD_WRITE_MS. */
	earliest = UINT64_MAX;
	for (index = 0U; index < CLIPBOARD_WRITES; index++) {
		if (clipboard_writes[index].fd < 0)
			continue;
		due = clipboard_writes[index].started + CLIPBOARD_WRITE_MS + 1U;
		if (due < earliest)
			earliest = due;
	}

	/* The reads under way: their time ends a millisecond after CLIPBOARD_READ_MS. */
	if (clipboard_read.fd >= 0) {
		due = clipboard_read.started + CLIPBOARD_READ_MS + 1U;
		if (due < earliest)
			earliest = due;
	}
	if (clipboard_field.fd >= 0) {
		due = clipboard_field.started + CLIPBOARD_READ_MS + 1U;
		if (due < earliest)
			earliest = due;
	}

	/* The timer follows the earliest, or waits for nothing. */
	kwl_timer_set(server, &clipboard_timer, earliest);
}

/*
 * The clipboard's timer is due: a write the reader has not taken within
 * CLIPBOARD_WRITE_MS ends with what fitted, a read the source has not
 * finished within CLIPBOARD_READ_MS is given up, and the timer moves on.
 */
static void
clipboard_due_fired(
	void *context,
	struct kwl_timer *timer)
{
	struct kwl_server *server;
	uint64_t now;
	unsigned index;

	/* Only the clipboard's timer comes here. */
	(void)timer;

	/* Each write under way whose time ran out writes what fits now, and ends. */
	server = context;
	now = kwl_milliseconds();
	for (index = 0U; index < CLIPBOARD_WRITES; index++) {
		if (clipboard_writes[index].fd < 0)
			continue;
		if (now - clipboard_writes[index].started <= CLIPBOARD_WRITE_MS)
			continue;
		clipboard_write_step(&clipboard_writes[index]);
		if (clipboard_writes[index].fd >= 0)
			clipboard_write_end(&clipboard_writes[index]);
	}

	/* The read under way, when its time ran out, takes what came and is given up if the text has not ended. */
	if (clipboard_read.fd >= 0 && now - clipboard_read.started > CLIPBOARD_READ_MS) {
		clipboard_reader_step(server, &clipboard_read);
		if (clipboard_read.fd >= 0) {
			printf("KWL CLIP skip reason=timeout\n");
			clipboard_reader_end(server, &clipboard_read, ETIMEDOUT);
		}
	}

	/* The field's read, likewise (the title bar says so). */
	if (clipboard_field.fd >= 0 && now - clipboard_field.started > CLIPBOARD_READ_MS) {
		clipboard_reader_step(server, &clipboard_field);
		if (clipboard_field.fd >= 0)
			clipboard_reader_end(server, &clipboard_field, ETIMEDOUT);
	}

	/* The next end of a time. */
	clipboard_pace(server);
}

/* SIGPIPE's handler: nothing to do, the write itself reports the reader gone. */
static void
clipboard_reader_gone(
	int signal_number)
{
	(void)signal_number;
}
