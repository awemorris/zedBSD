/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The table-of-contents format of pax -o listopt=.
 *
 * The format is a printf format with the escapes of the printf utility
 * and these additions: a (keyword) between the flags and the conversion
 * letter names the field the conversion takes its value from, and the
 * letters T (a time), M (the mode as ls shows it), D (a device), F (a
 * path name) and L (a path name, with the contents of a symbolic link).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <time.h>

#include "userland/base/pax/archive.h"

/* The most characters of flags, width or precision that one conversion may carry. */
#define SPEC_MAX 24U

/* The format of %T when it names no other. */
#define DEFAULT_TIME_FORMAT "%b %e %H:%M %Y"

/* How a header field holds its value. */
enum field_kind {
	FIELD_STRING,
	FIELD_OCTAL,
	FIELD_TYPE
};

/*
 * One field of the ustar header, or of the cpio header, that a keyword
 * can name.
 *
 * A cpio field with no ustar field of the same meaning has no place in a
 * ustar or pax header, and has no value there.
 */
struct field_spec {
	const char *name;
	size_t offset;
	size_t length;
	enum field_kind kind;
};

/*
 * One conversion of the format, as it is parsed.
 *
 * It is filled by parse_conversion and read by the code that writes the
 * conversion, and lives for the length of one conversion.
 */
struct conversion {
	char flags[SPEC_MAX];
	char width[SPEC_MAX];
	char precision[SPEC_MAX];
	int has_precision;
	char letter;
	const char *keywords;		/* the text inside the parentheses, or NULL */
	size_t keywords_length;
};

/* The fields of the ustar header, by the names of the standard. */
static const struct field_spec header_fields[] = {
	{ "name", offsetof(struct tar_header, name), sizeof(((struct tar_header *)0)->name), FIELD_STRING },
	{ "mode", offsetof(struct tar_header, mode), sizeof(((struct tar_header *)0)->mode), FIELD_OCTAL },
	{ "uid", offsetof(struct tar_header, uid), sizeof(((struct tar_header *)0)->uid), FIELD_OCTAL },
	{ "gid", offsetof(struct tar_header, gid), sizeof(((struct tar_header *)0)->gid), FIELD_OCTAL },
	{ "size", offsetof(struct tar_header, size), sizeof(((struct tar_header *)0)->size), FIELD_OCTAL },
	{ "mtime", offsetof(struct tar_header, mtime), sizeof(((struct tar_header *)0)->mtime), FIELD_OCTAL },
	{ "chksum", offsetof(struct tar_header, checksum), sizeof(((struct tar_header *)0)->checksum), FIELD_OCTAL },
	{ "typeflag", offsetof(struct tar_header, type), 1, FIELD_TYPE },
	{ "linkname", offsetof(struct tar_header, linkname), sizeof(((struct tar_header *)0)->linkname), FIELD_STRING },
	{ "magic", offsetof(struct tar_header, magic), sizeof(((struct tar_header *)0)->magic), FIELD_STRING },
	{ "version", offsetof(struct tar_header, version), sizeof(((struct tar_header *)0)->version), FIELD_STRING },
	{ "uname", offsetof(struct tar_header, uname), sizeof(((struct tar_header *)0)->uname), FIELD_STRING },
	{ "gname", offsetof(struct tar_header, gname), sizeof(((struct tar_header *)0)->gname), FIELD_STRING },
	{ "devmajor", offsetof(struct tar_header, devmajor), sizeof(((struct tar_header *)0)->devmajor), FIELD_OCTAL },
	{ "devminor", offsetof(struct tar_header, devminor), sizeof(((struct tar_header *)0)->devminor), FIELD_OCTAL },
	{ "prefix", offsetof(struct tar_header, prefix), sizeof(((struct tar_header *)0)->prefix), FIELD_STRING },
	{ NULL, 0, 0, FIELD_STRING }
};

/*
 * The fields of the cpio header that have no ustar field of the same
 * meaning.  The others (c_mode, c_uid, c_gid, c_mtime and c_filesize) are
 * taken from the field the ustar header holds of the same meaning.
 */
