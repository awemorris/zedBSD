/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Declares networkd's wired interface policy.
 *
 * What to do with a wired interface follows from two things: whether a
 * cable is in it, and what the configuration says it should be.  The first
 * is told to the daemon by the kernel, as a carrier change on the route
 * socket; the second is handed over by the net command, which owns the
 * file it is written in.  This holds both, and says what to do next.
 *
 * Nothing here opens a device or runs a command.  Deciding and doing are
 * kept apart so that the deciding can be read, and tested, on its own.
 */

#ifndef KERN_NETWORKD_MANAGED_LAN_H
#define KERN_NETWORKD_MANAGED_LAN_H

#include <net/if.h>
#include <net/route.h>
#include <stddef.h>
#include <stdint.h>

#include "userland/base/networkd/default-route.h"

#define NETWORKD_LAN_MAX 16U
#define NETWORKD_LAN_ADDRESS_MAX 16U

/*
 * How long a wired interface whose DHCP obtained nothing waits before it
 * is asked again, in microseconds of the monotonic clock: one minute.
 */
#define NETWORKD_LAN_DHCP_RETRY_US 60000000ULL

/*
 * How many DHCP attempts in a row must have obtained nothing before a
 * retry takes the interface down and up first.  The first retries only
 * ask again; a link that needs a reset to come back gets one, as the last
 * resort of an interface that has had no address for minutes.
 */
#define NETWORKD_LAN_RESET_FAILURES 3U

/*
 * How long a configured wired interface keeps its address and routes
 * through a loss of carrier, in microseconds, when networkd asks for it
 * (networkd_lan_set_carrier_grace).  A cable that comes back within it
 * has its lease confirmed rather than given up; one that does not is
 * taken down as at once before, so that the network's traffic moves to
 * another interface on the same subnet.
 */
#define NETWORKD_LAN_CARRIER_GRACE_US 5000000ULL

/* What the configuration asks for an interface. */
enum networkd_lan_mode {
	/* Written down as disabled: the daemon leaves it alone. */
	NETWORKD_LAN_MODE_DISABLED,
	NETWORKD_LAN_MODE_DHCP,
	NETWORKD_LAN_MODE_STATIC
};

/* One interface as the configuration describes it. */
struct networkd_lan_policy {
	char interface[IFNAMSIZ];
	enum networkd_lan_mode mode;
	char address[NETWORKD_LAN_ADDRESS_MAX];
	char netmask[NETWORKD_LAN_ADDRESS_MAX];
	unsigned dhcp_timeout;
	/* The MTU set before the interface comes up, 0 for the device's own. */
	unsigned mtu;
};

/* Where an interface has got to. */
enum networkd_lan_state {
	/* No cable, or nothing asked of it. */
	NETWORKD_LAN_IDLE,

	/* A cable is in it and it has not been configured yet. */
	NETWORKD_LAN_PENDING,

	/* Configured, and holding an address it can be reached at. */
	NETWORKD_LAN_CONFIGURED,

	/*
	 * A cable is in it, configuration was tried and did not succeed.
	 * It carries no IPv4 address.  One that asks for DHCP is asked again
	 * every minute, and reset first once several attempts have failed.
	 */
	NETWORKD_LAN_UNCONFIGURED
};

/* What the daemon is to do next, and to which interface. */
enum networkd_lan_action {
	NETWORKD_LAN_ACTION_NONE,

	/* Bring it up and give it what the configuration asks for. */
	NETWORKD_LAN_ACTION_CONFIGURE,

	/* The cable is out, or management stopped: take it down. */
	NETWORKD_LAN_ACTION_DOWN,

	/* An event was lost; read every interface again before deciding. */
	NETWORKD_LAN_ACTION_RESNAPSHOT,

	/*
	 * Bring an interface up that has no cable yet, without configuring
	 * it.  A USB adapter reports its link only once it is up, so an
	 * interface left down would never be seen to get a cable.
	 */
	NETWORKD_LAN_ACTION_RAISE
};

struct networkd_lan_interface {
	char name[IFNAMSIZ];
	uint32_t ifindex;
	uint64_t generation;
	enum networkd_lan_state state;
	int carrier;

	/*
	 * Brought up by the daemon to watch its link.  Cleared when the
	 * daemon takes it down, so it is raised again to see the next cable.
	 */
	int raised;

	/*
	 * Taken down by the administrator (`net down').  While it is set the
	 * daemon neither raises the interface nor configures it, whatever its
	 * cable does; `net up' clears it (BUG-293).
	 */
	int held_down;

	/* Cleared before a snapshot and set again by it, to find removals. */
	int present;

