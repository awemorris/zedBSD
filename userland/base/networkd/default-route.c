/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements networkd's choice of the interface that carries the default
 * route (the rule is in default-route.h).
 */

#include "userland/base/networkd/default-route.h"

static int candidate_eligible(const struct networkd_route_candidate *candidate);
static int candidate_better(const struct networkd_route_candidate *candidate, const struct networkd_route_candidate *best);

/*
 * Chooses the candidate that carries the default route.
 *
 * The first of equal candidates in the array is kept, so that the same
 * state always gives the same answer.
 */
int
networkd_route_choose(
	const struct networkd_route_candidate *candidates,
	size_t count)
{
	const struct networkd_route_candidate *best;
	size_t best_index;
	size_t index;
	int eligible;
	int better;

	/* Nothing to choose from. */
	if (candidates == NULL)
		return -1;

	/* Keeps the best of the candidates that can carry the route. */
	best = NULL;
	best_index = 0U;
	for (index = 0U; index < count; index++) {
		eligible = candidate_eligible(&candidates[index]);
		if (!eligible)
			continue;

		/* The first eligible one is the best so far. */
		if (best == NULL) {
			best = &candidates[index];
			best_index = index;
			continue;
		}

		/* A later one replaces it only when it is strictly better. */
		better = candidate_better(&candidates[index], best);
		if (better) {
			best = &candidates[index];
			best_index = index;
		}
	}

	/* None can carry the default route. */
	if (best == NULL)
		return -1;

	/* Reports the chosen one. */
	return (int)best_index;
}

/* Tests whether a candidate can carry the default route at all. */
static int
candidate_eligible(
	const struct networkd_route_candidate *candidate)
{
	/* Without an address there is nothing to send from. */
	if (!candidate->has_address)
		return 0;

	/* Without a router there is nowhere to send to. */
	if (!candidate->has_gateway)
		return 0;

	/* A link that is down carries nothing. */
	if (candidate->link == NETWORKD_ROUTE_LINK_DOWN)
		return 0;

	/* Succeeded: it can carry the default route. */
	return 1;
}

/* Tests whether one eligible candidate is to be preferred to another. */
static int
candidate_better(
	const struct networkd_route_candidate *candidate,
	const struct networkd_route_candidate *best)
{
	/* A link that is up wins over one held through its grace. */
	if (candidate->link == NETWORKD_ROUTE_LINK_UP &&
	    best->link != NETWORKD_ROUTE_LINK_UP)
		return 1;
	if (candidate->link != NETWORKD_ROUTE_LINK_UP &&
	    best->link == NETWORKD_ROUTE_LINK_UP)
		return 0;

	/* A wired interface wins over Wi-Fi. */
	if (candidate->kind == NETWORKD_ROUTE_WIRED &&
	    best->kind != NETWORKD_ROUTE_WIRED)
		return 1;
	if (candidate->kind != NETWORKD_ROUTE_WIRED &&
	    best->kind == NETWORKD_ROUTE_WIRED)
		return 0;

	/* Between two of a kind the earlier lease wins. */
	if (candidate->lease_order < best->lease_order)
		return 1;

	/* Otherwise the one already chosen stays. */
	return 0;
}
