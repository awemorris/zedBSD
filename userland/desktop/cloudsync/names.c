/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Cloud service filename rules, local display names, and FNV-1a id marks (names.h).
 */

#include "userland/desktop/cloudsync/names.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define NAMES_OUT_MAX		255U
#define NAMES_EXT_LIMIT		17U
#define NAMES_STACK_CAP		2048U
#define NAMES_FNV_OFFSET	14695981039346656037ULL
#define NAMES_FNV_PRIME		1099511628211ULL

static unsigned names_utf8_len(const unsigned char *bytes);
static int names_ascii_lower(int ch);
static int names_eq_folded_n(const char *a, const char *b, size_t count);
static int names_is_onedrive_bad_char(unsigned char byte);
static int names_is_control_char(unsigned char byte);
static int names_is_onedrive_reserved(const char *name, size_t len);
static char *names_alloc_work(size_t need, char stack_buf[NAMES_STACK_CAP], int *heap_used);
static size_t names_sanitize(const char *src, int mask_onedrive, int mask_controls, char *dst);
static void names_split_ext(const char *name, size_t len, int folder, size_t *stem_len, size_t *ext_off, size_t *ext_len);
static size_t names_utf8_prefix(const char *text, size_t len, size_t max_bytes);
static void names_format_with_tag(const char *clean, size_t clean_len, int folder, const char *tag, char out[256]);

/*
 * Checks whether a service accepts name under rules, returning NULL when
 * accepted or "name" when refused.
 */
const char *
cl_name_refused(
	unsigned rules,
	const char *name)
{
	size_t len;
	size_t index;
	unsigned char byte;

	/* Refuses null, empty, dot, or parent-dot entries under all rules. */
	if (name == NULL || name[0] == '\0')
		return "name";
	if (name[0] == '.' && name[1] == '\0')
		return "name";
	if (name[0] == '.' && name[1] == '.' && name[2] == '\0')
		return "name";

	/* Measures byte length while checking slashes and OneDrive byte limits. */
	len = 0U;
	for (index = 0U; name[index] != '\0'; index++) {
		byte = (unsigned char)name[index];
		if (byte == '/')
			return "name";
		if (rules == CL_NAMES_ONEDRIVE) {
			if (names_is_onedrive_bad_char(byte) != 0)
				return "name";
			if (names_is_control_char(byte) != 0)
				return "name";
		}
		len++;
		if (len > NAMES_OUT_MAX)
			return "name";
	}

	/* Enforces OneDrive leading/trailing spaces and reserved device/special names. */
	if (rules == CL_NAMES_ONEDRIVE) {
		if (name[0] == ' ' || name[len - 1U] == ' ')
			return "name";
		if (names_is_onedrive_reserved(name, len) != 0)
			return "name";
	}

	/* Succeeded: the name satisfies local and service syntax constraints. */
	return NULL;
}

/*
 * Produces an acceptable UTF-8 service name <= 255 bytes under rules.
 */
