/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Declares the zedBSD userland service config interface.
 */

#ifndef KERN_SERVICE_CONFIG_H
#define KERN_SERVICE_CONFIG_H

#include <stddef.h>

#define KERN_INIT_SOCKET "/run/init.sock"

/*
 * The mark sessiond leaves once a desktop (a session or the login screen)
 * has taken the display.  init removes it at each boot and, in a boot that
 * shows the desktop first, waits for it before it starts the late services.
 */
#define KERN_INIT_DESKTOP_SHOWN "/run/desktop-shown"

/*
 * The mark that the login screen or a desktop is on the display now.
 * sessiond makes it when one takes the display and removes it when none is
 * left there, so a reader that finds the same file for a while knows that
 * the graphical login works.
 */
#define KERN_LOGIN_SHOWN "/run/login-shown"

/*
 * The leader and the user of the session that runs ("PID UID"), which
 * sessiond keeps while it does, so that a sessiond started after it can end
 * the session.  init removes it at each boot.
 */
#define KERN_SESSION_RUNNING "/run/session-running"

/*
 * The mark that this boot's automatic login has had its turn, whether or not
 * an account was logged in by itself.  sessiond makes it before the login, so
 * that a sessiond started again in the same boot shows the login screen.
 * init removes it at each boot.
 */
#define KERN_AUTOLOGIN_DONE "/run/autologin-done"

int assignment_get(const char *, const char *, char *, size_t);
int service_name_valid(const char *);

#endif
