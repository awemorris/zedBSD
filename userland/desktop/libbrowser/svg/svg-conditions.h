/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The conditional processing attributes of an SVG element (requiredExtensions and systemLanguage), which the
 * picture, the page's drawing of an inline svg and the layout of the HTML in a foreignObject all decide by.
 */

#ifndef KEILAND_BROWSER_SVG_CONDITIONS_H
#define KEILAND_BROWSER_SVG_CONDITIONS_H

/*
 * Tells whether the conditional processing attributes of an element hold
 * (SVG 2 §5.6.1): requiredExtensions holds only when absent (no extension
 * is supported), systemLanguage when absent or when it names English.  An
 * element for which they do not hold is treated as display none, and a
 * switch takes its first child for which they hold.  The arguments are the
 * attributes' values as UTF-8, NULL for an attribute the element does not
 * have.
 *
 * Returns 1 when they hold, 0 when not.  Never fails.
 */
int svg_conditions_hold(const char *required_extensions, const char *system_language);

#endif
