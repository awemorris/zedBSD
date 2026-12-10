/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of what networkd's wired policy (managed-lan.c) tells the
 * choice of the default route about a cable: up, held through the grace of
 * a carrier it lost, or down; and whether a grace that ends began with the
 * cable going or with the interface being closed (ifconfig down), which
 * decides whether the daemon takes the interface down at its end.
 *
 *   cc -std=gnu99 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *      -I. -Itests/networkd-host-include -Iinclude \
 *      userland/base/networkd/managed-lan.c \
 *      tests/networkd-lan-link-host-test.c -o build/tmp/networkd-lan-link-host-test
 *
 * tests/networkd-host-include puts zedBSD's <net/if.h> and <net/route.h>
 * in place of the host's.  It prints one line a case and
 * "networkd-lan-link-host-test: PASS" at the end.
 */

#include "userland/base/networkd/managed-lan.h"

#include <stdio.h>
#include <string.h>

/* Microseconds in a second of the monotonic clock. */
#define SECOND 1000000ULL

/* The interface of the cases, its index and its device's generation. */
#define TEST_NAME "re0"
#define TEST_INDEX 2U
#define TEST_GENERATION 7U

static unsigned failures;
static unsigned cases;

static void check(const char *name, int condition);
static struct rtm_ifinfo event(uint32_t transition, uint32_t if_flags);
static void configured_interface(struct networkd_lan *lan);
static void test_cable_out(void);
static void test_closed(void);
static void test_back_within_grace(void);
static void test_down_and_raised(void);

/* Runs every case and reports the outcome. */
int
main(
	void)
{
	/* Each story of one cable. */
	test_cable_out();
	test_closed();
	test_back_within_grace();
	test_down_and_raised();

	/* Reports the outcome. */
	if (failures != 0U) {
		printf("networkd-lan-link-host-test: FAIL (%u of %u)\n", failures, cases);
		return 1;
	}
	printf("networkd-lan-link-host-test: PASS (%u cases)\n", cases);
	return 0;
}

/* Records one case. */
static void
check(
	const char *name,
	int condition)
{
	/* Counts it, and says how it went. */
	cases++;
	if (!condition) {
		failures++;
		printf("FAIL %s\n", name);
		return;
	}
	printf("ok   %s\n", name);
}

/* Makes the route socket's record of a transition of the interface. */
static struct rtm_ifinfo
event(
	uint32_t transition,
	uint32_t if_flags)
{
	struct rtm_ifinfo made;

	/* The record as the kernel writes it. */
	memset(&made, 0, sizeof(made));
	made.rtm_version = RTM_VERSION;
	made.rtm_type = RTM_IFINFO;
	made.rtm_length = sizeof(made);
	made.rtm_device_generation = TEST_GENERATION;
	made.rtm_ifindex = TEST_INDEX;
	made.rtm_if_flags = if_flags;
	made.rtm_transition = transition;
	return made;
}

/* Starts a policy with the interface configured by DHCP, its cable in, and a grace of five seconds. */
static void
configured_interface(
	struct networkd_lan *lan)
{
	struct networkd_lan_work work;

	/* Management on, and the interfaces read: this one with its cable. */
	networkd_lan_init(lan);
	networkd_lan_set_carrier_grace(lan, NETWORKD_LAN_CARRIER_GRACE_US);
	(void)networkd_lan_enable(lan);
	networkd_lan_snapshot_begin(lan);
	(void)networkd_lan_observe(lan, TEST_NAME, TEST_INDEX, TEST_GENERATION, 1);
	networkd_lan_snapshot_end(lan);

	/* The policy asks for it to be configured, and it obtains an address. */
	(void)networkd_lan_next(lan, &work);
	check("a cable asks for the interface to be configured",
	    work.action == NETWORKD_LAN_ACTION_CONFIGURE);
	check("not configured yet: down",
	    networkd_lan_link(lan, TEST_NAME) == NETWORKD_ROUTE_LINK_DOWN);
	(void)networkd_lan_configured(lan, TEST_NAME, 1);
	check("configured with its cable: up",
	    networkd_lan_link(lan, TEST_NAME) == NETWORKD_ROUTE_LINK_UP);
}

