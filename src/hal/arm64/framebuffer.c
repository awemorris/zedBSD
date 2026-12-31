/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The framebuffer the firmware or the bootloader scans out, painted with
 * the text cells of the loader's text screen (drivers/generic/text-draw.h):
 * the Gallant characters, or the VGA 8x16 ones where 80 Gallant columns do
 * not fit, in the middle of the screen.  Where the framebuffer comes from is
 * the board's (arm64_bsp_framebuffer_init(): the firmware's mailbox on a
 * Raspberry Pi, the device tree's simple-framebuffer on an S905X5M board).
 *
 * Until the kernel's tables are switched to, the painting goes through
 * the boot tables' direct map.  From then on it goes through the early
 * console's own window of the framebuffer (space.c), which the kernel's
 * console takes over and removes once it prints; the painting stops for
 * good then.
 */

#include <hal/hal.h>
#include "drivers/generic/text-draw.h"
#include "bsp.h"
#include "defs.h"
#include "framebuffer.h"
#include "led.h"

/* The smallest framebuffer the console fits in. */
#define MIN_WIDTH 640U
#define MIN_HEIGHT 400U

/*
 * Where the framebuffer is painted: the boot tables' direct map from
 * arm64_framebuffer_adopt(), the early console's window from
 * arm64_framebuffer_move(), both on the boot CPU before any other runs, and
 * NULL before the firmware or the bootloader has given one and again once
 * arm64_framebuffer_forget() gave it up.  Every painter reads it once and
 * paints through what it read.
 */
static volatile uint8_t *pixels;

/*
 * Whether the view in pixels is cached, so that every painting is cleaned
 * out to the memory the display reads; a device view is not.  Set with
 * pixels.
 */
static int pixels_cached;

/*
 * Whether the framebuffer was given up to the kernel: nothing paints it
 * again.  Set once by arm64_framebuffer_forget().
 */
static int pixels_given_up;

/*
 * The framebuffer's memory and shape.  Filled once by
 * arm64_framebuffer_adopt() on the boot CPU and not changed afterwards.
 */
static uint64_t pixels_phys;
static uint64_t pixels_size;
static uint32_t width;
static uint32_t height;
static uint32_t pitch;

/* The firmware's pixel order: 1 when red is in the low byte, 0 when blue is. */
static uint32_t order;

/*
 * The bits every pixel carries set: the alpha byte of a format whose
 * plane blends by it, so that the console's pixels are opaque; 0 when the
 * top byte is not looked at.
 */
static uint32_t opaque;

/*
 * Where the grid of text cells stands on the screen, and with which
 * characters.  Laid out once by arm64_framebuffer_adopt(); all zero before,
 * which is no cell at all.
 */
static struct drv_text_layout text_layout;

static uint32_t pixel_value(uint32_t rgb);
static volatile uint8_t *paint_target(void);
static void put_pixel(volatile uint8_t *target, unsigned x, unsigned y, uint32_t value);
static void flush_rows(volatile uint8_t *target, unsigned x, unsigned y, unsigned columns, unsigned rows);
static void fill_screen(uint32_t value);
static void flush_screen(void);

/*
 * Paints one character cell of the grid with the attribute's colours; a
 * cursor swaps them.
 */
void
arm64_framebuffer_cell(
	unsigned row,
	unsigned column,
	int character,
	uint8_t attribute,
	int cursor)
{
	volatile uint8_t *target;
	uint32_t letter;
	uint32_t behind;
	uint32_t value;
	unsigned x;
	unsigned y;
	unsigned line;
	unsigned point;
	uint16_t bits;

	/* Nothing to paint before the framebuffer exists or once it was given up. */
	target = paint_target();
	if (target == NULL)
		return;

	/* Nothing to paint off the grid. */
	if (row >= text_layout.rows || column >= text_layout.columns)
		return;

	/* The cell's two colours as pixels, and its corner. */
	drv_text_colors(attribute, cursor, &letter, &behind);
	letter = pixel_value(letter);
	behind = pixel_value(behind);
	x = text_layout.left + column * text_layout.cell_width;
	y = text_layout.top + row * text_layout.cell_height;

	/* Each line of pixels, a point of the character as wide and as tall as the scale. */
	for (line = 0; line < text_layout.cell_height; line++) {
		/* The character's row, its leftmost point in bit 15. */
		bits = drv_text_glyph_line(&text_layout, (unsigned)character & 0xffU, line / text_layout.scale);
		for (point = 0; point < text_layout.cell_width; point++) {
			value = behind;
			if ((bits & (0x8000U >> (point / text_layout.scale))) != 0U)
				value = letter;
			put_pixel(target, x + point, y + line, value);
		}
	}

	/* The cell, out to the memory the display reads. */
	flush_rows(target, x, y, text_layout.cell_width, text_layout.cell_height);
}

