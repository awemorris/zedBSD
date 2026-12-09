/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Route
 */

#ifndef KERN_KERN_NET_ROUTE_H
#define KERN_KERN_NET_ROUTE_H

#include <stdint.h>

struct net_device;

struct net_route {
	uint32_t network;
	uint32_t netmask;
	uint32_t gateway;
	struct net_device *device;
	unsigned flags;
};

void
route_init(void);
int
route_add(
	uint32_t network,
	uint32_t netmask,
	uint32_t gateway,
	struct net_device *device);
int
route_add_flags(
	uint32_t network,
	uint32_t netmask,
	uint32_t gateway,
	struct net_device *device,
	unsigned flags);
int
route_delete(
	uint32_t network,
	uint32_t netmask,
	struct net_device *device);
/*
 * Snapshot results own a device reference until route_release().
 */
int
route_lookup_ref(
	uint32_t destination,
	struct net_route *result);
int
route_lookup_device_ref(
	uint32_t destination,
	const struct net_device *device,
	struct net_route *result);
int
route_lookup_source_ref(
	uint32_t destination,
	uint32_t source,
	struct net_route *result);
int
route_get_ref(
	unsigned ordinal,
	struct net_route *result);
void
route_release(
	struct net_route *route);
void
route_purge_device(
	struct net_device *device);
int
route_ioctl(
	unsigned long request,
	uintptr_t argument);
/*
 * The changes of the table and of the interfaces' addresses, counted: a
 * lookup's result read with the count stands while route_generation()
 * returns the same value.  route_changed() counts one (the interfaces'
 * code calls it when an address changes).
 */
void
route_changed(void);
unsigned long
route_generation(void);

#endif
