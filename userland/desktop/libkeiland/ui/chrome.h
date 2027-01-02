/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The title bar a library window draws for itself.  A plain Wayland
 * compositor may give a window no frame at all; there the layer for it puts
 * a bar of its own above the window's surface.  window.c, app.c and
 * text-input.c call these functions, and the build picks who answers them:
 * chrome-none.c for zedBSD and for Keiland's Linux and FreeBSD builds, whose
 * compositor draws the title bar (nothing is done there), and
 * apps/libkeiland/linux/chrome.c for the layer of a plain compositor.  All of
 * them run on the window's thread.
 */

#ifndef KEIUI_CHROME_H
#define KEIUI_CHROME_H

#include <stdint.h>

struct keiui_chrome;
struct kl_window;
struct kl_window_event;
struct wl_array;
struct wl_seat;
struct wl_surface;

/* Makes the window's bar once it has its toplevel, before its first commit. */
void keiui_chrome_open(struct kl_window *window, const char *title);

/* Gives the bar's objects back, before the toplevel goes. */
void keiui_chrome_close(struct kl_window *window);

/* Keeps the window's new title. */
void keiui_chrome_title(struct kl_window *window, const char *title);

/* Makes of the size a toplevel's configure gave the size of what is under the bar; a 0 may be filled in. */
void keiui_chrome_content(struct kl_window *window, int32_t *width, int32_t *height);

/* Reads the states of the configure whose size was just taken, and draws the bar for them. */
void keiui_chrome_configure(struct kl_window *window, const struct wl_array *states);

/* Tells the compositor the window's geometry with the bar, before an acknowledgement or a frame. */
void keiui_chrome_geometry(struct kl_window *window);

/* Hears whether the compositor frames the window (xdg-decoration's mode). */
void keiui_chrome_decoration(struct kl_window *window, uint32_t mode);

/* Hears which input devices the seat has. */
void keiui_chrome_seat(struct kl_window *window, struct wl_seat *seat, uint32_t capabilities);

/* Reports whether a surface the keys or the text input came to is the window's bar. */
int keiui_chrome_owns(struct kl_window *window, const struct wl_surface *surface);

/* Takes an input the program is about to get when it is the bar's; 1 when taken. */
int keiui_chrome_take(struct kl_window *window, const struct kl_window_event *event);

/* Draws the bar again when what it shows changed; before each wait for events. */
void keiui_chrome_update(struct kl_window *window);

/* Reports whether the bar holds the text input, so that the program's requests are kept (window->text_kept) and not sent. */
int keiui_chrome_held(struct kl_window *window);

#endif
