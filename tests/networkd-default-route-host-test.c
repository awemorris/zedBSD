/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of networkd's choice of the interface that carries the default
 * route (default-route.c): one state at a time, then the transitions a
 * machine with two cables and Wi-Fi goes through, link by link and several
 * at once, and a link that flaps.
 *
 *   cc -std=gnu99 -Wall -Wextra -Werror -fsanitize=address,undefined -I. \
 *      userland/base/networkd/default-route.c \
 *      tests/networkd-default-route-host-test.c -o build/tmp/networkd-default-route-host-test
 *
 * It prints one line a case and "networkd-default-route-host-test: PASS" at
 * the end.
 */

#include "userland/base/networkd/default-route.h"

#include <stdio.h>
#include <string.h>

#define TEST_INTERFACES 3

/* The interfaces of the transitions: two cables and a radio. */
#define WIRED_A 0
#define WIRED_B 1
#define RADIO 2

/*
 * One interface of the machine the transitions run on, as the daemon would
 * describe it.  A lease the interface gave up and obtained again gets the
 * next order, as the daemon gives it.
 */
struct test_interface {
	const char *name;
	struct networkd_route_candidate candidate;

	/* The interface holds a lease, so it is a candidate at all. */
	int leased;
};

/* The machine of the transitions, and the order the next lease gets. */
struct test_machine {
	struct test_interface interfaces[TEST_INTERFACES];
	uint64_t next_order;
};

static unsigned failures;
static unsigned cases;

static void expect_choice(const char *name, const struct networkd_route_candidate *candidates, size_t count, int expected);
static struct networkd_route_candidate candidate(enum networkd_route_kind kind, enum networkd_route_link link, uint64_t order);
static void test_single_states(void);
static void machine_init(struct test_machine *machine);
static void machine_lease(struct test_machine *machine, int which);
static void machine_link(struct test_machine *machine, int which, enum networkd_route_link link);
static void machine_lose(struct test_machine *machine, int which);
static void machine_expect(const struct test_machine *machine, const char *step, const char *expected);
static void test_wifi_and_ethernet(void);
static void test_two_ethernets(void);
static void test_flapping(void);
static void test_simultaneous(void);

/* Runs every case and reports the outcome. */
int
main(
	void)
{
	/* The states one at a time, then the transitions. */
	test_single_states();
	test_wifi_and_ethernet();
	test_two_ethernets();
	test_flapping();
	test_simultaneous();

	/* Reports the outcome. */
	if (failures != 0U) {
		printf("networkd-default-route-host-test: FAIL (%u of %u)\n", failures, cases);
		return 1;
	}
	printf("networkd-default-route-host-test: PASS (%u cases)\n", cases);
	return 0;
}

/* Checks one choice against the index expected (-1 for none). */
static void
expect_choice(
	const char *name,
	const struct networkd_route_candidate *candidates,
	size_t count,
	int expected)
{
	int chosen;

	/* Chooses, and compares. */
	cases++;
	chosen = networkd_route_choose(candidates, count);
	if (chosen != expected) {
		failures++;
		printf("FAIL %s: chose %d, expected %d\n", name, chosen, expected);
		return;
	}
	printf("ok   %s\n", name);
}

/* Makes a candidate with an address and a router. */
static struct networkd_route_candidate
candidate(
	enum networkd_route_kind kind,
	enum networkd_route_link link,
	uint64_t order)
{
	struct networkd_route_candidate made;

	/* Fills every field. */
	memset(&made, 0, sizeof(made));
	made.kind = kind;
	made.link = link;
	made.has_address = 1;
	made.has_gateway = 1;
	made.lease_order = order;
	return made;
}

