/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A helper that behaves badly on purpose, for PDF Viewer's host tests on
 * Linux: it is started as keiland-pdf is and reads one request.  For SIZES
 * it does what the number in the request's first page says (answers it, says
 * nothing, ends, or answers wrongly).  For OPEN it does what the first line
 * of the document says, which is FAKE: and a name.  Built by
 * pdfviewer-helper-host-test.sh and pdfviewer-reader-host-test.sh.
 */

#include "userland/desktop/pdfhelper/protocol.h"

#include <errno.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* The size of the page every answer gives, in points. */
#define FAKE_WIDTH		612.0f
#define FAKE_HEIGHT		792.0f

/* The bytes of a payload sent before it stops short. */
#define FAKE_PART		4U

/* The longest first line of a document that names a case, in bytes with its NUL. */
#define FAKE_NAME_MAX		32U

/* The pause between the bytes of a header sent slowly, in nanoseconds. */
#define FAKE_PAUSE_NS		100000000L

/* A case nobody stops ends itself after this many seconds. */
#define FAKE_LIFE_SECONDS	60U

/* The numbers of the cases, as the test sends them. */
enum fake_case {
	FAKE_ANSWER = 1,	/* the right answer */
	FAKE_SILENT = 2,	/* nothing */
	FAKE_END = 3,		/* ends without a byte */
	FAKE_SEQUENCE = 4,	/* another sequence number */
	FAKE_SLOW = 5,		/* the header, a byte now and then */
	FAKE_GARBAGE = 6,	/* a header of 0xff */
	FAKE_PART_SILENT = 7,	/* part of the payload, then nothing */
	FAKE_PART_END = 8,	/* part of the payload, then the end */
	FAKE_FIRST = 9,		/* another first page */
	FAKE_CANCELLED = 10,	/* nothing, and the test gives up */
	FAKE_NO_PAGES = 11	/* the right answer, to a document of no pages */
};

int main(void);
static int fake_request(struct pdfp_message *request);
static int fake_open(const struct pdfp_message *request);
static void fake_opened(const struct pdfp_message *request, uint32_t status, uint32_t page_count);
static int fake_read(unsigned char *bytes, size_t length);
static void fake_write(const unsigned char *bytes, size_t length);
static void fake_write_slowly(const unsigned char *bytes, size_t length);
static void fake_silence(void);

/*
 * Reads the one request and behaves as its number, or its document, says.
 */
int
main(void)
{
	struct pdfp_message request;
	struct pdfp_message reply;
	unsigned char header[PDFP_HEADER_SIZE];
	unsigned char payload[PDFP_SIZES_ENTRY];
	int error;

	/* Whatever becomes of the test, this process does not stay. */
	(void)alarm(FAKE_LIFE_SECONDS);

	/* The question; anything else ends the helper. */
	error = fake_request(&request);
	if (error != 0)
		return PDFP_EXIT_BAD_REQUEST;

	/* A document to open names its case itself. */
	if (request.kind == PDFP_OPEN) {
		error = fake_open(&request);
		return error;
	}

	/* The right answer to it, which the cases below spoil. */
	memset(&reply, 0, sizeof(reply));
	reply.kind = PDFP_SIZES_REPLY;
	reply.sequence = request.sequence;
	reply.first = request.first;
	reply.count = request.count;
	pdfp_size_encode(payload, FAKE_WIDTH, FAKE_HEIGHT);
	if (request.first == FAKE_SEQUENCE)
		reply.sequence++;
	if (request.first == FAKE_FIRST)
		reply.first++;
	pdfp_encode(&reply, header);

	/* Behaves as the case says. */
	switch (request.first) {
	case FAKE_ANSWER:
	case FAKE_NO_PAGES:
	case FAKE_FIRST:
		fake_write(header, sizeof(header));
		fake_write(payload, sizeof(payload));
		fake_silence();
		break;
	case FAKE_SILENT:
	case FAKE_CANCELLED:
		fake_silence();
		break;
	case FAKE_END:
		break;
	case FAKE_SEQUENCE:
		fake_write(header, sizeof(header));
		fake_silence();
		break;
	case FAKE_SLOW:
		fake_write_slowly(header, sizeof(header));
		fake_silence();
		break;
	case FAKE_GARBAGE:
		memset(header, 0xff, sizeof(header));
		fake_write(header, sizeof(header));
		fake_silence();
		break;
	case FAKE_PART_SILENT:
		fake_write(header, sizeof(header));
		fake_write(payload, FAKE_PART);
		fake_silence();
		break;
	case FAKE_PART_END:
		fake_write(header, sizeof(header));
		fake_write(payload, FAKE_PART);
		break;
	default:
		return PDFP_EXIT_BAD_REQUEST;
	}

	/* Succeeded: the case was acted out. */
	return PDFP_EXIT_OK;
}

/* Reads one SIZES or OPEN request; returns 0, or -1 when none came. */
static int
fake_request(
	struct pdfp_message *request)
{
	unsigned char header[PDFP_HEADER_SIZE];
	int failed;

	/* The whole header, however it arrives. */
	failed = fake_read(header, sizeof(header));
	if (failed != 0)
		return -1;

