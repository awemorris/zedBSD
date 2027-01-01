/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Opening a document in the viewer's helper (reader.h).  The file is opened
 * read-only and streamed to the helper from its descriptor, so the viewer
 * keeps none of its bytes, and what the helper says of it is turned into the
 * errno values the viewer has words for.
 *
 * The questions that follow all pass reader_exchange(), which holds the one
 * rule of what a failed helper costs: a helper that ended is replaced and the
 * question asked once more, one that said nothing or a wrong thing is
 * replaced by the next question, and a document that keeps failing its
 * helpers is given up.
 */

#include "reader.h"

#include "helper.h"
#include "talk.h"

#include "userland/desktop/pdfhelper/protocol.h"

#include <errno.h>
#include <fcntl.h>
#include <pdf.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* One document and the helper that reads it (reader.h). */
struct pv_reader {
	struct pv_helper helper;		/* the helper reading the document now */
	int file;				/* the document, open for reading; -1: none */
	uint64_t length;			/* its bytes when it was opened */
	char password[PDFP_PASSWORD_MAX + 1U];	/* kept for starting another helper */
	uint32_t page_count;			/* as the helper gave it */
	uint32_t sequence;			/* the number of the last question asked */
	unsigned failures;			/* the helpers that failed */
	int dead;				/* 1: no further helper is started */
	int *cancel;				/* set to 1 when the document is no longer wanted */
};

static int reader_file(struct pv_reader *reader, const char *path);
static int reader_begin(struct pv_reader *reader, uint32_t *page_count, int *locked);
static int reader_status(uint32_t status, int *locked);
static int reader_restart(struct pv_reader *reader);
static int reader_exchange(struct pv_reader *reader, struct pdfp_message *request, struct pdfp_message *reply, unsigned char **payload);
static void reader_fail(struct pv_reader *reader);
static int reader_text_make(const unsigned char *payload, uint32_t count, struct pdf_page_text **text);
static void reader_character(const struct pdfp_character *entry, struct pdf_text_character *character);

/*
 * Opens a PDF file in a helper of its own.
 */
int
pv_reader_open(
	const char *path,
	const char *password,
	int *cancel,
	struct pv_reader **reader,
	int *locked)
{
	struct pv_reader *made;
	size_t password_length;
	int error;

	/* No reader and no lock until they are known. */
	*reader = NULL;
	*locked = 0;

	/* Makes the reader, holding nothing yet. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->file = -1;
	made->cancel = cancel;

	/* Opens the file and looks at what kind and size it is. */
	error = reader_file(made, path);
	if (error != 0) {
		pv_reader_close(made);
		return error;
	}

	/* Measures the password, when there is one. */
	password_length = 0U;
	if (password != NULL)
		password_length = strlen(password);

	/* A password too long for any document is wrong, and is not sent. */
	if (password_length > PDFP_PASSWORD_MAX) {
		pv_reader_close(made);
		*locked = 1;
		return PDF_EPASSWORD;
	}

	/* Keeps the password, which another helper would need again. */
	if (password != NULL)
		memcpy(made->password, password, password_length);

	/* Starts a helper and has it open the document. */
	error = reader_begin(made, &made->page_count, locked);
	if (error != 0) {
		pv_reader_close(made);
		return error;
	}

	/* A document without pages has nothing to show. */
	if (made->page_count == 0U) {
		pv_reader_close(made);
		return EINVAL;
	}

	/* Succeeded: the caller holds the reader. */
	*reader = made;
	return 0;
}

/*
 * Reports how many pages the document has.
 */
size_t
pv_reader_page_count(
	const struct pv_reader *reader)
{
	/* As the helper said when it opened the document. */
	return reader->page_count;
}

/*
 * Reads the sizes of a run of pages, as many questions as they need.
 */
