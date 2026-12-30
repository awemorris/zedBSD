/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The names and times of SMB.
 *
 * A path goes on the wire as UTF-16LE with "\" between its parts.  What a
 * Windows server cannot hold in a name goes to private use characters, by
 * the table Microsoft defined for Services for Macintosh (KB Q117258), which
 * macOS uses too, so that names agree on a share both use.  An unpaired
 * surrogate is carried as its three bytes of UTF-8 (WTF-8) and goes back to
 * the same.  Times are FILETIME, 100 ns since 1601 (MS-DTYP 2.3.3).
 */

#include <errno.h>
#include <string.h>

#include "smb-name.h"
#include "smb-wire.h"

/* The seconds from 1601 to 1970. */
#define SMB_TIME_EPOCH		11644473600LL

/* The 100 ns in a second, and the largest FILETIME this client writes. */
#define SMB_TIME_PER_SECOND	10000000ULL
#define SMB_TIME_LARGEST	0x7fffffffffffffffULL

/* The most bytes of one part, in UTF-8. */
#define SMB_NAME_PART_BYTES	255U

/* A character a Windows name cannot hold, and the private use character that stands for it. */
struct smb_name_special {
	uint32_t character;
	uint32_t wire;
};

/* The specials besides the control characters, used in both directions. */
static const struct smb_name_special smb_name_specials[] = {
	{ '"', 0xf020U },
	{ '*', 0xf021U },
	{ ':', 0xf022U },
	{ '<', 0xf023U },
	{ '>', 0xf024U },
	{ '?', 0xf025U },
	{ '\\', 0xf026U },
	{ '|', 0xf027U }
};

/* The number of the specials. */
#define SMB_NAME_SPECIALS	(sizeof(smb_name_specials) / sizeof(smb_name_specials[0]))

static int smb_utf8_read(const uint8_t *bytes, uint32_t *character, size_t *length);
static size_t smb_utf8_write(uint8_t *bytes, uint32_t character);
static int smb_utf16_append(uint32_t character, uint8_t *out, size_t room, size_t *used);
static uint32_t smb_name_to_wire(uint32_t character, int last);
static uint32_t smb_name_from_wire(uint32_t unit, int last);

/*
 * Turns a path in UTF-8 into the UTF-16LE of the wire.
 *
 * The parts are checked one at a time; *size counts bytes.
 */
int
smb_name_path(
	const char *path,
	uint8_t *out,
	size_t room,
	size_t *size)
{
	const uint8_t *bytes;
	uint32_t character;
	uint32_t wire;
	size_t length;
	size_t start;
	size_t end;
	size_t at;
	size_t used;
	size_t part_used;
	size_t part_bytes;
	int last;
	int high;
	int error;

	/* The top is the empty path, which is nothing on the wire. */
	*size = 0;
	bytes = (const uint8_t *)path;
	if (bytes[0] == '\0')
		return 0;

	/* Takes one part after another. */
	used = 0;
	at = 0;
	for (;;) {
		/* Finds the end of the part. */
		start = at;
		end = start;
		while (bytes[end] != '\0' && bytes[end] != '/')
			end++;
		part_bytes = end - start;

		/* Refuses an empty part: a leading, trailing or doubled "/". */
		if (part_bytes == 0)
			return EINVAL;

		/* Refuses a part longer than a name here can be. */
		if (part_bytes > SMB_NAME_PART_BYTES)
			return ENAMETOOLONG;

		/* Refuses "." and "..", which would name another folder. */
		if (part_bytes == 1 && bytes[start] == '.')
			return EINVAL;
		if (part_bytes == 2 && bytes[start] == '.' && bytes[start + 1] == '.')
			return EINVAL;

		/* Puts "\" between the parts. */
		if (start != 0) {
			error = smb_utf16_append('\\', out, room, &used);
			if (error != 0)
				return error;
		}

		/* Turns the characters of the part. */
		part_used = used;
		high = 0;
		while (at < end) {
			/* Reads one character; a broken sequence stops here. */
			error = smb_utf8_read(bytes + at, &character, &length);
			if (error != 0)
				return error;
			at += length;
			last = 0;
			if (at == end)
				last = 1;

			/* Refuses what would read back as another name. */
			if (character >= 0xf001U && character <= 0xf027U)
				return EINVAL;
			if (last && (character == 0xf028U || character == 0xf029U))
				return EINVAL;

			/* Refuses a pair of surrogates written as two three byte sequences. */
			if (high && length == 3 && character >= 0xdc00U && character <= 0xdfffU)
				return EINVAL;
			high = 0;
			if (length == 3 && character >= 0xd800U && character <= 0xdbffU)
				high = 1;

			/* Writes the character, turned where the table says. */
			wire = smb_name_to_wire(character, last);
			error = smb_utf16_append(wire, out, room, &used);
			if (error != 0)
				return error;
		}

		/* Refuses a part, or a path, with more units than a server takes. */
		if ((used - part_used) / 2U > SMB_NAME_PART_UNITS)
			return ENAMETOOLONG;
		if (used / 2U > SMB_NAME_PATH_UNITS)
			return ENAMETOOLONG;

		/* The path ends here, or the next part begins after the "/". */
		if (bytes[at] == '\0')
			break;
		at++;
	}

	/* Succeeded. */
	*size = used;
	return 0;
}

