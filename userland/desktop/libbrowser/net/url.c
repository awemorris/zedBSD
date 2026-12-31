/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * URLs: the WHATWG URL Standard's basic URL parser (without a state
 * override, which the URL setters need later), its serializer, the parts
 * the URL interface reports, and the conversions between file: URLs and
 * paths.
 *
 * The parser runs over the input's UTF-8 bytes: every state tests ASCII
 * characters, and a byte of a non-ASCII character is percent-encoded in
 * every set the parser uses, as its code point's UTF-8 is.  Hosts go to
 * host.c, which decodes them.
 */

#include "net/net.h"
#include "base/browser-agent.h"
#include "base/os-file.h"
#include "base/os-system.h"
#include "base/thread.h"

#include <browser/browser.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The end of the input, as the parser's current character. */
#define URL_EOF			(-1)

/* The percent-encode sets (the WHATWG URL Standard's). */
#define URL_SET_C0		0
#define URL_SET_FRAGMENT	1
#define URL_SET_QUERY		2
#define URL_SET_SPECIAL_QUERY	3
#define URL_SET_PATH		4
#define URL_SET_USERINFO	5

/*
 * The states of the basic URL parser.
 */
enum url_state {
	URL_SCHEME_START,
	URL_SCHEME,
	URL_NO_SCHEME,
	URL_SPECIAL_RELATIVE_OR_AUTHORITY,
	URL_PATH_OR_AUTHORITY,
	URL_RELATIVE,
	URL_RELATIVE_SLASH,
	URL_SPECIAL_AUTHORITY_SLASHES,
	URL_SPECIAL_AUTHORITY_IGNORE_SLASHES,
	URL_AUTHORITY,
	URL_HOST,
	URL_PORT,
	URL_FILE,
	URL_FILE_SLASH,
	URL_FILE_HOST,
	URL_PATH_START,
	URL_PATH,
	URL_OPAQUE_PATH,
	URL_QUERY,
	URL_FRAGMENT
};

/*
 * A URL while it is parsed: each part growing in a buffer, the path as a
 * list of segments (malloc'd strings) unless it is opaque, and whether
 * the host, the query and the fragment are there at all.
 */
struct url_parts {
	struct wb_buffer scheme;
	struct wb_buffer username;
	struct wb_buffer password;
	struct wb_buffer host;
	int has_host;
	int port;
	struct wb_vector segments;
	struct wb_buffer opaque;
	int opaque_path;
	struct wb_buffer query;
	int has_query;
	struct wb_buffer fragment;
	int has_fragment;
};

/*
 * The parser: the cleaned input, where it stands, the state, the buffer
 * of the state that gathers, its flags, the base, and the URL being made.
 */
struct url_parser {
	const char *input;
	size_t length;
	long pointer;
	int state;
	struct wb_buffer buffer;
	int at_sign_seen;
	int inside_brackets;
	int password_token_seen;
	const struct net_url *base;
	struct url_parts url;
};

/*
 * A special scheme and its default port (-1 for none).
 */
struct url_special {
	const char *scheme;
	int port;
};

/*
 * The special schemes.  The table is constant for the life of the program
 * and ends with NULL.
 */
static const struct url_special url_specials[] = {
	{ "ftp", 21 },
	{ "file", -1 },
	{ "http", 80 },
	{ "https", 443 },
	{ "ws", 80 },
	{ "wss", 443 },
	{ NULL, 0 }
};

/* The User-Agent, made once from the system's part. */
static struct wb_once url_agent_once = WB_ONCE_INIT;
static char url_agent[256];

/* The greasy brand's name (net_agent_brands), made once: any thread may ask for the brands. */
static struct wb_once url_grease_once = WB_ONCE_INIT;
static char url_grease_name[16];

/*
 * The user's language: what the program gave (as a normalized tag), whether
 * the engine has read its language, and the lists made from it once.  The
 * lock covers the first two.
 */
static struct wb_static_mutex url_language_lock = WB_STATIC_MUTEX_INIT;
static char url_language_given[NET_LANGUAGE_TAG_MAX + 1U];
static int url_language_is_given;
static int url_language_is_read;
static struct wb_once url_language_once = WB_ONCE_INIT;
static char url_language_tags[NET_LANGUAGES_MAX][NET_LANGUAGE_TAG_MAX + 1U];
static const char *url_language_pointers[NET_LANGUAGES_MAX];
static size_t url_language_count;
static char url_language_header[17U + NET_LANGUAGES_MAX * (NET_LANGUAGE_TAG_MAX + 7U) + 3U];

static void url_parts_init(struct url_parts *parts);
static void url_agent_make(void *argument);
static void url_grease_make(void *argument);
static void url_language_make(void *argument);
static void url_parts_release(struct url_parts *parts);
static int url_clean(const char *input, size_t length, struct wb_buffer *cleaned);
static int url_step(struct url_parser *parser, int c);
static int url_scheme_start(struct url_parser *parser, int c);
static int url_scheme(struct url_parser *parser, int c);
static int url_scheme_done(struct url_parser *parser);
static int url_no_scheme(struct url_parser *parser, int c);
static int url_relative(struct url_parser *parser, int c);
static int url_relative_slash(struct url_parser *parser, int c);
static int url_authority(struct url_parser *parser, int c);
static int url_credentials(struct url_parser *parser);
static int url_host(struct url_parser *parser, int c);
static int url_port(struct url_parser *parser, int c);
static int url_file(struct url_parser *parser, int c);
static int url_file_slash(struct url_parser *parser, int c);
static int url_file_host(struct url_parser *parser, int c);
static int url_path_start(struct url_parser *parser, int c);
static int url_path(struct url_parser *parser, int c);
static int url_opaque_plain(int c);
static int url_opaque_path(struct url_parser *parser, int c);
static int url_query(struct url_parser *parser, int c);
static void url_begin_query(struct url_parser *parser);
static void url_begin_fragment(struct url_parser *parser);
static int url_ends_segment(const struct url_parser *parser, int c);
static int url_char(const struct url_parser *parser, long at);
static int url_special_scheme(const char *scheme);
static int url_is_special(const struct url_parser *parser);
static int url_scheme_is(const struct url_parser *parser, const char *scheme);
static int url_in_set(int c, int set);
static int url_encode(struct wb_buffer *out, int c, int set);
static int url_copy_base(struct url_parser *parser, int path, int query);
static int url_push_segment(struct url_parts *parts, const char *text, size_t length);
static void url_clear_path(struct url_parts *parts);
static void url_shorten_path(struct url_parts *parts);
static int url_is_drive_letter(const char *text, size_t length, int normalized);
static int url_starts_with_drive_letter(const struct url_parser *parser, long at);
static int url_dot_segment(const struct wb_buffer *buffer, int dots);
static int url_parse_host(struct url_parser *parser);
static int url_finish(struct url_parts *parts, struct net_url *url);
static char *url_strdup(const struct wb_buffer *buffer);
static int url_split_path(const struct net_url *url, struct url_parts *parts);
static int url_origin(const struct net_url *url, struct wb_buffer *out);
static int url_hex(char digit);
static int url_named(const char *text, const char *name);

/*
 * Parses a URL (its UTF-8 text) against an optional base URL.
 *
 * Returns 0 with the URL filled (free it with net_url_release), EINVAL
 * when the text is not a URL (the Standard's failure), or ENOMEM.
 */
int
net_url_parse(
	const char *input,
	size_t length,
	const struct net_url *base,
	struct net_url *url)
{
	struct url_parser parser;
	struct wb_buffer cleaned;
	int c;
	int error;

	/* The input without the whitespace around it and the tabs and newlines in it. */
	memset(url, 0, sizeof(*url));
	wb_buffer_init(&cleaned);
	error = url_clean(input, length, &cleaned);
	if (error != 0) {
		wb_buffer_release(&cleaned);
		return error;
	}

	/* The parser at the start, in the scheme start state. */
	memset(&parser, 0, sizeof(parser));
	parser.input = wb_buffer_string(&cleaned);
	parser.length = cleaned.length;
	parser.state = URL_SCHEME_START;
	parser.base = base;
	wb_buffer_init(&parser.buffer);
	url_parts_init(&parser.url);

	/* Runs the states over every character and the end, until the URL is done or fails. */
	for (parser.pointer = 0; error == 0; parser.pointer++) {
		c = url_char(&parser, parser.pointer);
		error = url_step(&parser, c);

		/* The end was read and the state did not step back to read it again. */
		if (parser.pointer >= (long)parser.length)
			break;
	}

	/* The URL's strings, unless it failed. */
	if (error == 0)
		error = url_finish(&parser.url, url);
	url_parts_release(&parser.url);
	wb_buffer_release(&parser.buffer);
	wb_buffer_release(&cleaned);
	if (error != 0) {
		net_url_release(url);
		return error;
	}

	/* Succeeded: the URL is parsed. */
	return 0;
}

/*
 * Frees a URL's strings.
 */
void
net_url_release(
	struct net_url *url)
{
	/* Each part. */
	free(url->scheme);
	free(url->username);
	free(url->password);
	free(url->host);
	free(url->path);
	free(url->query);
	free(url->fragment);
	memset(url, 0, sizeof(*url));
	url->port = -1;
}

/*
 * Tells whether a URL's scheme is special (ftp, file, http, https, ws,
 * wss).
 */
int
net_url_is_special(
	const struct net_url *url)
{
	int special;

	/* By its scheme. */
	special = url_special_scheme(url->scheme);

	/* Reports it. */
	return special;
}

/*
 * Reports a scheme's default port, or -1 when it has none.
 */
