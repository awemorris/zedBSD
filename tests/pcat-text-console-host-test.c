/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the PC/AT kernel text console.
 *
 * The real src/drivers/platform/pcat/graphics/text.c is included, so that
 * the test reads its cells, over framebuffers in RAM with guard words
 * around them and, for most scenes, spare pixels at the end of each row.
 * It is linked with the real drawing module, fonts and record reader, and
 * with the hardware layer's early console (cons.c) which writes the screen
 * and the record the kernel takes over.  The rest of the kernel is stubs.
 *
 * The screen a scene expects is the cells drawn one by one by the drawing
 * module onto another surface of white paper (black for a hidden image),
 * and numbers the test states.
 *
 * Each scene runs in its own process: pcat-text-console-host-test SCENE.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "drivers/generic/text-draw.h"
#include "src/drivers/platform/pcat/graphics/text.c"

/* The screen's colours: the paper, the characters, and a colour nothing draws. */
#define PAPER		0x00ffffffU
#define INK		0x0010141cU
#define DIRT		0x00a5c3e1U
#define GUARD		0x005a5a5aU

/* The largest screen used, the spare pixels after a row, and the guards. */
#define SCREEN_MAX	(2888U * 1800U)
#define SPARE		8U
#define GUARD_PIXELS	64U

static uint32_t screen_memory[2][SCREEN_MAX + 2U * GUARD_PIXELS];
static uint32_t reference[SCREEN_MAX];
static uint32_t saved[SCREEN_MAX];
static uint32_t snapshot_memory[SCREEN_MAX + 2U * GUARD_PIXELS];
static uint16_t vga_aperture[0x10000];

/* The framebuffer the backend names. */
static uint32_t *fb;
static unsigned fb_width;
static unsigned fb_height;
static unsigned fb_stride;
static int fb_present;

/* What the stubs saw and give. */
static const void *early_record;
static int quiet_boot;
static uint32_t *restart_surface;
static int restart_reveals;
static unsigned splash_stops;
static unsigned graphics_ends;
static unsigned failures;
static void (*published_console)(int);

static int end_console(void);

/* The stubs of the early console. */
void (*kernel_putc)(int c);

const void *early_console_screen(uint32_t *pixels, unsigned width, unsigned height, const char *text);

/* Counts a failed check with its place. */
static void
expect(
	int condition,
	const char *what)
{
	if (condition)
		return;
	failures++;
	printf("FAIL %s\n", what);
}

/* Takes a framebuffer of the size, the rows with their spare pixels, and dirties it. */
static void
screen_make(
	unsigned width,
	unsigned height,
	unsigned spare)
{
	size_t index;

	fb_width = width;
	fb_height = height;
	fb_stride = width + spare;
	fb_present = 1;
	fb = screen_memory[0] + GUARD_PIXELS;
	for (index = 0; index < SCREEN_MAX + 2U * GUARD_PIXELS; index++) {
		screen_memory[0][index] = GUARD;
		screen_memory[1][index] = GUARD;
	}
	for (index = 0; index < (size_t)fb_stride * height; index++)
		fb[index] = DIRT;
}

/* The guards and the spare pixels of a buffer are as they were. */
static void
guards_check(
	const uint32_t *pixels,
	uint32_t spare_value,
	const char *what)
{
	const uint32_t *memory;
	size_t end;
	size_t index;
	unsigned row;
	unsigned column;
	int good;

	good = 1;
	memory = pixels - GUARD_PIXELS;
	for (index = 0; index < GUARD_PIXELS; index++) {
		if (memory[index] != GUARD)
			good = 0;
	}
	end = (size_t)fb_stride * fb_height;
	for (index = 0; index < GUARD_PIXELS; index++) {
		if (pixels[end + index] != GUARD)
			good = 0;
	}
	for (row = 0; row < fb_height; row++) {
		for (column = fb_width; column < fb_stride; column++) {
			if (pixels[(size_t)row * fb_stride + column] != spare_value)
				good = 0;
		}
	}
	expect(good, what);
}

/*
 * Draws the console's cells, with the cursor when asked, on a surface of
 * white paper of the size, the whole grid at once.
 */