/*
 * Turns text that is not a file name into UTF-16LE as it is.
 */
int
smb_name_text(
	const char *text,
	uint8_t *out,
	size_t room,
	size_t *size)
{
	const uint8_t *bytes;
	uint32_t character;
	size_t length;
	size_t at;
	size_t used;
	int error;

	/* Turns one character after another, to the NUL. */
	*size = 0;
	bytes = (const uint8_t *)text;
	used = 0;
	for (at = 0; bytes[at] != '\0'; at += length) {
		/* Reads one character. */
		error = smb_utf8_read(bytes + at, &character, &length);
		if (error != 0)
			return error;

		/* A host, share or account has no half of a pair. */
		if (character >= 0xd800U && character <= 0xdfffU)
			return EINVAL;

		/* Writes it. */
		error = smb_utf16_append(character, out, room, &used);
		if (error != 0)
			return error;
	}

	/* Succeeded. */
	*size = used;
	return 0;
}

/*
 * Turns one name a server told into UTF-8.
 *
 * "." and ".." are given as they are, for the listing to leave out.
 */
int
smb_name_read(
	const uint8_t *bytes,
	size_t size,
	char *name)
{
	uint8_t encoded[4];
	uint32_t character;
	uint32_t unit;
	uint32_t next;
	size_t count;
	size_t length;
	size_t at;
	size_t i;
	int last;

	/* Refuses an empty name or half a unit. */
	name[0] = '\0';
	if (size == 0 || (size & 1U) != 0)
		return EINVAL;

	/* Takes one unit, or one pair, after another. */
	count = size / 2U;
	at = 0;
	for (i = 0; i < count; i++) {
		unit = smb_get16(bytes + i * 2U);
		last = 0;
		if (i + 1U == count)
			last = 1;

		/* A high surrogate with its low one is one character; one alone stays itself. */
		next = 0;
		if (unit >= 0xd800U && unit <= 0xdbffU && !last)
			next = smb_get16(bytes + i * 2U + 2U);
		if (next >= 0xdc00U && next <= 0xdfffU) {
			character = 0x10000U + ((unit - 0xd800U) << 10) + (next - 0xdc00U);
			i++;
		} else {
			character = smb_name_from_wire(unit, last);
		}

		/* Refuses what no name of a file here can hold. */
		if (character == 0 || character == '/')
			return EINVAL;

		/* Adds the character, within the length of a name. */
		length = smb_utf8_write(encoded, character);
		if (at + length > SMB_NAME_PART_BYTES)
			return EINVAL;
		memcpy(name + at, encoded, length);
		at += length;
	}

	/* Succeeded. */
	name[at] = '\0';
	return 0;
}

