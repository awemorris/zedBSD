/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The parts of a message (parts.h): a walk of its MIME structure that tells
 * each leaf in order, the bytes of a leaf decoded into a file, and the
 * message with its attachments taken out.
 *
 * The raw message is never copied; a part is offsets into it.  The
 * parameters of a field are read here, not by mime.c, whose reader takes a
 * semicolon inside quotes for a separator, and the continued and extended
 * forms of RFC 2231 are read too.
 */

#include "mail.h"
#include "mime-internal.h"
#include "parts.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The longest header field value, and the longest name before it is cleaned, with their NUL. */
#define PARTS_FIELD_MAX		8192U

/* The longest boundary taken, with its NUL (RFC 2046 allows 70). */
#define PARTS_BOUNDARY_MAX	200U

/* The most continuations of a parameter (RFC 2231). */
#define PARTS_CONTINUATIONS	100U

/* The bytes of a part written at once. */
#define PARTS_WRITE_MAX		65536U

/* The longest name of a file on a disk, and the longest ending of it kept when it is cut. */
#define PARTS_DISK_NAME_MAX	200U
#define PARTS_ENDING_MAX	16U

/*
 * The places a name is read with: a field of a header, one parameter of it,
 * the bytes of its continuations, and the words decoded.  One for a whole
 * walk, so that the depth of the walk does not take them on the stack.
 */
struct part_scratch {
	char field[PARTS_FIELD_MAX];
	char value[PARTS_FIELD_MAX];
	char bytes[PARTS_FIELD_MAX];
	char words[PARTS_FIELD_MAX];
};

/*
 * A walk of one message: the raw bytes, where the leaves found go and how
 * many there are, how many of them are attachments, and the places the names
 * are read with.
 */
struct part_walk {
	const char *raw;
	struct ml_part *parts;
	size_t capacity;
	size_t count;
	unsigned files;
	struct part_scratch *scratch;
};

/*
 * Where the decoded bytes of a part go: with a room they are written to a
 * descriptor as the room fills, without one they are only counted.  error is
 * the first failure of a write; nothing is written after it.
 */
struct part_output {
	unsigned char *room;
	size_t used;
	int descriptor;
	int64_t total;
	int error;
};

static int part_walk(struct part_walk *walk, size_t start, size_t end, size_t content, size_t content_end, int depth);
static int part_walk_multipart(struct part_walk *walk, const char *boundary, size_t body, size_t body_end, int depth);
static int part_delimiter(const char *raw, size_t at, size_t end, const char *boundary, size_t *line, size_t *after, int *closing);
static int part_boundary(struct part_walk *walk, const struct mime_part *mime, char *boundary, size_t room);
static int part_leaf(struct part_walk *walk, const struct mime_part *mime, size_t start, size_t end);
static int part_given_name(struct part_walk *walk, const struct mime_part *mime, char *name, size_t room);
static int part_name_from(struct part_walk *walk, const char *parameter, char *name, size_t room, int *there);
static int part_extended_name(struct part_walk *walk, const char *parameter, char *name, size_t room, int *there);
static int part_convert_name(struct part_walk *walk, const char *charset, size_t length, char *name, size_t room);
static const char *part_charset(const char *value, char *charset, size_t room);
static size_t part_percent_decode(const char *value, char *bytes, size_t room);
static int part_parameter(const char *field, const char *name, char *value, size_t room, int *extended);
static const char *part_parameter_value(const char *at, char *value, size_t room);
static size_t part_text_clean(const char *bytes, size_t length, char *clean, size_t room);
static size_t part_character(const unsigned char *bytes, size_t length, unsigned long *code_point);
static int part_shown(unsigned long code_point);
static void part_decode(const char *bytes, size_t length, int encoding, struct part_output *output);
static void part_decode_base64(const char *bytes, size_t length, struct part_output *output);
static void part_decode_quoted(const char *bytes, size_t length, struct part_output *output);
static void part_output_bytes(struct part_output *output, const char *bytes, size_t length);
static void part_output_flush(struct part_output *output);
static int part_base64_value(int c);
static int part_hex(int c);
static size_t part_header_without_content(const char *header, size_t length, char *rest);
static int part_same_name(const char *a, const char *b, size_t length);
static int part_lower(int c);

/*
 * Reads the leaves of a message in order, at most capacity and
 * ML_PARTS_MAX of them.  A message that cannot be read well still gives
 * what it could.  Returns 0 or ENOMEM.
 */
int
ml_parts_read(
	const char *raw,
	size_t length,
	struct ml_part *parts,
	size_t capacity,
	size_t *count)
{
	struct part_walk walk;
	int error;

	/* The walk, with the places it reads names with. */
	*count = 0;
	memset(&walk, 0, sizeof(walk));
	walk.raw = raw;
	walk.parts = parts;
	walk.capacity = capacity;
	if (walk.capacity > ML_PARTS_MAX)
		walk.capacity = ML_PARTS_MAX;
	walk.scratch = malloc(sizeof(*walk.scratch));
	if (walk.scratch == NULL)
		return ENOMEM;

	/* The whole message is the first part. */
	error = part_walk(&walk, 0U, length, 0U, length, 0);
	free(walk.scratch);
	if (error != 0)
		return error;

	/* Succeeded: the leaves are told. */
	*count = walk.count;
	return 0;
}

