/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The running of the boot menu in the UEFI loader.
 *
 * The menu is drawn on a picture of the whole screen.  A second picture holds
 * what is on the screen, so only the rows that changed are written; with one
 * picture every row is written.  The keys and the seconds come from the
 * loader's wait, and what the menu asks of the machine is done here, except
 * what reads the disk, which the caller does, and a start or a leave, which
 * ends the run.  Every page taken is given back when the run ends.
 */

#include "menu-run.h"

#include "boot-entries.h"
#include "menu-firmware.h"
#include "screen.h"
#include "bootloader/common/boot-menu-draw.h"

/* The bytes of one pixel and of one page. */
#define PICTURE_PIXEL_BYTES	4U
#define PICTURE_PAGE_BYTES	4096U

/* The words of a request the machine did not take. */
#define TEXT_NO_SETTINGS	"The firmware settings cannot be opened from here."
#define TEXT_NO_RESET		"The firmware did not do it. Use the power button."
#define TEXT_NO_SAVE		"Nothing can be saved here."
#define TEXT_NO_NEXT		"The firmware did not take the choice. Use the firmware's own boot menu."

/* The words shown while the firmware resets the machine, which can take many seconds. */
#define TEXT_TO_SETTINGS	"Restarting into firmware settings..."
#define TEXT_RESTART		"Restarting..."
#define TEXT_POWER_OFF		"Turning off..."
#define TEXT_TO_OTHER		"Restarting into "
#define TEXT_TO_OTHER_END	"..."

/* The pictures the menu is drawn on. */
struct menu_pictures {
	EFI_BOOT_SERVICES *boot;
	uint32_t *next;
	uint32_t *shown;
	UINTN pages;
	uint32_t width;
	uint32_t height;
	int written;
};

static int pictures_open(struct menu_pictures *pictures, EFI_BOOT_SERVICES *boot, const EFI_GRAPHICS_OUTPUT_PROTOCOL *gop);
static uint32_t *picture_take(struct menu_pictures *pictures);
static void pictures_close(struct menu_pictures *pictures);
static void pictures_draw(struct menu_pictures *pictures, const struct zbl_uefi_menu_run *run);
static int row_differs(const struct menu_pictures *pictures, uint32_t row);
static void rows_write(const struct menu_pictures *pictures, EFI_GRAPHICS_OUTPUT_PROTOCOL *gop, uint32_t first, uint32_t count);
static void machine_reset(struct zbl_uefi_menu_run *run, struct menu_pictures *pictures, enum zbl_uefi_reset kind, const char *text);
static void firmware_settings(struct zbl_uefi_menu_run *run, struct menu_pictures *pictures);
static void other_start(struct zbl_uefi_menu_run *run, struct menu_pictures *pictures);
static size_t words_add(char *words, size_t used, size_t size, const char *text);

/*
 * Shows the menu until a start or a leave is asked for, beginning with an
 * action the caller still has to have done (DRAW for a new menu).  Every
 * page it took is given back.  Returns BOOT or LEAVE, or NONE when the menu
 * could not be shown.
 */
enum zbl_menu_action
zbl_uefi_menu_run(
	struct zbl_uefi_menu_run *run,
	enum zbl_menu_action first)
{
	struct menu_pictures pictures;
	struct zbl_menu_key key;
	enum zbl_uefi_wait_event event;
	enum zbl_menu_action action;
	int complete;
	int opened;

	/* Without a screen to draw on or storage for a picture there is no menu. */
	opened = pictures_open(&pictures, run->system->BootServices, run->gop);
	if (!opened)
		return ZBL_MENU_NONE;