/*
 * Turns a FILETIME into a time of day.
 *
 * 0, which a server sends for a time it does not keep, and what does not fit
 * give 0.0.
 */
void
smb_time_read(
	uint64_t filetime,
	struct timespec *time)
{
	int64_t seconds;
	time_t converted;

	/* Gives 0.0 for no time and for one past the signed range. */
	time->tv_sec = 0;
	time->tv_nsec = 0;
	if (filetime == 0 || filetime > SMB_TIME_LARGEST)
		return;

	/* Moves the epoch from 1601 to 1970. */
	seconds = (int64_t)(filetime / SMB_TIME_PER_SECOND) - SMB_TIME_EPOCH;

	/* Gives 0.0 when the time of this machine cannot hold it. */
	converted = (time_t)seconds;
	if ((int64_t)converted != seconds)
		return;

	/* The nanoseconds are never negative, also before 1970. */
	time->tv_sec = converted;
	time->tv_nsec = (long)(filetime % SMB_TIME_PER_SECOND) * 100L;
}

/*
 * Turns a time of day into a FILETIME.
 *
 * The result is never 0, which in a request would mean "leave the time".
 */
uint64_t
smb_time_write(
	const struct timespec *time)
{
	int64_t seconds;
	int64_t last;
	uint64_t filetime;

	/* A time before 1601 cannot be told. */
	seconds = (int64_t)time->tv_sec;
	if (seconds < -SMB_TIME_EPOCH)
		return 1;

	/* A time past the range is the largest, decided before multiplying. */
	last = (int64_t)(SMB_TIME_LARGEST / SMB_TIME_PER_SECOND) - SMB_TIME_EPOCH;
	if (seconds > last)
		return SMB_TIME_LARGEST;

	/* Moves the epoch to 1601 and adds the part of a second. */
	filetime = (uint64_t)(seconds + SMB_TIME_EPOCH) * SMB_TIME_PER_SECOND;
	filetime += (uint64_t)(time->tv_nsec / 100L);
	if (filetime > SMB_TIME_LARGEST)
		return SMB_TIME_LARGEST;

	/* 1601 itself is the smallest time that is not 0. */
	if (filetime == 0)
		return 1;

	/* Reports the time. */
	return filetime;
}

/* Reads one character of UTF-8, a surrogate as three bytes included; refuses long spellings. */
static int
smb_utf8_read(
	const uint8_t *bytes,
	uint32_t *character,
	size_t *length)
{
	uint32_t value;
	uint32_t low;
	uint32_t high;
	size_t count;
	size_t i;
	uint8_t lead;

	/* A byte below 0x80 is its own character. */
	lead = bytes[0];
	if (lead < 0x80U) {
		*character = lead;
		*length = 1;
		return 0;
	}

	/* The lead tells the length and what the second byte may be. */
	low = 0x80U;
	high = 0xbfU;
	if (lead >= 0xc2U && lead <= 0xdfU) {
		count = 2;
		value = lead & 0x1fU;
	} else if (lead >= 0xe0U && lead <= 0xefU) {
		count = 3;
		value = lead & 0x0fU;
		if (lead == 0xe0U)
			low = 0xa0U;
	} else if (lead >= 0xf0U && lead <= 0xf4U) {
		count = 4;
		value = lead & 0x07U;
		if (lead == 0xf0U)
			low = 0x90U;
		if (lead == 0xf4U)
			high = 0x8fU;
	} else {
		return EINVAL;
	}

	/* The bytes that follow; the NUL at the end of the text is none of them. */
	for (i = 1; i < count; i++) {
		if (bytes[i] < low || bytes[i] > high)
			return EINVAL;
		value = (value << 6) | (bytes[i] & 0x3fU);
		low = 0x80U;
		high = 0xbfU;
	}

	/* Succeeded. */
	*character = value;
	*length = count;
	return 0;
}

