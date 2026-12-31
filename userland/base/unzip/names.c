/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Turns the names an archive records into UTF-8, and into paths that stay
 * inside the destination.
 *
 * A name flagged as UTF-8, or carried by the Unicode Path extra field, is
 * UTF-8.  Another name is in the character set given with -O, or else one
 * character set is chosen for the whole archive: UTF-8 when every such name
 * is well-formed UTF-8, CP932 (Shift_JIS as Japanese Windows writes it) when
 * every one reads as CP932 and the user's language is Japanese or one has a
 * two-byte character, and CP437, the original set of the format, otherwise.
 * A byte that begins no character becomes '_'.
 */

#include "userland/base/unzip/unzip.h"
#include "userland/base/unzip/cp932-table.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* The flag that says a name is UTF-8. */
#define NAME_FLAG_UTF8		0x0800U

/* The hosts that wrote archives with '\' between the parts: FAT, NTFS, VFAT. */
#define NAME_HOST_FAT		0U
#define NAME_HOST_NTFS		10U
#define NAME_HOST_VFAT		14U

/* What one name reads as in CP932. */
struct cp932_reading {
	int readable;
	int doubled;
};

static int choose_charset(const struct unzip_archive *archive);
static int names_utf8(const unsigned char *bytes, size_t length);
static size_t utf8_sequence(const unsigned char *bytes, size_t left);
static struct cp932_reading read_cp932(const unsigned char *bytes, size_t length);
static int cp932_lead(unsigned int byte);
static unsigned int cp932_pair(unsigned int lead, unsigned int trail);
static int japanese_user(void);
static int convert_name(struct unzip_entry *entry, int charset);
static size_t put_utf8(char *into, unsigned int character);

/*
 * Reads the word given with -O.
 *
 * Returns 0 and the character set, or -1 for a word that names none.
 */
int
unzip_charset_parse(
	const char *word,
	int *charset)
{
	int differs;

	/* UTF-8 by its name. */
	differs = strcasecmp(word, "UTF-8");
	if (differs == 0) {
		*charset = UNZIP_CHARSET_UTF8;
		return 0;
	}

	/* CP932 by any of the names it goes by. */
	differs = strcasecmp(word, "CP932");
	if (differs != 0)
		differs = strcasecmp(word, "SJIS");
	if (differs != 0)
		differs = strcasecmp(word, "Shift_JIS");
	if (differs == 0) {
		*charset = UNZIP_CHARSET_CP932;
		return 0;
	}

	/* CP437. */
	differs = strcasecmp(word, "CP437");
	if (differs == 0) {
		*charset = UNZIP_CHARSET_CP437;
		return 0;
	}

	/* No character set of that name. */
	return -1;
}

/*
 * Converts every entry's name to UTF-8.
 *
 * Returns an exit status; a message has been written when it is not success.
 */
int
unzip_names(
	struct unzip_archive *archive,
	int charset)
{
	size_t i;
	int error;

	/* One choice for the whole archive when the user made none. */
	if (charset == UNZIP_CHARSET_AUTO)
		charset = choose_charset(archive);

	/* Converts the names one by one. */
	for (i = 0; i < archive->count; i++) {
		error = convert_name(&archive->entries[i], charset);
		if (error != 0) {
			unzip_report("names", "out of memory");
			return UNZIP_FAILED;
		}
	}

	/* Succeeded: every entry has its name. */
	return UNZIP_SUCCESS;
}

/*
 * Makes the path an entry's name stands for inside the destination.
 *
 * Returns 0 with *clean allocated: the parts joined with '/', with empty and
 * "." parts left out ("" for the destination itself).  Returns -1 for a name
 * that is absolute, has a drive letter or a ".." part, or has a part too long
 * for a file name, and -2 when there is no memory.
 */
int
unzip_name_clean(
	const char *name,
	char **clean)
{
	const char *part;
	const char *end;
	char *path;
	size_t length;
	size_t used;
	int letter;
	int parent;

	*clean = NULL;

	/* An empty name and an absolute one name no place inside. */
	if (name[0] == '\0' || name[0] == '/')
		return -1;

	/* A drive letter is a Windows absolute path. */
	letter = isalpha((unsigned char)name[0]);
	if (letter != 0 && name[1] == ':') {
		if (name[2] == '/' || name[2] == '\\' || name[2] == '\0')
			return -1;
	}

	/* The path is never longer than the name. */
	path = malloc(strlen(name) + 1U);
	if (path == NULL)
		return -2;

	/* Takes the parts one at a time. */
	used = 0;
	for (part = name; *part != '\0'; part = end) {
		end = strchr(part, '/');
		if (end == NULL)
			end = part + strlen(part);
		length = (size_t)(end - part);
		if (*end == '/')
			end++;

		/* Empty and "." parts change nothing. */
		if (length == 0)
			continue;
		if (length == 1U && part[0] == '.')
			continue;

		/* ".." would climb out of the destination, and a long part cannot be made. */
		parent = 0;
		if (length == 2U && part[0] == '.' && part[1] == '.')
			parent = 1;
		if (parent != 0 || length > UNZIP_PART_MAX) {
			free(path);
			return -1;
		}

		/* Joins the part to the path. */
		if (used != 0) {
			path[used] = '/';
			used++;
		}
		memcpy(path + used, part, length);
		used += length;
	}
	path[used] = '\0';

	/* Only a directory's name may stand for the destination itself. */
	length = strlen(name);
	if (used == 0 && name[length - 1U] != '/') {
		free(path);
		return -1;
	}
	*clean = path;

	/* Succeeded: the path stays inside. */
	return 0;
}

