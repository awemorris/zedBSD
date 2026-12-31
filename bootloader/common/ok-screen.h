/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rows of the boot loader's command line: its output, the pause at the
 * end of a page, and what of them is seen with the line being typed.
 */

#ifndef KERN_BOOTLOADER_COMMON_OK_SCREEN_H
#define KERN_BOOTLOADER_COMMON_OK_SCREEN_H

#include <stddef.h>

#include "bootloader/common/ok-line.h"

/* The widest and the tallest grid, and how many rows are kept. */
#define ZBL_OK_COLUMNS_MAX	80U
#define ZBL_OK_ROWS_MAX		34U
#define ZBL_OK_KEPT_MAX		64U

/* A row the logo has no part in. */
#define ZBL_OK_NO_MARK		(-128)

/* One row of the output; mark is the row of the logo that is drawn with it. */
struct zbl_ok_row {
	char text[ZBL_OK_COLUMNS_MAX + 1U];
	unsigned length;
	int mark;
};

/* One row as it is seen; cursor is a column, or -1. */
struct zbl_ok_view {
	char text[ZBL_OK_COLUMNS_MAX + 1U];
	unsigned length;
	int cursor;
	int mark;
};

/*
 * The output of the command line.
 *
 * kept is a ring whose oldest row is at first.  open says that the last row
 * is not ended.  shown counts the rows begun since the last key, and paused
 * is 1 while the output waits for one.
 */
struct zbl_ok_screen {
	unsigned columns;
	unsigned rows;
	struct zbl_ok_row kept[ZBL_OK_KEPT_MAX];
	unsigned first;
	unsigned count;
	int open;
	unsigned shown;
	int paused;
};

/* Empties the output and takes the size of the grid. */
void zbl_ok_screen_init(struct zbl_ok_screen *screen, unsigned columns, unsigned rows);

/* Adds a whole row with a row of the logo; it is cut to the width and never pauses. */
void zbl_ok_screen_row_add(struct zbl_ok_screen *screen, const char *text, int mark);

/* Adds output and returns how many bytes were taken; fewer than all when a page is full. */
size_t zbl_ok_screen_write(struct zbl_ok_screen *screen, const char *bytes, size_t length);

/* Ends a row that is not ended. */
void zbl_ok_screen_fresh(struct zbl_ok_screen *screen);

/* Whether the output waits, and the two ways on: a page, or one row. */
int zbl_ok_screen_paused(const struct zbl_ok_screen *screen);
void zbl_ok_screen_page(struct zbl_ok_screen *screen);
void zbl_ok_screen_row_more(struct zbl_ok_screen *screen);

/* Makes the foot, a head and the line, which may be NULL, a part of the output, ends its row and starts a new page. */
void zbl_ok_screen_keep(struct zbl_ok_screen *screen, const char *head, const struct zbl_ok_line *line);

/* Gives one of the seen rows, from 0 at the top; head is NULL for no foot. */
void zbl_ok_screen_view(const struct zbl_ok_screen *screen, const char *head, const struct zbl_ok_line *line, unsigned index, struct zbl_ok_view *view);

#endif
