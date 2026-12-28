/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of UDP's bind conflict rule: a bind under SO_REUSEADDR leaves
 * the connected sockets on the port alone; every other bind of an address
 * and port a socket holds is refused, and so is an ephemeral port choice
 * of a port a connected socket holds.
 *
 *   cc -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *      -I include -I src/kern/net -I . \
 *      tests/udp-bind-reuse-host-test.c src/kern/net/in6.c \
 *      -Wl,--unresolved-symbols=ignore-all -no-pie \
 *      -o build/tmp/udp-bind-reuse-host-test
 *
 * The test includes the kernel's inet-socket.c and udp.c as they are,
 * stubs what the bind and connect paths call outside the two (the lock,
 * the allocator, the device, the route, the credential) and drives the
 * sockets through their operations.  The symbols of the paths it does
 * not take (packets, output) are left unresolved at link time.  It
 * prints one line a case and "udp-bind-reuse-host-test: PASS" at the end.
 */

#include "src/kern/net/inet-socket.c"
#include "src/kern/net/udp.c"

#include <stdio.h>
#include <stdlib.h>

static struct net_device fake_device;
static int failures;
static int cases;

/* Stubs of what the two files call outside themselves. */

void *
kern_calloc(
	size_t count,
	size_t size)
{
	return calloc(count, size);
}

void
kern_free(
	void *pointer)
{
	free(pointer);
}

void
spin_init(
	struct spinlock *lock,
	enum lock_rank rank,
	const char *name)
{
	(void)lock;
	(void)rank;
	(void)name;
}

unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	(void)lock;
	return 0;
}

void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long flags)
{
	(void)lock;
	(void)flags;
}

bool
hal_irq_disable(
	void)
{
	return false;
}

void
hal_irq_enable(
	void)
{
}

int
net_device_is_live(
	const struct net_device *device)
{
	(void)device;
	return 1;
}

struct net_device *
net_device_find_by_index_ref(
	unsigned ifindex)
{
	(void)ifindex;
	return &fake_device;
}

void
net_device_release(
	struct net_device *device)
{
	(void)device;
}

/* No route: a connect chooses no source address. */
int
route_lookup_ref(
	uint32_t destination,
	struct net_route *route)
{
	(void)destination;
	(void)route;
	return ENETUNREACH;
}

void
route_release(
	struct net_route *route)
{
	(void)route;
}

int
ipv6_address_state(
	struct net_device *device,
	const struct in6_addr *address,
	unsigned *flags)
{
	(void)device;
	(void)address;
	*flags = 0;
	return 0;
}

int
cred_is_superuser(
	const struct ucred *credential)
{
	(void)credential;
	return 1;
}

struct ucred *
cred_current_ref(
	void)
{
	return NULL;
}

void
cred_release(
	struct ucred *credential)
{
	(void)credential;
}

void
socket_init_object(
	struct socket *socket,
	int family,
	int type,
	int protocol,
	const struct socket_ops *ops)
{
	memset(socket, 0, sizeof(*socket));
	socket->family = family;
	socket->type = type;
	socket->protocol = protocol;
	socket->ops = ops;
}

/* Test helpers. */

/* Checks one case and prints its line. */
static void
check(
	const char *name,
	int got,
	int want)
{
	cases++;
	if (got != want)
		failures++;
	printf("%s: %s (got %d, want %d)\n", got == want ? "ok" : "FAIL",
	    name, got, want);
}

/* Makes a UDP socket of a family, with SO_REUSEADDR when asked. */
static struct socket *
make_socket(
	int family,
	unsigned reuse,
	unsigned v6only)
{
	struct socket *socket;
	int error;

	if (family == AF_INET6)
		error = inet6_create(SOCK_DGRAM, 0, &socket);
	else
		error = inet_create(SOCK_DGRAM, 0, &socket);
	if (error != 0) {
		printf("FAIL: socket create %d\n", error);
		exit(1);
	}
	socket->reuse_address = reuse;
	if (family == AF_INET6)
		udp_endpoint(socket)->inet.v6only = v6only;
	return socket;
}

