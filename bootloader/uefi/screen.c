/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The screen reached through the firmware's Blt.
 */

#include "screen.h"

int
zbl_uefi_screen_usable(
	const EFI_GRAPHICS_OUTPUT_PROTOCOL *gop)
{
	(void)gop;
	return 0;
}

EFI_STATUS
zbl_uefi_screen_fill(
	EFI_GRAPHICS_OUTPUT_PROTOCOL *gop,
	uint32_t color)
{
	(void)gop;
	(void)color;
	return EFI_UNSUPPORTED;
}

EFI_STATUS
zbl_uefi_screen_read(
	EFI_GRAPHICS_OUTPUT_PROTOCOL *gop,
	uint32_t *pixels,
	int left,
	int top,
	int width,
	int height)
{
	(void)gop;
	(void)pixels;
	(void)left;
	(void)top;
	(void)width;
	(void)height;
	return EFI_UNSUPPORTED;
}

EFI_STATUS
zbl_uefi_screen_write(
	EFI_GRAPHICS_OUTPUT_PROTOCOL *gop,
	const uint32_t *pixels,
	uint32_t stride,
	int left,
	int top,
	int width,
	int height)
{
	(void)gop;
	(void)pixels;
	(void)stride;
	(void)left;
	(void)top;
	(void)width;
	(void)height;
	return EFI_UNSUPPORTED;
}
