/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The name of a downloaded file and the way it is put in its folder.
 *
 * The name comes from the first of: the filename* and the filename of the
 * response's Content-Disposition, the download attribute of the link, the
 * last part of the URL's path, and "download".  Each is made safe before it
 * counts: only what follows the last separator is kept, a character that a
 * file system or a reader cannot take becomes "_", and leading dots and the
 * spaces and dots at the end are taken away.  A type gives a name without an
 * extension one, a name Windows reserves gets a "_" in front, and a long
 * name is cut between characters with its extension kept.
 *
 * The bytes are written to "name.part" and moved over an empty "name" made
 * for them, so no file that is there is written over.
 */

#include "storage/download-name.h"

#include "base/os-file.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The name of a file that nothing else names. */
#define DOWNLOAD_NAME_DEFAULT		"download"

/* The most bytes after the last dot that count as an extension, and that a cut name keeps. */
#define DOWNLOAD_EXTENSION_MAX		16U

/* The highest number a name is given: "name (999)". */
#define DOWNLOAD_NUMBER_MAX		999U

/*
 * The extension a media type gives a file whose name has none.
 */
struct download_extension {
	const char *type;
	const char *extension;
};

/* The types a name is completed for; anything else, and application/octet-stream, adds nothing.  Constant. */
static const struct download_extension download_extensions[] = {
	{ "application/pdf", "pdf" },
	{ "application/zip", "zip" },
	{ "application/gzip", "gz" },
	{ "application/x-tar", "tar" },
	{ "image/png", "png" },
	{ "image/jpeg", "jpg" },
	{ "image/gif", "gif" },
	{ "image/webp", "webp" },
	{ "image/svg+xml", "svg" },
	{ "audio/mpeg", "mp3" },
	{ "video/mp4", "mp4" },
	{ "video/webm", "webm" },
	{ "text/html", "html" },
	{ "text/css", "css" },
	{ "text/csv", "csv" },
	{ "application/json", "json" },
	{ "text/plain", "txt" }
};

/* The names Windows keeps for its devices, whatever extension follows them.  Constant. */
static const char *const download_reserved[] = {
	"con", "prn", "aux", "nul",
	"com1", "com2", "com3", "com4", "com5", "com6", "com7", "com8", "com9",
	"lpt1", "lpt2", "lpt3", "lpt4", "lpt5", "lpt6", "lpt7", "lpt8", "lpt9"
};

static int name_try_header(const struct wb_download_source *source, int extended, struct wb_buffer *name);
static int name_try_asked(const struct wb_download_source *source, struct wb_buffer *name);
static int name_try_url(const struct wb_download_source *source, struct wb_buffer *name);
static int name_disposition(const char *headers, size_t headers_length, int extended, struct wb_buffer *value, int *found);
static const char *name_parameter_value(const char *at, const char *end, struct wb_buffer *value, int *error);
static int name_extended(const struct wb_buffer *value, struct wb_buffer *decoded);
static int name_percent(const unsigned char *bytes, size_t length, struct wb_buffer *decoded);
static int name_hex_digit(int c);
static int name_decoded(const unsigned char *bytes, size_t length, struct wb_buffer *decoded);
static int name_is_utf8(const unsigned char *bytes, size_t length);
static int name_latin1(const unsigned char *bytes, size_t length, struct wb_buffer *decoded);
static int name_clean(const unsigned char *bytes, size_t length, struct wb_buffer *name);
static int name_allowed(uint32_t code_point);
static int name_is_broken(const unsigned char *bytes, size_t step, uint32_t code_point);
static int name_extension(const struct wb_download_source *source, struct wb_buffer *name);
static int name_has_extension(const struct wb_buffer *name);
static int name_reserved(struct wb_buffer *name);
static int name_cut(struct wb_buffer *name);
static size_t name_split(const char *name);
static int name_numbered(const char *folder, const char *name, unsigned number, int partial, struct wb_buffer *path);
static int name_plain(const char *name);
static int name_taken(const char *path);
static int name_same_text(const char *text, size_t length, const char *literal);
static int name_lower(int c);

/*
 * Makes the name a download is to have from what the web says of it.
 */
int
wb_download_name(
	const struct wb_download_source *source,
	struct wb_buffer *name)
{
	int error;