int
pv_reader_sizes(
	struct pv_reader *reader,
	size_t first,
	size_t count,
	float *sides)
{
	struct pdfp_message request;
	struct pdfp_message reply;
	unsigned char *payload;
	size_t done;
	size_t part;
	size_t at;
	float width;
	float height;
	int valid;
	int error;

	/* The pages asked for are the document's; written so that no sum overflows. */
	if (first > reader->page_count || count > reader->page_count - first)
		return EINVAL;

	/* As many pages a question as the protocol allows, until all are read. */
	done = 0U;
	while (done < count) {
		part = count - done;
		if (part > PDFP_SIZES_MAX)
			part = PDFP_SIZES_MAX;

		/* Asks for this run. */
		memset(&request, 0, sizeof(request));
		request.kind = PDFP_SIZES;
		request.first = (uint32_t)(first + done);
		request.count = (uint32_t)part;
		error = reader_exchange(reader, &request, &reply, &payload);
		if (error != 0)
			return error;

		/* Keeps each size, and 0 by 0 for one that is not usable. */
		for (at = 0U; at < part; at++) {
			pdfp_size_decode(payload + at * PDFP_SIZES_ENTRY, &width, &height);
			valid = pdfp_page_size_valid(width, height);
			if (!valid) {
				width = 0.0f;
				height = 0.0f;
			}
			sides[2U * (done + at)] = width;
			sides[2U * (done + at) + 1U] = height;
		}

		/* The next run. */
		free(payload);
		done += part;
	}

	/* Succeeded: every page has its size. */
	return 0;
}

/*
 * Reads the text of one page.
 */
int
pv_reader_text(
	struct pv_reader *reader,
	size_t index,
	struct pdf_page_text **text)
{
	struct pdfp_message request;
	struct pdfp_message reply;
	struct pdf_page_text *made;
	unsigned char *payload;
	int error;

	/* No text until a whole one has been made. */
	*text = NULL;

	/* The page is the document's. */
	if (index >= reader->page_count)
		return EINVAL;

	/* Asks for the page's characters. */
	memset(&request, 0, sizeof(request));
	request.kind = PDFP_TEXT;
	request.page = (uint32_t)index;
	error = reader_exchange(reader, &request, &reply, &payload);
	if (error != 0)
		return error;

	/* Makes them into the viewer's form. */
	made = NULL;
	error = reader_text_make(payload, reply.count, &made);
	free(payload);

	/* A character that cannot be is an answer that cannot be, from a helper to be replaced. */
	if (error == EPROTO) {
		reader_fail(reader);
		return EIO;
	}
	if (error != 0)
		return error;

	/* Succeeded: the caller holds the text. */
	*text = made;
	return 0;
}

/*
 * Frees a page's text.
 */
void
pv_text_free(
	struct pdf_page_text *text)
{
	/* No text holds nothing. */
	if (text == NULL)
		return;

	/* The characters, then the text itself. */
	free(text->characters);
	free(text);
}

/*
 * Reports whether the document has been given up.
 */
int
pv_reader_dead(
	const struct pv_reader *reader)
{
	/* Set by a helper that could not be replaced, or by too many failures. */
	return reader->dead;
}

/*
 * Ends the helper and lets go of the document.
 */
void
pv_reader_close(
	struct pv_reader *reader)
{
	/* No reader holds nothing. */
	if (reader == NULL)
		return;

	/* Ends the helper, if one runs. */
	pv_helper_stop(&reader->helper);

	/* Closes the file, if it was opened. */
	if (reader->file >= 0)
		(void)close(reader->file);

	/* Leaves no password in the memory given back. */
	explicit_bzero(reader->password, sizeof(reader->password));
	free(reader);
}

/*
 * Opens the file read-only and takes its length; returns 0 or an errno value.
 * Only a regular file small enough to be sent is a document.
 */