int
net_url_default_port(
	const char *scheme)
{
	size_t index;
	int differs;

	/* A special scheme's port. */
	for (index = 0; url_specials[index].scheme != NULL; index++) {
		differs = strcmp(scheme, url_specials[index].scheme);
		if (differs == 0)
			return url_specials[index].port;
	}

	/* Other schemes have none. */
	return -1;
}

/* Tells whether url includes a non-empty username or password (URL standard includes credentials). */
int
net_url_includes_credentials(
	const struct net_url *url)
{
	if (url == NULL)
		return 0;
	return (url->username != NULL && url->username[0] != '\0') ||
	    (url->password != NULL && url->password[0] != '\0');
}

/*
 * Writes a URL's serialization (its href), without the fragment when
 * asked.
 */
int
net_url_serialize(
	const struct net_url *url,
	int exclude_fragment,
	struct wb_buffer *out)
{
	int credentials;
	int error;

	/* The scheme. */
	error = wb_buffer_printf(out, "%s:", url->scheme);

	/* The authority, when there is a host: // and the credentials. */
	credentials = net_url_includes_credentials(url);
	if (error == 0 && url->host != NULL)
		error = wb_buffer_append_string(out, "//");
	if (error == 0 && url->host != NULL && credentials)
		error = wb_buffer_append_string(out, url->username);
	if (error == 0 && url->host != NULL && url->password[0] != '\0')
		error = wb_buffer_printf(out, ":%s", url->password);
	if (error == 0 && url->host != NULL && credentials)
		error = wb_buffer_append_byte(out, '@');

	/* The host and the port. */
	if (error == 0 && url->host != NULL)
		error = wb_buffer_append_string(out, url->host);
	if (error == 0 && url->host != NULL && url->port >= 0)
		error = wb_buffer_printf(out, ":%d", url->port);

	/* A path starting with an empty segment and no host would read as a host: "/." keeps it a path. */
	if (error == 0 && url->host == NULL && !url->opaque_path && url->path[0] == '/' && url->path[1] == '/')
		error = wb_buffer_append_string(out, "/.");

	/* The path, the query and the fragment. */
	if (error == 0)
		error = wb_buffer_append_string(out, url->path);
	if (error == 0 && url->query != NULL)
		error = wb_buffer_printf(out, "?%s", url->query);
	if (error == 0 && url->fragment != NULL && !exclude_fragment)
		error = wb_buffer_printf(out, "#%s", url->fragment);
	if (error != 0)
		return error;

	/* Succeeded: the URL is serialized. */
	return 0;
}

/*
 * Writes one part of a URL as the URL interface reports it.
 */
int
net_url_component(
	const struct net_url *url,
	int part,
	struct wb_buffer *out)
{
	int error;

	/* Each part by its rules. */
	error = 0;
	switch (part) {
	case NET_URL_HREF:
		error = net_url_serialize(url, 0, out);
		break;
	case NET_URL_ORIGIN:
		error = url_origin(url, out);
		break;
	case NET_URL_PROTOCOL:
		error = wb_buffer_printf(out, "%s:", url->scheme);
		break;
	case NET_URL_USERNAME:
		error = wb_buffer_append_string(out, url->username);
		break;
	case NET_URL_PASSWORD:
		error = wb_buffer_append_string(out, url->password);
		break;
	case NET_URL_HOST:
		if (url->host != NULL)
			error = wb_buffer_append_string(out, url->host);
		if (error == 0 && url->host != NULL && url->port >= 0)
			error = wb_buffer_printf(out, ":%d", url->port);
		break;
	case NET_URL_HOSTNAME:
		if (url->host != NULL)
			error = wb_buffer_append_string(out, url->host);
		break;
	case NET_URL_PORT:
		if (url->port >= 0)
			error = wb_buffer_printf(out, "%d", url->port);
		break;
	case NET_URL_PATHNAME:
		error = wb_buffer_append_string(out, url->path);
		break;
	case NET_URL_SEARCH:
		if (url->query != NULL && url->query[0] != '\0')
			error = wb_buffer_printf(out, "?%s", url->query);
		break;
	case NET_URL_HASH:
		if (url->fragment != NULL && url->fragment[0] != '\0')
			error = wb_buffer_printf(out, "#%s", url->fragment);
		break;
	default:
		error = EINVAL;
		break;
	}

	/* A part not known, or a buffer that could not grow. */
	if (error != 0)
		return error;

	/* Succeeded: the part is written. */
	return 0;
}

/*
 * Writes the local path a file: URL names (its path percent-decoded).
 * Returns EPROTONOSUPPORT for a URL of another scheme, and ENOENT for a
 * file URL on another host.
 */
int
net_url_file_path(
	const struct net_url *url,
	struct wb_buffer *out)
{
	struct wb_buffer decoded;
	int differs;
	int error;

	/* Only file: URLs name local files. */
	differs = strcmp(url->scheme, "file");
	if (differs != 0)
		return EPROTONOSUPPORT;

	/* The path's bytes, decoded. */
	wb_buffer_init(&decoded);
	error = net_percent_decode(url->path, strlen(url->path), &decoded);
	if (error != 0) {
		wb_buffer_release(&decoded);
		return error;
	}

	/* The local path the system makes of the host and the path (ENOENT for another machine). */
	error = wb_os_path_from_url(url->host, wb_buffer_string(&decoded), out);
	wb_buffer_release(&decoded);
	if (error != 0)
		return error;

	/* Succeeded: the path is written. */
	return 0;
}

/*
 * Writes the file: URL of an absolute local path (the host the system
 * splits off, then the path's bytes percent-encoded as a path, with % ?
 * and # escaped too).  Returns EINVAL for a path that is not absolute.
 */
int
net_url_from_file_path(
	const char *path,
	struct wb_buffer *out)
{
	struct wb_buffer host;
	struct wb_buffer local;
	const char *bytes;
	size_t index;
	int c;
	int error;

	/* The URL's host and path, as the system splits the local path. */
	wb_buffer_init(&host);
	wb_buffer_init(&local);
	error = wb_os_url_from_path(path, &host, &local);
	if (error != 0) {
		wb_buffer_release(&host);
		wb_buffer_release(&local);
		return error;
	}

	/* The scheme and the host, then each byte of the path. */
	error = wb_buffer_append_string(out, "file://");
	if (error == 0)
		error = wb_buffer_append(out, host.data, host.length);
	bytes = wb_buffer_string(&local);
	for (index = 0; error == 0 && index < local.length; index++) {
		c = (unsigned char)bytes[index];
		if (c == '%' || c == '#' || c == '?') {
			error = wb_buffer_printf(out, "%%%02X", (unsigned)c);
		} else {
			error = url_encode(out, c, URL_SET_PATH);
		}
	}
	wb_buffer_release(&host);
	wb_buffer_release(&local);

	/* A buffer that could not grow. */
	if (error != 0)
		return error;

	/* Succeeded: the URL is written. */
	return 0;
}

/*
 * Reports the User-Agent the browser sends, which navigator.userAgent
 * reports too.  The string is static; any thread may call this.
 */
const char *
net_user_agent(void)
{
	/* Made on the first call. */
	wb_once_run(&url_agent_once, url_agent_make, NULL);

	/* Succeeded: the string lives as long as the program. */
	return url_agent;
}

/*
 * Gives the engine the user's language (<browser/browser.h>).
 *
 * Returns 0, EINVAL (NULL or not a language tag) or EBUSY (one was given
 * already, or the engine has read its language).
 */
int
browser_language_set(
	const char *language)
{
	char tag[NET_LANGUAGE_TAG_MAX + 1U];
	int error;

	/* A language is needed, in a form the engine takes. */
	if (language == NULL)
		return EINVAL;
	error = net_language_normalize(language, tag);
	if (error != 0)
		return error;

	/* The lock of the given tag and the read flag. */
	error = wb_static_mutex_lock(&url_language_lock);
	if (error != 0)
		return error;

	/* Only once, and not after the engine took its language. */
	if (url_language_is_given || url_language_is_read) {
		wb_static_mutex_unlock(&url_language_lock);
		return EBUSY;
	}

	/* Keeps the tag. */
	memcpy(url_language_given, tag, strlen(tag) + 1U);
	url_language_is_given = 1;
	wb_static_mutex_unlock(&url_language_lock);

	/* Succeeded: the language is kept. */
	return 0;
}

/*
 * Normalizes a language name into a BCP 47 tag of the form language,
 * script and region: a POSIX locale name ("ja_JP.UTF-8") loses what follows
 * a '.' or '@' and takes '-' for '_'; the language is lower case, the
 * script (four letters) capitalized, the region (two letters or three
 * digits) upper case.  A language alone that Chrome completes ("en", "zh")
 * takes its region.  Returns 0, or EINVAL for a name that is not a tag of
 * that form.
 */
