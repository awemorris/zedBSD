/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of IPv6 Packet Too Big handling in icmp6.c: checks quoted
 * packet validation, per-protocol verifier arguments, separate path MTU
 * tables for TCP and other protocols, minimum MTU handling, expiry and
 * table purge, using exact-sized heap packet buffers freed on drop.
 */

#include "icmp6.c"

/* Host C library functions called by this test under -nostdinc. */
extern int printf(const char *format, ...);
extern void *calloc(size_t count, size_t size);
extern void free(void *pointer);
extern void abort(void);
extern void *memcpy(void *destination, const void *source, size_t count);
extern void *memset(void *destination, int value, size_t count);

/* Virtual clock in milliseconds. */
static uint64_t test_now_ms;

/* Address recognized as local by ipv6_address_is_local(). */
static struct in6_addr test_local_address;

/* Counts of live heap packets and spinlock balance. */
static int test_packets_live;
static int test_lock_depth;

/* Recorded side effects from icmp6_too_big(). */
static unsigned test_route_changes;
static unsigned test_tcp_lowered_calls;
static struct in6_addr test_tcp_lowered_destination;
static unsigned test_tcp_lowered_mtu;

/* Verifier return controls and call records. */
static int test_tcp_answer;
static int test_udp_answer;
static int test_raw_answer;
static unsigned test_tcp_calls;
static unsigned test_udp_calls;
static unsigned test_raw_calls;
static struct in6_addr test_last_source;
static struct in6_addr test_last_destination;
static uint16_t test_last_source_port;
static uint16_t test_last_destination_port;
static uint32_t test_last_sequence;

/* Test pass and failure counters. */
static unsigned test_cases;
static unsigned test_failures;

static void address_make(struct in6_addr *address, unsigned host);
static void reset_state(void);
static void reset_calls(void);
static void check_eq(const char *name, unsigned got, unsigned want);
static struct packet_buf *ptb_packet_make(uint32_t mtu, uint8_t version, uint16_t payload_length, uint8_t next_header, const struct in6_addr *source, const struct in6_addr *destination, const uint8_t *upper, size_t upper_length);
static void feed_ptb(struct packet_buf *packet);
static void test_tcp_accepted(void);
static void test_udp_and_echo_accepted(void);
static void test_table_precedence(void);
static void test_verifiers_refuse(void);
static void test_rejected_before_verifiers(void);
static void test_minimum_and_no_raise(void);
static void test_expiry(void);
static void test_table_isolation_and_purge(void);

/*
 * Runs all ICMPv6 path MTU test scenarios.
 */
