/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Small parts of a URL (link.c): text made fit to stand in one, and whether a
 * link a service gave stays on the server it came from.  Neither the network
 * nor a file is used here.
 */

#ifndef LIBONLINE_LINK_H
#define LIBONLINE_LINK_H

#include <stddef.h>

int ol_link_encode(const char *text, char *encoded, size_t room);	/* all but A-Z a-z 0-9 - . _ ~ as %XX; EMSGSIZE */
int ol_link_same_server(const char *link, const char *base);		/* 1: the same scheme, host and port, and fit to be asked */

#endif
