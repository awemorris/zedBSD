/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of udp6_path_mtu_quotes_datagram() in udp.c: checks connected
 * and bound IPv6 UDP sockets, wildcard and specific local addresses, peer
 * mismatches, multiple sockets sharing a port, IPv4 sockets, IPv4-mapped
 * sockets, and port 0.
 *
 *   clang -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *      -fno-sanitize-recover=all -Iinclude -Isrc -Isrc/kern/net -I. \
 *      tests/udp6-path-mtu-host-test.c src/kern/net/in6.c \
 *      -Wl,--unresolved-symbols=ignore-all -no-pie \
 *      -o build/tmp/udp6-path-mtu-host-test
 */

#include "src/kern/net/inet-socket.c"
#include "src/kern/net/udp.c"

#include <stdio.h>
#include <stdlib.h>

/* Fake network device used by inet-socket.c interface checks. */
static struct net_device fake_device;

/* Test counters and spinlock balance counter. */
static int test_cases;
static int test_failures;
static int test_lock_depth;

static void address_make(struct in6_addr *address, unsigned host);
static struct sockaddr_in6 sockaddr6_make(const struct in6_addr *address, uint16_t port);
static struct sockaddr_in6 sockaddr6_mapped(uint16_t port);
static struct sockaddr_in sockaddr4_make(uint16_t port);
static struct socket *make_socket(int family, unsigned reuse, unsigned v6only);
static int do_bind(struct socket *socket, const void *address, socklen_t length);
static int do_connect(struct socket *socket, const void *address, socklen_t length);
static void check_eq(const char *name, int got, int want);
static void test_empty_and_port_zero(void);
static void test_bound_sockets(void);
static void test_connected_sockets(void);
static void test_ipv4_and_mapped(void);

/*
 * Runs all UDP IPv6 path MTU quoting checks.
 */