int
main(
	void)
{
	/* Runs every scenario in order. */
	test_tcp_accepted();
	test_udp_and_echo_accepted();
	test_table_precedence();
	test_verifiers_refuse();
	test_rejected_before_verifiers();
	test_minimum_and_no_raise();
	test_expiry();
	test_table_isolation_and_purge();

	/* Checks that every packet was freed and every lock was released. */
	check_eq("all packet buffers freed", (unsigned)test_packets_live, 0U);
	check_eq("all spinlocks balanced", (unsigned)test_lock_depth, 0U);

	/* Reports the summary line. */
	printf("icmp6-path-mtu: %u cases, %u failed\n", test_cases, test_failures);
	if (test_failures != 0U) {
		printf("icmp6-path-mtu: FAIL\n");
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("icmp6-path-mtu: PASS\n");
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
	address->s6_addr[14] = (uint8_t)(host >> 8);
	address->s6_addr[15] = (uint8_t)host;
}

/* Clears verifier and notification counters. */
static void
reset_calls(
	void)
{
	test_route_changes = 0U;
	test_tcp_lowered_calls = 0U;
	memset(&test_tcp_lowered_destination, 0, sizeof(test_tcp_lowered_destination));
	test_tcp_lowered_mtu = 0U;
	test_tcp_calls = 0U;
	test_udp_calls = 0U;
	test_raw_calls = 0U;
	memset(&test_last_source, 0, sizeof(test_last_source));
	memset(&test_last_destination, 0, sizeof(test_last_destination));
	test_last_source_port = 0U;
	test_last_destination_port = 0U;
	test_last_sequence = 0U;
}

/* Reinitializes icmp6 state and test globals. */
static void
reset_state(
	void)
{
	test_now_ms = 1000U;
	address_make(&test_local_address, 1U);
	test_tcp_answer = 0;
	test_udp_answer = 0;
	test_raw_answer = 0;
	reset_calls();
	icmp6_init();
}

/* Checks an expected unsigned equality and logs failures. */
static void
check_eq(
	const char *name,
	unsigned got,
	unsigned want)
{
	test_cases++;
	if (got != want) {
		test_failures++;
		printf("FAIL: %s (got %u, want %u)\n", name, got, want);
	}
}

/*
 * Allocates an exact-sized heap packet holding an outer IPv6 header, an
 * ICMPv6 Packet Too Big header, a quoted IPv6 header, and upper_length
 * bytes past the quoted IPv6 header.
 */
static struct packet_buf *
ptb_packet_make(
	uint32_t mtu,
	uint8_t version,
	uint16_t payload_length,
	uint8_t next_header,
	const struct in6_addr *source,
	const struct in6_addr *destination,
	const uint8_t *upper,
	size_t upper_length)
{
	struct packet_buf *packet;
	struct icmp6_wire *message;
	struct ipv6_wire *inner;
	uint8_t *storage;
	size_t icmp_length;
	size_t total;

	/* Allocates exact storage so ASan detects reads beyond packet->length. */
	icmp_length = sizeof(*message) + sizeof(*inner) + upper_length;
	total = IPV6_HEADER_LENGTH + icmp_length;
	packet = calloc(1U, sizeof(*packet));
	storage = calloc(1U, total);
	if (packet == NULL || storage == NULL)
		abort();
	test_packets_live++;

	/* Positions packet->data directly after the outer IPv6 header. */
	packet->storage = storage;
	packet->data = storage + IPV6_HEADER_LENGTH;
	packet->capacity = total;
	packet->length = icmp_length;
	packet->l3_offset = 0U;
	packet->l3_length = total;

	/* Fills the ICMPv6 Packet Too Big header. */
	message = (struct icmp6_wire *)packet->data;
	message->type = ICMP6_PACKET_TOO_BIG;
	message->code = 0U;
	wire_put32(message->data, mtu);

	/* Fills the quoted IPv6 header. */
	inner = (struct ipv6_wire *)(message + 1);
	inner->version_class_flow[0] = (uint8_t)(version << 4);
	wire_put16(inner->payload_length, payload_length);
	inner->next_header = next_header;
	inner->hop_limit = 64U;
	memcpy(inner->source, source->s6_addr, 16U);
	memcpy(inner->destination, destination->s6_addr, 16U);

	/* Copies the quoted upper-layer bytes when present. */
	if (upper != NULL && upper_length != 0U)
		memcpy(packet->data + sizeof(*message) + sizeof(*inner), upper, upper_length);

	/* Succeeded: caller hands the packet to icmp6_input(). */
	return packet;
}

/* Feeds a Packet Too Big through icmp6_input() from a router to the local host. */
static void
feed_ptb(
	struct packet_buf *packet)
{
	struct in6_addr router;

	address_make(&router, 200U);
	(void)icmp6_input(packet, &router, &test_local_address);
}

/* Verifies an accepted TCP Packet Too Big updates both views and notifies TCP. */
static void
test_tcp_accepted(
	void)
{
	struct in6_addr peer;
	struct packet_buf *packet;
	uint8_t upper[8];
	int same;

	reset_state();
	address_make(&peer, 10U);
	test_tcp_answer = 1;

	/* Builds a quoted TCP header with ports 44321 -> 443 and sequence 0x12345678. */
	wire_put16(upper, 44321U);
	wire_put16(upper + 2, 443U);
	wire_put32(upper + 4, 0x12345678U);
	packet = ptb_packet_make(1280U, 6U, 1460U, IPPROTO_TCP, &test_local_address, &peer, upper, sizeof(upper));
	feed_ptb(packet);

	/* Checks verifier call and argument direction. */
	check_eq("tcp accepted: tcp verifier called once", test_tcp_calls, 1U);
	check_eq("tcp accepted: udp verifier not called", test_udp_calls, 0U);
	check_eq("tcp accepted: raw verifier not called", test_raw_calls, 0U);
	same = in6_equal(&test_last_source, &test_local_address);
	check_eq("tcp accepted: source address passed", (unsigned)same, 1U);
	same = in6_equal(&test_last_destination, &peer);
	check_eq("tcp accepted: destination address passed", (unsigned)same, 1U);
	check_eq("tcp accepted: source port passed", test_last_source_port, 44321U);
	check_eq("tcp accepted: destination port passed", test_last_destination_port, 443U);
	check_eq("tcp accepted: sequence passed", test_last_sequence, 0x12345678U);

	/* Checks both TCP and non-TCP lookups see 1280 and TCP was notified. */
	check_eq("tcp accepted: tcp path mtu", icmp6_path_mtu(&peer, 1500U, IPPROTO_TCP), 1280U);
	check_eq("tcp accepted: udp path mtu", icmp6_path_mtu(&peer, 1500U, IPPROTO_UDP), 1280U);
	check_eq("tcp accepted: icmpv6 path mtu", icmp6_path_mtu(&peer, 1500U, IPPROTO_ICMPV6), 1280U);
	check_eq("tcp accepted: route_changed called once", test_route_changes, 1U);
	check_eq("tcp accepted: tcp6_path_mtu_lowered called once", test_tcp_lowered_calls, 1U);
	same = in6_equal(&test_tcp_lowered_destination, &peer);
	check_eq("tcp accepted: lowered destination matches", (unsigned)same, 1U);
	check_eq("tcp accepted: lowered mtu matches", test_tcp_lowered_mtu, 1280U);
}

/* Verifies accepted UDP and echo request messages update only the non-TCP table. */
static void
test_udp_and_echo_accepted(
	void)
{
	struct in6_addr udp_peer;
	struct in6_addr echo_peer;
	struct packet_buf *packet;
	uint8_t upper[8];
	int same;

	reset_state();
	address_make(&udp_peer, 20U);
	address_make(&echo_peer, 21U);
	test_udp_answer = 1;
	test_raw_answer = 1;

	/* Feeds an accepted UDP Packet Too Big. */
	wire_put16(upper, 53000U);
	wire_put16(upper + 2, 53U);
	wire_put32(upper + 4, 0U);
	packet = ptb_packet_make(1360U, 6U, 1460U, IPPROTO_UDP, &test_local_address, &udp_peer, upper, sizeof(upper));
	feed_ptb(packet);

	/* Checks UDP verifier arguments and table isolation. */
	check_eq("udp accepted: udp verifier called once", test_udp_calls, 1U);
	check_eq("udp accepted: tcp verifier not called", test_tcp_calls, 0U);
	check_eq("udp accepted: raw verifier not called", test_raw_calls, 0U);
	same = in6_equal(&test_last_source, &test_local_address);
	check_eq("udp accepted: source address passed", (unsigned)same, 1U);
	same = in6_equal(&test_last_destination, &udp_peer);
	check_eq("udp accepted: destination address passed", (unsigned)same, 1U);
	check_eq("udp accepted: source port passed", test_last_source_port, 53000U);
	check_eq("udp accepted: destination port passed", test_last_destination_port, 53U);
	check_eq("udp accepted: udp path mtu lowered", icmp6_path_mtu(&udp_peer, 1500U, IPPROTO_UDP), 1360U);
	check_eq("udp accepted: icmpv6 path mtu lowered", icmp6_path_mtu(&udp_peer, 1500U, IPPROTO_ICMPV6), 1360U);
	check_eq("udp accepted: tcp path mtu unchanged", icmp6_path_mtu(&udp_peer, 1500U, IPPROTO_TCP), 1500U);
	check_eq("udp accepted: route_changed not called", test_route_changes, 0U);
	check_eq("udp accepted: tcp6_path_mtu_lowered not called", test_tcp_lowered_calls, 0U);

	/* Feeds an accepted ICMPv6 Echo Request Packet Too Big. */
	reset_calls();
	memset(upper, 0, sizeof(upper));
	upper[0] = ICMP6_ECHO_REQUEST;
	packet = ptb_packet_make(1320U, 6U, 1460U, IPPROTO_ICMPV6, &test_local_address, &echo_peer, upper, sizeof(upper));
	feed_ptb(packet);

	/* Checks raw verifier arguments and table isolation. */
	check_eq("echo accepted: raw verifier called once", test_raw_calls, 1U);
	check_eq("echo accepted: tcp verifier not called", test_tcp_calls, 0U);
	check_eq("echo accepted: udp verifier not called", test_udp_calls, 0U);
	same = in6_equal(&test_last_source, &test_local_address);
	check_eq("echo accepted: source address passed", (unsigned)same, 1U);
	same = in6_equal(&test_last_destination, &echo_peer);
	check_eq("echo accepted: destination address passed", (unsigned)same, 1U);
	check_eq("echo accepted: icmpv6 path mtu lowered", icmp6_path_mtu(&echo_peer, 1500U, IPPROTO_ICMPV6), 1320U);
	check_eq("echo accepted: udp path mtu lowered", icmp6_path_mtu(&echo_peer, 1500U, IPPROTO_UDP), 1320U);
	check_eq("echo accepted: tcp path mtu unchanged", icmp6_path_mtu(&echo_peer, 1500U, IPPROTO_TCP), 1500U);
	check_eq("echo accepted: route_changed not called", test_route_changes, 0U);
	check_eq("echo accepted: tcp6_path_mtu_lowered not called", test_tcp_lowered_calls, 0U);
}

/* Verifies non-TCP takes the smaller of both tables while TCP reads only TCP's. */
static void
test_table_precedence(
	void)
{
	struct in6_addr peer;
	struct packet_buf *packet;
	uint8_t upper[8];

	reset_state();
	address_make(&peer, 25U);
	test_tcp_answer = 1;
	test_udp_answer = 1;
	memset(upper, 0, sizeof(upper));
	wire_put16(upper, 10000U);
	wire_put16(upper + 2, 20000U);

	/* TCP learns 1400, then UDP learns 1300. */
	packet = ptb_packet_make(1400U, 6U, 1460U, IPPROTO_TCP, &test_local_address, &peer, upper, sizeof(upper));
	feed_ptb(packet);
	packet = ptb_packet_make(1300U, 6U, 1460U, IPPROTO_UDP, &test_local_address, &peer, upper, sizeof(upper));
	feed_ptb(packet);
	check_eq("precedence: tcp keeps 1400", icmp6_path_mtu(&peer, 1500U, IPPROTO_TCP), 1400U);
	check_eq("precedence: udp takes min 1300", icmp6_path_mtu(&peer, 1500U, IPPROTO_UDP), 1300U);

	/* TCP learns 1280: both TCP and UDP now see 1280. */
	reset_calls();
	packet = ptb_packet_make(1280U, 6U, 1460U, IPPROTO_TCP, &test_local_address, &peer, upper, sizeof(upper));
	feed_ptb(packet);
	check_eq("precedence: tcp lowered to 1280", icmp6_path_mtu(&peer, 1500U, IPPROTO_TCP), 1280U);
	check_eq("precedence: udp takes min 1280", icmp6_path_mtu(&peer, 1500U, IPPROTO_UDP), 1280U);
	check_eq("precedence: route_changed called", test_route_changes, 1U);
	check_eq("precedence: tcp6_path_mtu_lowered called", test_tcp_lowered_calls, 1U);
}

/* Verifies that false answers from all three verifiers leave tables untouched. */
static void
test_verifiers_refuse(
	void)
{
	struct in6_addr peer;
	struct packet_buf *packet;
	uint8_t upper[8];

	reset_state();
	address_make(&peer, 30U);
	memset(upper, 0, sizeof(upper));
	wire_put16(upper, 12345U);
	wire_put16(upper + 2, 80U);

	/* TCP refused. */
	packet = ptb_packet_make(1280U, 6U, 1460U, IPPROTO_TCP, &test_local_address, &peer, upper, sizeof(upper));
	feed_ptb(packet);
	check_eq("refused tcp: verifier called", test_tcp_calls, 1U);
	check_eq("refused tcp: tcp mtu unchanged", icmp6_path_mtu(&peer, 1500U, IPPROTO_TCP), 1500U);
	check_eq("refused tcp: udp mtu unchanged", icmp6_path_mtu(&peer, 1500U, IPPROTO_UDP), 1500U);
	check_eq("refused tcp: no route change", test_route_changes, 0U);
	check_eq("refused tcp: no tcp notify", test_tcp_lowered_calls, 0U);

	/* UDP refused. */
	reset_calls();
	packet = ptb_packet_make(1280U, 6U, 1460U, IPPROTO_UDP, &test_local_address, &peer, upper, sizeof(upper));
	feed_ptb(packet);
	check_eq("refused udp: verifier called", test_udp_calls, 1U);
	check_eq("refused udp: udp mtu unchanged", icmp6_path_mtu(&peer, 1500U, IPPROTO_UDP), 1500U);
	check_eq("refused udp: no route change", test_route_changes, 0U);

	/* Echo request refused. */
	reset_calls();
	upper[0] = ICMP6_ECHO_REQUEST;
	packet = ptb_packet_make(1280U, 6U, 1460U, IPPROTO_ICMPV6, &test_local_address, &peer, upper, sizeof(upper));
	feed_ptb(packet);
	check_eq("refused echo: verifier called", test_raw_calls, 1U);
	check_eq("refused echo: icmpv6 mtu unchanged", icmp6_path_mtu(&peer, 1500U, IPPROTO_ICMPV6), 1500U);
	check_eq("refused echo: no route change", test_route_changes, 0U);
}

/* Verifies malformed or ineligible messages are discarded before calling verifiers. */
static void
test_rejected_before_verifiers(
	void)
{
	static const uint8_t extension_headers[] = {
		IPV6_NEXT_HOPOPTS,
		IPV6_NEXT_ROUTING,
		IPV6_NEXT_FRAGMENT,
		IPV6_NEXT_DSTOPTS,
		IPV6_NEXT_NONE
	};
	static const uint8_t ignored_icmp_types[] = {
		ICMP6_ECHO_REPLY,
		ICMP6_NEIGHBOR_SOLICITATION,
		ICMP6_MLD2_REPORT
	};
	struct in6_addr foreign;
	struct in6_addr peer;
	struct packet_buf *packet;
	struct icmp6_wire *message;
	uint8_t *storage;
	uint8_t upper[8];
	unsigned index;

	reset_state();
	address_make(&foreign, 99U);
	address_make(&peer, 40U);
	test_tcp_answer = 1;
	test_udp_answer = 1;
	test_raw_answer = 1;
	memset(upper, 0, sizeof(upper));
	wire_put16(upper, 11111U);
	wire_put16(upper + 2, 22222U);

	/* Non-local quoted source address. */
	packet = ptb_packet_make(1280U, 6U, 1460U, IPPROTO_TCP, &foreign, &peer, upper, sizeof(upper));
	feed_ptb(packet);

	/* Non-IPv6 version in quoted header. */
	packet = ptb_packet_make(1280U, 4U, 1460U, IPPROTO_TCP, &test_local_address, &peer, upper, sizeof(upper));
	feed_ptb(packet);
	packet = ptb_packet_make(1280U, 0U, 1460U, IPPROTO_TCP, &test_local_address, &peer, upper, sizeof(upper));
	feed_ptb(packet);

	/* MTU larger than and equal to the quoted packet length (40 + payload). */
	packet = ptb_packet_make(1280U, 6U, 20U, IPPROTO_TCP, &test_local_address, &peer, upper, sizeof(upper));
	feed_ptb(packet);
	packet = ptb_packet_make(1280U, 6U, 1240U, IPPROTO_TCP, &test_local_address, &peer, upper, sizeof(upper));
	feed_ptb(packet);
	packet = ptb_packet_make(1400U, 6U, 1360U, IPPROTO_UDP, &test_local_address, &peer, upper, sizeof(upper));
	feed_ptb(packet);

	/* Quoted upper-layer header too short: 7 bytes and 0 bytes (exact heap allocations). */
	packet = ptb_packet_make(1280U, 6U, 1460U, IPPROTO_TCP, &test_local_address, &peer, upper, 7U);
	feed_ptb(packet);
	packet = ptb_packet_make(1280U, 6U, 1460U, IPPROTO_TCP, &test_local_address, &peer, NULL, 0U);
	feed_ptb(packet);

	/* Truncated message shorter than the quoted IPv6 header itself. */
	packet = calloc(1U, sizeof(*packet));
	storage = calloc(1U, IPV6_HEADER_LENGTH + 20U);
	if (packet == NULL || storage == NULL)
		abort();
	test_packets_live++;
	packet->storage = storage;
	packet->data = storage + IPV6_HEADER_LENGTH;
	packet->capacity = IPV6_HEADER_LENGTH + 20U;
	packet->length = 20U;
	packet->l3_offset = 0U;
	packet->l3_length = IPV6_HEADER_LENGTH + 20U;
	message = (struct icmp6_wire *)packet->data;
	message->type = ICMP6_PACKET_TOO_BIG;
	wire_put32(message->data, 1280U);
	feed_ptb(packet);

	/* Extension headers and No Next Header. */
	for (index = 0U; index < sizeof(extension_headers) / sizeof(extension_headers[0]); index++) {
		packet = ptb_packet_make(1280U, 6U, 1460U, extension_headers[index], &test_local_address, &peer, upper, sizeof(upper));
		feed_ptb(packet);
	}

	/* ICMPv6 types other than Echo Request. */
	for (index = 0U; index < sizeof(ignored_icmp_types) / sizeof(ignored_icmp_types[0]); index++) {
		upper[0] = ignored_icmp_types[index];
		packet = ptb_packet_make(1280U, 6U, 1460U, IPPROTO_ICMPV6, &test_local_address, &peer, upper, sizeof(upper));
		feed_ptb(packet);
	}

	/* Verifies none of these invoked any verifier or changed the tables. */
	check_eq("pre-check: tcp verifier calls", test_tcp_calls, 0U);
	check_eq("pre-check: udp verifier calls", test_udp_calls, 0U);
	check_eq("pre-check: raw verifier calls", test_raw_calls, 0U);
	check_eq("pre-check: tcp path mtu unchanged", icmp6_path_mtu(&peer, 1500U, IPPROTO_TCP), 1500U);
	check_eq("pre-check: udp path mtu unchanged", icmp6_path_mtu(&peer, 1500U, IPPROTO_UDP), 1500U);
	check_eq("pre-check: route_changed not called", test_route_changes, 0U);
	check_eq("pre-check: tcp6_path_mtu_lowered not called", test_tcp_lowered_calls, 0U);
}

/* Verifies MTU below 1280 is discarded, 1280 is accepted, and larger MTUs do not raise estimates. */
static void
test_minimum_and_no_raise(
	void)
{
	struct in6_addr peer;
	struct packet_buf *packet;
	uint8_t upper[8];

	reset_state();
	address_make(&peer, 50U);
	test_tcp_answer = 1;
	test_udp_answer = 1;
	memset(upper, 0, sizeof(upper));
	wire_put16(upper, 10001U);
	wire_put16(upper + 2, 443U);

	/* MTU 1279 and 0 are discarded before calling verifiers. */
	packet = ptb_packet_make(1279U, 6U, 1460U, IPPROTO_TCP, &test_local_address, &peer, upper, sizeof(upper));
	feed_ptb(packet);
	packet = ptb_packet_make(0U, 6U, 1460U, IPPROTO_TCP, &test_local_address, &peer, upper, sizeof(upper));
	feed_ptb(packet);
	check_eq("min mtu: 1279/0 do not call verifier", test_tcp_calls, 0U);
	check_eq("min mtu: path mtu stays 1500", icmp6_path_mtu(&peer, 1500U, IPPROTO_TCP), 1500U);

	/* Accepts 1350 for TCP. */
	packet = ptb_packet_make(1350U, 6U, 1460U, IPPROTO_TCP, &test_local_address, &peer, upper, sizeof(upper));
	feed_ptb(packet);
	check_eq("no raise: lowered to 1350", icmp6_path_mtu(&peer, 1500U, IPPROTO_TCP), 1350U);
	check_eq("no raise: route_changed once", test_route_changes, 1U);

	/* A larger (1400) or equal (1350) MTU does not raise or re-notify. */
	reset_calls();
	packet = ptb_packet_make(1400U, 6U, 1460U, IPPROTO_TCP, &test_local_address, &peer, upper, sizeof(upper));
	feed_ptb(packet);
	packet = ptb_packet_make(1350U, 6U, 1460U, IPPROTO_TCP, &test_local_address, &peer, upper, sizeof(upper));
	feed_ptb(packet);
	check_eq("no raise: stays 1350", icmp6_path_mtu(&peer, 1500U, IPPROTO_TCP), 1350U);
	check_eq("no raise: route_changed 0", test_route_changes, 0U);
	check_eq("no raise: tcp6_path_mtu_lowered 0", test_tcp_lowered_calls, 0U);

	/* Accepts exact boundary MTU 1280 for a 1281-byte packet (payload 1241). */
	reset_calls();
	packet = ptb_packet_make(1280U, 6U, 1241U, IPPROTO_TCP, &test_local_address, &peer, upper, sizeof(upper));
	feed_ptb(packet);
	check_eq("min mtu: 1280 accepted", icmp6_path_mtu(&peer, 1500U, IPPROTO_TCP), 1280U);
	check_eq("min mtu: route_changed once", test_route_changes, 1U);
	check_eq("min mtu: tcp6_path_mtu_lowered once", test_tcp_lowered_calls, 1U);
}

/* Verifies path MTU entries expire after 10 minutes (IPV6_PATH_MTU_MS). */
static void
test_expiry(
	void)
{
	struct in6_addr tcp_peer;
	struct in6_addr udp_peer;
	struct packet_buf *packet;
	uint8_t upper[8];

	reset_state();
	address_make(&tcp_peer, 60U);
	address_make(&udp_peer, 61U);
	test_tcp_answer = 1;
	test_udp_answer = 1;
	memset(upper, 0, sizeof(upper));

	/* Learns 1300 for TCP and 1320 for UDP at t = 1000 ms. */
	packet = ptb_packet_make(1300U, 6U, 1460U, IPPROTO_TCP, &test_local_address, &tcp_peer, upper, sizeof(upper));
	feed_ptb(packet);
	packet = ptb_packet_make(1320U, 6U, 1460U, IPPROTO_UDP, &test_local_address, &udp_peer, upper, sizeof(upper));
	feed_ptb(packet);

	/* Still active 1 ms before expiry. */
	test_now_ms = 1000U + IPV6_PATH_MTU_MS - 1U;
	check_eq("expiry: tcp live before deadline", icmp6_path_mtu(&tcp_peer, 1500U, IPPROTO_TCP), 1300U);
	check_eq("expiry: udp live before deadline", icmp6_path_mtu(&udp_peer, 1500U, IPPROTO_UDP), 1320U);

	/* Expired at exact deadline. */
	test_now_ms = 1000U + IPV6_PATH_MTU_MS;
	check_eq("expiry: tcp expired at deadline", icmp6_path_mtu(&tcp_peer, 1500U, IPPROTO_TCP), 1500U);
	check_eq("expiry: udp expired at deadline", icmp6_path_mtu(&udp_peer, 1500U, IPPROTO_UDP), 1500U);

	/* After expiry, a larger value (1400) is accepted again. */
	reset_calls();
	packet = ptb_packet_make(1400U, 6U, 1460U, IPPROTO_TCP, &test_local_address, &tcp_peer, upper, sizeof(upper));
	feed_ptb(packet);
	check_eq("expiry: larger mtu accepted after expiry", icmp6_path_mtu(&tcp_peer, 1500U, IPPROTO_TCP), 1400U);
	check_eq("expiry: route_changed on new entry", test_route_changes, 1U);
}

/* Verifies 17 UDP entries do not evict TCP entries and purge clears both tables. */
static void
test_table_isolation_and_purge(
	void)
{
	struct in6_addr tcp_peer;
	struct in6_addr udp_peer;
	struct packet_buf *packet;
	uint8_t upper[8];
	unsigned index;

	reset_state();
	address_make(&tcp_peer, 70U);
	test_tcp_answer = 1;
	test_udp_answer = 1;
	memset(upper, 0, sizeof(upper));

	/* Inserts one TCP entry. */
	packet = ptb_packet_make(1300U, 6U, 1460U, IPPROTO_TCP, &test_local_address, &tcp_peer, upper, sizeof(upper));
	feed_ptb(packet);

	/* Fills and overflows the non-TCP table with 17 distinct destinations. */
	for (index = 0U; index < ICMP6_PATHS_MAX + 1U; index++) {
		test_now_ms += 10U;
		address_make(&udp_peer, 100U + index);
		packet = ptb_packet_make(1340U, 6U, 1460U, IPPROTO_UDP, &test_local_address, &udp_peer, upper, sizeof(upper));
		feed_ptb(packet);
	}

	/* Checks the TCP entry survived intact while the oldest UDP entry was evicted. */
	check_eq("isolation: tcp entry kept", icmp6_path_mtu(&tcp_peer, 1500U, IPPROTO_TCP), 1300U);
	address_make(&udp_peer, 100U);
	check_eq("isolation: oldest udp entry evicted", icmp6_path_mtu(&udp_peer, 1500U, IPPROTO_UDP), 1500U);
	address_make(&udp_peer, 100U + ICMP6_PATHS_MAX);
	check_eq("isolation: newest udp entry kept", icmp6_path_mtu(&udp_peer, 1500U, IPPROTO_UDP), 1340U);

	/* Purge clears both tables. */
	icmp6_path_mtu_purge();
	check_eq("purge: tcp entry cleared", icmp6_path_mtu(&tcp_peer, 1500U, IPPROTO_TCP), 1500U);
	check_eq("purge: udp entry cleared", icmp6_path_mtu(&udp_peer, 1500U, IPPROTO_UDP), 1500U);
}

/*
 * Stubs for kernel symbols called by icmp6.c.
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

uint64_t
ipv6_now_ms(
	void)
{
	return test_now_ms;
}

int
ipv6_address_is_local(
	const struct in6_addr *address)
{
	int same;

	same = in6_equal(address, &test_local_address);
	if (!same)
		return 0;

	/* Succeeded: matches the configured local address. */
	return 1;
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
	return ENOENT;
}

