/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The measuring of SVG shapes for script: the path a shape element draws in
 * its user space, the lengths along it, the points at them and whether a
 * point is inside the shape or its stroke.
 */

#ifndef KEILAND_BROWSER_BIND_SVG_MEASURE_H
#define KEILAND_BROWSER_BIND_SVG_MEASURE_H

#include "bind/internal.h"
#include "vector/vec-flatten.h"
#include "vector/vec-path.h"

/*
 * Appends the path of a shape element in its user space, as it would be
 * drawn, to path, which is empty.  It stays empty when the element draws
 * nothing.
 */
int bind_svg_measure_path(struct vm_realm *realm, struct dom_element *element, struct vec_path *path);
/* Gives the path as lines, within the tolerance the lengths are measured with, in lines, which is empty. */
int bind_svg_measure_lines(const struct vec_path *path, struct vec_lines *lines);

/* Reads an optional DOMPointInit argument (0, 0 when there is none); interface and method name the function in a TypeError. */
int bind_svg_point_argument(struct vm_realm *realm, const char *interface, const char *method, const vm_value *args, unsigned count, double *x, double *y);

/* The members of SVGGeometryElement (svg-length.c has its interface). */
int bind_svg_path_length_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_svg_get_total_length(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_svg_get_point_at_length(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_svg_is_point_in_fill(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_svg_is_point_in_stroke(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

#endif
