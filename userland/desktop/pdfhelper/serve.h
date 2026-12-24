/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The parts of the PDF helper (keiland-pdf): the conversation with the
 * program that started it (serve.c), the fonts it carries (fonts.c) and
 * the system's confinement (zedbsd/confine.c, linux/confine.c).
 */

#ifndef KEILAND_PDF_SERVE_H
#define KEILAND_PDF_SERVE_H

/*
 * Answers the requests read from request_fd on reply_fd until the requests
 * end, drawing tiles into the shared file slot_fd (protocol.h).  The
 * process must be confined already.  Returns the helper's exit status
 * (PDFP_EXIT_*); nothing is left allocated.
 */
int pdfh_serve(int request_fd, int reply_fd, int slot_fd);

/*
 * Gives libpdf the fonts carried in the program.  Returns 0, or the first
 * errno value libpdf reported (a document then draws without that font).
 */
int pdfh_fonts_register(void);

/*
 * Enters the system's confinement, before a byte of a request is read.
 * parent is the argument that names the process that started the helper
 * (its number; the Linux build checks it, zedBSD's needs none).  Returns 0,
 * EINVAL for a missing or malformed parent, or another errno value when
 * the confinement cannot be had (the helper then ends).
 */
int pdfh_confine(const char *parent);

#endif