int
ipv6_source_select(
	struct net_device *device,
	const struct in6_addr *destination,
	struct in6_addr *source)
{
	(void)device;
	(void)destination;
	*source = test_local_address;
	return 0;
}

int
ipv6_output(
	struct net_device *device,
	const struct in6_addr *source,
	const struct in6_addr *destination,
	uint8_t next_header,
	unsigned hop_limit,
	struct packet_buf *packet)
{
	(void)device;
	(void)source;
	(void)destination;
	(void)next_header;
	(void)hop_limit;
	packet_buf_free(packet);
	return 0;
}

uint16_t
net_checksum_pseudo6(
	const uint8_t *source,
	const uint8_t *destination,
	uint8_t next_header,
	const void *payload,
	size_t length)
{
	(void)source;
	(void)destination;
	(void)next_header;
	(void)payload;
	(void)length;
	return 0U;
}

void
icmp6_raw_deliver(
	struct packet_buf *packet,
	const struct in6_addr *source,
	const struct in6_addr *destination)
{
	(void)packet;
	(void)source;
	(void)destination;
}

void
mld6_input(
	struct packet_buf *packet,
	const struct in6_addr *source,
	const struct in6_addr *destination)
{
	(void)source;
	(void)destination;
	packet_buf_free(packet);
}

