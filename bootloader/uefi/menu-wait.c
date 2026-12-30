/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The loader's waits for a key.
 *
 * A wait is turns of 20 ms: each reads one key and, when there is none,
 * stalls, so fifty stalls are a second whatever is typed.  The start hint is
 * drawn over the part of the screen it covers, kept in two small pictures
 * from the pool, and the part is put back as it was when the wait ends.  A
 * firmware that cannot give the pictures or copy the screen only loses the
 * hint; the wait is as long.
 */

#include "menu-wait.h"

#include "screen.h"
#include "bootloader/common/boot-menu-draw.h"

/* The bytes of one pixel of the pictures. */
#define HINT_PIXEL_BYTES	4U

/*
 * The share of the screen's base width the hint's bar takes, as the drawing
 * has it, used to redraw only when the bar has grown.
 */
#define HINT_BAR_SHARE		1200U

/* The start hint on the screen: where it is, what was there and the picture drawn on. */
struct start_hint {
	EFI_GRAPHICS_OUTPUT_PROTOCOL *gop;
	EFI_BOOT_SERVICES *boot;
	uint32_t *under;
	uint32_t *picture;
	struct zbl_menu_box box;
	uint32_t width;
	uint32_t height;
	int on_picture;
	int bar_width;
	int filled;
};

static int hint_open(struct start_hint *hint, EFI_BOOT_SERVICES *boot, EFI_GRAPHICS_OUTPUT_PROTOCOL *gop, int on_picture);
static void hint_show(struct start_hint *hint, unsigned done, unsigned whole);
static void hint_draw(struct start_hint *hint, unsigned done, unsigned whole);
static void hint_close(struct start_hint *hint);

/* Starts a wait that reads keys from the given keyboard. */
void
zbl_uefi_wait_open(
	struct zbl_uefi_wait *wait,
	EFI_BOOT_SERVICES *boot,
	struct zbl_uefi_menu_keys *keys)
{
	wait->boot = boot;
	wait->keys = keys;
	wait->turns = 0U;
}

/*
 * Runs one turn of a wait.
 *
 * A key read ends the turn at once.  Without one the turn stalls 20 ms, and
 * every fiftieth stall reports that a second has passed.
 */
enum zbl_uefi_wait_event
zbl_uefi_wait_turn(
	struct zbl_uefi_wait *wait,
	struct zbl_menu_key *key)
{
	int got;

	/* A key is given without waiting. */
	got = zbl_uefi_menu_keys_read(wait->keys, key);
	if (got)
		return ZBL_UEFI_WAIT_KEY;

	/* Without one, the turn takes its time. */
	if (wait->boot->Stall != 0)
		(void)wait->boot->Stall(ZBL_UEFI_WAIT_TURN_MICROSECONDS);
	wait->turns++;

	/* Says when the turns made a second. */
	if (wait->turns % ZBL_UEFI_WAIT_TURNS_PER_SECOND == 0U)
		return ZBL_UEFI_WAIT_SECOND;

	/* Nothing happened. */
	return ZBL_UEFI_WAIT_NOTHING;
}

/*
 * Waits the seconds for a plain key, showing the start hint when shown is not
 * zero; on_picture says whether a logo is under it.
 *
 * A key that came with a modifier, or any key after a modifier was seen, is
 * read and counts for nothing.  Returns 1 when a plain key ended the wait.
 */
int
zbl_uefi_start_wait(
	struct zbl_uefi_wait *wait,
	EFI_GRAPHICS_OUTPUT_PROTOCOL *gop,
	unsigned seconds,
	int shown,
	int on_picture)
{
	struct start_hint hint;
	struct zbl_menu_key key;
	enum zbl_uefi_wait_event event;
	unsigned whole;
	unsigned done;
	unsigned held;
	int drawn;
	int typed;

	whole = seconds * ZBL_UEFI_WAIT_TURNS_PER_SECOND;
	typed = 0;
	done = 0U;

	/* Puts the hint up; without it the wait goes on. */
	drawn = 0;
	if (shown && whole != 0U)
		drawn = hint_open(&hint, wait->boot, gop, on_picture);

	/* Reads keys and stalls until the time is up or a plain key is typed. */
	while (done < whole) {
		event = zbl_uefi_wait_turn(wait, &key);
		if (event == ZBL_UEFI_WAIT_KEY) {
			held = 0U;
			if (wait->keys->boot_keys != 0)
				held = wait->keys->boot_keys->held;
			if (key.modifiers == 0U && held == 0U) {
				typed = 1;
				break;
			}
			continue;
		}

		done++;
		if (drawn)
			hint_show(&hint, done, whole);
	}

	/* Puts the screen back. */
	if (drawn)
		hint_close(&hint);

	/* Reports whether a plain key was typed. */
	return typed;
}

