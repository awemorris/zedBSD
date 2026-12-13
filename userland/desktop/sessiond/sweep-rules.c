/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The wait of a session's sweep (sweep-rules.h says what it is).
 *
 * The processes are asked to end with SIGTERM, and the sweep goes on as
 * soon as none is left; the next session or the greeter then takes the
 * screen in a fraction of a second.  Processes that are still there after
 * SESSIOND_SWEEP_LIMIT_MS are made to go with SIGKILL.
 */

#include "sweep-rules.h"

#include <signal.h>
#include <stddef.h>

/*
 * Asks the user's processes to end, waits until none is left or the limit
 * has passed, and kills what is still there.
 */
void
sessiond_sweep_run(
	const struct sessiond_sweep_ops *ops,
	void *context)
{
	long long start;
	long long elapsed;
	int left;

	/* Asks them to end. */
	start = ops->now(context);
	ops->send(context, SIGTERM);

	/* Looks again every step, until none is left or the limit has passed. */
	for (;;) {
		left = ops->remains(context);
		if (!left)
			return;
		elapsed = ops->now(context) - start;
		if (elapsed >= SESSIOND_SWEEP_LIMIT_MS)
			break;
		ops->pause(context, SESSIOND_SWEEP_STEP_MS);
	}

	/* Makes the rest go. */
	ops->send(context, SIGKILL);
}