static int
reader_file(
	struct pv_reader *reader,
	const char *path)
{
	struct stat information;
	int failed;
	int fits;

	/* Opens without waiting, so that a FIFO or a device does not hold the caller. */
	reader->file = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
	if (reader->file < 0)
		return errno;

	/* Asks what was opened. */
	failed = fstat(reader->file, &information);
	if (failed != 0)
		return errno;

	/* A directory is named as one. */
	if (S_ISDIR(information.st_mode))
		return EISDIR;

	/* A FIFO or a device is never read. */
	if (!S_ISREG(information.st_mode))
		return PDF_EFORMAT;

	/* A file too large is refused before a helper is started for it. */
	reader->length = (uint64_t)information.st_size;
	fits = pdfp_file_fits(reader->length);
	if (!fits)
		return EFBIG;

	/* Succeeded: the file can be sent. */
	return 0;
}

/*
 * Starts a helper and has it open the reader's document.  Returns 0 with the
 * page count, or an errno value with no helper left running; EIO also for a
 * file that no longer has the length it was opened with.
 */
static int
reader_begin(
	struct pv_reader *reader,
	uint32_t *page_count,
	int *locked)
{
	struct pdfp_message reply;
	struct stat information;
	int failed;
	int error;

	/* A file rewritten since it was opened is not the document any more. */
	failed = fstat(reader->file, &information);
	if (failed != 0)
		return EIO;
	if ((uint64_t)information.st_size != reader->length)
		return EIO;

	/* Starts the helper. */
	error = pv_helper_start(&reader->helper, reader->cancel);
	if (error != 0)
		return error;

	/* Sends it the document and reads whether it opened. */
	error = pv_talk_open(&reader->helper, reader->file, reader->length, reader->password, &reply);

	/* Turns the answer, or what ended the conversation, into an errno value. */
	if (error == 0) {
		error = reader_status(reply.status, locked);
	} else if (error == EPIPE || error == ETIMEDOUT || error == EPROTO) {
		/* The document brought the helper down. */
		error = PDF_EFORMAT;
	}

	/* A helper that did not open the document is of no further use. */
	if (error != 0) {
		pv_helper_stop(&reader->helper);
		return error;
	}

	/* Succeeded: the helper holds the document. */
	*page_count = reply.page_count;
	return 0;
}

/* The errno value of the status a document opened with; sets locked for a password. */
static int
reader_status(
	uint32_t status,
	int *locked)
{
	/* Each status of the protocol. */
	switch (status) {
	case PDFP_OK:
		return 0;
	case PDFP_PASSWORD:
		*locked = 1;
		return PDF_EPASSWORD;
	case PDFP_NOMEM:
		return ENOMEM;
	case PDFP_UNSUPPORTED:
		return ENOTSUP;
	default:
		return PDF_EFORMAT;
	}
}

/*
 * Starts another helper for a document whose helper is gone.  Returns 0,
 * ECANCELED, or EIO with the document given up: another helper that does not
 * open it as the first did will not do so later either, and a document of
 * other pages is another file.
 */
static int
reader_restart(
	struct pv_reader *reader)
{
	uint32_t page_count;
	int locked;
	int error;

	/* Starts a helper and has it open the document again. */
	page_count = 0U;
	locked = 0;
	error = reader_begin(reader, &page_count, &locked);
	if (error == ECANCELED)
		return ECANCELED;

	/* The pages are the ones the first helper found. */
	if (error == 0 && page_count != reader->page_count) {
		pv_helper_stop(&reader->helper);
		error = EIO;
	}

	/* Gives the document up when it cannot be had again. */
	if (error != 0) {
		reader->dead = 1;
		return EIO;
	}

	/* Succeeded: the new helper holds the document. */
	return 0;
}

/*
 * Asks the helper one question about the open document and reads the answer,
 * starting a helper when none runs.  Returns 0 with the answer and its payload
 * (malloc'd, NULL: none, the caller's to free), ECANCELED, ENOMEM or EIO,
 * with no payload.
 */