	/* Refuses a call with nothing to read or nowhere to answer. */
	if (source == NULL || name == NULL)
		return EINVAL;

	/* Starts with no name; each source below is taken only while there is none. */
	wb_buffer_clear(name);

	/* The server's extended name comes first. */
	error = name_try_header(source, 1, name);
	if (error != 0)
		return error;

	/* Then its plain name. */
	error = name_try_header(source, 0, name);
	if (error != 0)
		return error;

	/* Then what the link asked for. */
	error = name_try_asked(source, name);
	if (error != 0)
		return error;

	/* Then the last part of the URL's path. */
	error = name_try_url(source, name);
	if (error != 0)
		return error;

	/* A file nothing names is still a file. */
	if (name->length == 0) {
		error = wb_buffer_append_string(name, DOWNLOAD_NAME_DEFAULT);
		if (error != 0)
			return error;
	}

	/* A name without an extension gets the one its type tells. */
	error = name_extension(source, name);
	if (error != 0)
		return error;

	/* A device's name gets a mark in front. */
	error = name_reserved(name);
	if (error != 0)
		return error;

	/* A long name is cut to the room file systems have. */
	error = name_cut(name);
	if (error != 0)
		return error;

	/* A cut that left only a device's name is marked again; it is short then. */
	error = name_reserved(name);
	if (error != 0)
		return error;

	/* Succeeded: the name is safe to use. */
	return 0;
}

/*
 * Makes the folder and creates the ".part" file of the first free number.
 */
int
wb_download_begin(
	const char *folder,
	const char *name,
	struct wb_buffer *partial,
	FILE **file)
{
	struct wb_buffer final;
	unsigned number;
	int plain;
	int taken;
	int error;

	/* Refuses a call with nowhere to put the answer. */
	if (folder == NULL || partial == NULL || file == NULL)
		return EINVAL;
	*file = NULL;
	wb_buffer_clear(partial);

	/* Refuses a name that could put the file outside the folder. */
	plain = name_plain(name);
	if (!plain)
		return EINVAL;

	/* Makes the folder the file goes to. */
	error = wb_os_make_directories(folder);
	if (error != 0)
		return error;

	/* Takes the first number whose name and whose ".part" are both free. */
	wb_buffer_init(&final);
	error = EEXIST;
	for (number = 0; number <= DOWNLOAD_NUMBER_MAX; number++) {
		/* The name the download would end with must not be there. */
		error = name_numbered(folder, name, number, 0, &final);
		if (error != 0)
			break;
		taken = name_taken(wb_buffer_string(&final));
		if (taken) {
			error = EEXIST;
			continue;
		}

		/* The ".part" file is made new, which fails when one is there. */
		error = name_numbered(folder, name, number, 1, partial);
		if (error != 0)
			break;
		error = wb_os_file_create(wb_buffer_string(partial), file);
		if (error != EEXIST)
			break;
	}

	/* The path of the final name was only needed to look. */
	wb_buffer_release(&final);

	/* A failure names no file. */
	if (error != 0) {
		wb_buffer_clear(partial);
		return error;
	}

	/* Succeeded: the caller writes to the new ".part" file. */
	return 0;
}

/*
 * Moves a ".part" file to the first free name of its numbers.
 */
int
wb_download_finish(
	const char *folder,
	const char *name,
	const char *partial,
	struct wb_buffer *final_path)
{
	struct wb_buffer other;
	FILE *placeholder;
	unsigned number;
	int plain;
	int difference;
	int taken;
	int closed;
	int error;

	/* Refuses a call with nowhere to put the answer. */
	if (folder == NULL || partial == NULL || final_path == NULL)
		return EINVAL;
	wb_buffer_clear(final_path);

	/* Refuses a name that could put the file outside the folder. */
	plain = name_plain(name);
	if (!plain)
		return EINVAL;

