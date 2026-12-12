/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the IPv4 route choice (src/kern/net/route.c) on a machine
 * that is on one subnet by cable and by Wi-Fi at once.
 *
 * Both interfaces then have a connected route to the same prefix.  The
 * machine's own traffic goes by cable whichever route came first, an
 * answer from one of its addresses goes by the interface that holds the
 * address, and a longer prefix still wins over the kind of device.
 *
 *   cc -std=c99 -O1 -Wall -Wextra -Werror -Iinclude -Isrc \
 *      -fsanitize=address,undefined -fno-sanitize-recover=all \
 *      tests/route-select-host-test.c src/kern/net/route.c \
 *      -o build/tmp/route-select-host-test
 *
 * It prints one line a case and "route-select-host-test: PASS" at the end.
 */

#include "kern/net/route.h"
#include "kern/net/net-device.h"
#include "kern/uaccess.h"
#include "kern/net/internal.h"

#include <uapi/errno.h>
#include <uapi/route.h>

#include <stdio.h>
#include <string.h>

/* The addresses of the model: the subnet 10.0.0.0/16, cable 10.0.30.1, Wi-Fi 10.0.30.11. */
#define ADDRESS(a, b, c, d) (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(c) << 8) | (uint32_t)(d))
#define SUBNET ADDRESS(10, 0, 0, 0)
#define SUBNET_MASK ADDRESS(255, 255, 0, 0)
#define WIRED_ADDRESS ADDRESS(10, 0, 30, 1)
#define WLAN_ADDRESS ADDRESS(10, 0, 30, 11)
#define PEER ADDRESS(10, 0, 10, 2)
#define ROUTER ADDRESS(10, 0, 0, 1)
#define FAR_PEER ADDRESS(8, 8, 8, 8)

/* The model's devices, with whether each is live and the references it holds. */
static struct net_device wired;
static struct net_device wired_second;
static struct net_device wlan;
static int wired_live;
static int wired_second_live;
static int wlan_live;
static int references;

/* The address each device holds (0: none), read by inet_address_ifindex. */
static uint32_t wired_holds;
static uint32_t wlan_holds;

/* The number of checks that failed. */
static unsigned failures;

static void model_reset(void);
static void model_add(uint32_t network, uint32_t netmask, uint32_t gateway, struct net_device *device);
static void expect(const char *name, int error, const struct net_route *route, const struct net_device *device);
static void case_wired_after_wlan(void);
static void case_wired_before_wlan(void);
static void case_source(void);
static void case_source_fallback(void);
static void case_longer_prefix(void);
static void case_two_wired(void);
static void case_one_kind(void);
static void case_wired_going(void);

/* Runs every case and reports the verdict. */
int
main(
	void)
{
	/* Each case sets up its own table. */
	case_wired_after_wlan();
	case_wired_before_wlan();
	case_source();
	case_source_fallback();
	case_longer_prefix();
	case_two_wired();
	case_one_kind();
	case_wired_going();

	/* Every reference a lookup took was given back. */
	model_reset();
	if (references != 0) {
		printf("FAIL: %d device references left\n", references);
		failures++;
	}

	/* Reports the failures. */
	if (failures != 0) {
		printf("route-select-host-test: FAIL (%u)\n", failures);
		return 1;
	}

	/* Succeeded. */
	printf("route-select-host-test: PASS\n");
	return 0;
}

/* The device stubs: a reference is counted, and only a live device gives one. */
int
net_device_ref_live(
	struct net_device *device)
{
	int live;

	/* Whether the model says the device is live. */
	live = 0;
	if (device == &wired)
		live = wired_live;
	else if (device == &wired_second)
		live = wired_second_live;
	else if (device == &wlan)
		live = wlan_live;
	if (!live)
		return 0;

	/* Succeeded: one more reference. */
	references++;
	return 1;
}

/* Gives a reference back. */
void
net_device_release(
	struct net_device *device)
{
	/* Nothing to give back for no device. */
	if (device == NULL)
		return;

	/* One reference fewer. */
	references--;
}

/* Tells whether a device is up with carrier: the model's live devices are. */
int
net_device_running(
	const struct net_device *device)
{
	/* Whether the model says the device is live. */
	if (device == &wired)
		return wired_live;

	/* The second wired device's state. */
	if (device == &wired_second)
		return wired_second_live;

	/* The wireless device's state. */
	if (device == &wlan)
		return wlan_live;

	/* A device the model does not know cannot send. */
	return 0;
}