static void
reference_draw(
	unsigned width,
	unsigned height,
	int cursor)
{
	struct drv_text_layout layout;
	struct drv_text_surface surface;
	unsigned row;
	unsigned column;

	drv_text_layout_make(&layout, width, height);
	surface.pixels = reference;
	surface.width = width;
	surface.height = height;
	surface.stride = width;
	surface.count = (uint64_t)width * height;
	surface.rgbx = 0;
	drv_text_fill(&surface, 0U, 0U, width, height, PAPER);
	for (row = 0; row < layout.rows; row++) {
		for (column = 0; column < layout.columns; column++)
			drv_text_draw(&surface, &layout, row, column, &text_cells[row * text_columns + column], 1U, 0);
	}
	if (cursor && text_cursor_visible && text_cursor_row < layout.rows && text_cursor_column < layout.columns) {
		drv_text_draw(&surface, &layout, text_cursor_row, text_cursor_column,
		    &text_cells[text_cursor_row * text_columns + text_cursor_column], 1U, 1);
	}
}

/* The pixels of a screen that differ from the reference. */
static unsigned
screen_differs(
	const uint32_t *pixels)
{
	unsigned row;
	unsigned column;
	unsigned differ;

	differ = 0;
	for (row = 0; row < fb_height; row++) {
		for (column = 0; column < fb_width; column++) {
			if (pixels[(size_t)row * fb_stride + column] != reference[(size_t)row * fb_width + column])
				differ++;
		}
	}
	return differ;
}

/* The screen is the cells drawn, with the cursor when asked. */
static void
screen_is_cells(
	const uint32_t *pixels,
	int cursor,
	const char *what)
{
	unsigned differ;

	reference_draw(fb_width, fb_height, cursor);
	differ = screen_differs(pixels);
	if (differ != 0U)
		printf("  %u pixels differ\n", differ);
	expect(differ == 0U, what);
}

/* The pixels of a screen of a colour. */
static size_t
count_colour(
	const uint32_t *pixels,
	uint32_t colour)
{
	size_t count;
	unsigned row;
	unsigned column;

	count = 0;
	for (row = 0; row < fb_height; row++) {
		for (column = 0; column < fb_width; column++) {
			if (pixels[(size_t)row * fb_stride + column] == colour)
				count++;
		}
	}
	return count;
}

/* Keeps a copy of a screen, and reports whether it stayed as it was. */
static void
screen_keep(
	const uint32_t *pixels)
{
	memcpy(saved, pixels, (size_t)fb_stride * fb_height * sizeof(*saved));
}

static int
screen_unchanged(
	const uint32_t *pixels)
{
	return memcmp(saved, pixels, (size_t)fb_stride * fb_height * sizeof(*saved)) == 0;
}

static void
screen_dirty(
	uint32_t *pixels)
{
	size_t index;

	for (index = 0; index < (size_t)fb_stride * fb_height; index++)
		pixels[index] = DIRT;
}

/* Writes a string through the console. */
static void
put_text(
	const char *text)
{
	for (; *text != '\0'; text++)
		drv_pcat_text_putc((unsigned char)*text);
}

/* Writes lines of every kind: wrapped ones, tabs, backspaces and returns. */
static void
put_messy(
	unsigned lines)
{
	char number[16];
	unsigned line;
	unsigned column;

	for (line = 0; line < lines; line++) {
		snprintf(number, sizeof(number), "%u:", line);
		put_text(number);
		switch (line % 5U) {
		case 0:
			for (column = 0; column < 100U; column++)
				drv_pcat_text_putc('a' + (int)((line + column) % 26U));
			break;
		case 1:
			put_text("a\tbb\tccc");
			break;
		case 2:
			put_text("abc\b\bXY");
			break;
		case 3:
			put_text("hello\rHE");
			break;
		default:
			break;
		}
		drv_pcat_text_putc('\n');
	}
}

/* Reports whether a row of cells starts with the string. */
static int
row_starts(
	unsigned row,
	const char *text)
{
	unsigned column;

	for (column = 0; text[column] != '\0'; column++) {
		if ((text_cells[row * text_columns + column] & 0xffU) != (unsigned char)text[column])
			return 0;
	}
	return 1;
}

