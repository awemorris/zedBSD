/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reading and writing the URL of a server (target.h).  Reading takes the URL
 * apart first and decodes each part on its own, so that an encoded "/" can
 * never become a separator.
 */

#include "userland/desktop/remotefiles/target.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* The characters a URL carries as they are, beside letters and digits. */
#define TARGET_PLAIN		"-._~"
/* The extra ones a user name or a domain may carry: not ':' (a password), ';' (a domain) or '@'. */
#define TARGET_USER		"!$&'()*+,="
/* The extra ones a part of a path may carry. */
#define TARGET_SEGMENT		"!$&'()*+,;=:@"
/* The extra ones a whole path may carry. */
#define TARGET_PATH		"!$&'()*+,;=:@/"

/*
 * A URL that is being written into a buffer of the caller.  Once something
 * does not fit, overflow stays set and nothing more is added.
 */
struct target_writer {
	char *out;
	size_t size;
	size_t used;
	int overflow;
};

static int target_scheme(const char *url, struct rf_place *place, const char **rest);
static int target_authority(const char *authority, size_t length, struct rf_place *place);
static int target_userinfo(const char *userinfo, size_t length, struct rf_place *place);
static int target_host(const char *hostport, size_t length, struct rf_place *place);
static int target_port(const char *digits, size_t length, unsigned *port);
static int target_path(const char *path, struct rf_place *place);
static int target_decode(const char *text, size_t length, char *out, size_t size);
static int target_hex(char digit);
static int target_append(char *folder, size_t size, size_t *used, const char *segment);
static void target_put(struct target_writer *writer, const char *text);
static void target_put_encoded(struct target_writer *writer, const char *text, const char *extra);
static int target_is_plain(unsigned char byte, const char *extra);

/*
 * Takes the URL of a server apart.
 */
int
rf_place_read(
	const char *url,
	struct rf_place *place)
{
	int error;
	const char *rest;
	size_t authority_length;

	/* Starts from a place with nothing in it. */
	memset(place, 0, sizeof(*place));

	/* The scheme names the protocol. */
	error = target_scheme(url, place, &rest);
	if (error != 0)
		return error;

	/* The authority ends at the first "/". */
	authority_length = strcspn(rest, "/");
	error = target_authority(rest, authority_length, place);
	if (error != 0)
		return error;

	/* What follows is the folder, and for SMB the share first. */
	error = target_path(rest + authority_length, place);
	if (error != 0)
		return error;

	/* Succeeded: place holds every part. */
	return 0;
}

/*
 * Writes the URL of a place, without any password.
 */
int
rf_place_write(
	const struct rf_place *place,
	char *url,
	size_t size)
{
	struct target_writer writer;
	int sftp;
	const char *colon;
	char number[16];

	/* Starts with an empty URL. */
	writer.out = url;
	writer.size = size;
	writer.used = 0;
	writer.overflow = 0;
	if (size != 0)
		url[0] = '\0';

	/* The scheme. */
	target_put(&writer, place->scheme);
	target_put(&writer, "://");

	/* The domain and the user, when there is one of them. */
	if (place->domain[0] != '\0') {
		target_put_encoded(&writer, place->domain, TARGET_USER);
		target_put(&writer, ";");
	}

	/* An empty user still needs its "@" after a domain. */
	if (place->user[0] != '\0' || place->domain[0] != '\0') {
		target_put_encoded(&writer, place->user, TARGET_USER);
		target_put(&writer, "@");
	}

	/* The host, in brackets when it is an IPv6 address. */
	colon = strchr(place->host, ':');
	if (colon != NULL) {
		target_put(&writer, "[");
		target_put_encoded(&writer, place->host, ":");
		target_put(&writer, "]");
	} else {
		target_put_encoded(&writer, place->host, "");
	}

	/* The port, when it is not the usual one. */
	if (place->port != 0) {
		(void)snprintf(number, sizeof(number), ":%u", place->port);
		target_put(&writer, number);
	}

	/* The path: the folder itself for SFTP, the share and then the folder for SMB. */
	sftp = strcmp(place->scheme, "sftp");
	if (sftp == 0) {
		/* No folder means no path at all. */
		if (place->folder[0] != '\0') {
			if (place->folder[0] != '/')
				target_put(&writer, "/");
			target_put_encoded(&writer, place->folder, TARGET_PATH);
		}
	} else if (place->place[0] != '\0') {
		target_put(&writer, "/");
		target_put_encoded(&writer, place->place, TARGET_SEGMENT);

		/* A folder in the share follows it. */
		if (place->folder[0] != '\0') {
			target_put(&writer, "/");
			target_put_encoded(&writer, place->folder, TARGET_PATH);
		}
	}

	/* Refuses to give part of a URL. */
	if (writer.overflow != 0) {
		/* Leaves an empty string, not a cut-off URL. */
		if (size != 0)
			url[0] = '\0';
		return ENAMETOOLONG;
	}

	/* Succeeded: url holds the whole URL. */
	return 0;
}