/*
 * Writes the decoded bytes of a part to a descriptor.  Returns 0, ENOMEM,
 * or the errno value of the write that failed.
 */
int
ml_part_write(
	const char *raw,
	const struct ml_part *part,
	int descriptor)
{
	struct part_output output;

	/* The room the bytes are gathered in. */
	memset(&output, 0, sizeof(output));
	output.descriptor = descriptor;
	output.room = malloc(PARTS_WRITE_MAX);
	if (output.room == NULL)
		return ENOMEM;

	/* The bytes, decoded as they go, and what is left of the last room. */
	part_decode(raw + part->body, part->body_length, part->encoding, &output);
	part_output_flush(&output);
	free(output.room);
	if (output.error != 0)
		return output.error;

	/* Succeeded: the part is in the file. */
	return 0;
}

/*
 * Makes a name of a part fit to be the name of a file: no directory, no
 * control or direction marks, valid UTF-8, at most PARTS_DISK_NAME_MAX
 * bytes, keeping a short ending when it is cut.  Returns 0, or EINVAL for a
 * room below PARTS_DISK_NAME_MAX + 1.
 */
int
ml_parts_file_name(
	const char *name,
	char *safe,
	size_t size)
{
	char ending[PARTS_ENDING_MAX + 1U];
	const char *dot;
	size_t total;
	size_t ending_length;
	size_t head;
	size_t index;
	int differs_dot;
	int differs_dots;

	/* A room that cannot hold every name is refused. */
	if (size < PARTS_DISK_NAME_MAX + 1U)
		return EINVAL;

	/* The name, cleaned, with its whole length. */
	total = part_text_clean(name, strlen(name), safe, PARTS_DISK_NAME_MAX + 1U);

	/* A name too long is cut so that a short ending after its last dot stays. */
	if (total > PARTS_DISK_NAME_MAX) {
		ending_length = 0;
		dot = strrchr(name, '.');
		if (dot != NULL && dot != name) {
			ending_length = part_text_clean(dot, strlen(dot), ending, sizeof(ending));
			if (ending_length > PARTS_ENDING_MAX)
				ending_length = 0;
		}

		/* The head again, shorter by the ending, then the ending after it. */
		if (ending_length != 0U) {
			(void)part_text_clean(name, strlen(name), safe, PARTS_DISK_NAME_MAX + 1U - ending_length);
			head = strlen(safe);
			memcpy(safe + head, ending, ending_length + 1U);
		}
	}

	/* A separator would name a directory. */
	for (index = 0; safe[index] != '\0'; index++) {
		if (safe[index] == '/')
			safe[index] = '_';
	}

	/* An empty name and the two names of directories are not names of files. */
	differs_dot = strcmp(safe, ".");
	differs_dots = strcmp(safe, "..");
	if (safe[0] == '\0' || differs_dot == 0 || differs_dots == 0) {
		safe[0] = '_';
		safe[1] = '\0';
	}

	/* Succeeded: the name is safe. */
	return 0;
}

/*
 * Makes the same message without its attachments: the bytes of each leaf
 * that is a file, with the line of its boundary, are left out.  A message
 * that is only one file keeps its header fields without those of its
 * content.  Returns 0 with the bytes (the caller frees them), or ENOMEM.
 */
int
ml_parts_without_files(
	const char *raw,
	size_t length,
	char **rest,
	size_t *rest_length)
{
	struct ml_part *parts;
	struct mime_part mime;
	char *kept;
	size_t count;
	size_t used;
	size_t at;
	size_t index;
	int error;

	/* Nothing yet. */
	*rest = NULL;
	*rest_length = 0;

	/* The leaves of the message. */
	parts = malloc(ML_PARTS_MAX * sizeof(*parts));
	if (parts == NULL)
		return ENOMEM;
	error = ml_parts_read(raw, length, parts, ML_PARTS_MAX, &count);
	if (error != 0) {
		free(parts);
		return error;
	}

	/* Room for the whole message, a line end or two that may be added, and a NUL. */
	kept = malloc(length + 5U);
	if (kept == NULL) {
		free(parts);
		return ENOMEM;
	}

	/* A message that is one file keeps its other header fields and no body. */
	used = 0;
	if (count == 1U && parts[0].file && parts[0].start == 0U && parts[0].end == length) {
		(void)ml_mime_split(raw, length, &mime);
		used = part_header_without_content(mime.header, mime.header_length, kept);
		if (used != 0U && kept[used - 1U] != '\n') {
			memcpy(kept + used, "\r\n", 2U);
			used += 2U;
		}

		/* The empty line that ends the header. */
		memcpy(kept + used, "\r\n", 2U);
		used += 2U;
	} else {
		/* What lies between the files that are left out. */
		at = 0;
		for (index = 0; index < count; index++) {
			if (!parts[index].file)
				continue;
			memcpy(kept + used, raw + at, parts[index].start - at);
			used += parts[index].start - at;
			at = parts[index].end;
		}

		/* The end of the message. */
		memcpy(kept + used, raw + at, length - at);
		used += length - at;
	}

	/* The message that remains. */
	free(parts);
	kept[used] = '\0';
	*rest = kept;
	*rest_length = used;

	/* Succeeded: the attachments are gone. */
	return 0;
}

