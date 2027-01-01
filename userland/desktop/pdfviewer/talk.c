/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The viewer's side of one question to its helper (talk.h).  The pipes are
 * non-blocking and every wait is a short one, so that a helper that says
 * nothing or very little is given up on in time, and a document no longer
 * wanted is let go of soon.  What the helper answers is checked against the
 * question before any of it is used.
 */

#include "talk.h"

#include "base/os-child.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* The longest one wait lasts, in milliseconds: how soon a cancel is seen. */
#define TALK_SLICE_MS		100

/* The most one step of the clock counts for, in milliseconds: a machine that slept did not keep the helper waiting. */
#define TALK_STEP_MAX_MS	1000U

/* The bytes of a document read and sent in one step. */
#define TALK_SEND_BYTES		((size_t)256 * 1024)

/* The sequence number of the OPEN, the first question of a helper. */
#define TALK_OPEN_SEQUENCE	1U

/*
 * The time one question and its answer have taken, over all their waits, so
 * that a helper that sends a byte now and then does not start it again.
 */
struct talk_clock {
	uint64_t last_ms;	/* the monotonic clock when time was last counted */
	unsigned spent_ms;	/* the running time counted so far */
	unsigned limit_ms;	/* the running time the helper has */
};

/* Forward declarations. */
static uint64_t talk_now_ms(void);
static int talk_wait(const struct pv_helper *helper, struct talk_clock *clock, size_t item_count, struct wb_os_child_wait_item *items);
static int talk_send(const struct pv_helper *helper, struct talk_clock *clock, const unsigned char *bytes, size_t length);
static int talk_receive(const struct pv_helper *helper, struct talk_clock *clock, unsigned char *bytes, size_t length);
static int talk_header(const struct pv_helper *helper, struct talk_clock *clock, const struct pdfp_message *request, uint32_t page_count, struct pdfp_message *reply);
static int talk_offer(const struct pv_helper *helper, struct talk_clock *clock, const unsigned char *bytes, size_t length, int *answered);
static int talk_offer_file(const struct pv_helper *helper, struct talk_clock *clock, int file, uint64_t length, unsigned char *buffer, int *answered);

/*
 * Sends one request to a started helper and reads the answer to it.
 */
int
pv_talk_ask(
	struct pv_helper *helper,
	const struct pdfp_message *request,
	uint32_t page_count,
	unsigned limit_ms,
	struct pdfp_message *reply,
	unsigned char **payload)
{
	struct talk_clock clock;
	unsigned char header[PDFP_HEADER_SIZE];
	unsigned char *bytes;
	int error;

	/* No payload until a whole one has been read. */
	*payload = NULL;

	/* One clock for the request and the whole of its answer. */
	clock.last_ms = talk_now_ms();
	clock.spent_ms = 0U;
	clock.limit_ms = limit_ms;

	/* Sends the request. */
	pdfp_encode(request, header);
	error = talk_send(helper, &clock, header, sizeof(header));
	if (error != 0)
		return error;

	/* Reads the answer's header and checks it against the request. */
	error = talk_header(helper, &clock, request, page_count, reply);
	if (error != 0)
		return error;

	/* Succeeded: an answer that carries nothing is complete. */
	if (reply->payload_length == 0U)
		return 0;

	/* No answer is longer than the longest of the protocol. */
	if (reply->payload_length > PDFP_REPLY_PAYLOAD_MAX)
		return EPROTO;

	/* Makes room for the payload. */
	bytes = malloc(reply->payload_length);
	if (bytes == NULL)
		return ENOMEM;

	/* Reads the payload; a part of one is of no use. */
	error = talk_receive(helper, &clock, bytes, reply->payload_length);
	if (error != 0) {
		free(bytes);
		return error;
	}

	/* Succeeded: the caller holds the whole payload. */
	*payload = bytes;
	return 0;
}

/*
 * Opens the document in a started helper and reads whether it opened.
 */
int
pv_talk_open(
	struct pv_helper *helper,
	int file,
	uint64_t length,
	const char *password,
	struct pdfp_message *reply)
{
	struct talk_clock clock;
	struct pdfp_message request;
	unsigned char opening[PDFP_HEADER_SIZE + PDFP_PASSWORD_MAX];
	unsigned char *buffer;
	size_t password_length;
	int answered;
	int broken;
	int error;

	/* A password the protocol cannot carry is not sent. */
	password_length = strlen(password);
	if (password_length > PDFP_PASSWORD_MAX)
		return EINVAL;

	/* Makes the room the document passes through. */
	buffer = malloc(TALK_SEND_BYTES);
	if (buffer == NULL)
		return ENOMEM;