static const char *const cpio_only_fields[] = {
	"c_magic", "c_dev", "c_ino", "c_nlink", "c_rdev", "c_namesize", "magic_cpio", NULL
};

/* The keywords of the extended header that a member may have no record of. */
static const char *const extended_keywords[] = {
	"atime", "charset", "comment", "hdrcharset", "linkpath", "path", NULL
};

static int render_format(const char *format, const struct list_member *member, FILE *output);
static const char *parse_conversion(const char *cursor, struct conversion *conversion);
static int write_conversion(const struct conversion *conversion, const struct list_member *member, FILE *output);
static void build_spec(const struct conversion *conversion, char *spec, size_t size);
static int write_string(const struct conversion *conversion, const char *text, FILE *output);
static int write_number(const struct conversion *conversion, int is_signed, uint64_t number, FILE *output);
static int write_time(const struct conversion *conversion, const struct list_member *member, FILE *output);
static int write_mode(const struct conversion *conversion, const struct list_member *member, FILE *output);
static int write_device(const struct conversion *conversion, const struct list_member *member, FILE *output);
static int write_path(const struct conversion *conversion, const struct list_member *member, int with_link, FILE *output);
static int single_keyword(const struct conversion *conversion, char *keyword, size_t size);
static int keyword_is_known(const char *keyword);
static const struct field_spec *find_field(const char *keyword);
static char *keyword_text(const struct list_member *member, const char *keyword, uint64_t *number);
static uint64_t parse_octal_field(const char *field, size_t length);
static uint64_t parse_decimal_text(const char *text);
static size_t escape_length(const char *cursor, char *character);

/*
 * Writes a member by a -o listopt format, without the newline that follows
 * it.  With no member the format is only checked.  Returns 0, or -1 for a
 * format with an unclosed parenthesis, an unknown keyword or conversion.
 */
int
listopt_render(
	const char *format,
	const struct list_member *member,
	FILE *output)
{
	int error;

	/* Walks the format, writing each piece of it. */
	error = render_format(format, member, output);
	return error;
}

/* Walks a format, writing its text and its conversions, or only checking them. */
static int
render_format(
	const char *format,
	const struct list_member *member,
	FILE *output)
{
	const char *cursor;
	struct conversion conversion;
	char character;
	size_t consumed;
	int error;

	/* Takes the format a piece at a time. */
	cursor = format;
	while (*cursor != '\0') {
		/* A backslash starts an escape sequence of the printf utility. */
		if (*cursor == '\\') {
			consumed = escape_length(cursor, &character);
			cursor += consumed;
			if (member != NULL)
				fputc(character, output);
			continue;
		}

		/* Any other text is written as it is. */
		if (*cursor != '%') {
			if (member != NULL)
				fputc(*cursor, output);
			cursor++;
			continue;
		}

		/* A conversion: flags, width, precision, (keyword) and a letter. */
		cursor = parse_conversion(cursor + 1, &conversion);
		if (cursor == NULL)
			return -1;
		if (conversion.letter == '%') {
			if (member != NULL)
				fputc('%', output);
			continue;
		}

		/* Writes the value of the conversion, or checks that it names a field there is. */
		error = write_conversion(&conversion, member, output);
		if (error != 0)
			return -1;
	}

	/* Succeeded: the whole format was taken. */
	return 0;
}

/*
 * Reads what follows a percent sign: flags, a width, a precision, the
 * (keyword) and the conversion letter.  Returns the place after the
 * letter, or NULL when the conversion is not well formed.
 */
static const char *
parse_conversion(
	const char *cursor,
	struct conversion *conversion)
{
	size_t length;
	const char *close;

	/* Starts with nothing. */
	memset(conversion, 0, sizeof(*conversion));

	/* The flags. */
	length = 0;
	while (*cursor != '\0' && strchr("-+ #0", *cursor) != NULL) {
		if (length + 1 >= SPEC_MAX)
			return NULL;
		conversion->flags[length++] = *cursor;
		cursor++;
	}

