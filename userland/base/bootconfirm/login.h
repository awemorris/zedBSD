/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Whether this start has come as far as the login.
 *
 * A graphical start has when the mark of a screen on the display stays the
 * same for five seconds with the greeter service running the whole time.  A
 * console start has when a login or a session on the console is in the
 * accounting records.
 */

#ifndef BOOTCONFIRM_LOGIN_H
#define BOOTCONFIRM_LOGIN_H

#include <sys/types.h>
#include <time.h>

/*
 * The watch on one start's login.  It lasts as long as the program waits,
 * and remembers the graphical mark it last saw.
 */
struct confirm_login {
	/* Whether the start asked for the graphical login. */
	int graphical;

	/* Whether the members below describe a mark that was seen. */
	int seen;

	/* The mark: its file and the time it was made. */
	ino_t inode;
	struct timespec made;

	/* The greeter's process while the mark has stayed. */
	pid_t service;

	/* When the mark and the greeter were first seen as they are. */
	long long since_ms;

	/* Asks init whether the greeter is running; 1 and its process when it is. */
	int (*greeter)(pid_t *service);
};

void confirm_login_start(struct confirm_login *login, int graphical);
int confirm_login_reached(struct confirm_login *login, long long now_ms);

#endif
