/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Sanitization, JSON serialization and line formatting for service error
 * details (detail.h).
 *
 * Secret detection always runs before URL stripping and before truncation so
 * a credential hidden inside a URL query string or past byte 500 still causes
 * the entire message text to be cleared.  Temporary buffers that may hold
 * uncleaned input or decoded credentials are wiped before being freed.
 */

#include "userland/desktop/libonline/detail.h"
#include "userland/desktop/libonline/json.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Minimum length of an eyJ-prefixed JWT-like token that clears the text. */
#define DETAIL_JWT_MIN_LEN	20U

/* Minimum secret length checked across arbitrary base64/base64url runs. */
#define DETAIL_B64_SCAN_MIN_SEC	4U

/* Stack buffer size large enough for all four formatted detail lines. */
#define DETAIL_LINES_BUF_MAX	1024U

static void detail_wipe(void *ptr, size_t len);
static int detail_is_code_char(unsigned char ch);
static int detail_is_alnum(unsigned char ch);
static int detail_is_jwt_char(unsigned char ch);
static int detail_is_b64_data(unsigned char ch);
static int detail_is_space_byte(unsigned char ch);
static int detail_is_url_stop(unsigned char ch);
static int detail_is_bidi_or_ctrl(uint32_t cp);
static unsigned char detail_tolower(unsigned char ch);
static int detail_hex_val(unsigned char ch);
static int detail_b64_val(unsigned char ch);
static int detail_match_ci(const unsigned char *buf, size_t len, size_t pos, const char *lit, size_t lit_len);
static int detail_mem_contains(const unsigned char *haystack, size_t hlen, const unsigned char *needle, size_t nlen);
static size_t detail_percent_decode(const unsigned char *src, size_t slen, int plus_as_space, unsigned char *dst);
static size_t detail_b64_decode(const unsigned char *src, size_t slen, unsigned char *dst);
static size_t detail_b64_encode(const unsigned char *src, size_t slen, int url_safe, int pad, unsigned char *dst);
static int detail_has_token_pattern(const unsigned char *buf, size_t len);
static int detail_check_short_secret_b64(const unsigned char *buf, size_t blen, const unsigned char *sec, size_t slen);
static int detail_buf_has_secret(const unsigned char *buf, size_t blen, const char *const *secrets, size_t count, unsigned char *dec_buf);
static int detail_contains_secret(const unsigned char *said, size_t slen, const char *const *secrets, size_t count);
static size_t detail_strip_urls(const unsigned char *src, size_t slen, unsigned char *dst);
static int detail_decode_utf8(const unsigned char *data, size_t len, size_t pos, uint32_t *cp, size_t *seq_len);
static size_t detail_normalize_utf8(const unsigned char *src, size_t slen, char *out, size_t room);
static int detail_parse_uint64(struct mj_value *object, const char *key, uint64_t *number);
static int detail_set_uint64(struct mj_value *object, const char *key, uint64_t number);
static void detail_format_bytes_pair(uint64_t done, uint64_t total, char *out, size_t room);
static int detail_append_text(char *dst, size_t cap, size_t *len, const char *src);
static int detail_append_line(char *dst, size_t cap, size_t *len, const char *line);

/*
 * Copies a service error code or request identifier into code, keeping up to
 * 64 ASCII alphanumerics and '.', '_', '-' and stopping at the first other
 * character.
 */
void
ol_detail_code(
	const char *said,
	char *code,
	size_t room)
{
	size_t limit;
	size_t i;
	int allowed;

	/* Refuses an unusable destination buffer. */
	if (code == NULL || room == 0U)
		return;

	/* Clears output before scanning so NULL or invalid inputs yield "". */
	code[0] = '\0';
	if (said == NULL)
		return;

	/* Caps output to 64 characters or the caller's remaining buffer room. */
	limit = OL_DETAIL_CODE_MAX;
	if (room - 1U < limit)
		limit = room - 1U;

	/* Copies allowed identifier characters and truncates at the first other byte. */
	for (i = 0U; i < limit && said[i] != '\0'; i++) {
		allowed = detail_is_code_char((unsigned char)said[i]);
		if (allowed == 0)
			break;
		code[i] = said[i];
	}

	/* Terminates the sanitized identifier string. */
	code[i] = '\0';
}

/*
 * Sanitizes a service error message for user display and clipboard copy.
 *
 * Empties the entire string if any supplied secret (raw, percent-encoded,
 * base64, base64url or Basic), an eyJ token of at least 20 characters, or any
 * text following "Bearer " appears anywhere in said.  Strips userinfo, query
 * strings and fragments from http/https URLs, collapses controls, newlines and
 * bidirectional overrides to single spaces, validates UTF-8, and truncates to
 * at most 500 bytes on a character boundary.
 */
void
ol_detail_clean(
	const char *said,
	const char *const *secrets,
	size_t count,
	char *text,
	size_t room)
{
	const unsigned char *raw;
	unsigned char *stripped;
	size_t raw_len;
	size_t stripped_len;
	size_t out_len;
	int found;

	/* Refuses an unusable destination buffer. */
	if (text == NULL || room == 0U)
		return;

	/* Always starts empty so every refusal or error fails closed. */
	text[0] = '\0';
	if (said == NULL || said[0] == '\0')
		return;

	/* Scans the complete raw input for secrets before URL stripping or truncation. */
	raw = (const unsigned char *)said;
	raw_len = strlen(said);
	found = detail_contains_secret(raw, raw_len, secrets, count);
	if (found != 0)
		return;

	/* Allocates a scratch buffer for URL stripping and fails closed on ENOMEM. */
	stripped = malloc(raw_len + 1U);
	if (stripped == NULL)
		return;

	/* Removes user:pass@, ?query and #fragment from http/https URLs. */
	stripped_len = detail_strip_urls(raw, raw_len, stripped);

	/* Validates UTF-8, collapses controls/newlines/bidi to spaces, and caps at 500 bytes. */
	out_len = detail_normalize_utf8(stripped, stripped_len, text, room);
	detail_wipe(stripped, raw_len + 1U);
	free(stripped);

	/* Re-checks the normalized result in case cleaning exposed a secret pattern. */
	if (out_len > 0U) {
		found = detail_contains_secret((const unsigned char *)text, out_len, secrets, count);
		if (found != 0) {
			detail_wipe(text, out_len);
			text[0] = '\0';
		}
	}
}

/*
 * Serializes an ol_detail record into a newly allocated JSON string.
 *
 * Sanitizes code, request and text before writing so stored JSON always obeys
 * field limits and valid UTF-8.  The caller owns *json and frees it with free.
 */
