/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The input mode: the wrapper of the compositor's kl_input_mode_manager_v1
 * protocol.  A window hears what the keys type in its text input now (the
 * characters themselves, kana, or another language an input method
 * composes), so that its widgets can show it in the shape of the caret.
 * With a compositor that does not have the protocol nothing is made
 * (ENOTSUP) and the mode stays direct.
 */

#include <keiland/keiland.h>

#include "ui/internal.h"

#include <wayland-client.h>
#include "userland/desktop/libwayland/keiland-input-mode-v1-client-protocol.h"

#include <errno.h>
#include <stdlib.h>

/* The version of the protocol this library speaks. */
#define INPUT_MODE_VERSION	1U

/*
 * One text input's mode: its kl_input_mode_v1, and the callback and its
 * data.  Made with the window's text input and destroyed just before it.
 */
struct kl_input_mode {
	struct kl_input_mode_v1 *proxy;
	kl_input_mode_fn callback;
	void *data;
};

static struct kl_input_mode_manager_v1 *input_mode_bind(struct wl_display *display);
static void input_mode_event(void *data, struct kl_input_mode_v1 *object, uint32_t mode);

/* The mode's callback. */
static const struct kl_input_mode_v1_listener input_mode_listener = {
	input_mode_event
};

/*
 * Asks what the keys type in a text input: callback hears the value once
 * and then each change on the application's default queue.  Returns NULL
 * with errno set: ENOTSUP for a compositor without the protocol, EINVAL,
 * ENOMEM.
 */
struct kl_input_mode *
kl_input_mode_create(
	struct wl_display *display,
	struct zwp_text_input_v3 *text_input,
	kl_input_mode_fn callback,
	void *data)
{
	struct kl_input_mode_manager_v1 *manager;
	struct kl_input_mode *mode;
	int error;

	/* A text input and a callback. */
	if (display == NULL ||
	    text_input == NULL ||
	    callback == NULL) {
		errno = EINVAL;
		return NULL;
	}

	/* The compositor's manager, bound for this text input. */
	manager = input_mode_bind(display);
	if (manager == NULL)
		return NULL;

	/* The record. */
	mode = calloc(1, sizeof(*mode));
	if (mode == NULL) {
		kl_input_mode_manager_v1_destroy(manager);
		errno = ENOMEM;
		return NULL;
	}

	/* What the events are given to. */
	mode->callback = callback;
	mode->data = data;

	/* The protocol object; the binding is not needed after it. */
	mode->proxy = kl_input_mode_manager_v1_get_mode(manager, text_input);
	kl_input_mode_manager_v1_destroy(manager);
	if (mode->proxy == NULL) {
		free(mode);
		errno = ENOMEM;
		return NULL;
	}

	/* Its events come to the callback. */
	error = kl_input_mode_v1_add_listener(mode->proxy, &input_mode_listener, mode);
	if (error != 0) {
		kl_input_mode_v1_destroy(mode->proxy);
		free(mode);
		errno = ENOMEM;
		return NULL;
	}

	/* Succeeded: the text input's mode is heard. */
	return mode;
}

/*
 * Stops hearing the mode: the protocol object and the record go.
 */
void
kl_input_mode_destroy(
	struct kl_input_mode *mode)
{
	/* No mode, nothing to destroy. */
	if (mode == NULL)
		return;

	/* The protocol object, then the record. */
	kl_input_mode_v1_destroy(mode->proxy);
	free(mode);
}

/* Passes a mode event to the callback. */
static void
input_mode_event(
	void *data,
	struct kl_input_mode_v1 *object,
	uint32_t mode)
{
	struct kl_input_mode *heard;

	/* The record the listener was given. */
	(void)object;
	heard = data;

	/* The callback. */
	heard->callback(heard->data, mode);
}

/* Binds the compositor's input mode manager: from an application's registry, or found by a search of the library's own. */
static struct kl_input_mode_manager_v1 *
input_mode_bind(
	struct wl_display *display)
{
	struct kl_input_mode_manager_v1 *manager;
	struct keiui_global_search search;
	int error;

	/* The manager's global. */
	error = keiui_global_find(&search, display, "kl_input_mode_manager_v1");
	if (error != 0) {
		keiui_global_end(&search);
		errno = error;
		return NULL;
	}

	/* The manager, bound when announced; the search ends. */
	manager = keiui_global_bind(&search, &kl_input_mode_manager_v1_interface, INPUT_MODE_VERSION);
	keiui_global_end(&search);

	/* A compositor without the protocol. */
	if (search.name == 0U) {
		errno = ENOTSUP;
		return NULL;
	}

	/* The binding could not be made. */
	if (manager == NULL) {
		errno = ENOMEM;
		return NULL;
	}

	/* Succeeded: the manager. */
	return manager;
}