	/* Does what was asked, then takes the next key or second. */
	action = first;
	for (;;) {
		switch (action) {
		case ZBL_MENU_BOOT:
		case ZBL_MENU_LEAVE:
			pictures_close(&pictures);
			return action;
		case ZBL_MENU_DRAW:
			pictures_draw(&pictures, run);
			break;
		case ZBL_MENU_LIST:
			/* The screen says the disk is read before it is. */
			pictures_draw(&pictures, run);
			complete = run->read_list(run->context);
			zbl_menu_listed(run->menu, complete);
			pictures_draw(&pictures, run);
			break;
		case ZBL_MENU_FIRMWARE:
			firmware_settings(run, &pictures);
			pictures_draw(&pictures, run);
			break;
		case ZBL_MENU_START_OTHER:
			other_start(run, &pictures);
			pictures_draw(&pictures, run);
			break;
		case ZBL_MENU_RESTART:
			machine_reset(run, &pictures, ZBL_UEFI_RESET_RESTART, TEXT_RESTART);
			pictures_draw(&pictures, run);
			break;
		case ZBL_MENU_POWER_OFF:
			machine_reset(run, &pictures, ZBL_UEFI_RESET_POWER_OFF, TEXT_POWER_OFF);
			pictures_draw(&pictures, run);
			break;
		case ZBL_MENU_SAVE_AND_BOOT:
			zbl_menu_refuse(run->menu, TEXT_NO_SAVE);
			pictures_draw(&pictures, run);
			break;
		case ZBL_MENU_NONE:
		case ZBL_MENU_RUN:
		case ZBL_MENU_DISKS:
		case ZBL_MENU_DIRECTORY:
			break;
		}

		/* Waits a turn for a key; every second moves the menu's countdown. */
		action = ZBL_MENU_NONE;
		event = zbl_uefi_wait_turn(run->wait, &key);
		if (event == ZBL_UEFI_WAIT_KEY)
			action = zbl_menu_key(run->menu, &key);
		else if (event == ZBL_UEFI_WAIT_SECOND)
			action = zbl_menu_second(run->menu);
	}
}

/*
 * Takes the pictures of the screen; returns 0, holding nothing, when the
 * screen cannot be drawn on or no picture can be had.
 */
static int
pictures_open(
	struct menu_pictures *pictures,
	EFI_BOOT_SERVICES *boot,
	const EFI_GRAPHICS_OUTPUT_PROTOCOL *gop)
{
	UINTN bytes;
	int usable;

	/* A screen the loader cannot draw on has no menu. */
	usable = zbl_uefi_screen_usable(gop);
	if (!usable || boot->AllocatePages == 0 || boot->FreePages == 0)
		return 0;

	/* Takes the size of the screen, a picture in whole pages. */
	pictures->boot = boot;
	pictures->width = gop->Mode->Info->HorizontalResolution;
	pictures->height = gop->Mode->Info->VerticalResolution;
	bytes = (UINTN)pictures->width * (UINTN)pictures->height * PICTURE_PIXEL_BYTES;
	pictures->pages = (bytes + PICTURE_PAGE_BYTES - 1U) / PICTURE_PAGE_BYTES;
	pictures->written = 0;

	/* The one drawn on is needed; the one kept of the screen only saves writing. */
	pictures->next = picture_take(pictures);
	if (pictures->next == 0)
		return 0;
	pictures->shown = picture_take(pictures);

	/* Succeeded: the menu can be drawn. */
	return 1;
}

/* Takes the pages of one picture, or returns 0. */
static uint32_t *
picture_take(
	struct menu_pictures *pictures)
{
	EFI_PHYSICAL_ADDRESS address;
	EFI_STATUS status;

	/* Any pages will do. */
	address = 0U;
	status = pictures->boot->AllocatePages(AllocateAnyPages, EfiLoaderData, pictures->pages, &address);
	if (EFI_ERROR(status))
		return 0;

	/* The firmware's memory is mapped where it is. */
	return (uint32_t *)(uintptr_t)address;
}

/* Gives back the pictures. */
static void
pictures_close(
	struct menu_pictures *pictures)
{
	if (pictures->shown != 0)
		(void)pictures->boot->FreePages((EFI_PHYSICAL_ADDRESS)(uintptr_t)pictures->shown, pictures->pages);
	(void)pictures->boot->FreePages((EFI_PHYSICAL_ADDRESS)(uintptr_t)pictures->next, pictures->pages);
}

/*
 * Draws the menu and writes to the screen what changed: all of it the first
 * time and with one picture, the changed runs of rows after that.
 */
static void
pictures_draw(
	struct menu_pictures *pictures,
	const struct zbl_uefi_menu_run *run)
{
	struct zbl_canvas canvas;
	uint32_t *swapped;
	uint32_t row;
	uint32_t first;
	int differs;

	/* Draws the whole screen anew. */
	zbl_canvas_init(&canvas, pictures->next, pictures->width, pictures->height, pictures->width);
	zbl_menu_draw(run->menu, &canvas);

	/* Without a record of the screen everything is written. */
	if (pictures->shown == 0 || !pictures->written) {
		rows_write(pictures, run->gop, 0U, pictures->height);
	} else {
		/* Writes each run of rows that changed. */
		row = 0U;
		while (row < pictures->height) {
			differs = row_differs(pictures, row);
			if (!differs) {
				row++;
				continue;
			}

			/* The run goes on while the rows differ. */
			first = row;
			while (row < pictures->height) {
				differs = row_differs(pictures, row);
				if (!differs)
					break;
				row++;
			}
			rows_write(pictures, run->gop, first, row - first);
		}
	}

	/* The picture drawn on is now what the screen shows. */
	pictures->written = 1;
	if (pictures->shown != 0) {
		swapped = pictures->shown;
		pictures->shown = pictures->next;
		pictures->next = swapped;
	}
}