void
cl_name_suggest(
	unsigned rules,
	const char *name,
	char out[256])
{
	char stack_buf[NAMES_STACK_CAP];
	char *work;
	int heap_used;
	size_t raw_len;
	size_t len;
	size_t start;
	size_t index;
	size_t stem_len;
	size_t ext_off;
	size_t ext_len;
	size_t keep_len;

	/* Guards against a missing output buffer or null source name. */
	if (out == NULL)
		return;
	if (name == NULL) {
		out[0] = '_';
		out[1] = '\0';
		return;
	}

	/* Allocates working storage for sanitization and optional prefixing. */
	raw_len = strlen(name);
	work = names_alloc_work(raw_len + 4U, stack_buf, &heap_used);

	/* Sanitizes invalid UTF-8, slashes, and OneDrive-disallowed characters. */
	if (rules == CL_NAMES_ONEDRIVE)
		len = names_sanitize(name, 1, 1, work);
	else
		len = names_sanitize(name, 0, 0, work);

	/* Applies OneDrive trimming and reserved-name repairs before length capping. */
	if (rules == CL_NAMES_ONEDRIVE) {
		start = 0U;
		while (start < len && work[start] == ' ')
			start++;
		while (len > start && work[len - 1U] == ' ')
			len--;
		if (start > 0U && len > start)
			memmove(work, work + start, len - start);
		len -= start;
		work[len] = '\0';

		/* Breaks any "_vti_" substring case-insensitively without shortening. */
		index = 0U;
		while (index + 5U <= len) {
			if (names_eq_folded_n(work + index, "_vti_", 5U) != 0) {
				work[index + 4U] = '-';
				index += 5U;
			} else {
				index++;
			}
		}

		/* Prefixes '_' when the cleaned name still matches a reserved pattern. */
		if (names_is_onedrive_reserved(work, len) != 0) {
			memmove(work + 1U, work, len + 1U);
			work[0] = '_';
			len++;
		}
	}

	/* Replaces empty, dot, and double-dot names with a safe single underscore. */
	if (len == 0U ||
	    (len == 1U && work[0] == '.') ||
	    (len == 2U && work[0] == '.' && work[1] == '.')) {
		out[0] = '_';
		out[1] = '\0';
		if (heap_used != 0)
			free(work);
		return;
	}

	/* Fits within 255 bytes while preserving any extension and UTF-8 boundaries. */
	if (len <= NAMES_OUT_MAX) {
		memcpy(out, work, len + 1U);
	} else {
		names_split_ext(work, len, 0, &stem_len, &ext_off, &ext_len);
		keep_len = names_utf8_prefix(work, stem_len, NAMES_OUT_MAX - ext_len);
		if (keep_len > 0U)
			memcpy(out, work, keep_len);
		if (ext_len > 0U)
			memcpy(out + keep_len, work + ext_off, ext_len);
		len = keep_len + ext_len;
		out[len] = '\0';

		/* Strips any trailing space exposed by truncation under OneDrive rules. */
		if (rules == CL_NAMES_ONEDRIVE) {
			while (len > 0U && out[len - 1U] == ' ')
				len--;
			out[len] = '\0';
			if (len == 0U ||
			    (len == 1U && out[0] == '.') ||
			    (len == 2U && out[0] == '.' && out[1] == '.')) {
				out[0] = '_';
				out[1] = '\0';
			}
		}
	}

	/* Releases temporary heap buffer if the input exceeded the stack buffer. */
	if (heap_used != 0)
		free(work);
}

/*
 * Formats the local folder display name for a remote item, sanitizing control
 * bytes and appending an 8-character id suffix when longer than 255 bytes.
 */
void
cl_name_shown(
	const char *name,
	const char *id,
	char out[256])
{
	char stack_buf[NAMES_STACK_CAP];
	char *clean;
	char mark[17];
	char tag[16];
	int heap_used;
	size_t raw_len;
	size_t clean_len;

	/* Guards against a missing output buffer. */
	if (out == NULL)
		return;
	if (name == NULL)
		name = "";

	/* Sanitizes invalid UTF-8, slashes, and control characters into '_'. */
	raw_len = strlen(name);
	clean = names_alloc_work(raw_len + 1U, stack_buf, &heap_used);
	clean_len = names_sanitize(name, 0, 1, clean);

	/* Maps empty, ".", and ".." to "_" for safe directory presentation. */
	if (clean_len == 0U ||
	    (clean_len == 1U && clean[0] == '.') ||
	    (clean_len == 2U && clean[0] == '.' && clean[1] == '.')) {
		out[0] = '_';
		out[1] = '\0';
		if (heap_used != 0)
			free(clean);
		return;
	}

	/* Copies short names verbatim and disambiguates overlong names with id mark. */
	if (clean_len <= NAMES_OUT_MAX) {
		memcpy(out, clean, clean_len + 1U);
	} else {
		cl_id_mark(id, mark);
		memcpy(tag, mark, 8U);
		tag[8] = '\0';
		names_format_with_tag(clean, clean_len, 0, tag, out);
	}

	/* Releases temporary heap storage if allocated. */
	if (heap_used != 0)
		free(clean);
}

