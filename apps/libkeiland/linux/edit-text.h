/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The text of the box of the title bar being edited, on a plain Wayland
 * compositor of Linux: its bytes (UTF-8, ended with a 0), the caret and the
 * other end of the selection, and the editing of them.  Nothing here draws
 * (chrome-field.c does).  An offset is always a character's start or the
 * text's end.  The text may be secret and goes into no line.
 */

#ifndef KEIUI_CHROME_EDIT_TEXT_H
#define KEIUI_CHROME_EDIT_TEXT_H

#include <stddef.h>

/* The room of the text, with its ending 0, and the most bytes it holds. */
#define KEIUI_CHROME_TEXT_SIZE	8192U
#define KEIUI_CHROME_TEXT_MOST	(KEIUI_CHROME_TEXT_SIZE - 1U)

/* Where keiui_chrome_text_move takes the caret: a character or a word back or on, or an end of the text. */
enum keiui_chrome_motion {
	KEIUI_CHROME_LEFT,
	KEIUI_CHROME_RIGHT,
	KEIUI_CHROME_WORD_LEFT,
	KEIUI_CHROME_WORD_RIGHT,
	KEIUI_CHROME_HOME,
	KEIUI_CHROME_END
};

/*
 * One line of text being edited: the bytes, their count, the caret, and the
 * anchor (the selection is what lies between the two; equal, nothing is
 * selected).
 */
struct chrome_text {
	char text[KEIUI_CHROME_TEXT_SIZE];
	size_t length;
	size_t caret;
	size_t anchor;
};

/* Sets the whole text, cut at a character's start, with the caret at its end and nothing selected. */
void keiui_chrome_text_set(struct chrome_text *line, const char *string);

/* Puts a string in place of the selection, without its control characters, as much of it as fits; 1 when the text changed. */
int keiui_chrome_text_insert(struct chrome_text *line, const char *string);

/* Erases the selection; 1 when there was one. */
int keiui_chrome_text_erase(struct chrome_text *line);

/* Erases the selection, else the character before the caret; 1 when the text changed. */
int keiui_chrome_text_backspace(struct chrome_text *line);

/* Erases the selection, else the character after the caret; 1 when the text changed. */
int keiui_chrome_text_delete(struct chrome_text *line);

/* Erases bytes before and after the selection (whole characters), as an input method asks; 1 when the text changed. */
int keiui_chrome_text_delete_around(struct chrome_text *line, size_t before, size_t after);

/* Moves the caret (enum keiui_chrome_motion), keeping the selection's other end when extend is set. */
void keiui_chrome_text_move(struct chrome_text *line, enum keiui_chrome_motion motion, int extend);

/* Selects the whole text, with the caret at its end. */
void keiui_chrome_text_select_all(struct chrome_text *line);

/* Gives the selection's ends in order. */
void keiui_chrome_text_selection(const struct chrome_text *line, size_t *start, size_t *end);

/* Reports the start of the character before an offset. */
size_t keiui_chrome_text_previous(const struct chrome_text *line, size_t at);

/* Reports the offset after the character at an offset. */
size_t keiui_chrome_text_next(const struct chrome_text *line, size_t at);

#endif