/*
 * Fills the target a backend is opened with from a place.
 *
 * The texts point into place, which must outlive the target.
 */
void
rf_place_target(
	const struct rf_place *place,
	const char *key_file,
	struct rf_target *target)
{
	/* Points at each part of the place. */
	target->host = place->host;
	target->port = place->port;
	target->user = place->user;
	target->domain = place->domain;
	target->place = place->place;
	target->folder = place->folder;
	target->guest = 0;

	/* The key file is not part of a URL. */
	target->key_file = key_file;
	if (key_file == NULL)
		target->key_file = "";
}

/* Reads "sftp://" or "smb://" and gives what follows it. */
static int
target_scheme(
	const char *url,
	struct rf_place *place,
	const char **rest)
{
	size_t length;
	size_t index;
	char byte;
	int sftp;
	int smb;

	/* The scheme runs to the first ":". */
	length = strcspn(url, ":");
	if (url[length] != ':' || length >= sizeof(place->scheme))
		return EINVAL;

	/* Schemes are compared without case, and kept in lower case. */
	for (index = 0; index < length; index++) {
		/* Writes the letter in lower case. */
		byte = url[index];
		if (byte >= 'A' && byte <= 'Z')
			byte = (char)(byte - 'A' + 'a');
		place->scheme[index] = byte;
	}

	/* Only the protocols there are. */
	sftp = strcmp(place->scheme, "sftp");
	smb = strcmp(place->scheme, "smb");
	if (sftp != 0 && smb != 0)
		return EINVAL;

	/* "//" begins the authority. */
	if (url[length + 1] != '/' || url[length + 2] != '/')
		return EINVAL;

	*rest = url + length + 3;

	/* Succeeded: the scheme is known. */
	return 0;
}

/* Takes apart "[userinfo@]host[:port]". */
static int
target_authority(
	const char *authority,
	size_t length,
	struct rf_place *place)
{
	size_t at;
	size_t index;
	int error;

	/* The user information ends at the last "@", so that a user name may hold one. */
	at = length;
	for (index = 0; index < length; index++) {
		/* Remembers the last "@" seen. */
		if (authority[index] == '@')
			at = index;
	}

	/* The user information, when there is one. */
	index = 0;
	if (at != length) {
		error = target_userinfo(authority, at, place);
		if (error != 0)
			return error;
		index = at + 1;
	}

	/* The host and the port. */
	error = target_host(authority + index, length - index, place);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Reads "[domain;]user", refusing a password. */
static int
target_userinfo(
	const char *userinfo,
	size_t length,
	struct rf_place *place)
{
	const char *colon;
	const char *semicolon;
	int smb;
	size_t domain_length;
	int error;

	/* A ":" begins a password, which is never taken from a URL. */
	colon = memchr(userinfo, ':', length);
	if (colon != NULL)
		return EINVAL;

	/* Only SMB has a domain, written before ";". */
	semicolon = NULL;
	smb = strcmp(place->scheme, "smb");
	if (smb == 0)
		semicolon = memchr(userinfo, ';', length);

	/* The domain is what stands before ";". */
	if (semicolon != NULL) {
		domain_length = (size_t)(semicolon - userinfo);
		error = target_decode(userinfo, domain_length, place->domain, sizeof(place->domain));
		if (error != 0)
			return error;

		/* The user name follows the ";". */
		userinfo = semicolon + 1;
		length -= domain_length + 1;
	}

	/* The user name is what is left. */
	error = target_decode(userinfo, length, place->user, sizeof(place->user));
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Reads "host[:port]", the host in brackets when it is an IPv6 address. */
static int
target_host(
	const char *hostport,
	size_t length,
	struct rf_place *place)
{
	const char *bracket;
	const char *colon;
	const char *second;
	const char *host;
	const char *port;
	const char *found;
	size_t host_length;
	size_t after;
	size_t index;
	unsigned char byte;
	int bracketed;
	int error;