/* Chooses the character set of the names that do not say theirs. */
static int
choose_charset(
	const struct unzip_archive *archive)
{
	const struct unzip_entry *entry;
	struct cp932_reading reading;
	size_t i;
	int every_utf8;
	int every_cp932;
	int any_double;
	int utf8;
	int japanese;

	/* Reads each such name both ways. */
	every_utf8 = 1;
	every_cp932 = 1;
	any_double = 0;
	for (i = 0; i < archive->count; i++) {
		entry = &archive->entries[i];
		if ((entry->flags & NAME_FLAG_UTF8) != 0 || entry->unicode != NULL)
			continue;
		utf8 = names_utf8(entry->raw, entry->raw_length);
		if (utf8 == 0)
			every_utf8 = 0;
		reading = read_cp932(entry->raw, entry->raw_length);
		if (reading.readable == 0)
			every_cp932 = 0;
		if (reading.doubled != 0)
			any_double = 1;
	}

	/* UTF-8 first, since other text is seldom well-formed UTF-8 by chance. */
	if (every_utf8 != 0)
		return UNZIP_CHARSET_UTF8;

	/* CP932 for Japanese users, or when the names hold two-byte characters. */
	japanese = japanese_user();
	if (every_cp932 != 0 && (japanese != 0 || any_double != 0))
		return UNZIP_CHARSET_CP932;

	/* CP437 reads any byte. */
	return UNZIP_CHARSET_CP437;
}

/* Says whether the bytes are well-formed UTF-8. */
static int
names_utf8(
	const unsigned char *bytes,
	size_t length)
{
	size_t at;
	size_t step;

	/* Walks the characters. */
	for (at = 0; at < length; at += step) {
		step = utf8_sequence(bytes + at, length - at);
		if (step == 0)
			return 0;
	}

	/* Every byte belonged to a character. */
	return 1;
}

/* The length of the UTF-8 character at bytes, 0 when there is none. */
static size_t
utf8_sequence(
	const unsigned char *bytes,
	size_t left)
{
	uint32_t character;
	uint32_t least;
	size_t length;
	size_t i;

	/* The first byte says the length and holds the high bits. */
	if (bytes[0] < 0x80U)
		return 1;
	if ((bytes[0] & 0xe0U) == 0xc0U) {
		length = 2;
		character = bytes[0] & 0x1fU;
		least = 0x80U;
	} else if ((bytes[0] & 0xf0U) == 0xe0U) {
		length = 3;
		character = bytes[0] & 0x0fU;
		least = 0x800U;
	} else if ((bytes[0] & 0xf8U) == 0xf0U) {
		length = 4;
		character = bytes[0] & 0x07U;
		least = 0x10000U;
	} else {
		return 0;
	}

	/* The rest are continuation bytes. */
	if (length > left)
		return 0;
	for (i = 1; i < length; i++) {
		if ((bytes[i] & 0xc0U) != 0x80U)
			return 0;
		character = (character << 6) | (bytes[i] & 0x3fU);
	}

	/* Overlong forms, surrogates and values past Unicode are not characters. */
	if (character < least || character > 0x10ffffU)
		return 0;
	if (character >= 0xd800U && character <= 0xdfffU)
		return 0;

	/* Succeeded: a character of this many bytes. */
	return length;
}

/* Reads a name as CP932: whether it can, and whether it has a two-byte character. */
static struct cp932_reading
read_cp932(
	const unsigned char *bytes,
	size_t length)
{
	struct cp932_reading reading;
	unsigned int character;
	size_t at;
	int lead;

	reading.readable = 1;
	reading.doubled = 0;

	/* ASCII and half-width katakana are one byte, the rest two. */
	for (at = 0; at < length; at++) {
		if (bytes[at] < 0x80U)
			continue;
		if (bytes[at] >= 0xa1U && bytes[at] <= 0xdfU)
			continue;
		lead = cp932_lead(bytes[at]);
		if (lead == 0 || at + 1U >= length) {
			reading.readable = 0;
			break;
		}
		character = cp932_pair(bytes[at], bytes[at + 1U]);
		if (character == 0) {
			reading.readable = 0;
			break;
		}
		reading.doubled = 1;
		at++;
	}

	/* Reports both. */
	return reading;
}

/* Says whether a byte begins a two-byte CP932 character. */
static int
cp932_lead(
	unsigned int byte)
{
	/* The two ranges of lead bytes. */
	if (byte >= 0x81U && byte <= 0x9fU)
		return 1;
	if (byte >= 0xe0U && byte <= 0xfcU)
		return 1;

	/* Any other byte stands alone. */
	return 0;
}

