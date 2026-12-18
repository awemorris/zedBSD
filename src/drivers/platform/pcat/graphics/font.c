/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * PC/AT VGA 8x16 ASCII font preservation.
 */

#include "drivers/platform/pcat/graphics/font.h"
#include "drivers/platform/pcat/graphics/vgafont.h"
#include <drivers/kapi/kcrt.h>

#include "drivers/kapi/klog.h"
#include "drivers/kapi/platform.h"

/*
 * Where the i386 kernel's straight map of physical memory starts.
 *
 * The VGA window lies in the first megabyte, inside the straight map, so the
 * i386 kernel reaches it at this base plus its physical address without
 * mapping it.  The driver keeps its own copy of the base rather than read it
 * from the hardware layer.  A kernel with another layout gives the window's
 * address in PCAT_VGA_APERTURE_ADDRESS.
 */
#define PCAT_STRAIGHT_MAP_BASE 0x80000000U
#define PCAT_VGA_APERTURE_PHYSICAL 0x000a0000U

#ifndef PCAT_VGA_APERTURE_ADDRESS
#define PCAT_VGA_APERTURE_ADDRESS                                              \
	(PCAT_STRAIGHT_MAP_BASE + PCAT_VGA_APERTURE_PHYSICAL)
#endif
#define VGA_FONT_MEMORY                                                        \
	((volatile uint8_t *)(uintptr_t)PCAT_VGA_APERTURE_ADDRESS)
#define ASCII_GLYPHS 128U
#define GLYPH_HEIGHT 16U
#define VGA_GLYPH_SLOT 32U

static uint8_t ascii_font[ASCII_GLYPHS][GLYPH_HEIGHT]
	__attribute__((section(".vfs_bss")));
static int font_valid __attribute__((section(".vfs_bss")));

/*
 * Whether ascii_font is the built-in VGA 8x16 font, as opposed to the BIOS
 * font the boot loader handed over.  It is set with font_valid and lives in
 * the same section for the same reason.
 */
static int font_builtin __attribute__((section(".vfs_bss")));

static void plane2_access_begin(uint8_t saved[5], int writing);
static uint8_t indexed_read(uint16_t index_port, uint16_t data_port, uint8_t index);
static void out8(uint16_t port, uint8_t value);
static uint8_t in8(uint16_t port);
static void indexed_write(uint16_t index_port, uint16_t data_port, uint8_t index, uint8_t value);
static void plane2_access_end(const uint8_t saved[5]);

/*
 * Implements the drv pcat font init operation.
 */
void
drv_pcat_font_init(
	void)
{
	const uint8_t(*boot_font)[GLYPH_HEIGHT];

	/* Handles the font valid condition. */
	if (font_valid)
		return;

	/* Handles the boot font availability. */
	boot_font = kern_boot_handoff("pcat.boot-font");
	if (boot_font != NULL) {
		kern_memcpy(ascii_font, boot_font, sizeof(ascii_font));
		font_builtin = 0;
		font_valid = 1;
		kern_logf("graphics: BIOS 8x16 ASCII font handoff accepted\n");

		/* Returns the computed result. */
		return;
	}

	/* UEFI has no VGA BIOS font handoff and may not expose VGA plane 2. */
	kern_memcpy(ascii_font, drv_pcat_vgafont16, sizeof(ascii_font));
	font_builtin = 1;
	font_valid = 1;
	kern_logf("graphics: built-in VGA 8x16 font selected\n");
}

/*
 * Reports whether the font is the built-in VGA 8x16 font.
 */
int
drv_pcat_font_builtin(
	void)
{
	/* Selects the font first when nothing has yet. */
	if (!font_valid)
		drv_pcat_font_init();

	return font_builtin;
}

/*
 * Implements the drv pcat font restore ascii operation.
 */
void
drv_pcat_font_restore_ascii(
	void)
{
	uint8_t saved[5];
	unsigned glyph, row;

	/* Handles the font valid condition. */
	if (!font_valid)
		return;
	plane2_access_begin(saved, 1);
	/* Process each element required by the operation. */
	for (glyph = 0; glyph < ASCII_GLYPHS; glyph++) {
		/* Process each element required by the operation. */
		for (row = 0; row < GLYPH_HEIGHT; row++) {
			VGA_FONT_MEMORY[glyph * VGA_GLYPH_SLOT + row] =
				ascii_font[glyph][row];
		}

		/* Process each element required by the operation. */
		for (; row < VGA_GLYPH_SLOT; row++)
			VGA_FONT_MEMORY[glyph * VGA_GLYPH_SLOT + row] = 0;
	}

	plane2_access_end(saved);
}