/* Writes one character in UTF-8, a surrogate as its three bytes, and reports the length. */
static size_t
smb_utf8_write(
	uint8_t *bytes,
	uint32_t character)
{
	/* One byte for the ASCII characters. */
	if (character < 0x80U) {
		bytes[0] = (uint8_t)character;
		return 1;
	}

	/* Two bytes up to U+07FF. */
	if (character < 0x800U) {
		bytes[0] = (uint8_t)(0xc0U | (character >> 6));
		bytes[1] = (uint8_t)(0x80U | (character & 0x3fU));
		return 2;
	}

	/* Three bytes for the rest of the first plane. */
	if (character < 0x10000U) {
		bytes[0] = (uint8_t)(0xe0U | (character >> 12));
		bytes[1] = (uint8_t)(0x80U | ((character >> 6) & 0x3fU));
		bytes[2] = (uint8_t)(0x80U | (character & 0x3fU));
		return 3;
	}

	/* Four bytes above it. */
	bytes[0] = (uint8_t)(0xf0U | (character >> 18));
	bytes[1] = (uint8_t)(0x80U | ((character >> 12) & 0x3fU));
	bytes[2] = (uint8_t)(0x80U | ((character >> 6) & 0x3fU));
	bytes[3] = (uint8_t)(0x80U | (character & 0x3fU));
	return 4;
}

/* Appends one character as one unit or a pair to the bytes used of out. */
static int
smb_utf16_append(
	uint32_t character,
	uint8_t *out,
	size_t room,
	size_t *used)
{
	uint32_t above;
	size_t needed;

	/* A character above the first plane takes a pair. */
	needed = 2;
	if (character >= 0x10000U)
		needed = 4;

	/* Refuses what the room cannot take. */
	if (room - *used < needed)
		return ENAMETOOLONG;

	/* Writes the unit, or the two halves. */
	if (needed == 2) {
		smb_put16(out + *used, (uint16_t)character);
	} else {
		above = character - 0x10000U;
		smb_put16(out + *used, (uint16_t)(0xd800U + (above >> 10)));
		smb_put16(out + *used + 2U, (uint16_t)(0xdc00U + (above & 0x3ffU)));
	}
	*used += needed;

	/* Succeeded. */
	return 0;
}

/* The unit for a character of a path; last says whether it ends its part. */
static uint32_t
smb_name_to_wire(
	uint32_t character,
	int last)
{
	size_t i;

	/* The control characters keep their number in the private use area. */
	if (character >= 0x01U && character <= 0x1fU)
		return 0xf000U + character;

	/* The characters of the table. */
	for (i = 0; i < SMB_NAME_SPECIALS; i++) {
		if (smb_name_specials[i].character == character)
			return smb_name_specials[i].wire;
	}

	/* A part cannot end in a space or a dot; only the last one is turned. */
	if (last && character == ' ')
		return 0xf028U;
	if (last && character == '.')
		return 0xf029U;

	/* Every other character stays. */
	return character;
}

/* The character a unit of a told name stands for; last says whether it ends the name. */
static uint32_t
smb_name_from_wire(
	uint32_t unit,
	int last)
{
	size_t i;

	/* The control characters come back from the private use area. */
	if (unit >= 0xf001U && unit <= 0xf01fU)
		return unit - 0xf000U;

	/* The characters of the table. */
	for (i = 0; i < SMB_NAME_SPECIALS; i++) {
		if (smb_name_specials[i].wire == unit)
			return smb_name_specials[i].character;
	}

	/* The marks of a last space and a last dot mean that only at the end. */
	if (last && unit == 0xf028U)
		return ' ';
	if (last && unit == 0xf029U)
		return '.';

	/* Every other unit stays. */
	return unit;
}