/* The character of a two-byte CP932 pair, 0 when the pair stands for none. */
static unsigned int
cp932_pair(
	unsigned int lead,
	unsigned int trail)
{
	unsigned int row;
	unsigned int column;

	/* The row of the lead byte in the table. */
	if (lead <= 0x9fU)
		row = lead - 0x81U;
	else
		row = 31U + lead - 0xe0U;

	/* The column of the trail byte, which skips 0x7F. */
	if (trail >= 0x40U && trail <= 0x7eU)
		column = trail - 0x40U;
	else if (trail >= 0x80U && trail <= 0xfcU)
		column = 63U + trail - 0x80U;
	else
		return 0;

	/* Looks the character up. */
	return unzip_cp932_double[row * UNZIP_CP932_TRAILS + column];
}

/* Says whether the user's language is Japanese. */
static int
japanese_user(void)
{
	const char *language;
	int differs;

	/* The first of the locale variables that is set decides. */
	language = getenv("LC_ALL");
	if (language == NULL || language[0] == '\0')
		language = getenv("LC_CTYPE");
	if (language == NULL || language[0] == '\0')
		language = getenv("LANG");
	if (language == NULL)
		return 0;

	/* "ja" and "ja_JP..." are Japanese. */
	differs = strncmp(language, "ja", 2);
	if (differs != 0)
		return 0;

	/* Japanese. */
	return 1;
}

/* Converts one entry's name; returns 0, or -1 when there is no memory. */
static int
convert_name(
	struct unzip_entry *entry,
	int charset)
{
	const unsigned char *bytes;
	const char *slash;
	const void *nul;
	size_t length;
	size_t at;
	size_t step;
	size_t used;
	unsigned int character;
	char *name;
	int lead;

	/* The bytes and the set they are in. */
	bytes = entry->raw;
	length = entry->raw_length;
	if (entry->unicode != NULL && (entry->flags & NAME_FLAG_UTF8) == 0) {
		bytes = entry->unicode;
		length = entry->unicode_length;
		charset = UNZIP_CHARSET_UTF8;
	}
	if ((entry->flags & NAME_FLAG_UTF8) != 0)
		charset = UNZIP_CHARSET_UTF8;

	/* A NUL would cut the name short and so is refused later. */
	nul = memchr(bytes, '\0', length);
	if (nul != NULL)
		entry->nul = 1;

	/* A byte becomes at most three bytes of UTF-8. */
	name = malloc(length * 3U + 1U);
	if (name == NULL)
		return -1;

	/* Converts character by character. */
	used = 0;
	for (at = 0; at < length; at += step) {
		step = 1;
		character = bytes[at];
		if (charset == UNZIP_CHARSET_UTF8) {
			step = utf8_sequence(bytes + at, length - at);
			if (step != 0) {
				memcpy(name + used, bytes + at, step);
				used += step;
				if (bytes[at] == '\0')
					name[used - 1U] = '_';
				continue;
			}
			step = 1;
			character = '_';
		} else if (charset == UNZIP_CHARSET_CP437) {
			if (character >= 0x80U)
				character = unzip_cp437_high[character - 0x80U];
		} else if (character >= 0xa1U && character <= 0xdfU) {
			/* Half-width katakana. */
			character = 0xff61U + (character - 0xa1U);
		} else if (character >= 0x80U) {
			lead = cp932_lead(character);
			character = 0;
			if (lead != 0 && at + 1U < length)
				character = cp932_pair(bytes[at], bytes[at + 1U]);
			if (character != 0)
				step = 2;
			else
				character = '_';
		}

		/* A NUL is shown as '_'. */
		if (character == 0)
			character = '_';
		used += put_utf8(name + used, character);
	}
	name[used] = '\0';

	/* Old Windows tools put '\' between the parts. */
	if (entry->host == NAME_HOST_FAT ||
	    entry->host == NAME_HOST_NTFS ||
	    entry->host == NAME_HOST_VFAT) {
		slash = strchr(name, '/');
		for (at = 0; slash == NULL && at < used; at++) {
			if (name[at] == '\\')
				name[at] = '/';
		}
	}

	/* A name that ends in '/' is a directory's. */
	if (used != 0 && name[used - 1U] == '/')
		entry->directory = 1;
	entry->name = name;

	/* Succeeded: the entry has its name. */
	return 0;
}

/* Writes one character of the basic plane as UTF-8; returns its length. */
static size_t
put_utf8(
	char *into,
	unsigned int character)
{
	/* One, two or three bytes. */
	if (character < 0x80U) {
		into[0] = (char)character;
		return 1;
	}
	if (character < 0x800U) {
		into[0] = (char)(0xc0U | (character >> 6));
		into[1] = (char)(0x80U | (character & 0x3fU));
		return 2;
	}
	into[0] = (char)(0xe0U | (character >> 12));
	into[1] = (char)(0x80U | ((character >> 6) & 0x3fU));
	into[2] = (char)(0x80U | (character & 0x3fU));

	/* Succeeded: three bytes. */
	return 3;
}
