/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The power where the backend does not offer it yet: FreeBSD.  The state
 * says the source is unknown and no action may be taken; an action answers
 * ENOTSUP, and so does a power strategy.
 */

#include "userland/desktop/wayland/backend/keiland-backend.h"

#include <errno.h>
#include <stddef.h>

/*
 * Copies the power's state: nothing known, no action.
 */
int
kl_backend_power_get_state(
	const struct kl_backend *backend,
	struct kl_backend_power_state *state)
{
	/* A state needs a backend and somewhere to put it. */
	if (backend == NULL || state == NULL)
		return EINVAL;

	/* Nothing is known and nothing may be asked. */
	state->source = KL_BACKEND_POWER_SOURCE_UNKNOWN;
	state->percent = -1;
	state->charging = 0U;
	state->actions = 0U;
	state->lid = -1;
	state->can_sleep = 0U;

	/* Succeeded: the state is filled. */
	return 0;
}

/*
 * Refuses every action.
 */
int
kl_backend_power_action(
	struct kl_backend *backend,
	unsigned action)
{
	/* An action needs a backend. */
	if (backend == NULL)
		return EINVAL;

	/* No action is offered here. */
	(void)action;
	return ENOTSUP;
}

/*
 * Copies what the last sleep came to: sleeps are not answered so here.
 */
int
kl_backend_power_outcome(
	const struct kl_backend *backend,
	struct kl_backend_power_outcome *outcome)
{
	/* An outcome needs a backend and somewhere to put it. */
	if (backend == NULL || outcome == NULL)
		return EINVAL;

	/* No sessiond answers a sleep here. */
	return ENOTSUP;
}

/*
 * Refuses to cancel a sleep: there is no sessiond to ask.
 */
int
kl_backend_power_cancel_sleep(
	struct kl_backend *backend)
{
	/* A cancel needs a backend. */
	if (backend == NULL)
		return EINVAL;

	/* No sessiond to ask. */
	return ENOTSUP;
}

/*
 * Has no power strategy to read.
 */
int
kl_backend_power_strategy_get(
	unsigned *strategy,
	uint32_t *generation)
{
	/* The answer needs somewhere to go. */
	if (strategy == NULL || generation == NULL)
		return EINVAL;

	/* No thermal strategy here. */
	return ENOTSUP;
}

/*
 * Has no power strategy to choose.
 */
int
kl_backend_power_strategy_set(
	unsigned strategy,
	uint32_t *generation)
{
	/* Nothing is chosen and nothing is kept. */
	(void)strategy;
	(void)generation;
	return ENOTSUP;
}