/*
 * Walks one part: from start to end is the part with its boundary line, from
 * content to content_end what is between its boundaries.  A multipart is
 * walked inside; anything else is a leaf.
 */
static int
part_walk(
	struct part_walk *walk,
	size_t start,
	size_t end,
	size_t content,
	size_t content_end,
	int depth)
{
	struct mime_part mime;
	char boundary[PARTS_BOUNDARY_MAX];
	size_t body;
	int multipart;
	int found;
	int error;

	/* The header fields of the part and what they say of it. */
	(void)ml_mime_split(walk->raw + content, content_end - content, &mime);
	ml_mime_part_describe(&mime);

	/* A leaf is told. */
	multipart = strncmp(mime.type, "multipart/", 10U);
	if (multipart != 0) {
		error = part_leaf(walk, &mime, start, end);
		if (error != 0)
			return error;
		return 0;
	}

	/* A multipart too deep, or without a boundary, is not read inside. */
	if (depth >= ML_PARTS_DEPTH_MAX)
		return 0;
	found = part_boundary(walk, &mime, boundary, sizeof(boundary));
	if (!found)
		return 0;

	/* The parts between its boundaries. */
	body = (size_t)(mime.body - walk->raw);
	error = part_walk_multipart(walk, boundary, body, body + mime.body_length, depth);
	if (error != 0)
		return error;

	/* Succeeded: the multipart is walked. */
	return 0;
}

/* Walks each part of a multipart body between the lines of its boundary. */
static int
part_walk_multipart(
	struct part_walk *walk,
	const char *boundary,
	size_t body,
	size_t body_end,
	int depth)
{
	size_t line;
	size_t after;
	size_t next_line;
	size_t next_after;
	size_t part_end;
	size_t content_end;
	int closing;
	int next_closing;
	int found;
	int next_found;
	int error;

	/* The first boundary line; what comes before it is not a part. */
	found = part_delimiter(walk->raw, body, body_end, boundary, &line, &after, &closing);

	/* Each part from after a boundary line to the next one. */
	while (found && !closing && walk->count < walk->capacity) {
		next_found = part_delimiter(walk->raw, after, body_end, boundary, &next_line, &next_after, &next_closing);

		/* The line end before the next boundary belongs to the boundary; without one the part is the rest. */
		part_end = body_end;
		content_end = body_end;
		if (next_found) {
			part_end = next_line;
			content_end = next_line;
			if (content_end > after && walk->raw[content_end - 1U] == '\n') {
				content_end--;
				if (content_end > after && walk->raw[content_end - 1U] == '\r')
					content_end--;
			}
		}

		/* The part, walked in its turn. */
		error = part_walk(walk, line, part_end, after, content_end, depth + 1);
		if (error != 0)
			return error;

		/* On to the next boundary line. */
		found = next_found;
		if (next_found) {
			line = next_line;
			after = next_after;
			closing = next_closing;
		}
	}

	/* Succeeded: every part is walked. */
	return 0;
}

/*
 * Finds the next line of a boundary from at (the start of a line) to end:
 * "--boundary", then spaces and tabs or "--" and the line's end.  Reports
 * where the line starts, where the line after it starts and whether it closes
 * the multipart.  Returns 1 when found.
 */
static int
part_delimiter(
	const char *raw,
	size_t at,
	size_t end,
	const char *boundary,
	size_t *line,
	size_t *after,
	int *closing)
{
	const char *newline;
	size_t boundary_length;
	size_t position;
	size_t mark;
	int differs;
	int closes;

	/* Each line from at. */
	boundary_length = strlen(boundary);
	position = at;
	while (position < end) {
		/* The two hyphens and the boundary at the start of the line. */
		differs = 1;
		if (end - position >= boundary_length + 2U && raw[position] == '-' && raw[position + 1U] == '-')
			differs = memcmp(raw + position + 2U, boundary, boundary_length);

		/* A line with them is one when nothing else follows, but the two hyphens that close. */
		if (differs == 0) {
			mark = position + 2U + boundary_length;
			closes = 0;
			if (end - mark >= 2U && raw[mark] == '-' && raw[mark + 1U] == '-') {
				closes = 1;
				mark += 2U;
			}

			/* Spaces, tabs and the CR before the line's end. */
			while (mark < end && (raw[mark] == ' ' || raw[mark] == '\t'))
				mark++;
			if (mark < end && raw[mark] == '\r')
				mark++;

			/* The line's end, or the end of the body. */
			if (mark == end || raw[mark] == '\n') {
				if (mark < end)
					mark++;
				*line = position;
				*after = mark;
				*closing = closes;
				return 1;
			}
		}

		/* The next line. */
		newline = memchr(raw + position, '\n', end - position);
		if (newline == NULL)
			break;
		position = (size_t)(newline - raw) + 1U;
	}

	/* No further boundary line. */
	return 0;
}