/* A 127.0.0.1 IPv4 address and a port. */
static struct sockaddr_in
v4(
	uint16_t port)
{
	struct sockaddr_in address;

	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_port = net_htons(port);
	address.sin_addr.s_addr = net_htonl(0x7f000001U);
	return address;
}

/* The IPv6 address ::1, or ::ffff:127.0.0.1, and a port. */
static struct sockaddr_in6
v6(
	uint16_t port,
	int mapped)
{
	struct sockaddr_in6 address;

	memset(&address, 0, sizeof(address));
	address.sin6_family = AF_INET6;
	address.sin6_port = net_htons(port);
	if (mapped) {
		address.sin6_addr.s6_addr[10] = 0xff;
		address.sin6_addr.s6_addr[11] = 0xff;
		address.sin6_addr.s6_addr[12] = 127;
		address.sin6_addr.s6_addr[15] = 1;
	} else {
		address.sin6_addr.s6_addr[15] = 1;
	}
	return address;
}

static int
do_bind(
	struct socket *socket,
	const void *address,
	socklen_t length)
{
	return socket->ops->bind(socket, (const struct sockaddr *)address,
	    length);
}

static int
do_connect(
	struct socket *socket,
	const void *address,
	socklen_t length)
{
	return socket->ops->connect(socket, (const struct sockaddr *)address,
	    length, 0);
}

/* IPv4: the reported bug, then the cases that must stay refused. */
static void
test_ipv4(
	void)
{
	struct sockaddr_in local;
	struct sockaddr_in peer;
	struct socket *a;
	struct socket *c;

	local = v4(15300);
	peer = v4(15301);

	/* The bug: a connected, c under SO_REUSEADDR binds the same address. */
	a = make_socket(AF_INET, 1, 0);
	check("v4 bind a", do_bind(a, &local, sizeof(local)), 0);
	check("v4 connect a", do_connect(a, &peer, sizeof(peer)), 0);
	c = make_socket(AF_INET, 1, 0);
	check("v4 bind c over connected a (reuse)",
	    do_bind(c, &local, sizeof(local)), 0);

	/* A third socket now meets the unconnected c: refused. */
	{
		struct socket *d;

		d = make_socket(AF_INET, 1, 0);
		check("v4 bind d over unconnected c (reuse)",
		    do_bind(d, &local, sizeof(local)), EADDRINUSE);
	}

	/* Negative (ii): without SO_REUSEADDR the connected socket still blocks. */
	local = v4(15305);
	peer = v4(15306);
	a = make_socket(AF_INET, 1, 0);
	check("v4 bind a1", do_bind(a, &local, sizeof(local)), 0);
	check("v4 connect a1", do_connect(a, &peer, sizeof(peer)), 0);
	c = make_socket(AF_INET, 0, 0);
	check("v4 bind over connected a1 without reuse",
	    do_bind(c, &local, sizeof(local)), EADDRINUSE);

	/* Only the candidate's option counts, as on FreeBSD. */
	a = make_socket(AF_INET, 0, 0);
	local = v4(15310);
	check("v4 bind a2 no reuse", do_bind(a, &local, sizeof(local)), 0);
	peer = v4(15311);
	check("v4 connect a2", do_connect(a, &peer, sizeof(peer)), 0);
	c = make_socket(AF_INET, 1, 0);
	check("v4 bind c2 (reuse) over connected a2 (no reuse)",
	    do_bind(c, &local, sizeof(local)), 0);

	/* Negative (i): an unconnected socket on the address blocks. */
	a = make_socket(AF_INET, 1, 0);
	local = v4(15320);
	check("v4 bind a3", do_bind(a, &local, sizeof(local)), 0);
	c = make_socket(AF_INET, 1, 0);
	check("v4 bind c3 over unconnected a3 (reuse)",
	    do_bind(c, &local, sizeof(local)), EADDRINUSE);
}

