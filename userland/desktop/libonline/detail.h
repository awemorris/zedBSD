/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Sanitized service error details, JSON persistence and display formatting.
 *
 * All service-supplied error strings pass through ol_detail_code or
 * ol_detail_clean so credentials, session URLs, query parameters, control
 * characters and bidirectional overrides are removed before storage or display.
 * ol_detail_lines formats only the structured fields of ol_detail so what is
 * shown on screen and what Copy places on the clipboard are identical.
 */

#ifndef LIBONLINE_DETAIL_H
#define LIBONLINE_DETAIL_H

#include <stddef.h>
#include <stdint.h>

/* Maximum byte lengths for sanitized code, text and request identifier fields. */
#define OL_DETAIL_CODE_MAX	64U
#define OL_DETAIL_TEXT_MAX	500U
#define OL_DETAIL_REQUEST_MAX	64U

/*
 * Structured error detail record attached to a blocked or failed change.
 *
 * total == 0 indicates that byte progress does not apply and is omitted from
 * the formatted lines.
 */
struct ol_detail {
	int64_t time;
	int status;
	char code[65];
	char text[501];
	char request[65];
	uint64_t done;
	uint64_t total;
	unsigned attempts;
};

void ol_detail_clean(const char *said, const char *const *secrets, size_t count, char *text, size_t room);
void ol_detail_code(const char *said, char *code, size_t room);
int ol_detail_store(const struct ol_detail *detail, char **json);
int ol_detail_read(const char *json, struct ol_detail *detail);
int ol_detail_lines(const struct ol_detail *detail, char *text, size_t room);	/* what is shown and what Copy copies: the same */

#endif
