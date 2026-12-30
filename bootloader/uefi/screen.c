/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The screen reached through the firmware's Blt.
 *
 * The firmware copies pixels in its own fast way and hides the framebuffer's
 * layout, so nothing here touches the framebuffer.
 */

#include "screen.h"

/* The bytes of one Blt pixel. */
#define SCREEN_PIXEL_BYTES	4U

/*
 * Reports whether the loader's pictures can be drawn on the screen: the
 * output has a Blt and its mode is large enough.
 */
int
zbl_uefi_screen_usable(
	const EFI_GRAPHICS_OUTPUT_PROTOCOL *gop)
{
	const EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *info;

	/* No output, or one that cannot copy pixels. */
	if (gop == 0 || gop->Blt == 0)
		return 0;

	/* No mode that could say its size. */
	if (gop->Mode == 0 || gop->Mode->Info == 0)
		return 0;

	/* The pictures are laid out for a screen of at least this size. */
	info = gop->Mode->Info;
	if (info->HorizontalResolution < ZBL_UEFI_SCREEN_MIN_WIDTH ||
	    info->VerticalResolution < ZBL_UEFI_SCREEN_MIN_HEIGHT)
		return 0;

	/* The screen takes the pictures. */
	return 1;
}

/* Fills the whole screen with one colour. */
EFI_STATUS
zbl_uefi_screen_fill(
	EFI_GRAPHICS_OUTPUT_PROTOCOL *gop,
	uint32_t color)
{
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL pixel;
	const EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *info;
	EFI_STATUS status;

	/* No output to fill. */
	if (gop == 0 || gop->Blt == 0 || gop->Mode == 0 || gop->Mode->Info == 0)
		return EFI_UNSUPPORTED;

	/* The colour as the Blt's pixel. */
	pixel.Blue = (uint8_t)(color & 0xffU);
	pixel.Green = (uint8_t)((color >> 8) & 0xffU);
	pixel.Red = (uint8_t)((color >> 16) & 0xffU);
	pixel.Reserved = 0U;

	/* Fills every pixel of the mode. */
	info = gop->Mode->Info;
	status = gop->Blt(gop,
			  &pixel,
			  EfiBltVideoFill,
			  0U,
			  0U,
			  0U,
			  0U,
			  info->HorizontalResolution,
			  info->VerticalResolution,
			  0U);
	return status;
}

/* Copies a rectangle of the screen into a picture exactly as large as it. */
EFI_STATUS
zbl_uefi_screen_read(
	EFI_GRAPHICS_OUTPUT_PROTOCOL *gop,
	uint32_t *pixels,
	int left,
	int top,
	int width,
	int height)
{
	EFI_STATUS status;

	/* No output to read. */
	if (gop == 0 || gop->Blt == 0)
		return EFI_UNSUPPORTED;

	/* Copies the rectangle to the start of the picture. */
	status = gop->Blt(gop,
			  (EFI_GRAPHICS_OUTPUT_BLT_PIXEL *)(void *)pixels,
			  EfiBltVideoToBltBuffer,
			  (UINTN)left,
			  (UINTN)top,
			  0U,
			  0U,
			  (UINTN)width,
			  (UINTN)height,
			  (UINTN)width * SCREEN_PIXEL_BYTES);
	return status;
}

/*
 * Copies a rectangle of a picture to the same place of the screen; pixels is
 * the rectangle's first pixel in a picture stride pixels wide.
 */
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
	EFI_STATUS status;

	/* No output to write. */
	if (gop == 0 || gop->Blt == 0)
		return EFI_UNSUPPORTED;

	/* Copies the rows, whose pointer the Blt only reads. */
	status = gop->Blt(gop,
			  (EFI_GRAPHICS_OUTPUT_BLT_PIXEL *)(uintptr_t)pixels,
			  EfiBltBufferToVideo,
			  0U,
			  0U,
			  (UINTN)left,
			  (UINTN)top,
			  (UINTN)width,
			  (UINTN)height,
			  (UINTN)stride * SCREEN_PIXEL_BYTES);
	return status;
}
