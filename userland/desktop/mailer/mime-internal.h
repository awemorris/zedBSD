/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the readers of a message share: the types of a part and of a text
 * being built, and the functions of mime.c that parts.c uses too.
 */

#ifndef MAILER_MIME_INTERNAL_H
#define MAILER_MIME_INTERNAL_H

#include "mail.h"

#include <stddef.h>

/* The ways a part's bytes are encoded (Content-Transfer-Encoding). */
enum mime_encoding {
	MIME_ENCODING_PLAIN,
	MIME_ENCODING_QUOTED,
	MIME_ENCODING_BASE64
};

/*
 * A text being built: its bytes (allocated, NUL ended once anything is
 * appended), how many there are, and the room.
 */
struct mime_text {
	char *bytes;
	size_t length;
	size_t capacity;
};

/*
 * One part of a message as far as the body search needs it: where its
 * header fields and its body are in the raw message, its type
 * ("text/plain", lower case), its character set and boundary, how its
 * body is encoded, and the file name it gives (empty for none) and
 * whether it is an attachment by its disposition.
 */
struct mime_part {
	const char *header;
	size_t header_length;
	const char *body;
	size_t body_length;
	char type[64];
	char charset[32];
	char boundary[128];
	enum mime_encoding encoding;
	char file_name[ML_TEXT_MAX];
	int attachment;
};

int ml_mime_split(const char *raw, size_t length, struct mime_part *part);
int ml_mime_field(const char *header, size_t length, const char *name, char *value, size_t size);
void ml_mime_part_describe(struct mime_part *part);
int ml_mime_words(const char *value, char *decoded, size_t size);
int ml_mime_to_utf8(const char *bytes, size_t length, const char *charset, struct mime_text *text);

#endif