/* Checks the rule on single states. */
static void
test_single_states(
	void)
{
	struct networkd_route_candidate list[4];

	/* Nothing to choose from. */
	memset(list, 0, sizeof(list));
	expect_choice("no candidates", list, 0U, -1);
	expect_choice("no array", NULL, 3U, -1);

	/* One of each kind alone. */
	list[0] = candidate(NETWORKD_ROUTE_WIRED, NETWORKD_ROUTE_LINK_UP, 1U);
	expect_choice("one wired, up", list, 1U, 0);
	list[0] = candidate(NETWORKD_ROUTE_WIFI, NETWORKD_ROUTE_LINK_UP, 1U);
	expect_choice("one Wi-Fi, up", list, 1U, 0);
	list[0] = candidate(NETWORKD_ROUTE_WIRED, NETWORKD_ROUTE_LINK_HELD, 1U);
	expect_choice("one wired, held through its grace", list, 1U, 0);
	list[0] = candidate(NETWORKD_ROUTE_WIRED, NETWORKD_ROUTE_LINK_DOWN, 1U);
	expect_choice("one wired, down", list, 1U, -1);

	/* Ethernet before Wi-Fi, whichever lease came first and wherever it is. */
	list[0] = candidate(NETWORKD_ROUTE_WIFI, NETWORKD_ROUTE_LINK_UP, 1U);
	list[1] = candidate(NETWORKD_ROUTE_WIRED, NETWORKD_ROUTE_LINK_UP, 2U);
	expect_choice("Wi-Fi first, wired later: wired", list, 2U, 1);
	list[0] = candidate(NETWORKD_ROUTE_WIRED, NETWORKD_ROUTE_LINK_UP, 1U);
	list[1] = candidate(NETWORKD_ROUTE_WIFI, NETWORKD_ROUTE_LINK_UP, 2U);
	expect_choice("wired first, Wi-Fi later: wired", list, 2U, 0);

	/* Between two cables the first lease, wherever it is in the array. */
	list[0] = candidate(NETWORKD_ROUTE_WIRED, NETWORKD_ROUTE_LINK_UP, 7U);
	list[1] = candidate(NETWORKD_ROUTE_WIRED, NETWORKD_ROUTE_LINK_UP, 3U);
	expect_choice("two wired: the earlier lease", list, 2U, 1);
	list[1].lease_order = 7U;
	expect_choice("two wired, same order: the first in the array", list, 2U, 0);

	/* A link lost a moment ago gives way to one that is up. */
	list[0] = candidate(NETWORKD_ROUTE_WIRED, NETWORKD_ROUTE_LINK_HELD, 1U);
	list[1] = candidate(NETWORKD_ROUTE_WIFI, NETWORKD_ROUTE_LINK_UP, 2U);
	expect_choice("wired held, Wi-Fi up: Wi-Fi", list, 2U, 1);
	list[0] = candidate(NETWORKD_ROUTE_WIRED, NETWORKD_ROUTE_LINK_HELD, 1U);
	list[1] = candidate(NETWORKD_ROUTE_WIRED, NETWORKD_ROUTE_LINK_UP, 2U);
	expect_choice("first wired held, second up: second", list, 2U, 1);
	list[0] = candidate(NETWORKD_ROUTE_WIRED, NETWORKD_ROUTE_LINK_HELD, 1U);
	list[1] = candidate(NETWORKD_ROUTE_WIRED, NETWORKD_ROUTE_LINK_HELD, 2U);
	expect_choice("both wired held: the earlier", list, 2U, 0);
	list[0] = candidate(NETWORKD_ROUTE_WIFI, NETWORKD_ROUTE_LINK_HELD, 1U);
	list[1] = candidate(NETWORKD_ROUTE_WIRED, NETWORKD_ROUTE_LINK_HELD, 2U);
	expect_choice("both held: wired", list, 2U, 1);
	list[0] = candidate(NETWORKD_ROUTE_WIFI, NETWORKD_ROUTE_LINK_HELD, 1U);
	list[1] = candidate(NETWORKD_ROUTE_WIRED, NETWORKD_ROUTE_LINK_UP, 2U);
	expect_choice("Wi-Fi reconnecting, wired up: wired", list, 2U, 1);
	list[0] = candidate(NETWORKD_ROUTE_WIFI, NETWORKD_ROUTE_LINK_HELD, 1U);
	list[1] = candidate(NETWORKD_ROUTE_WIRED, NETWORKD_ROUTE_LINK_DOWN, 2U);
	expect_choice("Wi-Fi reconnecting, wired down: Wi-Fi", list, 2U, 0);

	/* A link that is down never carries it, however early its lease. */
	list[0] = candidate(NETWORKD_ROUTE_WIRED, NETWORKD_ROUTE_LINK_DOWN, 1U);
	list[1] = candidate(NETWORKD_ROUTE_WIFI, NETWORKD_ROUTE_LINK_UP, 2U);
	expect_choice("wired down, Wi-Fi up: Wi-Fi", list, 2U, 1);
	list[1] = candidate(NETWORKD_ROUTE_WIFI, NETWORKD_ROUTE_LINK_DOWN, 2U);
	expect_choice("everything down: none", list, 2U, -1);

	/* Without an address or a router a lease carries nothing. */
	list[0] = candidate(NETWORKD_ROUTE_WIRED, NETWORKD_ROUTE_LINK_UP, 1U);
	list[0].has_gateway = 0;
	list[1] = candidate(NETWORKD_ROUTE_WIFI, NETWORKD_ROUTE_LINK_UP, 2U);
	expect_choice("wired without a router, Wi-Fi up: Wi-Fi", list, 2U, 1);
	list[0] = candidate(NETWORKD_ROUTE_WIRED, NETWORKD_ROUTE_LINK_UP, 1U);
	list[0].has_address = 0;
	expect_choice("wired without an address, Wi-Fi up: Wi-Fi", list, 2U, 1);
	list[1].has_address = 0;
	expect_choice("neither has an address: none", list, 2U, -1);

	/* Three at once: the wired one up beats an earlier wired one held and Wi-Fi. */
	list[0] = candidate(NETWORKD_ROUTE_WIFI, NETWORKD_ROUTE_LINK_UP, 1U);
	list[1] = candidate(NETWORKD_ROUTE_WIRED, NETWORKD_ROUTE_LINK_HELD, 2U);
	list[2] = candidate(NETWORKD_ROUTE_WIRED, NETWORKD_ROUTE_LINK_UP, 3U);
	expect_choice("Wi-Fi up, wired held, wired up: the wired one up", list, 3U, 2);
}

