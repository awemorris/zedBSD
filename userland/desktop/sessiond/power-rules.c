/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rules of POWER (power-rules.h says what they are).
 *
 * The login screen may power off and restart (no one is logged in on the
 * console then).  A session's request comes only from the console's
 * session (its socket is the session's alone), and only root or a member
 * of wheel may end the machine, whether or not other users are logged in.
 */

#include "power-rules.h"

#include <errno.h>
#include <signal.h>
#include <string.h>

/*
 * Gives how init is asked for a POWER word ("poweroff" or "reboot").
 * Returns 0, or EINVAL for any other word.
 */
int
sessiond_power_way(
	const char *what,
	struct sessiond_power_way *way)
{
	int differs;

	/* Power off: init takes SIGUSR1 as the request to turn the power off. */
	differs = strcmp(what, "poweroff");
	if (differs == 0) {
		way->command = ZSV1_COMMAND_POWEROFF;
		way->signal_number = SIGUSR1;
		return 0;
	}

	/* Restart: init takes SIGINT as the request to restart. */
	differs = strcmp(what, "reboot");
	if (differs == 0) {
		way->command = ZSV1_COMMAND_REBOOT;
		way->signal_number = SIGINT;
		return 0;
	}

	/* Nothing else. */
	return EINVAL;
}

/*
 * Decides a session's POWER request: the word (EINVAL for another), and
 * the right (EPERM when the session's user is neither root nor a member of
 * wheel).  Returns 0 with how init is to be asked.
 */
int
sessiond_power_decide(
	const char *what,
	uid_t uid,
	int in_wheel,
	struct sessiond_power_way *way)
{
	int error;

	/* One of the two words. */
	error = sessiond_power_way(what, way);
	if (error != 0)
		return error;

	/* Only root or a member of wheel. */
	if (uid != 0 && !in_wheel)
		return EPERM;

	/* Succeeded: the request may be carried out. */
	return 0;
}
