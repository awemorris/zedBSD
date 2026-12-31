/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The parts of a message (parts.c): each leaf of its MIME structure with its
 * type, its name and its decoded size, the bytes of one part written to a
 * file, the message without its attachments, and a name for a file of a
 * message that is safe on a disk.
 */

#ifndef MAILER_PARTS_H
#define MAILER_PARTS_H

#include "mail.h"

#include <stddef.h>
#include <stdint.h>

/* The most parts of a message that are told, and how deep they are looked for. */
#define ML_PARTS_MAX		200U
#define ML_PARTS_DEPTH_MAX	16

/*
 * One leaf of a message.  The offsets are into the raw message: from start
 * to end is the whole part with the line of its boundary, body and
 * body_length what it carries, still encoded.
 */
struct ml_part {
	char type[64];		/* "image/png", lower case */
	char charset[64];
	char name[ML_TEXT_MAX];	/* valid UTF-8, never empty when file is 1 */
	int64_t size;		/* decoded */
	int file;		/* an attachment */
	int image;		/* a picture inside the words */
	int encoding;
	size_t start;
	size_t end;
	size_t body;
	size_t body_length;
};

int ml_parts_read(const char *raw, size_t length, struct ml_part *parts, size_t capacity, size_t *count);	/* in order; ENOMEM */
int ml_part_write(const char *raw, const struct ml_part *part, int descriptor);				/* decoded; an errno value of write */
int ml_parts_file_name(const char *name, char *safe, size_t size);	/* a name for a file on a disk, at most 200 bytes; EINVAL: size below 201 */
int ml_parts_without_files(const char *raw, size_t length, char **rest, size_t *rest_length);		/* the same message without its attachments; the caller's */

#endif