/* Starts the machine with nothing leased and every link down. */
static void
machine_init(
	struct test_machine *machine)
{
	/* Names and kinds. */
	memset(machine, 0, sizeof(*machine));
	machine->interfaces[WIRED_A].name = "re0";
	machine->interfaces[WIRED_A].candidate.kind = NETWORKD_ROUTE_WIRED;
	machine->interfaces[WIRED_B].name = "ue0";
	machine->interfaces[WIRED_B].candidate.kind = NETWORKD_ROUTE_WIRED;
	machine->interfaces[RADIO].name = "iwx0";
	machine->interfaces[RADIO].candidate.kind = NETWORKD_ROUTE_WIFI;
	machine->next_order = 1U;
}

/* An interface obtains a lease from nothing, its link up. */
static void
machine_lease(
	struct test_machine *machine,
	int which)
{
	struct test_interface *item;

	/* The lease is the latest one. */
	item = &machine->interfaces[which];
	item->leased = 1;
	item->candidate.link = NETWORKD_ROUTE_LINK_UP;
	item->candidate.has_address = 1;
	item->candidate.has_gateway = 1;
	item->candidate.lease_order = machine->next_order;
	machine->next_order++;
}

/* An interface's link changes; its lease stays. */
static void
machine_link(
	struct test_machine *machine,
	int which,
	enum networkd_route_link link)
{
	/* Only the link. */
	machine->interfaces[which].candidate.link = link;
}

/* An interface gives up its lease (the grace ended, it was taken down, it went). */
static void
machine_lose(
	struct test_machine *machine,
	int which)
{
	/* No longer a candidate. */
	machine->interfaces[which].leased = 0;
	machine->interfaces[which].candidate.link = NETWORKD_ROUTE_LINK_DOWN;
}

