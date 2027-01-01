/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * One document read by a helper.  Every call waits for the helper, so the
 * window's thread never makes one: a worker's thread does.
 */

#ifndef KEILAND_PDFVIEWER_READER_H
#define KEILAND_PDFVIEWER_READER_H

#include <pdf.h>
#include <stddef.h>

/* The times a document's helper may fail before the document is given up. */
#define PV_READER_FAILURES_MAX	8U

/*
 * The open document of one file: the file, the helper that reads it and what
 * is needed to start another one.  It lives from a successful open to its
 * close, in the one thread that makes both.
 */
struct pv_reader;

/*
 * Opens a PDF file with a password (NULL: none) in a helper of its own.  The
 * file is read here and sent to the helper, and nothing of it is looked at.
 * cancel is the word another thread sets to 1 when the document is no longer
 * wanted; it has to outlive the reader.
 *
 * Returns 0 with the reader, or an errno value with *reader NULL: what opening
 * the file gave (ENOENT, EACCES), EISDIR, EFBIG, PDF_EPASSWORD (with *locked
 * 1: a password is needed, or the one given is wrong), PDF_EFORMAT (not a
 * PDF, a damaged one, or one the helper could not get through), ENOMEM,
 * ENOTSUP, EINVAL (no pages), ECHILD (no helper can be started), ECANCELED or
 * EIO.  PDF_EPASSWORD and EACCES are one value: only *locked tells them apart.
 */
int pv_reader_open(const char *path, const char *password, int *cancel, struct pv_reader **reader, int *locked);

/* The number of pages of the document, more than 0. */
size_t pv_reader_page_count(const struct pv_reader *reader);

/*
 * The questions about an open document.  A helper that ended or failed is
 * replaced by the next question, until PV_READER_FAILURES_MAX of them have
 * failed or another one does not open the document as the first did; the
 * document is then dead and every question is EIO.
 *
 * Each returns 0, ECANCELED, ENOMEM, or EIO for what the helper could not
 * tell (it failed at it, or refused); the next question may still be asked.
 * EINVAL is for pages the document does not have.
 */

/*
 * The sizes of count pages from first, in points: width in sides[2 * i] and
 * height in sides[2 * i + 1], both 0 for a page whose size cannot be read.
 * On a failure part of sides may have been written.
 */
int pv_reader_sizes(struct pv_reader *reader, size_t first, size_t count, float *sides);

/*
 * The characters of one page, in the form libpdf gives them, except that a
 * character's quad is its box.  A page without text gives a text of count 0.
 * *text is NULL on a failure, and otherwise the caller's to free with
 * pv_text_free().
 */
int pv_reader_text(struct pv_reader *reader, size_t index, struct pdf_page_text **text);

/* Frees a page's text; NULL does nothing. */
void pv_text_free(struct pdf_page_text *text);

/* 1 when the document has been given up, 0 otherwise. */
int pv_reader_dead(const struct pv_reader *reader);

/* Ends the helper, closes the file and frees the reader; NULL does nothing. */
void pv_reader_close(struct pv_reader *reader);

#endif