int
net_language_normalize(
	const char *name,
	char tag[NET_LANGUAGE_TAG_MAX + 1U])
{
	char text[NET_LANGUAGE_TAG_MAX + 1U];
	char *part[3];
	size_t length[3];
	size_t count;
	size_t total;
	size_t index;
	size_t at;
	size_t position;
	int has_region;

	/* The name up to the encoding or the modifier. */
	total = 0U;
	while (name[total] != '\0' && name[total] != '.' && name[total] != '@') {
		if (total >= NET_LANGUAGE_TAG_MAX)
			return EINVAL;
		text[total] = name[total] == '_' ? '-' : name[total];
		total++;
	}
	text[total] = '\0';

	/* The subtags: a language, then at most a script and a region. */
	count = 0U;
	position = 0U;
	for (;;) {
		if (count >= 3U)
			return EINVAL;
		part[count] = text + position;
		at = position;
		while (text[at] != '-' && text[at] != '\0')
			at++;
		length[count] = at - position;
		if (length[count] == 0U)
			return EINVAL;
		count++;
		if (text[at] == '\0')
			break;
		text[at] = '\0';
		position = at + 1U;
	}

	/* The language: two or three letters, or five to eight. */
	for (index = 0U; index < length[0]; index++) {
		if (!((part[0][index] >= 'a' && part[0][index] <= 'z') || (part[0][index] >= 'A' && part[0][index] <= 'Z')))
			return EINVAL;
		if (part[0][index] >= 'A' && part[0][index] <= 'Z')
			part[0][index] = (char)(part[0][index] - 'A' + 'a');
	}
	if (length[0] < 2U || length[0] == 4U || length[0] > 8U)
		return EINVAL;

	/* The script and the region, in that order. */
	has_region = 0;
	for (index = 1U; index < count; index++) {
		if (length[index] == 4U && index == 1U) {
			for (at = 0U; at < 4U; at++) {
				char c = part[index][at];

				if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')))
					return EINVAL;
				if (at == 0U && c >= 'a' && c <= 'z')
					c = (char)(c - 'a' + 'A');
				else if (at != 0U && c >= 'A' && c <= 'Z')
					c = (char)(c - 'A' + 'a');
				part[index][at] = c;
			}
		} else if (length[index] == 2U) {
			for (at = 0U; at < 2U; at++) {
				char c = part[index][at];

				if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')))
					return EINVAL;
				if (c >= 'a' && c <= 'z')
					c = (char)(c - 'a' + 'A');
				part[index][at] = c;
			}
			has_region = 1;
		} else if (length[index] == 3U) {
			for (at = 0U; at < 3U; at++) {
				if (part[index][at] < '0' || part[index][at] > '9')
					return EINVAL;
			}
			has_region = 1;
		} else {
			return EINVAL;
		}

		/* A region is last. */
		if (has_region && index + 1U != count)
			return EINVAL;
	}

	/* The tag. */
	total = 0U;
	for (index = 0U; index < count; index++) {
		if (index != 0U)
			tag[total++] = '-';
		memcpy(tag + total, part[index], length[index]);
		total += length[index];
	}
	tag[total] = '\0';

	/* A language alone that Chrome completes. */
	if (count == 1U && strcmp(tag, "en") == 0)
		memcpy(tag, "en-US", 6U);
	else if (count == 1U && strcmp(tag, "zh") == 0)
		memcpy(tag, "zh-CN", 6U);

	/* Succeeded: the tag is written. */
	return 0;
}

/* Adds a tag to the list unless it is there or the list is full. */
static void
url_language_add(
	const char *tag,
	size_t length)
{
	size_t index;

	if (url_language_count >= NET_LANGUAGES_MAX || length > NET_LANGUAGE_TAG_MAX)
		return;
	for (index = 0U; index < url_language_count; index++) {
		if (strlen(url_language_tags[index]) == length && memcmp(url_language_tags[index], tag, length) == 0)
			return;
	}
	memcpy(url_language_tags[url_language_count], tag, length);
	url_language_tags[url_language_count][length] = '\0';
	url_language_pointers[url_language_count] = url_language_tags[url_language_count];
	url_language_count++;
}

/*
 * Makes the user's language and its lists the first time one is asked for:
 * the tag the program gave, else the system's, else en-US; then the list
 * Chrome makes of it (the tag, the language alone, then English) and the
 * Accept-Language line of it.
 */
static void
url_language_make(
	void *argument)
{
	char tag[NET_LANGUAGE_TAG_MAX + 1U];
	char name[64];
	const char *dash;
	size_t offset;
	size_t index;
	int locked;
	int found;

	UNUSED_PARAMETER(argument);

	/* From now on the program cannot give a language. */
	found = 0;
	locked = wb_static_mutex_lock(&url_language_lock) == 0;
	url_language_is_read = 1;
	if (url_language_is_given) {
		memcpy(tag, url_language_given, strlen(url_language_given) + 1U);
		found = 1;
	}
	if (locked)
		wb_static_mutex_unlock(&url_language_lock);

	/* The system's language when none was given. */
	if (!found && wb_os_language(name, sizeof(name)) == 0 && net_language_normalize(name, tag) == 0)
		found = 1;
	if (!found)
		memcpy(tag, "en-US", 6U);

	/* The list: the tag, its language alone, then English. */
	url_language_count = 0U;
	url_language_add(tag, strlen(tag));
	dash = strchr(tag, '-');
	if (dash != NULL)
		url_language_add(tag, (size_t)(dash - tag));
	if (strncmp(tag, "en", 2U) != 0 || (tag[2] != '-' && tag[2] != '\0')) {
		url_language_add("en-US", 5U);
		url_language_add("en", 2U);
	}

	/* The line: the first tag as it is, the others with falling weights. */
	offset = (size_t)snprintf(url_language_header, sizeof(url_language_header), "Accept-Language: ");
	for (index = 0U; index < url_language_count; index++) {
		if (index == 0U)
			offset += (size_t)snprintf(url_language_header + offset, sizeof(url_language_header) - offset, "%s", url_language_tags[index]);
		else
			offset += (size_t)snprintf(url_language_header + offset, sizeof(url_language_header) - offset, ",%s;q=0.%u", url_language_tags[index], (unsigned)(10U - index));
	}
	snprintf(url_language_header + offset, sizeof(url_language_header) - offset, "\r\n");
}

/* Reports the user's language as a tag ("ja", "en-US"); static, any thread may call this. */
const char *
net_language(void)
{
	wb_once_run(&url_language_once, url_language_make, NULL);
	return url_language_pointers[0];
}

/* Reports the user's languages, most preferred first; returns their number and sets list to the static array. */
size_t
net_languages(
	const char *const **list)
{
	wb_once_run(&url_language_once, url_language_make, NULL);
	*list = url_language_pointers;
	return url_language_count;
}

/* Reports the Accept-Language request line (with its CR LF) every request carries; static. */
const char *
net_accept_language(void)
{
	wb_once_run(&url_language_once, url_language_make, NULL);
	return url_language_header;
}

/*
 * Makes the list of brands the browser names itself by, in the order a
 * Chromium browser puts them: the one that keeps servers from matching on a
 * fixed list (the "greasy" brand, whose name, version and place follow from
 * the major version), Chromium, which stands for the engines a page may treat
 * alike, and the browser's own.  The algorithm is that of Chromium's
 * GenerateBrandVersionList in components/embedder_support/user_agent_utils.cc
 * for a browser of the three brands.  Returns the number of brands.
 */
size_t
net_agent_brands(
	struct net_agent_brand out[3])
{
	static const char *const versions[] = { "8", "99", "24" };
	static const unsigned char orders[6][3] = {
		{ 0U, 1U, 2U }, { 0U, 2U, 1U }, { 1U, 0U, 2U }, { 1U, 2U, 0U }, { 2U, 0U, 1U }, { 2U, 1U, 0U }
	};
	unsigned seed;
	unsigned grease;
	unsigned chromium;
	unsigned own;

	/* The greasy brand's name, made on the first call (threads share it). */
	wb_once_run(&url_grease_once, url_grease_make, NULL);

	/* The three take their places by the seed. */
	seed = WB_AGENT_MAJOR_NUMBER;
	grease = orders[seed % 6U][0];
	chromium = orders[seed % 6U][1];
	own = orders[seed % 6U][2];
	memset(out, 0, 3U * sizeof(out[0]));
	out[grease].name = url_grease_name;
	snprintf(out[grease].major, sizeof(out[grease].major), "%s", versions[seed % 3U]);
	snprintf(out[grease].full, sizeof(out[grease].full), "%s.0.0.0", versions[seed % 3U]);
	out[chromium].name = "Chromium";
	snprintf(out[chromium].major, sizeof(out[chromium].major), "%s", WB_AGENT_MAJOR);
	snprintf(out[chromium].full, sizeof(out[chromium].full), "%s", WB_AGENT_BUILD);
	out[own].name = WB_AGENT_NAME;
	snprintf(out[own].major, sizeof(out[own].major), "%s", WB_AGENT_OWN_MAJOR);
	snprintf(out[own].full, sizeof(out[own].full), "%s", WB_AGENT_OWN_FULL);

	/* The count. */
	return 3U;
}

/*
 * Writes the brands as the header Sec-CH-UA (full 0: the major versions) or
 * Sec-CH-UA-Full-Version-List (full 1) holds them: "A";v="x", "B";v="y".
 * Returns 0 or ENOMEM.
 */
int
net_agent_brand_header(
	int full,
	struct wb_buffer *out)
{
	struct net_agent_brand brands[3];
	size_t count;
	size_t index;
	int error;

	count = net_agent_brands(brands);
	for (index = 0; index < count; index++) {
		error = wb_buffer_printf(out, "%s\"%s\";v=\"%s\"", index == 0 ? "" : ", ", brands[index].name, full ? brands[index].full : brands[index].major);
		if (error != 0)
			return error;
	}

	/* Succeeded: the header is written. */
	return 0;
}

/*
 * Writes the version of the operating system the client hints state: the
 * kernel's release up to its third number on Linux, and a fixed one where
 * the system is not one (the release of such a system is not a Linux kernel's).
 */
