/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Describes and marshals the cursor shape protocol
 * (wp_cursor_shape_manager_v1 and wp_cursor_shape_device_v1, version 1).
 * A client names the cursor shape for a pointer or tablet tool, and the
 * compositor draws the shape itself.
 */

#include "internal.h"

#include <wayland/tablet-unstable-v2-client-protocol.h>
#include "userland/desktop/libwayland/cursor-shape-v1-client-protocol.h"

/* The argument types of every message whose arguments name no interface (at most 2). */
static const struct wl_interface *cursor_shape_plain_types[] = {
	NULL,
	NULL,
};

/* The requests of wp_cursor_shape_device_v1, in wire opcode order. */
static const struct wl_message cursor_shape_device_requests[] = {
	{ "destroy", "", NULL },
	{ "set_shape", "uu", cursor_shape_plain_types },
};

/* The immutable wp_cursor_shape_device_v1 description. */
const struct wl_interface wp_cursor_shape_device_v1_interface = {
	"wp_cursor_shape_device_v1", 1, 2, cursor_shape_device_requests,
	0, NULL
};

/* The arguments of wp_cursor_shape_manager_v1.get_pointer: the new device, and the pointer. */
static const struct wl_interface *cursor_shape_manager_pointer_types[] = {
	&wp_cursor_shape_device_v1_interface,
	&wl_pointer_interface,
};

/* The arguments of wp_cursor_shape_manager_v1.get_tablet_tool_v2: the new device, and the tablet tool. */
static const struct wl_interface *cursor_shape_manager_tablet_types[] = {
	&wp_cursor_shape_device_v1_interface,
	&zwp_tablet_tool_v2_interface,
};

/* The requests of wp_cursor_shape_manager_v1, in wire opcode order. */
static const struct wl_message cursor_shape_manager_requests[] = {
	{ "destroy", "", NULL },
	{ "get_pointer", "no", cursor_shape_manager_pointer_types },
	{ "get_tablet_tool_v2", "no", cursor_shape_manager_tablet_types },
};

/* The immutable wp_cursor_shape_manager_v1 description. */
const struct wl_interface wp_cursor_shape_manager_v1_interface = {
	"wp_cursor_shape_manager_v1", 1, 3, cursor_shape_manager_requests,
	0, NULL
};

/*
 * Sends wp_cursor_shape_manager_v1.destroy: the devices it gave stay good.
 */
void
wp_cursor_shape_manager_v1_destroy(
	struct wp_cursor_shape_manager_v1 *object)
{
	/* Queues the destructor and retires the proxy. */
	wl_proxy_marshal_array_flags((struct wl_proxy *)object, WP_CURSOR_SHAPE_MANAGER_V1_DESTROY, NULL, 0U, WL_MARSHAL_FLAG_DESTROY, NULL);
}

/*
 * Sends wp_cursor_shape_manager_v1.get_pointer and returns the pointer's
 * new cursor shape device.
 */
struct wp_cursor_shape_device_v1 *
wp_cursor_shape_manager_v1_get_pointer(
	struct wp_cursor_shape_manager_v1 *object,
	struct wl_pointer *pointer)
{
	union wl_argument arguments[2];
	struct wl_proxy *created;
	uint32_t version;

	/* The new device's identity, then the pointer it controls. */
	arguments[0].n = 0;
	arguments[1].o = (struct wl_object *)pointer;

	/* The new device speaks the version the manager was bound with. */
	version = wl_proxy_get_version((struct wl_proxy *)object);

	/* Queues the request together with the new proxy. */
	created = wl_proxy_marshal_array_flags((struct wl_proxy *)object, WP_CURSOR_SHAPE_MANAGER_V1_GET_POINTER, &wp_cursor_shape_device_v1_interface, version, 0U, arguments);
	if (created == NULL)
		return NULL;

	/* Succeeded: the caller owns the new device. */
	return (struct wp_cursor_shape_device_v1 *)created;
}

/*
 * Sends wp_cursor_shape_manager_v1.get_tablet_tool_v2 and returns the
 * tablet tool's new cursor shape device.
 */
struct wp_cursor_shape_device_v1 *
wp_cursor_shape_manager_v1_get_tablet_tool_v2(
	struct wp_cursor_shape_manager_v1 *object,
	struct zwp_tablet_tool_v2 *tablet_tool)
{
	union wl_argument arguments[2];
	struct wl_proxy *created;
	uint32_t version;

	/* The new device's identity, then the tablet tool it controls. */
	arguments[0].n = 0;
	arguments[1].o = (struct wl_object *)tablet_tool;

	/* The new device speaks the version the manager was bound with. */
	version = wl_proxy_get_version((struct wl_proxy *)object);

	/* Queues the request together with the new proxy. */
	created = wl_proxy_marshal_array_flags((struct wl_proxy *)object, WP_CURSOR_SHAPE_MANAGER_V1_GET_TABLET_TOOL_V2, &wp_cursor_shape_device_v1_interface, version, 0U, arguments);
	if (created == NULL)
		return NULL;

	/* Succeeded: the caller owns the new device. */
	return (struct wp_cursor_shape_device_v1 *)created;
}

/*
 * Sends wp_cursor_shape_device_v1.destroy and retires the device proxy.
 */
void
wp_cursor_shape_device_v1_destroy(
	struct wp_cursor_shape_device_v1 *object)
{
	/* Queues the destructor and retires the proxy. */
	wl_proxy_marshal_array_flags((struct wl_proxy *)object, WP_CURSOR_SHAPE_DEVICE_V1_DESTROY, NULL, 0U, WL_MARSHAL_FLAG_DESTROY, NULL);
}

/*
 * Sends wp_cursor_shape_device_v1.set_shape for the given enter serial.
 */
void
wp_cursor_shape_device_v1_set_shape(
	struct wp_cursor_shape_device_v1 *object,
	uint32_t serial,
	uint32_t shape)
{
	union wl_argument arguments[2];

	/* The enter serial and the requested cursor shape. */
	arguments[0].u = serial;
	arguments[1].u = shape;
	wl_proxy_marshal_array_flags((struct wl_proxy *)object, WP_CURSOR_SHAPE_DEVICE_V1_SET_SHAPE, NULL, 0U, 0U, arguments);
}