	/* The width: digits only, a * has no argument to take it from. */
	length = 0;
	while (*cursor >= '0' && *cursor <= '9') {
		if (length + 1 >= SPEC_MAX)
			return NULL;
		conversion->width[length++] = *cursor;
		cursor++;
	}

	/* The precision. */
	if (*cursor == '.') {
		conversion->has_precision = 1;
		cursor++;
		length = 0;
		while (*cursor >= '0' && *cursor <= '9') {
			if (length + 1 >= SPEC_MAX)
				return NULL;
			conversion->precision[length++] = *cursor;
			cursor++;
		}
	}

	/* The keyword, in parentheses. */
	if (*cursor == '(') {
		close = strchr(cursor + 1, ')');
		if (close == NULL)
			return NULL;
		conversion->keywords = cursor + 1;
		conversion->keywords_length = (size_t)(close - cursor - 1);
		cursor = close + 1;
	}

	/* The conversion letter. */
	if (*cursor == '\0')
		return NULL;
	conversion->letter = *cursor;
	cursor++;

	/* Succeeded: the conversion was read. */
	return cursor;
}

/* Writes one conversion of a member, or checks it when there is no member. */
static int
write_conversion(
	const struct conversion *conversion,
	const struct list_member *member,
	FILE *output)
{
	char keyword[128];
	char *text;
	uint64_t number;
	int error;
	char letter;

	/* The letters of the standard that are not printf's. */
	letter = conversion->letter;
	if (letter == 'T')
		return write_time(conversion, member, output);
	if (letter == 'M')
		return write_mode(conversion, member, output);
	if (letter == 'D')
		return write_device(conversion, member, output);
	if (letter == 'F')
		return write_path(conversion, member, 0, output);
	if (letter == 'L')
		return write_path(conversion, member, 1, output);

	/* The letters of printf take their value from the field the keyword names. */
	if (strchr("diouxXcs", letter) == NULL)
		return -1;
	if (conversion->keywords == NULL)
		return -1;
	error = single_keyword(conversion, keyword, sizeof(keyword));
	if (error != 0)
		return -1;
	if (!keyword_is_known(keyword))
		return -1;

	/* With no member the format is only checked. */
	if (member == NULL)
		return 0;
	number = 0;
	text = keyword_text(member, keyword, &number);
	if (text == NULL)
		return -1;

	/* Writes the value as the letter says. */
	if (letter == 's') {
		error = write_string(conversion, text, output);
	} else if (letter == 'c') {
		error = write_string(conversion, text, output);
	} else if (letter == 'd' || letter == 'i') {
		error = write_number(conversion, 1, number, output);
	} else {
		error = write_number(conversion, 0, number, output);
	}
	free(text);
	return error;
}

/* Builds the printf specification of a conversion, up to its letter. */
static void
build_spec(
	const struct conversion *conversion,
	char *spec,
	size_t size)
{
	const char *dot;

	/* The flags, the width and, when there is one, the precision. */
	dot = conversion->has_precision ? "." : "";
	(void)snprintf(spec, size, "%%%s%s%s%s", conversion->flags, conversion->width, dot, conversion->precision);
}

/* Writes a string, or the first character of it for c, with the flags, width and precision of a conversion. */
static int
write_string(
	const struct conversion *conversion,
	const char *text,
	FILE *output)
{
	char spec[5 * SPEC_MAX];
	char full[5 * SPEC_MAX + 8];
	int written;

	/* The specification as far as the letter. */
	build_spec(conversion, spec, sizeof(spec));

	/* A c conversion writes one character, a space when the value is empty. */
	if (conversion->letter == 'c') {
		(void)snprintf(full, sizeof(full), "%%%s%sc", conversion->flags, conversion->width);
		written = fprintf(output, full, text[0] == '\0' ? ' ' : text[0]);
		return written < 0 ? -1 : 0;
	}

	/* Any other letter writes the text as a string. */
	(void)snprintf(full, sizeof(full), "%ss", spec);
	written = fprintf(output, full, text);
	return written < 0 ? -1 : 0;
}