	/* Splits the host from the port. */
	bracketed = 0;
	port = NULL;
	host = hostport;
	host_length = length;
	if (length != 0 && hostport[0] == '[') {
		bracket = memchr(hostport, ']', length);
		if (bracket == NULL)
			return EINVAL;

		/* What stands between the brackets is the host. */
		bracketed = 1;
		host = hostport + 1;
		host_length = (size_t)(bracket - host);

		/* After "]" only a port may follow. */
		after = (size_t)(bracket - hostport) + 1;
		if (after != length) {
			/* Anything else after "]" is not a port. */
			if (hostport[after] != ':')
				return EINVAL;
			port = hostport + after + 1;
		}
	} else {
		/* A ":" separates the host from the port. */
		colon = memchr(hostport, ':', length);
		if (colon != NULL) {
			host_length = (size_t)(colon - hostport);
			port = colon + 1;

			/* A second ":" is an IPv6 address without its brackets. */
			second = memchr(port, ':', length - host_length - 1);
			if (second != NULL)
				return EINVAL;
		}
	}

	/* The host is decoded before it is looked at. */
	error = target_decode(host, host_length, place->host, sizeof(place->host));
	if (error != 0)
		return error;
	if (place->host[0] == '\0')
		return EINVAL;

	/* A host holds no space, control character or character of the URL's own. */
	for (index = 0; place->host[index] != '\0'; index++) {
		/* No space or control character. */
		byte = (unsigned char)place->host[index];
		if (byte <= 0x20U || byte == 0x7fU)
			return EINVAL;
		found = strchr("/@?#[]", byte);
		if (found != NULL)
			return EINVAL;

		/* A ":" outside brackets would have ended the host. */
		if (byte == ':' && bracketed == 0)
			return EINVAL;
	}

	/* An address in brackets is IPv6, which has ":" in it. */
	if (bracketed != 0) {
		/* A name in brackets is not an address. */
		found = strchr(place->host, ':');
		if (found == NULL)
			return EINVAL;
	}

	/* The port, when one is written. */
	if (port != NULL) {
		error = target_port(port, (size_t)(hostport + length - port), &place->port);
		if (error != 0)
			return error;
	}

	/* Succeeded. */
	return 0;
}

/* Reads a port from 1 to 65535. */
static int
target_port(
	const char *digits,
	size_t length,
	unsigned *port)
{
	unsigned number;
	size_t index;

	/* ":" without digits is not a port. */
	if (length == 0)
		return EINVAL;

	/* Adds up the digits, stopping as soon as the number is too large. */
	number = 0;
	for (index = 0; index < length; index++) {
		/* Only digits. */
		if (digits[index] < '0' || digits[index] > '9')
			return EINVAL;

		/* A port is at most 65535. */
		number = number * 10U + (unsigned)(digits[index] - '0');
		if (number > 65535U)
			return EINVAL;
	}

	/* Port 0 is no port. */
	if (number == 0)
		return EINVAL;

	*port = number;

	/* Succeeded. */
	return 0;
}

/*
 * Reads the path.  The empty parts of doubled or trailing "/" are dropped.
 * SFTP keeps the folder absolute, "" when there is no path at all; SMB takes
 * the first part as the share and the rest, relative to it, as the folder.
 */
static int
target_path(
	const char *path,
	struct rf_place *place)
{
	char segment[1024];
	const char *at;
	const char *slash;
	size_t length;
	size_t used;
	size_t share_length;
	int sftp;
	int share_taken;
	int error;

	/* The two protocols read the path differently. */
	sftp = strcmp(place->scheme, "sftp");

	/* A path of SFTP is absolute, so it starts with "/" even when there are no parts. */
	used = 0;
	if (sftp == 0 && path[0] == '/') {
		place->folder[0] = '/';
		place->folder[1] = '\0';
		used = 1;
	}

	/* Takes the parts one by one. */
	share_taken = 0;
	at = path;
	while (*at != '\0') {
		/* Decodes this part; empty ones are skipped. */
		length = strcspn(at, "/");
		if (length != 0) {
			error = target_decode(at, length, segment, sizeof(segment));
			if (error != 0)
				return error;

			/* A "/" that was encoded cannot be part of a name. */
			slash = strchr(segment, '/');
			if (slash != NULL)
				return EINVAL;

			/* The first part of SMB is the share, the rest the folder. */
			if (sftp != 0 && share_taken == 0) {
				share_length = strlen(segment);
				if (share_length >= sizeof(place->place))
					return ENAMETOOLONG;
				memcpy(place->place, segment, share_length + 1);
				share_taken = 1;
			} else {
				error = target_append(place->folder, sizeof(place->folder), &used, segment);
				if (error != 0)
					return error;
			}
		}

		/* Moves past the part. */
		at += length;

		/* Steps over the "/" that ended the part. */
		if (*at == '/')
			at++;
	}