void
net_agent_platform_version(
	char *out,
	size_t size)
{
	int error;

	/* Refuses a call with no room for even an empty string. */
	if (out == NULL || size == 0U)
		return;

	/* Leaves an empty string if the operating system fails to report a release. */
	out[0] = '\0';

	/* Asks the OS layer for a Linux kernel release number. */
	error = wb_os_system_release(out, size);
	if (error == ENOTSUP)
		snprintf(out, size, "%s", WB_AGENT_PLATFORM_VERSION);
}

/*
 * Reports the processor's family ("x86", "arm" or "" for another) and its
 * word ("64" or "32") as the client hints Sec-CH-UA-Arch and -Bitness say
 * them, from the name navigator.platform ends with.
 */
void
net_agent_machine(
	const char **family,
	const char **bits)
{
	const char *machine;

	machine = wb_os_platform_name();
	*family = "";
	*bits = "64";
	if (strstr(machine, "x86_64") != NULL || strstr(machine, "Win32") != NULL)
		*family = "x86";
	else if (strstr(machine, "aarch64") != NULL)
		*family = "arm";
	else if (strstr(machine, "i686") != NULL) {
		*family = "x86";
		*bits = "32";
	}
}

/*
 * Decodes the %XX escapes of a text (an escape that is not one stays as
 * it is).
 */
int
net_percent_decode(
	const char *text,
	size_t length,
	struct wb_buffer *out)
{
	unsigned char *write;
	size_t index;
	int high;
	int low;
	int error;

	/* An empty text adds nothing (and leaves an empty buffer without storage). */
	if (length == 0)
		return 0;

	/* The decoded text is never longer than the text: room for all of it at once. */
	error = wb_buffer_reserve(out, length);
	if (error != 0)
		return error;

	/* Each byte, or the byte an escape names, written straight into the room. */
	write = out->data + out->length;
	for (index = 0; index < length; index++) {
		/* An escape of two hexadecimal digits is one byte. */
		high = -1;
		low = -1;
		if (text[index] == '%' && index + 2U < length) {
			high = url_hex(text[index + 1U]);
			low = url_hex(text[index + 2U]);
		}

		/* The byte the escape names. */
		if (high >= 0 && low >= 0) {
			*write++ = (unsigned char)(high * 16 + low);
			index += 2U;
			continue;
		}

		/* Any other byte stays. */
		*write++ = (unsigned char)text[index];
	}

	/* The bytes written, with the NUL kept after them. */
	out->length = (size_t)(write - out->data);
	out->data[out->length] = '\0';

	/* Succeeded: the text is decoded. */
	return 0;
}

/* Starts the parts of a URL empty: no host, no query, no fragment, no port. */
static void
url_parts_init(
	struct url_parts *parts)
{
	/* Every buffer empty and every part absent. */
	memset(parts, 0, sizeof(*parts));
	wb_buffer_init(&parts->scheme);
	wb_buffer_init(&parts->username);
	wb_buffer_init(&parts->password);
	wb_buffer_init(&parts->host);
	wb_buffer_init(&parts->opaque);
	wb_buffer_init(&parts->query);
	wb_buffer_init(&parts->fragment);
	wb_vector_init(&parts->segments, sizeof(char *));
	parts->port = -1;
}

/* Frees the parts of a URL. */
static void
url_parts_release(
	struct url_parts *parts)
{
	/* The segments, then the buffers. */
	url_clear_path(parts);
	wb_vector_release(&parts->segments);
	wb_buffer_release(&parts->scheme);
	wb_buffer_release(&parts->username);
	wb_buffer_release(&parts->password);
	wb_buffer_release(&parts->host);
	wb_buffer_release(&parts->opaque);
	wb_buffer_release(&parts->query);
	wb_buffer_release(&parts->fragment);
}

/* Copies the input without leading and trailing C0 controls and spaces, and without any tab or newline. */
static int
url_clean(
	const char *input,
	size_t length,
	struct wb_buffer *cleaned)
{
	size_t start;
	size_t end;
	size_t index;
	size_t run;
	int c;
	int error;

	/* The ends past the controls and spaces. */
	start = 0;
	end = length;
	while (start < end && (unsigned char)input[start] <= 0x20U)
		start++;
	while (end > start && (unsigned char)input[end - 1U] <= 0x20U)
		end--;

	/* The bytes between, without tabs and newlines: each run without them is copied at once. */
	error = 0;
	run = start;
	for (index = start; error == 0 && index < end; index++) {
		c = (unsigned char)input[index];
		if (c != 0x09 && c != 0x0a && c != 0x0d)
			continue;
		if (index > run)
			error = wb_buffer_append(cleaned, input + run, index - run);
		run = index + 1U;
	}
	if (error == 0 && end > run)
		error = wb_buffer_append(cleaned, input + run, end - run);

	/* A buffer that could not grow. */
	if (error != 0)
		return error;

	/* Succeeded: the input is clean. */
	return 0;
}

/* Runs the current state on one character (URL_EOF at the end); 0, EINVAL for failure, or ENOMEM. */
static int
url_step(
	struct url_parser *parser,
	int c)
{
	int next;
	int error;

	/* Each state by the Standard; the short ones are here, the others in their functions. */
	error = 0;
	next = url_char(parser, parser->pointer + 1);
	switch (parser->state) {
	case URL_SCHEME_START:
		error = url_scheme_start(parser, c);
		break;
	case URL_SCHEME:
		error = url_scheme(parser, c);
		break;
	case URL_NO_SCHEME:
		error = url_no_scheme(parser, c);
		break;
	case URL_SPECIAL_RELATIVE_OR_AUTHORITY:
		/* Two slashes start an authority; anything else is relative to the base. */
		parser->state = URL_RELATIVE;
		parser->pointer--;
		if (c == '/' && next == '/')
			parser->state = URL_SPECIAL_AUTHORITY_IGNORE_SLASHES;
		if (c == '/' && next == '/')
			parser->pointer += 2;
		break;
	case URL_PATH_OR_AUTHORITY:
		/* A second slash starts an authority; anything else is the path. */
		parser->state = URL_AUTHORITY;
		if (c != '/')
			parser->state = URL_PATH;
		if (c != '/')
			parser->pointer--;
		break;
	case URL_RELATIVE:
		error = url_relative(parser, c);
		break;
	case URL_RELATIVE_SLASH:
		error = url_relative_slash(parser, c);
		break;
	case URL_SPECIAL_AUTHORITY_SLASHES:
		parser->state = URL_SPECIAL_AUTHORITY_IGNORE_SLASHES;
		parser->pointer--;
		if (c == '/' && next == '/')
			parser->pointer += 2;
		break;
	case URL_SPECIAL_AUTHORITY_IGNORE_SLASHES:
		/* Slashes are skipped; the authority starts at anything else. */
		if (c != '/' && c != '\\')
			parser->state = URL_AUTHORITY;
		if (c != '/' && c != '\\')
			parser->pointer--;
		break;
	case URL_AUTHORITY:
		error = url_authority(parser, c);
		break;
	case URL_HOST:
		error = url_host(parser, c);
		break;
	case URL_PORT:
		error = url_port(parser, c);
		break;
	case URL_FILE:
		error = url_file(parser, c);
		break;
	case URL_FILE_SLASH:
		error = url_file_slash(parser, c);
		break;
	case URL_FILE_HOST:
		error = url_file_host(parser, c);
		break;
	case URL_PATH_START:
		error = url_path_start(parser, c);
		break;
	case URL_PATH:
		error = url_path(parser, c);
		break;
	case URL_OPAQUE_PATH:
		error = url_opaque_path(parser, c);
		break;
	case URL_QUERY:
		error = url_query(parser, c);
		break;
	case URL_FRAGMENT:
		if (c != URL_EOF)
			error = url_encode(&parser->url.fragment, c, URL_SET_FRAGMENT);
		break;
	default:
		break;
	}

	/* A failure, or a buffer that could not grow. */
	if (error != 0)
		return error;

	/* Succeeded: the character is consumed. */
	return 0;
}

/* The scheme start state: a letter starts a scheme; anything else means there is none. */
static int
url_scheme_start(
	struct url_parser *parser,
	int c)
{
	int error;

	/* Not a letter: the URL has no scheme. */
	if (c < 0 || (c | 0x20) < 'a' || (c | 0x20) > 'z') {
		parser->state = URL_NO_SCHEME;
		parser->pointer--;
		return 0;
	}

	/* The letter in lower case. */
	error = wb_buffer_append_byte(&parser->buffer, (unsigned char)(c | 0x20));
	parser->state = URL_SCHEME;
	if (error != 0)
		return error;

	/* Succeeded: the scheme has begun. */
	return 0;
}

/* The scheme state: letters, digits, + - and . gather until the colon. */
static int
url_scheme(
	struct url_parser *parser,
	int c)
{
	int error;

	/* A scheme character, letters in lower case. */
	if (c >= 'A' && c <= 'Z') {
		error = wb_buffer_append_byte(&parser->buffer, (unsigned char)(c + 0x20));
		return error;
	}

	/* The other scheme characters as they are. */
	if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.') {
		error = wb_buffer_append_byte(&parser->buffer, (unsigned char)c);
		return error;
	}

	/* Anything but the colon: there was no scheme, and the input is read again from its start. */
	if (c != ':') {
		wb_buffer_clear(&parser->buffer);
		parser->state = URL_NO_SCHEME;
		parser->pointer = -1;
		return 0;
	}

	/* The colon ends the scheme. */
	error = url_scheme_done(parser);
	if (error != 0)
		return error;

	/* Succeeded: the scheme is set. */
	return 0;
}

