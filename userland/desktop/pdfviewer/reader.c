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
static int reader_begin(struct pv_reader *reader, int *locked);
static int reader_status(uint32_t status, int *locked);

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
	error = reader_begin(made, locked);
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
 * page count, or an errno value with no helper left running.
 */
static int
reader_begin(
	struct pv_reader *reader,
	int *locked)
{
	struct pdfp_message reply;
	int error;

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
	reader->page_count = reply.page_count;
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
