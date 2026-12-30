/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The screen as the loader's pictures reach it, through the firmware's Blt
 * only, so no caller has to know the framebuffer's pixel format.
 *
 * A pixel is 0x00RRGGBB, which is the byte order of a Blt pixel.  Coordinates
 * are the screen's, and a caller keeps them on the screen.
 */

#ifndef KERN_BOOTLOADER_UEFI_SCREEN_H
#define KERN_BOOTLOADER_UEFI_SCREEN_H

#include "include/uefi.h"

/* The smallest screen the loader's pictures are drawn on. */
#define ZBL_UEFI_SCREEN_MIN_WIDTH 640U
#define ZBL_UEFI_SCREEN_MIN_HEIGHT 400U

/* Reports whether the pictures can be drawn: a Blt and a large enough screen. */
int zbl_uefi_screen_usable(const EFI_GRAPHICS_OUTPUT_PROTOCOL *gop);

EFI_STATUS zbl_uefi_screen_fill(EFI_GRAPHICS_OUTPUT_PROTOCOL *gop, uint32_t color);
EFI_STATUS zbl_uefi_screen_read(EFI_GRAPHICS_OUTPUT_PROTOCOL *gop, uint32_t *pixels, int left, int top, int width, int height);

/* Copies a rectangle of a picture as wide as stride to the same place of the screen; pixels is the rectangle's first. */
EFI_STATUS zbl_uefi_screen_write(EFI_GRAPHICS_OUTPUT_PROTOCOL *gop, const uint32_t *pixels, uint32_t stride, int left, int top, int width, int height);

#endif
