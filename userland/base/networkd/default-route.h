/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Declares networkd's choice of the interface that carries the default
 * route and the resolver.
 *
 * Every interface that holds a lease with a router is a candidate.  The
 * rule, in order:
 *
 *   1. Only a candidate with an address, a router and a link counts.
 *   2. A link that is up wins over one that was lost a moment ago and is
 *      still held through its grace: a cable pulled moves the default to
 *      another interface at once, and one that stays the only candidate
 *      keeps the default while its cable may yet come back.
 *   3. A wired interface wins over Wi-Fi.
 *   4. Between two of the same kind, the earlier lease wins.  A lease that
 *      was given up (the cable stayed out, the interface was taken down)
 *      and obtained again is a new one, so an interface that comes back
 *      does not take the default from the one that carried it meanwhile.
 *
 * Nothing here opens a device or runs a command, so the host tests read
 * the rule on its own.
 */

#ifndef KERN_NETWORKD_DEFAULT_ROUTE_H
#define KERN_NETWORKD_DEFAULT_ROUTE_H

#include <stddef.h>
#include <stdint.h>

/* What kind of link a candidate is. */
enum networkd_route_kind {
	NETWORKD_ROUTE_WIRED,
	NETWORKD_ROUTE_WIFI
};

/* What the link of a candidate is doing now. */
enum networkd_route_link {
	/* Down, without a carrier, not configured, or not associated. */
	NETWORKD_ROUTE_LINK_DOWN,

	/*
	 * Lost a moment ago, with the address kept: a cable within its grace,
	 * a Wi-Fi connection that is joining its network again.
	 */
	NETWORKD_ROUTE_LINK_HELD,

	/* Up and carrying frames. */
	NETWORKD_ROUTE_LINK_UP
};

/*
 * One interface that could carry the default route, as the daemon sees it
 * at the moment of the choice.  The caller fills an array of them, one per
 * interface with a lease, and keeps nothing between choices.
 */
struct networkd_route_candidate {
	enum networkd_route_kind kind;
	enum networkd_route_link link;

	/* The interface holds the lease's IPv4 address. */
	int has_address;

	/* The lease gave a router, and its default route is recorded. */
	int has_gateway;

	/*
	 * When the lease was obtained, as a count that only grows: a smaller
	 * number is an earlier lease.
	 */
	uint64_t lease_order;
};

/*
 * Chooses the candidate that carries the default route.  Returns its index
 * in CANDIDATES, or -1 when none can.
 */
int networkd_route_choose(const struct networkd_route_candidate *candidates, size_t count);

#endif