static int
reader_exchange(
	struct pv_reader *reader,
	struct pdfp_message *request,
	struct pdfp_message *reply,
	unsigned char **payload)
{
	int retried;
	int error;

	/* No payload until an answer that says something has come. */
	*payload = NULL;

	/* Asks, and once more of a new helper when the one asked had ended. */
	retried = 0;
	for (;;) {
		/* A document given up is asked nothing more. */
		if (reader->dead != 0)
			return EIO;

		/* A helper that was stopped is replaced now. */
		if (reader->helper.child == NULL) {
			error = reader_restart(reader);
			if (error != 0)
				return error;
		}

		/* Each question has a number of its own, also one asked again. */
		reader->sequence++;
		request->sequence = reader->sequence;
		error = pv_talk_ask(&reader->helper, request, reader->page_count, PV_TALK_ASK_MS, reply, payload);
		if (error == 0)
			break;

		/* The conversation stopped half way for a reason that is not the helper's. */
		if (error == ECANCELED || error == ENOMEM) {
			pv_helper_stop(&reader->helper);
			return error;
		}

		/* The helper failed at the question (EPIPE, ETIMEDOUT or EPROTO). */
		reader_fail(reader);

		/* Only a helper that ended, and only once, is asked again: it may have used up its time. */
		if (error != EPIPE || retried != 0)
			return EIO;
		retried = 1;
	}

	/* An answer that says the question was done. */
	if (reply->status == PDFP_OK)
		return 0;

	/* A refusal leaves the helper running, and carries nothing of use. */
	free(*payload);
	*payload = NULL;
	if (reply->status == PDFP_NOMEM)
		return ENOMEM;
	return EIO;
}

/* Stops a helper that failed and counts it against the document. */
static void
reader_fail(
	struct pv_reader *reader)
{
	/* The next question starts another one. */
	pv_helper_stop(&reader->helper);

	/* A document that keeps failing its helpers is given up. */
	reader->failures++;
	if (reader->failures >= PV_READER_FAILURES_MAX)
		reader->dead = 1;
}

/*
 * Makes a page's text from a TEXT answer's payload of count characters.
 * Returns 0, ENOMEM, or EPROTO for a character that cannot be, with no text.
 */
static int
reader_text_make(
	const unsigned char *payload,
	uint32_t count,
	struct pdf_page_text **text)
{
	struct pdf_page_text *made;
	struct pdfp_character entry;
	size_t at;
	int valid;

	/* The text, without characters yet. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* Room for the characters; a page without text has none. */
	if (count != 0U) {
		made->characters = calloc(count, sizeof(made->characters[0]));
		if (made->characters == NULL) {
			pv_text_free(made);
			return ENOMEM;
		}
	}

	/* Each character, checked before it is used; one bad one spoils the answer. */
	for (at = 0U; at < count; at++) {
		pdfp_character_decode(payload + at * PDFP_CHARACTER_ENTRY, &entry);
		valid = pdfp_character_valid(&entry);
		if (!valid) {
			pv_text_free(made);
			return EPROTO;
		}
		reader_character(&entry, &made->characters[at]);
	}

	/* Succeeded: the caller holds the text. */
	made->count = count;
	*text = made;
	return 0;
}

/* Writes one character as libpdf gives it, with the box as its quad. */
static void
reader_character(
	const struct pdfp_character *entry,
	struct pdf_text_character *character)
{
	/* The code, and whether it ends a line. */
	character->character = entry->character;
	character->flags = 0U;
	if (entry->line_end != 0U)
		character->flags = PDF_TEXT_LINE_END;

	/* The corners: top left, top right, bottom right and bottom left, y downward. */
	character->quad[0] = entry->left;
	character->quad[1] = entry->top;
	character->quad[2] = entry->right;
	character->quad[3] = entry->top;
	character->quad[4] = entry->right;
	character->quad[5] = entry->bottom;
	character->quad[6] = entry->left;
	character->quad[7] = entry->bottom;
}