/* Sets the scheme gathered and picks the state its kind of URL goes on in. */
static int
url_scheme_done(
	struct url_parser *parser)
{
	const struct net_url *base;
	int special;
	int is_file;
	int same;
	int next;
	int error;

	/* The scheme. */
	error = wb_buffer_append(&parser->url.scheme, parser->buffer.data, parser->buffer.length);
	wb_buffer_clear(&parser->buffer);
	if (error != 0)
		return error;

	/* What follows depends on the scheme and the base. */
	base = parser->base;
	special = url_is_special(parser);
	is_file = url_scheme_is(parser, "file");
	same = 0;
	if (base != NULL)
		same = url_scheme_is(parser, base->scheme);
	next = url_char(parser, parser->pointer + 1);
	if (is_file) {
		parser->state = URL_FILE;
	} else if (special && same) {
		parser->state = URL_SPECIAL_RELATIVE_OR_AUTHORITY;
	} else if (special) {
		parser->state = URL_SPECIAL_AUTHORITY_SLASHES;
	} else if (next == '/') {
		parser->state = URL_PATH_OR_AUTHORITY;
		parser->pointer++;
	} else {
		parser->url.opaque_path = 1;
		parser->state = URL_OPAQUE_PATH;
	}

	/* Succeeded: the next state is chosen. */
	return 0;
}

/* The no scheme state: a URL without a scheme takes its base's, or fails without one. */
static int
url_no_scheme(
	struct url_parser *parser,
	int c)
{
	const struct net_url *base;
	struct url_parts *url;
	int differs;
	int error;

	/* No base, or a base with an opaque path that is not merely given a fragment, is a failure. */
	base = parser->base;
	url = &parser->url;
	if (base == NULL)
		return EINVAL;
	if (base->opaque_path && c != '#')
		return EINVAL;

	/* A fragment on a base with an opaque path. */
	if (base->opaque_path) {
		error = wb_buffer_append_string(&url->scheme, base->scheme);
		if (error == 0)
			error = wb_buffer_append_string(&url->opaque, base->path);
		url->opaque_path = 1;
		if (error == 0 && base->query != NULL) {
			url->has_query = 1;
			error = wb_buffer_append_string(&url->query, base->query);
		}

		/* The fragment the input gives. */
		url_begin_fragment(parser);
		return error;
	}

	/* Relative to the base, as a file URL or another. */
	differs = strcmp(base->scheme, "file");
	parser->state = URL_FILE;
	if (differs != 0)
		parser->state = URL_RELATIVE;
	parser->pointer--;

	/* Succeeded: the next state is chosen. */
	return 0;
}

/* The relative state: the base's scheme, then its authority, path and query unless the input replaces them. */
static int
url_relative(
	struct url_parser *parser,
	int c)
{
	struct url_parts *url;
	int special;
	int error;

	/* The base's scheme. */
	url = &parser->url;
	error = 0;
	if (url->scheme.length == 0)
		error = wb_buffer_append_string(&url->scheme, parser->base->scheme);
	if (error != 0)
		return error;

	/* A slash (a backslash too for special schemes) starts a new path or authority. */
	special = url_is_special(parser);
	if (c == '/' || (special && c == '\\')) {
		parser->state = URL_RELATIVE_SLASH;
		return 0;
	}

	/* Otherwise the base's authority, path and query. */
	error = url_copy_base(parser, 1, 1);
	if (error != 0)
		return error;

	/* A query or a fragment replaces the base's; anything else is a path relative to the base's. */
	if (c == '?') {
		url_begin_query(parser);
	} else if (c == '#') {
		url_begin_fragment(parser);
	} else if (c != URL_EOF) {
		wb_buffer_clear(&url->query);
		url->has_query = 0;
		url_shorten_path(url);
		parser->state = URL_PATH;
		parser->pointer--;
	}

	/* Succeeded: the next state is chosen. */
	return 0;
}

/* The relative slash state: a second slash starts an authority; otherwise the base's authority and a new path. */
static int
url_relative_slash(
	struct url_parser *parser,
	int c)
{
	int special;
	int error;

	/* Another slash: an authority (special schemes take backslashes as slashes). */
	special = url_is_special(parser);
	if (special && (c == '/' || c == '\\')) {
		parser->state = URL_SPECIAL_AUTHORITY_IGNORE_SLASHES;
		return 0;
	}

	/* A slash in a URL that is not special. */
	if (c == '/') {
		parser->state = URL_AUTHORITY;
		return 0;
	}

	/* Otherwise the base's authority and a path from the root. */
	error = url_copy_base(parser, 0, 0);
	parser->state = URL_PATH;
	parser->pointer--;
	if (error != 0)
		return error;

	/* Succeeded: the path follows. */
	return 0;
}

/* The authority state: the credentials up to the last @, then the host is read again from its start. */
static int
url_authority(
	struct url_parser *parser,
	int c)
{
	int special;
	int error;

	/* An @ ends credentials. */
	if (c == '@') {
		error = url_credentials(parser);
		return error;
	}

	/* The end of the authority: the host (and port) is read again from where the credentials ended. */
	special = url_is_special(parser);
	if (c == URL_EOF || c == '/' || c == '?' || c == '#' || (special && c == '\\')) {
		if (parser->at_sign_seen && parser->buffer.length == 0)
			return EINVAL;
		parser->pointer -= (long)parser->buffer.length + 1;
		wb_buffer_clear(&parser->buffer);
		parser->state = URL_HOST;
		return 0;
	}

	/* Anything else gathers. */
	error = wb_buffer_append_byte(&parser->buffer, (unsigned char)c);
	if (error != 0)
		return error;

	/* Succeeded: the character is gathered. */
	return 0;
}

/* Turns the gathered text before an @ into the username and password (a second @ was part of them). */
static int
url_credentials(
	struct url_parser *parser)
{
	struct url_parts *url;
	struct wb_buffer *target;
	size_t index;
	int error;
	int c;

	/* An earlier @ was part of the credentials. */
	url = &parser->url;
	error = 0;
	target = &url->username;
	if (parser->password_token_seen)
		target = &url->password;
	if (parser->at_sign_seen)
		error = wb_buffer_append_string(target, "%40");
	parser->at_sign_seen = 1;

	/* Each character, encoded; the first colon starts the password. */
	for (index = 0; error == 0 && index < parser->buffer.length; index++) {
		c = parser->buffer.data[index];
		if (c == ':' && !parser->password_token_seen) {
			parser->password_token_seen = 1;
			target = &url->password;
			continue;
		}

		/* The character, encoded. */
		error = url_encode(target, c, URL_SET_USERINFO);
	}

	/* The gathered text is used. */
	wb_buffer_clear(&parser->buffer);
	if (error != 0)
		return error;

	/* Succeeded: the credentials are set. */
	return 0;
}

/* The host state: the host up to a colon outside brackets (a port follows) or the end of the authority. */
static int
url_host(
	struct url_parser *parser,
	int c)
{
	int special;
	int error;

	/* A colon outside brackets ends the host; the port follows. */
	special = url_is_special(parser);
	if (c == ':' && !parser->inside_brackets) {
		if (parser->buffer.length == 0)
			return EINVAL;
		error = url_parse_host(parser);
		parser->state = URL_PORT;
		return error;
	}

	/* The end of the authority ends the host (a special URL must have one). */
	if (c == URL_EOF || c == '/' || c == '?' || c == '#' || (special && c == '\\')) {
		parser->pointer--;
		if (special && parser->buffer.length == 0)
			return EINVAL;
		error = url_parse_host(parser);
		parser->state = URL_PATH_START;
		return error;
	}

	/* Brackets hold an IPv6 address, whose colons are not the port's. */
	if (c == '[')
		parser->inside_brackets = 1;
	if (c == ']')
		parser->inside_brackets = 0;
	error = wb_buffer_append_byte(&parser->buffer, (unsigned char)c);
	if (error != 0)
		return error;

	/* Succeeded: the character is gathered. */
	return 0;
}

/* The port state: digits up to the end of the authority, 65535 at most; the scheme's default is no port. */
static int
url_port(
	struct url_parser *parser,
	int c)
{
	long port;
	size_t index;
	int special;
	int default_port;
	int error;

	/* A digit gathers. */
	if (c >= '0' && c <= '9') {
		error = wb_buffer_append_byte(&parser->buffer, (unsigned char)c);
		return error;
	}

	/* Anything but the end of the authority is not a port. */
	special = url_is_special(parser);
	if (c != URL_EOF && c != '/' && c != '?' && c != '#' && !(special && c == '\\'))
		return EINVAL;

	/* The number, when there are digits. */
	if (parser->buffer.length != 0) {
		port = 0;
		for (index = 0; index < parser->buffer.length; index++) {
			port = port * 10 + (parser->buffer.data[index] - '0');
			if (port > 65535)
				return EINVAL;
		}

		/* The scheme's default port is no port. */
		default_port = net_url_default_port(wb_buffer_string(&parser->url.scheme));
		parser->url.port = (int)port;
		if (port == default_port)
			parser->url.port = -1;
		wb_buffer_clear(&parser->buffer);
	}

	/* Succeeded: the path starts. */
	parser->state = URL_PATH_START;
	parser->pointer--;
	return 0;
}