/* Checks that the machine's default goes by the interface named (NULL for none). */
static void
machine_expect(
	const struct test_machine *machine,
	const char *step,
	const char *expected)
{
	struct networkd_route_candidate list[TEST_INTERFACES];
	const char *names[TEST_INTERFACES];
	const char *chosen_name;
	size_t count;
	size_t index;
	int chosen;

	/* The candidates are the interfaces with a lease, as the daemon lists them. */
	count = 0U;
	for (index = 0U; index < TEST_INTERFACES; index++) {
		if (!machine->interfaces[index].leased)
			continue;
		list[count] = machine->interfaces[index].candidate;
		names[count] = machine->interfaces[index].name;
		count++;
	}

	/* Chooses, and compares by name. */
	cases++;
	chosen = networkd_route_choose(list, count);
	chosen_name = NULL;
	if (chosen >= 0)
		chosen_name = names[chosen];
	if ((chosen_name == NULL) != (expected == NULL) ||
	    (chosen_name != NULL && strcmp(chosen_name, expected) != 0)) {
		failures++;
		printf("FAIL %s: default via %s, expected %s\n", step,
		    chosen_name != NULL ? chosen_name : "none",
		    expected != NULL ? expected : "none");
		return;
	}
	printf("ok   %s: %s\n", step, chosen_name != NULL ? chosen_name : "none");
}

/* Wi-Fi and one Ethernet: every way the default moves between them. */
static void
test_wifi_and_ethernet(
	void)
{
	struct test_machine machine;

	/* Wi-Fi alone, then a cable. */
	machine_init(&machine);
	machine_expect(&machine, "W/E: nothing yet", NULL);
	machine_lease(&machine, RADIO);
	machine_expect(&machine, "W/E: Wi-Fi joins", "iwx0");
	machine_lease(&machine, WIRED_A);
	machine_expect(&machine, "W/E: cable in after Wi-Fi", "re0");

	/* The cable goes: Wi-Fi at once, through the grace and after it. */
	machine_link(&machine, WIRED_A, NETWORKD_ROUTE_LINK_HELD);
	machine_expect(&machine, "W/E: cable out, in its grace", "iwx0");
	machine_lose(&machine, WIRED_A);
	machine_expect(&machine, "W/E: grace over, cable taken down", "iwx0");

	/* The cable comes back: Ethernet again. */
	machine_lease(&machine, WIRED_A);
	machine_expect(&machine, "W/E: cable back, lease again", "re0");

	/* Wi-Fi goes and comes back while the cable carries it: nothing moves. */
	machine_link(&machine, RADIO, NETWORKD_ROUTE_LINK_HELD);
	machine_expect(&machine, "W/E: Wi-Fi link lost, reconnecting", "re0");
	machine_lose(&machine, RADIO);
	machine_expect(&machine, "W/E: Wi-Fi disassociated", "re0");
	machine_lease(&machine, RADIO);
	machine_expect(&machine, "W/E: Wi-Fi joins again", "re0");

	/* The cable's interface taken down with ifconfig, then up. */
	machine_link(&machine, WIRED_A, NETWORKD_ROUTE_LINK_DOWN);
	machine_expect(&machine, "W/E: ifconfig re0 down", "iwx0");
	machine_link(&machine, WIRED_A, NETWORKD_ROUTE_LINK_UP);
	machine_expect(&machine, "W/E: ifconfig re0 up", "re0");

	/* The cable back within its grace keeps its lease and its place. */
	machine_link(&machine, WIRED_A, NETWORKD_ROUTE_LINK_HELD);
	machine_expect(&machine, "W/E: cable out again", "iwx0");
	machine_link(&machine, WIRED_A, NETWORKD_ROUTE_LINK_DOWN);
	machine_expect(&machine, "W/E: cable back, lease being confirmed", "iwx0");
	machine_link(&machine, WIRED_A, NETWORKD_ROUTE_LINK_UP);
	machine_expect(&machine, "W/E: lease confirmed", "re0");

	/* Wi-Fi alone again, then it goes too. */
	machine_lose(&machine, WIRED_A);
	machine_expect(&machine, "W/E: cable taken down", "iwx0");
	machine_link(&machine, RADIO, NETWORKD_ROUTE_LINK_HELD);
	machine_expect(&machine, "W/E: Wi-Fi link lost, the only one", "iwx0");
	machine_lose(&machine, RADIO);
	machine_expect(&machine, "W/E: nothing left", NULL);
}