void
nd6_input(
	struct packet_buf *packet,
	const struct in6_addr *source,
	const struct in6_addr *destination,
	unsigned hop_limit)
{
	(void)source;
	(void)destination;
	(void)hop_limit;
	packet_buf_free(packet);
}

void
udp6_error(
	const struct in6_addr *source,
	const struct in6_addr *destination,
	uint16_t source_port,
	uint16_t destination_port,
	int error)
{
	(void)source;
	(void)destination;
	(void)source_port;
	(void)destination_port;
	(void)error;
}

void
tcp6_error(
	const struct in6_addr *source,
	const struct in6_addr *destination,
	uint16_t source_port,
	uint16_t destination_port,
	int error)
{
	(void)source;
	(void)destination;
	(void)source_port;
	(void)destination_port;
	(void)error;
}

struct packet_buf *
packet_buf_alloc(
	size_t headroom)
{
	(void)headroom;
	return NULL;
}

struct packet_buf *
packet_buf_alloc_for(
	size_t headroom,
	size_t payload,
	unsigned flags,
	int *error)
{
	(void)headroom;
	(void)payload;
	(void)flags;
	if (error != NULL)
		*error = ENOBUFS;
	return NULL;
}

void *
packet_buf_append(
	struct packet_buf *packet,
	size_t length)
{
	(void)packet;
	(void)length;
	return NULL;
}

