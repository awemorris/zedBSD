/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The text screen on the display.  Only one row's picture is kept, taken
 * from the firmware's pool, so a screen of any size costs no more than a row.
 * The characters on the display are kept besides, for the loader's last
 * screen is handed to the kernel as text.
 */

#include "text-view.h"

#include "bootloader/common/gallant-font.h"
#include "screen.h"

/* The colour the whole screen is filled with when it is opened. */
#define TEXT_VIEW_BACKGROUND	0xffffffU

/* The bytes of one pixel of the row's picture. */
#define TEXT_VIEW_PIXEL_BYTES	4U

/* The characters the font holds, and the one drawn for any other. */
#define TEXT_VIEW_FIRST_CHARACTER	0x20
#define TEXT_VIEW_LAST_CHARACTER	0x7e
#define TEXT_VIEW_UNKNOWN		'?'

/* What the display shows; shown_known is 0 when something else may have drawn on it. */
static struct zbl_uefi_text_screen shown;
static int shown_known;

static int text_view_attach(struct zbl_uefi_text_view *view, EFI_BOOT_SERVICES *boot, EFI_GRAPHICS_OUTPUT_PROTOCOL *gop);
static int text_view_draw(struct zbl_uefi_text_view *view, const uint8_t *changed);
static void text_view_newline(struct zbl_uefi_text_view *view, uint8_t *changed);
static void text_view_scroll(struct zbl_uefi_text_view *view, uint8_t *changed);
static void text_view_start(uint32_t width, uint32_t height, const struct zbl_text_layout *layout);
static void text_view_keep(unsigned row, const char *text, size_t length, int cursor, int mark_row);
static unsigned text_view_width(const struct zbl_uefi_text_view *view);
static unsigned text_view_height(const struct zbl_uefi_text_view *view);

/*
 * Lays the grid on the screen, takes the storage of one row and fills the
 * screen white.  Returns 0, leaving the screen as it was, when the screen
 * cannot take the pictures or there is no storage.
 */
int
zbl_uefi_text_view_open(
	struct zbl_uefi_text_view *view,
	EFI_BOOT_SERVICES *boot,
	EFI_GRAPHICS_OUTPUT_PROTOCOL *gop)
{
	const EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *info;
	EFI_STATUS status;
	UINTN bytes;
	void *pool;
	int usable;

	/* What the display showed is not known until the screen is white. */
	shown_known = 0;

	/* Nothing is held until everything has worked. */
	view->boot = boot;
	view->gop = gop;
	view->strip = 0;
	view->write_row = 0U;
	view->write_column = 0U;

	/* A screen the pictures cannot be drawn on. */
	usable = zbl_uefi_screen_usable(gop);
	if (!usable)
		return 0;

	/* One row of the grid laid on this screen. */
	info = gop->Mode->Info;
	zbl_text_layout_make(&view->layout, info->HorizontalResolution, info->VerticalResolution);
	bytes = (UINTN)text_view_width(view) * text_view_height(view) * TEXT_VIEW_PIXEL_BYTES;
	status = boot->AllocatePool(EfiLoaderData, bytes, &pool);
	if (EFI_ERROR(status))
		return 0;

	/* The whole screen in the background's colour. */
	status = zbl_uefi_screen_fill(gop, TEXT_VIEW_BACKGROUND);
	if (EFI_ERROR(status)) {
		boot->FreePool(pool);
		return 0;
	}
	view->strip = (uint32_t *)pool;

	/* The white screen holds no characters. */
	text_view_start(info->HorizontalResolution, info->VerticalResolution, &view->layout);

	/* Succeeded: rows can be drawn. */
	return 1;
}

/* Draws one row of the grid and copies it to its place; a row outside the grid is not drawn. */
void
zbl_uefi_text_view_row(
	struct zbl_uefi_text_view *view,
	unsigned row,
	const char *text,
	size_t length,
	int cursor,
	int mark_row)
{
	struct zbl_canvas canvas;
	EFI_STATUS status;
	unsigned width;
	unsigned height;

	/* A screen that was not opened, or a row below the grid. */
	if (view->strip == 0 || row >= view->layout.rows)
		return;

	/* The row drawn into its picture. */
	width = text_view_width(view);
	height = text_view_height(view);
	zbl_canvas_init(&canvas, view->strip, width, height, width);
	zbl_text_row_draw(&canvas, &view->layout, text, length, cursor, mark_row);

	/* Copied to the row's place; a firmware that refuses it leaves the old row. */
	status = zbl_uefi_screen_write(view->gop,
				       view->strip,
				       width,
				       view->layout.left,
				       view->layout.top + (int)(row * height),
				       (int)width,
				       (int)height);
	if (EFI_ERROR(status)) {
		shown_known = 0;
		return;
	}

	/* The characters now on the display. */
	text_view_keep(row, text, length, cursor, mark_row);
}

/* Gives the row's storage back; the screen stays as it is. */
void
zbl_uefi_text_view_close(
	struct zbl_uefi_text_view *view)
{
	/* A screen that was not opened holds nothing. */
	if (view->strip == 0)
		return;