/*
 * Implements the drv pcat font get glyph operation.
 */
int
drv_pcat_font_get_glyph(
	uint32_t codepoint,
	uint8_t bitmap[32],
	unsigned *width,
	unsigned *height)
{
	/* Handles the bitmap availability. */
	if (bitmap == NULL || width == NULL || height == NULL)
		return 0;

	/* Handles the font valid condition. */
	if (!font_valid)
		drv_pcat_font_init();

	/* Handles the codepoint condition. */
	if (codepoint >= ASCII_GLYPHS)
		codepoint = '?';
	kern_memset(bitmap, 0, 32);
	kern_memcpy(bitmap, ascii_font[codepoint], GLYPH_HEIGHT);
	*width = 8;
	*height = GLYPH_HEIGHT;
	/* Reports operation failure. */
	return 1;
}

/* Supports the plane2 access begin operation. */
static void
plane2_access_begin(
	uint8_t saved[5],
	int writing)
{
	saved[0] = indexed_read(0x3c4U, 0x3c5U, 0x02U);
	saved[1] = indexed_read(0x3c4U, 0x3c5U, 0x04U);
	saved[2] = indexed_read(0x3ceU, 0x3cfU, 0x04U);
	saved[3] = indexed_read(0x3ceU, 0x3cfU, 0x05U);
	saved[4] = indexed_read(0x3ceU, 0x3cfU, 0x06U);
	indexed_write(0x3c4U, 0x3c5U, 0x00U, 0x01U);
	indexed_write(0x3c4U, 0x3c5U, 0x02U, writing ? 0x04U : 0x00U);
	indexed_write(0x3c4U, 0x3c5U, 0x04U, 0x07U);
	indexed_write(0x3c4U, 0x3c5U, 0x00U, 0x03U);
	indexed_write(0x3ceU, 0x3cfU, 0x04U, 0x02U);
	indexed_write(0x3ceU, 0x3cfU, 0x05U, 0x00U);
	indexed_write(0x3ceU, 0x3cfU, 0x06U, 0x04U);
}

/* Supports the indexed read operation. */
static uint8_t
indexed_read(
	uint16_t index_port,
	uint16_t data_port,
	uint8_t index)
{
	uint8_t function_result;

	out8(index_port, index);

	/* Obtains the in8 result. */
	function_result = in8(data_port);

	/* Returns the computed result. */
	return function_result;
}

/* Supports the out8 operation. */
static void
out8(
	uint16_t port,
	uint8_t value)
{
	__asm__ volatile("outb %0,%w1" : : "a"(value), "Nd"(port));
}

/* Supports the in8 operation. */
static uint8_t
in8(
	uint16_t port)
{
	uint8_t value;

	__asm__ volatile("inb %w1,%0" : "=a"(value) : "Nd"(port));

	/* Returns the computed result. */
	return value;
}

/* Supports the indexed write operation. */
static void
indexed_write(
	uint16_t index_port,
	uint16_t data_port,
	uint8_t index,
	uint8_t value)
{
	out8(index_port, index);
	out8(data_port, value);
}

/* Supports the plane2 access end operation. */
static void
plane2_access_end(
	const uint8_t saved[5])
{
	indexed_write(0x3c4U, 0x3c5U, 0x00U, 0x01U);
	indexed_write(0x3c4U, 0x3c5U, 0x02U, saved[0]);
	indexed_write(0x3c4U, 0x3c5U, 0x04U, saved[1]);
	indexed_write(0x3c4U, 0x3c5U, 0x00U, 0x03U);
	indexed_write(0x3ceU, 0x3cfU, 0x04U, saved[2]);
	indexed_write(0x3ceU, 0x3cfU, 0x05U, saved[3]);
	indexed_write(0x3ceU, 0x3cfU, 0x06U, saved[4]);
}
