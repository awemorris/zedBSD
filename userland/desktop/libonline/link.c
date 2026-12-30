/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Small parts of a URL (link.h).
 *
 * A link from a service is followed with the account's credential only when it
 * names the same scheme, host and port, byte for byte, as the base the service
 * was asked at.
 */

#include "userland/desktop/libonline/link.h"

#include <errno.h>
#include <string.h>

/* The longest link that is asked. */
#define LINK_MAX	(16U * 1024U)

static int link_unreserved(unsigned char byte);
static size_t link_server_length(const char *base);

/*
 * Writes text with every byte that is not unreserved as %XX.
 */
int
ol_link_encode(
	const char *text,
	char *encoded,
	size_t room)
{
	static const char digits[] = "0123456789ABCDEF";
	size_t used;
	size_t index;
	size_t need;
	unsigned char byte;
	int plain;

	/* Refuses missing arguments and no room for the end. */
	if (text == NULL || encoded == NULL)
		return EINVAL;
	if (room == 0U)
		return EMSGSIZE;

	/* Copies or escapes one byte at a time, keeping room for the end. */
	used = 0U;
	for (index = 0U; text[index] != '\0'; index++) {
		byte = (unsigned char)text[index];
		plain = link_unreserved(byte);
		need = 3U;
		if (plain != 0)
			need = 1U;
		if (need >= room - used) {
			encoded[0] = '\0';
			return EMSGSIZE;
		}

		/* The byte itself, or its two hexadecimal digits. */
		if (plain != 0) {
			encoded[used] = (char)byte;
			used++;
		} else {
			encoded[used] = '%';
			encoded[used + 1U] = digits[byte >> 4];
			encoded[used + 2U] = digits[byte & 15U];
			used += 3U;
		}
	}
	encoded[used] = '\0';

	/* Succeeded: the text is written. */
	return 0;
}

/*
 * Tells whether a link stays on the server of base and may be asked.
 *
 * The link must begin with base's scheme://host[:port], go on with '/' or '?',
 * be at most 16 KiB and hold no control, space or byte from 0x7F up.
 */
int
ol_link_same_server(
	const char *link,
	const char *base)
{
	size_t prefix;
	size_t length;
	size_t index;
	unsigned char byte;
	int differs;

	/* Refuses missing arguments and a base that names no host. */
	if (link == NULL || base == NULL)
		return 0;
	prefix = link_server_length(base);
	if (prefix == 0U)
		return 0;

	/* The server must be the same bytes, and a path or a query must follow. */
	differs = strncmp(link, base, prefix);
	if (differs != 0)
		return 0;
	if (link[prefix] != '/' && link[prefix] != '?')
		return 0;

	/* The whole link must be short and plain enough to be sent. */
	length = strlen(link);
	if (length > LINK_MAX)
		return 0;
	for (index = 0U; index < length; index++) {
		byte = (unsigned char)link[index];
		if (byte <= 0x20U || byte >= 0x7fU)
			return 0;
	}

	/* Succeeded: the link stays on the server. */
	return 1;
}

/* Tells whether a byte stands in a URL as itself. */
static int
link_unreserved(
	unsigned char byte)
{
	/* Letters and digits. */
	if (byte >= 'A' && byte <= 'Z')
		return 1;
	if (byte >= 'a' && byte <= 'z')
		return 1;
	if (byte >= '0' && byte <= '9')
		return 1;

	/* The four marks. */
	if (byte == '-' || byte == '.' || byte == '_' || byte == '~')
		return 1;

	/* Everything else is escaped. */
	return 0;
}

/* Gives the length of scheme://host[:port] at the start of base, or 0 when there is no host. */
static size_t
link_server_length(
	const char *base)
{
	const char *host;
	size_t length;

	/* Finds where the host begins. */
	host = strstr(base, "://");
	if (host == NULL || host == base)
		return 0U;
	host += 3;

	/* The host and port end at the path, the query or the fragment. */
	length = strcspn(host, "/?#");
	if (length == 0U)
		return 0U;

	/* Succeeded: the length up to the end of the port. */
	return (size_t)(host - base) + length;
}
