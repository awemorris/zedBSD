/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The words of an event's HTML body (notes.c), and whether the body holds
 * decoration that plain text would lose.  Neither the network nor a file is
 * used here.
 */

#ifndef CALENDARSYNC_NOTES_H
#define CALENDARSYNC_NOTES_H

#include <stddef.h>

/* The words of an HTML body.  rich: writing plain text back would lose something. */
int cs_notes_from_html(const char *html, size_t length, char **text, int *rich);	/* ENOMEM; the text is the caller's, "" for none */

#endif