int
main(
	void)
{
	/* Initializes one IPv4 interface for IPv4 and mapped socket binds. */
	fake_device.ifindex = 1U;
	interfaces[0].device = &fake_device;
	interfaces[0].address = 0x7f000001U;
	interfaces[0].netmask = 0xff000000U;
	udp_sockets = NULL;
	next_ephemeral = UDP_EPHEMERAL_FIRST;

	/* Runs every scenario. */
	test_empty_and_port_zero();
	test_bound_sockets();
	test_connected_sockets();
	test_ipv4_and_mapped();

	/* Verifies spinlock balance. */
	check_eq("spinlocks balanced", test_lock_depth, 0);

	/* Reports the summary line. */
	printf("udp6-path-mtu: %d cases, %d failed\n", test_cases, test_failures);
	if (test_failures != 0) {
		printf("udp6-path-mtu: FAIL\n");
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("udp6-path-mtu: PASS\n");
	return 0;
}

/* Builds a 2001:db8::host address (0 gives ::). */
static void
address_make(
	struct in6_addr *address,
	unsigned host)
{
	memset(address, 0, sizeof(*address));
	if (host == 0U)
		return;
	address->s6_addr[0] = 0x20U;
	address->s6_addr[1] = 0x01U;
	address->s6_addr[2] = 0x0dU;
	address->s6_addr[3] = 0xb8U;
	address->s6_addr[15] = (uint8_t)host;
}

/* Builds an AF_INET6 sockaddr for address and port. */
static struct sockaddr_in6
sockaddr6_make(
	const struct in6_addr *address,
	uint16_t port)
{
	struct sockaddr_in6 result;

	memset(&result, 0, sizeof(result));
	result.sin6_family = AF_INET6;
	result.sin6_port = net_htons(port);
	result.sin6_addr = *address;
	return result;
}

/* Builds an IPv4-mapped ::ffff:127.0.0.1 sockaddr_in6. */
static struct sockaddr_in6
sockaddr6_mapped(
	uint16_t port)
{
	struct sockaddr_in6 result;

	memset(&result, 0, sizeof(result));
	result.sin6_family = AF_INET6;
	result.sin6_port = net_htons(port);
	result.sin6_addr.s6_addr[10] = 0xffU;
	result.sin6_addr.s6_addr[11] = 0xffU;
	result.sin6_addr.s6_addr[12] = 127U;
	result.sin6_addr.s6_addr[15] = 1U;
	return result;
}

/* Builds a 127.0.0.1 sockaddr_in. */
static struct sockaddr_in
sockaddr4_make(
	uint16_t port)
{
	struct sockaddr_in result;

	memset(&result, 0, sizeof(result));
	result.sin_family = AF_INET;
	result.sin_port = net_htons(port);
	result.sin_addr.s_addr = net_htonl(0x7f000001U);
	return result;
}

/* Creates a UDP socket of family with the requested options. */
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
	if (error != 0)
		abort();
	socket->reuse_address = reuse;
	if (family == AF_INET6)
		udp_endpoint(socket)->inet.v6only = v6only;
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

/* Checks empty registry and unbound port 0 rejection. */
static void
test_empty_and_port_zero(
	void)
{
	struct in6_addr local;
	struct in6_addr peer;
	struct socket *unbound;

	address_make(&local, 1U);
	address_make(&peer, 2U);

	/* Empty registry matches nothing. */
	check_eq("empty registry", udp6_path_mtu_quotes_datagram(&local, &peer, 50000U, 53U), 0);

	/* Unbound IPv6 socket has local_port 0 and must not match source port 0. */
	unbound = make_socket(AF_INET6, 0U, 0U);
	check_eq("port 0 source refused with unbound socket", udp6_path_mtu_quotes_datagram(&local, &peer, 0U, 53U), 0);
	unbound->ops->close(unbound);
}

/* Checks unconnected sockets bound to :: and to a specific IPv6 address. */
static void
test_bound_sockets(
	void)
{
	struct in6_addr any;
	struct in6_addr local1;
	struct in6_addr local2;
	struct in6_addr peer;
	struct sockaddr_in6 bind_any;
	struct sockaddr_in6 bind_one;
	struct socket *sock_any;
	struct socket *sock_one;

	address_make(&any, 0U);
	address_make(&local1, 1U);
	address_make(&local2, 2U);
	address_make(&peer, 10U);

	/* Unconnected socket bound to :: on port 53000. */
	sock_any = make_socket(AF_INET6, 0U, 0U);
	bind_any = sockaddr6_make(&any, 53000U);
	check_eq("bind ::", do_bind(sock_any, &bind_any, sizeof(bind_any)), 0);
	check_eq("bound :: matches local1", udp6_path_mtu_quotes_datagram(&local1, &peer, 53000U, 53U), 1);
	check_eq("bound :: matches local2", udp6_path_mtu_quotes_datagram(&local2, &peer, 53000U, 443U), 1);
	check_eq("bound :: wrong local port", udp6_path_mtu_quotes_datagram(&local1, &peer, 53001U, 53U), 0);
	check_eq("bound :: destination port 0 refused", udp6_path_mtu_quotes_datagram(&local1, &peer, 53000U, 0U), 0);

	/* Unconnected socket bound to specific address local1 on port 53010. */
	sock_one = make_socket(AF_INET6, 0U, 1U);
	bind_one = sockaddr6_make(&local1, 53010U);
	check_eq("bind local1", do_bind(sock_one, &bind_one, sizeof(bind_one)), 0);
	check_eq("bound local1 matches local1", udp6_path_mtu_quotes_datagram(&local1, &peer, 53010U, 53U), 1);
	check_eq("bound local1 rejects local2", udp6_path_mtu_quotes_datagram(&local2, &peer, 53010U, 53U), 0);

	/* Cleans up sockets. */
	sock_any->ops->close(sock_any);
	sock_one->ops->close(sock_one);
}

/* Checks connected IPv6 UDP sockets, peer mismatches, and shared local ports. */
static void
test_connected_sockets(
	void)
{
	struct in6_addr local1;
	struct in6_addr local2;
	struct in6_addr peer1;
	struct in6_addr peer2;
	struct in6_addr peer3;
	struct sockaddr_in6 addr_local;
	struct sockaddr_in6 addr_peer1;
	struct sockaddr_in6 addr_peer2;
	struct socket *sock1;
	struct socket *sock2;

	address_make(&local1, 1U);
	address_make(&local2, 2U);
	address_make(&peer1, 20U);
	address_make(&peer2, 21U);
	address_make(&peer3, 22U);

	/* Connects sock1 from local1:53020 to peer1:443. */
	sock1 = make_socket(AF_INET6, 1U, 1U);
	addr_local = sockaddr6_make(&local1, 53020U);
	addr_peer1 = sockaddr6_make(&peer1, 443U);
	check_eq("connect sock1 bind", do_bind(sock1, &addr_local, sizeof(addr_local)), 0);
	check_eq("connect sock1 connect", do_connect(sock1, &addr_peer1, sizeof(addr_peer1)), 0);

	/* Exact match succeeds; any address or port mismatch fails. */
	check_eq("connected exact match", udp6_path_mtu_quotes_datagram(&local1, &peer1, 53020U, 443U), 1);
	check_eq("connected wrong remote port", udp6_path_mtu_quotes_datagram(&local1, &peer1, 53020U, 444U), 0);
	check_eq("connected wrong remote addr", udp6_path_mtu_quotes_datagram(&local1, &peer2, 53020U, 443U), 0);
	check_eq("connected wrong local addr", udp6_path_mtu_quotes_datagram(&local2, &peer1, 53020U, 443U), 0);
	check_eq("connected wrong local port", udp6_path_mtu_quotes_datagram(&local1, &peer1, 53021U, 443U), 0);

	/* Adds a second connected socket on the same local port for peer2:8443. */
	sock2 = make_socket(AF_INET6, 1U, 1U);
	addr_peer2 = sockaddr6_make(&peer2, 8443U);
	check_eq("connect sock2 bind", do_bind(sock2, &addr_local, sizeof(addr_local)), 0);
	check_eq("connect sock2 connect", do_connect(sock2, &addr_peer2, sizeof(addr_peer2)), 0);
	check_eq("shared port matches first peer", udp6_path_mtu_quotes_datagram(&local1, &peer1, 53020U, 443U), 1);
	check_eq("shared port matches second peer", udp6_path_mtu_quotes_datagram(&local1, &peer2, 53020U, 8443U), 1);
	check_eq("shared port rejects third peer", udp6_path_mtu_quotes_datagram(&local1, &peer3, 53020U, 443U), 0);

	/* Cleans up sockets. */
	sock1->ops->close(sock1);
	sock2->ops->close(sock2);
}

/* Checks IPv4 and IPv4-mapped IPv6 sockets never match IPv6 datagram queries. */
static void
test_ipv4_and_mapped(
	void)
{
	struct in6_addr any;
	struct in6_addr local;
	struct in6_addr peer;
	struct sockaddr_in addr4;
	struct sockaddr_in6 addr_any;
	struct sockaddr_in6 addr_mapped;
	struct socket *sock_v4;
	struct socket *sock_mapped_bind;
	struct socket *sock_mapped_conn;

	address_make(&any, 0U);
	address_make(&local, 1U);
	address_make(&peer, 30U);

	/* IPv4 socket bound to port 53030. */
	sock_v4 = make_socket(AF_INET, 0U, 0U);
	addr4 = sockaddr4_make(53030U);
	check_eq("v4 bind", do_bind(sock_v4, &addr4, sizeof(addr4)), 0);
	check_eq("v4 socket ignored", udp6_path_mtu_quotes_datagram(&local, &peer, 53030U, 53U), 0);

	/* IPv6 socket bound to IPv4-mapped ::ffff:127.0.0.1 on port 53040. */
	sock_mapped_bind = make_socket(AF_INET6, 0U, 0U);
	addr_mapped = sockaddr6_mapped(53040U);
	check_eq("mapped bind", do_bind(sock_mapped_bind, &addr_mapped, sizeof(addr_mapped)), 0);
	check_eq("mapped bound socket ignored", udp6_path_mtu_quotes_datagram(&local, &peer, 53040U, 53U), 0);

	/* IPv6 socket bound to :: on port 53041 then connected to ::ffff:127.0.0.1. */
	sock_mapped_conn = make_socket(AF_INET6, 0U, 0U);
	addr_any = sockaddr6_make(&any, 53041U);
	addr_mapped = sockaddr6_mapped(53U);
	check_eq("mapped conn bind", do_bind(sock_mapped_conn, &addr_any, sizeof(addr_any)), 0);
	check_eq("mapped conn connect", do_connect(sock_mapped_conn, &addr_mapped, sizeof(addr_mapped)), 0);
	check_eq("mapped connected socket ignored", udp6_path_mtu_quotes_datagram(&local, &peer, 53041U, 53U), 0);

	/* Cleans up sockets. */
	sock_v4->ops->close(sock_v4);
	sock_mapped_bind->ops->close(sock_mapped_bind);
	sock_mapped_conn->ops->close(sock_mapped_conn);
}

/*
 * Stubs for kernel symbols called by inet-socket.c and udp.c.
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
	*flags = 0U;
	return 0;
}

int
ipv6_route_source(
	struct net_device *device,
	const struct in6_addr *destination,
	struct in6_addr *source,
	unsigned *mtu)
{
	(void)device;
	(void)destination;
	address_make(source, 1U);
	if (mtu != NULL)
		*mtu = 1500U;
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