int
ol_detail_store(
	const struct ol_detail *detail,
	char **json)
{
	struct mj_value *root;
	char clean_code[65];
	char clean_request[65];
	char clean_text[501];
	int error;

	/* Validates arguments and clears output before allocating. */
	if (json != NULL)
		*json = NULL;
	if (detail == NULL || json == NULL)
		return EINVAL;

	/* Allocates the root JSON object. */
	root = mj_new(MJ_OBJECT);
	if (root == NULL)
		return ENOMEM;

	/* Enforces code, request and text sanitization on every stored record. */
	ol_detail_code(detail->code, clean_code, sizeof(clean_code));
	ol_detail_code(detail->request, clean_request, sizeof(clean_request));
	ol_detail_clean(detail->text, NULL, 0U, clean_text, sizeof(clean_text));

	/* Stores populated scalar and string fields into the JSON object. */
	if (detail->time != 0) {
		error = ol_json_set_integer(root, "time", detail->time);
		if (error != 0) {
			mj_free(root);
			return error;
		}
	}

	if (detail->status != 0) {
		error = ol_json_set_integer(root, "status", (int64_t)detail->status);
		if (error != 0) {
			mj_free(root);
			return error;
		}
	}

	if (clean_code[0] != '\0') {
		error = ol_json_set_text(root, "code", clean_code);
		if (error != 0) {
			mj_free(root);
			return error;
		}
	}

	if (clean_text[0] != '\0') {
		error = ol_json_set_text(root, "text", clean_text);
		if (error != 0) {
			mj_free(root);
			return error;
		}
	}

	if (clean_request[0] != '\0') {
		error = ol_json_set_text(root, "request", clean_request);
		if (error != 0) {
			mj_free(root);
			return error;
		}
	}

	if (detail->done != 0U) {
		error = detail_set_uint64(root, "done", detail->done);
		if (error != 0) {
			mj_free(root);
			return error;
		}
	}

	if (detail->total != 0U) {
		error = detail_set_uint64(root, "total", detail->total);
		if (error != 0) {
			mj_free(root);
			return error;
		}
	}

	if (detail->attempts != 0U) {
		error = detail_set_uint64(root, "attempts", (uint64_t)detail->attempts);
		if (error != 0) {
			mj_free(root);
			return error;
		}
	}

	/* Serializes the object to an owned UTF-8 JSON string. */
	error = ol_json_write(root, json, NULL);
	mj_free(root);
	if (error != 0)
		return error;

	/* Succeeded: caller owns *json. */
	return 0;
}

/*
 * Parses a JSON detail record into *detail, sanitizing string fields on read.
 *
 * Unknown JSON fields are ignored and omitted fields default to zero or empty.
 * Returns 0 on success, or an errno value with *detail cleared on failure.
 */
int
ol_detail_read(
	const char *json,
	struct ol_detail *detail)
{
	struct mj_value *root;
	struct mj_value *child;
	struct ol_detail parsed;
	int64_t sval;
	uint64_t uval;
	int error;

	/* Clears output and validates pointers. */
	if (detail != NULL)
		memset(detail, 0, sizeof(*detail));
	if (json == NULL || detail == NULL)
		return EINVAL;

	/* Parses the JSON text with full UTF-8 and depth validation. */
	root = NULL;
	error = ol_json_parse(json, strlen(json), &root);
	if (error != 0)
		return error;

	/* Requires a top-level JSON object. */
	if (root->type != MJ_OBJECT) {
		mj_free(root);
		return EINVAL;
	}

	/* Populates a staging structure so failures leave *detail zeroed. */
	memset(&parsed, 0, sizeof(parsed));

	/* Reads optional timestamp in Unix seconds. */
	error = ol_json_integer(root, "time", &sval);
	if (error == 0) {
		parsed.time = sval;
	} else if (error != ENOENT) {
		mj_free(root);
		return error;
	}

	/* Reads optional HTTP or protocol status code. */
	error = ol_json_integer(root, "status", &sval);
	if (error == 0) {
		if (sval < (int64_t)INT_MIN || sval > (int64_t)INT_MAX) {
			mj_free(root);
			return ERANGE;
		}

		/* Stores the validated integer status code. */
		parsed.status = (int)sval;
	} else if (error != ENOENT) {
		mj_free(root);
		return error;
	}

	/* Reads and sanitizes optional error code string. */
	child = mj_get(root, "code");
	if (child != NULL) {
		if (child->type != MJ_STRING || child->text == NULL) {
			mj_free(root);
			return EINVAL;
		}

		/* Applies the 64-byte identifier filter to the parsed code. */
		ol_detail_code(child->text, parsed.code, sizeof(parsed.code));
	}

	/* Reads and sanitizes optional service error text. */
	child = mj_get(root, "text");
	if (child != NULL) {
		if (child->type != MJ_STRING || child->text == NULL) {
			mj_free(root);
			return EINVAL;
		}

		/* Applies UTF-8, URL and token sanitization to the parsed text. */
		ol_detail_clean(child->text, NULL, 0U, parsed.text, sizeof(parsed.text));
	}

	/* Reads and sanitizes optional request identifier string. */
	child = mj_get(root, "request");
	if (child != NULL) {
		if (child->type != MJ_STRING || child->text == NULL) {
			mj_free(root);
			return EINVAL;
		}

		/* Applies the 64-byte identifier filter to the parsed request ID. */
		ol_detail_code(child->text, parsed.request, sizeof(parsed.request));
	}

	/* Reads optional confirmed byte count. */
	error = detail_parse_uint64(root, "done", &uval);
	if (error == 0) {
		parsed.done = uval;
	} else if (error != ENOENT) {
		mj_free(root);
		return error;
	}

	/* Reads optional total byte count. */
	error = detail_parse_uint64(root, "total", &uval);
	if (error == 0) {
		parsed.total = uval;
	} else if (error != ENOENT) {
		mj_free(root);
		return error;
	}

	/* Reads optional attempt counter. */
	error = detail_parse_uint64(root, "attempts", &uval);
	if (error == 0) {
		if (uval > (uint64_t)UINT_MAX) {
			mj_free(root);
			return ERANGE;
		}

		/* Stores the validated unsigned attempt count. */
		parsed.attempts = (unsigned)uval;
	} else if (error != ENOENT) {
		mj_free(root);
		return error;
	}

	mj_free(root);
	*detail = parsed;

	/* Succeeded: *detail holds the sanitized parsed fields. */
	return 0;
}

/*
 * Formats the structured detail fields into multi-line text shared by on-screen
 * display and Copy.
 *
 * Emits only lines whose fields are present.  Returns 0 when the entire output
 * fits in room, EINVAL on NULL/zero arguments, or ERANGE after writing a valid
 * UTF-8 NUL-terminated prefix when room is too small.
 */