/* The grid's size, its corner and its cells on a screen of each size. */
static void
scene_size(
	unsigned width,
	unsigned height,
	unsigned columns,
	unsigned rows,
	unsigned left,
	unsigned top,
	unsigned cell_width,
	unsigned cell_height)
{
	unsigned got_columns;
	unsigned got_rows;
	unsigned x;
	unsigned y;
	unsigned outside;
	unsigned inked;

	screen_make(width, height, SPARE);
	drv_pcat_text_init();
	drv_pcat_text_get_size(&got_columns, &got_rows);
	expect(got_columns == columns && got_rows == rows, "size: the grid");

	/* The whole screen painted, the margins white. */
	expect(count_colour(fb, DIRT) == 0U, "size: every pixel painted");
	outside = 0;
	for (y = 0; y < height; y++) {
		for (x = 0; x < width; x++) {
			if (x >= left && x < left + columns * cell_width && y >= top && y < top + rows * cell_height)
				continue;
			if (fb[(size_t)y * fb_stride + x] != PAPER)
				outside++;
		}
	}
	expect(outside == 0U, "size: white margins");
	screen_is_cells(fb, 1, "size: the empty grid and the cursor");

	/* The first character stands in the first cell, inked. */
	put_text("A");
	drv_pcat_text_update_cursor();
	inked = 0;
	for (y = top; y < top + cell_height; y++) {
		for (x = left; x < left + cell_width; x++) {
			if (fb[(size_t)y * fb_stride + x] == INK)
				inked++;
		}
	}
	expect(inked > 0U && row_starts(0U, "A"), "size: A in the first cell");
	screen_is_cells(fb, 1, "size: A and the cursor");
	guards_check(fb, DIRT, "size: nothing past the screen");
}

/*
 * The early console drew a screen and the kernel takes it over: when the
 * record matches, no pixel changes and the cursor goes on.
 */
static void
scene_kept(
	unsigned width,
	unsigned height)
{
	const struct pcat_early_screen *record;
	unsigned row;
	unsigned column;
	int visible;

	screen_make(width, height, 0U);
	record = early_console_screen(fb, width, height, "hal: one\nhal: two\nhal: ");
	early_record = record;
	screen_keep(fb);
	drv_pcat_text_init();
	expect(screen_unchanged(fb), "kept: not one pixel changes");
	drv_pcat_text_get_cursor(&row, &column, &visible);
	expect(row == record->cursor_row && column == record->cursor_column && row == 2U && column == 5U, "kept: the cursor goes on");
	expect(row_starts(0U, "hal: one") && row_starts(1U, "hal: two"), "kept: the cells came over");
	put_text("three\nfour\n");
	drv_pcat_text_update_cursor();
	screen_is_cells(fb, 1, "kept: the screen goes on");
	expect(row_starts(2U, "hal: three") && row_starts(3U, "four"), "kept: the text goes on");
}

/* A record of another place or grid: the screen is painted white and the grid starts empty. */
static void
scene_other(
	int other_rows)
{
	static struct pcat_early_screen record;
	const struct pcat_early_screen *real;

	screen_make(1920U, 1080U, 0U);
	real = early_console_screen(fb, 1920U, 1080U, "hal: one\n");
	record = *real;
	if (other_rows)
		record.rows = 30U;
	else
		record.origin_x++;
	early_record = &record;
	screen_dirty(fb);
	drv_pcat_text_init();
	expect(count_colour(fb, DIRT) == 0U, "other: painted");
	expect(row_starts(0U, "    ") && text_cursor_row == 0U && text_cursor_column == 0U, "other: an empty grid");
	screen_is_cells(fb, 1, "other: the empty grid and the cursor");
}

/* Many lines of every kind, writes at places, a clear and a moved cursor. */
static void
scene_messy(
	unsigned width,
	unsigned height)
{
	screen_make(width, height, SPARE);
	drv_pcat_text_init();
	put_messy(300U);
	put_text("\n");
	screen_is_cells(fb, 1, "messy: 300 lines, and the cursor after the last");
	put_text("tail");
	drv_pcat_text_update_cursor();
	screen_is_cells(fb, 1, "messy: the cursor");
	drv_pcat_text_write(3U, 10U, 0x1eU, "written yellow on blue");
	drv_pcat_text_write(5U, 0U, 0x70U, "reversed");
	screen_is_cells(fb, 1, "messy: write");
	expect(drv_pcat_text_set_cursor(7U, 3U) == 0, "messy: set_cursor");
	screen_is_cells(fb, 1, "messy: the moved cursor");
	put_text("x\ny\n\n");
	drv_pcat_text_update_cursor();
	screen_is_cells(fb, 1, "messy: after the move");
	drv_pcat_text_show_cursor(0);
	screen_is_cells(fb, 0, "messy: the hidden cursor");
	drv_pcat_text_show_cursor(1);
	drv_pcat_text_clear();
	drv_pcat_text_update_cursor();
	screen_is_cells(fb, 1, "messy: clear");
	put_messy(40U);
	drv_pcat_text_update_cursor();
	screen_is_cells(fb, 1, "messy: 40 lines after clear");
	guards_check(fb, DIRT, "messy: nothing past the screen");
}

