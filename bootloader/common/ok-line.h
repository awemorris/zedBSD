/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The line typed at the boot loader's command line: the keys that edit it,
 * the text cut from it and the lines typed before.
 */

#ifndef KERN_BOOTLOADER_COMMON_OK_LINE_H
#define KERN_BOOTLOADER_COMMON_OK_LINE_H

#include <stddef.h>

#include "bootloader/common/menu-key.h"
#include "bootloader/common/ok-prompt.h"

/* How many lines typed before are kept. */
#define ZBL_OK_HISTORY_MAX 8U

/* What a key did to the line. */
enum zbl_ok_line_result {
	ZBL_OK_LINE_SAME = 0,
	ZBL_OK_LINE_CHANGED,
	ZBL_OK_LINE_ENTERED,
	ZBL_OK_LINE_ESCAPED
};

/*
 * The line being typed, the text cut last and the lines typed before.
 *
 * history holds the lines from the oldest to the newest.  back counts how
 * many lines the person has gone back; at 0 the line is their own, which is
 * kept in aside while an older one is shown.
 */
struct zbl_ok_line {
	char text[ZBL_OK_LINE_MAX + 1U];
	size_t length;
	size_t cursor;
	char cut[ZBL_OK_LINE_MAX + 1U];
	size_t cut_length;
	char history[ZBL_OK_HISTORY_MAX][ZBL_OK_LINE_MAX + 1U];
	unsigned history_count;
	unsigned back;
	char aside[ZBL_OK_LINE_MAX + 1U];
};

/* Empties the line, the cut text and the history. */
void zbl_ok_line_init(struct zbl_ok_line *line);

/* Takes one key. */
enum zbl_ok_line_result zbl_ok_line_key(struct zbl_ok_line *line, const struct zbl_menu_key *key);

/* Puts the line into the history when remember is not 0, and empties it. */
void zbl_ok_line_done(struct zbl_ok_line *line, int remember);

/* Makes a text the one that Control-Y puts in; it is cut to the room. */
void zbl_ok_line_cut_set(struct zbl_ok_line *line, const char *bytes, size_t length);

#endif