	/* Takes the first number whose name can be made new. */
	wb_buffer_init(&other);
	error = EEXIST;
	for (number = 0; number <= DOWNLOAD_NUMBER_MAX; number++) {
		/* A number whose ".part" is someone else's is left to that download. */
		error = name_numbered(folder, name, number, 1, &other);
		if (error != 0)
			break;
		difference = strcmp(wb_buffer_string(&other), partial);
		if (difference != 0) {
			taken = name_taken(wb_buffer_string(&other));
			if (taken) {
				error = EEXIST;
				continue;
			}
		}

		/* Takes the final name by making it empty and new, so nothing there is written over. */
		error = name_numbered(folder, name, number, 0, final_path);
		if (error != 0)
			break;
		error = wb_os_file_create(wb_buffer_string(final_path), &placeholder);
		if (error == EEXIST)
			continue;
		if (error != 0)
			break;

		/* The place is held; the empty file is closed. */
		closed = fclose(placeholder);
		if (closed != 0)
			error = EIO;

		/* Moves the bytes over the place that was taken. */
		if (error == 0)
			error = wb_os_file_move(partial, wb_buffer_string(final_path));

		/* A move that failed leaves no empty file behind. */
		if (error != 0)
			(void)wb_os_file_remove(wb_buffer_string(final_path));
		break;
	}

	/* The other path was only needed to look. */
	wb_buffer_release(&other);

	/* A failure names no file. */
	if (error != 0) {
		wb_buffer_clear(final_path);
		return error;
	}

	/* Succeeded: the bytes are under their final name. */
	return 0;
}

/* Takes the name the Content-Disposition gives, its extended form or its plain one, when there is none yet. */
static int
name_try_header(
	const struct wb_download_source *source,
	int extended,
	struct wb_buffer *name)
{
	struct wb_buffer value;
	struct wb_buffer decoded;
	int found;
	int error;

	/* A name already taken stays, and there may be no headers. */
	if (name->length != 0 || source->headers == NULL)
		return 0;

	/* Reads the parameter. */
	wb_buffer_init(&value);
	wb_buffer_init(&decoded);
	found = 0;
	error = name_disposition(source->headers, source->headers_length, extended, &value, &found);

	/* Turns its bytes into text: the extended form says how, the plain one is read as it is written. */
	if (error == 0 && found) {
		if (extended)
			error = name_extended(&value, &decoded);
		else
			error = name_decoded(value.data, value.length, &decoded);
	}

	/* Makes it safe; an empty result leaves the name for the next source. */
	if (error == 0)
		error = name_clean(decoded.data, decoded.length, name);
	wb_buffer_release(&decoded);
	wb_buffer_release(&value);

	/* Reports a name that could not be made. */
	if (error != 0)
		return error;

	/* Succeeded: the source was tried. */
	return 0;
}

/* Takes the download attribute of the link, when there is no name yet. */
static int
name_try_asked(
	const struct wb_download_source *source,
	struct wb_buffer *name)
{
	int error;

	/* A name already taken stays, and the link may ask for none. */
	if (name->length != 0 || source->asked == NULL)
		return 0;

	/* Makes it safe. */
	error = name_clean((const unsigned char *)source->asked, strlen(source->asked), name);
	if (error != 0)
		return error;

	/* Succeeded: the source was tried. */
	return 0;
}

/* Takes the last part of the URL's path, percent-decoded, when there is no name yet. */
static int
name_try_url(
	const struct wb_download_source *source,
	struct wb_buffer *name)
{
	struct wb_buffer raw;
	struct wb_buffer decoded;
	const char *url;
	const char *end;
	const char *authority;
	const char *slash;
	const char *at;
	const char *segment;
	size_t url_length;
	int is_data;
	int is_blob;
	int error;

	/* A name already taken stays, and there may be no URL. */
	if (name->length != 0 || source->url == NULL)
		return 0;

	/* A data: or blob: URL holds no file's name. */
	url = source->url;
	url_length = strlen(url);
	is_data = 0;
	is_blob = 0;
	if (url_length >= 5U) {
		is_data = name_same_text(url, 5U, "data:");
		is_blob = name_same_text(url, 5U, "blob:");
	}
	if (is_data || is_blob)
		return 0;

	/* The path ends where a query or a fragment begins. */
	end = url + strcspn(url, "?#");

	/* The path begins at the first slash after the authority. */
	authority = wb_memmem(url, (size_t)(end - url), "://", 3U);
	if (authority == NULL)
		return 0;
	authority += 3;
	slash = memchr(authority, '/', (size_t)(end - authority));
	if (slash == NULL)
		return 0;

	/* The last part is what follows the last slash. */
	segment = slash + 1;
	for (at = slash + 1; at < end; at++) {
		if (*at == '/')
			segment = at + 1;
	}