/* The cable goes and stays out: held through the grace, then taken down. */
static void
test_cable_out(
	void)
{
	struct networkd_lan lan;
	struct rtm_ifinfo record;
	char name[IFNAMSIZ];
	int closed;
	int ended;

	/* The carrier goes while the interface is up. */
	configured_interface(&lan);
	record = event(RTM_IFINFO_CARRIER_DOWN, IFF_UP);
	(void)networkd_lan_event_at(&lan, &record, 10U * SECOND);
	check("cable out: held",
	    networkd_lan_link(&lan, TEST_NAME) == NETWORKD_ROUTE_LINK_HELD);

	/* Still held a moment before the grace ends. */
	ended = networkd_lan_grace_due(&lan, 14U * SECOND, name, &closed);
	check("cable out: no end before five seconds", ended == 0);
	check("cable out: still held at four seconds",
	    networkd_lan_link(&lan, TEST_NAME) == NETWORKD_ROUTE_LINK_HELD);

	/* The grace ends: the cable went, so the daemon takes it down. */
	closed = -1;
	ended = networkd_lan_grace_due(&lan, 15U * SECOND, name, &closed);
	check("cable out: the grace ends at five seconds", ended == 1);
	check("cable out: the name is the interface's", strcmp(name, TEST_NAME) == 0);
	check("cable out: not a close", closed == 0);
	check("cable out: down after the grace",
	    networkd_lan_link(&lan, TEST_NAME) == NETWORKD_ROUTE_LINK_DOWN);
	ended = networkd_lan_grace_due(&lan, 30U * SECOND, name, NULL);
	check("cable out: the grace ends once", ended == 0);
}

/* The interface is closed with ifconfig: the grace says so at its end. */
static void
test_closed(
	void)
{
	struct networkd_lan lan;
	struct rtm_ifinfo record;
	char name[IFNAMSIZ];
	int closed;
	int ended;

	/* The carrier goes with the interface no longer up. */
	configured_interface(&lan);
	record = event(RTM_IFINFO_CARRIER_DOWN, 0U);
	(void)networkd_lan_event_at(&lan, &record, 10U * SECOND);
	check("closed: held", networkd_lan_link(&lan, TEST_NAME) == NETWORKD_ROUTE_LINK_HELD);

	/* The grace ends and says the interface was closed. */
	closed = -1;
	ended = networkd_lan_grace_due(&lan, 15U * SECOND, name, &closed);
	check("closed: the grace ends", ended == 1);
	check("closed: a close", closed == 1);

	/* A later loss of the cable, the interface up, is a cable again. */
	(void)networkd_lan_observe(&lan, TEST_NAME, TEST_INDEX, TEST_GENERATION, 1);
	(void)networkd_lan_configured(&lan, TEST_NAME, 1);
	record = event(RTM_IFINFO_CARRIER_DOWN, IFF_UP);
	(void)networkd_lan_event_at(&lan, &record, 40U * SECOND);
	closed = -1;
	ended = networkd_lan_grace_due(&lan, 45U * SECOND, name, &closed);
	check("closed, then a cable: the grace ends", ended == 1);
	check("closed, then a cable: not a close", closed == 0);
}