/*
 * Formats a collision-disambiguated name such as "map (a1b2).pdf".
 */
void
cl_name_numbered(
	const char *shown,
	const char *id,
	unsigned digits,
	char out[256])
{
	char stack_buf[NAMES_STACK_CAP];
	char *clean;
	char mark[17];
	char tag[17];
	int heap_used;
	size_t raw_len;
	size_t clean_len;

	/* Guards against missing output buffer and clamps suffix hex digit count. */
	if (out == NULL)
		return;
	if (shown == NULL)
		shown = "";
	if (digits == 0U)
		digits = 4U;
	if (digits > 16U)
		digits = 16U;

	/* Sanitizes shown name before inserting the id tag before any extension. */
	raw_len = strlen(shown);
	clean = names_alloc_work(raw_len + 1U, stack_buf, &heap_used);
	clean_len = names_sanitize(shown, 0, 1, clean);
	if (clean_len == 0U ||
	    (clean_len == 1U && clean[0] == '.') ||
	    (clean_len == 2U && clean[0] == '.' && clean[1] == '.')) {
		clean[0] = '_';
		clean[1] = '\0';
		clean_len = 1U;
	}

	/* Computes the FNV-1a id tag and formats the bounded UTF-8 result. */
	cl_id_mark(id, mark);
	memcpy(tag, mark, digits);
	tag[digits] = '\0';
	names_format_with_tag(clean, clean_len, 0, tag, out);

	/* Releases temporary heap storage if allocated. */
	if (heap_used != 0)
		free(clean);
}

/*
 * Appends ".url" to shown while keeping the result valid UTF-8 <= 255 bytes.
 */
void
cl_name_link(
	const char *shown,
	char out[256])
{
	char stack_buf[NAMES_STACK_CAP];
	char *clean;
	int heap_used;
	size_t raw_len;
	size_t clean_len;
	size_t keep_len;

	/* Guards against missing output buffer. */
	if (out == NULL)
		return;
	if (shown == NULL)
		shown = "";

	/* Sanitizes the base name before cutting to leave room for ".url". */
	raw_len = strlen(shown);
	clean = names_alloc_work(raw_len + 1U, stack_buf, &heap_used);
	clean_len = names_sanitize(shown, 0, 1, clean);
	if (clean_len == 0U ||
	    (clean_len == 1U && clean[0] == '.') ||
	    (clean_len == 2U && clean[0] == '.' && clean[1] == '.')) {
		clean[0] = '_';
		clean[1] = '\0';
		clean_len = 1U;
	}

	/* Copies the UTF-8 prefix fitting within 251 bytes and appends ".url". */
	keep_len = names_utf8_prefix(clean, clean_len, NAMES_OUT_MAX - 4U);
	if (keep_len > 0U)
		memcpy(out, clean, keep_len);
	memcpy(out + keep_len, ".url", 5U);

	/* Releases temporary heap storage if allocated. */
	if (heap_used != 0)
		free(clean);
}

/*
 * Builds a sibling name in the form "name (what).ext", omitting extension
 * handling when folder is nonzero.
 */
void
cl_name_beside(
	const char *name,
	int folder,
	const char *what,
	char out[256])
{
	char stack_name[NAMES_STACK_CAP];
	char stack_what[NAMES_STACK_CAP];
	char *clean_name;
	char *clean_what;
	int heap_name;
	int heap_what;
	size_t name_len;
	size_t what_len;

	/* Guards against missing output buffer and null strings. */
	if (out == NULL)
		return;
	if (name == NULL)
		name = "";
	if (what == NULL)
		what = "";

	/* Sanitizes both the base name and sibling qualifier text. */
	clean_name = names_alloc_work(strlen(name) + 1U, stack_name, &heap_name);
	name_len = names_sanitize(name, 0, 1, clean_name);
	if (name_len == 0U ||
	    (name_len == 1U && clean_name[0] == '.') ||
	    (name_len == 2U && clean_name[0] == '.' && clean_name[1] == '.')) {
		clean_name[0] = '_';
		clean_name[1] = '\0';
		name_len = 1U;
	}
	clean_what = names_alloc_work(strlen(what) + 1U, stack_what, &heap_what);
	what_len = names_sanitize(what, 0, 1, clean_what);
	if (what_len > NAMES_OUT_MAX)
		clean_what[names_utf8_prefix(clean_what, what_len, NAMES_OUT_MAX)] = '\0';

	/* Inserts " (what)" before any file extension within 255 bytes. */
	names_format_with_tag(clean_name, name_len, folder, clean_what, out);

	/* Releases temporary heap storage if allocated. */
	if (heap_name != 0)
		free(clean_name);
	if (heap_what != 0)
		free(clean_what);
}