/* Reads the boundary of a multipart from its Content-Type; returns 1 when there is one. */
static int
part_boundary(
	struct part_walk *walk,
	const struct mime_part *mime,
	char *boundary,
	size_t room)
{
	int found;
	int extended;

	/* The field and its parameter, whole even with a semicolon inside quotes. */
	found = ml_mime_field(mime->header, mime->header_length, "content-type", walk->scratch->field, sizeof(walk->scratch->field));
	if (!found)
		return 0;
	found = part_parameter(walk->scratch->field, "boundary", boundary, room, &extended);
	if (!found || boundary[0] == '\0')
		return 0;

	/* There is one. */
	return 1;
}

/* Adds a leaf: its type and place, its name, its kind and its decoded size. */
static int
part_leaf(
	struct part_walk *walk,
	const struct mime_part *mime,
	size_t start,
	size_t end)
{
	struct part_output counted;
	struct ml_part *part;
	char content_id[8];
	int forwarded;
	int picture;
	int words;
	int plain;
	int html;
	int calendar;
	int image;
	int has_id;
	int error;

	/* No more than there is room for. */
	if (walk->count >= walk->capacity)
		return 0;

	/* Its type and place. */
	part = &walk->parts[walk->count];
	memset(part, 0, sizeof(*part));
	(void)snprintf(part->type, sizeof(part->type), "%s", mime->type);
	(void)snprintf(part->charset, sizeof(part->charset), "%s", mime->charset);
	part->encoding = (int)mime->encoding;
	part->start = start;
	part->end = end;
	part->body = (size_t)(mime->body - walk->raw);
	part->body_length = mime->body_length;

	/* The name it gives itself, empty for none. */
	error = part_given_name(walk, mime, part->name, sizeof(part->name));
	if (error != 0)
		return error;

	/* What kind of leaf it is. */
	forwarded = strcmp(part->type, "message/rfc822");
	image = strncmp(part->type, "image/", 6U);
	plain = strcmp(part->type, "text/plain");
	html = strcmp(part->type, "text/html");
	calendar = strcmp(part->type, "text/calendar");
	has_id = ml_mime_field(mime->header, mime->header_length, "content-id", content_id, sizeof(content_id));
	picture = 0;
	if (image == 0 && has_id && content_id[0] != '\0' && !mime->attachment)
		picture = 1;
	words = 0;
	if ((plain == 0 || html == 0 || calendar == 0) && !mime->attachment && part->name[0] == '\0')
		words = 1;

	/* A forwarded message is a file; a picture of the words and the words are not. */
	part->file = 1;
	if (forwarded != 0 && picture) {
		part->file = 0;
		part->image = 1;
	} else if (forwarded != 0 && words) {
		part->file = 0;
	}

	/* A file without a name is numbered among the files. */
	if (part->file) {
		walk->files++;
		if (part->name[0] == '\0') {
			if (forwarded == 0)
				(void)snprintf(part->name, sizeof(part->name), "Attachment %u.eml", walk->files);
			else
				(void)snprintf(part->name, sizeof(part->name), "Attachment %u", walk->files);
		}
	}

	/* How many bytes it holds once decoded. */
	memset(&counted, 0, sizeof(counted));
	part_decode(walk->raw + part->body, part->body_length, part->encoding, &counted);
	part->size = counted.total;
	walk->count++;

	/* Succeeded: the leaf is told. */
	return 0;
}

/* Reads the name a part gives itself: the file name of its disposition, else the name of its type. */
static int
part_given_name(
	struct part_walk *walk,
	const struct mime_part *mime,
	char *name,
	size_t room)
{
	int found;
	int there;
	int error;

	/* Nothing yet. */
	name[0] = '\0';
	there = 0;

	/* The disposition's file name. */
	found = ml_mime_field(mime->header, mime->header_length, "content-disposition", walk->scratch->field, sizeof(walk->scratch->field));
	if (found) {
		error = part_name_from(walk, "filename", name, room, &there);
		if (error != 0)
			return error;
		if (there)
			return 0;
	}

	/* The type's name. */
	found = ml_mime_field(mime->header, mime->header_length, "content-type", walk->scratch->field, sizeof(walk->scratch->field));
	if (found) {
		error = part_name_from(walk, "name", name, room, &there);
		if (error != 0)
			return error;
	}

	/* Succeeded: the name, if any, is read. */
	return 0;
}

