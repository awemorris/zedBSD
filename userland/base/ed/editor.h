/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Declares the zedBSD userland editor interface.
 */

#ifndef KERN_ED_EDITOR_H
#define KERN_ED_EDITOR_H

#include <stddef.h>

/*
 * One line stored in an editor buffer.
 *
 * The byte length is kept beside the NUL-terminated copy so embedded NUL bytes
 * survive reading, printing, matching, substitution, and writing.
 */
struct ed_line {
	char *text;
	size_t length;
};

/*
 * The ordered sequence of lines held by the editor.
 *
 * Each entry owns its heap-allocated text buffer; current is SIZE_MAX when the
 * buffer holds no lines.
 */
struct ed_buffer {
	struct ed_line *line;
	size_t count;
	size_t capacity;
	size_t current;
};

void ed_buffer_init(struct ed_buffer *);
void ed_buffer_free(struct ed_buffer *);
int ed_buffer_copy(struct ed_buffer *, const struct ed_buffer *);
void ed_buffer_move(struct ed_buffer *, struct ed_buffer *);
int ed_buffer_insert(struct ed_buffer *, size_t, const char *, size_t);
int ed_buffer_delete(struct ed_buffer *, size_t, size_t);
int ed_buffer_replace(struct ed_buffer *, size_t, const char *, size_t);

#endif