int
ol_detail_lines(
	const struct ol_detail *detail,
	char *text,
	size_t room)
{
	char full[DETAIL_LINES_BUF_MAX];
	char line[600];
	char part[128];
	char clean_code[65];
	char clean_text[501];
	char clean_request[65];
	struct tm local_tm;
	const struct tm *converted;
	time_t when;
	size_t full_len;
	size_t line_len;
	size_t pos;
	size_t out_len;
	size_t seq_len;
	uint32_t cp;
	int valid;

	/* Validates arguments and clears output. */
	if (text != NULL && room > 0U)
		text[0] = '\0';
	if (detail == NULL || text == NULL || room == 0U)
		return EINVAL;

	/* Sanitizes string fields defensively so raw caller edits cannot leak. */
	ol_detail_code(detail->code, clean_code, sizeof(clean_code));
	ol_detail_clean(detail->text, NULL, 0U, clean_text, sizeof(clean_text));
	ol_detail_code(detail->request, clean_request, sizeof(clean_request));

	full[0] = '\0';
	full_len = 0U;

	/* Line 1: local HH:MM time, HTTP status number and service error code. */
	line[0] = '\0';
	line_len = 0U;
	if (detail->time > 0) {
		when = (time_t)detail->time;
		if ((int64_t)when == detail->time) {
			converted = localtime_r(&when, &local_tm);
			if (converted != NULL) {
				(void)snprintf(part, sizeof(part), "%02d:%02d",
					       local_tm.tm_hour,
					       local_tm.tm_min);
				(void)detail_append_text(line, sizeof(line), &line_len, part);
			}
		}
	}

	if (detail->status > 0) {
		if (line_len > 0U)
			(void)detail_append_text(line, sizeof(line), &line_len, " ");
		(void)snprintf(part, sizeof(part), "HTTP %d", detail->status);
		(void)detail_append_text(line, sizeof(line), &line_len, part);
	}

	if (clean_code[0] != '\0') {
		if (line_len > 0U)
			(void)detail_append_text(line, sizeof(line), &line_len, " ");
		(void)detail_append_text(line, sizeof(line), &line_len, clean_code);
	}

	if (line_len > 0U)
		(void)detail_append_line(full, sizeof(full), &full_len, line);

	/* Line 2: sanitized service message quoted on its own line. */
	if (clean_text[0] != '\0') {
		line[0] = '\0';
		line_len = 0U;
		(void)detail_append_text(line, sizeof(line), &line_len, "\"");
		(void)detail_append_text(line, sizeof(line), &line_len, clean_text);
		(void)detail_append_text(line, sizeof(line), &line_len, "\"");
		(void)detail_append_line(full, sizeof(full), &full_len, line);
	}

	/* Line 3: byte transfer progress (when total > 0) and attempt count. */
	if (detail->total > 0U || detail->attempts > 0U) {
		line[0] = '\0';
		line_len = 0U;
		if (detail->total > 0U) {
			detail_format_bytes_pair(detail->done, detail->total, part, sizeof(part));
			(void)detail_append_text(line, sizeof(line), &line_len, part);
			(void)detail_append_text(line, sizeof(line), &line_len, " received");
		}

		/* Appends attempt count after a bullet separator when bytes were shown. */
		if (detail->attempts > 0U) {
			if (line_len > 0U)
				(void)detail_append_text(line, sizeof(line), &line_len, " \xc2\xb7 ");
			(void)snprintf(part, sizeof(part), "Attempts: %u", detail->attempts);
			(void)detail_append_text(line, sizeof(line), &line_len, part);
		}

		/* Emits the completed progress and attempts line. */
		(void)detail_append_line(full, sizeof(full), &full_len, line);
	}

	/* Line 4: service request identifier. */
	if (clean_request[0] != '\0') {
		line[0] = '\0';
		line_len = 0U;
		(void)detail_append_text(line, sizeof(line), &line_len, "Request ID ");
		(void)detail_append_text(line, sizeof(line), &line_len, clean_request);
		(void)detail_append_line(full, sizeof(full), &full_len, line);
	}

	/* Copies the entire text directly when it fits in the caller's buffer. */
	if (full_len + 1U <= room) {
		memcpy(text, full, full_len + 1U);

		/* Succeeded: all populated lines fit in room. */
		return 0;
	}

	/* Truncates on a whole UTF-8 character boundary when room is too small. */
	pos = 0U;
	out_len = 0U;
	while (pos < full_len) {
		valid = detail_decode_utf8((const unsigned char *)full, full_len, pos, &cp, &seq_len);
		if (valid == 0)
			seq_len = 1U;
		if (out_len + seq_len >= room)
			break;
		memcpy(text + out_len, full + pos, seq_len);
		out_len += seq_len;
		pos += seq_len;
	}

	/* Terminates the truncated UTF-8 prefix. */
	text[out_len] = '\0';

	/* Reports truncation while leaving text valid and NUL-terminated. */
	return ERANGE;
}

/* Overwrites a temporary memory buffer with zeroes before release. */
static void
detail_wipe(
	void *ptr,
	size_t len)
{
	volatile unsigned char *bytes;
	size_t i;

	/* Ignores NULL or empty ranges. */
	if (ptr == NULL || len == 0U)
		return;

	/* Clears each byte through a volatile pointer so stores are not elided. */
	bytes = ptr;
	for (i = 0U; i < len; i++)
		bytes[i] = 0U;
}

/* Tells whether ch is permitted in a service error code or request identifier. */
static int
detail_is_code_char(
	unsigned char ch)
{
	/* Accepts ASCII letters, digits, '.', '_' and '-'. */
	if (ch >= 'A' && ch <= 'Z')
		return 1;
	if (ch >= 'a' && ch <= 'z')
		return 1;
	if (ch >= '0' && ch <= '9')
		return 1;
	if (ch == '.' || ch == '_' || ch == '-')
		return 1;

	/* Character terminates the identifier. */
	return 0;
}

/* Tells whether ch is an ASCII letter or decimal digit. */
static int
detail_is_alnum(
	unsigned char ch)
{
	/* Matches ASCII A-Z, a-z and 0-9. */
	if (ch >= 'A' && ch <= 'Z')
		return 1;
	if (ch >= 'a' && ch <= 'z')
		return 1;
	if (ch >= '0' && ch <= '9')
		return 1;

	/* Not an ASCII alphanumeric byte. */
	return 0;
}

/* Tells whether ch may appear inside a JWT or base64 token word. */
static int
detail_is_jwt_char(
	unsigned char ch)
{
	/* Matches base64, base64url, padding and JWT segment separator characters. */
	if (ch >= 'A' && ch <= 'Z')
		return 1;
	if (ch >= 'a' && ch <= 'z')
		return 1;
	if (ch >= '0' && ch <= '9')
		return 1;
	if (ch == '.' || ch == '_' || ch == '-' || ch == '+' || ch == '/' || ch == '=')
		return 1;

	/* Not a token character. */
	return 0;
}