	/* Decodes its percent escapes, then its bytes into text. */
	wb_buffer_init(&raw);
	wb_buffer_init(&decoded);
	error = name_percent((const unsigned char *)segment, (size_t)(end - segment), &raw);
	if (error == 0)
		error = name_decoded(raw.data, raw.length, &decoded);
	if (error == 0)
		error = name_clean(decoded.data, decoded.length, name);
	wb_buffer_release(&decoded);
	wb_buffer_release(&raw);

	/* Reports a name that could not be made. */
	if (error != 0)
		return error;

	/* Succeeded: the source was tried. */
	return 0;
}

/*
 * Finds the value of filename* (extended) or filename in the first
 * Content-Disposition line of the headers, without its quotes and escapes.
 * found is 1 when the parameter is there.
 */
static int
name_disposition(
	const char *headers,
	size_t headers_length,
	int extended,
	struct wb_buffer *value,
	int *found)
{
	const char *line;
	const char *stop;
	const char *end;
	const char *colon;
	const char *at;
	const char *start;
	const char *wanted;
	size_t name_length;
	size_t line_length;
	int same;
	int error;

	/* The parameter looked for. */
	wanted = "filename";
	if (extended)
		wanted = "filename*";

	/* Goes line by line to the disposition. */
	*found = 0;
	line = headers;
	end = headers + headers_length;
	at = NULL;
	stop = NULL;
	while (line < end) {
		stop = memchr(line, '\n', (size_t)(end - line));
		if (stop == NULL)
			stop = end;
		line_length = (size_t)(stop - line);

		/* A header's name runs to the colon. */
		colon = memchr(line, ':', line_length);
		if (colon != NULL) {
			same = name_same_text(line, (size_t)(colon - line), "content-disposition");
			if (same) {
				at = colon + 1;
				break;
			}
		}

		/* The next line. */
		line = stop + 1;
	}

	/* A response with no disposition names nothing. */
	if (at == NULL)
		return 0;

	/* The parameters follow the disposition, each after a semicolon. */
	at = memchr(at, ';', (size_t)(stop - at));
	while (at != NULL && at < stop) {
		/* Past the separators to the parameter's name. */
		while (at < stop && (*at == ';' || *at == ' ' || *at == '\t'))
			at++;
		start = at;
		while (at < stop && *at != '=' && *at != ';')
			at++;
		name_length = (size_t)(at - start);
		while (name_length > 0U && (start[name_length - 1U] == ' ' || start[name_length - 1U] == '\t'))
			name_length--;

		/* A word without a value is passed over. */
		if (at >= stop || *at != '=')
			continue;
		at++;
		while (at < stop && (*at == ' ' || *at == '\t'))
			at++;

		/* The one looked for is read; another is passed over with its value. */
		same = name_same_text(start, name_length, wanted);
		error = 0;
		if (same) {
			(void)name_parameter_value(at, stop, value, &error);
			if (error != 0)
				return error;
			*found = 1;
			return 0;
		}

		/* Another parameter. */
		at = name_parameter_value(at, stop, NULL, &error);
	}

	/* Succeeded: the parameter is not there. */
	return 0;
}

/*
 * Reads one parameter's value (a quoted one with its escapes, else up to a
 * semicolon without the space at its end) into value, or only passes over it
 * when value is NULL.  Returns where the next parameter is looked for.
 */
static const char *
name_parameter_value(
	const char *at,
	const char *end,
	struct wb_buffer *value,
	int *error)
{
	const char *start;
	const char *stop;

	/* A quoted value runs to its closing quote. */
	*error = 0;
	if (at < end && *at == '"') {
		at++;
		while (at < end && *at != '"') {
			/* A backslash takes the next byte as it is. */
			if (*at == '\\' && at + 1 < end)
				at++;
			if (value != NULL && *error == 0)
				*error = wb_buffer_append_byte(value, (unsigned char)*at);
			at++;
		}

		/* Past the quote and whatever follows it up to the separator. */
		while (at < end && *at != ';')
			at++;
		return at;
	}

	/* A plain value runs to a semicolon. */
	start = at;
	while (at < end && *at != ';')
		at++;

	/* The white space at its end is not part of it. */
	stop = at;
	while (stop > start && (stop[-1] == ' ' || stop[-1] == '\t' || stop[-1] == '\r'))
		stop--;
	if (value != NULL)
		*error = wb_buffer_append(value, start, (size_t)(stop - start));

	/* Succeeded: the next parameter follows. */
	return at;
}

