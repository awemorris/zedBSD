/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x driver's publication thread logic.
 *
 * Declared in mt792x-publish.h.
 */

#include <stddef.h>
#include <stdint.h>

#include "mt792x-publish.h"

/*
 * Waits for the root file system, then publishes the claimed adapters.
 *
 * The root is looked at once before each sleep and once after the last, so
 * a root that arrives during the final step is still seen.
 */
void
drv_mt792x_publish_run(
	const struct mt792x_publish_ops *ops,
	void *context)
{
	unsigned waited;
	void *adapter;

	/* Does nothing without the hooks it needs. */
	if (ops == NULL)
		return;
	if (ops->root_ready == NULL || ops->sleep_ms == NULL)
		return;
	if (ops->claim == NULL || ops->publish == NULL || ops->release == NULL)
		return;

	/* Waits in short steps until the root file system is mounted. */
	waited = 0U;
	while (ops->root_ready(context) == 0) {
		/* The bound is spent without a root. */
		if (waited >= MT792X_PUBLISH_ROOT_WAIT_MS) {
			if (ops->gave_up != NULL)
				ops->gave_up(context);
			return;
		}

		/* Sleeps one step. */
		ops->sleep_ms(context, MT792X_PUBLISH_ROOT_POLL_MS);
		waited += MT792X_PUBLISH_ROOT_POLL_MS;
	}

	/* Publishes each adapter that can be taken, one at a time. */
	for (;;) {
		adapter = ops->claim(context);
		if (adapter == NULL)
			break;

		ops->publish(context, adapter);
		ops->release(context, adapter);
	}
}

/* Takes an adapter for publication once, unless it is busy or being detached. */
int
drv_mt792x_publish_claim(
	struct mt792x_publish_state *state,
	uint8_t detaching)
{
	/* Takes nothing without a state. */
	if (state == NULL)
		return 0;

	/* A detach in progress wins. */
	if (detaching != 0U)
		return 0;

	/* Another publication has the adapter. */
	if (state->publishing != 0U)
		return 0;

	/* An adapter is tried once, so a failure is not repeated. */
	if (state->tried != 0U)
		return 0;

	/* Succeeded: the adapter is the thread's. */
	state->publishing = 1U;
	state->tried = 1U;
	return 1;
}

/* Gives a claim back. */
void
drv_mt792x_publish_release(
	struct mt792x_publish_state *state)
{
	/* Nothing to give back without a state. */
	if (state == NULL)
		return;

	/* The adapter is free; it stays tried. */
	state->publishing = 0U;
}

/* Tells whether a publication is under way. */
int
drv_mt792x_publish_busy(
	const struct mt792x_publish_state *state)
{
	/* No state means no publication. */
	if (state == NULL)
		return 0;

	/* Reports a publication under way. */
	if (state->publishing != 0U)
		return 1;

	return 0;
}