/* A suspend and a resume: the screen dirtied meanwhile is painted whole. */
static void
scene_resume(void)
{
	screen_make(1920U, 1080U, SPARE);
	drv_pcat_text_init();
	put_messy(40U);
	drv_pcat_text_suspend();
	screen_dirty(fb);
	put_text("lost while suspended\n");
	expect(count_colour(fb, DIRT) == (size_t)fb_width * fb_height, "resume: nothing drawn while suspended");
	drv_pcat_text_resume();
	expect(count_colour(fb, DIRT) == 0U, "resume: no dirt left");
	screen_is_cells(fb, 1, "resume: the cells");
}

/* A suspend and a continue: not one pixel changes, and writing goes on. */
static void
scene_continue(void)
{
	screen_make(1920U, 1080U, SPARE);
	drv_pcat_text_init();
	put_messy(40U);
	drv_pcat_text_update_cursor();
	drv_pcat_text_suspend();
	screen_keep(fb);
	drv_pcat_text_continue();
	expect(screen_unchanged(fb), "continue: not one pixel changes");
	put_text("on\n");
	drv_pcat_text_update_cursor();
	screen_is_cells(fb, 1, "continue: writing goes on");
}

/* A quiet console shown while it was suspended: the continue draws it. */
static void
scene_continue_revealed(void)
{
	screen_make(1920U, 1080U, SPARE);
	quiet_boot = 1;
	drv_pcat_text_init();
	put_text("kept quiet\n");
	drv_pcat_text_suspend();
	drv_pcat_text_reveal();
	drv_pcat_text_continue();
	screen_is_cells(fb, 1, "continue after a reveal: drawn");
}

/* A quiet console draws nothing until it is revealed. */
static void
scene_quiet(void)
{
	screen_make(1920U, 1080U, SPARE);
	quiet_boot = 1;
	screen_keep(fb);
	drv_pcat_text_init();
	put_messy(40U);
	drv_pcat_text_update_cursor();
	drv_pcat_text_resume();
	drv_pcat_text_clear();
	put_text("quiet text\n");
	expect(screen_unchanged(fb), "quiet: nothing drawn");
	drv_pcat_text_reveal();
	expect(splash_stops == 1U, "quiet: the splash stopped");
	screen_is_cells(fb, 1, "quiet: revealed");
	expect(row_starts(0U, "quiet text"), "quiet: the text");
}

/*
 * A fatal report from a state: the reveal and twelve lines leave no dirt and
 * every character of them is on the screen.
 */
static void
scene_fatal(
	const char *state,
	const char *position)
{
	static const char *const lines[12] = {
		"fatal: line 01 ABCDEFGHIJKLMNOPQRSTUVWXYZ",
		"fatal: line 02 abcdefghijklmnopqrstuvwxyz",
		"fatal: line 03 0123456789",
		"fatal: line 04 !\"#$%&'()*+,-./",
		"fatal: line 05 :;<=>?@[\\]^_`{|}~",
		"fatal: line 06", "fatal: line 07", "fatal: line 08",
		"fatal: line 09", "fatal: line 10", "fatal: line 11",
		"fatal: line 12"
	};
	const struct kern_text_ops *ops;
	const char *p;
	unsigned line;
	unsigned row;
	unsigned first;
	int quiet;

	screen_make(1920U, 1080U, SPARE);
	quiet = strcmp(state, "quiet") == 0;
	quiet_boot = quiet;
	drv_pcat_text_init();
	ops = &pcat_text_ops;

	/* Where the cursor stands. */
	if (strcmp(position, "last") == 0) {
		put_messy(60U);
	} else if (strcmp(position, "scroll") == 0) {
		put_messy(60U);
		memmove(text_cells, text_cells + text_columns, 10U * text_columns * sizeof(text_cells[0]));
	} else {
		put_text("first");
	}

	/* The state the stop finds. */
	if (!quiet)
		screen_dirty(fb);
	drv_pcat_text_suspend();
	if (strcmp(state, "self") == 0) {
		(void)spin_trylock(&text_lock);
	} else if (strcmp(state, "other") == 0) {
		(void)spin_trylock(&text_lock);
		text_lock.owner_cpu = 3U;
	}
	ops->reveal_fatal();
	for (line = 0; line < 12U; line++) {
		ops->putc_fatal('\n');
		for (p = lines[line]; *p != '\0'; p++)
			ops->putc_fatal((unsigned char)*p);
	}
	expect(count_colour(fb, DIRT) == 0U, "fatal: no dirt left");
	screen_is_cells(fb, 0, "fatal: the screen is the cells");

	/* The twelve lines stand one under the other, the last one at the cursor. */
	first = text_cursor_row - 11U;
	for (row = 0; row < 12U; row++)
		expect(row_starts(first + row, lines[row]), "fatal: a line");
	guards_check(fb, DIRT, "fatal: nothing past the screen");
}

