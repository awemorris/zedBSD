/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of icmp6_raw_sends() in icmp.c: checks empty registry, IPv4
 * raw sockets, open unbound raw ICMPv6 sockets, sockets bound to another
 * local address, sockets connected to another peer, and argument direction.
 *
 *   clang -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *      -fno-sanitize-recover=all -Iinclude -Isrc -Isrc/kern/net -I. \
 *      tests/icmp6-raw-path-mtu-host-test.c src/kern/net/in6.c \
 *      -Wl,--unresolved-symbols=ignore-all -no-pie \
 *      -o build/tmp/icmp6-raw-path-mtu-host-test
 */

#include "src/kern/net/inet-socket.c"
#include "src/kern/net/icmp.c"

#include <stdio.h>
#include <stdlib.h>

/* Fake network device used by inet-socket.c interface checks. */
static struct net_device fake_device;

/* Test counters and spinlock balance counter. */
static int test_cases;
static int test_failures;
static int test_lock_depth;

static void address_make(struct in6_addr *address, unsigned host);
static struct sockaddr_in6 sockaddr6_make(const struct in6_addr *address);
static struct socket *make_raw_socket(int family);
static int do_bind(struct socket *socket, const void *address, socklen_t length);
static int do_connect(struct socket *socket, const void *address, socklen_t length);
static void check_eq(const char *name, int got, int want);

/*
 * Runs all raw ICMPv6 sender matching checks.
 */