	view->boot->FreePool(view->strip);
	view->strip = 0;
}

/* Reports what the display shows, or a null pointer when something else may have drawn on it. */
const struct zbl_uefi_text_screen *
zbl_uefi_text_view_screen(
	void)
{
	/* Nothing is known of a display something else drew on. */
	if (!shown_known)
		return 0;

	/* Succeeded: the characters on the display. */
	return &shown;
}

/* Records that something other than the text screen drew on the display. */
void
zbl_uefi_text_view_forget(
	void)
{
	shown_known = 0;
}

/*
 * Draws the cursor's row again without the cursor, through a row's picture
 * taken for this only; the rest of the screen is not drawn.  Returns 0 when
 * what the display shows is not known or the row cannot be drawn.
 */
int
zbl_uefi_text_view_cursor_hide(
	EFI_BOOT_SERVICES *boot,
	EFI_GRAPHICS_OUTPUT_PROTOCOL *gop)
{
	struct zbl_uefi_text_view view;
	unsigned row;
	int attached;

	/* A display something else drew on is left alone. */
	if (!shown_known)
		return 0;

	/* No cursor, nothing to take away. */
	if (shown.cursor_row < 0)
		return 1;

	/* A row's picture on the grid the screen was drawn with. */
	attached = text_view_attach(&view, boot, gop);
	if (!attached)
		return 0;

	/* The same characters and mark, without the cursor. */
	row = (unsigned)shown.cursor_row;
	zbl_uefi_text_view_row(&view,
			       row,
			       (const char *)shown.text[row],
			       view.layout.columns,
			       ZBL_TEXT_NO_CURSOR,
			       shown.mark_rows[row]);
	zbl_uefi_text_view_close(&view);

	/* A row the firmware did not take leaves the display unknown. */
	return shown_known;
}

/*
 * Takes the storage of one row over what the display shows, without drawing
 * anything, and places the writing at the start of the row under the last one
 * that holds a character or a part of the mark.
 */
int
zbl_uefi_text_view_console(
	struct zbl_uefi_text_view *view,
	EFI_BOOT_SERVICES *boot,
	EFI_GRAPHICS_OUTPUT_PROTOCOL *gop)
{
	unsigned row;
	unsigned column;
	int attached;

	/* A display something else drew on takes no text. */
	attached = text_view_attach(view, boot, gop);
	if (!attached)
		return 0;

	/* Under the last row in use. */
	for (row = 0U; row < view->layout.rows; row++) {
		if (shown.mark_rows[row] != ZBL_TEXT_NO_MARK)
			view->write_row = row + 1U;
		for (column = 0U; column < view->layout.columns; column++) {
			if (shown.text[row][column] != ' ')
				view->write_row = row + 1U;
		}
	}

	/* Succeeded: text can be written. */
	return 1;
}

/*
 * Writes text where the last write ended, breaking a line at the columns and
 * moving every row up by one at the bottom, and draws the rows that changed
 * once at the end.  Returns 0, writing nothing, when the display is not the
 * text screen's any more, and 0 when a row cannot be drawn.
 */
int
zbl_uefi_text_view_write(
	struct zbl_uefi_text_view *view,
	const char *string)
{
	uint8_t changed[ZBL_TEXT_ROWS];
	unsigned row;

	/* A screen that was not opened, or that something else drew on. */
	if (view->strip == 0 || !shown_known)
		return 0;

	for (row = 0U; row < ZBL_TEXT_ROWS; row++)
		changed[row] = 0U;

	/* Each character into the rows kept; a carriage return means nothing here. */
	for (; *string != 0; string++) {
		if (*string == '\r')
			continue;
		if (*string == '\n') {
			text_view_newline(view, changed);
			continue;
		}

		/* A full row breaks, and a row below the grid is made first. */
		if (view->write_column >= view->layout.columns)
			text_view_newline(view, changed);
		if (view->write_row >= view->layout.rows)
			text_view_scroll(view, changed);
		shown.text[view->write_row][view->write_column] = (uint8_t)*string;
		changed[view->write_row] = 1U;
		view->write_column++;
	}

	/* The rows that changed. */
	return text_view_draw(view, changed);
}

/*
 * Ends a line still open, and where the writing then stands below the grid
 * moves every row up, leaving the bottom row empty.  Returns 0 when the
 * display is not the text screen's or a row cannot be drawn.
 */
int
zbl_uefi_text_view_line_end(
	struct zbl_uefi_text_view *view)
{
	uint8_t changed[ZBL_TEXT_ROWS];
	unsigned row;

	/* A screen that was not opened, or that something else drew on. */
	if (view->strip == 0 || !shown_known)
		return 0;

	for (row = 0U; row < ZBL_TEXT_ROWS; row++)
		changed[row] = 0U;
	if (view->write_column != 0U)
		text_view_newline(view, changed);
	if (view->write_row >= view->layout.rows)
		text_view_scroll(view, changed);

	/* The rows that changed. */
	return text_view_draw(view, changed);
}