void
packet_buf_free(
	struct packet_buf *packet)
{
	/* Frees both storage and descriptor so ASan detects post-free reads. */
	if (packet == NULL)
		return;
	test_packets_live--;
	free(packet->storage);
	free(packet);
}

void
net_device_ref(
	struct net_device *device)
{
	(void)device;
}

void
net_device_release(
	struct net_device *device)
{
	(void)device;
}

void
route_changed(
	void)
{
	test_route_changes++;
}

void
tcp6_path_mtu_lowered(
	const struct in6_addr *destination,
	unsigned mtu)
{
	test_tcp_lowered_calls++;
	test_tcp_lowered_destination = *destination;
	test_tcp_lowered_mtu = mtu;
}

int
tcp6_path_mtu_quotes_segment(
	const struct in6_addr *source,
	const struct in6_addr *destination,
	uint16_t source_port,
	uint16_t destination_port,
	uint32_t sequence)
{
	/* Verifies icmp6_lock is not held when calling into TCP. */
	check_eq("tcp verifier called unlocked", (unsigned)test_lock_depth, 0U);
	test_tcp_calls++;
	test_last_source = *source;
	test_last_destination = *destination;
	test_last_source_port = source_port;
	test_last_destination_port = destination_port;
	test_last_sequence = sequence;
	return test_tcp_answer;
}

int
udp6_path_mtu_quotes_datagram(
	const struct in6_addr *source,
	const struct in6_addr *destination,
	uint16_t source_port,
	uint16_t destination_port)
{
	/* Verifies icmp6_lock is not held when calling into UDP. */
	check_eq("udp verifier called unlocked", (unsigned)test_lock_depth, 0U);
	test_udp_calls++;
	test_last_source = *source;
	test_last_destination = *destination;
	test_last_source_port = source_port;
	test_last_destination_port = destination_port;
	return test_udp_answer;
}

int
icmp6_raw_sends(
	const struct in6_addr *source,
	const struct in6_addr *destination)
{
	/* Verifies icmp6_lock is not held when calling into ICMP. */
	check_eq("raw verifier called unlocked", (unsigned)test_lock_depth, 0U);
	test_raw_calls++;
	test_last_source = *source;
	test_last_destination = *destination;
	return test_raw_answer;
}
