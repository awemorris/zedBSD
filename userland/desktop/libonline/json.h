/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Bounded JSON parsing, serialization and typed field helpers built on top of
 * the mediastorage JSON tree.
 *
 * ol_json_parse checks UTF-8 validity, NUL absence, nesting depth and total
 * value count in one pass before parsing in place with mj_read_bytes, replacing
 * escaped lone surrogates and \u0000 with U+FFFD in a copy it wipes, without
 * modifying the caller's buffer.  ol_json_write runs the same pre-check on its output so a 0 return
 * guarantees the text can be parsed back by ol_json_parse.  Typed getters avoid
 * silent coercion while supporting 64-bit integer identifiers encoded as either
 * JSON numbers or digit strings, and RFC 3339 timestamps with mandatory UTC or
 * numeric offsets.
 */

#ifndef LIBONLINE_JSON_H
#define LIBONLINE_JSON_H

#include <stddef.h>
#include <stdint.h>
#include "userland/desktop/mediastorage/json.h"

/* Limits enforced by ol_json_parse and ol_json_write. */
#define OL_JSON_BYTES_MAX	(16U * 1024U * 1024U)
#define OL_JSON_DEPTH_MAX	32U
#define OL_JSON_VALUES_MAX	200000U

int ol_json_parse(const void *bytes, size_t length, struct mj_value **value);	/* EINVAL, EMSGSIZE, ENOMEM */
int ol_json_write(const struct mj_value *value, char **text, size_t *length);	/* 0: guaranteed parseable by ol_json_parse; EINVAL, EMSGSIZE, ENOMEM */
const char *ol_json_text(struct mj_value *object, const char *key);			/* NULL: not there, or no string */
struct mj_value *ol_json_object(struct mj_value *object, const char *key);
struct mj_value *ol_json_array(struct mj_value *object, const char *key);
int ol_json_integer(struct mj_value *object, const char *key, int64_t *number);	/* ENOENT, EINVAL, ERANGE; a number or a string of digits */
int ol_json_boolean(struct mj_value *object, const char *key, int *value);
int ol_json_time(const char *text, int64_t *seconds, int *nanoseconds);		/* RFC 3339 with Z or an offset */
int ol_json_set_text(struct mj_value *object, const char *key, const char *text);	/* EINVAL if key or text is not valid UTF-8 */
int ol_json_set_integer(struct mj_value *object, const char *key, int64_t number);
int ol_json_set_boolean(struct mj_value *object, const char *key, int value);

#endif