/*
 * Turns an extended value, charset'language'percent-encoded, into text; a
 * form or a character set that is not read gives nothing.
 */
static int
name_extended(
	const struct wb_buffer *value,
	struct wb_buffer *decoded)
{
	struct wb_buffer raw;
	const unsigned char *first;
	const unsigned char *second;
	const unsigned char *end;
	size_t charset_length;
	int utf8;
	int latin1;
	int error;

	/* The character set and the language are each ended by a quote. */
	if (value->length == 0)
		return 0;
	end = value->data + value->length;
	first = memchr(value->data, '\'', value->length);
	if (first == NULL)
		return 0;
	second = memchr(first + 1, '\'', (size_t)(end - (first + 1)));
	if (second == NULL)
		return 0;

	/* Only UTF-8 and ISO-8859-1 are read. */
	charset_length = (size_t)(first - value->data);
	utf8 = name_same_text((const char *)value->data, charset_length, "utf-8");
	latin1 = name_same_text((const char *)value->data, charset_length, "iso-8859-1");
	if (!utf8 && !latin1)
		return 0;

	/* UTF-8 is the text itself; the cleaning finds what in it is broken. */
	if (utf8) {
		error = name_percent(second + 1, (size_t)(end - (second + 1)), decoded);
		if (error != 0)
			return error;

		/* Succeeded: the text is decoded. */
		return 0;
	}

	/* ISO-8859-1 gives one character a byte. */
	wb_buffer_init(&raw);
	error = name_percent(second + 1, (size_t)(end - (second + 1)), &raw);
	if (error == 0)
		error = name_latin1(raw.data, raw.length, decoded);
	wb_buffer_release(&raw);

	/* Reports a name that could not be made. */
	if (error != 0)
		return error;

	/* Succeeded: the text is decoded. */
	return 0;
}

/* Appends bytes with their %XX escapes undone; a percent with no two hex digits stands as it is. */
static int
name_percent(
	const unsigned char *bytes,
	size_t length,
	struct wb_buffer *decoded)
{
	size_t index;
	int high;
	int low;
	int error;
	unsigned char byte;

	/* Goes byte by byte. */
	index = 0;
	while (index < length) {
		byte = bytes[index];

		/* An escape of two hex digits is one byte. */
		high = -1;
		low = -1;
		if (byte == '%' && index + 2U < length) {
			high = name_hex_digit(bytes[index + 1U]);
			low = name_hex_digit(bytes[index + 2U]);
		}

		/* A whole escape takes three bytes. */
		if (high >= 0 && low >= 0) {
			byte = (unsigned char)(high * 16 + low);
			index += 3U;
		} else {
			index++;
		}

		/* Adds the byte. */
		error = wb_buffer_append_byte(decoded, byte);
		if (error != 0)
			return error;
	}

	/* Succeeded: the bytes are decoded. */
	return 0;
}

/* The value of a hex digit, or -1. */
static int
name_hex_digit(
	int c)
{
	/* The digits, then the letters of either case. */
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;

	/* Not a hex digit. */
	return -1;
}

/* Appends bytes as text: as they are when they are UTF-8, else one character a byte as ISO-8859-1. */
static int
name_decoded(
	const unsigned char *bytes,
	size_t length,
	struct wb_buffer *decoded)
{
	int utf8;
	int error;

	/* Decides how the bytes are written. */
	utf8 = name_is_utf8(bytes, length);
	if (utf8)
		error = wb_buffer_append(decoded, bytes, length);
	else
		error = name_latin1(bytes, length, decoded);

	/* Reports a name that could not be made. */
	if (error != 0)
		return error;

	/* Succeeded: the text is appended. */
	return 0;
}

/* Tells whether bytes are well-formed UTF-8. */
static int
name_is_utf8(
	const unsigned char *bytes,
	size_t length)
{
	uint32_t code_point;
	size_t index;
	size_t step;
	int broken;

	/* Each character in turn. */
	index = 0;
	while (index < length) {
		step = wb_utf8_decode(bytes + index, length - index, &code_point);
		broken = name_is_broken(bytes + index, step, code_point);
		if (broken)
			return 0;
		index += step;
	}

	/* Every character decoded. */
	return 1;
}