/* Writes a number with the flags, width and precision of a conversion. */
static int
write_number(
	const struct conversion *conversion,
	int is_signed,
	uint64_t number,
	FILE *output)
{
	char spec[5 * SPEC_MAX];
	char full[5 * SPEC_MAX + 8];
	int written;

	/* The specification as far as the letter, with the length of a long long. */
	build_spec(conversion, spec, sizeof(spec));
	(void)snprintf(full, sizeof(full), "%sll%c", spec, conversion->letter);

	/* Writes the number as the letter says. */
	if (is_signed)
		written = fprintf(output, full, (long long)number);
	else
		written = fprintf(output, full, (unsigned long long)number);
	return written < 0 ? -1 : 0;
}

/* Writes %T: a time as strftime shows it, the modification time by default. */
static int
write_time(
	const struct conversion *conversion,
	const struct list_member *member,
	FILE *output)
{
	char keyword[128];
	char subformat[128];
	const char *equals;
	size_t keyword_length;
	size_t length;
	char *text;
	char buffer[256];
	struct conversion as_string;
	uint64_t number;
	time_t seconds;
	struct tm *broken;
	int error;

	/* The keyword and the format of the time, which each have a default. */
	strcpy(keyword, "mtime");
	strcpy(subformat, DEFAULT_TIME_FORMAT);
	if (conversion->keywords != NULL) {
		equals = memchr(conversion->keywords, '=', conversion->keywords_length);
		keyword_length = conversion->keywords_length;
		if (equals != NULL)
			keyword_length = (size_t)(equals - conversion->keywords);
		if (keyword_length >= sizeof(keyword))
			return -1;
		if (keyword_length != 0) {
			memcpy(keyword, conversion->keywords, keyword_length);
			keyword[keyword_length] = '\0';
		}
		if (equals != NULL) {
			length = conversion->keywords_length - keyword_length - 1;
			if (length >= sizeof(subformat))
				return -1;
			memcpy(subformat, equals + 1, length);
			subformat[length] = '\0';
		}
	}
	if (!keyword_is_known(keyword))
		return -1;

	/* With no member the format is only checked. */
	if (member == NULL)
		return 0;

	/* The time, as the keyword says, in local time. */
	number = 0;
	text = keyword_text(member, keyword, &number);
	if (text == NULL)
		return -1;
	free(text);
	seconds = (time_t)number;
	broken = localtime(&seconds);
	buffer[0] = '\0';
	if (broken != NULL)
		(void)strftime(buffer, sizeof(buffer), subformat, broken);

	/* Writes it with the flags, width and precision as a string. */
	as_string = *conversion;
	as_string.letter = 's';
	error = write_string(&as_string, buffer, output);
	return error;
}

/* Writes %M: the mode as ls shows it, with the type of the member as its first character. */
static int
write_mode(
	const struct conversion *conversion,
	const struct list_member *member,
	FILE *output)
{
	static const char permission_letters[] = "rwxrwxrwx";
	char keyword[128];
	char text[11];
	char *value;
	uint64_t mode;
	unsigned bit;
	char type;
	int error;

	/* The keyword defaults to the mode. */
	strcpy(keyword, "mode");
	if (conversion->keywords != NULL) {
		error = single_keyword(conversion, keyword, sizeof(keyword));
		if (error != 0)
			return -1;
	}
	if (!keyword_is_known(keyword))
		return -1;

	/* With no member the format is only checked. */
	if (member == NULL)
		return 0;
	mode = 0;
	value = keyword_text(member, keyword, &mode);
	if (value == NULL)
		return -1;
	free(value);

	/* The type letter, as ls shows it; ls has no letter for a hard link. */
	type = member->header->type;
	text[0] = '-';
	if (type == '5')
		text[0] = 'd';
	else if (type == '2')
		text[0] = 'l';
	else if (type == '6')
		text[0] = 'p';
	else if (type == '3')
		text[0] = 'c';
	else if (type == '4')
		text[0] = 'b';

	/* The nine permission bits, owner first. */
	for (bit = 0; bit < 9U; bit++) {
		text[bit + 1U] = '-';
		if ((mode & (0400U >> bit)) != 0U)
			text[bit + 1U] = permission_letters[bit];
	}

	/* The set-ID and sticky bits replace the execute letter of their class. */
	if ((mode & 04000U) != 0U)
		text[3] = (mode & 0100U) != 0U ? 's' : 'S';
	if ((mode & 02000U) != 0U)
		text[6] = (mode & 0010U) != 0U ? 's' : 'S';
	if ((mode & 01000U) != 0U)
		text[9] = (mode & 0001U) != 0U ? 't' : 'T';
	text[10] = '\0';

	/* Writes it as a string. */
	error = write_string(conversion, text, output);
	return error;
}