/* Tells whether ch is a base64 or base64url data alphabet character. */
static int
detail_is_b64_data(
	unsigned char ch)
{
	/* Matches standard base64 (+, /) and base64url (-, _) data characters. */
	if (ch >= 'A' && ch <= 'Z')
		return 1;
	if (ch >= 'a' && ch <= 'z')
		return 1;
	if (ch >= '0' && ch <= '9')
		return 1;
	if (ch == '+' || ch == '/' || ch == '-' || ch == '_')
		return 1;

	/* Not a base64 data character. */
	return 0;
}

/* Tells whether ch is an ASCII whitespace byte. */
static int
detail_is_space_byte(
	unsigned char ch)
{
	/* Matches space, tab and vertical/line whitespace bytes. */
	if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\v' || ch == '\f')
		return 1;

	/* Not ASCII whitespace. */
	return 0;
}

/* Tells whether ch ends an http/https URL embedded in free text. */
static int
detail_is_url_stop(
	unsigned char ch)
{
	/* Stops on control bytes, whitespace, non-ASCII bytes and prose delimiters. */
	if (ch <= 0x20U || ch >= 0x7fU)
		return 1;
	if (ch == '"' || ch == '\'' || ch == '<' || ch == '>')
		return 1;
	if (ch == '(' || ch == ')' || ch == '{' || ch == '}')
		return 1;

	/* Character may still belong to the URL. */
	return 0;
}

/* Tells whether cp is a control character, line separator or bidi control. */
static int
detail_is_bidi_or_ctrl(
	uint32_t cp)
{
	/* Rejects ASCII C0 controls and DEL. */
	if (cp <= 0x1fU || cp == 0x7fU)
		return 1;

	/* Rejects Unicode C1 controls including NEXT LINE (U+0085). */
	if (cp >= 0x80U && cp <= 0x9fU)
		return 1;

	/* Rejects Arabic Letter Mark and Left/Right-to-Left Marks. */
	if (cp == 0x061cU || cp == 0x200eU || cp == 0x200fU)
		return 1;

	/* Rejects Unicode line/paragraph separators and bidi embeddings/overrides. */
	if (cp >= 0x2028U && cp <= 0x202eU)
		return 1;

	/* Rejects Unicode bidi isolate formatting characters. */
	if (cp >= 0x2066U && cp <= 0x2069U)
		return 1;

	/* Code point is a normal displayable character. */
	return 0;
}

/* Converts an ASCII uppercase letter to lowercase. */
static unsigned char
detail_tolower(
	unsigned char ch)
{
	/* Folds only ASCII A-Z without depending on locale. */
	if (ch >= 'A' && ch <= 'Z')
		return (unsigned char)(ch + ('a' - 'A'));

	/* Returns all other bytes unchanged. */
	return ch;
}

/* Converts one ASCII hexadecimal digit to 0..15, or -1 if invalid. */
static int
detail_hex_val(
	unsigned char ch)
{
	/* Decodes decimal digits and upper/lowercase hex letters. */
	if (ch >= '0' && ch <= '9')
		return (int)(ch - '0');
	if (ch >= 'a' && ch <= 'f')
		return (int)(ch - 'a' + 10);
	if (ch >= 'A' && ch <= 'F')
		return (int)(ch - 'A' + 10);

	/* Byte is not a hexadecimal digit. */
	return -1;
}

/* Converts one base64 or base64url character to 0..63, or -1 if invalid. */
static int
detail_b64_val(
	unsigned char ch)
{
	/* Maps both standard (+, /) and URL-safe (-, _) alphabets together. */
	if (ch >= 'A' && ch <= 'Z')
		return (int)(ch - 'A');
	if (ch >= 'a' && ch <= 'z')
		return (int)(ch - 'a' + 26);
	if (ch >= '0' && ch <= '9')
		return (int)(ch - '0' + 52);
	if (ch == '+' || ch == '-')
		return 62;
	if (ch == '/' || ch == '_')
		return 63;

	/* Byte is not in the base64 or base64url data alphabet. */
	return -1;
}

/* Tests whether buf[pos..] begins with ASCII lowercase literal lit case-insensitively. */
static int
detail_match_ci(
	const unsigned char *buf,
	size_t len,
	size_t pos,
	const char *lit,
	size_t lit_len)
{
	size_t i;
	unsigned char lowered;

	/* Refuses when fewer bytes remain than the literal length. */
	if (pos > len || len - pos < lit_len)
		return 0;

	/* Compares each byte after ASCII lowercasing. */
	for (i = 0U; i < lit_len; i++) {
		lowered = detail_tolower(buf[pos + i]);
		if (lowered != (unsigned char)lit[i])
			return 0;
	}

	/* Matched the full literal. */
	return 1;
}

/* Searches haystack of length hlen for needle of length nlen without assuming NUL. */
static int
detail_mem_contains(
	const unsigned char *haystack,
	size_t hlen,
	const unsigned char *needle,
	size_t nlen)
{
	size_t i;
	size_t limit;
	int cmp;

	/* Refuses empty needles or needles longer than the haystack. */
	if (nlen == 0U || nlen > hlen)
		return 0;

	/* Scans every candidate offset, filtering on the first byte before memcmp. */
	limit = hlen - nlen;
	for (i = 0U; i <= limit; i++) {
		if (haystack[i] != needle[0])
			continue;
		cmp = memcmp(haystack + i, needle, nlen);
		if (cmp == 0)
			return 1;
	}

	/* Needle did not occur in haystack. */
	return 0;
}

/* Decodes %XX escapes (and optionally '+' to space) into dst (at most slen bytes). */
static size_t
detail_percent_decode(
	const unsigned char *src,
	size_t slen,
	int plus_as_space,
	unsigned char *dst)
{
	size_t i;
	size_t out;
	int hi;
	int lo;

	/* Walks every input byte, decoding valid %XX triples in one pass. */
	i = 0U;
	out = 0U;
	while (i < slen) {
		if (src[i] == '%' && i + 2U < slen) {
			hi = detail_hex_val(src[i + 1U]);
			lo = detail_hex_val(src[i + 2U]);
			if (hi >= 0 && lo >= 0) {
				dst[out] = (unsigned char)((hi << 4) | lo);
				out++;
				i += 3U;
				continue;
			}
		}

		/* Optionally translates '+' to space in form-encoded query strings. */
		if (plus_as_space != 0 && src[i] == '+') {
			dst[out] = ' ';
			out++;
			i++;
			continue;
		}

		/* Copies all other bytes verbatim. */
		dst[out] = src[i];
		out++;
		i++;
	}

	/* Reports decoded byte count. */
	return out;
}