/* Takes the storage of one row on the grid the screen was drawn with; 0 when it cannot. */
static int
text_view_attach(
	struct zbl_uefi_text_view *view,
	EFI_BOOT_SERVICES *boot,
	EFI_GRAPHICS_OUTPUT_PROTOCOL *gop)
{
	EFI_STATUS status;
	UINTN bytes;
	void *pool;

	/* Nothing is held until everything has worked. */
	view->boot = boot;
	view->gop = gop;
	view->strip = 0;
	view->write_row = 0U;
	view->write_column = 0U;

	/* A display something else drew on is left alone. */
	if (!shown_known)
		return 0;

	view->layout = shown.layout;
	bytes = (UINTN)text_view_width(view) * text_view_height(view) * TEXT_VIEW_PIXEL_BYTES;
	status = boot->AllocatePool(EfiLoaderData, bytes, &pool);
	if (EFI_ERROR(status))
		return 0;
	view->strip = (uint32_t *)pool;

	/* Succeeded: rows can be drawn. */
	return 1;
}

/* Draws the rows marked as changed, without a cursor; 0 when one cannot be drawn. */
static int
text_view_draw(
	struct zbl_uefi_text_view *view,
	const uint8_t *changed)
{
	unsigned row;

	for (row = 0U; row < view->layout.rows; row++) {
		if (changed[row] == 0U)
			continue;
		zbl_uefi_text_view_row(view,
				       row,
				       (const char *)shown.text[row],
				       view->layout.columns,
				       ZBL_TEXT_NO_CURSOR,
				       shown.mark_rows[row]);
	}

	/* A row the firmware did not take leaves the display unknown. */
	return shown_known;
}

/* Ends the row being written; a second end below the grid keeps an empty row. */
static void
text_view_newline(
	struct zbl_uefi_text_view *view,
	uint8_t *changed)
{
	if (view->write_row >= view->layout.rows)
		text_view_scroll(view, changed);
	view->write_row++;
	view->write_column = 0U;
}

/*
 * Moves every row up by one, leaving the last one empty.  The mark's picture
 * goes, as it does when the kernel's text moves.
 */
static void
text_view_scroll(
	struct zbl_uefi_text_view *view,
	uint8_t *changed)
{
	unsigned row;
	unsigned column;

	for (row = 0U; row < view->layout.rows; row++) {
		for (column = 0U; column < ZBL_TEXT_COLUMNS; column++) {
			if (row + 1U < view->layout.rows)
				shown.text[row][column] = shown.text[row + 1U][column];
			else
				shown.text[row][column] = ' ';
		}
		shown.mark_rows[row] = ZBL_TEXT_NO_MARK;
		changed[row] = 1U;
	}
	shown.cursor_row = -1;
	view->write_row = view->layout.rows - 1U;
}

/* Starts what the display shows as a white screen of the grid. */
static void
text_view_start(
	uint32_t width,
	uint32_t height,
	const struct zbl_text_layout *layout)
{
	unsigned row;
	unsigned column;

	/* The screen and the grid laid on it, without a cursor. */
	shown.width = width;
	shown.height = height;
	shown.layout = *layout;
	shown.cursor_row = -1;
	shown.cursor_column = 0U;

	/* Every cell is a space and no row holds a part of the mark. */
	for (row = 0U; row < ZBL_TEXT_ROWS; row++) {
		shown.mark_rows[row] = ZBL_TEXT_NO_MARK;
		for (column = 0U; column < ZBL_TEXT_COLUMNS; column++)
			shown.text[row][column] = ' ';
	}
	shown_known = 1;
}

/* Keeps the characters of one row as zbl_text_row_draw() draws them. */
static void
text_view_keep(
	unsigned row,
	const char *text,
	size_t length,
	int cursor,
	int mark_row)
{
	unsigned column;
	int character;

	/* Each cell of the row: the text to its length, spaces after it. */
	for (column = 0U; column < ZBL_TEXT_COLUMNS; column++) {
		character = ' ';
		if (column < shown.layout.columns && column < length)
			character = (unsigned char)text[column];
		if (character < TEXT_VIEW_FIRST_CHARACTER || character > TEXT_VIEW_LAST_CHARACTER)
			character = TEXT_VIEW_UNKNOWN;
		shown.text[row][column] = (uint8_t)character;
	}
	shown.mark_rows[row] = mark_row;

	/* The cursor moves here, or leaves with the row that held it. */
	if (cursor >= 0 && (unsigned)cursor < shown.layout.columns) {
		shown.cursor_row = (int)row;
		shown.cursor_column = (unsigned)cursor;
	} else if (shown.cursor_row == (int)row) {
		shown.cursor_row = -1;
	}
}

/* Reports the width of a row's picture in pixels. */
static unsigned
text_view_width(
	const struct zbl_uefi_text_view *view)
{
	return view->layout.columns * ZBL_GALLANT_WIDTH * view->layout.scale;
}

/* Reports the height of a row's picture in pixels. */
static unsigned
text_view_height(
	const struct zbl_uefi_text_view *view)
{
	return ZBL_GALLANT_HEIGHT * view->layout.scale;
}