	/* One clock for the request, the document and the answer. */
	clock.last_ms = talk_now_ms();
	clock.spent_ms = 0U;
	clock.limit_ms = PV_TALK_OPEN_MS;

	/* The request says how many bytes of password and of document follow. */
	memset(&request, 0, sizeof(request));
	request.kind = PDFP_OPEN;
	request.sequence = TALK_OPEN_SEQUENCE;
	request.file_length = length;
	request.password_length = (uint32_t)password_length;
	pdfp_encode(&request, opening);
	memcpy(opening + PDFP_HEADER_SIZE, password, password_length);

	/* Sends the request and the password, and then leaves no copy of it here. */
	answered = 0;
	error = talk_offer(helper, &clock, opening, PDFP_HEADER_SIZE + password_length, &answered);
	explicit_bzero(opening, sizeof(opening));

	/* Sends the document's bytes, unless the helper has answered already. */
	if (error == 0 && answered == 0)
		error = talk_offer_file(helper, &clock, file, length, buffer, &answered);
	free(buffer);

	/* A helper that stopped reading may still have said why, so its answer is read. */
	broken = 0;
	if (error == EPIPE)
		broken = 1;
	else if (error != 0)
		return error;

	/* Reads the answer. */
	error = talk_header(helper, &clock, &request, 0U, reply);
	if (error != 0) {
		/* With no answer to read, a broken pipe is what ended it. */
		if (broken == 1 && error != ECANCELED)
			return EPIPE;
		return error;
	}

	/* A document cannot have opened before all of it was sent. */
	if (reply->status == PDFP_OK && (broken == 1 || answered == 1))
		return EPROTO;

	/* Succeeded: the helper has said whether the document opened. */
	return 0;
}

/* The monotonic clock, in milliseconds. */
static uint64_t
talk_now_ms(void)
{
	struct timespec now;

	/* Reads the clock, which the setting of the date does not move. */
	(void)clock_gettime(CLOCK_MONOTONIC, &now);

	/* Reports it in milliseconds. */
	return (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
}

/*
 * Waits a moment for one of the items and counts the time that passed;
 * returns 0 to try again, or ECANCELED, ETIMEDOUT, ENOMEM or EPIPE (the
 * pipes cannot be waited on).
 */
static int
talk_wait(
	const struct pv_helper *helper,
	struct talk_clock *clock,
	size_t item_count,
	struct wb_os_child_wait_item *items)
{
	uint64_t now_ms;
	uint64_t passed_ms;
	int unwanted;
	int error;

	/* Another thread says the document is no longer wanted. */
	unwanted = portable_atomic_load(helper->cancel, PORTABLE_ACQUIRE);
	if (unwanted == 1)
		return ECANCELED;

	/* A short wait, so that the cancel word is looked at again soon. */
	error = wb_os_child_wait(items, item_count, TALK_SLICE_MS);
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0)
		return EPIPE;

	/* Counts the time since the last count, a long jump as a short one. */
	now_ms = talk_now_ms();
	passed_ms = now_ms - clock->last_ms;
	if (passed_ms > TALK_STEP_MAX_MS)
		passed_ms = TALK_STEP_MAX_MS;
	clock->last_ms = now_ms;
	clock->spent_ms += (unsigned)passed_ms;

	/* The helper has had its time. */
	if (clock->spent_ms >= clock->limit_ms)
		return ETIMEDOUT;

	/* Succeeded: there is time to try again. */
	return 0;
}

/* Writes all of length bytes to the helper; returns 0 or what ended it. */
static int
talk_send(
	const struct pv_helper *helper,
	struct talk_clock *clock,
	const unsigned char *bytes,
	size_t length)
{
	struct wb_os_child_wait_item item;
	size_t done;
	size_t count;
	int error;

	/* One write after another, waiting while the pipe is full. */
	done = 0U;
	while (done < length) {
		error = wb_os_child_write(helper->request_fd, bytes + done, length - done, &count);
		if (error == EAGAIN) {
			item.descriptor = helper->request_fd;
			item.wants = WB_OS_CHILD_WRITABLE;
			item.found = 0U;
			error = talk_wait(helper, clock, 1U, &item);
			if (error != 0)
				return error;
		} else if (error != 0) {
			/* A helper that ended reads no more, and nor does a failed pipe. */
			return EPIPE;
		} else {
			done += count;
		}
	}

	/* Succeeded: the helper has the bytes. */
	return 0;
}