/* After the end nothing is drawn, a fatal stop included, and the cells go on. */
static void
scene_end(void)
{
	screen_make(1920U, 1080U, SPARE);
	drv_pcat_text_init();
	put_messy(5U);
	expect(end_console() == 0 && graphics_ends == 1U, "end: ended");
	screen_keep(fb);
	put_messy(40U);
	pcat_text_ops.reveal_fatal();
	for (const char *p = "after the end\n"; *p != '\0'; p++)
		pcat_text_ops.putc_fatal((unsigned char)*p);
	drv_pcat_text_resume();
	drv_pcat_text_continue();
	expect(screen_unchanged(fb), "end: not one pixel changes");
	expect(row_starts(text_cursor_row - 1U, "after the end"), "end: the cells go on");
}

/* The console comes back on another mapping: loud white with its cells, quiet black. */
static void
scene_restart(
	const char *state)
{
	struct kern_boot_framebuffer surface;
	int quiet;

	screen_make(1920U, 1080U, 0U);
	quiet = strcmp(state, "loud") != 0;
	quiet_boot = quiet;
	drv_pcat_text_init();
	put_messy(40U);
	expect(end_console() == 0, "restart: ended");
	restart_surface = screen_memory[1] + GUARD_PIXELS;
	screen_dirty(restart_surface);
	restart_reveals = strcmp(state, "reveal") == 0;
	memset(&surface, 0, sizeof(surface));
	expect(drv_pcat_text_restart(&surface) == 0, "restart: 0");
	if (strcmp(state, "quiet") == 0) {
		expect(count_colour(restart_surface, 0U) == (size_t)fb_width * fb_height, "restart: black while quiet");
	} else {
		screen_is_cells(restart_surface, 1, "restart: the cells on white");
	}
	guards_check(restart_surface, GUARD, "restart: nothing past the screen");
}

/*
 * No mapping for a while (as while the framebuffer is mapped again): nothing
 * is drawn and nothing faults, a fatal report included.
 */
static void
scene_unmapped(
	int fatal)
{
	uint32_t *old;
	uint32_t *next;
	const char *p;

	screen_make(1920U, 1080U, 0U);
	drv_pcat_text_init();
	put_messy(40U);
	drv_pcat_text_update_cursor();
	old = fb;
	next = screen_memory[1] + GUARD_PIXELS;
	drv_pcat_text_suspend();
	drv_pcat_text_retarget(old, NULL);
	screen_keep(old);
	if (fatal) {
		pcat_text_ops.reveal_fatal();
		for (p = "\nfatal: 1\nfatal: 2\nfatal: 3\nfatal: 4\nfatal: 5"; *p != '\0'; p++)
			pcat_text_ops.putc_fatal((unsigned char)*p);
		expect(screen_unchanged(old), "unmapped: the old mapping is not written");
		expect(row_starts(text_cursor_row, "fatal: 5"), "unmapped: the cells go on");
		screen_dirty(next);
		drv_pcat_text_retarget(NULL, next);
		drv_pcat_text_resume();
		screen_is_cells(next, 1, "unmapped: drawn on the new mapping");
		return;
	}
	put_text("dropped while suspended\n");
	expect(screen_unchanged(old), "unmapped: the old mapping is not written");
	memcpy(next, old, (size_t)fb_stride * fb_height * sizeof(*next));
	drv_pcat_text_retarget(NULL, next);
	drv_pcat_text_continue();
	expect(screen_unchanged(next), "unmapped: the continue changes nothing");
	put_text("on the new mapping\n");
	drv_pcat_text_update_cursor();
	screen_is_cells(next, 1, "unmapped: writing goes on");
}

