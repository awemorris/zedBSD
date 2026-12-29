/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of tcp6_path_mtu_quotes_segment() in tcp.c: checks sequence
 * boundaries, 32-bit sequence wrap, empty flight, port and address
 * matching, connection states, independence from net.tcp.pmtud, and
 * socket reference and lock balance.
 *
 *   clang -std=gnu11 -O1 -g -Wall -Wextra -Werror \
 *      -fsanitize=address,undefined -fno-sanitize-recover=all \
 *      -ffreestanding -fno-builtin -nostdinc \
 *      -isystem "$(clang -print-resource-dir)/include" \
 *      -DKERN_UAPI_NATIVE -DKERN_KCRT_NATIVE \
 *      -DHAL_ARCH_X86_64 -DHAL_BOARD_PCAT -DKERN_USER_ABI_LP64 \
 *      -Iinclude -Isrc -Isrc/kern/net -I. \
 *      tests/tcp6-path-mtu-host-test.c src/kern/net/in6.c \
 *      -Wl,--unresolved-symbols=ignore-all -no-pie \
 *      -o build/tmp/tcp6-path-mtu-host-test
 */

#include "src/kern/net/tcp.c"

/* Host C library functions called by this test under -nostdinc. */
extern int printf(const char *format, ...);
extern void abort(void);
extern void *memset(void *destination, int value, size_t count);
extern void *memcpy(void *destination, const void *source, size_t count);

/* Test counters, reference tracking and spinlock balance. */
static int test_cases;
static int test_failures;
static int test_lock_depth;
static int test_tryref_calls;
static int test_release_calls;

static void address_make(struct in6_addr *address, unsigned host);
static void check_eq(const char *name, int got, int want);
static void init_endpoint(struct tcp_endpoint *endpoint, const struct in6_addr *local, const struct in6_addr *remote, uint16_t local_port, uint16_t remote_port, enum tcp_state state, uint32_t una, uint32_t send_max);
static void test_sequence_boundaries_and_wrap(void);
static void test_addresses_ports_and_family(void);
static void test_states_and_pmtud_switch(void);
static void test_closing_refcount(void);

/*
 * Runs all TCP IPv6 path MTU quoting checks.
 */