/* Two Ethernets: the first lease carries it, and failover follows the same rule. */
static void
test_two_ethernets(
	void)
{
	struct test_machine machine;

	/* re0 first, ue0 second. */
	machine_init(&machine);
	machine_lease(&machine, WIRED_A);
	machine_lease(&machine, WIRED_B);
	machine_expect(&machine, "E/E: re0 leased first", "re0");

	/* re0's cable goes and comes back within its grace: back to re0. */
	machine_link(&machine, WIRED_A, NETWORKD_ROUTE_LINK_HELD);
	machine_expect(&machine, "E/E: re0 cable out", "ue0");
	machine_link(&machine, WIRED_A, NETWORKD_ROUTE_LINK_UP);
	machine_expect(&machine, "E/E: re0 cable back within the grace", "re0");

	/* re0's cable stays out: its new lease comes after ue0's. */
	machine_link(&machine, WIRED_A, NETWORKD_ROUTE_LINK_HELD);
	machine_expect(&machine, "E/E: re0 cable out again", "ue0");
	machine_lose(&machine, WIRED_A);
	machine_expect(&machine, "E/E: re0 taken down", "ue0");
	machine_lease(&machine, WIRED_A);
	machine_expect(&machine, "E/E: re0 leased again, after ue0", "ue0");

	/* ue0 goes: re0. */
	machine_link(&machine, WIRED_B, NETWORKD_ROUTE_LINK_HELD);
	machine_expect(&machine, "E/E: ue0 cable out", "re0");
	machine_lose(&machine, WIRED_B);
	machine_expect(&machine, "E/E: ue0 unplugged", "re0");

	/* With Wi-Fi as well, both cables are tried before it. */
	machine_lease(&machine, RADIO);
	machine_lease(&machine, WIRED_B);
	machine_expect(&machine, "E/E+W: re0, ue0 and Wi-Fi", "re0");
	machine_link(&machine, WIRED_A, NETWORKD_ROUTE_LINK_HELD);
	machine_expect(&machine, "E/E+W: re0 out", "ue0");
	machine_link(&machine, WIRED_B, NETWORKD_ROUTE_LINK_DOWN);
	machine_expect(&machine, "E/E+W: ue0 taken down as well", "iwx0");
	machine_link(&machine, WIRED_B, NETWORKD_ROUTE_LINK_UP);
	machine_expect(&machine, "E/E+W: ue0 up again", "ue0");
}

/* A cable that flaps: the default follows each state, and settles. */
static void
test_flapping(
	void)
{
	struct test_machine machine;
	char step[64];
	unsigned round;

	/* With Wi-Fi to fall back to, each loss moves it and each return brings it back. */
	machine_init(&machine);
	machine_lease(&machine, WIRED_A);
	machine_lease(&machine, RADIO);
	for (round = 0U; round < 5U; round++) {
		(void)snprintf(step, sizeof(step), "flap with Wi-Fi %u: out", round);
		machine_link(&machine, WIRED_A, NETWORKD_ROUTE_LINK_HELD);
		machine_expect(&machine, step, "iwx0");
		(void)snprintf(step, sizeof(step), "flap with Wi-Fi %u: in", round);
		machine_link(&machine, WIRED_A, NETWORKD_ROUTE_LINK_UP);
		machine_expect(&machine, step, "re0");
	}

	/* Alone, a flapping cable keeps the default throughout. */
	machine_lose(&machine, RADIO);
	for (round = 0U; round < 5U; round++) {
		(void)snprintf(step, sizeof(step), "flap alone %u: out", round);
		machine_link(&machine, WIRED_A, NETWORKD_ROUTE_LINK_HELD);
		machine_expect(&machine, step, "re0");
		(void)snprintf(step, sizeof(step), "flap alone %u: in", round);
		machine_link(&machine, WIRED_A, NETWORKD_ROUTE_LINK_UP);
		machine_expect(&machine, step, "re0");
	}

	/* Two cables flapping in turn: the earlier lease whenever it is up. */
	machine_lease(&machine, WIRED_B);
	for (round = 0U; round < 3U; round++) {
		(void)snprintf(step, sizeof(step), "two flapping %u: re0 out", round);
		machine_link(&machine, WIRED_A, NETWORKD_ROUTE_LINK_HELD);
		machine_expect(&machine, step, "ue0");
		(void)snprintf(step, sizeof(step), "two flapping %u: ue0 out too", round);
		machine_link(&machine, WIRED_B, NETWORKD_ROUTE_LINK_HELD);
		machine_expect(&machine, step, "re0");
		(void)snprintf(step, sizeof(step), "two flapping %u: ue0 in", round);
		machine_link(&machine, WIRED_B, NETWORKD_ROUTE_LINK_UP);
		machine_expect(&machine, step, "ue0");
		(void)snprintf(step, sizeof(step), "two flapping %u: re0 in", round);
		machine_link(&machine, WIRED_A, NETWORKD_ROUTE_LINK_UP);
		machine_expect(&machine, step, "re0");
	}
}