/* The file state: a file URL's empty host, and the base's parts unless the input replaces them. */
static int
url_file(
	struct url_parser *parser,
	int c)
{
	struct url_parts *url;
	int base_is_file;
	int drive;
	int error;

	/* The scheme is file, and the host empty. */
	url = &parser->url;
	wb_buffer_clear(&url->scheme);
	error = wb_buffer_append_string(&url->scheme, "file");
	wb_buffer_clear(&url->host);
	url->has_host = 1;
	if (error != 0)
		return error;

	/* A slash (or backslash) starts the host or the path. */
	if (c == '/' || c == '\\') {
		parser->state = URL_FILE_SLASH;
		return 0;
	}

	/* Without a file base the rest is the path. */
	base_is_file = 0;
	if (parser->base != NULL)
		base_is_file = url_named(parser->base->scheme, "file");
	if (!base_is_file) {
		parser->state = URL_PATH;
		parser->pointer--;
		return 0;
	}

	/* The base's host, path and query, unless the input replaces them. */
	error = url_copy_base(parser, 1, 1);
	if (error != 0)
		return error;
	if (c == '?') {
		url_begin_query(parser);
	} else if (c == '#') {
		url_begin_fragment(parser);
	} else if (c != URL_EOF) {
		/* A path relative to the base's, or from a drive letter of its own. */
		wb_buffer_clear(&url->query);
		url->has_query = 0;
		drive = url_starts_with_drive_letter(parser, parser->pointer);
		if (drive) {
			url_clear_path(url);
		} else {
			url_shorten_path(url);
		}

		/* The path follows. */
		parser->state = URL_PATH;
		parser->pointer--;
	}

	/* Succeeded: the next state is chosen. */
	return 0;
}

/* The file slash state: a second slash starts a host; otherwise the base's host (and drive letter) and a path. */
static int
url_file_slash(
	struct url_parser *parser,
	int c)
{
	const struct net_url *base;
	struct url_parts *url;
	size_t first_length;
	int base_is_file;
	int drive;
	int base_drive;
	int error;

	/* A second slash starts the host. */
	if (c == '/' || c == '\\') {
		parser->state = URL_FILE_HOST;
		return 0;
	}

	/* The path follows (whether it starts with a drive letter decides about the base's). */
	drive = url_starts_with_drive_letter(parser, parser->pointer);
	parser->state = URL_PATH;
	parser->pointer--;

	/* Without a file base, nothing more. */
	base = parser->base;
	url = &parser->url;
	base_is_file = 0;
	if (base != NULL)
		base_is_file = url_named(base->scheme, "file");
	if (!base_is_file)
		return 0;

	/* The base's host. */
	wb_buffer_clear(&url->host);
	url->has_host = 1;
	error = 0;
	if (base->host != NULL)
		error = wb_buffer_append_string(&url->host, base->host);
	if (error != 0)
		return error;

	/* The base's drive letter, unless the input has one. */
	if (drive || base->path[0] != '/')
		return 0;
	first_length = strcspn(base->path + 1, "/");
	base_drive = url_is_drive_letter(base->path + 1, first_length, 1);
	if (base_drive)
		error = url_push_segment(url, base->path + 1, 2);
	if (error != 0)
		return error;

	/* Succeeded: the path follows. */
	return 0;
}

/* The file host state: a file URL's host (localhost is none), or a drive letter where the host would be. */
static int
url_file_host(
	struct url_parser *parser,
	int c)
{
	struct url_parts *url;
	int drive;
	int local;
	int error;

	/* Gathers up to the end of the host. */
	if (c != URL_EOF && c != '/' && c != '\\' && c != '?' && c != '#') {
		error = wb_buffer_append_byte(&parser->buffer, (unsigned char)c);
		return error;
	}

	/* The character after the host is read again by the next state. */
	parser->pointer--;

	/* A drive letter is the path's (the buffer stays for the path state). */
	url = &parser->url;
	drive = url_is_drive_letter((const char *)parser->buffer.data, parser->buffer.length, 0);
	if (drive) {
		parser->state = URL_PATH;
		return 0;
	}

	/* No host is the empty host. */
	parser->state = URL_PATH_START;
	if (parser->buffer.length == 0) {
		wb_buffer_clear(&url->host);
		url->has_host = 1;
		return 0;
	}

	/* A host; localhost is the empty host. */
	error = url_parse_host(parser);
	if (error != 0)
		return error;
	local = url_named(wb_buffer_string(&url->host), "localhost");
	if (local)
		wb_buffer_clear(&url->host);

	/* Succeeded: the host is set. */
	return 0;
}

/* The path start state: the path, or a query or fragment right away for a URL that is not special. */
static int
url_path_start(
	struct url_parser *parser,
	int c)
{
	int special;

	/* A special URL always has a path (its first slash is taken here). */
	special = url_is_special(parser);
	if (special) {
		parser->state = URL_PATH;
		if (c != '/' && c != '\\')
			parser->pointer--;
		return 0;
	}

	/* Otherwise a query, a fragment, a path, or nothing. */
	if (c == '?') {
		url_begin_query(parser);
	} else if (c == '#') {
		url_begin_fragment(parser);
	} else if (c != URL_EOF) {
		parser->state = URL_PATH;
		if (c != '/')
			parser->pointer--;
	}

	/* Succeeded: the next state is chosen. */
	return 0;
}

/* The path state: segments up to each slash, . and .. resolved, then a query or fragment. */
static int
url_path(
	struct url_parser *parser,
	int c)
{
	struct url_parts *url;
	int ends;
	int is_file;
	int drive;
	int slash;
	int special;
	int double_dot;
	int single_dot;
	int error;

	/* Inside a segment the character is encoded. */
	ends = url_ends_segment(parser, c);
	if (!ends) {
		error = url_encode(&parser->buffer, c, URL_SET_PATH);
		return error;
	}

	/* Whether the segment ends at a slash (the path goes on). */
	url = &parser->url;
	special = url_is_special(parser);
	slash = 0;
	if (c == '/' || (c == '\\' && special))
		slash = 1;

	/* ".." goes up; "." stays; anything else is a segment (a file URL's drive letter normalized). */
	error = 0;
	double_dot = url_dot_segment(&parser->buffer, 2);
	single_dot = url_dot_segment(&parser->buffer, 1);
	if (double_dot) {
		url_shorten_path(url);
		if (!slash)
			error = url_push_segment(url, "", 0);
	} else if (single_dot) {
		if (!slash)
			error = url_push_segment(url, "", 0);
	} else {
		is_file = url_scheme_is(parser, "file");
		drive = url_is_drive_letter((const char *)parser->buffer.data, parser->buffer.length, 0);
		if (is_file && url->segments.count == 0 && drive)
			parser->buffer.data[1] = ':';
		error = url_push_segment(url, (const char *)parser->buffer.data, parser->buffer.length);
	}

	/* The segment is used. */
	wb_buffer_clear(&parser->buffer);
	if (error != 0)
		return error;

	/* A query or a fragment after the path. */
	if (c == '?')
		url_begin_query(parser);
	if (c == '#')
		url_begin_fragment(parser);

	/* Succeeded: the segment is added. */
	return 0;
}

/* Tells whether a byte goes into an opaque path as it is and goes on its run: printable ASCII other than a space, '?' and '#'. */
static int
url_opaque_plain(
	int c)
{
	/* Printable, and neither starts a query or a fragment. */
	return c > 0x20 && c < 0x7f && c != '?' && c != '#';
}

/* The opaque path state: everything up to a query or fragment, controls and non-ASCII encoded. */
static int
url_opaque_path(
	struct url_parser *parser,
	int c)
{
	size_t end;
	int next;
	int error;

	/* A query or a fragment ends the path, and so does the end. */
	if (c == '?') {
		url_begin_query(parser);
		return 0;
	} else if (c == '#') {
		url_begin_fragment(parser);
		return 0;
	} else if (c == URL_EOF) {
		return 0;
	}

	/* A run of printable ASCII without a space, a query or a fragment is added as it is (none of it is in the C0 control set). */
	if (c > 0x20 && c < 0x7f) {
		end = (size_t)parser->pointer + 1U;
		while (end < parser->length && url_opaque_plain((unsigned char)parser->input[end]))
			end++;
		error = wb_buffer_append(&parser->url.opaque, parser->input + parser->pointer, end - (size_t)parser->pointer);
		parser->pointer = (long)end - 1;
		return error;
	}

	/* A space before a query or fragment is encoded (it would otherwise be stripped as trailing). */
	next = url_char(parser, parser->pointer + 1);
	if (c == ' ' && (next == '?' || next == '#')) {
		error = wb_buffer_append_string(&parser->url.opaque, "%20");
		return error;
	}

	/* Any other character. */
	error = url_encode(&parser->url.opaque, c, URL_SET_C0);
	if (error != 0)
		return error;

	/* Succeeded: the character is added. */
	return 0;
}

/* The query state: characters gather up to a fragment or the end, then are encoded in the query's set. */
static int
url_query(
	struct url_parser *parser,
	int c)
{
	size_t index;
	int set;
	int special;
	int error;

	/* Gathers up to a fragment or the end. */
	if (c != '#' && c != URL_EOF) {
		error = wb_buffer_append_byte(&parser->buffer, (unsigned char)c);
		return error;
	}

	/* The query, encoded in the special-query set for special schemes. */
	special = url_is_special(parser);
	set = URL_SET_QUERY;
	if (special)
		set = URL_SET_SPECIAL_QUERY;
	error = 0;
	for (index = 0; error == 0 && index < parser->buffer.length; index++)
		error = url_encode(&parser->url.query, parser->buffer.data[index], set);
	wb_buffer_clear(&parser->buffer);
	if (error != 0)
		return error;

	/* A fragment follows the query. */
	if (c == '#')
		url_begin_fragment(parser);

	/* Succeeded: the query is set. */
	return 0;
}

