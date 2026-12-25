/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the About card says of the program (about.c).
 */

#ifndef KEILAND_BROWSER_SHELL_ABOUT_H
#define KEILAND_BROWSER_SHELL_ABOUT_H

/* The most lines the card says (the program's name first), and a line's longest with its end. */
#define SHELL_ABOUT_LINES	4U
#define SHELL_ABOUT_LINE	160U

unsigned shell_about_lines(char lines[SHELL_ABOUT_LINES][SHELL_ABOUT_LINE]);

#endif