/*
 * Writes %D: the major and minor numbers of a device, in the form
 * "major,minor"; for any other member the value of the keyword as a number,
 * or a space when there is no keyword.
 */
static int
write_device(
	const struct conversion *conversion,
	const struct list_member *member,
	FILE *output)
{
	char keyword[128];
	char text[64];
	char *value;
	uint64_t number;
	uint64_t major;
	uint64_t minor;
	int error;
	char type;
	struct conversion as_number;

	/* A keyword, when given, has to be one there is. */
	if (conversion->keywords != NULL) {
		error = single_keyword(conversion, keyword, sizeof(keyword));
		if (error != 0)
			return -1;
		if (!keyword_is_known(keyword))
			return -1;
	}

	/* With no member the format is only checked. */
	if (member == NULL)
		return 0;

	/* A block or character special file shows its device numbers. */
	type = member->header->type;
	if (type == '3' || type == '4') {
		major = parse_octal_field(member->header->devmajor, sizeof(member->header->devmajor));
		minor = parse_octal_field(member->header->devminor, sizeof(member->header->devminor));
		(void)snprintf(text, sizeof(text), "%u,%u", (unsigned)major, (unsigned)minor);
		error = write_string(conversion, text, output);
		return error;
	}

	/* Any other member shows the keyword as an unsigned number, or a space. */
	if (conversion->keywords == NULL) {
		error = write_string(conversion, " ", output);
		return error;
	}
	number = 0;
	value = keyword_text(member, keyword, &number);
	if (value == NULL)
		return -1;
	free(value);
	as_number = *conversion;
	as_number.letter = 'u';
	error = write_number(&as_number, 0, number, output);
	return error;
}

/*
 * Writes %F, the path name, or %L, the path name followed by " -> " and the
 * contents of a symbolic link.  The path name is the keywords' non-empty
 * values joined by slashes; with no keywords it is the name of the member.
 */
static int
write_path(
	const struct conversion *conversion,
	const struct list_member *member,
	int with_link,
	FILE *output)
{
	char *joined;
	char *piece;
	char keyword[128];
	const char *cursor;
	const char *comma;
	size_t length;
	size_t used;
	size_t capacity;
	uint64_t number;
	char *text;
	int error;

	/* Checks every keyword of the list there is. */
	if (conversion->keywords != NULL) {
		cursor = conversion->keywords;
		for (;;) {
			comma = memchr(cursor, ',', conversion->keywords_length - (size_t)(cursor - conversion->keywords));
			length = comma == NULL ? conversion->keywords_length - (size_t)(cursor - conversion->keywords) : (size_t)(comma - cursor);
			if (length == 0 || length >= sizeof(keyword))
				return -1;
			memcpy(keyword, cursor, length);
			keyword[length] = '\0';
			if (!keyword_is_known(keyword))
				return -1;
			if (comma == NULL)
				break;
			cursor = comma + 1;
		}
	}

	/* With no member the format is only checked. */
	if (member == NULL)
		return 0;

	/* With no keywords the path is the member's name. */
	if (conversion->keywords == NULL) {
		joined = strdup(member->name);
		if (joined == NULL)
			return -1;
	} else {
		/* Joins the non-empty values of the keywords with slashes. */
		capacity = 1;
		joined = malloc(capacity);
		if (joined == NULL)
			return -1;
		joined[0] = '\0';
		used = 0;
		cursor = conversion->keywords;
		for (;;) {
			comma = memchr(cursor, ',', conversion->keywords_length - (size_t)(cursor - conversion->keywords));
			length = comma == NULL ? conversion->keywords_length - (size_t)(cursor - conversion->keywords) : (size_t)(comma - cursor);
			memcpy(keyword, cursor, length);
			keyword[length] = '\0';
			number = 0;
			text = keyword_text(member, keyword, &number);
			if (text == NULL) {
				free(joined);
				return -1;
			}
			if (text[0] != '\0') {
				capacity = used + strlen(text) + 3;
				piece = realloc(joined, capacity);
				if (piece == NULL) {
					free(text);
					free(joined);
					return -1;
				}
				joined = piece;
				if (used != 0)
					joined[used++] = '/';
				strcpy(joined + used, text);
				used += strlen(text);
			}
			free(text);
			if (comma == NULL)
				break;
			cursor = comma + 1;
		}
	}

	/* A symbolic link shows what it holds after its name. */
	if (with_link && member->header->type == '2') {
		capacity = strlen(joined) + strlen(member->linkname) + 5;
		piece = malloc(capacity);
		if (piece == NULL) {
			free(joined);
			return -1;
		}
		(void)snprintf(piece, capacity, "%s -> %s", joined, member->linkname);
		free(joined);
		joined = piece;
	}

	/* Writes it as a string. */
	error = write_string(conversion, joined, output);
	free(joined);
	return error;
}

