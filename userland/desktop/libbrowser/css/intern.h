/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The shared, unchanging values of computed styles that are large and
 * mostly absent (a grid template's tracks, filter lists, box shadows and basic shapes): a style points at one, and
 * equal values are one value (the same pointer), so that copying a style
 * copies the pointer and comparing two styles' bytes still tells whether
 * they are equal.  NULL is the empty value.
 *
 * A table belongs to one style engine and is used on the thread that holds
 * the engine (the script thread, or the style thread while it is lent).  A
 * value lives until a sweep finds no owner of it: the owners are the styles
 * the engine keeps; a layout box keeps a copy of its own (layout_box_own_tracks).
 */

#ifndef KEILAND_BROWSER_CSS_INTERN_H
#define KEILAND_BROWSER_CSS_INTERN_H

#include "css/css.h"

#include <stddef.h>

struct css_intern;

/* The initial value of grid-auto-columns and grid-auto-rows (one auto track): static, in no table, never freed. */
extern const struct css_track css_intern_auto_track;

int css_intern_create(struct css_intern **table);
void css_intern_destroy(struct css_intern *table);

/*
 * Finds or adds the value of count tracks (copied: the caller's array is
 * not kept) and gives the first of its tracks.  count 0 gives NULL; one
 * track equal to css_intern_auto_track gives css_intern_auto_track.
 * Equality is byte equality of the tracks, which the caller zeroes before
 * it fills them (no padding left unset).  Returns 0, or ENOMEM (*items is
 * then NULL and the caller keeps its style as it was).
 */
int css_intern_tracks(struct css_intern *table, const struct css_track *tracks, int count, const struct css_track **items);

/*
 * Finds or adds the value of count filter functions (copied) and gives the
 * first of them; count 0 gives NULL.  Equality is the kind of value and byte
 * equality, as for tracks (the caller zeroes the functions before it fills
 * them).  Returns 0, or ENOMEM (*items is then NULL and the caller keeps its
 * style as it was).
 */
int css_intern_filters(struct css_intern *table, const struct css_filter *filters, int count, const struct css_filter **items);

/* Finds or adds the value of count transform functions, as css_intern_filters does. */
int css_intern_transforms(struct css_intern *table, const struct css_transform_op *ops, int count, const struct css_transform_op **items);

/* Finds or adds the value of count box shadows, as css_intern_filters does. */
int css_intern_shadows(struct css_intern *table, const struct css_shadow *shadows, int count, const struct css_shadow **items);

/* Finds or adds the value of the lists of a background's layers (one value), as css_intern_filters does. */
int css_intern_backgrounds(struct css_intern *table, const struct css_background_more *more, const struct css_background_more **kept);

/* Finds or adds one computed offset-path descriptor (zeroed before filling), as css_intern_backgrounds does. */
int css_intern_offset_path(struct css_intern *table, const struct css_offset_path *path, const struct css_offset_path **kept);

/* Finds or adds a NUL-terminated path() data string of length bytes (excluding NUL). */
int css_intern_offset_data(struct css_intern *table, const char *data, size_t length, const char **kept);

/* Finds or adds the lists of a mask's layers (their images stay the caller's pointers). */
int css_intern_mask_layers(struct css_intern *table, const struct css_mask_more *more, const struct css_mask_more **kept);

/* Finds or adds the line names of a template's tracks. */
int css_intern_name_lines(struct css_intern *table, const struct css_name_lines *names, const struct css_name_lines **kept);

/*
 * Finds or adds a basic shape (zeroed before it is filled): its points, commands and path() text first, then the shape that
 * points at the table's copies of them.  Returns 0, or ENOMEM (*kept is then NULL).
 */
int css_intern_shape(struct css_intern *table, const struct css_shape *shape, const struct css_shape **kept);

/* Finds or adds a whole border image (its image, gradient and image-set stay the caller's pointers). */
int css_intern_border_image(struct css_intern *table, const struct css_border_image *image, const struct css_border_image **kept);

/* The sweep: every value starts unmarked, the owners mark theirs, and the unmarked are freed (returns how many). */
void css_intern_mark_begin(struct css_intern *table);
void css_intern_mark_style(struct css_intern *table, const struct css_style *style);
size_t css_intern_sweep(struct css_intern *table);

/* Whether a sweep is due (the table grew by max(1024, the live values / 2) since the last). */
int css_intern_sweep_due(const struct css_intern *table);

/* The number of values (intern.entries.count counts them for the whole process). */
size_t css_intern_count(const struct css_intern *table);

#endif
