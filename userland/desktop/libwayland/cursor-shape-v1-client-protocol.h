/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Declares the cursor shape protocol's objects and typed requests
 * (wp_cursor_shape_manager_v1 and wp_cursor_shape_device_v1, version 1).
 * A client names the cursor shape it wants for a pointer or a tablet tool
 * (default arrow, resize arrow, text I-beam, and so on) so the compositor
 * draws the shape itself.
 *
 * The header is private: it is not installed, and applications reach the
 * protocol through libkeiland (<keiland/keiland.h>) only.  libkeiland
 * includes it by its path in the tree.
 */

#ifndef KERN_CURSOR_SHAPE_V1_CLIENT_PROTOCOL_H
#define KERN_CURSOR_SHAPE_V1_CLIENT_PROTOCOL_H

#include <wayland/wayland-client-core.h>
#include <wayland/wayland-client-protocol.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The objects the protocol names; only libwayland knows what is in them. */
struct wl_pointer;
struct zwp_tablet_tool_v2;
struct wp_cursor_shape_manager_v1;
struct wp_cursor_shape_device_v1;

/* The two interfaces' descriptions (cursor-shape-protocol.c). */
extern const struct wl_interface wp_cursor_shape_manager_v1_interface;
extern const struct wl_interface wp_cursor_shape_device_v1_interface;

/* wp_cursor_shape_manager_v1: the global that creates cursor shape devices. */
#define WP_CURSOR_SHAPE_MANAGER_V1_DESTROY 0U
#define WP_CURSOR_SHAPE_MANAGER_V1_GET_POINTER 1U
#define WP_CURSOR_SHAPE_MANAGER_V1_GET_TABLET_TOOL_V2 2U
void wp_cursor_shape_manager_v1_destroy(struct wp_cursor_shape_manager_v1 *wp_cursor_shape_manager_v1);
struct wp_cursor_shape_device_v1 *wp_cursor_shape_manager_v1_get_pointer(struct wp_cursor_shape_manager_v1 *wp_cursor_shape_manager_v1, struct wl_pointer *pointer);
struct wp_cursor_shape_device_v1 *wp_cursor_shape_manager_v1_get_tablet_tool_v2(struct wp_cursor_shape_manager_v1 *wp_cursor_shape_manager_v1, struct zwp_tablet_tool_v2 *tablet_tool);

/* wp_cursor_shape_device_v1: sets a named cursor shape for its pointer or tablet tool. */
#define WP_CURSOR_SHAPE_DEVICE_V1_ERROR_INVALID_SHAPE 1U
#define WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT 1U
#define WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_CONTEXT_MENU 2U
#define WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_HELP 3U
#define WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_POINTER 4U
#define WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_PROGRESS 5U
#define WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_WAIT 6U
#define WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_CELL 7U
#define WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_CROSSHAIR 8U
#define WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_TEXT 9U
#define WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_VERTICAL_TEXT 10U
#define WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_ALIAS 11U
#define WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_COPY 12U
#define WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_MOVE 13U
#define WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NO_DROP 14U
#define WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NOT_ALLOWED 15U
#define WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_GRAB 16U
#define WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_GRABBING 17U
#define WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_E_RESIZE 18U
#define WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_N_RESIZE 19U
#define WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NE_RESIZE 20U
#define WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NW_RESIZE 21U
#define WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_S_RESIZE 22U
#define WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_SE_RESIZE 23U
#define WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_SW_RESIZE 24U
#define WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_W_RESIZE 25U
#define WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_EW_RESIZE 26U
#define WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NS_RESIZE 27U
#define WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NESW_RESIZE 28U
#define WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NWSE_RESIZE 29U
#define WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_COL_RESIZE 30U
#define WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_ROW_RESIZE 31U
#define WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_ALL_SCROLL 32U
#define WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_ZOOM_IN 33U
#define WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_ZOOM_OUT 34U
#define WP_CURSOR_SHAPE_DEVICE_V1_DESTROY 0U
#define WP_CURSOR_SHAPE_DEVICE_V1_SET_SHAPE 1U
void wp_cursor_shape_device_v1_destroy(struct wp_cursor_shape_device_v1 *wp_cursor_shape_device_v1);
void wp_cursor_shape_device_v1_set_shape(struct wp_cursor_shape_device_v1 *wp_cursor_shape_device_v1, uint32_t serial, uint32_t shape);

#ifdef __cplusplus
}
#endif

#endif