/*
 * Reads a name from the field in the scratch: its extended form, else its
 * continuations, else the plain form with its encoded words.  there tells
 * that one of them was given.
 */
static int
part_name_from(
	struct part_walk *walk,
	const char *parameter,
	char *name,
	size_t room,
	int *there)
{
	int extended;
	int found;
	int error;

	/* The extended forms. */
	error = part_extended_name(walk, parameter, name, room, there);
	if (error != 0)
		return error;
	if (*there)
		return 0;

	/* The plain form, whose encoded words are decoded. */
	found = part_parameter(walk->scratch->field, parameter, walk->scratch->value, sizeof(walk->scratch->value), &extended);
	if (!found)
		return 0;
	*there = 1;
	error = ml_mime_words(walk->scratch->value, walk->scratch->words, sizeof(walk->scratch->words));
	if (error != 0)
		return error;
	(void)part_text_clean(walk->scratch->words, strlen(walk->scratch->words), name, room);

	/* Succeeded: the name is read. */
	return 0;
}

/*
 * Reads a name in the extended form "X*" or in continuations "X*0", "X*1"
 * and so on (RFC 2231); the bytes of all of them are joined before they are
 * made UTF-8, as a character may be split between two.
 */
static int
part_extended_name(
	struct part_walk *walk,
	const char *parameter,
	char *name,
	size_t room,
	int *there)
{
	char key[64];
	char charset[64];
	const char *value;
	size_t used;
	size_t length;
	unsigned index;
	int extended;
	int found;
	int error;

	/* Nothing yet. */
	*there = 0;
	charset[0] = '\0';
	used = 0;

	/* The single extended form, "X*". */
	(void)snprintf(key, sizeof(key), "%s*", parameter);
	found = part_parameter(walk->scratch->field, key, walk->scratch->value, sizeof(walk->scratch->value), &extended);
	if (found) {
		value = part_charset(walk->scratch->value, charset, sizeof(charset));
		used = part_percent_decode(value, walk->scratch->bytes, sizeof(walk->scratch->bytes));
		*there = 1;
		error = part_convert_name(walk, charset, used, name, room);
		if (error != 0)
			return error;
		return 0;
	}

	/* The continuations, up to the first number that is missing. */
	for (index = 0; index < PARTS_CONTINUATIONS; index++) {
		(void)snprintf(key, sizeof(key), "%s*%u", parameter, index);
		found = part_parameter(walk->scratch->field, key, walk->scratch->value, sizeof(walk->scratch->value), &extended);
		if (!found)
			break;

		/* The first may name the character set. */
		value = walk->scratch->value;
		if (index == 0U && extended)
			value = part_charset(value, charset, sizeof(charset));

		/* Its bytes after those before. */
		if (extended) {
			used += part_percent_decode(value, walk->scratch->bytes + used, sizeof(walk->scratch->bytes) - used);
		} else {
			length = strlen(value);
			if (length > sizeof(walk->scratch->bytes) - 1U - used)
				length = sizeof(walk->scratch->bytes) - 1U - used;
			memcpy(walk->scratch->bytes + used, value, length);
			used += length;
		}

		/* The name is given. */
		*there = 1;
	}

	/* No continuation. */
	if (!*there)
		return 0;
	error = part_convert_name(walk, charset, used, name, room);
	if (error != 0)
		return error;

	/* Succeeded: the name is read. */
	return 0;
}

/* Turns the bytes gathered for a name from its character set into clean UTF-8. */
static int
part_convert_name(
	struct part_walk *walk,
	const char *charset,
	size_t length,
	char *name,
	size_t room)
{
	struct mime_text text;
	int error;

	/* The bytes in UTF-8. */
	memset(&text, 0, sizeof(text));
	error = ml_mime_to_utf8(walk->scratch->bytes, length, charset, &text);
	if (error != 0) {
		free(text.bytes);
		return error;
	}

	/* What can be shown of them. */
	name[0] = '\0';
	if (text.bytes != NULL)
		(void)part_text_clean(text.bytes, text.length, name, room);
	free(text.bytes);

	/* Succeeded: the name is UTF-8. */
	return 0;
}

/* Takes the leading "charset'language'" off an extended value; reports the rest and the charset (empty for none). */
static const char *
part_charset(
	const char *value,
	char *charset,
	size_t room)
{
	const char *first;
	const char *second;
	size_t length;

	/* Both quotes, or the value is all text. */
	charset[0] = '\0';
	first = strchr(value, '\'');
	if (first == NULL)
		return value;
	second = strchr(first + 1, '\'');
	if (second == NULL)
		return value;

	/* The charset before the first. */
	length = (size_t)(first - value);
	if (length >= room)
		length = room - 1U;
	memcpy(charset, value, length);
	charset[length] = '\0';

	/* What follows the second. */
	return second + 1;
}