/* Decodes a contiguous run of base64/base64url data characters into dst. */
static size_t
detail_b64_decode(
	const unsigned char *src,
	size_t slen,
	unsigned char *dst)
{
	size_t i;
	size_t out;
	size_t rem;
	int v0;
	int v1;
	int v2;
	int v3;

	/* Decodes complete 4-character quanta into 3-byte blocks. */
	i = 0U;
	out = 0U;
	while (i + 4U <= slen) {
		v0 = detail_b64_val(src[i]);
		v1 = detail_b64_val(src[i + 1U]);
		v2 = detail_b64_val(src[i + 2U]);
		v3 = detail_b64_val(src[i + 3U]);
		if (v0 < 0 || v1 < 0 || v2 < 0 || v3 < 0)
			return out;
		dst[out] = (unsigned char)((v0 << 2) | (v1 >> 4));
		dst[out + 1U] = (unsigned char)(((v1 & 0x0f) << 4) | (v2 >> 2));
		dst[out + 2U] = (unsigned char)(((v2 & 0x03) << 6) | v3);
		out += 3U;
		i += 4U;
	}

	/* Decodes a trailing 2- or 3-character partial quantum without padding. */
	rem = slen - i;
	if (rem == 3U) {
		v0 = detail_b64_val(src[i]);
		v1 = detail_b64_val(src[i + 1U]);
		v2 = detail_b64_val(src[i + 2U]);
		if (v0 >= 0 && v1 >= 0 && v2 >= 0) {
			dst[out] = (unsigned char)((v0 << 2) | (v1 >> 4));
			dst[out + 1U] = (unsigned char)(((v1 & 0x0f) << 4) | (v2 >> 2));
			out += 2U;
		}
	} else if (rem == 2U) {
		v0 = detail_b64_val(src[i]);
		v1 = detail_b64_val(src[i + 1U]);
		if (v0 >= 0 && v1 >= 0) {
			dst[out] = (unsigned char)((v0 << 2) | (v1 >> 4));
			out += 1U;
		}
	}

	/* Reports decoded byte count. */
	return out;
}

/* Encodes src bytes as base64 or base64url with optional '=' padding into dst. */
static size_t
detail_b64_encode(
	const unsigned char *src,
	size_t slen,
	int url_safe,
	int pad,
	unsigned char *dst)
{
	static const char std_alpha[] =
		"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	static const char url_alpha[] =
		"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
	const char *alpha;
	size_t i;
	size_t out;
	size_t rem;
	unsigned int b0;
	unsigned int b1;
	unsigned int b2;

	/* Selects the standard or URL-safe base64 alphabet. */
	alpha = std_alpha;
	if (url_safe != 0)
		alpha = url_alpha;

	/* Encodes complete 3-byte blocks into 4 characters each. */
	i = 0U;
	out = 0U;
	while (i + 3U <= slen) {
		b0 = src[i];
		b1 = src[i + 1U];
		b2 = src[i + 2U];
		dst[out] = (unsigned char)alpha[b0 >> 2];
		dst[out + 1U] = (unsigned char)alpha[((b0 & 0x03U) << 4) | (b1 >> 4)];
		dst[out + 2U] = (unsigned char)alpha[((b1 & 0x0fU) << 2) | (b2 >> 6)];
		dst[out + 3U] = (unsigned char)alpha[b2 & 0x3fU];
		out += 4U;
		i += 3U;
	}

	/* Encodes the final 1 or 2 bytes and appends '=' padding if requested. */
	rem = slen - i;
	if (rem == 2U) {
		b0 = src[i];
		b1 = src[i + 1U];
		dst[out] = (unsigned char)alpha[b0 >> 2];
		dst[out + 1U] = (unsigned char)alpha[((b0 & 0x03U) << 4) | (b1 >> 4)];
		dst[out + 2U] = (unsigned char)alpha[(b1 & 0x0fU) << 2];
		out += 3U;
		if (pad != 0) {
			dst[out] = '=';
			out++;
		}
	} else if (rem == 1U) {
		b0 = src[i];
		dst[out] = (unsigned char)alpha[b0 >> 2];
		dst[out + 1U] = (unsigned char)alpha[(b0 & 0x03U) << 4];
		out += 2U;
		if (pad != 0) {
			dst[out] = '=';
			dst[out + 1U] = '=';
			out += 2U;
		}
	}

	/* Reports encoded byte count. */
	return out;
}

/* Detects built-in JWT ("eyJ..." >= 20 chars) and "Bearer <token>" patterns. */
static int
detail_has_token_pattern(
	const unsigned char *buf,
	size_t len)
{
	size_t i;
	size_t j;
	size_t run_len;
	int prev_alnum;
	int is_jwt;
	int is_bearer;
	int is_space;

	/* Scans every byte for eyJ tokens and Bearer authorization values. */
	for (i = 0U; i < len; i++) {
		prev_alnum = 0;
		if (i > 0U)
			prev_alnum = detail_is_alnum(buf[i - 1U]);

		/* Checks for a word starting with exact "eyJ" of at least 20 token chars. */
		if (prev_alnum == 0 &&
		    len - i >= DETAIL_JWT_MIN_LEN &&
		    buf[i] == 'e' &&
		    buf[i + 1U] == 'y' &&
		    buf[i + 2U] == 'J') {
			j = i;
			while (j < len) {
				is_jwt = detail_is_jwt_char(buf[j]);
				if (is_jwt == 0)
					break;
				j++;
			}

			/* Excludes trailing sentence periods before measuring the token length. */
			while (j > i && buf[j - 1U] == '.')
				j--;
			run_len = j - i;
			if (run_len >= DETAIL_JWT_MIN_LEN)
				return 1;
		}

		/* Checks for case-insensitive "Bearer" followed by whitespace and a token. */
		if (prev_alnum == 0 && len - i >= 7U) {
			is_bearer = detail_match_ci(buf, len, i, "bearer", 6U);
			if (is_bearer != 0) {
				is_space = detail_is_space_byte(buf[i + 6U]);
				if (is_space != 0) {
					j = i + 6U;
					while (j < len) {
						is_space = detail_is_space_byte(buf[j]);
						if (is_space == 0)
							break;
						j++;
					}

					/* Any non-whitespace byte after "Bearer " triggers a full wipe. */
					if (j < len)
						return 1;
				}
			}
		}
	}

	/* No built-in token pattern found. */
	return 0;
}