/* The snapshot into RAM: the whole screen at the scale's size, with its margins. */
static void
snapshot_check(
	unsigned width,
	unsigned height,
	unsigned bottom,
	const char *what)
{
	struct kern_text_snapshot snapshot;
	uint32_t *pixels;
	size_t pixels_count;
	unsigned x;
	unsigned y;
	unsigned differ;
	size_t index;
	int good;

	memset(&snapshot, 0, sizeof(snapshot));
	expect(drv_pcat_text_snapshot(&snapshot) == 0, "snapshot: the size is told");
	if (snapshot.width != width || snapshot.height != height || snapshot.text_bottom != bottom)
		printf("  %ux%u bottom %u\n", snapshot.width, snapshot.height, snapshot.text_bottom);
	expect(snapshot.width == width && snapshot.height == height && snapshot.stride == width * 4U, what);
	expect(snapshot.text_bottom == bottom, "snapshot: the bottom of the text");

	pixels_count = (size_t)width * height;
	for (index = 0; index < pixels_count + 2U * GUARD_PIXELS; index++)
		snapshot_memory[index] = GUARD;
	pixels = snapshot_memory + GUARD_PIXELS;
	snapshot.pixels = pixels;
	snapshot.bytes = pixels_count * 4U - 1U;
	expect(drv_pcat_text_snapshot(&snapshot) == ENOSPC, "snapshot: too little RAM");
	snapshot.bytes = pixels_count * 4U;
	expect(drv_pcat_text_snapshot(&snapshot) == 0, "snapshot: drawn");

	good = 1;
	for (index = 0; index < GUARD_PIXELS; index++) {
		if (snapshot_memory[index] != GUARD || pixels[pixels_count + index] != GUARD)
			good = 0;
	}
	expect(good, "snapshot: nothing past the RAM");

	/* A hidden console is black; a shown one is the cells at half the size when doubled. */
	if (text_hidden) {
		differ = 0;
		for (index = 0; index < pixels_count; index++) {
			if (pixels[index] != 0U)
				differ++;
		}
		expect(differ == 0U, "snapshot: black while quiet");
		return;
	}
	reference_draw(width, height, 1);
	differ = 0;
	for (y = 0; y < height; y++) {
		for (x = 0; x < width; x++) {
			if (pixels[(size_t)y * width + x] != reference[(size_t)y * width + x])
				differ++;
		}
	}
	if (differ != 0U)
		printf("  %u pixels differ\n", differ);
	expect(differ == 0U, "snapshot: the cells and the cursor");
}

static void
scene_snapshot(
	const char *kind)
{
	if (strcmp(kind, "vga") == 0) {
		fb_present = 0;
		drv_pcat_text_init();
		put_messy(30U);
		snapshot_check(640U, 400U, 400U, "snapshot: VGA 640x400");
		return;
	}
	if (strcmp(kind, "x2") == 0) {
		screen_make(2880U, 1800U, SPARE);
		drv_pcat_text_init();
		put_messy(40U);
		put_text("tail");
		/* At 1440x900: 80x34 cells of 12x22 at 240,76. */
		snapshot_check(1440U, 900U, 76U + 34U * 22U, "snapshot: half the doubled screen");
		return;
	}
	screen_make(1920U, 1080U, SPARE);
	quiet_boot = strcmp(kind, "quiet") == 0;
	drv_pcat_text_init();
	put_messy(40U);
	put_text("tail");
	snapshot_check(1920U, 1080U, 166U + 34U * 22U, "snapshot: the screen's size");
}

/*
 * A row that starts with a coloured character scrolls up: the new row at the
 * bottom is plain, not in that colour.
 */
static void
scene_colour(void)
{
	unsigned rows;
	unsigned columns;
	unsigned column;
	unsigned coloured;

	screen_make(1920U, 1080U, SPARE);
	drv_pcat_text_init();
	drv_pcat_text_get_size(&columns, &rows);
	put_messy(60U);
	drv_pcat_text_write(rows - 1U, 0U, 0x4fU, "error");
	drv_pcat_text_set_cursor(rows - 1U, 5U);
	put_text("\n");
	drv_pcat_text_update_cursor();
	coloured = 0;
	for (column = 0; column < columns; column++) {
		if (text_cells[(rows - 1U) * text_columns + column] != 0x0720U)
			coloured++;
	}
	expect(coloured == 0U, "colour: the new row is plain");
	screen_is_cells(fb, 1, "colour: the screen is the cells");
}