/* Decodes "%XX" into bytes; a "%" without two digits stays.  Returns how many bytes. */
static size_t
part_percent_decode(
	const char *value,
	char *bytes,
	size_t room)
{
	size_t used;
	size_t index;
	int high;
	int low;

	/* Each byte, or the byte its two digits name. */
	used = 0;
	for (index = 0; value[index] != '\0' && used + 1U < room; index++) {
		high = -1;
		low = -1;
		if (value[index] == '%' && value[index + 1U] != '\0') {
			high = part_hex((unsigned char)value[index + 1U]);
			if (high >= 0)
				low = part_hex((unsigned char)value[index + 2U]);
		}

		/* A byte named by its digits. */
		if (high >= 0 && low >= 0) {
			bytes[used] = (char)(high * 16 + low);
			used++;
			index += 2U;
			continue;
		}

		/* The byte itself. */
		bytes[used] = value[index];
		used++;
	}

	/* How many bytes there are. */
	return used;
}

/*
 * Finds a parameter of a field: after the value before the first semicolon,
 * each "name = value", a quoted value with its escapes.  It is found under
 * its name or under its name with a final "*"; extended tells that the
 * name ends in "*".  Returns 1 when it is there.
 */
static int
part_parameter(
	const char *field,
	const char *name,
	char *value,
	size_t room,
	int *extended)
{
	const char *at;
	const char *start;
	size_t name_length;
	size_t length;
	size_t wanted;
	int same;

	/* Past the value before the parameters. */
	at = strchr(field, ';');
	wanted = strlen(name);
	while (at != NULL && *at != '\0') {
		/* The next name, after the separators. */
		while (*at == ';' || *at == ' ' || *at == '\t')
			at++;
		start = at;
		while (*at != '\0' && *at != '=' && *at != ';')
			at++;
		name_length = (size_t)(at - start);
		while (name_length > 0U && (start[name_length - 1U] == ' ' || start[name_length - 1U] == '\t'))
			name_length--;

		/* A word without a value is passed over. */
		if (*at != '=')
			continue;
		at++;
		while (*at == ' ' || *at == '\t')
			at++;

		/* Is it the one looked for, with or without the final "*"? */
		same = 0;
		if (name_length == wanted)
			same = part_same_name(start, name, wanted);
		else if (name_length == wanted + 1U && start[wanted] == '*')
			same = part_same_name(start, name, wanted);

		/* Its value is read, or passed over. */
		if (same) {
			(void)part_parameter_value(at, value, room);
			length = name_length;
			*extended = 0;
			if (length > 0U && start[length - 1U] == '*')
				*extended = 1;
			return 1;
		}

		/* Another parameter: past its value. */
		at = part_parameter_value(at, NULL, 0U);
	}

	/* Not there. */
	return 0;
}

/*
 * Reads one value of a parameter (a quoted one with its escapes, else up to
 * a semicolon without the spaces at its end) into a room, or only passes over
 * it when there is no room.  Returns where the next parameter is looked for.
 */
static const char *
part_parameter_value(
	const char *at,
	char *value,
	size_t room)
{
	size_t used;

	/* A quoted value, up to its closing quote. */
	used = 0;
	if (*at == '"') {
		at++;
		while (*at != '\0' && *at != '"') {
			/* A backslash takes the next byte as it is. */
			if (*at == '\\' && at[1] != '\0')
				at++;
			if (value != NULL && used + 1U < room) {
				value[used] = *at;
				used++;
			}

			/* The next byte. */
			at++;
		}

		/* Past the quote and whatever follows it up to the separator. */
		while (*at != '\0' && *at != ';')
			at++;
	} else {
		/* A plain value up to a semicolon. */
		while (*at != '\0' && *at != ';') {
			if (value != NULL && used + 1U < room) {
				value[used] = *at;
				used++;
			}

			/* The next byte. */
			at++;
		}

		/* Without the spaces at its end. */
		while (used > 0U && value != NULL && (value[used - 1U] == ' ' || value[used - 1U] == '\t'))
			used--;
	}

	/* The end of the text read. */
	if (value != NULL)
		value[used] = '\0';
	return at;
}

/*
 * Copies the characters of a text that may be shown into a room, cut between
 * characters: broken bytes, control characters and the marks of direction are
 * left out.  Returns the length of the whole cleaned text.
 */
static size_t
part_text_clean(
	const char *bytes,
	size_t length,
	char *clean,
	size_t room)
{
	unsigned long code_point;
	size_t index;
	size_t used;
	size_t total;
	size_t step;
	int shown;
	int full;

	/* Each character in turn. */
	used = 0;
	total = 0;
	full = 0;
	index = 0;
	while (index < length) {
		/* A byte that starts no character is left out. */
		step = part_character((const unsigned char *)bytes + index, length - index, &code_point);
		if (step == 0U) {
			index++;
			continue;
		}

		/* A character that is shown goes in while there is room. */
		shown = part_shown(code_point);
		if (shown) {
			if (!full && used + step + 1U <= room) {
				memcpy(clean + used, bytes + index, step);
				used += step;
			} else {
				full = 1;
			}

			total += step;
		}

		/* The next character. */
		index += step;
	}

	/* The text's end. */
	clean[used] = '\0';
	return total;
}