/* Checks exact base64 and base64url spellings of a short secret (1..3 bytes). */
static int
detail_check_short_secret_b64(
	const unsigned char *buf,
	size_t blen,
	const unsigned char *sec,
	size_t slen)
{
	unsigned char enc[8];
	size_t elen;
	int found;

	/* Checks standard padded base64 (always 4 bytes for 1..3 byte inputs). */
	elen = detail_b64_encode(sec, slen, 0, 1, enc);
	found = detail_mem_contains(buf, blen, enc, elen);
	if (found != 0) {
		detail_wipe(enc, sizeof(enc));
		return 1;
	}

	/* Checks URL-safe unpadded base64url for 2- and 3-byte secrets. */
	if (slen >= 2U) {
		elen = detail_b64_encode(sec, slen, 1, 0, enc);
		found = detail_mem_contains(buf, blen, enc, elen);
		if (found != 0) {
			detail_wipe(enc, sizeof(enc));
			return 1;
		}
	}

	detail_wipe(enc, sizeof(enc));

	/* Short secret did not appear in base64 or base64url form. */
	return 0;
}

/* Checks one view of the input buffer for token patterns and encoded secrets. */
static int
detail_buf_has_secret(
	const unsigned char *buf,
	size_t blen,
	const char *const *secrets,
	size_t count,
	unsigned char *dec_buf)
{
	const unsigned char *sec;
	const void *pct;
	unsigned char *sec_dec;
	size_t k;
	size_t slen;
	size_t sec_dec_len;
	size_t i;
	size_t j;
	size_t rlen;
	size_t phase;
	size_t dlen;
	int found;
	int prev_alnum;
	int is_basic;
	int is_space;
	int is_b64;

	/* Rejects built-in JWT and Bearer token patterns regardless of secrets[]. */
	found = detail_has_token_pattern(buf, blen);
	if (found != 0)
		return 1;

	/* Stops here when the caller supplied no secrets to match against. */
	if (secrets == NULL || count == 0U)
		return 0;

	/* Checks direct matches and percent-decoded secret matches. */
	for (k = 0U; k < count; k++) {
		if (secrets[k] == NULL || secrets[k][0] == '\0')
			continue;
		sec = (const unsigned char *)secrets[k];
		slen = strlen(secrets[k]);

		found = detail_mem_contains(buf, blen, sec, slen);
		if (found != 0)
			return 1;

		/* Also checks the percent-decoded form of a secret containing '%'. */
		pct = memchr(sec, '%', slen);
		if (pct != NULL) {
			sec_dec = malloc(slen + 1U);
			if (sec_dec == NULL)
				return -1;
			sec_dec_len = detail_percent_decode(sec, slen, 0, sec_dec);
			found = detail_mem_contains(buf, blen, sec_dec, sec_dec_len);
			detail_wipe(sec_dec, slen + 1U);
			free(sec_dec);
			if (found != 0)
				return 1;
		}

		/* Checks exact base64/base64url forms for secrets shorter than 4 bytes. */
		if (slen < DETAIL_B64_SCAN_MIN_SEC) {
			found = detail_check_short_secret_b64(buf, blen, sec, slen);
			if (found != 0)
				return 1;
		}
	}

	/* Checks "Basic <b64>" payloads by decoding and matching any secret length. */
	for (i = 0U; i < blen; i++) {
		prev_alnum = 0;
		if (i > 0U)
			prev_alnum = detail_is_alnum(buf[i - 1U]);
		if (prev_alnum != 0 || blen - i < 7U)
			continue;

		is_basic = detail_match_ci(buf, blen, i, "basic", 5U);
		if (is_basic == 0)
			continue;

		is_space = detail_is_space_byte(buf[i + 5U]);
		if (is_space == 0)
			continue;

		/* Skips whitespace between Basic and the base64 credential payload. */
		j = i + 5U;
		while (j < blen) {
			is_space = detail_is_space_byte(buf[j]);
			if (is_space == 0)
				break;
			j++;
		}

		/* Measures the contiguous base64/base64url token after Basic. */
		rlen = 0U;
		while (j + rlen < blen) {
			is_b64 = detail_is_b64_data(buf[j + rlen]);
			if (is_b64 == 0)
				break;
			rlen++;
		}

		/* Requires at least two base64 characters to decode one byte. */
		if (rlen < 2U)
			continue;

		/* Decodes the Basic payload and tests every secret against it. */
		dlen = detail_b64_decode(buf + j, rlen, dec_buf);
		for (k = 0U; k < count; k++) {
			if (secrets[k] == NULL || secrets[k][0] == '\0')
				continue;
			sec = (const unsigned char *)secrets[k];
			slen = strlen(secrets[k]);
			found = detail_mem_contains(dec_buf, dlen, sec, slen);
			if (found != 0)
				return 1;
		}
	}

	/* Scans every base64/base64url run across all 4 quantum phases for secrets >= 4 bytes. */
	i = 0U;
	while (i < blen) {
		is_b64 = detail_is_b64_data(buf[i]);
		if (is_b64 == 0) {
			i++;
			continue;
		}

		/* Measures the full maximal run of base64/base64url data characters. */
		j = i;
		while (j < blen) {
			is_b64 = detail_is_b64_data(buf[j]);
			if (is_b64 == 0)
				break;
			j++;
		}

		/* Tries all four 6-bit alignment phases to catch embedded base64 or Basic strings. */
		rlen = j - i;
		if (rlen >= 6U) {
			for (phase = 0U; phase < 4U; phase++) {
				if (rlen <= phase || rlen - phase < 6U)
					break;
				dlen = detail_b64_decode(buf + i + phase, rlen - phase, dec_buf);
				for (k = 0U; k < count; k++) {
					if (secrets[k] == NULL)
						continue;
					slen = strlen(secrets[k]);
					if (slen < DETAIL_B64_SCAN_MIN_SEC)
						continue;
					sec = (const unsigned char *)secrets[k];
					found = detail_mem_contains(dec_buf, dlen, sec, slen);
					if (found != 0)
						return 1;
				}
			}
		}

		i = j;
	}

	/* No secret appeared in this view. */
	return 0;
}

/*
 * Scans raw, percent-decoded, form-decoded and double-percent-decoded views of
 * said for secrets or token patterns.  Returns 1 if found, 0 if clean, -1 on ENOMEM.
 */
