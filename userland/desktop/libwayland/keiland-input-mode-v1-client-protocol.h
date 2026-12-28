/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Declares the compositor's input mode protocol (kl_input_mode_manager_v1
 * and kl_input_mode_v1, version 1): an application hears what the keys type
 * in one of its text inputs now, the characters themselves, kana, or
 * another language an input method composes, so that it can show it (the
 * shape of the caret).
 *
 * The header is private: it is not installed, and applications reach the
 * protocol through libkeiland (<keiland/keiland.h>) only.  libkeiland includes it
 * by its path in the tree.
 */

#ifndef KERN_KEILAND_INPUT_MODE_V1_CLIENT_PROTOCOL_H
#define KERN_KEILAND_INPUT_MODE_V1_CLIENT_PROTOCOL_H

#include <wayland/wayland-client-core.h>
#include <wayland/wayland-client-protocol.h>
#include <wayland/text-input-unstable-v3-client-protocol.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The objects the protocol names; only libwayland knows what is in them. */
struct kl_input_mode_manager_v1;
struct kl_input_mode_v1;

/* The two interfaces' descriptions (input-mode-protocol.c). */
extern const struct wl_interface kl_input_mode_manager_v1_interface;
extern const struct wl_interface kl_input_mode_v1_interface;

/* kl_input_mode_manager_v1: the global that gives a text input its mode. */
#define KL_INPUT_MODE_MANAGER_V1_DESTROY 0U
#define KL_INPUT_MODE_MANAGER_V1_GET_MODE 1U
void kl_input_mode_manager_v1_destroy(struct kl_input_mode_manager_v1 *object);
struct kl_input_mode_v1 *kl_input_mode_manager_v1_get_mode(struct kl_input_mode_manager_v1 *object, struct zwp_text_input_v3 *text_input);

/*
 * kl_input_mode_v1: what the keys type in the text input, sent when the object
 * is made and then each time it changes.  A value not listed here is to be
 * taken as DIRECT.
 */
#define KL_INPUT_MODE_V1_MODE_DIRECT 0U
#define KL_INPUT_MODE_V1_MODE_KANA 1U
#define KL_INPUT_MODE_V1_MODE_COMPOSE 2U
struct kl_input_mode_v1_listener {
	void (*mode)(void *data, struct kl_input_mode_v1 *object, uint32_t mode);
};
int kl_input_mode_v1_add_listener(struct kl_input_mode_v1 *object, const struct kl_input_mode_v1_listener *listener, void *data);
#define KL_INPUT_MODE_V1_DESTROY 0U
void kl_input_mode_v1_destroy(struct kl_input_mode_v1 *object);

#ifdef __cplusplus
}
#endif

#endif