/* Finds a live device by its interface index, with a reference. */
struct net_device *
net_device_find_by_index_ref(
	unsigned ifindex)
{
	struct net_device *device;
	int live;

	/* The device of the index. */
	device = NULL;
	if (ifindex == wired.ifindex)
		device = &wired;
	else if (ifindex == wlan.ifindex)
		device = &wlan;
	if (device == NULL)
		return NULL;

	/* Only a live one. */
	live = net_device_ref_live(device);
	if (!live)
		return NULL;

	/* Succeeded: the device, with a reference. */
	return device;
}

/* Finds the device that holds an address. */
int
inet_address_ifindex(
	uint32_t address,
	unsigned *ifindex)
{
	/* The cable's address. */
	*ifindex = 0;
	if (address != 0 && address == wired_holds && wired_live) {
		*ifindex = wired.ifindex;
		return 0;
	}

	/* The Wi-Fi's address. */
	if (address != 0 && address == wlan_holds && wlan_live) {
		*ifindex = wlan.ifindex;
		return 0;
	}

	/* No live interface holds it. */
	return EADDRNOTAVAIL;
}

/* The route ioctls are not under test. */
int
copyin(
	uintptr_t source,
	void *destination,
	size_t size)
{
	(void)source;
	(void)destination;
	(void)size;

	/* Refuses every copy. */
	return EFAULT;
}

/* The route ioctls are not under test. */
int
copyout(
	const void *source,
	uintptr_t destination,
	size_t size)
{
	(void)source;
	(void)destination;
	(void)size;

	/* Refuses every copy. */
	return EFAULT;
}

/* Empties the table and makes every device live with its address. */
static void
model_reset(
	void)
{
	/* Every device back, live. */
	wired_live = 1;
	wired_second_live = 1;
	wlan_live = 1;
	memset(&wired, 0, sizeof(wired));
	memset(&wired_second, 0, sizeof(wired_second));
	memset(&wlan, 0, sizeof(wlan));
	strcpy(wired.name, "ue0");
	wired.ifindex = 2;
	strcpy(wired_second.name, "em0");
	wired_second.ifindex = 4;
	strcpy(wlan.name, "wlan0");
	wlan.ifindex = 3;
	wlan.capabilities = NET_DEVICE_CAP_WLAN;
	wired_holds = WIRED_ADDRESS;
	wlan_holds = WLAN_ADDRESS;

	/* An empty table, which gives back the references of the routes it had. */
	route_init();
}

/* Adds a route the model needs. */
static void
model_add(
	uint32_t network,
	uint32_t netmask,
	uint32_t gateway,
	struct net_device *device)
{
	unsigned flags;
	int error;

	/* A connected route without a gateway, a gateway route with one. */
	flags = RTF_UP | RTF_CONNECTED;
	if (gateway != 0)
		flags = RTF_UP | RTF_GATEWAY;
	error = route_add_flags(network, netmask, gateway, device, flags);
	if (error != 0) {
		printf("FAIL: adding a route through %s: error %d\n", device->name, error);
		failures++;
	}
}

/* Checks the device a lookup found, and gives its reference back. */
static void
expect(
	const char *name,
	int error,
	const struct net_route *route,
	const struct net_device *device)
{
	const char *found;

	/* What the lookup found. */
	found = "nothing";
	if (error == 0 && route->device != NULL)
		found = route->device->name;

	/* The verdict. */
	if (error != 0 || route->device != device) {
		printf("FAIL: %s: %s (error %d), expected %s\n", name, found, error, device->name);
		failures++;
	} else {
		printf("ok: %s: %s\n", name, found);
	}

	/* Gives the reference back. */
	if (error == 0)
		route_release((struct net_route *)route);
}

/* The Wi-Fi's connected route came first, and the cable's after: the cable is still chosen. */
static void
case_wired_after_wlan(
	void)
{
	struct net_route route;
	int error;

	/* Wi-Fi first, as when it connects at boot before the cable. */
	model_reset();
	model_add(SUBNET, SUBNET_MASK, 0, &wlan);
	model_add(SUBNET, SUBNET_MASK, 0, &wired);

	/* A peer on the subnet. */
	error = route_lookup_ref(PEER, &route);
	expect("Wi-Fi's route first, a peer on the subnet", error, &route, &wired);
}

/* The cable's connected route came first. */
static void
case_wired_before_wlan(
	void)
{
	struct net_route route;
	int error;

	/* The cable first. */
	model_reset();
	model_add(SUBNET, SUBNET_MASK, 0, &wired);
	model_add(SUBNET, SUBNET_MASK, 0, &wlan);

	/* A peer on the subnet. */
	error = route_lookup_ref(PEER, &route);
	expect("cable's route first, a peer on the subnet", error, &route, &wired);
}

