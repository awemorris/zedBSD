/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The text screen on the display.  Only one row's picture is kept, taken
 * from the firmware's pool, so a screen of any size costs no more than a row.
 */

#include "text-view.h"

#include "bootloader/common/gallant-font.h"
#include "screen.h"

/* The colour the whole screen is filled with when it is opened. */
#define TEXT_VIEW_BACKGROUND	0xffffffU

/* The bytes of one pixel of the row's picture. */
#define TEXT_VIEW_PIXEL_BYTES	4U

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

	/* Nothing is held until everything has worked. */
	view->boot = boot;
	view->gop = gop;
	view->strip = 0;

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
	(void)zbl_uefi_screen_write(view->gop,
				    view->strip,
				    width,
				    view->layout.left,
				    view->layout.top + (int)(row * height),
				    (int)width,
				    (int)height);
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
