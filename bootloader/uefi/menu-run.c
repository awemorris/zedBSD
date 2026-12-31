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
 * picture every row is written.  The command line is rows of text instead,
 * drawn with the text view, and only the rows that changed are written.  The
 * keys and the seconds come from the loader's wait, except while a command
 * runs, when a key is only looked for and the command goes on.  What the menu
 * asks of the machine is done here, except what reads the disk, which the
 * caller does, and a start or a leave, which ends the run.  A directory is
 * read name by name without drawing until a page is full or it ends, and it
 * is closed when its listing is over.  Every page and pool taken is given
 * back when the run ends.
 */

#include "menu-run.h"

#include "boot-entries.h"
#include "menu-firmware.h"
#include "screen.h"
#include "text-view.h"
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

/* What the menu is shown with: its pictures, and the text view while the command line is shown. */
struct menu_display {
	struct menu_pictures pictures;
	struct zbl_uefi_text_view view;
	int text;
};

static int pictures_open(struct menu_pictures *pictures, EFI_BOOT_SERVICES *boot, const EFI_GRAPHICS_OUTPUT_PROTOCOL *gop);
static uint32_t *picture_take(struct menu_pictures *pictures);
static void pictures_close(struct menu_pictures *pictures);
static enum zbl_menu_action directory_read(struct zbl_uefi_menu_run *run);
static void directory_keep(const struct zbl_uefi_menu_run *run);
static int display_draw(struct menu_display *display, const struct zbl_uefi_menu_run *run);
static void display_close(struct menu_display *display);
static void console_draw(struct menu_display *display, const struct zbl_uefi_menu_run *run, int all);
static int view_row_differs(const struct zbl_ok_view *old, const struct zbl_ok_view *view);
static void view_copy(struct zbl_ok_view *to, const struct zbl_ok_view *from);
static void pictures_draw(struct menu_pictures *pictures, const struct zbl_uefi_menu_run *run);
static int row_differs(const struct menu_pictures *pictures, uint32_t row);
static void rows_write(const struct menu_pictures *pictures, EFI_GRAPHICS_OUTPUT_PROTOCOL *gop, uint32_t first, uint32_t count);
static void machine_reset(struct zbl_uefi_menu_run *run, struct menu_display *display, enum zbl_uefi_reset kind, const char *text);
static void firmware_settings(struct zbl_uefi_menu_run *run, struct menu_display *display);
static void other_start(struct zbl_uefi_menu_run *run, struct menu_display *display);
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
	struct menu_display display;
	struct zbl_menu_key key;
	enum zbl_uefi_wait_event event;
	enum zbl_menu_action action;
	int complete;
	int console;
	int drawn;
	int got;
	int opened;
	int probe;

	/* Without a screen to draw on or storage for a picture there is no menu. */
	opened = pictures_open(&display.pictures, run->system->BootServices, run->gop);
	if (!opened)
		return ZBL_MENU_NONE;
	display.text = 0;

	/* Does what was asked, then takes the next key or second. */
	action = first;
	for (;;) {
		/* A listing that was stopped holds no directory open, a start included. */
		directory_keep(run);

		drawn = 1;
		switch (action) {
		case ZBL_MENU_BOOT:
		case ZBL_MENU_LEAVE:
			/* The command line shows what it wrote last, as what is about to start. */
			console = zbl_menu_console(run->menu);
			if (console)
				(void)display_draw(&display, run);
			display_close(&display);
			return action;
		case ZBL_MENU_DRAW:
		case ZBL_MENU_RUN:
			drawn = display_draw(&display, run);
			break;
		case ZBL_MENU_LIST:
			/* The screen says the disk is read before it is. */
			drawn = display_draw(&display, run);
			if (!drawn)
				break;
			complete = run->read_list(run->context);
			zbl_menu_listed(run->menu, complete);
			drawn = display_draw(&display, run);
			break;
		case ZBL_MENU_FIRMWARE:
			firmware_settings(run, &display);
			drawn = display_draw(&display, run);
			break;
		case ZBL_MENU_START_OTHER:
			other_start(run, &display);
			drawn = display_draw(&display, run);
			break;
		case ZBL_MENU_RESTART:
			machine_reset(run, &display, ZBL_UEFI_RESET_RESTART, TEXT_RESTART);
			drawn = display_draw(&display, run);
			break;
		case ZBL_MENU_POWER_OFF:
			machine_reset(run, &display, ZBL_UEFI_RESET_POWER_OFF, TEXT_POWER_OFF);
			drawn = display_draw(&display, run);
			break;
		case ZBL_MENU_SAVE_AND_BOOT:
			zbl_menu_refuse(run->menu, TEXT_NO_SAVE);
			drawn = display_draw(&display, run);
			break;
		case ZBL_MENU_DISKS:
			/* The screen says the disks are looked for before they are. */
			drawn = display_draw(&display, run);
			if (!drawn)
				break;
			probe = zbl_menu_disks_probe(run->menu);
			run->read_disks(run->context, probe);
			action = zbl_menu_disks_read(run->menu);
			continue;
		case ZBL_MENU_DIRECTORY:
			/* The names are taken before anything is drawn. */
			action = directory_read(run);
			continue;
		case ZBL_MENU_NONE:
			break;
		}

		/* A command line that cannot be drawn has no menu. */
		if (!drawn) {
			display_close(&display);
			return ZBL_MENU_NONE;
		}

		/* A command still running goes on at once, after a look for one key. */
		if (action == ZBL_MENU_RUN) {
			got = zbl_uefi_menu_keys_read(run->wait->keys, &key);
			if (got)
				action = zbl_menu_key(run->menu, &key);
			else
				action = zbl_menu_run(run->menu);
			continue;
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
 * Takes the names of the directory being listed until something else is
 * asked for, such as a full page; the directory is closed at its end, so
 * that a listing that follows on the same line opens its own.
 */
static enum zbl_menu_action
directory_read(
	struct zbl_uefi_menu_run *run)
{
	struct zbl_menu_directory_item item;
	struct zbl_ok_text path;
	enum zbl_menu_action action;
	unsigned partition;
	int listing;

	/* One name a round, while the menu wants the next. */
	action = ZBL_MENU_DIRECTORY;
	while (action == ZBL_MENU_DIRECTORY) {
		/* A listing that is no longer under way asks for nothing. */
		listing = zbl_menu_directory(run->menu, &partition, &path);
		if (!listing)
			return ZBL_MENU_DRAW;

		run->read_directory(run->context, partition, path, &item);
		if (item.ended != ZBL_MENU_DIRECTORY_MORE)
			run->close_directory(run->context);

		action = zbl_menu_directory_take(run->menu, &item);
	}

	/* Reports what the menu asks for next. */
	return action;
}

/* Closes the directory read when no listing is under way, as when it was stopped. */
static void
directory_keep(
	const struct zbl_uefi_menu_run *run)
{
	struct zbl_ok_text path;
	unsigned partition;
	int listing;

	listing = zbl_menu_directory(run->menu, &partition, &path);
	if (!listing)
		run->close_directory(run->context);
}

/*
 * Shows the menu as it is: the command line as rows of text, anything else as
 * the picture.  Returns 0 when the command line cannot be drawn.
 */
static int
display_draw(
	struct menu_display *display,
	const struct zbl_uefi_menu_run *run)
{
	int console;
	int opened;

	/* The picture, over the whole screen once the text view is given back. */
	console = zbl_menu_console(run->menu);
	if (!console) {
		if (display->text) {
			zbl_uefi_text_view_close(&display->view);
			display->text = 0;
			display->pictures.written = 0;
		}

		pictures_draw(&display->pictures, run);
		return 1;
	}

	/* The command line's rows that changed. */
	if (display->text) {
		console_draw(display, run, 0);
		return 1;
	}

	/* The view is opened, which clears the screen, and every row is drawn. */
	opened = zbl_uefi_text_view_open(&display->view, run->system->BootServices, run->gop);
	if (!opened)
		return 0;
	display->text = 1;
	zbl_menu_console_size(run->menu, display->view.layout.columns, display->view.layout.rows);
	console_draw(display, run, 1);

	/* Succeeded: the command line is on the screen. */
	return 1;
}

/* Gives back the text view and the pictures. */
static void
display_close(
	struct menu_display *display)
{
	if (display->text) {
		zbl_uefi_text_view_close(&display->view);
		display->text = 0;
	}
	pictures_close(&display->pictures);
}

/* Draws the command line's rows: all of them, or those that differ from what is on the screen. */
static void
console_draw(
	struct menu_display *display,
	const struct zbl_uefi_menu_run *run,
	int all)
{
	struct zbl_ok_view view;
	unsigned rows;
	unsigned index;
	int differs;
	int mark;

	/* No more rows than the room kept for what is on the screen. */
	rows = display->view.layout.rows;
	if (rows > ZBL_OK_ROWS_MAX)
		rows = ZBL_OK_ROWS_MAX;

	for (index = 0U; index < rows; index++) {
		zbl_menu_console_row(run->menu, index, &view);
		differs = 1;
		if (!all)
			differs = view_row_differs(&run->drawn[index], &view);
		if (!differs)
			continue;

		/* The text view names the rows without the mark its own way. */
		mark = view.mark;
		if (mark == ZBL_OK_NO_MARK)
			mark = ZBL_TEXT_NO_MARK;
		zbl_uefi_text_view_row(&display->view, index, view.text, view.length, view.cursor, mark);
		view_copy(&run->drawn[index], &view);
	}
}

/* Reports whether a row of the command line differs from what is on the screen. */
static int
view_row_differs(
	const struct zbl_ok_view *old,
	const struct zbl_ok_view *view)
{
	unsigned index;

	/* The length, the cursor, the logo's row and the text. */
	if (old->length != view->length || old->cursor != view->cursor || old->mark != view->mark)
		return 1;
	for (index = 0U; index < view->length; index++) {
		if (old->text[index] != view->text[index])
			return 1;
	}

	/* The row is the same. */
	return 0;
}

/* Keeps a row as it was drawn. */
static void
view_copy(
	struct zbl_ok_view *to,
	const struct zbl_ok_view *from)
{
	unsigned index;

	/* Field by field, the text as far as it reaches. */
	to->length = from->length;
	to->cursor = from->cursor;
	to->mark = from->mark;
	for (index = 0U; index < from->length; index++)
		to->text[index] = from->text[index];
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
	struct menu_display *display,
	enum zbl_uefi_reset kind,
	const char *text)
{
	/* The firmware may take seconds, so the menu says first what is happening. */
	zbl_menu_refuse(run->menu, text);
	(void)display_draw(display, run);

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
	struct menu_display *display)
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
	machine_reset(run, display, ZBL_UEFI_RESET_RESTART, words);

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
	struct menu_display *display)
{
	EFI_STATUS status;

	/* A firmware that refuses the request is told of. */
	status = zbl_uefi_settings_request(run->system);
	if (EFI_ERROR(status)) {
		zbl_menu_refuse(run->menu, TEXT_NO_SETTINGS);
		return;
	}

	/* The settings open after the restart. */
	machine_reset(run, display, ZBL_UEFI_RESET_RESTART, TEXT_TO_SETTINGS);
}