/* Appends bytes read as ISO-8859-1. */
static int
name_latin1(
	const unsigned char *bytes,
	size_t length,
	struct wb_buffer *decoded)
{
	size_t index;
	int error;

	/* Each byte is the code point of its value. */
	for (index = 0; index < length; index++) {
		error = wb_buffer_append_utf8(decoded, bytes[index]);
		if (error != 0)
			return error;
	}

	/* Succeeded: the text is appended. */
	return 0;
}

/*
 * Appends to an empty name the part of bytes after its last separator, made
 * safe.  The name stays empty when nothing but "_" would be left.
 */
static int
name_clean(
	const unsigned char *bytes,
	size_t length,
	struct wb_buffer *name)
{
	uint32_t code_point;
	size_t index;
	size_t start;
	size_t step;
	size_t dots;
	size_t marks;
	int broken;
	int allowed;
	int error;

	/* Only what follows the last separator is a file's name. */
	start = 0;
	for (index = 0; index < length; index++) {
		if (bytes[index] == '/' || bytes[index] == '\\')
			start = index + 1U;
	}

	/* Copies the characters, with what a name cannot hold replaced. */
	index = start;
	while (index < length) {
		step = wb_utf8_decode(bytes + index, length - index, &code_point);
		broken = name_is_broken(bytes + index, step, code_point);
		allowed = name_allowed(code_point);
		if (broken || !allowed)
			error = wb_buffer_append_byte(name, '_');
		else
			error = wb_buffer_append(name, bytes + index, step);
		if (error != 0)
			return error;
		index += step;
	}

	/* Nothing was there. */
	if (name->length == 0)
		return 0;

	/* The dots at the front, which would hide the file or climb out of the folder, are one "_". */
	dots = 0;
	while (dots < name->length && name->data[dots] == '.')
		dots++;
	if (dots > 0) {
		name->data[0] = '_';
		memmove(name->data + 1, name->data + dots, name->length - dots);
		name->length -= dots - 1U;
	}

	/* The spaces and dots at the end, which some systems drop, are taken away. */
	while (name->length > 0 && (name->data[name->length - 1U] == ' ' || name->data[name->length - 1U] == '.'))
		name->length--;
	name->data[name->length] = '\0';

	/* A name of nothing but "_" says nothing. */
	marks = 0;
	while (marks < name->length && name->data[marks] == '_')
		marks++;
	if (marks == name->length)
		wb_buffer_clear(name);

	/* Succeeded: the name is safe, or empty. */
	return 0;
}

/* Tells whether a character may stand in a file name on every system. */
static int
name_allowed(
	uint32_t code_point)
{
	/* The C0 controls, DEL and the C1 controls. */
	if (code_point < 0x20U || (code_point >= 0x7fU && code_point <= 0x9fU))
		return 0;

	/* The marks that turn or embed the direction of text. */
	if (code_point == 0x200eU || code_point == 0x200fU)
		return 0;
	if (code_point >= 0x202aU && code_point <= 0x202eU)
		return 0;
	if (code_point >= 0x2066U && code_point <= 0x2069U)
		return 0;

	/* The characters Windows refuses in a name (the separators are handled before). */
	if (code_point == ':' || code_point == '*' || code_point == '?')
		return 0;
	if (code_point == '"' || code_point == '<' || code_point == '>' || code_point == '|')
		return 0;

	/* It may stand. */
	return 1;
}

/* Tells whether what a decode gave stands for broken bytes (a U+FFFD written out is not broken). */
static int
name_is_broken(
	const unsigned char *bytes,
	size_t step,
	uint32_t code_point)
{
	int difference;

	/* Anything but the replacement character decoded. */
	if (code_point != WB_REPLACEMENT)
		return 0;

	/* The replacement character written in the bytes is itself. */
	if (step != 3U)
		return 1;
	difference = memcmp(bytes, "\xef\xbf\xbd", 3U);
	if (difference != 0)
		return 1;

	/* It is well formed. */
	return 0;
}

/* Gives a name without an extension the one its media type tells, when there is one. */
static int
name_extension(
	const struct wb_download_source *source,
	struct wb_buffer *name)
{
	const char *type;
	const char *end;
	const char *parameters;
	size_t index;
	size_t count;
	int has;
	int same;
	int error;