/*
 * Compares two names folding only ASCII letters A-Z and a-z.
 */
int
cl_name_same_folded(
	const char *a,
	const char *b)
{
	size_t index;
	int left;
	int right;

	/* Rejects missing string pointers as unequal. */
	if (a == NULL || b == NULL)
		return 0;

	/* Compares byte by byte with ASCII-only case folding. */
	for (index = 0U; ; index++) {
		left = names_ascii_lower((unsigned char)a[index]);
		right = names_ascii_lower((unsigned char)b[index]);
		if (left != right)
			return 0;
		if (left == 0)
			return 1;
	}
}

/*
 * Computes a 16-character lowercase hexadecimal FNV-1a 64-bit mark for id.
 */
void
cl_id_mark(
	const char *id,
	char out[17])
{
	static const char hex[] = "0123456789abcdef";
	uint64_t hash;
	const unsigned char *cursor;
	size_t index;

	/* Guards against a missing output buffer. */
	if (out == NULL)
		return;
	if (id == NULL)
		id = "";

	/* Folds every byte of id using FNV-1a 64-bit mixing. */
	hash = NAMES_FNV_OFFSET;
	for (cursor = (const unsigned char *)id; *cursor != 0U; cursor++) {
		hash ^= (uint64_t)*cursor;
		hash *= NAMES_FNV_PRIME;
	}

	/* Emits 16 lowercase hexadecimal nibbles followed by NUL. */
	for (index = 0U; index < 16U; index++)
		out[index] = hex[(hash >> ((15U - index) * 4U)) & 0x0fU];
	out[16] = '\0';
}

/* Returns 1..4 when bytes start with a valid UTF-8 codepoint, or 0 otherwise. */
static unsigned
names_utf8_len(
	const unsigned char *bytes)
{
	unsigned char c0;
	unsigned char c1;
	unsigned char c2;
	unsigned char c3;

	/* Rejects NUL and decodes ASCII immediately. */
	c0 = bytes[0];
	if (c0 == 0U)
		return 0U;
	if (c0 < 0x80U)
		return 1U;

	/* Validates 2-byte UTF-8 sequence without overlong forms. */
	if (c0 >= 0xc2U && c0 <= 0xdfU) {
		c1 = bytes[1];
		if ((c1 & 0xc0U) != 0x80U)
			return 0U;
		return 2U;
	}

	/* Validates 3-byte UTF-8 sequence excluding overlongs and UTF-16 surrogates. */
	if (c0 >= 0xe0U && c0 <= 0xefU) {
		c1 = bytes[1];
		if ((c1 & 0xc0U) != 0x80U)
			return 0U;
		if (c0 == 0xe0U && c1 < 0xa0U)
			return 0U;
		if (c0 == 0xedU && c1 > 0x9fU)
			return 0U;
		c2 = bytes[2];
		if ((c2 & 0xc0U) != 0x80U)
			return 0U;
		return 3U;
	}

	/* Validates 4-byte UTF-8 sequence up to U+10FFFF. */
	if (c0 >= 0xf0U && c0 <= 0xf4U) {
		c1 = bytes[1];
		if ((c1 & 0xc0U) != 0x80U)
			return 0U;
		if (c0 == 0xf0U && c1 < 0x90U)
			return 0U;
		if (c0 == 0xf4U && c1 > 0x8fU)
			return 0U;
		c2 = bytes[2];
		if ((c2 & 0xc0U) != 0x80U)
			return 0U;
		c3 = bytes[3];
		if ((c3 & 0xc0U) != 0x80U)
			return 0U;
		return 4U;
	}

	/* Anything else is invalid UTF-8. */
	return 0U;
}