/* Starts an empty query (it replaces any the URL had). */
static void
url_begin_query(
	struct url_parser *parser)
{
	/* The query is there, empty. */
	wb_buffer_clear(&parser->url.query);
	parser->url.has_query = 1;
	parser->state = URL_QUERY;
}

/* Starts an empty fragment. */
static void
url_begin_fragment(
	struct url_parser *parser)
{
	/* The fragment is there, empty. */
	wb_buffer_clear(&parser->url.fragment);
	parser->url.has_fragment = 1;
	parser->state = URL_FRAGMENT;
}

/* Tells whether a character ends a path segment: the end, a slash (a backslash for special URLs), ? or #. */
static int
url_ends_segment(
	const struct url_parser *parser,
	int c)
{
	int special;

	/* The characters that always end one. */
	if (c == URL_EOF || c == '/' || c == '?' || c == '#')
		return 1;

	/* A backslash in a special URL. */
	special = url_is_special(parser);
	if (special && c == '\\')
		return 1;
	return 0;
}

/* Reports the input's byte at a place, or URL_EOF past its end. */
static int
url_char(
	const struct url_parser *parser,
	long at)
{
	/* Past the end. */
	if (at < 0 || (size_t)at >= parser->length)
		return URL_EOF;

	/* The byte. */
	return (unsigned char)parser->input[at];
}

/* Tells whether a scheme is special. */
static int
url_special_scheme(
	const char *scheme)
{
	size_t index;
	int differs;

	/* One of the table's. */
	for (index = 0; url_specials[index].scheme != NULL; index++) {
		differs = strcmp(scheme, url_specials[index].scheme);
		if (differs == 0)
			return 1;
	}

	/* Another scheme. */
	return 0;
}

/* Tells whether the URL being parsed has a special scheme. */
static int
url_is_special(
	const struct url_parser *parser)
{
	int special;

	/* By its scheme so far. */
	special = url_special_scheme(wb_buffer_string(&parser->url.scheme));

	/* Reports it. */
	return special;
}

/* Tells whether the URL being parsed has a scheme. */
static int
url_scheme_is(
	const struct url_parser *parser,
	const char *scheme)
{
	int differs;

	/* The scheme so far against the name. */
	differs = strcmp(wb_buffer_string(&parser->url.scheme), scheme);
	if (differs != 0)
		return 0;
	return 1;
}

/* Tells whether a byte is in a percent-encode set. */
static int
url_in_set(
	int c,
	int set)
{
	/* The C0 control set: controls and everything past ~ (every byte of a non-ASCII character). */
	if (c < 0x20 || c > 0x7e)
		return 1;
	if (set == URL_SET_C0)
		return 0;

	/* The fragment set. */
	if (set == URL_SET_FRAGMENT) {
		if (c == ' ' || c == '"' || c == '<' || c == '>' || c == '`')
			return 1;
		return 0;
	}

	/* The query set, and the special-query set with the apostrophe. */
	if (c == ' ' || c == '"' || c == '#' || c == '<' || c == '>')
		return 1;
	if (set == URL_SET_QUERY)
		return 0;
	if (set == URL_SET_SPECIAL_QUERY) {
		if (c == '\'')
			return 1;
		return 0;
	}

	/* The path set. */
	if (c == '?' || c == '^' || c == '`' || c == '{' || c == '}')
		return 1;
	if (set == URL_SET_PATH)
		return 0;

	/* The userinfo set. */
	if (c == '/' || c == ':' || c == ';' || c == '=' || c == '@' || (c >= '[' && c <= ']') || c == '|')
		return 1;
	return 0;
}

/* Appends a byte, percent-encoded when it is in a set. */
static int
url_encode(
	struct wb_buffer *out,
	int c,
	int set)
{
	int inside;
	int error;

	/* In the set: %XX in upper case; otherwise the byte as it is. */
	inside = url_in_set(c, set);
	if (inside) {
		error = wb_buffer_printf(out, "%%%02X", (unsigned)c);
	} else {
		error = wb_buffer_append_byte(out, (unsigned char)c);
	}

	/* A buffer that could not grow. */
	if (error != 0)
		return error;

	/* Succeeded: the byte is appended. */
	return 0;
}

/* Copies the base's credentials, host and port, and when asked its path and query, into the URL. */
static int
url_copy_base(
	struct url_parser *parser,
	int path,
	int query)
{
	const struct net_url *base;
	struct url_parts *url;
	int error;

	/* The credentials. */
	base = parser->base;
	url = &parser->url;
	wb_buffer_clear(&url->username);
	wb_buffer_clear(&url->password);
	wb_buffer_clear(&url->host);
	error = wb_buffer_append_string(&url->username, base->username);
	if (error == 0)
		error = wb_buffer_append_string(&url->password, base->password);

	/* The host and the port. */
	url->has_host = 0;
	if (error == 0 && base->host != NULL) {
		url->has_host = 1;
		error = wb_buffer_append_string(&url->host, base->host);
	}

	/* The port. */
	url->port = base->port;

	/* The path. */
	if (error == 0 && path)
		error = url_split_path(base, url);

	/* The query. */
	if (error == 0 && query && base->query != NULL) {
		url->has_query = 1;
		wb_buffer_clear(&url->query);
		error = wb_buffer_append_string(&url->query, base->query);
	}

	/* A copy that could not be made. */
	if (error != 0)
		return error;

	/* Succeeded: the base's parts are copied. */
	return 0;
}

/* Adds a segment at the end of the path. */
static int
url_push_segment(
	struct url_parts *parts,
	const char *text,
	size_t length)
{
	char *segment;
	int error;

	/* A copy of the text. */
	segment = malloc(length + 1U);
	if (segment == NULL)
		return ENOMEM;
	if (length != 0)
		memcpy(segment, text, length);
	segment[length] = '\0';

	/* At the end of the list. */
	error = wb_vector_push(&parts->segments, &segment);
	if (error != 0) {
		free(segment);
		return error;
	}

	/* Succeeded: the path has the segment. */
	return 0;
}

/* Empties the path. */
static void
url_clear_path(
	struct url_parts *parts)
{
	size_t index;

	/* Each segment's string, then the list. */
	for (index = 0; index < parts->segments.count; index++)
		free(*(char **)wb_vector_at(&parts->segments, index));
	wb_vector_clear(&parts->segments);
}

/* Removes the path's last segment, unless it is a file URL's only drive letter. */
static void
url_shorten_path(
	struct url_parts *parts)
{
	char *last;
	int is_file;
	int drive;
	int differs;

	/* An empty path stays. */
	if (parts->segments.count == 0)
		return;

	/* A file URL keeps its drive letter. */
	differs = strcmp(wb_buffer_string(&parts->scheme), "file");
	is_file = 0;
	if (differs == 0)
		is_file = 1;
	last = *(char **)wb_vector_at(&parts->segments, 0);
	drive = url_is_drive_letter(last, strlen(last), 1);
	if (is_file && parts->segments.count == 1 && drive)
		return;

	/* The last segment goes. */
	last = *(char **)wb_vector_at(&parts->segments, parts->segments.count - 1U);
	free(last);
	wb_vector_pop(&parts->segments);
}

/* Tells whether a text is a Windows drive letter (a letter and : or |; only : when normalized). */
static int
url_is_drive_letter(
	const char *text,
	size_t length,
	int normalized)
{
	/* Two characters. */
	if (text == NULL || length != 2U)
		return 0;

	/* A letter. */
	if ((text[0] | 0x20) < 'a' || (text[0] | 0x20) > 'z')
		return 0;

	/* Then a colon, or a bar when not normalized. */
	if (text[1] == ':')
		return 1;
	if (text[1] == '|' && !normalized)
		return 1;
	return 0;
}

/* Tells whether the input from a place starts with a Windows drive letter (followed by the end or / \ ? #). */
static int
url_starts_with_drive_letter(
	const struct url_parser *parser,
	long at)
{
	int after;
	int is_letter;

	/* Two characters that are a drive letter. */
	if (at < 0 || (size_t)at + 2U > parser->length)
		return 0;
	is_letter = url_is_drive_letter(parser->input + at, 2, 0);
	if (!is_letter)
		return 0;

	/* The end, or a character that ends it. */
	after = url_char(parser, at + 2);
	if (after == URL_EOF || after == '/' || after == '\\' || after == '?' || after == '#')
		return 1;
	return 0;
}

/* Tells whether a buffer is a single-dot segment (dots 1) or a double-dot one (dots 2), with %2e counting as a dot. */
static int
url_dot_segment(
	const struct wb_buffer *buffer,
	int dots)
{
	const char *text;
	size_t index;
	int found;

	/* Counts the dots, each "." or "%2e". */
	text = wb_buffer_string(buffer);
	index = 0;
	found = 0;
	while (index < buffer->length) {
		if (text[index] == '.') {
			index++;
		} else if (index + 3U <= buffer->length && text[index] == '%' && text[index + 1U] == '2' &&
		    (text[index + 2U] | 0x20) == 'e') {
			index += 3U;
		} else {
			return 0;
		}

		/* One more dot. */
		found++;
	}

	/* The count must be the one asked for. */
	if (found != dots)
		return 0;
	return 1;
}

/* Parses the gathered text as the URL's host (opaque for a scheme that is not special), and empties the buffer. */
static int
url_parse_host(
	struct url_parser *parser)
{
	struct wb_buffer host;
	int special;
	int error;

	/* The host's serialization. */
	special = url_is_special(parser);
	wb_buffer_init(&host);
	error = net_host_parse(wb_buffer_string(&parser->buffer), parser->buffer.length, !special, &host);
	wb_buffer_clear(&parser->buffer);
	if (error != 0) {
		wb_buffer_release(&host);
		return error;
	}

