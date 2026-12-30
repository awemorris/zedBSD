/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What Music's readers of each kind of file's tags share (tags.c, and
 * tags-id3.c for MP3): a text value copied into a field, a sound file's
 * length read with mediafile, and the MP3 reader.
 */

#ifndef MUSIC_TAGS_PRIVATE_H
#define MUSIC_TAGS_PRIVATE_H

#include "music.h"

#include <stddef.h>
#include <stdint.h>

/* The size of a file's first bytes looked at to tell its kind. */
#define TAGS_HEAD_SIZE		12U

/*
 * Copies a UTF-8 value into a text field of MU_TEXT_MAX bytes: as much as
 * fits, not cutting a character, and stopping at a NUL or a control character.
 */
void mu_tags_text(const unsigned char *value, size_t size, char *text);

/*
 * Reads a sound file's length and whether it has sound, with mediafile, into
 * the tags' duration_ms, has_sound and has_video (the rest is left as it is).
 * Returns 0, or the errno value media_file_open gave.
 */
int mu_tags_sound(const char *path, struct mu_tags *tags);

/*
 * Reads an MP3 file's tags into tags: the ID3v2 tag at its start, and for what
 * that does not say the ID3v1 tag at its end.  Damaged tags are read as far as
 * they go.  Returns 0 or ENOMEM.
 */
int mu_tags_id3(int fd, uint64_t size, struct mu_tags *tags);

#endif