/* Folds ASCII uppercase letters to lowercase while preserving all other bytes. */
static int
names_ascii_lower(
	int ch)
{
	if (ch >= 'A' && ch <= 'Z')
		return ch + ('a' - 'A');
	return ch;
}

/* Compares two byte spans of equal length with ASCII-only case folding. */
static int
names_eq_folded_n(
	const char *a,
	const char *b,
	size_t count)
{
	size_t index;

	for (index = 0U; index < count; index++) {
		if (names_ascii_lower((unsigned char)a[index]) !=
		    names_ascii_lower((unsigned char)b[index]))
			return 0;
	}
	return 1;
}

/* Checks whether byte is one of OneDrive's reserved punctuation characters. */
static int
names_is_onedrive_bad_char(
	unsigned char byte)
{
	if (byte == '"' || byte == '*' || byte == ':' || byte == '<' ||
	    byte == '>' || byte == '?' || byte == '/' || byte == '\\' ||
	    byte == '|')
		return 1;
	return 0;
}

/* Checks whether byte is an ASCII control character (0x00..0x1f or 0x7f). */
static int
names_is_control_char(
	unsigned char byte)
{
	if (byte < 0x20U || byte == 0x7fU)
		return 1;
	return 0;
}

/* Checks OneDrive reserved names, prefixes, and substrings case-insensitively. */
static int
names_is_onedrive_reserved(
	const char *name,
	size_t len)
{
	size_t index;
	size_t stem_len;

	/* Rejects any name starting with "~$". */
	if (len >= 2U && name[0] == '~' && name[1] == '$')
		return 1;

	/* Rejects exact reserved names ".lock" and "desktop.ini". */
	if (len == 5U && names_eq_folded_n(name, ".lock", 5U) != 0)
		return 1;
	if (len == 11U && names_eq_folded_n(name, "desktop.ini", 11U) != 0)
		return 1;

	/* Rejects "_vti_" anywhere in the name. */
	for (index = 0U; index + 5U <= len; index++) {
		if (names_eq_folded_n(name + index, "_vti_", 5U) != 0)
			return 1;
	}

	/* Checks Windows/OneDrive device names alone or before the first dot. */
	stem_len = len;
	for (index = 0U; index < len; index++) {
		if (name[index] == '.') {
			stem_len = index;
			break;
		}
	}
	if (stem_len == 3U) {
		if (names_eq_folded_n(name, "CON", 3U) != 0 ||
		    names_eq_folded_n(name, "PRN", 3U) != 0 ||
		    names_eq_folded_n(name, "AUX", 3U) != 0 ||
		    names_eq_folded_n(name, "NUL", 3U) != 0)
			return 1;
	} else if (stem_len == 4U) {
		if ((names_eq_folded_n(name, "COM", 3U) != 0 ||
		     names_eq_folded_n(name, "LPT", 3U) != 0) &&
		    name[3] >= '0' && name[3] <= '9')
			return 1;
	}

	/* Succeeded: no OneDrive reserved pattern matched. */
	return 0;
}

/* Returns a temporary working buffer using stack_buf unless need exceeds it. */
static char *
names_alloc_work(
	size_t need,
	char stack_buf[NAMES_STACK_CAP],
	int *heap_used)
{
	char *buf;

	*heap_used = 0;
	if (need <= NAMES_STACK_CAP)
		return stack_buf;
	buf = malloc(need);
	if (buf != NULL) {
		*heap_used = 1;
		return buf;
	}
	return stack_buf;
}