/* Copies the one keyword of a conversion; returns 0, or -1 when it is empty or too long. */
static int
single_keyword(
	const struct conversion *conversion,
	char *keyword,
	size_t size)
{
	/* A keyword has a name that fits. */
	if (conversion->keywords_length == 0 || conversion->keywords_length >= size)
		return -1;
	memcpy(keyword, conversion->keywords, conversion->keywords_length);
	keyword[conversion->keywords_length] = '\0';

	/* Succeeded: the keyword is copied. */
	return 0;
}

/* Tells whether a keyword names a field of a header or an extended header record. */
static int
keyword_is_known(
	const char *keyword)
{
	size_t index;
	const struct field_spec *field;
	int different;

	/* The fields of the headers, with or without the c_ of the cpio names. */
	field = find_field(keyword);
	if (field != NULL)
		return 1;
	for (index = 0; cpio_only_fields[index] != NULL; index++) {
		different = strcmp(keyword, cpio_only_fields[index]);
		if (different == 0)
			return 1;
	}
	if (strcmp(keyword, "dev") == 0 || strcmp(keyword, "ino") == 0 || strcmp(keyword, "nlink") == 0)
		return 1;
	if (strcmp(keyword, "rdev") == 0 || strcmp(keyword, "namesize") == 0 || strcmp(keyword, "filesize") == 0)
		return 1;

	/* The keywords of the extended header. */
	for (index = 0; extended_keywords[index] != NULL; index++) {
		different = strcmp(keyword, extended_keywords[index]);
		if (different == 0)
			return 1;
	}
	if (strncmp(keyword, "realtime.", 9) == 0 || strncmp(keyword, "security.", 9) == 0)
		return 1;

	/* Succeeded: the keyword is not one pax knows. */
	return 0;
}

/*
 * Finds the header field of a keyword.  A cpio name whose field has a
 * ustar counterpart (c_mode, c_uid, c_gid, c_mtime, c_filesize) is found
 * as that counterpart.
 */
static const struct field_spec *
find_field(
	const char *keyword)
{
	size_t index;
	const char *name;
	int different;

	/* The cpio names, with their prefix or without, stand for the field of the same meaning. */
	name = keyword;
	if (strncmp(name, "c_", 2) == 0)
		name += 2;
	if (strcmp(name, "filesize") == 0)
		name = "size";

	/* Looks at each field of the header. */
	for (index = 0; header_fields[index].name != NULL; index++) {
		different = strcmp(name, header_fields[index].name);
		if (different == 0)
			return &header_fields[index];
	}

	/* Succeeded: the keyword names no header field. */
	return NULL;
}

/*
 * Gives the value of a keyword for a member: its extended header record
 * when it has one, else its header field.  The text is returned in memory
 * the caller frees, and *number is the value as a number.  A keyword with
 * no value gives an empty text and 0.
 */