	/*
	 * When DHCP is tried again, on the monotonic clock in microseconds,
	 * for an interface whose DHCP obtained nothing.  Zero means no retry
	 * is planned.  It is acted on only while the interface is still
	 * unconfigured, has its cable and is not held down.
	 */
	uint64_t retry_at;

	/*
	 * The pending configuration is a DHCP retry.  Cleared by the outcome
	 * of the configure.
	 */
	int retry_pending;

	/*
	 * How many configures in a row obtained no address.  At
	 * NETWORKD_LAN_RESET_FAILURES a retry resets the link before it asks.
	 * An address obtained, a cable that went, and the administrator's
	 * word start the count again.
	 */
	unsigned failures;

	/*
	 * When the carrier of a configured interface went, on the monotonic
	 * clock in microseconds, while its address is kept through the grace;
	 * 0 when it is not in one.  The interface stays CONFIGURED and is
	 * taken down only when the grace ends without the cable.
	 */
	uint64_t carrier_lost_at;

	/*
	 * The carrier that started the grace went because the interface was
	 * closed (ifconfig down), not because the cable went: the interface
	 * was not up when the carrier went.  A grace that ends with the
	 * interface up again then has the administrator's down and up behind
	 * it, and taking it down once more would undo that up.
	 */
	int closed_at_loss;

	/*
	 * The daemon is taking the interface down and up for a retry.  The
	 * carrier changes that this causes are its own doing, not a cable
	 * that moved, so they change nothing here; the daemon reads the
	 * interface again when the reset is over.
	 */
	int resetting;
};

struct networkd_lan {
	int enabled;
	int resnapshot_due;

	/*
	 * How long a configured interface keeps its address through a loss
	 * of carrier, in microseconds; 0 takes it down at once.
	 */
	uint64_t carrier_grace_us;

	struct networkd_lan_policy policy[NETWORKD_LAN_MAX];
	size_t policy_count;
	struct networkd_lan_interface interfaces[NETWORKD_LAN_MAX];
	size_t interface_count;
};

/* One thing to do, as decided from the state and the policy. */
struct networkd_lan_work {
	enum networkd_lan_action action;
	char interface[IFNAMSIZ];
	struct networkd_lan_policy policy;

	/* A DHCP retry after several failures: take the interface down and up first. */
	int reset;
};

void networkd_lan_init(struct networkd_lan *);

/*
 * Replaces what the configuration says.  An interface the configuration no
 * longer names is no longer managed, and is left as it stands: the daemon
 * took no decision about it and undoes none.
 */
int networkd_lan_set_policy(struct networkd_lan *,
			    const struct networkd_lan_policy *, size_t);

/*
 * Replaces (or adds) what the configuration says of one interface
 * (ws089-p022, a configuration asked through LAN_CONFIGURE) and has the
 * interface configured again when a cable is in it, a configured one too:
 * the user asked for the change.  Returns 0, or -1 for a name that could
 * not be an interface or no room for another.
 */
int networkd_lan_set_interface(struct networkd_lan *, const struct networkd_lan_policy *);

/*
 * Records the MTU an interface was given, so that its next configuration
 * sets the same one (0: the device's default).  Nothing is configured
 * again.  An interface the configuration does not name is left alone.
 * Returns 0, or -1 for a name that could not be an interface.
 */
int networkd_lan_set_mtu(struct networkd_lan *, const char *, unsigned);

int networkd_lan_enable(struct networkd_lan *);
int networkd_lan_disable(struct networkd_lan *);

/*
 * Records that an interface exists and whether a cable is in it.  Called
 * once per interface when the daemon reads them all, which it does when
 * management starts and whenever an event says one was lost.
 */
int networkd_lan_observe(struct networkd_lan *, const char *, uint32_t,
			 uint64_t, int carrier);

/* Marks every interface absent, before a snapshot names the ones that are there. */
void networkd_lan_snapshot_begin(struct networkd_lan *);

/* Forgets the interfaces the snapshot did not name. */
void networkd_lan_snapshot_end(struct networkd_lan *);

/* Folds one route-socket event into the state. */
enum networkd_lan_action networkd_lan_event(struct networkd_lan *,
					    const struct rtm_ifinfo *);

/*
 * Folds one route-socket event into the state at NOW (the monotonic clock
 * in microseconds), which starts the grace of a configured interface whose
 * carrier went, when a grace is set.
 */
enum networkd_lan_action networkd_lan_event_at(struct networkd_lan *,
					       const struct rtm_ifinfo *,
					       uint64_t now);

/*
 * Sets how long a configured interface keeps its address through a loss
 * of carrier (0, the default, takes it down at once).
 */