static int
detail_contains_secret(
	const unsigned char *said,
	size_t slen,
	const char *const *secrets,
	size_t count)
{
	unsigned char *dec1;
	unsigned char *dec2;
	unsigned char *scratch;
	const void *mark;
	size_t dec1_len;
	size_t dec2_len;
	int found;

	/* Allocates working buffers sized to slen so all views fit without growth. */
	dec1 = malloc(slen + 1U);
	if (dec1 == NULL)
		return -1;

	/* Allocates a second decode buffer for double percent-encoded inputs. */
	dec2 = malloc(slen + 1U);
	if (dec2 == NULL) {
		free(dec1);
		return -1;
	}

	/* Allocates a reusable scratch buffer for base64/base64url decoding. */
	scratch = malloc(slen + 1U);
	if (scratch == NULL) {
		free(dec2);
		free(dec1);
		return -1;
	}

	/* View 1: checks the raw uncleaned bytes verbatim. */
	found = detail_buf_has_secret(said, slen, secrets, count, scratch);

	/* View 2: checks single percent-decoded bytes when '%' is present. */
	if (found == 0) {
		mark = memchr(said, '%', slen);
		if (mark != NULL) {
			dec1_len = detail_percent_decode(said, slen, 0, dec1);
			found = detail_buf_has_secret(dec1, dec1_len, secrets, count, scratch);

			/* View 3: checks double percent-decoded bytes when '%' remains. */
			if (found == 0) {
				mark = memchr(dec1, '%', dec1_len);
				if (mark != NULL) {
					dec2_len = detail_percent_decode(dec1, dec1_len, 0, dec2);
					found = detail_buf_has_secret(dec2, dec2_len, secrets, count, scratch);
				}
			}
		}
	}

	/* View 4: checks form-style '+'-as-space decoding when '+' is present. */
	if (found == 0) {
		mark = memchr(said, '+', slen);
		if (mark != NULL) {
			dec1_len = detail_percent_decode(said, slen, 1, dec1);
			found = detail_buf_has_secret(dec1, dec1_len, secrets, count, scratch);
		}
	}

	/* Wipes all temporary buffers before freeing so secrets do not linger on heap. */
	detail_wipe(scratch, slen + 1U);
	detail_wipe(dec2, slen + 1U);
	detail_wipe(dec1, slen + 1U);
	free(scratch);
	free(dec2);
	free(dec1);

	/* Reports whether any view matched a secret or encountered ENOMEM. */
	return found;
}

/* Strips user:pass@, ?query and #fragment from every http/https URL in src. */
static size_t
detail_strip_urls(
	const unsigned char *src,
	size_t slen,
	unsigned char *dst)
{
	size_t i;
	size_t out;
	size_t scheme_len;
	size_t url_start;
	size_t url_end;
	size_t auth_end;
	size_t host_start;
	size_t cut_pos;
	size_t p;
	int is_http;
	int is_https;
	int is_stop;

	/* Walks src once, rewriting each http:// or https:// span in place into dst. */
	i = 0U;
	out = 0U;
	while (i < slen) {
		scheme_len = 0U;
		is_https = detail_match_ci(src, slen, i, "https://", 8U);
		if (is_https != 0) {
			scheme_len = 8U;
		} else {
			is_http = detail_match_ci(src, slen, i, "http://", 7U);
			if (is_http != 0)
				scheme_len = 7U;
		}

		if (scheme_len == 0U) {
			dst[out] = src[i];
			out++;
			i++;
			continue;
		}

		/* Copies the scheme prefix verbatim. */
		memcpy(dst + out, src + i, scheme_len);
		out += scheme_len;
		url_start = i + scheme_len;

		/* Finds the end of the URL span in surrounding prose. */
		url_end = url_start;
		while (url_end < slen) {
			is_stop = detail_is_url_stop(src[url_end]);
			if (is_stop != 0)
				break;
			url_end++;
		}

		/* Locates the end of the authority component (first '/', '?' or '#'). */
		auth_end = url_start;
		while (auth_end < url_end &&
		       src[auth_end] != '/' &&
		       src[auth_end] != '?' &&
		       src[auth_end] != '#')
			auth_end++;

		/* Removes any userinfo ending at the last '@' inside the authority. */
		host_start = url_start;
		for (p = url_start; p < auth_end; p++) {
			if (src[p] == '@')
				host_start = p + 1U;
		}

		/* Cuts the URL at the first '?' query or '#' fragment marker. */
		cut_pos = host_start;
		while (cut_pos < url_end && src[cut_pos] != '?' && src[cut_pos] != '#')
			cut_pos++;

		/* Copies the remaining host and path segment without userinfo, query or fragment. */
		if (cut_pos > host_start) {
			memcpy(dst + out, src + host_start, cut_pos - host_start);
			out += cut_pos - host_start;
		}

		/* Advances past the stripped URL span. */
		i = url_end;
	}

	dst[out] = '\0';

	/* Reports stripped byte length. */
	return out;
}

/* Decodes one valid RFC 3629 UTF-8 code point at data[pos], returning 1 on success. */
static int
detail_decode_utf8(
	const unsigned char *data,
	size_t len,
	size_t pos,
	uint32_t *cp,
	size_t *seq_len)
{
	unsigned char lead;
	unsigned char cont;
	uint32_t code;
	uint32_t smallest;
	size_t need;
	size_t k;

	/* Rejects out-of-range offsets. */
	if (pos >= len)
		return 0;

	/* Handles single-byte ASCII directly. */
	lead = data[pos];
	if (lead < 0x80U) {
		*cp = (uint32_t)lead;
		*seq_len = 1U;
		return 1;
	}

	/* Classifies multi-byte lead bytes and sets minimum non-overlong code point. */
	if (lead >= 0xc2U && lead <= 0xdfU) {
		need = 1U;
		code = (uint32_t)(lead & 0x1fU);
		smallest = 0x80U;
	} else if (lead >= 0xe0U && lead <= 0xefU) {
		need = 2U;
		code = (uint32_t)(lead & 0x0fU);
		smallest = 0x800U;
	} else if (lead >= 0xf0U && lead <= 0xf4U) {
		need = 3U;
		code = (uint32_t)(lead & 0x07U);
		smallest = 0x10000U;
	} else {
		return 0;
	}

	/* Rejects truncated sequences at the end of the buffer. */
	if (need > len - pos - 1U)
		return 0;

	/* Validates every continuation byte (10xxxxxx). */
	for (k = 1U; k <= need; k++) {
		cont = data[pos + k];
		if ((cont & 0xc0U) != 0x80U)
			return 0;
		code = (code << 6U) | (uint32_t)(cont & 0x3fU);
	}

	/* Rejects overlong forms, UTF-16 surrogates and values past U+10FFFF. */
	if (code < smallest || code > 0x10ffffU)
		return 0;
	if (code >= 0xd800U && code <= 0xdfffU)
		return 0;

	*cp = code;
	*seq_len = need + 1U;

	/* Succeeded: decoded one valid UTF-8 code point. */
	return 1;
}

/*
 * Validates UTF-8, replaces invalid bytes with U+FFFD, collapses ASCII spaces,
 * control characters, newlines and bidi controls to single ASCII spaces, and
 * writes at most 500 bytes (or room - 1) on a whole UTF-8 character boundary.
 */