static char *
keyword_text(
	const struct list_member *member,
	const char *keyword,
	uint64_t *number)
{
	const struct keyword_record *record;
	const struct field_spec *field;
	const char *bytes;
	char *text;
	size_t length;

	/* An extended header record in effect for the member decides first. */
	*number = 0;
	record = find_record(member->records, keyword);
	if (record != NULL) {
		text = malloc(record->value_length + 1);
		if (text == NULL)
			return NULL;
		memcpy(text, record->value, record->value_length);
		text[record->value_length] = '\0';
		*number = parse_decimal_text(text);
		return text;
	}

	/* Otherwise the field of the header. */
	field = find_field(keyword);
	if (field == NULL) {
		text = strdup("");
		return text;
	}
	bytes = (const char *)member->header + field->offset;

	/* A type is the one character it is, and as a number its code. */
	if (field->kind == FIELD_TYPE) {
		text = malloc(2);
		if (text == NULL)
			return NULL;
		text[0] = bytes[0];
		text[1] = '\0';
		*number = (uint64_t)(unsigned char)bytes[0];
		return text;
	}

	/* A string ends at its first NUL; a numeric field is its digits, without the blanks around them. */
	length = 0;
	while (length < field->length && bytes[length] != '\0')
		length++;
	if (field->kind == FIELD_OCTAL) {
		while (length > 0 && bytes[length - 1] == ' ')
			length--;
		*number = parse_octal_field(bytes, field->length);
	}
	text = malloc(length + 1);
	if (text == NULL)
		return NULL;
	memcpy(text, bytes, length);
	text[length] = '\0';

	/* The size, the mode and the time were resolved with the records; the header's are the fallback. */
	return text;
}

/* Reads a numeric header field of octal digits. */
static uint64_t
parse_octal_field(
	const char *field,
	size_t length)
{
	uint64_t result;
	size_t index;

	/* Skips the blanks before the digits, then reads them. */
	index = 0;
	result = 0;
	while (index < length && (field[index] == ' ' || field[index] == '\0'))
		index++;
	for (; index < length && field[index] >= '0' && field[index] <= '7'; index++)
		result = result * 8 + (uint64_t)(field[index] - '0');

	/* Succeeded: the digits are read. */
	return result;
}

/* Reads the whole-number part of a decimal text (a record's value). */
static uint64_t
parse_decimal_text(
	const char *text)
{
	uint64_t result;

	/* Reads the digits, stopping at the first character that is not one. */
	result = 0;
	while (*text >= '0' && *text <= '9') {
		result = result * 10 + (uint64_t)(*text - '0');
		text++;
	}

	/* Succeeded: the digits are read. */
	return result;
}

/*
 * Reads an escape sequence: \\ \a \b \f \n \r \t \v or \ and one to three
 * octal digits.  Gives the character it stands for and returns how many
 * characters of the format it took.  Any other backslash stands for itself.
 */
static size_t
escape_length(
	const char *cursor,
	char *character)
{
	unsigned value;
	size_t count;

	/* The one-letter escapes. */
	switch (cursor[1]) {
	case '\\':
		*character = '\\';
		return 2;
	case 'a':
		*character = '\a';
		return 2;
	case 'b':
		*character = '\b';
		return 2;
	case 'f':
		*character = '\f';
		return 2;
	case 'n':
		*character = '\n';
		return 2;
	case 'r':
		*character = '\r';
		return 2;
	case 't':
		*character = '\t';
		return 2;
	case 'v':
		*character = '\v';
		return 2;
	default:
		break;
	}

	/* An octal escape has up to three digits. */
	if (cursor[1] >= '0' && cursor[1] <= '7') {
		value = 0;
		count = 1;
		while (count <= 3 && cursor[count] >= '0' && cursor[count] <= '7') {
			value = value * 8 + (unsigned)(cursor[count] - '0');
			count++;
		}
		*character = (char)value;
		return count;
	}

	/* A backslash that starts no escape stands for itself. */
	*character = '\\';
	return 1;
}
