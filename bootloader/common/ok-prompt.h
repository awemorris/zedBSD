/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the parts of the boot loader's command line share: how long a typed
 * line is, and how a piece of text is handed from one part to another.
 *
 * Text goes from the interpreter to the screen in pieces.  The screen says
 * how many bytes of a piece it took; it takes fewer than all of them when a
 * page is full, and the rest is given to it again after a key.
 */

#ifndef KERN_BOOTLOADER_COMMON_OK_PROMPT_H
#define KERN_BOOTLOADER_COMMON_OK_PROMPT_H

#include <stddef.h>

/* The longest line that can be typed, without its NUL. */
#define ZBL_OK_LINE_MAX 255U

/* A piece of text that is not ended by a NUL; its bytes belong to the part that gives it. */
struct zbl_ok_text {
	const char *bytes;
	size_t length;
};

#endif