/* Reports whether a row of the new picture differs from the screen's. */
static int
row_differs(
	const struct menu_pictures *pictures,
	uint32_t row)
{
	const uint32_t *drawn;
	const uint32_t *old;
	uint32_t column;

	/* Compares the rows pixel by pixel. */
	drawn = pictures->next + (UINTN)row * pictures->width;
	old = pictures->shown + (UINTN)row * pictures->width;
	for (column = 0U; column < pictures->width; column++) {
		if (drawn[column] != old[column])
			return 1;
	}

	/* The row is the same. */
	return 0;
}

/* Writes rows of the new picture to the screen. */
static void
rows_write(
	const struct menu_pictures *pictures,
	EFI_GRAPHICS_OUTPUT_PROTOCOL *gop,
	uint32_t first,
	uint32_t count)
{
	const uint32_t *pixels;

	/* The screen takes the rectangle from its first pixel. */
	pixels = pictures->next + (UINTN)first * pictures->width;
	(void)zbl_uefi_screen_write(gop, pixels, pictures->width, 0, (int)first, (int)pictures->width, (int)count);
}

/*
 * Restarts or turns off the machine, with the text on the screen until it
 * does; a firmware that returns is told of.
 */
static void
machine_reset(
	struct zbl_uefi_menu_run *run,
	struct menu_pictures *pictures,
	enum zbl_uefi_reset kind,
	const char *text)
{
	/* The firmware may take seconds, so the menu says first what is happening. */
	zbl_menu_refuse(run->menu, text);
	pictures_draw(pictures, run);

	/* Resets the machine; the text gives way to the reason when it does not. */
	zbl_uefi_reset_system(run->system, kind);
	zbl_menu_refuse(run->menu, TEXT_NO_RESET);
}

/*
 * Asks the firmware to start the entry chosen once at the next start, and
 * restarts.  A firmware that refuses is told of and the machine goes on.
 */
static void
other_start(
	struct zbl_uefi_menu_run *run,
	struct menu_pictures *pictures)
{
	const struct zbl_menu_other *other;
	char words[ZBL_MENU_TEXT_SIZE];
	EFI_STATUS status;
	size_t used;

	/* The menu asks only with an entry chosen. */
	other = zbl_menu_other_chosen(run->menu);
	if (other == 0)
		return;

	/* The one variable written; without it the machine does not restart. */
	status = zbl_uefi_entry_next_set(run->system, other->number);
	if (EFI_ERROR(status)) {
		zbl_menu_refuse(run->menu, TEXT_NO_NEXT);
		return;
	}

	/* Says which system comes next, and restarts. */
	used = words_add(words, 0U, sizeof(words), TEXT_TO_OTHER);
	used = words_add(words, used, sizeof(words), other->name);
	(void)words_add(words, used, sizeof(words), TEXT_TO_OTHER_END);
	machine_reset(run, pictures, ZBL_UEFI_RESET_RESTART, words);

	/* The restart did not happen; a later one must not start the other system. */
	zbl_uefi_entry_next_clear(run->system);
}

/* Appends a text to words, cut to their room; returns the words' new length. */
static size_t
words_add(
	char *words,
	size_t used,
	size_t size,
	const char *text)
{
	size_t index;

	/* Copies while there is room for the NUL. */
	for (index = 0U; text[index] != '\0' && used + 1U < size; index++) {
		words[used] = text[index];
		used++;
	}

	/* Ends the words. */
	words[used] = '\0';
	return used;
}

/* Asks the firmware to open its settings at the next start, and restarts. */
static void
firmware_settings(
	struct zbl_uefi_menu_run *run,
	struct menu_pictures *pictures)
{
	EFI_STATUS status;

	/* A firmware that refuses the request is told of. */
	status = zbl_uefi_settings_request(run->system);
	if (EFI_ERROR(status)) {
		zbl_menu_refuse(run->menu, TEXT_NO_SETTINGS);
		return;
	}

	/* The settings open after the restart. */
	machine_reset(run, pictures, ZBL_UEFI_RESET_RESTART, TEXT_TO_SETTINGS);
}