int
main(
	void)
{
	struct in6_addr local1;
	struct in6_addr local2;
	struct in6_addr peer1;
	struct in6_addr peer2;
	struct sockaddr_in6 addr_local1;
	struct sockaddr_in6 addr_peer1;
	struct socket *sock_v4;
	struct socket *sock_open;
	struct socket *sock_bound;
	struct socket *sock_conn;
	struct socket *sock_both;

	/* Initializes interface state and raw socket registry. */
	fake_device.ifindex = 1U;
	interfaces[0].device = &fake_device;
	interfaces[0].address = 0x7f000001U;
	interfaces[0].netmask = 0xff000000U;
	icmp_sockets = NULL;

	address_make(&local1, 1U);
	address_make(&local2, 2U);
	address_make(&peer1, 10U);
	address_make(&peer2, 11U);
	addr_local1 = sockaddr6_make(&local1);
	addr_peer1 = sockaddr6_make(&peer1);

	/* No raw socket open. */
	check_eq("empty registry", icmp6_raw_sends(&local1, &peer1), 0);

	/* IPv4 raw socket does not match IPv6. */
	sock_v4 = make_raw_socket(AF_INET);
	check_eq("ipv4 raw socket ignored", icmp6_raw_sends(&local1, &peer1), 0);

	/* Unbound, unconnected raw ICMPv6 socket matches any pair. */
	sock_open = make_raw_socket(AF_INET6);
	check_eq("open raw icmp6 matches", icmp6_raw_sends(&local1, &peer1), 1);
	check_eq("open raw icmp6 matches other pair", icmp6_raw_sends(&local2, &peer2), 1);
	sock_open->ops->close(sock_open);
	check_eq("closed raw icmp6 no longer matches", icmp6_raw_sends(&local1, &peer1), 0);

	/* Raw ICMPv6 socket bound to local1 matches only source local1. */
	sock_bound = make_raw_socket(AF_INET6);
	check_eq("bind local1", do_bind(sock_bound, &addr_local1, sizeof(addr_local1)), 0);
	check_eq("bound raw matches local1", icmp6_raw_sends(&local1, &peer1), 1);
	check_eq("bound raw matches any peer", icmp6_raw_sends(&local1, &peer2), 1);
	check_eq("bound raw rejects local2", icmp6_raw_sends(&local2, &peer1), 0);
	sock_bound->ops->close(sock_bound);

	/* Raw ICMPv6 socket connected to peer1 matches only destination peer1. */
	sock_conn = make_raw_socket(AF_INET6);
	check_eq("connect peer1", do_connect(sock_conn, &addr_peer1, sizeof(addr_peer1)), 0);
	check_eq("connected raw matches peer1", icmp6_raw_sends(&local1, &peer1), 1);
	check_eq("connected raw rejects peer2", icmp6_raw_sends(&local1, &peer2), 0);
	check_eq("connected raw rejects swapped direction", icmp6_raw_sends(&peer1, &local1), 0);
	sock_conn->ops->close(sock_conn);

	/* Raw ICMPv6 socket bound to local1 and connected to peer1 requires both. */
	sock_both = make_raw_socket(AF_INET6);
	check_eq("both bind local1", do_bind(sock_both, &addr_local1, sizeof(addr_local1)), 0);
	check_eq("both connect peer1", do_connect(sock_both, &addr_peer1, sizeof(addr_peer1)), 0);
	check_eq("both exact match", icmp6_raw_sends(&local1, &peer1), 1);
	check_eq("both wrong local", icmp6_raw_sends(&local2, &peer1), 0);
	check_eq("both wrong peer", icmp6_raw_sends(&local1, &peer2), 0);
	check_eq("both swapped rejected", icmp6_raw_sends(&peer1, &local1), 0);
	sock_both->ops->close(sock_both);
	sock_v4->ops->close(sock_v4);

	/* Checks spinlock balance and prints summary. */
	check_eq("spinlocks balanced", test_lock_depth, 0);
	printf("icmp6-raw-path-mtu: %d cases, %d failed\n", test_cases, test_failures);
	if (test_failures != 0) {
		printf("icmp6-raw-path-mtu: FAIL\n");
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("icmp6-raw-path-mtu: PASS\n");
	return 0;
}

/* Builds a 2001:db8::host address. */
static void
address_make(
	struct in6_addr *address,
	unsigned host)
{
	memset(address, 0, sizeof(*address));
	address->s6_addr[0] = 0x20U;
	address->s6_addr[1] = 0x01U;
	address->s6_addr[2] = 0x0dU;
	address->s6_addr[3] = 0xb8U;
	address->s6_addr[15] = (uint8_t)host;
}

/* Builds an AF_INET6 sockaddr with port 0. */
static struct sockaddr_in6
sockaddr6_make(
	const struct in6_addr *address)
{
	struct sockaddr_in6 result;

	memset(&result, 0, sizeof(result));
	result.sin6_family = AF_INET6;
	result.sin6_addr = *address;
	return result;
}

/* Creates a raw ICMP or ICMPv6 socket. */
static struct socket *
make_raw_socket(
	int family)
{
	struct socket *socket;
	int error;

	if (family == AF_INET6)
		error = inet6_create(SOCK_RAW, IPPROTO_ICMPV6, &socket);
	else
		error = inet_create(SOCK_RAW, IPPROTO_ICMP, &socket);
	if (error != 0)
		abort();
	return socket;
}

/* Invokes the socket's bind operation. */
static int
do_bind(
	struct socket *socket,
	const void *address,
	socklen_t length)
{
	return socket->ops->bind(socket, (const struct sockaddr *)address, length);
}

/* Invokes the socket's connect operation. */
static int
do_connect(
	struct socket *socket,
	const void *address,
	socklen_t length)
{
	return socket->ops->connect(socket, (const struct sockaddr *)address, length, 0U);
}

/* Checks an expected integer equality and logs failures. */
static void
check_eq(
	const char *name,
	int got,
	int want)
{
	test_cases++;
	if (got != want) {
		test_failures++;
		printf("FAIL: %s (got %d, want %d)\n", name, got, want);
	}
}

/*
 * Stubs for kernel symbols called by inet-socket.c and icmp.c.
 */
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
	test_lock_depth++;
	return 0UL;
}

void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long flags)
{
	(void)lock;
	(void)flags;
	test_lock_depth--;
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

int
ipv6_address_state(
	struct net_device *device,
	const struct in6_addr *address,
	unsigned *flags)
{
	(void)device;
	(void)address;
	*flags = 0U;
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