/*
 * Paints every pixel of the screen with one colour, 0xRRGGBB.
 */
void
arm64_framebuffer_clear(
	uint32_t color)
{
	volatile uint8_t *target;

	/* Nothing to paint before the framebuffer exists or once it was given up. */
	target = paint_target();
	if (target == NULL)
		return;

	/* Every pixel, then the whole buffer out to the memory the display reads. */
	fill_screen(pixel_value(color));
	flush_screen();
}

/*
 * Reports the screen's size in pixels; zero before a framebuffer was taken.
 */
void
arm64_framebuffer_size(
	uint32_t *pixel_width,
	uint32_t *pixel_height)
{
	/* The size arm64_framebuffer_adopt() kept. */
	*pixel_width = width;
	*pixel_height = height;
}

/*
 * Reports where the grid of text cells stands on the screen, or NULL before
 * a framebuffer was taken.
 */
const struct drv_text_layout *
arm64_framebuffer_layout(
	void)
{
	/* A grid with no row was never laid out. */
	if (text_layout.rows == 0U)
		return NULL;

	/* Succeeded: the layout, which does not change once made. */
	return &text_layout;
}

/*
 * Takes a 32-bit framebuffer the firmware or the bootloader scans out and
 * lays the console's grid of text cells on it.  The screen is left as it is
 * until the console paints it.
 *
 * The buffer must hold at least 640x400 pixels in rows of four bytes a
 * pixel; order is 1 when red is in a pixel's low byte and 0
 * when blue is, and opaque_bits are set in every pixel (the alpha byte of
 * a plane that blends by it).  Returns 0 when the framebuffer is ready.
 */
int
arm64_framebuffer_adopt(
	uint64_t phys,
	uint64_t size,
	uint32_t pixel_width,
	uint32_t pixel_height,
	uint32_t row_pitch,
	uint32_t pixel_order,
	uint32_t opaque_bits)
{
	int fits;

	/* Refuses a framebuffer too small for the console. */
	if (pixel_width < MIN_WIDTH || pixel_height < MIN_HEIGHT)
		return -1;

	/* Refuses rows shorter than a row of pixels, or a buffer shorter than the rows. */
	if (row_pitch < pixel_width * 4U)
		return -1;
	if (size < (uint64_t)row_pitch * pixel_height)
		return -1;

	/* Refuses a missing buffer, or one that wraps around the address space. */
	if (phys == 0)
		return -1;
	if (phys + size < phys)
		return -1;

	/* Lays the grid on the screen; a screen that holds no cell is refused. */
	fits = drv_text_layout_make(&text_layout, pixel_width, pixel_height);
	if (!fits)
		return -1;

	/* Keeps the description for the painting. */
	pixels_phys = phys;
	pixels_size = size;
	width = pixel_width;
	height = pixel_height;
	pitch = row_pitch;
	order = pixel_order;
	opaque = opaque_bits;

	/* Reaches the framebuffer through the boot tables' direct map, cached. */
	pixels = (volatile uint8_t *)(ARM64_DIRECT_BASE + pixels_phys);
	pixels_cached = 1;

	/* Hands the framebuffer to the kernel and keeps it out of the allocator. */
	arm64_boot_set_framebuffer(pixels_phys, pixels_size, width, height, pitch, order);

	/* Succeeded: the framebuffer is ready for the console. */
	return 0;
}

/*
 * Reports whether the firmware's framebuffer is set up.
 */
int
arm64_framebuffer_ready(
	void)
{
	/* Succeeded: whether there is a framebuffer to paint. */
	return pixels != 0;
}

/*
 * Reports the framebuffer's memory: 1 with its physical base and size,
 * or 0 when the firmware or the bootloader gave none.
 */
int
arm64_framebuffer_extent(
	uint64_t *phys,
	uint64_t *size)
{
	/* No framebuffer was adopted. */
	if (pixels_size == 0)
		return 0;

	/* Succeeded: the memory arm64_framebuffer_adopt() took. */
	*phys = pixels_phys;
	*size = pixels_size;
	return 1;
}

/*
 * Paints the framebuffer through a new view from now on: the early
 * console's window, cached or not.  Called on the boot CPU, before any
 * other CPU runs, once the kernel's tables hold the view.
 */
void
arm64_framebuffer_move(
	volatile uint8_t *address,
	int cached)
{
	/* Nothing to move before a framebuffer exists. */
	if (pixels == 0)
		return;

	/* The new view and whether its paintings need cleaning. */
	pixels_cached = cached;
	__atomic_store_n(&pixels, address, __ATOMIC_RELEASE);
}