	/* A request of the protocol, asking for sizes or opening a document. */
	failed = pdfp_decode_request(header, request);
	if (failed != 0)
		return -1;
	if (request->kind != PDFP_SIZES && request->kind != PDFP_OPEN)
		return -1;

	/* Succeeded: the request is known. */
	return 0;
}

/*
 * Reads the password and the document's first line, and behaves as that line
 * says, mostly without reading the rest of the document.  Returns the exit
 * status.
 */
static int
fake_open(
	const struct pdfp_message *request)
{
	unsigned char password[PDFP_PASSWORD_MAX];
	unsigned char rest[4096];
	char name[FAKE_NAME_MAX];
	uint64_t left;
	size_t length;
	size_t part;
	int failed;
	int differs;

	/* The password, which no case looks at. */
	failed = fake_read(password, request->password_length);
	if (failed != 0)
		return PDFP_EXIT_IO;

	/* The first line of the document, a byte at a time. */
	left = request->file_length;
	length = 0U;
	while (left > 0U && length + 1U < sizeof(name)) {
		failed = fake_read((unsigned char *)name + length, 1U);
		if (failed != 0)
			return PDFP_EXIT_IO;
		left--;
		if (name[length] == '\n')
			break;
		length++;
	}
	name[length] = '\0';

	/* A refusal for memory said at once, and the end. */
	differs = strcmp(name, "FAKE:early-nomem");
	if (differs == 0) {
		fake_opened(request, PDFP_NOMEM, 0U);
		return PDFP_EXIT_OK;
	}

	/* A document said to be open before it was read. */
	differs = strcmp(name, "FAKE:early-ok");
	if (differs == 0) {
		fake_opened(request, PDFP_OK, 1U);
		fake_silence();
	}

	/* The end without a byte. */
	differs = strcmp(name, "FAKE:die");
	if (differs == 0)
		return PDFP_EXIT_OK;

	/* Nothing, ever. */
	differs = strcmp(name, "FAKE:silent");
	if (differs == 0)
		fake_silence();

	/* The other cases read the whole document first. */
	while (left > 0U) {
		part = sizeof(rest);
		if (left < (uint64_t)part)
			part = (size_t)left;
		failed = fake_read(rest, part);
		if (failed != 0)
			return PDFP_EXIT_IO;
		left -= part;
	}

	/* More pages than a document may have. */
	differs = strcmp(name, "FAKE:pages-max");
	if (differs == 0) {
		fake_opened(request, PDFP_OK, PDFP_PAGES_MAX + 1U);
		fake_silence();
	}

	/* A document with no pages at all. */
	differs = strcmp(name, "FAKE:no-pages");
	if (differs == 0) {
		fake_opened(request, PDFP_OK, 0U);
		fake_silence();
	}

	/* A name that is no case. */
	return PDFP_EXIT_BAD_REQUEST;
}

/* Answers an OPEN with a status and a number of pages. */
static void
fake_opened(
	const struct pdfp_message *request,
	uint32_t status,
	uint32_t page_count)
{
	struct pdfp_message reply;
	unsigned char header[PDFP_HEADER_SIZE];

	/* The answer to this request. */
	memset(&reply, 0, sizeof(reply));
	reply.kind = PDFP_OPENED;
	reply.sequence = request->sequence;
	reply.status = status;
	reply.page_count = page_count;
	pdfp_encode(&reply, header);
	fake_write(header, sizeof(header));
}

/* Reads exactly length bytes of the request; returns 0, or -1 when they did not come. */
static int
fake_read(
	unsigned char *bytes,
	size_t length)
{
	size_t done;
	ssize_t got;

	/* Piece by piece, as the pipe gives them. */
	done = 0U;
	while (done < length) {
		got = read(PDFP_FD_REQUEST, bytes + done, length - done);
		if (got < 0 && errno == EINTR)
			continue;
		if (got <= 0)
			return -1;
		done += (size_t)got;
	}

	/* Succeeded: all the bytes came. */
	return 0;
}

/* Writes the bytes to the program, as far as it takes them. */
static void
fake_write(
	const unsigned char *bytes,
	size_t length)
{
	size_t done;
	ssize_t wrote;

	/* One write after another until all are gone or the program is. */
	done = 0U;
	while (done < length) {
		wrote = write(PDFP_FD_REPLY, bytes + done, length - done);
		if (wrote < 0 && errno == EINTR)
			continue;
		if (wrote <= 0)
			return;
		done += (size_t)wrote;
	}
}

/* Writes the bytes one at a time, with a pause after each. */
static void
fake_write_slowly(
	const unsigned char *bytes,
	size_t length)
{
	struct timespec pause_time;
	size_t at;

	/* The pause between two bytes. */
	pause_time.tv_sec = 0;
	pause_time.tv_nsec = FAKE_PAUSE_NS;

	/* Sends byte after byte. */
	for (at = 0U; at < length; at++) {
		fake_write(bytes + at, 1U);
		(void)nanosleep(&pause_time, NULL);
	}
}

/* Says nothing more until the program kills the process (or its time is over). */
static void
fake_silence(void)
{
	/* Sleeps until a signal ends the process. */
	for (;;)
		(void)pause();
}