	/* Succeeded. */
	return 0;
}

/* Decodes "%XX" in one part; a NUL or a broken escape is refused. */
static int
target_decode(
	const char *text,
	size_t length,
	char *out,
	size_t size)
{
	size_t at;
	size_t used;
	int high;
	int low;
	char byte;

	/* Nothing is written yet. */
	used = 0;
	at = 0;

	/* One byte of the decoded text at a time. */
	while (at < length) {
		byte = text[at];
		at++;

		/* An escape is "%" and two hexadecimal digits. */
		if (byte == '%') {
			if (length - at < 2)
				return EINVAL;
			high = target_hex(text[at]);
			low = target_hex(text[at + 1]);
			if (high < 0 || low < 0)
				return EINVAL;
			byte = (char)((high << 4) | low);
			at += 2;

			/* A NUL would cut the part short. */
			if (byte == '\0')
				return EINVAL;
		}

		/* Keeps room for the NUL. */
		if (used + 1 >= size)
			return ENAMETOOLONG;
		out[used] = byte;
		used++;
	}

	/* Ends the decoded text. */
	out[used] = '\0';

	/* Succeeded: out holds the decoded part. */
	return 0;
}

/* Gives the value of a hexadecimal digit, -1 when it is not one. */
static int
target_hex(
	char digit)
{
	/* A decimal digit. */
	if (digit >= '0' && digit <= '9')
		return digit - '0';

	/* A small letter. */
	if (digit >= 'a' && digit <= 'f')
		return digit - 'a' + 10;

	/* A capital letter. */
	if (digit >= 'A' && digit <= 'F')
		return digit - 'A' + 10;

	/* Not a digit of base sixteen. */
	return -1;
}

/* Adds one part to the folder, with a "/" between parts. */
static int
target_append(
	char *folder,
	size_t size,
	size_t *used,
	const char *segment)
{
	size_t length;
	size_t separator;

	/* No "/" at the start of a relative folder or after the root. */
	separator = 0;
	if (*used != 0 && folder[*used - 1] != '/')
		separator = 1;

	/* The part must fit after what is there. */
	length = strlen(segment);
	if (*used + separator + length >= size)
		return ENAMETOOLONG;

	/* Puts the "/" in front. */
	if (separator != 0) {
		folder[*used] = '/';
		(*used)++;
	}

	/* Copies it with its NUL. */
	memcpy(folder + *used, segment, length + 1);
	*used += length;

	/* Succeeded. */
	return 0;
}

/* Adds text as it is. */
static void
target_put(
	struct target_writer *writer,
	const char *text)
{
	size_t length;

	/* Nothing more is added once something did not fit. */
	if (writer->overflow != 0)
		return;

	/* The text must fit with its NUL. */
	length = strlen(text);
	if (writer->used + length >= writer->size) {
		writer->overflow = 1;
		return;
	}

	/* Copies it. */
	memcpy(writer->out + writer->used, text, length + 1);
	writer->used += length;
}

/* Adds text, writing every byte that is not plain or in extra as "%XX". */
static void
target_put_encoded(
	struct target_writer *writer,
	const char *text,
	const char *extra)
{
	size_t index;
	unsigned char byte;
	int plain;
	char piece[4];

	/* One byte at a time. */
	for (index = 0; text[index] != '\0'; index++) {
		byte = (unsigned char)text[index];

		/* A plain byte goes as it is, any other as "%XX". */
		plain = target_is_plain(byte, extra);
		if (plain != 0) {
			piece[0] = (char)byte;
			piece[1] = '\0';
		} else {
			(void)snprintf(piece, sizeof(piece), "%%%02X", byte);
		}

		/* Writes the byte or its escape. */
		target_put(writer, piece);
	}
}

/* Tells whether a byte may stand in a URL as it is. */
static int
target_is_plain(
	unsigned char byte,
	const char *extra)
{
	const char *found;

	/* Letters and digits. */
	if (byte >= 'a' && byte <= 'z')
		return 1;
	if (byte >= 'A' && byte <= 'Z')
		return 1;
	if (byte >= '0' && byte <= '9')
		return 1;

	/* The marks every part may carry, then the ones of this part. */
	found = strchr(TARGET_PLAIN, byte);
	if (found != NULL && byte != '\0')
		return 1;
	found = strchr(extra, byte);
	if (found != NULL && byte != '\0')
		return 1;

	/* Everything else is escaped. */
	return 0;
}