	/* It replaces the URL's. */
	wb_buffer_clear(&parser->url.host);
	error = wb_buffer_append(&parser->url.host, host.data, host.length);
	parser->url.has_host = 1;
	wb_buffer_release(&host);
	if (error != 0)
		return error;

	/* Succeeded: the URL has its host. */
	return 0;
}

/* Turns the parts into the URL's strings. */
static int
url_finish(
	struct url_parts *parts,
	struct net_url *url)
{
	struct wb_buffer path;
	const char *segment;
	size_t index;
	int error;

	/* The path: the opaque one, or each segment after a slash. */
	wb_buffer_init(&path);
	error = 0;
	if (parts->opaque_path) {
		error = wb_buffer_append(&path, parts->opaque.data, parts->opaque.length);
	} else {
		for (index = 0; error == 0 && index < parts->segments.count; index++) {
			segment = *(char **)wb_vector_at(&parts->segments, index);
			error = wb_buffer_printf(&path, "/%s", segment);
		}
	}

	/* The parts that are always there. */
	url->scheme = url_strdup(&parts->scheme);
	url->username = url_strdup(&parts->username);
	url->password = url_strdup(&parts->password);
	url->path = url_strdup(&path);
	url->port = parts->port;
	url->opaque_path = parts->opaque_path;
	wb_buffer_release(&path);

	/* The parts that may be missing. */
	url->host = NULL;
	if (parts->has_host)
		url->host = url_strdup(&parts->host);
	url->query = NULL;
	if (parts->has_query)
		url->query = url_strdup(&parts->query);
	url->fragment = NULL;
	if (parts->has_fragment)
		url->fragment = url_strdup(&parts->fragment);

	/* Any copy may have failed. */
	if (error != 0)
		return error;
	if (url->scheme == NULL || url->username == NULL || url->password == NULL || url->path == NULL)
		return ENOMEM;
	if (parts->has_host && url->host == NULL)
		return ENOMEM;
	if (parts->has_query && url->query == NULL)
		return ENOMEM;
	if (parts->has_fragment && url->fragment == NULL)
		return ENOMEM;

	/* Succeeded: the URL has its strings. */
	return 0;
}

/* Copies a buffer into a new string (an empty one for an empty buffer). */
static char *
url_strdup(
	const struct wb_buffer *buffer)
{
	char *copy;

	/* The bytes and a terminator. */
	copy = malloc(buffer->length + 1U);
	if (copy == NULL)
		return NULL;
	if (buffer->length != 0)
		memcpy(copy, buffer->data, buffer->length);
	copy[buffer->length] = '\0';

	/* The copy. */
	return copy;
}

/* Splits a URL's serialized path into the segments of the URL being parsed. */
static int
url_split_path(
	const struct net_url *url,
	struct url_parts *parts)
{
	const char *start;
	const char *slash;
	int error;

	/* The segments the parts had go. */
	url_clear_path(parts);

	/* An opaque path is kept whole. */
	if (url->opaque_path) {
		parts->opaque_path = 1;
		wb_buffer_clear(&parts->opaque);
		error = wb_buffer_append_string(&parts->opaque, url->path);
		return error;
	}

	/* Each segment after a slash. */
	error = 0;
	start = url->path;
	while (error == 0 && *start == '/') {
		start++;
		slash = strchr(start, '/');
		if (slash == NULL)
			slash = start + strlen(start);
		error = url_push_segment(parts, start, (size_t)(slash - start));
		start = slash;
	}

	/* A segment that could not be copied. */
	if (error != 0)
		return error;

	/* Succeeded: the path is split. */
	return 0;
}

/* Writes a URL's origin: scheme://host[:port] for the network schemes, a blob: URL's inner URL's, or null. */
static int
url_origin(
	const struct net_url *url,
	struct wb_buffer *out)
{
	struct net_url inner;
	int is_blob;
	int is_web;
	int is_file;
	int special;
	int error;

	/* A blob: URL's origin is its path's, when that is an http or https URL. */
	is_blob = url_named(url->scheme, "blob");
	if (is_blob) {
		error = net_url_parse(url->path, strlen(url->path), NULL, &inner);
		is_web = 0;
		if (error == 0) {
			is_web = url_named(inner.scheme, "http");
			is_web += url_named(inner.scheme, "https");
		}

		/* The inner URL's origin, or an opaque one. */
		if (is_web) {
			error = url_origin(&inner, out);
		} else {
			error = wb_buffer_append_string(out, "null");
		}

		/* The inner URL goes. */
		net_url_release(&inner);
		return error;
	}

	/* A tuple origin for the network schemes; an opaque one (null) otherwise. */
	special = url_special_scheme(url->scheme);
	is_file = url_named(url->scheme, "file");
	if (!special || is_file) {
		error = wb_buffer_append_string(out, "null");
		return error;
	}

	/* scheme://host, and the port when there is one. */
	error = wb_buffer_printf(out, "%s://%s", url->scheme, url->host);
	if (error == 0 && url->port >= 0)
		error = wb_buffer_printf(out, ":%d", url->port);
	if (error != 0)
		return error;

	/* Succeeded: the origin is written. */
	return 0;
}

/* Reports a hexadecimal digit's value, or -1 for another character. */
static int
url_hex(
	char digit)
{
	/* The three ranges of digits. */
	if (digit >= '0' && digit <= '9')
		return digit - '0';
	if (digit >= 'a' && digit <= 'f')
		return digit - 'a' + 10;
	if (digit >= 'A' && digit <= 'F')
		return digit - 'A' + 10;

	/* Not a digit. */
	return -1;
}

/* Tells whether a text is a name (a scheme or a host). */
static int
url_named(
	const char *text,
	const char *name)
{
	int differs;

	/* The two strings. */
	differs = strcmp(text, name);
	if (differs != 0)
		return 0;
	return 1;
}

/* Makes the User-Agent from the system's part of it. */
static void
url_agent_make(
	void *argument)
{
	const char *system;

	UNUSED_PARAMETER(argument);

	/* The names of the browsers it is compatible with around the system's, and its own name last. */
	system = wb_os_user_agent_system();
	snprintf(
		url_agent,
		sizeof(url_agent),
		"Mozilla/5.0 (%s) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/" WB_AGENT_FULL " Safari/537.36 " WB_AGENT_NAME "/" WB_AGENT_OWN_MINOR,
		system);
}

/* Makes the greasy brand's name from the major version: "Not", a separator, "A", another separator and "Brand". */
static void
url_grease_make(
	void *argument)
{
	static const char separators[] = { ' ', '(', ':', '-', '.', '/', ')', ';', '=', '?', '_' };
	unsigned seed;

	UNUSED_PARAMETER(argument);

	/* The two separators by the seed. */
	seed = WB_AGENT_MAJOR_NUMBER;
	snprintf(url_grease_name, sizeof(url_grease_name), "Not%cA%cBrand", separators[seed % 11U], separators[(seed + 1U) % 11U]);
}

/* Whether two parts of URLs are the same (a part one URL lacks is the same only as a part the other lacks). */
static int
url_same_part(
	const char *a,
	const char *b)
{
	if (a == NULL || b == NULL)
		return a == b;
	return strcmp(a, b) == 0;
}

/*
 * Whether a document whose URL is document may take target as its URL
 * without loading another document: the same scheme, user name, password,
 * host and port, and then any path and query for http and https, the same
 * path for file, and the same path and query for any other scheme (only
 * the fragment changes).  A document's origin goes with its URL, so a URL
 * of another origin is never one.
 */
int
net_url_rewritable(
	const struct net_url *document,
	const struct net_url *target)
{
	/* The parts of the origin, and the credentials. */
	if (!url_same_part(document->scheme, target->scheme) || !url_same_part(document->username, target->username) ||
	    !url_same_part(document->password, target->password) || !url_same_part(document->host, target->host) ||
	    document->port != target->port)
		return 0;

	/* A web URL: its path and query may change. */
	if (strcmp(target->scheme, "http") == 0 || strcmp(target->scheme, "https") == 0)
		return 1;

	/* Any other: the path stays, and the query too unless it is a local file. */
	if (document->opaque_path != target->opaque_path || !url_same_part(document->path, target->path))
		return 0;
	if (strcmp(target->scheme, "file") == 0)
		return 1;
	return url_same_part(document->query, target->query);
}

/*
 * Takes the fragment directive off a serialized URL, in place: the fragment
 * is cut at its first ":~:", and *directive takes a copy of what followed the
 * mark (NULL when there was none or it was empty).  The '#' stays, and a URL
 * whose fragment has no ":~:" is left alone.  Returns 0 or ENOMEM, on which
 * the URL is not changed.
 */
int
net_url_take_directive(
	char *url,
	char **directive)
{
	char *fragment;
	char *mark;
	char *copy;

	/* No directive unless one is found. */
	*directive = NULL;

	/* Only the fragment holds a directive. */
	fragment = strchr(url, '#');
	if (fragment == NULL)
		return 0;

	/* The mark that starts it, the first one. */
	mark = strstr(fragment + 1, ":~:");
	if (mark == NULL)
		return 0;

	/* What followed the mark, unless it is empty. */
	if (mark[3] != '\0') {
		copy = strdup(mark + 3);
		if (copy == NULL)
			return ENOMEM;

		/* The caller's to free. */
		*directive = copy;
	}

	/* The URL ends where the directive began. */
	*mark = '\0';

	/* Succeeded: the URL has no directive. */
	return 0;
}