/* Several links change between two choices. */
static void
test_simultaneous(
	void)
{
	struct test_machine machine;

	/* The cable and Wi-Fi lost together: the cable, held, is all there is. */
	machine_init(&machine);
	machine_lease(&machine, RADIO);
	machine_lease(&machine, WIRED_A);
	machine_link(&machine, WIRED_A, NETWORKD_ROUTE_LINK_HELD);
	machine_link(&machine, RADIO, NETWORKD_ROUTE_LINK_HELD);
	machine_expect(&machine, "both lost at once: the cable, held", "re0");

	/* Both come back together: the cable. */
	machine_link(&machine, WIRED_A, NETWORKD_ROUTE_LINK_UP);
	machine_link(&machine, RADIO, NETWORKD_ROUTE_LINK_UP);
	machine_expect(&machine, "both back at once", "re0");

	/* The cable goes as the Wi-Fi drops to reconnecting: both held, the cable. */
	machine_link(&machine, WIRED_A, NETWORKD_ROUTE_LINK_HELD);
	machine_link(&machine, RADIO, NETWORKD_ROUTE_LINK_HELD);
	machine_expect(&machine, "cable out, Wi-Fi reconnecting", "re0");

	/* The cable's grace ends as Wi-Fi comes back: Wi-Fi. */
	machine_lose(&machine, WIRED_A);
	machine_link(&machine, RADIO, NETWORKD_ROUTE_LINK_UP);
	machine_expect(&machine, "cable taken down, Wi-Fi back", "iwx0");

	/* Two cables arrive at once: the one whose lease was recorded first. */
	machine_lease(&machine, WIRED_B);
	machine_lease(&machine, WIRED_A);
	machine_expect(&machine, "two cables at once", "ue0");

	/* Everything goes at once, then comes back at once. */
	machine_link(&machine, WIRED_A, NETWORKD_ROUTE_LINK_DOWN);
	machine_link(&machine, WIRED_B, NETWORKD_ROUTE_LINK_DOWN);
	machine_link(&machine, RADIO, NETWORKD_ROUTE_LINK_DOWN);
	machine_expect(&machine, "everything down at once", NULL);
	machine_link(&machine, WIRED_A, NETWORKD_ROUTE_LINK_UP);
	machine_link(&machine, WIRED_B, NETWORKD_ROUTE_LINK_UP);
	machine_link(&machine, RADIO, NETWORKD_ROUTE_LINK_UP);
	machine_expect(&machine, "everything back at once", "ue0");

	/* The carrier of one and the address of the other go together. */
	machine.interfaces[WIRED_B].candidate.has_address = 0;
	machine_link(&machine, WIRED_A, NETWORKD_ROUTE_LINK_HELD);
	machine_expect(&machine, "ue0 address gone, re0 cable out", "iwx0");
}
