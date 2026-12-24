/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Who may end the machine through sessiond (power-rules.c): the words a
 * POWER request may say and how init is asked for each, and the rule of a
 * session's request.  Nothing here reads a file, sends a signal or asks
 * init, so the host tests run it alone.
 */

#ifndef SESSIOND_POWER_RULES_H
#define SESSIOND_POWER_RULES_H

#include "../../base/service/zsv1-protocol.h"

#include <sys/types.h>

/*
 * How init (which stops sessiond among the rest) is asked to end the
 * machine one way: the command on its control socket, and the signal that
 * asks the same when the socket cannot be used.
 */
struct sessiond_power_way {
	enum zsv1_command command;
	int signal_number;
};

int sessiond_power_way(const char *what, struct sessiond_power_way *way);
int sessiond_power_decide(const char *what, uid_t uid, int in_wheel, struct sessiond_power_way *way);
int sessiond_power_wheel(int error, int in_wheel, int at_start);

#endif