/* VGA text memory: the cells and attributes as they are, scrolled at 25 rows. */
static void
scene_vga(void)
{
	const uint16_t *vram;
	char number[8];
	unsigned columns;
	unsigned rows;
	unsigned line;

	fb_present = 0;
	drv_pcat_text_init();
	drv_pcat_text_get_size(&columns, &rows);
	expect(columns == 80U && rows == 25U, "vga: 80x25");
	for (line = 0; line < 30U; line++) {
		snprintf(number, sizeof(number), "L%02u\n", line);
		put_text(number);
	}
	drv_pcat_text_write(2U, 4U, 0x1eU, "attr");
	drv_pcat_text_update_cursor();
	vram = vga_aperture + 0x18000U / 2U;
	expect(vram[0] == (0x0700U | 'L') && vram[1] == (0x0700U | '0') && vram[2] == (0x0700U | '6'), "vga: row 0 is L06");
	expect(vram[23U * 80U + 1U] == (0x0700U | '2') && vram[23U * 80U + 2U] == (0x0700U | '9'), "vga: row 23 is L29");
	expect(vram[24U * 80U] == 0x0720U, "vga: row 24 is blank");
	expect(vram[2U * 80U + 4U] == (0x1e00U | 'a'), "vga: the attribute as it is");
	drv_pcat_text_suspend();
	drv_pcat_text_resume();
	expect(vram[2U * 80U + 4U] == (0x1e00U | 'a'), "vga: after a resume");

	/* A coloured first cell of the last row does not colour the new one. */
	drv_pcat_text_write(24U, 0U, 0x4fU, "error");
	drv_pcat_text_set_cursor(24U, 5U);
	put_text("\n");
	drv_pcat_text_update_cursor();
	expect(vram[24U * 80U] == 0x0720U && vram[24U * 80U + 79U] == 0x0720U, "vga: the new row is plain");
}

int
main(
	int argc,
	char **argv)
{
	const char *scene;
	const char *arg1;
	const char *arg2;

	if (argc < 2)
		return 2;
	scene = argv[1];
	arg1 = argc > 2 ? argv[2] : "";
	arg2 = argc > 3 ? argv[3] : "";

	if (strcmp(scene, "size") == 0 && strcmp(arg1, "1920x1080") == 0)
		scene_size(1920U, 1080U, 80U, 34U, 480U, 166U, 12U, 22U);
	else if (strcmp(scene, "size") == 0 && strcmp(arg1, "2880x1800") == 0)
		scene_size(2880U, 1800U, 80U, 34U, 480U, 152U, 24U, 44U);
	else if (strcmp(scene, "size") == 0 && strcmp(arg1, "800x600") == 0)
		scene_size(800U, 600U, 80U, 34U, 80U, 28U, 8U, 16U);
	else if (strcmp(scene, "size") == 0 && strcmp(arg1, "640x480") == 0)
		scene_size(640U, 480U, 80U, 30U, 0U, 0U, 8U, 16U);
	else if (strcmp(scene, "size") == 0 && strcmp(arg1, "320x200") == 0)
		scene_size(320U, 200U, 40U, 12U, 0U, 4U, 8U, 16U);
	else if (strcmp(scene, "kept") == 0 && strcmp(arg1, "1920x1080") == 0)
		scene_kept(1920U, 1080U);
	else if (strcmp(scene, "kept") == 0 && strcmp(arg1, "640x480") == 0)
		scene_kept(640U, 480U);
	else if (strcmp(scene, "other") == 0)
		scene_other(strcmp(arg1, "rows") == 0);
	else if (strcmp(scene, "messy") == 0 && strcmp(arg1, "1920x1080") == 0)
		scene_messy(1920U, 1080U);
	else if (strcmp(scene, "messy") == 0 && strcmp(arg1, "640x480") == 0)
		scene_messy(640U, 480U);
	else if (strcmp(scene, "resume") == 0)
		scene_resume();
	else if (strcmp(scene, "continue") == 0)
		scene_continue();
	else if (strcmp(scene, "continue-revealed") == 0)
		scene_continue_revealed();
	else if (strcmp(scene, "quiet") == 0)
		scene_quiet();
	else if (strcmp(scene, "fatal") == 0)
		scene_fatal(arg1, arg2);
	else if (strcmp(scene, "end") == 0)
		scene_end();
	else if (strcmp(scene, "restart") == 0)
		scene_restart(arg1);
	else if (strcmp(scene, "unmapped") == 0)
		scene_unmapped(strcmp(arg1, "fatal") == 0);
	else if (strcmp(scene, "snapshot") == 0)
		scene_snapshot(arg1);
	else if (strcmp(scene, "colour") == 0)
		scene_colour();
	else if (strcmp(scene, "vga") == 0)
		scene_vga();
	else {
		printf("unknown scene %s\n", scene);
		return 2;
	}

	if (failures != 0U) {
		printf("FAIL %s %s %s\n", scene, arg1, arg2);
		return 1;
	}
	printf("PASS %s %s %s\n", scene, arg1, arg2);
	return 0;
}

/* The backend. */

int
drv_pcat_graphics_backend_get_framebuffer(
	volatile uint32_t **pixels,
	unsigned *width,
	unsigned *height,
	unsigned *stride,
	int *rgbx)
{
	if (!fb_present)
		return 0;
	*pixels = fb;
	*width = fb_width;
	*height = fb_height;
	*stride = fb_stride;
	*rgbx = 0;
	return 1;
}