void networkd_lan_set_carrier_grace(struct networkd_lan *, uint64_t);

/*
 * Ends the grace of one interface whose carrier has not come back by NOW:
 * it is no longer configured, and its name is copied to NAME for the
 * daemon to take it down.  CLOSED, when not NULL, is set to 1 when the
 * carrier went because the interface was closed, 0 when the cable went.
 * Returns 1 when one was, 0 when none is due.
 */
int networkd_lan_grace_due(struct networkd_lan *, uint64_t now, char name[IFNAMSIZ], int *closed);

/*
 * Reports the milliseconds from NOW until a grace ends, 0 when one has
 * ended already, or -1 when no interface is in one.
 */
int networkd_lan_grace_timeout(const struct networkd_lan *, uint64_t now);

/*
 * Tells whether an interface is configured and either has its cable or
 * is within the grace of a carrier it lost: its lease may carry the
 * default route.  Returns 1 or 0.
 */
int networkd_lan_carrying(const struct networkd_lan *, const char *);

/*
 * Tells what the link of a configured interface is doing, for the choice
 * of the default route: up with its cable, held through the grace of a
 * carrier it lost, or down (no cable, not configured, not held).
 */
enum networkd_route_link networkd_lan_link(const struct networkd_lan *, const char *);

/*
 * Tells whether the policy manages an interface by DHCP: management is on
 * and the configuration (or the default for an interface it does not
 * name) asks DHCP of it.  Returns 1 or 0.
 */
int networkd_lan_dhcp_managed(const struct networkd_lan *, const char *);

/*
 * Records that the lease of a configured interface was refused or ran
 * out: its address is gone, and it is configured again from nothing.
 * Returns 1 when it is to be configured, 0 when not (no cable, held down,
 * not managed), and -1 for an interface that is not held.
 */
int networkd_lan_lease_lost(struct networkd_lan *, const char *);

/*
 * Says what to do next, or that there is nothing.  The caller does it and
 * then reports what happened, so that the same thing is not decided twice.
 */
int networkd_lan_next(const struct networkd_lan *, struct networkd_lan_work *);

/*
 * Records the outcome of a configure.  Whether an address was obtained is
 * what tells a configured interface from one that only has a cable.
 */
int networkd_lan_configured(struct networkd_lan *, const char *, int obtained);

/*
 * Plans a DHCP retry for an interface whose configure has just obtained
 * nothing, one minute from NOW (the monotonic clock in microseconds).
 * Only an unconfigured interface whose configuration asks for DHCP gets
 * one; a static one is left alone.  Returns 1 when a retry was planned, 0
 * when none is, and -1 for an interface that is not held.
 */
int networkd_lan_retry_schedule(struct networkd_lan *, const char *, uint64_t now);

/*
 * Asks again for each interface whose retry is due at NOW and that still
 * wants one, by making it pending as a retry.  Returns how many were.
 */
int networkd_lan_retry_due(struct networkd_lan *, uint64_t now);

/*
 * Reports the milliseconds from NOW until the next retry is due, 0 when
 * one is due already, or -1 when none is planned.
 */
int networkd_lan_retry_timeout(const struct networkd_lan *, uint64_t now);

/*
 * Brackets the down and up of a DHCP retry.  Carrier changes reported
 * between the two change nothing; after the end the daemon reads the
 * interfaces again, which says whether the cable is still there.
 */
int networkd_lan_reset_begin(struct networkd_lan *, const char *);
int networkd_lan_reset_end(struct networkd_lan *, const char *);

/* Records that an interface was taken down. */
int networkd_lan_down(struct networkd_lan *, const char *);
int networkd_lan_raised(struct networkd_lan *, const char *);

/*
 * Records that the administrator took an interface down.  The daemon
 * leaves it down until it is released, rather than raising it again to see
 * its next cable (BUG-293).  Returns -1 for an interface that is not held.
 */
int networkd_lan_hold_down(struct networkd_lan *, const char *);

/*
 * Records that the administrator brought an interface up again.  An
 * interface held down, or one whose configuration did not succeed, is
 * configured again when a cable is in it (BUG-293).  Returns -1 for an
 * interface that is not held.
 */
int networkd_lan_release(struct networkd_lan *, const char *);

/*
 * Derives the link-local address an interface falls back to, from its
 * hardware address.  RFC 3927 leaves the choice to the implementation; a
 * value derived from the hardware address is stable, which means a machine
 * that could not be configured is at least found at the same place twice.
 * The first and last /24 of the range are reserved, and are skipped.
 */
int networkd_lan_link_local(const unsigned char *, size_t, char *, size_t);

#endif