int
main(
	void)
{
	/* Starts with an empty registry. */
	tcp_sockets = NULL;
	tcp_pmtud_enabled = 1U;

	/* Runs every scenario. */
	test_sequence_boundaries_and_wrap();
	test_addresses_ports_and_family();
	test_states_and_pmtud_switch();
	test_closing_refcount();

	/* Checks overall lock and reference balance. */
	check_eq("spinlocks balanced", test_lock_depth, 0);
	check_eq("references balanced", test_tryref_calls - test_release_calls, 0);

	/* Reports the summary line. */
	printf("tcp6-path-mtu: %d cases, %d failed\n", test_cases, test_failures);
	if (test_failures != 0) {
		printf("tcp6-path-mtu: FAIL\n");
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("tcp6-path-mtu: PASS\n");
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

/* Initializes one IPv6 TCP endpoint in memory for direct registry testing. */
static void
init_endpoint(
	struct tcp_endpoint *endpoint,
	const struct in6_addr *local,
	const struct in6_addr *remote,
	uint16_t local_port,
	uint16_t remote_port,
	enum tcp_state state,
	uint32_t una,
	uint32_t send_max)
{
	memset(endpoint, 0, sizeof(*endpoint));
	endpoint->tcp.inet.socket.family = AF_INET6;
	endpoint->tcp.inet.socket.type = SOCK_STREAM;
	endpoint->tcp.inet.socket.protocol = IPPROTO_TCP;
	refcount_init(&endpoint->tcp.inet.socket.refs, 1U);
	endpoint->tcp.inet.family = AF_INET6;
	endpoint->tcp.inet.local6 = *local;
	endpoint->tcp.inet.remote6 = *remote;
	endpoint->tcp.inet.local_port = local_port;
	endpoint->tcp.inet.remote_port = remote_port;
	endpoint->tcp.inet.inet_flags = INET_SOCKET_BOUND | INET_SOCKET_CONNECTED;
	endpoint->tcp.state = state;
	endpoint->tcp.send_unacknowledged = una;
	endpoint->tcp.send_next = send_max;
	endpoint->tcp.send_max = send_max;
}

/* Checks sequence number boundaries, 2^32 wrap, and empty flight. */
static void
test_sequence_boundaries_and_wrap(
	void)
{
	struct tcp_endpoint endpoint;
	struct in6_addr local;
	struct in6_addr peer;

	address_make(&local, 1U);
	address_make(&peer, 2U);
	init_endpoint(&endpoint, &local, &peer, 40000U, 443U, TCP_ESTABLISHED, 1000U, 2000U);
	tcp_sockets = &endpoint;

	/* Standard boundaries: [SND.UNA, send_max). */
	check_eq("seq una - 1", tcp6_path_mtu_quotes_segment(&local, &peer, 40000U, 443U, 999U), 0);
	check_eq("seq una", tcp6_path_mtu_quotes_segment(&local, &peer, 40000U, 443U, 1000U), 1);
	check_eq("seq send_max - 1", tcp6_path_mtu_quotes_segment(&local, &peer, 40000U, 443U, 1999U), 1);
	check_eq("seq send_max", tcp6_path_mtu_quotes_segment(&local, &peer, 40000U, 443U, 2000U), 0);

	/* Wrap across 2^32: [0xfffffff0, 0x00000010). */
	endpoint.tcp.send_unacknowledged = 0xfffffff0U;
	endpoint.tcp.send_next = 0x00000010U;
	endpoint.tcp.send_max = 0x00000010U;
	check_eq("wrap una - 1", tcp6_path_mtu_quotes_segment(&local, &peer, 40000U, 443U, 0xffffffefU), 0);
	check_eq("wrap una", tcp6_path_mtu_quotes_segment(&local, &peer, 40000U, 443U, 0xfffffff0U), 1);
	check_eq("wrap 0xffffffff", tcp6_path_mtu_quotes_segment(&local, &peer, 40000U, 443U, 0xffffffffU), 1);
	check_eq("wrap 0x00000000", tcp6_path_mtu_quotes_segment(&local, &peer, 40000U, 443U, 0x00000000U), 1);
	check_eq("wrap send_max - 1", tcp6_path_mtu_quotes_segment(&local, &peer, 40000U, 443U, 0x0000000fU), 1);
	check_eq("wrap send_max", tcp6_path_mtu_quotes_segment(&local, &peer, 40000U, 443U, 0x00000010U), 0);

	/* Nothing in flight (SND.UNA == send_max): always false. */
	endpoint.tcp.send_unacknowledged = 5000U;
	endpoint.tcp.send_next = 5000U;
	endpoint.tcp.send_max = 5000U;
	check_eq("empty flight una - 1", tcp6_path_mtu_quotes_segment(&local, &peer, 40000U, 443U, 4999U), 0);
	check_eq("empty flight una", tcp6_path_mtu_quotes_segment(&local, &peer, 40000U, 443U, 5000U), 0);
	check_eq("empty flight una + 1", tcp6_path_mtu_quotes_segment(&local, &peer, 40000U, 443U, 5001U), 0);

	/* Reference count returned to 1. */
	check_eq("refcount intact", (int)refcount_load(&endpoint.tcp.inet.socket.refs), 1);
	tcp_sockets = NULL;
}

/* Checks port, address, wildcard local address, IPv4, and mapped socket matching. */
static void
test_addresses_ports_and_family(
	void)
{
	struct tcp_endpoint endpoint;
	struct in6_addr any;
	struct in6_addr local;
	struct in6_addr other_local;
	struct in6_addr peer;
	struct in6_addr other_peer;

	address_make(&any, 0U);
	address_make(&local, 1U);
	address_make(&other_local, 3U);
	address_make(&peer, 2U);
	address_make(&other_peer, 4U);
	init_endpoint(&endpoint, &local, &peer, 41000U, 8080U, TCP_ESTABLISHED, 100U, 200U);
	tcp_sockets = &endpoint;

	/* Port and address mismatches. */
	check_eq("wrong source port", tcp6_path_mtu_quotes_segment(&local, &peer, 41001U, 8080U, 150U), 0);
	check_eq("wrong destination port", tcp6_path_mtu_quotes_segment(&local, &peer, 41000U, 8081U, 150U), 0);
	check_eq("swapped ports", tcp6_path_mtu_quotes_segment(&local, &peer, 8080U, 41000U, 150U), 0);
	check_eq("wrong source addr", tcp6_path_mtu_quotes_segment(&other_local, &peer, 41000U, 8080U, 150U), 0);
	check_eq("wrong destination addr", tcp6_path_mtu_quotes_segment(&local, &other_peer, 41000U, 8080U, 150U), 0);
	check_eq("swapped addrs", tcp6_path_mtu_quotes_segment(&peer, &local, 41000U, 8080U, 150U), 0);

	/* Wildcard local6 matches any local source address. */
	endpoint.tcp.inet.local6 = any;
	check_eq("wildcard local6 matches", tcp6_path_mtu_quotes_segment(&other_local, &peer, 41000U, 8080U, 150U), 1);

	/* IPv4-mapped and AF_INET endpoints never match an IPv6 query. */
	endpoint.tcp.inet.local6 = local;
	endpoint.tcp.inet.mapped = 1U;
	check_eq("mapped socket ignored", tcp6_path_mtu_quotes_segment(&local, &peer, 41000U, 8080U, 150U), 0);
	endpoint.tcp.inet.mapped = 0U;
	endpoint.tcp.inet.family = AF_INET;
	check_eq("ipv4 socket ignored", tcp6_path_mtu_quotes_segment(&local, &peer, 41000U, 8080U, 150U), 0);

	tcp_sockets = NULL;
}

/* Checks pre-handshake state exclusions, post-handshake acceptance, and net.tcp.pmtud = 0. */
static void
test_states_and_pmtud_switch(
	void)
{
	struct tcp_endpoint endpoint;
	struct in6_addr local;
	struct in6_addr peer;

	address_make(&local, 1U);
	address_make(&peer, 2U);
	init_endpoint(&endpoint, &local, &peer, 42000U, 443U, TCP_ESTABLISHED, 100U, 200U);
	tcp_sockets = &endpoint;

	/* Handshake and inactive states are rejected (and listeners release their reference). */
	endpoint.tcp.state = TCP_LISTEN;
	check_eq("state LISTEN", tcp6_path_mtu_quotes_segment(&local, &peer, 42000U, 443U, 150U), 0);
	check_eq("listener refcount released", (int)refcount_load(&endpoint.tcp.inet.socket.refs), 1);

	endpoint.tcp.state = TCP_CLOSED;
	check_eq("state CLOSED", tcp6_path_mtu_quotes_segment(&local, &peer, 42000U, 443U, 150U), 0);

	endpoint.tcp.state = TCP_SYN_SENT;
	check_eq("state SYN_SENT", tcp6_path_mtu_quotes_segment(&local, &peer, 42000U, 443U, 150U), 0);

	endpoint.tcp.state = TCP_SYN_RECEIVED;
	check_eq("state SYN_RECEIVED", tcp6_path_mtu_quotes_segment(&local, &peer, 42000U, 443U, 150U), 0);

	/* Post-handshake states accept an in-flight sequence number. */
	endpoint.tcp.state = TCP_ESTABLISHED;
	check_eq("state ESTABLISHED", tcp6_path_mtu_quotes_segment(&local, &peer, 42000U, 443U, 150U), 1);

	endpoint.tcp.state = TCP_FIN_WAIT_1;
	check_eq("state FIN_WAIT_1", tcp6_path_mtu_quotes_segment(&local, &peer, 42000U, 443U, 150U), 1);

	endpoint.tcp.state = TCP_CLOSE_WAIT;
	check_eq("state CLOSE_WAIT", tcp6_path_mtu_quotes_segment(&local, &peer, 42000U, 443U, 150U), 1);

	/* net.tcp.pmtud = 0 does not disable IPv6 path MTU quoting. */
	tcp_pmtud_enabled = 0U;
	endpoint.tcp.state = TCP_ESTABLISHED;
	check_eq("pmtud=0 still true for ipv6", tcp6_path_mtu_quotes_segment(&local, &peer, 42000U, 443U, 150U), 1);
	tcp_pmtud_enabled = 1U;

	tcp_sockets = NULL;
}

/* Checks that a socket whose refcount is already 0 is skipped cleanly. */
static void
test_closing_refcount(
	void)
{
	struct tcp_endpoint endpoint;
	struct in6_addr local;
	struct in6_addr peer;

	address_make(&local, 1U);
	address_make(&peer, 2U);
	init_endpoint(&endpoint, &local, &peer, 43000U, 443U, TCP_ESTABLISHED, 100U, 200U);
	refcount_init(&endpoint.tcp.inet.socket.refs, 0U);
	tcp_sockets = &endpoint;

	/* socket_tryref() fails on a closing socket, so lookup returns NULL. */
	check_eq("closing socket returns 0", tcp6_path_mtu_quotes_segment(&local, &peer, 43000U, 443U, 150U), 0);
	check_eq("closing socket refcount stays 0", (int)refcount_load(&endpoint.tcp.inet.socket.refs), 0);

	tcp_sockets = NULL;
}

/*
 * Stubs for kernel symbols called by tcp_lookup() and tcp6_path_mtu_quotes_segment().
 */
void *
kern_memset(
	void *destination,
	int value,
	size_t count)
{
	return memset(destination, value, count);
}

void *
kern_memcpy(
	void *destination,
	const void *source,
	size_t count)
{
	return memcpy(destination, source, count);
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

int
socket_tryref(
	struct socket *socket)
{
	int acquired;

	acquired = refcount_tryget(&socket->refs);
	if (!acquired)
		return 0;
	test_tryref_calls++;
	return 1;
}

void
socket_release(
	struct socket *socket)
{
	if (refcount_load(&socket->refs) == 0U)
		abort();
	(void)refcount_put(&socket->refs);
	test_release_calls++;
}

int
inet_socket_accepts_ipv6(
	const struct inet_socket *inet)
{
	if (inet->family != AF_INET6 || inet->mapped != 0U)
		return 0;
	return 1;
}

int
inet_socket_accepts_ipv4(
	const struct inet_socket *inet)
{
	if (inet->family == AF_INET)
		return 1;
	if (inet->family == AF_INET6 && !inet->v6only &&
	    (inet->mapped != 0U || in6_is_unspecified(&inet->local6)))
		return 1;
	return 0;
}