/* Reads exactly length bytes from the helper; returns 0 or what ended it. */
static int
talk_receive(
	const struct pv_helper *helper,
	struct talk_clock *clock,
	unsigned char *bytes,
	size_t length)
{
	struct wb_os_child_wait_item item;
	size_t done;
	size_t count;
	int error;

	/* One read after another, waiting while there is nothing. */
	done = 0U;
	while (done < length) {
		error = wb_os_child_read(helper->reply_fd, bytes + done, length - done, &count);
		if (error == EAGAIN) {
			item.descriptor = helper->reply_fd;
			item.wants = WB_OS_CHILD_READABLE;
			item.found = 0U;
			error = talk_wait(helper, clock, 1U, &item);
			if (error != 0)
				return error;
		} else if (error != 0) {
			/* A failed pipe gives no more. */
			return EPIPE;
		} else if (count == 0U) {
			/* The helper ended before it had said everything. */
			return EPIPE;
		} else {
			done += count;
		}
	}

	/* Succeeded: every byte came. */
	return 0;
}

/*
 * Reads an answer's header and checks that it answers the request; returns 0,
 * EPROTO, or what ended the reading.
 */
static int
talk_header(
	const struct pv_helper *helper,
	struct talk_clock *clock,
	const struct pdfp_message *request,
	uint32_t page_count,
	struct pdfp_message *reply)
{
	unsigned char header[PDFP_HEADER_SIZE];
	int matches;
	int failed;
	int error;

	/* Reads the answer's header. */
	error = talk_receive(helper, clock, header, sizeof(header));
	if (error != 0)
		return error;

	/* It has to be a well-formed answer, with fields in range. */
	failed = pdfp_decode_reply(header, reply);
	if (failed != 0)
		return EPROTO;

	/* It has to be the answer to this request, about this document's pages. */
	matches = pdfp_reply_matches(request, reply, page_count);
	if (!matches)
		return EPROTO;

	/* Succeeded: the header is the one asked for. */
	return 0;
}

/*
 * Writes length bytes to the helper for as long as it says nothing; returns 0
 * with answered set to 1 when it spoke (or hung up) before all of them went,
 * and otherwise 0 once all went, or what ended it.
 */
static int
talk_offer(
	const struct pv_helper *helper,
	struct talk_clock *clock,
	const unsigned char *bytes,
	size_t length,
	int *answered)
{
	struct wb_os_child_wait_item items[2];
	size_t done;
	size_t count;
	int error;

	/* One write after another, each after a look at the answers' pipe. */
	done = 0U;
	while (done < length) {
		items[0].descriptor = helper->request_fd;
		items[0].wants = WB_OS_CHILD_WRITABLE;
		items[0].found = 0U;
		items[1].descriptor = helper->reply_fd;
		items[1].wants = WB_OS_CHILD_READABLE;
		items[1].found = 0U;
		error = talk_wait(helper, clock, 2U, items);
		if (error != 0)
			return error;

		/* The helper has spoken or ended: the rest is not wanted. */
		if ((items[1].found & (WB_OS_CHILD_READABLE | WB_OS_CHILD_HANGUP)) != 0U) {
			*answered = 1;
			return 0;
		}

		/* The pipe takes nothing yet. */
		if ((items[0].found & (WB_OS_CHILD_WRITABLE | WB_OS_CHILD_HANGUP)) == 0U)
			continue;

		/* Writes what fits. */
		error = wb_os_child_write(helper->request_fd, bytes + done, length - done, &count);
		if (error == EAGAIN)
			continue;
		if (error != 0) {
			/* A helper that ended reads no more, and nor does a failed pipe. */
			return EPIPE;
		}

		/* Counts what went. */
		done += count;
	}

	/* Succeeded: the helper has the bytes. */
	return 0;
}

/*
 * Sends the first length bytes of a file, through buffer, as talk_offer does;
 * EIO when the file cannot give them all.
 */
static int
talk_offer_file(
	const struct pv_helper *helper,
	struct talk_clock *clock,
	int file,
	uint64_t length,
	unsigned char *buffer,
	int *answered)
{
	uint64_t sent;
	size_t wanted;
	ssize_t got;
	int error;

	/* One part of the file after another, until all went or the helper spoke. */
	sent = 0U;
	while (sent < length && *answered == 0) {
		/* At most a buffer at a time. */
		wanted = TALK_SEND_BYTES;
		if (length - sent < (uint64_t)wanted)
			wanted = (size_t)(length - sent);

		/* Reads the part from its place, going on when a signal cuts the read short. */
		got = pread(file, buffer, wanted, (off_t)sent);
		if (got < 0 && errno == EINTR)
			continue;

		/* A file that shrank or cannot be read cannot be sent. */
		if (got <= 0)
			return EIO;

		/* Sends what was read. */
		error = talk_offer(helper, clock, buffer, (size_t)got, answered);
		if (error != 0)
			return error;
		sent += (uint64_t)got;
	}

	/* Succeeded: the file went, or is no longer wanted by the helper. */
	return 0;
}
