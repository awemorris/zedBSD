/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Declares the compositor's appearance protocol (kl_theme_v1, version 3):
 * the desktop's appearance, light or dark, (version 2) the accent the user
 * chose and (version 3) the theme's colours, told when the global is bound
 * and whenever they change.
 *
 * The header is private: it is not installed, and applications reach the
 * protocol through libkeiland (<keiland/keiland.h>) only.  libkeiland includes it
 * by its path in the tree.
 */

#ifndef KERN_KEILAND_THEME_V1_CLIENT_PROTOCOL_H
#define KERN_KEILAND_THEME_V1_CLIENT_PROTOCOL_H

#include <wayland/wayland-client-core.h>
#include <wayland/wayland-client-protocol.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The object the protocol names; only libwayland knows what is in it. */
struct kl_theme_v1;

/* The interface's description (theme-protocol.c). */
extern const struct wl_interface kl_theme_v1_interface;

/*
 * kl_theme_v1: the global.  appearance is 0 for light and 1 for dark
 * (a value a client does not know is taken as light); accent (version 2)
 * is the index of the accent, 0 blue to 7 graphite (one a client does
 * not know is taken as blue), told after the appearance.
 *
 * Version 3 tells the theme's colours after them, each with color: the role
 * (KL_THEME_V1_COLOR_*; one a client does not know is passed over) and the
 * colour as 0xAARRGGBB, not premultiplied.  done, also of version 3, ends
 * the telling: the appearance, the accent and the colours told since the
 * last done take effect together at it, and not before.  A role not told
 * since the last done has the client's own colour of the appearance.  An
 * object of version 1 or 2 is told neither, and each event takes effect as
 * it comes.
 */
#define KL_THEME_V1_APPEARANCE_LIGHT 0U
#define KL_THEME_V1_APPEARANCE_DARK 1U
#define KL_THEME_V1_COLOR_GROUND 0U
#define KL_THEME_V1_COLOR_CARD 1U
#define KL_THEME_V1_COLOR_EDGE 2U
#define KL_THEME_V1_COLOR_TEXT 3U
#define KL_THEME_V1_COLOR_TEXT_SECONDARY 4U
struct kl_theme_v1_listener {
	void (*appearance)(void *data, struct kl_theme_v1 *object, uint32_t appearance);
	void (*accent)(void *data, struct kl_theme_v1 *object, uint32_t accent);
	void (*color)(void *data, struct kl_theme_v1 *object, uint32_t role, uint32_t argb);
	void (*done)(void *data, struct kl_theme_v1 *object);
};
int kl_theme_v1_add_listener(struct kl_theme_v1 *object, const struct kl_theme_v1_listener *listener, void *data);
#define KL_THEME_V1_DESTROY 0U
void kl_theme_v1_destroy(struct kl_theme_v1 *object);

#ifdef __cplusplus
}
#endif

#endif
