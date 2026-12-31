/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The recording of one window (record-window.c): the window chosen on the
 * panel or being recorded, and its own picture -- the window's body with its
 * sub-surfaces, popups, sheets and the cursor over it, drawn again into an
 * image of its own, so that nothing of the windows over it is taken.
 * record-window.c alone holds the window's pointer; kwl_record_window_gone
 * lets go of it before its surface goes.
 */

#ifndef KWL_RECORD_WINDOW_H
#define KWL_RECORD_WINDOW_H

#include "kwl.h"
#include "draw-list.h"

#include <vulkan/vulkan.h>

#include <stdint.h>

/* The least side of a window's picture, in pixels. */
#define KWL_RECORD_WINDOW_LEAST	128U

/* The window chosen on the panel, or NULL to forget it. */
void kwl_record_window_keep(struct kwl_object *window);

/* The window chosen or recorded, or NULL. */
struct kwl_object *kwl_record_window_shown(void);

/* The window that may be chosen at a point of the desktop (a sheet's or a popup's window for them), or NULL. */
struct kwl_object *kwl_record_window_at(struct kwl_server *server, int32_t x, int32_t y);

/* Tells whether a surface is the kept window's: it, or a sub-surface, popup or sheet of it. */
int kwl_record_window_owns(struct kwl_object *surface);

/* Gives where a window's body is on the desktop and its size in units: 0, or ENOENT while it has no image. */
int kwl_record_window_rect(struct kwl_server *server, struct kwl_object *window, VkRect2D *rect);

/* Gives the size of a window's picture in pixels: 0, ERANGE when too small, E2BIG when too large, or ENOENT while it has no image. */
int kwl_record_window_ready(struct kwl_server *server, struct kwl_object *window, VkExtent2D *extent);

/* Makes the picture's image and pass for the kept window at its size now: 0 or an error. */
int kwl_record_window_open(struct kwl_server *server, struct kwl_object *window);

/*
 * A mark of what the window's picture would hold now (never 0): the same
 * while the picture would be the same, so that a frame drawn for something
 * else takes no new picture.
 */
uint64_t kwl_record_window_mark(struct kwl_server *server);

/*
 * Records the drawing of the window's picture, before the frame's own pass,
 * and gives the image, left in TRANSFER_SRC_OPTIMAL; VK_NULL_HANDLE when
 * nothing is to be taken.  A window larger than at the start, or on a display
 * of another scale, stops the recording; a smaller one is drawn at the top
 * left.
 */
VkImage kwl_record_window_draw(struct kwl_server *server, struct kwl_list *command);

/* Adds the recorded window's popups not in the list, so that the frame holds them and tells them it was shown. */
unsigned kwl_record_window_collect(struct kwl_server *server, struct kwl_object **surfaces, unsigned count, unsigned capacity);

/* Stops the recording when the surface unmapped or destroyed is the recorded window, and forgets the window. */
void kwl_record_window_gone(struct kwl_server *server, struct kwl_object *surface);

/* Releases the picture's image and pass; no frame of it is in flight. */
void kwl_record_window_close(struct kwl_server *server);

#endif
