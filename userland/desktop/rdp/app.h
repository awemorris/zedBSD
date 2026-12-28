/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Remote Desktop program's state shared by its windows: the window of the
 * saved connections and up to RDP_SESSIONS_MAX connection windows.
 */

#ifndef RDP_APP_H
#define RDP_APP_H

#include "store.h"

#include <keiland/keiland.h>

/* How many connections are open at once. */
#define RDP_SESSIONS_MAX	8U

struct rdp_session_window;
struct rdp_hosts_window;

/*
 * The program: its application, text and language, the folder of its files and
 * its windows.
 */
struct rdp_app {
	struct kl_app *app;
	struct kl_text text;
	struct kl_settings *settings;		/* The language's watch, or NULL. */
	char folder[RDP_STORE_PATH];		/* "" when there is none. */
	struct rdp_session_window *sessions[RDP_SESSIONS_MAX];
	struct rdp_hosts_window *hosts;		/* The window of the saved connections, or NULL. */
};

/*
 * Opens a connection window for target, taking a copy of its password (the
 * caller still erases its own).  Returns 0, EBUSY when all are in use, or an
 * errno value.
 */
int rdp_session_window_open(struct rdp_app *app, const struct rdp_host_entry *target);

/* Finds the connection window of a kl_window, or NULL. */
struct rdp_session_window *rdp_session_window_of(struct rdp_app *app, const struct kl_window *window);

/* Takes one input of a connection window; the window's record may be freed. */
void rdp_session_window_event(struct rdp_session_window *window, const struct kl_window_event *event);

/* Takes a session's post (RDP_APP_POST_*); a post of no window's session is dropped. */
void rdp_session_window_post(struct rdp_app *app, uint32_t code, const void *session);

/* Draws the connection windows that changed. */
void rdp_session_windows_draw(struct rdp_app *app);

/* Marks every connection window to be drawn again. */
void rdp_session_windows_mark(struct rdp_app *app);

/* Returns how many connection windows' records live, and in *open how many of their windows are open. */
unsigned rdp_session_windows_count(const struct rdp_app *app, unsigned *open);

/* Erases every password before the program ends without joining its sessions. */
void rdp_session_windows_abandon(struct rdp_app *app);

/*
 * Opens the window of the saved connections, or leaves the one already open.
 * Returns 0 or an errno value.
 */
int rdp_hosts_window_open(struct rdp_app *app);

/* Returns the window of the saved connections when window is it, else NULL. */
struct rdp_hosts_window *rdp_hosts_window_of(struct rdp_app *app, const struct kl_window *window);

/* Takes one input of the window of the saved connections. */
void rdp_hosts_window_event(struct rdp_hosts_window *window, const struct kl_window_event *event);

/* Draws that window when it changed and does what it was told; it may close. */
void rdp_hosts_window_draw(struct rdp_app *app);

/* Tells how long input may be waited for on that window's account (ms), or -1. */
int rdp_hosts_window_wait(const struct rdp_app *app);

/* Marks that window to be drawn again. */
void rdp_hosts_window_mark(struct rdp_app *app);

/* Erases its password before the program ends without closing its windows. */
void rdp_hosts_window_abandon(struct rdp_app *app);

/* Closes that window, erasing its password. */
void rdp_hosts_window_close(struct rdp_app *app);

#endif
