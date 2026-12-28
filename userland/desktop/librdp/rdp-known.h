/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The text of a file of remembered RDP server certificates.  One line is one
 * server:
 *
 *   host:port sha256:<64 small hexadecimal digits>
 *
 * with blanks and a comment starting with '#' allowed after it.  A host
 * holding a colon (an IPv6 address) is in brackets: [::1]:3389.  Hosts are
 * compared without regard to the case of ASCII letters.  Lines that are not of
 * this form are left as they are and never used.
 *
 * These functions only read and rewrite the text: the file is the caller's.
 */

#ifndef RDP_KNOWN_H
#define RDP_KNOWN_H

#include <stddef.h>
#include <stdint.h>

/* The room of a fingerprint: 64 small hexadecimal digits and the NUL. */
#define RDP_KNOWN_FINGERPRINT	65U

/* The longest text read or written. */
#define RDP_KNOWN_FILE_MAX	(1024U * 1024U)

/*
 * Finds the fingerprint of a server in the text: the first usable line for the
 * host and port.  Returns 0 with the fingerprint, or "" when the server is not
 * in the text; EINVAL for a host that cannot be named, a port of 0 or a
 * fingerprint room under RDP_KNOWN_FINGERPRINT; EFBIG for a text over
 * RDP_KNOWN_FILE_MAX.
 */
int rdp_known_find(const char *text, size_t size, const char *host, uint16_t port,
		   char *fingerprint, size_t fingerprint_size);

/*
 * Makes the text with the server's line put in or replaced: the first usable
 * line for it is replaced, its other usable lines are dropped, every other
 * byte stays; without one, a line is added at the end.  *out is from malloc,
 * NUL-terminated, and *out_size its length without the NUL.  Returns 0,
 * EINVAL, EFBIG or ENOMEM.
 */
int rdp_known_set(const char *text, size_t size, const char *host, uint16_t port,
		  const char *fingerprint, char **out, size_t *out_size);

/*
 * The number, from 1, of the line rdp_known_find takes, or 0 when there is
 * none or the arguments are refused.
 */
unsigned rdp_known_line(const char *text, size_t size, const char *host, uint16_t port);

#endif
