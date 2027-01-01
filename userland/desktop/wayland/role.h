/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The compositor's role, decided once from the options (role.c, WS110):
 * a user's desktop (the default, and --session, which says the same), a
 * finite test run (--testing, with --timeout and --max-frames), or the
 * login screen (--greeter).  It knows nothing of the server: main.c hands
 * it what the options asked for and applies what it decides, so the host
 * tests run it alone.  The same is done for the look (glass, solid or plain)
 * the options ask for.
 */

#ifndef KWL_ROLE_H
#define KWL_ROLE_H

#include <stdint.h>

/* The roles. */
#define KWL_ROLE_NORMAL		0U
#define KWL_ROLE_TESTING	1U
#define KWL_ROLE_GREETER	2U

/* How long a test run lasts when --timeout does not say. */
#define KWL_ROLE_TESTING_TIMEOUT_MS	150000U

/*
 * What the options asked for: a flag for each option that bears on the
 * role (given or not), and the --timeout value in milliseconds.
 */
struct kwl_role_request {
	unsigned testing;
	unsigned session;
	unsigned greeter;
	unsigned control_fd;
	unsigned locked;
	unsigned lock_idle;
	unsigned timeout;
	unsigned max_frames;
	uint64_t timeout_ms;
};

/*
 * What was decided: the role, the deadline (UINT64_MAX for none), and for
 * a refusal the sentence that says why.
 */
struct kwl_role {
	unsigned role;
	uint64_t timeout_ms;
	const char *refusal;
};

/*
 * What the options asked for about the look: a flag for each option that
 * bears on it (given or not); --single is here too, as the plain look has
 * no docked mode.
 */
struct kwl_look_request {
	unsigned glass;
	unsigned simple;
	unsigned solid;
	unsigned plain;
	unsigned session;
	unsigned greeter;
	unsigned single;
};

/*
 * The look that was decided: the glass look or the plain one, whether the
 * glass look is drawn solid, whether the user's setting is left out of it,
 * whether one window at a time is shown, always docked (single), and for a refusal the sentence that says why.
 */
struct kwl_look {
	unsigned glass;
	unsigned solid;
	unsigned fixed;
	unsigned single;
	const char *refusal;
};

int kwl_role_resolve(const struct kwl_role_request *request, struct kwl_role *role);
int kwl_look_resolve(const struct kwl_look_request *request, struct kwl_look *look);
const char *kwl_role_name(unsigned role);

#endif