/*
 * Keeps what is under the hint and shows the hint with an empty bar; returns
 * 0, holding nothing, when the firmware will not give the storage or copy the
 * screen.
 */
static int
hint_open(
	struct start_hint *hint,
	EFI_BOOT_SERVICES *boot,
	EFI_GRAPHICS_OUTPUT_PROTOCOL *gop,
	int on_picture)
{
	const EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *info;
	EFI_STATUS status;
	UINTN bytes;
	int usable;

	/* A screen too small for the pictures has no hint. */
	usable = zbl_uefi_screen_usable(gop);
	if (!usable || boot->AllocatePool == 0 || boot->FreePool == 0)
		return 0;

	/* Finds where the hint stands on this screen. */
	info = gop->Mode->Info;
	hint->gop = gop;
	hint->boot = boot;
	hint->under = 0;
	hint->picture = 0;
	hint->width = info->HorizontalResolution;
	hint->height = info->VerticalResolution;
	hint->on_picture = on_picture;
	hint->bar_width = zbl_menu_pixels(hint->width, hint->height, HINT_BAR_SHARE);
	hint->filled = 0;
	zbl_menu_hint_box(hint->width, hint->height, &hint->box);

	/* Takes the two pictures, each of the hint's rectangle. */
	bytes = (UINTN)hint->box.width * (UINTN)hint->box.height * HINT_PIXEL_BYTES;
	status = boot->AllocatePool(EfiLoaderData, bytes, (void **)&hint->under);
	if (status != EFI_SUCCESS || hint->under == 0)
		return 0;
	status = boot->AllocatePool(EfiLoaderData, bytes, (void **)&hint->picture);
	if (status != EFI_SUCCESS || hint->picture == 0) {
		(void)boot->FreePool(hint->under);
		return 0;
	}

	/* Keeps the screen under the hint. */
	status = zbl_uefi_screen_read(gop, hint->under, hint->box.left, hint->box.top, hint->box.width, hint->box.height);
	if (status != EFI_SUCCESS) {
		(void)boot->FreePool(hint->picture);
		(void)boot->FreePool(hint->under);
		return 0;
	}

	/* Shows the words with an empty bar. */
	hint_draw(hint, 0U, 1U);

	/* Succeeded: the hint is up. */
	return 1;
}

/* Redraws the hint when its bar has grown. */
static void
hint_show(
	struct start_hint *hint,
	unsigned done,
	unsigned whole)
{
	int filled;

	/* The bar as wide as the share of the time that has passed. */
	filled = (int)((unsigned)hint->bar_width * done / whole);
	if (filled == hint->filled)
		return;

	hint->filled = filled;
	hint_draw(hint, done, whole);
}

/* Draws the hint over a copy of what was under it and puts it on the screen. */
static void
hint_draw(
	struct start_hint *hint,
	unsigned done,
	unsigned whole)
{
	struct zbl_canvas canvas;
	UINTN pixels;
	UINTN index;

	/* Starts over from the screen as it was, so edges do not add up. */
	pixels = (UINTN)hint->box.width * (UINTN)hint->box.height;
	for (index = 0U; index < pixels; index++)
		hint->picture[index] = hint->under[index];

	zbl_canvas_init(&canvas, hint->picture, (uint32_t)hint->box.width, (uint32_t)hint->box.height, (uint32_t)hint->box.width);
	zbl_menu_hint_draw(&canvas, hint->width, hint->height, hint->on_picture, done, whole);
	(void)zbl_uefi_screen_write(hint->gop, hint->picture, (uint32_t)hint->box.width,
				    hint->box.left, hint->box.top, hint->box.width, hint->box.height);
}

/* Puts back what was under the hint and gives the pictures back. */
static void
hint_close(
	struct start_hint *hint)
{
	(void)zbl_uefi_screen_write(hint->gop, hint->under, (uint32_t)hint->box.width,
				    hint->box.left, hint->box.top, hint->box.width, hint->box.height);
	(void)hint->boot->FreePool(hint->picture);
	(void)hint->boot->FreePool(hint->under);
}