static size_t
detail_normalize_utf8(
	const unsigned char *src,
	size_t slen,
	char *out,
	size_t room)
{
	static const unsigned char replacement[3] = { 0xefU, 0xbfU, 0xbdU };
	const unsigned char *emit_bytes;
	size_t limit;
	size_t pos;
	size_t out_len;
	size_t seq_len;
	size_t emit_len;
	size_t need;
	uint32_t cp;
	int valid;
	int is_ctrl;
	int pending_space;

	/* Bounds output length to the smaller of 500 bytes and caller capacity. */
	limit = OL_DETAIL_TEXT_MAX;
	if (room - 1U < limit)
		limit = room - 1U;

	/* Streams code points into out while deferring spaces to trim ends cleanly. */
	pos = 0U;
	out_len = 0U;
	pending_space = 0;
	while (pos < slen) {
		valid = detail_decode_utf8(src, slen, pos, &cp, &seq_len);
		if (valid != 0) {
			is_ctrl = detail_is_bidi_or_ctrl(cp);
			if (cp == ' ' || is_ctrl != 0) {
				if (out_len > 0U)
					pending_space = 1;
				pos += seq_len;
				continue;
			}

			/* Keeps the valid non-space UTF-8 character bytes verbatim. */
			emit_bytes = src + pos;
			emit_len = seq_len;
			pos += seq_len;
		} else {
			/* Replaces each invalid byte with UTF-8 U+FFFD. */
			emit_bytes = replacement;
			emit_len = 3U;
			pos++;
		}

		/* Stops before splitting a multi-byte character or leaving a trailing space. */
		need = emit_len;
		if (pending_space != 0)
			need++;
		if (out_len + need > limit)
			break;

		/* Emits any deferred space separator before the next visible character. */
		if (pending_space != 0) {
			out[out_len] = ' ';
			out_len++;
			pending_space = 0;
		}

		/* Appends the character bytes into out. */
		memcpy(out + out_len, emit_bytes, emit_len);
		out_len += emit_len;
	}

	out[out_len] = '\0';

	/* Reports normalized UTF-8 byte length. */
	return out_len;
}

/* Parses an unsigned 64-bit integer member from a JSON number or digit string. */
static int
detail_parse_uint64(
	struct mj_value *object,
	const char *key,
	uint64_t *number)
{
	struct mj_value *child;
	const char *text;
	size_t i;
	uint64_t acc;
	uint64_t digit;

	/* Locates the named field in the JSON object. */
	child = mj_get(object, key);
	if (child == NULL)
		return ENOENT;

	/* Requires a JSON number or decimal digit string. */
	if ((child->type != MJ_NUMBER && child->type != MJ_STRING) || child->text == NULL)
		return EINVAL;

	/* Rejects empty strings, signs and non-digit characters. */
	text = child->text;
	if (text[0] == '\0')
		return EINVAL;

	/* Accumulates base-10 digits with overflow checks against UINT64_MAX. */
	acc = 0U;
	for (i = 0U; text[i] != '\0'; i++) {
		if (text[i] < '0' || text[i] > '9')
			return EINVAL;
		digit = (uint64_t)(text[i] - '0');
		if (acc > (UINT64_MAX - digit) / 10U)
			return ERANGE;
		acc = acc * 10U + digit;
	}

	*number = acc;

	/* Succeeded: *number holds the exact unsigned 64-bit integer. */
	return 0;
}

/* Stores an unsigned 64-bit integer member onto a JSON object without int64 truncation. */
static int
detail_set_uint64(
	struct mj_value *object,
	const char *key,
	uint64_t number)
{
	char buf[32];
	int error;

	/* Formats the exact base-10 unsigned value and stores it as a JSON number. */
	(void)snprintf(buf, sizeof(buf), "%llu", (unsigned long long)number);
	error = mj_set(object, key, MJ_NUMBER, buf);
	if (error != 0)
		return error;

	/* Succeeded: object holds the unsigned integer under key. */
	return 0;
}

/* Formats a done/total byte pair in shared decimal units (B, KB, MB, GB, TB). */
static void
detail_format_bytes_pair(
	uint64_t done,
	uint64_t total,
	char *out,
	size_t room)
{
	static const char *const units[] = { "KB", "MB", "GB", "TB" };
	uint64_t peak;
	uint64_t scale;
	uint64_t done_whole;
	uint64_t done_tenth;
	uint64_t total_whole;
	uint64_t total_tenth;
	unsigned unit;

	/* Chooses the unit from the larger of done and total. */
	peak = total;
	if (done > peak)
		peak = done;

	/* Formats values under 1 KB as exact whole bytes. */
	if (peak < 1000U) {
		(void)snprintf(out, room, "%llu / %llu B",
			       (unsigned long long)done,
			       (unsigned long long)total);
		return;
	}

	/* Selects the largest decimal unit (KB..TB) that peak reaches. */
	unit = 0U;
	scale = 1000U;
	while (unit < 3U && peak / scale >= 1000U) {
		scale *= 1000U;
		unit++;
	}

	/* Computes tenths for done without overflowing uint64_t. */
	done_whole = done / scale;
	done_tenth = ((done % scale) * 10U + scale / 2U) / scale;
	if (done_tenth >= 10U) {
		done_whole++;
		done_tenth = 0U;
	}

	/* Computes tenths for total without overflowing uint64_t. */
	total_whole = total / scale;
	total_tenth = ((total % scale) * 10U + scale / 2U) / scale;
	if (total_tenth >= 10U) {
		total_whole++;
		total_tenth = 0U;
	}

	(void)snprintf(out, room, "%llu.%llu / %llu.%llu %s",
		       (unsigned long long)done_whole,
		       (unsigned long long)done_tenth,
		       (unsigned long long)total_whole,
		       (unsigned long long)total_tenth,
		       units[unit]);
}

/* Appends src to dst within capacity cap, returning 0 on fit or ERANGE if truncated. */
static int
detail_append_text(
	char *dst,
	size_t cap,
	size_t *len,
	const char *src)
{
	size_t slen;
	size_t avail;

	/* Rejects invalid buffer state. */
	if (cap == 0U || *len >= cap)
		return ERANGE;

	/* Copies as much of src as fits while keeping dst NUL-terminated. */
	slen = strlen(src);
	avail = cap - 1U - *len;
	if (slen > avail) {
		memcpy(dst + *len, src, avail);
		*len += avail;
		dst[*len] = '\0';
		return ERANGE;
	}

	memcpy(dst + *len, src, slen);
	*len += slen;
	dst[*len] = '\0';

	/* Succeeded: full src appended to dst. */
	return 0;
}

/* Appends one non-empty line to dst, inserting '\n' before lines after the first. */
static int
detail_append_line(
	char *dst,
	size_t cap,
	size_t *len,
	const char *line)
{
	int error;

	/* Separates consecutive lines with a single newline character. */
	if (*len > 0U) {
		error = detail_append_text(dst, cap, len, "\n");
		if (error != 0)
			return error;
	}

	/* Appends the line body. */
	error = detail_append_text(dst, cap, len, line);
	if (error != 0)
		return error;

	/* Succeeded: line appended to dst. */
	return 0;
}