/* IPv6 sockets: ::1, and IPv4-mapped on a socket that takes both. */
static void
test_ipv6(
	void)
{
	struct sockaddr_in6 local;
	struct sockaddr_in6 peer;
	struct socket *a;
	struct socket *c;

	/* ::1, IPV6_V6ONLY. */
	local = v6(15330, 0);
	peer = v6(15331, 0);
	a = make_socket(AF_INET6, 1, 1);
	check("v6 bind a", do_bind(a, &local, sizeof(local)), 0);
	check("v6 connect a", do_connect(a, &peer, sizeof(peer)), 0);
	c = make_socket(AF_INET6, 1, 1);
	check("v6 bind c over connected a (reuse)",
	    do_bind(c, &local, sizeof(local)), 0);
	local = v6(15335, 0);
	peer = v6(15336, 0);
	a = make_socket(AF_INET6, 1, 1);
	check("v6 bind a1", do_bind(a, &local, sizeof(local)), 0);
	check("v6 connect a1", do_connect(a, &peer, sizeof(peer)), 0);
	c = make_socket(AF_INET6, 0, 1);
	check("v6 bind over connected a1 without reuse",
	    do_bind(c, &local, sizeof(local)), EADDRINUSE);

	/* Unconnected: refused. */
	a = make_socket(AF_INET6, 1, 1);
	local = v6(15332, 0);
	check("v6 bind a2", do_bind(a, &local, sizeof(local)), 0);
	c = make_socket(AF_INET6, 1, 1);
	check("v6 bind c2 over unconnected a2 (reuse)",
	    do_bind(c, &local, sizeof(local)), EADDRINUSE);

	/* ::ffff:127.0.0.1, V6ONLY 0. */
	local = v6(15340, 1);
	peer = v6(15341, 1);
	a = make_socket(AF_INET6, 1, 0);
	check("v6 mapped bind a", do_bind(a, &local, sizeof(local)), 0);
	check("v6 mapped connect a", do_connect(a, &peer, sizeof(peer)), 0);
	c = make_socket(AF_INET6, 1, 0);
	check("v6 mapped bind c over connected a (reuse)",
	    do_bind(c, &local, sizeof(local)), 0);
	local = v6(15345, 1);
	peer = v6(15346, 1);
	a = make_socket(AF_INET6, 1, 0);
	check("v6 mapped bind a1", do_bind(a, &local, sizeof(local)), 0);
	check("v6 mapped connect a1", do_connect(a, &peer, sizeof(peer)), 0);
	c = make_socket(AF_INET6, 0, 0);
	check("v6 mapped bind over connected a1 without reuse",
	    do_bind(c, &local, sizeof(local)), EADDRINUSE);
}

/* An ephemeral port choice still avoids the port a connected socket holds. */
static void
test_ephemeral(
	void)
{
	struct sockaddr_in local;
	struct sockaddr_in peer;
	struct socket *a;
	struct socket *b;
	struct udp_endpoint *first;
	struct udp_endpoint *second;

	local = v4(0);
	peer = v4(15351);
	a = make_socket(AF_INET, 1, 0);
	check("ephemeral bind a", do_bind(a, &local, sizeof(local)), 0);
	check("ephemeral connect a", do_connect(a, &peer, sizeof(peer)), 0);
	first = udp_endpoint(a);

	/* Force the next choice onto the connected socket's port. */
	next_ephemeral = first->inet.local_port;
	b = make_socket(AF_INET, 1, 0);
	check("ephemeral bind b", do_bind(b, &local, sizeof(local)), 0);
	second = udp_endpoint(b);
	check("ephemeral port differs", second->inet.local_port !=
	    first->inet.local_port, 1);
}

int
main(void)
{
	/* The one fake interface, 127.0.0.1. */
	fake_device.ifindex = 1;
	interfaces[0].device = &fake_device;
	interfaces[0].address = 0x7f000001U;
	interfaces[0].netmask = 0xff000000U;

	udp_sockets = NULL;
	next_ephemeral = UDP_EPHEMERAL_FIRST;

	test_ipv4();
	test_ipv6();
	test_ephemeral();

	printf("udp-bind-reuse-host-test: %d cases, %d failed\n", cases, failures);
	if (failures != 0) {
		printf("udp-bind-reuse-host-test: FAIL\n");
		return 1;
	}
	printf("udp-bind-reuse-host-test: PASS\n");
	return 0;
}