/* The cable comes back within the grace: no end, and up again once confirmed. */
static void
test_back_within_grace(
	void)
{
	struct networkd_lan lan;
	struct networkd_lan_work work;
	struct rtm_ifinfo record;
	char name[IFNAMSIZ];
	enum networkd_lan_action action;
	int ended;

	/* Out, then in two seconds later (a close and an up, as an administrator does). */
	configured_interface(&lan);
	record = event(RTM_IFINFO_CARRIER_DOWN, 0U);
	(void)networkd_lan_event_at(&lan, &record, 10U * SECOND);
	record = event(RTM_IFINFO_CARRIER_UP, IFF_UP | IFF_RUNNING);
	action = networkd_lan_event_at(&lan, &record, 12U * SECOND);
	check("back within the grace: configure", action == NETWORKD_LAN_ACTION_CONFIGURE);
	check("back within the grace: down while its lease is confirmed",
	    networkd_lan_link(&lan, TEST_NAME) == NETWORKD_ROUTE_LINK_DOWN);

	/* No grace is left to end. */
	ended = networkd_lan_grace_due(&lan, 30U * SECOND, name, NULL);
	check("back within the grace: nothing ends", ended == 0);
	check("back within the grace: no timeout", networkd_lan_grace_timeout(&lan, 30U * SECOND) == -1);

	/* Confirmed: up. */
	(void)networkd_lan_next(&lan, &work);
	check("back within the grace: the policy configures it",
	    work.action == NETWORKD_LAN_ACTION_CONFIGURE);
	(void)networkd_lan_configured(&lan, TEST_NAME, 1);
	check("back within the grace: up once confirmed",
	    networkd_lan_link(&lan, TEST_NAME) == NETWORKD_ROUTE_LINK_UP);

	/* An interface that flaps within the grace is held, then up, each time. */
	record = event(RTM_IFINFO_CARRIER_DOWN, IFF_UP);
	(void)networkd_lan_event_at(&lan, &record, 40U * SECOND);
	check("flap: held", networkd_lan_link(&lan, TEST_NAME) == NETWORKD_ROUTE_LINK_HELD);
	record = event(RTM_IFINFO_CARRIER_UP, IFF_UP | IFF_RUNNING);
	(void)networkd_lan_event_at(&lan, &record, 41U * SECOND);
	(void)networkd_lan_configured(&lan, TEST_NAME, 1);
	record = event(RTM_IFINFO_CARRIER_DOWN, IFF_UP);
	(void)networkd_lan_event_at(&lan, &record, 42U * SECOND);
	check("flap twice: held", networkd_lan_link(&lan, TEST_NAME) == NETWORKD_ROUTE_LINK_HELD);
	ended = networkd_lan_grace_due(&lan, 46U * SECOND, name, NULL);
	check("flap twice: the grace runs from the last loss", ended == 0);
	ended = networkd_lan_grace_due(&lan, 47U * SECOND, name, NULL);
	check("flap twice: and ends five seconds after it", ended == 1);
}

/*
 * The daemon gives up a closed interface's lease without taking it down:
 * recorded as down and raised, it is not raised again, and its carrier
 * has it configured.
 */
static void
test_down_and_raised(
	void)
{
	struct networkd_lan lan;
	struct networkd_lan_work work;
	struct rtm_ifinfo record;
	char name[IFNAMSIZ];
	enum networkd_lan_action action;
	int closed;

	/* Closed, grace over, the interface up again without its carrier yet. */
	configured_interface(&lan);
	record = event(RTM_IFINFO_CARRIER_DOWN, 0U);
	(void)networkd_lan_event_at(&lan, &record, 10U * SECOND);
	(void)networkd_lan_grace_due(&lan, 15U * SECOND, name, &closed);
	(void)networkd_lan_down(&lan, TEST_NAME);
	(void)networkd_lan_raised(&lan, TEST_NAME);
	check("given up: down", networkd_lan_link(&lan, TEST_NAME) == NETWORKD_ROUTE_LINK_DOWN);

	/* Nothing is asked of it while it waits for its carrier. */
	(void)networkd_lan_next(&lan, &work);
	check("given up: neither raised again nor configured",
	    work.action == NETWORKD_LAN_ACTION_NONE);

	/* Its carrier has it configured. */
	record = event(RTM_IFINFO_CARRIER_UP, IFF_UP | IFF_RUNNING);
	action = networkd_lan_event_at(&lan, &record, 17U * SECOND);
	check("given up, carrier back: configure", action == NETWORKD_LAN_ACTION_CONFIGURE);
	(void)networkd_lan_next(&lan, &work);
	check("given up, carrier back: the policy configures it",
	    work.action == NETWORKD_LAN_ACTION_CONFIGURE);

	/* Taken down by the daemon, it is raised again to see its next cable. */
	(void)networkd_lan_configured(&lan, TEST_NAME, 1);
	record = event(RTM_IFINFO_CARRIER_DOWN, IFF_UP);
	(void)networkd_lan_event_at(&lan, &record, 30U * SECOND);
	(void)networkd_lan_grace_due(&lan, 35U * SECOND, name, &closed);
	(void)networkd_lan_down(&lan, TEST_NAME);
	(void)networkd_lan_next(&lan, &work);
	check("taken down: raised again", work.action == NETWORKD_LAN_ACTION_RAISE);
}