/*
 * Gives the framebuffer up: nothing paints it again.  The early console
 * calls it under its output lock before the window goes, so no character
 * is half painted then; only a stall report that read the view just
 * before could still be painting through it.
 */
void
arm64_framebuffer_forget(
	void)
{
	/* No painting reaches the framebuffer from now on. */
	pixels_given_up = 1;
	__atomic_store_n(&pixels, NULL, __ATOMIC_RELEASE);
}

/*
 * Reports whether a physical range meets the framebuffer once it was given
 * up, so that nothing paints there: 1 when it does, 0 otherwise.
 */
int
arm64_framebuffer_given_up(
	uint64_t phys,
	uint64_t size)
{
	int given_up;

	/* A framebuffer still held, or never given, keeps every range paintable. */
	given_up = __atomic_load_n(&pixels_given_up, __ATOMIC_ACQUIRE);
	if (!given_up)
		return 0;

	/* A range wholly before or wholly after the framebuffer does not meet it. */
	if (phys + size <= pixels_phys)
		return 0;
	if (phys >= pixels_phys + pixels_size)
		return 0;

	/* Succeeded: the range meets the given-up framebuffer. */
	return 1;
}

/*
 * Reports what the firmware gave for the framebuffer.
 */
void
arm64_framebuffer_describe(
	void)
{
	/* The size, the row length, the order and where it is. */
	hal_printf("hal: framebuffer %ux%u pitch=%u order=%u phys=%llx size=%llx\n",
		   width,
		   height,
		   pitch,
		   order,
		   (unsigned long long)pixels_phys,
		   (unsigned long long)pixels_size);
}

/* Turns a colour 0xRRGGBB into a pixel in the firmware's byte order, its alpha bits set. */
static uint32_t
pixel_value(
	uint32_t rgb)
{
	uint32_t swapped;

	/* A blue-first screen stores 0xRRGGBB as it is written. */
	if (!order)
		return rgb | opaque;

	/* Succeeded: red in the low byte, red and blue exchanged. */
	swapped = ((rgb & 0xffU) << 16) | (rgb & 0xff00U) | ((rgb >> 16) & 0xffU);
	return swapped | opaque;
}

/* Reads the view to paint through once: NULL before a framebuffer exists or once it was given up. */
static volatile uint8_t *
paint_target(
	void)
{
	volatile uint8_t *target;

	/* The view the last move or the adoption published. */
	target = __atomic_load_n(&pixels, __ATOMIC_ACQUIRE);

	/* Succeeded: the view, or NULL. */
	return target;
}

/* Writes one pixel through a view of the framebuffer. */
static void
put_pixel(
	volatile uint8_t *target,
	unsigned x,
	unsigned y,
	uint32_t value)
{
	volatile uint32_t *pixel;

	/* The pixel's word: its row, then its column of four bytes. */
	pixel = (volatile uint32_t *)(target + (size_t)y * pitch + (size_t)x * 4U);
	*pixel = value;
}

/*
 * Makes rows of pixels reach memory.  A cached view keeps what the CPU
 * wrote in the data cache, and the display reads memory past the CPU's
 * caches, so a pixel that stays there is never shown.
 */
static void
flush_rows(
	volatile uint8_t *target,
	unsigned x,
	unsigned y,
	unsigned columns,
	unsigned rows)
{
	uintptr_t start;
	unsigned line;

	/* Each row's bytes of a cached view, cleaned from the data cache to memory. */
	if (pixels_cached) {
		for (line = 0; line < rows; line++) {
			start = (uintptr_t)(target + (size_t)(y + line) * pitch + (size_t)x * 4U);
			hal_dcache_clean_range(start, (size_t)columns * 4U);
		}
	}

	/* The display is outside the CPU's shareable domain: a full barrier. */
	__asm__ volatile("dsb sy" ::: "memory");
}

/* Sets every pixel of the screen to one value. */
static void
fill_screen(
	uint32_t value)
{
	unsigned x;
	unsigned y;

	/* Each pixel, row by row. */
	for (y = 0; y < height; y++) {
		for (x = 0; x < width; x++)
			put_pixel(pixels, x, y, value);
	}
}

/* Makes the whole framebuffer reach memory. */
static void
flush_screen(
	void)
{
	/* Cleans the buffer from the data cache, then a full barrier for the display. */
	hal_dcache_clean_range((uintptr_t)pixels, (size_t)pixels_size);
	__asm__ volatile("dsb sy" ::: "memory");
}