/* Copies src to dst as valid UTF-8, turning invalid bytes and disallowed chars into '_'. */
static size_t
names_sanitize(
	const char *src,
	int mask_onedrive,
	int mask_controls,
	char *dst)
{
	const unsigned char *cursor;
	size_t out_len;
	unsigned step;
	unsigned byte;

	/* Walks src codepoint by codepoint and replaces bad bytes one at a time. */
	cursor = (const unsigned char *)src;
	out_len = 0U;
	while (*cursor != 0U) {
		step = names_utf8_len(cursor);
		if (step == 0U) {
			dst[out_len++] = '_';
			cursor++;
			continue;
		}
		if (step == 1U) {
			byte = cursor[0];
			if (byte == '/' ||
			    (mask_onedrive != 0 && names_is_onedrive_bad_char((unsigned char)byte) != 0) ||
			    (mask_controls != 0 && names_is_control_char((unsigned char)byte) != 0))
				dst[out_len++] = '_';
			else
				dst[out_len++] = (char)byte;
			cursor++;
			continue;
		}
		memcpy(dst + out_len, cursor, step);
		out_len += step;
		cursor += step;
	}
	dst[out_len] = '\0';

	/* Succeeded: dst contains valid UTF-8 without forbidden single-byte chars. */
	return out_len;
}

/* Finds the extension suffix from the last '.' excluding index 0 and >= 17-byte suffixes. */
static void
names_split_ext(
	const char *name,
	size_t len,
	int folder,
	size_t *stem_len,
	size_t *ext_off,
	size_t *ext_len)
{
	size_t index;

	/* Folders never carry a file extension. */
	*stem_len = len;
	*ext_off = len;
	*ext_len = 0U;
	if (folder != 0 || len == 0U)
		return;

	/* Scans backwards for the final dot after index 0 within 16 bytes of the end. */
	for (index = len; index > 1U; index--) {
		if (name[index - 1U] == '.') {
			if (len - (index - 1U) < NAMES_EXT_LIMIT) {
				*stem_len = index - 1U;
				*ext_off = index - 1U;
				*ext_len = len - (index - 1U);
			}
			return;
		}
	}
}

/* Returns the longest UTF-8 byte prefix of text that does not exceed max_bytes. */
static size_t
names_utf8_prefix(
	const char *text,
	size_t len,
	size_t max_bytes)
{
	size_t pos;
	unsigned step;

	/* Steps across whole valid UTF-8 characters within max_bytes. */
	pos = 0U;
	while (pos < len) {
		step = names_utf8_len((const unsigned char *)(text + pos));
		if (step == 0U)
			step = 1U;
		if (pos + step > max_bytes)
			break;
		pos += step;
	}
	return pos;
}

/* Formats "<stem_prefix> (<tag>)<ext>" within 255 bytes on UTF-8 boundaries. */
static void
names_format_with_tag(
	const char *clean,
	size_t clean_len,
	int folder,
	const char *tag,
	char out[256])
{
	size_t stem_len;
	size_t ext_off;
	size_t ext_len;
	size_t tag_len;
	size_t max_tag;
	size_t keep_stem;
	size_t pos;

	/* Splits any file extension first so the extension stays intact. */
	names_split_ext(clean, clean_len, folder, &stem_len, &ext_off, &ext_len);
	tag_len = strlen(tag);
	max_tag = NAMES_OUT_MAX - 3U - ext_len;
	if (stem_len > 0U && max_tag > 1U)
		max_tag--;
	if (tag_len > max_tag)
		tag_len = names_utf8_prefix(tag, tag_len, max_tag);

	/* Truncates the stem on a UTF-8 character boundary to fit 255 bytes total. */
	keep_stem = names_utf8_prefix(clean, stem_len, NAMES_OUT_MAX - 3U - tag_len - ext_len);
	pos = 0U;
	if (keep_stem > 0U) {
		memcpy(out + pos, clean, keep_stem);
		pos += keep_stem;
	}
	memcpy(out + pos, " (", 2U);
	pos += 2U;
	if (tag_len > 0U) {
		memcpy(out + pos, tag, tag_len);
		pos += tag_len;
	}
	out[pos++] = ')';
	if (ext_len > 0U) {
		memcpy(out + pos, clean + ext_off, ext_len);
		pos += ext_len;
	}
	out[pos] = '\0';
}