	/* A name with an extension keeps it. */
	has = name_has_extension(name);
	if (has || source->type == NULL)
		return 0;

	/* The type ends at its parameters, without the white space around it. */
	type = source->type;
	end = type + source->type_length;
	parameters = memchr(type, ';', source->type_length);
	if (parameters != NULL)
		end = parameters;
	while (type < end && (*type == ' ' || *type == '\t'))
		type++;
	while (end > type && (end[-1] == ' ' || end[-1] == '\t'))
		end--;

	/* Looks the type up. */
	count = sizeof(download_extensions) / sizeof(download_extensions[0]);
	for (index = 0; index < count; index++) {
		same = name_same_text(type, (size_t)(end - type), download_extensions[index].type);
		if (!same)
			continue;

		/* Adds the dot and the extension. */
		error = wb_buffer_append_byte(name, '.');
		if (error != 0)
			return error;
		error = wb_buffer_append_string(name, download_extensions[index].extension);
		if (error != 0)
			return error;
		break;
	}

	/* Succeeded: the name has what its type tells. */
	return 0;
}

/* Tells whether a name ends in a dot and 1 to 16 letters and digits. */
static int
name_has_extension(
	const struct wb_buffer *name)
{
	size_t index;
	size_t length;
	int c;

	/* Goes back from the end over letters and digits. */
	length = 0;
	index = name->length;
	while (index > 0) {
		c = name_lower(name->data[index - 1U]);
		if (!(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9'))
			break;
		index--;
		length++;
	}

	/* A dot, not the first byte, must stand before them. */
	if (index < 2U)
		return 0;
	if (name->data[index - 1U] != '.')
		return 0;
	if (length == 0 || length > DOWNLOAD_EXTENSION_MAX)
		return 0;

	/* It has one. */
	return 1;
}

/* Puts a "_" in front of a name whose part before the first dot is a device's name. */
static int
name_reserved(
	struct wb_buffer *name)
{
	const unsigned char *dot;
	size_t stem;
	size_t index;
	size_t count;
	int same;
	int error;

	/* The part before the first dot, without the spaces Windows drops. */
	stem = name->length;
	dot = memchr(name->data, '.', name->length);
	if (dot != NULL)
		stem = (size_t)(dot - name->data);
	while (stem > 0 && name->data[stem - 1U] == ' ')
		stem--;

	/* Looks it up among the devices. */
	count = sizeof(download_reserved) / sizeof(download_reserved[0]);
	for (index = 0; index < count; index++) {
		same = name_same_text((const char *)name->data, stem, download_reserved[index]);
		if (same)
			break;
	}

	/* An ordinary name stays as it is. */
	if (index == count)
		return 0;

	/* Makes room at the front and marks it. */
	error = wb_buffer_append_byte(name, '_');
	if (error != 0)
		return error;
	memmove(name->data + 1, name->data, name->length - 1U);
	name->data[0] = '_';

	/* Succeeded: the name no longer names a device. */
	return 0;
}

/* Cuts a name longer than the limit between characters, keeping its extension. */
static int
name_cut(
	struct wb_buffer *name)
{
	size_t dot;
	size_t tail;
	size_t keep;
	int error;

	/* A short name stays as it is. */
	if (name->length <= WB_DOWNLOAD_NAME_MAX)
		return 0;

	/* The extension is kept when it is short enough to be one. */
	tail = 0;
	for (dot = name->length - 1U; dot > 0; dot--) {
		if (name->data[dot] == '.')
			break;
	}
	if (dot > 0 && name->length - dot - 1U <= DOWNLOAD_EXTENSION_MAX)
		tail = name->length - dot;

	/* Cuts the rest, going back to the start of a character. */
	keep = WB_DOWNLOAD_NAME_MAX - tail;
	while (keep > 0 && (name->data[keep] & 0xc0U) == 0x80U)
		keep--;

	/* Without an extension the cut must not end in a space or a dot. */
	if (tail == 0) {
		while (keep > 0 && (name->data[keep - 1U] == ' ' || name->data[keep - 1U] == '.'))
			keep--;
	}

	/* Puts the extension after what is kept. */
	if (tail > 0)
		memmove(name->data + keep, name->data + dot, tail);
	name->length = keep + tail;
	name->data[name->length] = '\0';

	/* A name cut away to nothing is the default one. */
	if (name->length == 0) {
		error = wb_buffer_append_string(name, DOWNLOAD_NAME_DEFAULT);
		if (error != 0)
			return error;
	}

	/* Succeeded: the name fits. */
	return 0;
}

/*
 * The length of the part of a name a number goes after: up to the last dot,
 * or up to ".tar" before it; a dot at the front does not count.
 */
static size_t
name_split(
	const char *name)
{
	size_t length;
	size_t dot;
	int same;

	/* Goes back to the last dot. */
	length = strlen(name);
	for (dot = length; dot > 1U; dot--) {
		if (name[dot - 1U] == '.')
			break;
	}

	/* A name without one takes the number at its end. */
	if (dot <= 1U)
		return length;
	dot--;

	/* ".tar.gz" and its kind are one extension. */
	if (dot > 4U) {
		same = name_same_text(name + dot - 4U, 4U, ".tar");
		if (same)
			dot -= 4U;
	}

	/* The number goes before the extension. */
	return dot;
}

/* Replaces path with the folder, a separator, the numbered name and ".part" when partial. */
static int
name_numbered(
	const char *folder,
	const char *name,
	unsigned number,
	int partial,
	struct wb_buffer *path)
{
	size_t folder_length;
	size_t stem;
	int error;

	/* The folder, with a separator when it does not end with one (Windows takes "/" too). */
	wb_buffer_clear(path);
	folder_length = strlen(folder);
	error = wb_buffer_append(path, folder, folder_length);
	if (error != 0)
		return error;
	if (folder_length > 0 &&
	    folder[folder_length - 1U] != '/' &&
	    folder[folder_length - 1U] != '\\') {
		error = wb_buffer_append_byte(path, '/');
		if (error != 0)
			return error;
	}

	/* The name up to where the number goes. */
	stem = name_split(name);
	error = wb_buffer_append(path, name, stem);
	if (error != 0)
		return error;

	/* The number, and none for the first. */
	if (number > 0) {
		error = wb_buffer_printf(path, " (%u)", number);
		if (error != 0)
			return error;
	}

	/* The rest of the name. */
	error = wb_buffer_append_string(path, name + stem);
	if (error != 0)
		return error;

	/* The mark of an unfinished file. */
	if (partial) {
		error = wb_buffer_append_string(path, ".part");
		if (error != 0)
			return error;
	}

	/* Succeeded: the path is built. */
	return 0;
}

/* Tells whether a name is one file's own name: not empty, not "." or "..", with no separator. */
static int
name_plain(
	const char *name)
{
	int difference;
	const char *separator;

	/* There must be a name. */
	if (name == NULL || name[0] == '\0')
		return 0;

	/* The folder itself and the one above it are no file's name. */
	difference = strcmp(name, ".");
	if (difference == 0)
		return 0;
	difference = strcmp(name, "..");
	if (difference == 0)
		return 0;

	/* A separator would take the file elsewhere. */
	separator = strpbrk(name, "/\\");
	if (separator != NULL)
		return 0;

	/* It is one file's name. */
	return 1;
}

/*
 * Tells whether something is at a path: a file, a folder, or a link, even one
 * that reaches nothing.  Windows cannot tell, and the creation of the file
 * finds what is there.
 */
static int
name_taken(
	const char *path)
{
	int kind;
	int error;

	/* Looks at the name itself. */
	error = wb_os_file_kind(path, &kind);
	if (error != 0)
		return 0;

	/* Something is there. */
	return 1;
}

/* Tells whether a text is a lowercase ASCII literal, whatever the case of its letters. */
static int
name_same_text(
	const char *text,
	size_t length,
	const char *literal)
{
	size_t index;
	size_t literal_length;
	int c;

	/* The lengths must agree before a byte is compared. */
	literal_length = strlen(literal);
	if (literal_length != length)
		return 0;
	for (index = 0; index < length; index++) {
		c = name_lower((unsigned char)text[index]);
		if (c != (unsigned char)literal[index])
			return 0;
	}

	/* Every byte agreed. */
	return 1;
}

/* An ASCII capital in lower case; anything else as it is. */
static int
name_lower(
	int c)
{
	/* The capitals move to the small letters. */
	if (c >= 'A' && c <= 'Z')
		return c - 'A' + 'a';

	/* Anything else stays. */
	return c;
}
