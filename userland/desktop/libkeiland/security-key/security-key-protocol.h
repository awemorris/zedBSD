/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The interfaces of the system's security keys as libwayland marshals them
 * (security-key-protocol.c; kl-security-key-protocol.h has the opcodes).
 * They stay inside the library (exports.map).
 */

#ifndef KEILAND_SECURITY_KEY_PROTOCOL_H
#define KEILAND_SECURITY_KEY_PROTOCOL_H

#include <wayland-client.h>

extern const struct wl_interface kl_security_key_manager_v1_interface;
extern const struct wl_interface kl_security_key_request_v1_interface;

#endif