int
drv_pcat_graphics_backend_get_physical(
	uint64_t *physical)
{
	/* The early console's test framebuffer is described at physical 0. */
	*physical = 0U;
	return 1;
}

int
drv_pcat_graphics_end(
	const struct kern_text_range *ranges,
	unsigned count)
{
	(void)ranges;
	(void)count;
	graphics_ends++;
	return 0;
}

int
drv_pcat_graphics_restart(
	const struct kern_boot_framebuffer *surface,
	volatile uint32_t **pixels)
{
	(void)surface;
	*pixels = restart_surface;
	if (restart_reveals)
		drv_pcat_text_reveal();
	return 0;
}

/* The end of the console, as kern_text_end() asks the board, with no ranges. */
static int
end_console(
	void)
{
	return drv_pcat_text_end(NULL, 0U);
}

void
drv_pcat_serial_mirror(
	int character)
{
	(void)character;
}

void
drv_pcat_serial_mirror_as_is(
	int byte)
{
	(void)byte;
}

/* The splash, which both consoles call. */

void
drv_pcat_splash_start(
	volatile uint32_t *pixels,
	unsigned width,
	unsigned height,
	unsigned stride,
	int rgbx)
{
	(void)pixels;
	(void)width;
	(void)height;
	(void)stride;
	(void)rgbx;
}

void
drv_pcat_splash_retarget(
	volatile uint32_t *pixels)
{
	(void)pixels;
}

void
drv_pcat_splash_step(void)
{
}

void
drv_pcat_splash_stop(void)
{
	splash_stops++;
}

/* The kernel's services. */

int
kern_device_map(
	uint64_t address,
	size_t size,
	unsigned attributes,
	void **mapped)
{
	(void)address;
	(void)size;
	(void)attributes;
	*mapped = vga_aperture;
	return 0;
}

void
kern_io_out8(
	uint16_t port,
	uint8_t value)
{
	(void)port;
	(void)value;
}

void
kern_io_write_barrier(void)
{
}

int
kern_log_quiet(void)
{
	return quiet_boot;
}

void
kern_logf(
	const char *format,
	...)
{
	(void)format;
}

void *
kern_boot_handoff(
	const char *name)
{
	if (strcmp(name, "pcat.early-screen") == 0)
		return (void *)(uintptr_t)early_record;
	return NULL;
}

void
kern_text_register(
	const struct kern_text_ops *ops)
{
	(void)ops;
}

void (*kern_log_console_current(void))(int)
{
	return published_console;
}

void
kern_log_console_publish(
	void (*putc_function)(int),
	void (*try_function)(int))
{
	(void)try_function;
	published_console = putc_function;
}

void
kern_text_kernel_putc(
	int character)
{
	(void)character;
}

void
kern_text_kernel_putc_try(
	int character)
{
	(void)character;
}

unsigned
kern_cpu_current(void)
{
	return 0U;
}

void
kern_thread_sleep_until(
	uint64_t deadline)
{
	(void)deadline;
}

int
kthread_create(
	void (*entry)(void *),
	void *argument,
	int priority,
	struct thread **result)
{
	(void)entry;
	(void)argument;
	(void)priority;
	(void)result;
	return ENOMEM;
}

void
thread_start(
	struct thread *thread)
{
	(void)thread;
}

uint64_t
clock_ticks(void)
{
	return 0U;
}

uint64_t
kern_ms_to_ticks(
	uint64_t milliseconds)
{
	return milliseconds;
}

/* One CPU's locks: a second take of a held lock is a failure. */

void
spin_init(
	struct spinlock *lock,
	enum lock_rank rank,
	const char *name)
{
	memset(lock, 0, sizeof(*lock));
	lock->rank = rank;
	lock->name = name;
}

int
spin_trylock(
	struct spinlock *lock)
{
	if (lock->held.value != 0U)
		return 0;
	lock->held.value = 1U;
	lock->owner_cpu = 0U;
	lock->owner_valid = 1U;
	return 1;
}

void
spin_unlock(
	struct spinlock *lock)
{
	lock->held.value = 0U;
	lock->owner_valid = 0U;
}

unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	if (!spin_trylock(lock)) {
		printf("FAIL lock %s taken twice\n", lock->name);
		exit(1);
	}
	return 0UL;
}

void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long enabled)
{
	(void)enabled;
	spin_unlock(lock);
}
