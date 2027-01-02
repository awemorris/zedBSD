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
#include <stdint.h>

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

/*
 * Draws the part of a page whose top left is (left, top) in the page's
 * pixels at scale (pixels a point) on white into pixels (width by height,
 * 0xffRRGGBB, no padding).  flags receives the PDF_DISPLAY_* of the page.
 * EINVAL also for a scale the helper does not draw at, and for an area
 * without pixels or past what an int holds.  On a failure part of pixels
 * may have been written.
 */
int pv_reader_draw(struct pv_reader *reader, size_t index, double scale, int left, int top, int width, int height, uint32_t *pixels, unsigned *flags);

/*
 * Reads the table of contents (NULL: none) and how the document asks to be
 * shown (PDF_PAGE_MODE_*).  The outline is the caller's to free with
 * pv_outline_free().  On a failure it is NULL and mode is
 * PDF_PAGE_MODE_NONE.
 */
int pv_reader_outline(struct pv_reader *reader, struct pdf_document_outline **outline, unsigned *mode);

/* Frees a table of contents; NULL does nothing. */
void pv_outline_free(struct pdf_document_outline *outline);

/*
 * Finds the image at a point of a page (points from its top left); found is 0
 * when there is none, and quad, the image's corners, is then left as it was.
 */
int pv_reader_image(struct pv_reader *reader, size_t index, double x, double y, double quad[8], int *found);

/* 1 when the document has been given up, 0 otherwise. */
int pv_reader_dead(const struct pv_reader *reader);

/* Ends the helper, closes the file and frees the reader; NULL does nothing. */
void pv_reader_close(struct pv_reader *reader);

#endif