/* Reads one UTF-8 character; returns its bytes, or 0 when the bytes are not one. */
static size_t
part_character(
	const unsigned char *bytes,
	size_t length,
	unsigned long *code_point)
{
	unsigned long value;
	unsigned long least;
	size_t size;
	size_t index;

	/* The size the first byte tells. */
	if (bytes[0] < 0x80U) {
		*code_point = bytes[0];
		return 1U;
	}

	/* The longer forms; a byte that starts none is not a character. */
	if ((bytes[0] & 0xe0U) == 0xc0U) {
		size = 2U;
		value = bytes[0] & 0x1fU;
		least = 0x80UL;
	} else if ((bytes[0] & 0xf0U) == 0xe0U) {
		size = 3U;
		value = bytes[0] & 0x0fU;
		least = 0x800UL;
	} else if ((bytes[0] & 0xf8U) == 0xf0U) {
		size = 4U;
		value = bytes[0] & 0x07U;
		least = 0x10000UL;
	} else {
		return 0U;
	}

	/* The bytes that follow it. */
	if (length < size)
		return 0U;
	for (index = 1U; index < size; index++) {
		if ((bytes[index] & 0xc0U) != 0x80U)
			return 0U;
		value = (value << 6) | (bytes[index] & 0x3fU);
	}

	/* A longer form of a smaller character, a surrogate and what is past Unicode are not characters. */
	if (value < least || value > 0x10ffffUL)
		return 0U;
	if (value >= 0xd800UL && value <= 0xdfffUL)
		return 0U;

	/* One character. */
	*code_point = value;
	return size;
}

/* Tells whether a character may be in a name: not a control and not a mark that turns the direction of text. */
static int
part_shown(
	unsigned long code_point)
{
	/* The C0 controls, DEL and the C1 controls. */
	if (code_point < 0x20UL || (code_point >= 0x7fUL && code_point <= 0x9fUL))
		return 0;

	/* The marks that turn or embed the direction of text. */
	if (code_point == 0x061cUL || code_point == 0x200eUL || code_point == 0x200fUL)
		return 0;
	if (code_point >= 0x202aUL && code_point <= 0x202eUL)
		return 0;
	if (code_point >= 0x2066UL && code_point <= 0x2069UL)
		return 0;

	/* It may be shown. */
	return 1;
}

/* Decodes the bytes of a part by its transfer encoding into an output. */
static void
part_decode(
	const char *bytes,
	size_t length,
	int encoding,
	struct part_output *output)
{
	/* Each encoding by its own reader. */
	if (encoding == MIME_ENCODING_BASE64)
		part_decode_base64(bytes, length, output);
	else if (encoding == MIME_ENCODING_QUOTED)
		part_decode_quoted(bytes, length, output);
	else
		part_output_bytes(output, bytes, length);
}

/* Decodes base64: what is not of its alphabet is passed over, "=" ends it. */
static void
part_decode_base64(
	const char *bytes,
	size_t length,
	struct part_output *output)
{
	unsigned long group;
	char decoded[3];
	size_t index;
	int count;
	int value;

	/* Four characters make three bytes. */
	group = 0;
	count = 0;
	for (index = 0; index < length; index++) {
		if (bytes[index] == '=')
			break;
		value = part_base64_value((unsigned char)bytes[index]);
		if (value < 0)
			continue;
		group = (group << 6) | (unsigned long)value;
		count++;
		if (count == 4) {
			decoded[0] = (char)((group >> 16) & 0xffU);
			decoded[1] = (char)((group >> 8) & 0xffU);
			decoded[2] = (char)(group & 0xffU);
			part_output_bytes(output, decoded, 3U);
			group = 0;
			count = 0;
		}
	}

	/* The bytes of a last group that is cut short. */
	if (count == 2) {
		decoded[0] = (char)((group >> 4) & 0xffU);
		part_output_bytes(output, decoded, 1U);
	} else if (count == 3) {
		decoded[0] = (char)((group >> 10) & 0xffU);
		decoded[1] = (char)((group >> 2) & 0xffU);
		part_output_bytes(output, decoded, 2U);
	}
}

/* Decodes quoted-printable: "=XX", a soft line break "=" at a line's end, and anything else as it is. */
static void
part_decode_quoted(
	const char *bytes,
	size_t length,
	struct part_output *output)
{
	char byte;
	size_t index;
	int high;
	int low;