/* An answer from an address leaves by the interface that holds it. */
static void
case_source(
	void)
{
	struct net_route route;
	int error;

	/* Both connected routes, Wi-Fi's first. */
	model_reset();
	model_add(SUBNET, SUBNET_MASK, 0, &wlan);
	model_add(SUBNET, SUBNET_MASK, 0, &wired);

	/* From the cable's address. */
	error = route_lookup_source_ref(PEER, WIRED_ADDRESS, &route);
	expect("from the cable's address", error, &route, &wired);

	/* From the Wi-Fi's address. */
	error = route_lookup_source_ref(PEER, WLAN_ADDRESS, &route);
	expect("from the Wi-Fi's address", error, &route, &wlan);

	/* From no address yet: as any lookup. */
	error = route_lookup_source_ref(PEER, 0, &route);
	expect("from no address", error, &route, &wired);

	/* From an address no interface holds any more: as any lookup. */
	error = route_lookup_source_ref(PEER, ADDRESS(10, 0, 30, 99), &route);
	expect("from an address that is gone", error, &route, &wired);
}

/* The interface of the source has no route to the peer: any route is taken. */
static void
case_source_fallback(
	void)
{
	struct net_route route;
	int error;

	/* The router only through Wi-Fi. */
	model_reset();
	model_add(SUBNET, SUBNET_MASK, 0, &wired);
	model_add(SUBNET, SUBNET_MASK, 0, &wlan);
	model_add(0, 0, ROUTER, &wlan);

	/* A peer past the router, from the cable's address. */
	error = route_lookup_source_ref(FAR_PEER, WIRED_ADDRESS, &route);
	expect("past the router only by Wi-Fi, from the cable's address", error, &route, &wlan);
}

/* A longer prefix wins over the kind of device. */
static void
case_longer_prefix(
	void)
{
	struct net_route route;
	int error;

	/* A /24 through Wi-Fi and the /16 through the cable. */
	model_reset();
	model_add(SUBNET, SUBNET_MASK, 0, &wired);
	model_add(ADDRESS(10, 0, 30, 0), ADDRESS(255, 255, 255, 0), 0, &wlan);

	/* A peer in the /24. */
	error = route_lookup_ref(ADDRESS(10, 0, 30, 5), &route);
	expect("a longer prefix through Wi-Fi", error, &route, &wlan);

	/* A peer only in the /16. */
	error = route_lookup_ref(PEER, &route);
	expect("only the /16 matches", error, &route, &wired);
}

/* Two wired routes to one prefix: the earlier stays, as before. */
static void
case_two_wired(
	void)
{
	struct net_route route;
	int error;

	/* Two cables to one subnet. */
	model_reset();
	model_add(SUBNET, SUBNET_MASK, 0, &wired_second);
	model_add(SUBNET, SUBNET_MASK, 0, &wired);

	/* The one added first. */
	error = route_lookup_ref(PEER, &route);
	expect("two cables, the earlier route", error, &route, &wired_second);
}

/* Wi-Fi alone, and the cable alone. */
static void
case_one_kind(
	void)
{
	struct net_route route;
	int error;

	/* Wi-Fi alone. */
	model_reset();
	model_add(SUBNET, SUBNET_MASK, 0, &wlan);
	error = route_lookup_ref(PEER, &route);
	expect("Wi-Fi alone", error, &route, &wlan);
	error = route_lookup_source_ref(PEER, WLAN_ADDRESS, &route);
	expect("Wi-Fi alone, from its address", error, &route, &wlan);

	/* The cable alone. */
	model_reset();
	model_add(SUBNET, SUBNET_MASK, 0, &wired);
	error = route_lookup_ref(PEER, &route);
	expect("cable alone", error, &route, &wired);
}

/* The cable's device is going away: the Wi-Fi's route is taken. */
static void
case_wired_going(
	void)
{
	struct net_route route;
	int error;

	/* Both routes, and then the cable unplugged before its route is removed. */
	model_reset();
	model_add(SUBNET, SUBNET_MASK, 0, &wlan);
	model_add(SUBNET, SUBNET_MASK, 0, &wired);
	wired_live = 0;

	/* A peer on the subnet. */
	error = route_lookup_ref(PEER, &route);
	expect("cable going away", error, &route, &wlan);

	/* From the cable's address, which no live interface holds now. */
	error = route_lookup_source_ref(PEER, WIRED_ADDRESS, &route);
	expect("cable going away, from its address", error, &route, &wlan);
	wired_live = 1;
}