	/* Each byte. */
	for (index = 0; index < length; index++) {
		if (bytes[index] == '=') {
			/* A soft line break, with or without its CR. */
			if (index + 1U < length && bytes[index + 1U] == '\n') {
				index++;
				continue;
			}

			/* With its CR. */
			if (index + 2U < length && bytes[index + 1U] == '\r' && bytes[index + 2U] == '\n') {
				index += 2U;
				continue;
			}

			/* Two digits name a byte; anything else stands as itself. */
			high = -1;
			low = -1;
			if (index + 2U < length) {
				high = part_hex((unsigned char)bytes[index + 1U]);
				low = part_hex((unsigned char)bytes[index + 2U]);
			}

			/* A byte by its digits. */
			if (high >= 0 && low >= 0) {
				byte = (char)(high * 16 + low);
				part_output_bytes(output, &byte, 1U);
				index += 2U;
				continue;
			}
		}

		/* The byte itself. */
		part_output_bytes(output, bytes + index, 1U);
	}
}

/* Adds decoded bytes to an output, writing the room out each time it fills. */
static void
part_output_bytes(
	struct part_output *output,
	const char *bytes,
	size_t length)
{
	size_t space;

	/* Counted only. */
	output->total += (int64_t)length;
	if (output->room == NULL)
		return;

	/* Into the room, and out of it as often as it fills. */
	while (length > 0U && output->error == 0) {
		space = PARTS_WRITE_MAX - output->used;
		if (space > length)
			space = length;
		memcpy(output->room + output->used, bytes, space);
		output->used += space;
		bytes += space;
		length -= space;
		if (output->used == PARTS_WRITE_MAX)
			part_output_flush(output);
	}
}

/* Writes what the room holds, again after an interruption, the rest after a short write. */
static void
part_output_flush(
	struct part_output *output)
{
	size_t at;
	ssize_t written;

	/* Nothing to write once a write failed. */
	at = 0;
	while (at < output->used && output->error == 0) {
		written = write(output->descriptor, output->room + at, output->used - at);
		if (written < 0) {
			if (errno != EINTR)
				output->error = errno;
			continue;
		}

		/* A write that takes nothing would never finish. */
		if (written == 0) {
			output->error = EIO;
			continue;
		}

		/* What is left to write. */
		at += (size_t)written;
	}

	/* The room is free again. */
	output->used = 0;
}

/* Reports a base64 character's value, or -1 for one not of the alphabet. */
static int
part_base64_value(
	int c)
{
	/* The letters, the digits and the two signs. */
	if (c >= 'A' && c <= 'Z')
		return c - 'A';
	if (c >= 'a' && c <= 'z')
		return c - 'a' + 26;
	if (c >= '0' && c <= '9')
		return c - '0' + 52;
	if (c == '+')
		return 62;
	if (c == '/')
		return 63;

	/* Not of the alphabet. */
	return -1;
}

/* Reports a hexadecimal digit's value, or -1. */
static int
part_hex(
	int c)
{
	/* A digit or a letter of either case. */
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;

	/* Not a digit. */
	return -1;
}

/*
 * Copies a header without the fields that describe the content
 * (Content-Type, Content-Disposition, Content-Transfer-Encoding), each with
 * the lines that continue it.  Returns how many bytes are kept.
 */
static size_t
part_header_without_content(
	const char *header,
	size_t length,
	char *rest)
{
	static const char *const dropped[3] = {
		"content-type:", "content-disposition:", "content-transfer-encoding:"
	};
	const char *newline;
	size_t line;
	size_t next;
	size_t used;
	size_t name_length;
	size_t index;
	int dropping;
	int same;

	/* Each line, with the continuations of a field going with it. */
	used = 0;
	dropping = 0;
	line = 0;
	while (line < length) {
		/* The line's end. */
		newline = memchr(header + line, '\n', length - line);
		next = length;
		if (newline != NULL)
			next = (size_t)(newline - header) + 1U;

		/* A line that starts a field decides for it and its continuations. */
		if (header[line] != ' ' && header[line] != '\t') {
			dropping = 0;
			for (index = 0; index < 3U; index++) {
				name_length = strlen(dropped[index]);
				same = 0;
				if (next - line >= name_length)
					same = part_same_name(header + line, dropped[index], name_length);
				if (same)
					dropping = 1;
			}
		}

		/* A kept line is copied. */
		if (!dropping) {
			memcpy(rest + used, header + line, next - line);
			used += next - line;
		}

		/* The next line. */
		line = next;
	}

	/* How many bytes are kept. */
	return used;
}

/* Tells whether the first length bytes of two texts are the same in any case (neither is shorter than length). */
static int
part_same_name(
	const char *a,
	const char *b,
	size_t length)
{
	size_t index;
	int left;
	int right;

	/* Each byte in lower case. */
	for (index = 0; index < length; index++) {
		left = part_lower((unsigned char)a[index]);
		right = part_lower((unsigned char)b[index]);
		if (left != right)
			return 0;
	}

	/* The same. */
	return 1;
}

/* Reports an ASCII capital made small, anything else as it is. */
static int
part_lower(
	int c)
{
	/* A capital. */
	if (c >= 'A' && c <= 'Z')
		return c - 'A' + 'a';

	/* Anything else. */
	return c;
}
