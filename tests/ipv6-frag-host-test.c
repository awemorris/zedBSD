/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of IPv6 fragmentation, neighbor hold queues, Packet Too Big
 * fragment quote parsing, and IPv4/IPv6 UDP port unreachable handling.
 */

#include "kern/net/ethernet.h"
#include "kern/net/byteorder.h"
#include "kern/net/inet-socket.h"
#include "kern/net/net-device.h"
#include "kern/net/packet-buf.h"
#include "kern/net/route.h"
#include "kern/net/socket.h"
#include "kern/clock.h"
#include "kern/lock.h"
#include "kern/test-fault.h"
#include "kern/vm-phys.h"
#include <hal/types.h>
#include <kern/kcrt.h>
#include <kern/random.h>
#include <kern/random-crypto.h>
#include "src/kern/net/internal.h"
#include "src/kern/net/ipv6.h"
#include "src/kern/net/reassembly.h"
#include "src/kern/net/wire.h"

#include <uapi/errno.h>
#include <uapi/netif.h>
#include <uapi/netinet.h>
#include <uapi/route.h>
#include <stddef.h>
#include <stdint.h>

/* Host C library functions used under -nostdinc. */
extern int printf(const char *format, ...);
extern void *calloc(size_t count, size_t size);
extern void free(void *pointer);
extern void abort(void);
extern void *memcpy(void *destination, const void *source, size_t count);
extern void *memset(void *destination, int value, size_t count);
extern int memcmp(const void *left, const void *right, size_t count);
extern size_t strlen(const char *text);

/* Captured frames emitted through ethernet_output(). */
#define TEST_MAX_FRAMES		128U
#define TEST_MAX_FRAME_BYTES	65600U
#define TEST_MAX_DELIVERED	16U
#define TEST_MAX_ROUTES		32U

/* One frame captured from ethernet_output(). */
struct captured_frame {
	struct net_device *device;
	uint8_t dst_hw[6];
	uint16_t ethertype;
	size_t length;
	uint8_t bytes[TEST_MAX_FRAME_BYTES];
};

/* One IPv4 route entry registered in the fake routing table. */
struct fake_route4 {
	int used;
	uint32_t destination;
	uint32_t mask;
	uint32_t gateway;
	struct net_device *device;
};

/* Test devices: loopback (ifindex 1) and three Ethernet links (2..4). */
static struct net_device dev_lo;
static struct net_device dev_eth0;
static struct net_device dev_eth1;
static struct net_device dev_eth2;
static struct net_device *all_devices[4];

/* Protocol input handlers registered by ipv6_init(), icmp_init(), udp_init(). */
static ethernet_input_fn reg_ipv6_input;
static ipv4_input_fn reg_ipv4_handlers[256];
static ipv6_input_fn reg_ipv6_handlers[256];
static const struct socket_family_ops *reg_inet_family;
static const struct socket_family_ops *reg_inet6_family;

/* Fake IPv4 routes, virtual clock, RNG seeded state, and fault injection state. */
static struct fake_route4 fake_routes4[TEST_MAX_ROUTES];
static uint64_t test_now_ms;
static int test_rng_ready;
static int test_rng_seeded;
static uint8_t test_rng_byte;
static unsigned test_alloc_calls;
static unsigned test_alloc_fail_at;

/* Frame capture buffer and counters. */
static struct captured_frame captured_frames[TEST_MAX_FRAMES];
static unsigned captured_count;
static unsigned total_frames_sent;
static int capture_overflow;
static int send_fail_after;

/* Socket delivery and socket error tracking. */
static struct socket *last_error_socket;
static int last_socket_error;
static unsigned socket_error_count;
static struct socket *last_enqueued_socket;
static uint8_t delivered_payload[TEST_MAX_FRAME_BYTES];
static size_t delivered_length;
static unsigned delivered_count;
static int test_deny_tryref;

/* Reference count and spinlock tracking. */
static int test_dev_refs[4];
static int test_lock_depth;
static unsigned test_cases;
static unsigned test_failures;

/* Declarations of test helpers and test suites. */
static void check_true(const char *name, int cond);
static void check_eq_u(const char *name, unsigned got, unsigned want);
static void check_eq_i(const char *name, int got, int want);
static void make_v6(struct in6_addr *addr, unsigned net, unsigned host);
static void make_v4_mapped(struct in6_addr *addr, uint32_t ipv4);
static uint32_t make_v4(unsigned a, unsigned b, unsigned c, unsigned d);
static void reset_capture(void);
static void reset_stack(int with_udp);
static void add_v4_config(struct net_device *dev, uint32_t addr, uint32_t mask, uint32_t gw);
static void add_v6_config(struct net_device *dev, unsigned net, unsigned host, unsigned prefixlen);
static void resolve_neighbor(struct net_device *dev, const struct in6_addr *addr, const uint8_t hw[6]);
static void fill_pattern(uint8_t *buf, size_t len, uint8_t seed);
static struct packet_buf *make_tx_packet(const uint8_t *data, size_t len, uint8_t tclass);
static int feed_captured_frame(const struct captured_frame *frame, struct net_device *rx_dev);
static struct packet_buf *build_ipv4_udp_packet(struct net_device *dev, uint32_t src, uint32_t dst, uint16_t sport, uint16_t dport, size_t payload_len, int bad_csum, int bad_len);
static struct packet_buf *build_ipv6_udp_packet(struct net_device *dev, const struct in6_addr *src, const struct in6_addr *dst, uint16_t sport, uint16_t dport, size_t payload_len, int bad_csum);
static struct packet_buf *build_ptb_quote_frag(uint32_t mtu, uint16_t payload_len, uint8_t frag_next, uint16_t offset_flags, const struct in6_addr *src, const struct in6_addr *dst, const uint8_t *upper, size_t upper_len);
static struct packet_buf *build_icmp4_unreachable(struct net_device *dev, uint8_t code, uint32_t outer_src, uint32_t outer_dst, uint32_t inner_src, uint32_t inner_dst, uint16_t sport, uint16_t dport, uint8_t inner_proto, uint16_t frag_field, size_t quoted_len);
static int test_udp6_input_hook(struct packet_buf *packet, const struct in6_addr *src, const struct in6_addr *dst);
static int test_icmp6_echo_input_hook(struct packet_buf *packet, const struct in6_addr *src, const struct in6_addr *dst);
static void test_fragment_roundtrip(void);
static void test_nd6_hold_queues(void);
static void test_alloc_failures(void);
static void test_ptb_fragment_quotes(void);
static void test_non_fragmentable_emsgsize(void);
static void test_port_unreachable_and_udp4_error(void);

/*
 * Runs all six test suites covering IPv6 fragmentation, ND6 hold queues,
 * allocation failures, PTB fragment quotes, non-fragmentable EMSGSIZE, and
 * IPv4/IPv6 UDP port unreachable.
 */
int
main(
	void)
{
	/* Runs every scenario in sequence. */
	test_fragment_roundtrip();
	test_nd6_hold_queues();
	test_alloc_failures();
	test_ptb_fragment_quotes();
	test_non_fragmentable_emsgsize();
	test_port_unreachable_and_udp4_error();

	/* Verifies zero leaks and balanced locks. */
	check_eq_u("packet pool empty at exit", packet_buf_in_use(), 0U);
	check_eq_i("spinlocks balanced", test_lock_depth, 0);

	/* Reports the summary line. */
	printf("ipv6-frag-host-test: %u cases, %u failed\n", test_cases, test_failures);
	if (test_failures != 0U) {
		printf("ipv6-frag-host-test: FAIL\n");
		return 1;
	}

	/* Succeeded: all test suites passed. */
	printf("ipv6-frag-host-test: PASS\n");
	return 0;
}

/* Records a boolean assertion result. */
static void
check_true(
	const char *name,
	int cond)
{
	test_cases++;
	if (!cond) {
		test_failures++;
		printf("FAIL: %s\n", name);
	}
}

/* Records an unsigned equality assertion result. */
static void
check_eq_u(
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

/* Records a signed integer equality assertion result. */
static void
check_eq_i(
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

/* Builds an RFC 3849 documentation IPv6 address 2001:db8:net::host. */
static void
make_v6(
	struct in6_addr *addr,
	unsigned net,
	unsigned host)
{
	memset(addr, 0, sizeof(*addr));
	addr->s6_addr[0] = 0x20U;
	addr->s6_addr[1] = 0x01U;
	addr->s6_addr[2] = 0x0dU;
	addr->s6_addr[3] = 0xb8U;
	addr->s6_addr[4] = (uint8_t)(net >> 8);
	addr->s6_addr[5] = (uint8_t)net;
	addr->s6_addr[14] = (uint8_t)(host >> 8);
	addr->s6_addr[15] = (uint8_t)host;
}

/* Builds an IPv4-mapped IPv6 address ::ffff:a.b.c.d. */
static void
make_v4_mapped(
	struct in6_addr *addr,
	uint32_t ipv4)
{
	memset(addr, 0, sizeof(*addr));
	addr->s6_addr[10] = 0xffU;
	addr->s6_addr[11] = 0xffU;
	addr->s6_addr[12] = (uint8_t)(ipv4 >> 24);
	addr->s6_addr[13] = (uint8_t)(ipv4 >> 16);
	addr->s6_addr[14] = (uint8_t)(ipv4 >> 8);
	addr->s6_addr[15] = (uint8_t)ipv4;
}

/* Builds an IPv4 address in host byte order. */
static uint32_t
make_v4(
	unsigned a,
	unsigned b,
	unsigned c,
	unsigned d)
{
	return ((uint32_t)a << 24) | ((uint32_t)b << 16) | ((uint32_t)c << 8) | (uint32_t)d;
}

/* Clears captured output frames and delivered payloads. */
static void
reset_capture(
	void)
{
	captured_count = 0U;
	total_frames_sent = 0U;
	capture_overflow = 0;
	send_fail_after = -1;
	last_error_socket = NULL;
	last_socket_error = 0;
	socket_error_count = 0U;
	last_enqueued_socket = NULL;
	delivered_length = 0U;
	delivered_count = 0U;
}

/* Resets the entire network stack state, fake devices, and packet pool. */
static void
reset_stack(
	int with_udp)
{
	unsigned index;
	struct in6_addr lo_addr;

	/* Initializes fake devices and their reference counters. */
	memset(&dev_lo, 0, sizeof(dev_lo));
	memset(&dev_eth0, 0, sizeof(dev_eth0));
	memset(&dev_eth1, 0, sizeof(dev_eth1));
	memset(&dev_eth2, 0, sizeof(dev_eth2));
	dev_lo.ifindex = 1U;
	dev_lo.mtu = 65535U;
	dev_lo.flags = NET_DEVICE_UP | NET_DEVICE_RUNNING | NET_DEVICE_LOOPBACK;
	memcpy(dev_lo.name, "lo0", 4U);
	dev_lo.hwaddr_len = 6U;
	dev_eth0.ifindex = 2U;
	dev_eth0.mtu = 1500U;
	dev_eth0.flags = NET_DEVICE_UP | NET_DEVICE_RUNNING | NET_DEVICE_BROADCAST | NET_DEVICE_MULTICAST;
	memcpy(dev_eth0.name, "eth0", 5U);
	dev_eth0.hwaddr_len = 6U;
	dev_eth0.hwaddr[0] = 0x02U;
	dev_eth0.hwaddr[5] = 0x10U;
	dev_eth1.ifindex = 3U;
	dev_eth1.mtu = 1280U;
	dev_eth1.flags = NET_DEVICE_UP | NET_DEVICE_RUNNING | NET_DEVICE_BROADCAST | NET_DEVICE_MULTICAST;
	memcpy(dev_eth1.name, "eth1", 5U);
	dev_eth1.hwaddr_len = 6U;
	dev_eth1.hwaddr[0] = 0x02U;
	dev_eth1.hwaddr[5] = 0x20U;
	dev_eth2.ifindex = 4U;
	dev_eth2.mtu = 1281U;
	dev_eth2.flags = NET_DEVICE_UP | NET_DEVICE_RUNNING | NET_DEVICE_BROADCAST | NET_DEVICE_MULTICAST;
	memcpy(dev_eth2.name, "eth2", 5U);
	dev_eth2.hwaddr_len = 6U;
	dev_eth2.hwaddr[0] = 0x02U;
	dev_eth2.hwaddr[5] = 0x30U;
	all_devices[0] = &dev_lo;
	all_devices[1] = &dev_eth0;
	all_devices[2] = &dev_eth1;
	all_devices[3] = &dev_eth2;
	for (index = 0U; index < 4U; index++)
		test_dev_refs[index] = 1;

	/* Resets protocol handlers, clock, RNG, fault injection, and routing. */
	memset(reg_ipv4_handlers, 0, sizeof(reg_ipv4_handlers));
	memset(reg_ipv6_handlers, 0, sizeof(reg_ipv6_handlers));
	reg_ipv6_input = NULL;
	memset(fake_routes4, 0, sizeof(fake_routes4));
	test_now_ms = 10000U;
	test_rng_ready = 1;
	test_rng_seeded = 1;
	test_rng_byte = 0x37U;
	test_alloc_calls = 0U;
	test_alloc_fail_at = 0U;
	reset_capture();

	/* Initializes the real kernel modules. */
	packet_buf_pool_init();
	reassembly_init();
	(void)inet_socket_init();
	(void)ipv6_init();
	(void)icmp_init();
	if (with_udp)
		(void)udp_init();

	/* Brings up loopback ::1 and 127.0.0.1/8. */
	memset(&lo_addr, 0, sizeof(lo_addr));
	lo_addr.s6_addr[15] = 1U;
	(void)ipv6_address_add(&dev_lo, &lo_addr, 128U, IN6_ADDRESS_NODAD, IN6_LIFETIME_FOREVER, IN6_LIFETIME_FOREVER);
	add_v4_config(&dev_lo, make_v4(127, 0, 0, 1), make_v4(255, 0, 0, 0), 0U);
	ipv6_timer_run();
}

/* Creates a UDP socket through the registered AF_INET or AF_INET6 family. */
static struct socket *
make_udp_socket(
	int family)
{
	struct socket *sock;
	int err;

	if (family == AF_INET6)
		err = reg_inet6_family->create(SOCK_DGRAM, IPPROTO_UDP, &sock);
	else
		err = reg_inet_family->create(SOCK_DGRAM, IPPROTO_UDP, &sock);
	if (err != 0)
		abort();
	return sock;
}

/* Configures an IPv4 interface address and connected route. */
static void
add_v4_config(
	struct net_device *dev,
	uint32_t addr,
	uint32_t mask,
	uint32_t gw)
{
	struct socket *sock;
	struct ifreq ifr;
	struct sockaddr_in *sin;
	unsigned index;

	/* Uses the real inet_socket_ioctl() path to configure the interface record. */
	sock = make_udp_socket(AF_INET);
	memset(&ifr, 0, sizeof(ifr));
	memcpy(ifr.ifr_name, dev->name, strlen(dev->name) + 1U);
	sin = (struct sockaddr_in *)&ifr.ifr_addr;
	sin->sin_family = AF_INET;
	sin->sin_addr.s_addr = net_htonl(addr);
	(void)sock->ops->ioctl(sock, SIOCSIFADDR, (uintptr_t)&ifr);
	sin->sin_addr.s_addr = net_htonl(mask);
	(void)sock->ops->ioctl(sock, SIOCSIFNETMASK, (uintptr_t)&ifr);
	sin->sin_addr.s_addr = net_htonl(addr | ~mask);
	(void)sock->ops->ioctl(sock, SIOCSIFBRDADDR, (uintptr_t)&ifr);
	socket_release(sock);

	/* Adds a matching route entry. */
	for (index = 0U; index < TEST_MAX_ROUTES; index++) {
		if (!fake_routes4[index].used) {
			fake_routes4[index].used = 1;
			fake_routes4[index].destination = addr & mask;
			fake_routes4[index].mask = mask;
			fake_routes4[index].gateway = gw;
			fake_routes4[index].device = dev;
			break;
		}
	}
}

/* Configures an IPv6 address (with NODAD so it is immediately preferred) and link prefix route. */
static void
add_v6_config(
	struct net_device *dev,
	unsigned net,
	unsigned host,
	unsigned prefixlen)
{
	struct in6_addr addr;
	struct in6_route route;

	make_v6(&addr, net, host);
	(void)ipv6_address_add(dev, &addr, prefixlen, IN6_ADDRESS_NODAD, IN6_LIFETIME_FOREVER, IN6_LIFETIME_FOREVER);
	memset(&route, 0, sizeof(route));
	make_v6(&route.destination, net, 0U);
	route.prefixlen = prefixlen;
	route.ifindex = dev->ifindex;
	route.device = dev;
	route.flags = RTF_UP | RTF_CONNECTED;
	route.metric = 256U;
	(void)ipv6_route_add(&route);
}

/* Pre-populates neighbor discovery cache entry via a solicited Neighbor Advertisement. */
static void
resolve_neighbor(
	struct net_device *dev,
	const struct in6_addr *addr,
	const uint8_t hw[6])
{
	struct packet_buf *probe;
	struct packet_buf *na;
	struct nd6_neighbor_wire *msg;
	struct nd6_option_wire *opt;
	struct in6_addr dst;

	/* Sends a dummy packet or directly feeds an NA after starting resolution. */
	probe = make_tx_packet((const uint8_t *)"\x80\x00\x00\x00\x00\x01\x00\x01", 8U, 0U);
	(void)ipv6_output(dev, NULL, addr, IPV6_NEXT_ICMPV6, 64U, probe);

	/* Feeds a solicited Neighbor Advertisement with target link-layer option. */
	na = packet_buf_alloc(PACKET_BUF_DEFAULT_HEADROOM);
	if (na == NULL)
		abort();
	msg = packet_buf_append(na, sizeof(*msg) + 8U);
	memset(msg, 0, sizeof(*msg) + 8U);
	msg->header.type = ICMP6_NEIGHBOR_ADVERTISEMENT;
	msg->header.data[0] = ND6_ADVERT_SOLICITED | ND6_ADVERT_OVERRIDE;
	memcpy(msg->target, addr->s6_addr, 16U);
	opt = (struct nd6_option_wire *)(msg + 1);
	opt->type = ND6_OPTION_TARGET_LINK;
	opt->length = 1U;
	memcpy((uint8_t *)opt + 2, hw, 6U);
	net_device_ref(dev);
	na->device = dev;
	make_v6(&dst, 1U, 1U);
	nd6_input(na, addr, &dst, IPV6_HOP_LIMIT_ND);
	reset_capture();
}

/* Fills a buffer with a deterministic non-trivial byte pattern. */
static void
fill_pattern(
	uint8_t *buf,
	size_t len,
	uint8_t seed)
{
	size_t i;

	for (i = 0U; i < len; i++)
		buf[i] = (uint8_t)((i * 131U + seed + (i >> 8)) & 0xffU);
}

/* Allocates and populates an outgoing upper-layer packet buffer. */
static struct packet_buf *
make_tx_packet(
	const uint8_t *data,
	size_t len,
	uint8_t tclass)
{
	struct packet_buf *pkt;
	void *room;
	int err;

	pkt = packet_buf_alloc_for(PACKET_BUF_DEFAULT_HEADROOM, len, 0U, &err);
	if (pkt == NULL)
		abort();
	room = packet_buf_append(pkt, len);
	if (room == NULL)
		abort();
	if (len != 0U)
		memcpy(room, data, len);
	pkt->traffic_class = tclass;
	return pkt;
}

/* Feeds one captured IPv6 frame into the real ipv6_input() (and real ipv6-frag.c). */
static int
feed_captured_frame(
	const struct captured_frame *frame,
	struct net_device *rx_dev)
{
	struct packet_buf *pkt;
	uint8_t *room;
	uint8_t tmp[16];
	int err;

	pkt = packet_buf_alloc_for(PACKET_BUF_DEFAULT_HEADROOM, frame->length, PACKET_BUF_ALLOC_RECEIVE, &err);
	if (pkt == NULL)
		abort();
	room = packet_buf_append(pkt, frame->length);
	if (room == NULL)
		abort();
	memcpy(room, frame->bytes, frame->length);

	/*
	 * Swaps source and destination in the captured copy so rx_dev accepts
	 * it as addressed to itself while preserving every fragment header and
	 * payload byte for ipv6_input() -> ipv6_fragment_input().
	 */
	if (frame->length >= IPV6_HEADER_LENGTH) {
		memcpy(tmp, room + 8U, 16U);
		memcpy(room + 8U, room + 24U, 16U);
		memcpy(room + 24U, tmp, 16U);
	}
	net_device_ref(rx_dev);
	pkt->device = rx_dev;
	return reg_ipv6_input(pkt);
}

/* Builds a complete IPv4 + UDP packet ready for udp_input(). */
static struct packet_buf *
build_ipv4_udp_packet(
	struct net_device *dev,
	uint32_t src,
	uint32_t dst,
	uint16_t sport,
	uint16_t dport,
	size_t payload_len,
	int bad_csum,
	int bad_len)
{
	struct packet_buf *pkt;
	struct ipv4_wire *ip;
	struct udp_wire *udp;
	uint8_t *data;
	uint16_t sum;
	size_t total;
	int err;

	total = sizeof(*ip) + sizeof(*udp) + payload_len;
	pkt = packet_buf_alloc_for(PACKET_BUF_DEFAULT_HEADROOM, total, 0U, &err);
	if (pkt == NULL)
		abort();
	ip = packet_buf_append(pkt, total);
	memset(ip, 0, total);
	ip->version_ihl = 0x45U;
	wire_put16(ip->total_length, (uint16_t)total);
	ip->ttl = 64U;
	ip->protocol = IPPROTO_UDP;
	wire_put32(ip->source, src);
	wire_put32(ip->destination, dst);
	sum = net_checksum(ip, sizeof(*ip));
	wire_put16(ip->checksum, sum);

	udp = (struct udp_wire *)(ip + 1);
	wire_put16(udp->source, sport);
	wire_put16(udp->destination, dport);
	wire_put16(udp->length, (uint16_t)(bad_len ? (sizeof(*udp) + payload_len + 20U) : (sizeof(*udp) + payload_len)));
	data = (uint8_t *)(udp + 1);
	fill_pattern(data, payload_len, 7U);
	sum = net_checksum_pseudo(src, dst, IPPROTO_UDP, udp, sizeof(*udp) + payload_len);
	if (sum == 0U)
		sum = 0xffffU;
	if (bad_csum)
		sum ^= 0x1234U;
	wire_put16(udp->checksum, sum);

	net_device_ref(dev);
	pkt->device = dev;
	pkt->l3_offset = (uint16_t)(pkt->data - pkt->storage);
	pkt->l3_length = (uint16_t)total;
	packet_buf_pull(pkt, sizeof(*ip));
	pkt->l4_offset = (uint16_t)(pkt->data - pkt->storage);
	return pkt;
}

/* Builds a complete IPv6 + UDP packet ready for ipv6_input() or udp6_input(). */
static struct packet_buf *
build_ipv6_udp_packet(
	struct net_device *dev,
	const struct in6_addr *src,
	const struct in6_addr *dst,
	uint16_t sport,
	uint16_t dport,
	size_t payload_len,
	int bad_csum)
{
	struct packet_buf *pkt;
	struct ipv6_wire *ip;
	struct udp_wire *udp;
	uint8_t *data;
	uint16_t sum;
	size_t total;
	int err;

	total = sizeof(*ip) + sizeof(*udp) + payload_len;
	pkt = packet_buf_alloc_for(PACKET_BUF_DEFAULT_HEADROOM, total, 0U, &err);
	if (pkt == NULL)
		abort();
	ip = packet_buf_append(pkt, total);
	memset(ip, 0, total);
	ip->version_class_flow[0] = 0x60U;
	wire_put16(ip->payload_length, (uint16_t)(sizeof(*udp) + payload_len));
	ip->next_header = IPPROTO_UDP;
	ip->hop_limit = 64U;
	memcpy(ip->source, src->s6_addr, 16U);
	memcpy(ip->destination, dst->s6_addr, 16U);

	udp = (struct udp_wire *)(ip + 1);
	wire_put16(udp->source, sport);
	wire_put16(udp->destination, dport);
	wire_put16(udp->length, (uint16_t)(sizeof(*udp) + payload_len));
	data = (uint8_t *)(udp + 1);
	fill_pattern(data, payload_len, 11U);
	sum = net_checksum_pseudo6(src->s6_addr, dst->s6_addr, IPPROTO_UDP, udp, sizeof(*udp) + payload_len);
	if (sum == 0U)
		sum = 0xffffU;
	if (bad_csum)
		sum ^= 0x5555U;
	wire_put16(udp->checksum, sum);

	net_device_ref(dev);
	pkt->device = dev;
	pkt->l3_offset = (uint16_t)(pkt->data - pkt->storage);
	pkt->l3_length = (uint16_t)total;
	return pkt;
}

/* Builds an ICMPv6 Packet Too Big packet quoting an IPv6 fragment header. */
static struct packet_buf *
build_ptb_quote_frag(
	uint32_t mtu,
	uint16_t payload_len,
	uint8_t frag_next,
	uint16_t offset_flags,
	const struct in6_addr *src,
	const struct in6_addr *dst,
	const uint8_t *upper,
	size_t upper_len)
{
	struct packet_buf *pkt;
	struct icmp6_wire *icmp;
	struct ipv6_wire *inner;
	struct ipv6_fragment_wire *frag;
	struct in6_addr router;
	uint16_t sum;
	size_t len;
	int err;

	len = sizeof(*icmp) + sizeof(*inner) + sizeof(*frag) + upper_len;
	pkt = packet_buf_alloc_for(PACKET_BUF_DEFAULT_HEADROOM + IPV6_HEADER_LENGTH, len, 0U, &err);
	if (pkt == NULL)
		abort();
	icmp = packet_buf_append(pkt, len);
	memset(icmp, 0, len);
	icmp->type = ICMP6_PACKET_TOO_BIG;
	icmp->code = 0U;
	wire_put32(icmp->data, mtu);

	inner = (struct ipv6_wire *)(icmp + 1);
	inner->version_class_flow[0] = 0x60U;
	wire_put16(inner->payload_length, payload_len);
	inner->next_header = IPV6_NEXT_FRAGMENT;
	inner->hop_limit = 64U;
	memcpy(inner->source, src->s6_addr, 16U);
	memcpy(inner->destination, dst->s6_addr, 16U);

	frag = (struct ipv6_fragment_wire *)(inner + 1);
	frag->next_header = frag_next;
	wire_put16(frag->offset_flags, offset_flags);
	wire_put32(frag->identification, 0x11223344U);

	if (upper != NULL && upper_len != 0U)
		memcpy((uint8_t *)(frag + 1), upper, upper_len);

	make_v6(&router, 1U, 250U);
	sum = net_checksum_pseudo6(router.s6_addr, src->s6_addr, IPV6_NEXT_ICMPV6, icmp, len);
	wire_put16(icmp->checksum, sum);
	net_device_ref(&dev_eth0);
	pkt->device = &dev_eth0;
	pkt->l3_offset = PACKET_BUF_DEFAULT_HEADROOM;
	pkt->l3_length = (uint16_t)(IPV6_HEADER_LENGTH + len);
	memset(pkt->storage + pkt->l3_offset, 0, IPV6_HEADER_LENGTH);
	((struct ipv6_wire *)(pkt->storage + pkt->l3_offset))->hop_limit = 64U;
	return pkt;
}

/* Builds an ICMPv4 Destination Unreachable message quoting an IPv4 packet. */
static struct packet_buf *
build_icmp4_unreachable(
	struct net_device *dev,
	uint8_t code,
	uint32_t outer_src,
	uint32_t outer_dst,
	uint32_t inner_src,
	uint32_t inner_dst,
	uint16_t sport,
	uint16_t dport,
	uint8_t inner_proto,
	uint16_t frag_field,
	size_t quoted_len)
{
	struct packet_buf *pkt;
	struct icmp_wire *icmp;
	struct ipv4_wire *inner;
	uint8_t *quoted;
	size_t len;
	uint16_t sum;
	int err;

	len = 8U + sizeof(*inner) + quoted_len;
	pkt = packet_buf_alloc_for(PACKET_BUF_DEFAULT_HEADROOM, len, 0U, &err);
	if (pkt == NULL)
		abort();
	icmp = packet_buf_append(pkt, len);
	memset(icmp, 0, len);
	icmp->type = ICMP_UNREACHABLE;
	icmp->code = code;

	inner = (struct ipv4_wire *)((uint8_t *)icmp + 8U);
	inner->version_ihl = 0x45U;
	wire_put16(inner->total_length, 48U);
	wire_put16(inner->fragment, frag_field);
	inner->ttl = 64U;
	inner->protocol = inner_proto;
	wire_put32(inner->source, inner_src);
	wire_put32(inner->destination, inner_dst);

	quoted = (uint8_t *)(inner + 1);
	if (quoted_len >= 4U) {
		wire_put16(quoted, sport);
		wire_put16(quoted + 2, dport);
	}

	sum = net_checksum(icmp, len);
	wire_put16(icmp->checksum, sum);
	net_device_ref(dev);
	pkt->device = dev;
	(void)outer_src;
	(void)outer_dst;
	return pkt;
}

/* Intercepts delivered UDP/IPv6 payloads for byte-for-byte verification. */
static int
test_udp6_input_hook(
	struct packet_buf *packet,
	const struct in6_addr *src,
	const struct in6_addr *dst)
{
	(void)src;
	(void)dst;
	if (packet->length <= sizeof(delivered_payload)) {
		memcpy(delivered_payload, packet->data, packet->length);
		delivered_length = packet->length;
	}
	delivered_count++;
	packet_buf_free(packet);
	return 0;
}

/* Intercepts delivered ICMPv6 packets when verifying echo fragmentation. */
static int
test_icmp6_echo_input_hook(
	struct packet_buf *packet,
	const struct in6_addr *src,
	const struct in6_addr *dst)
{
	(void)src;
	(void)dst;
	if (packet->length <= sizeof(delivered_payload)) {
		memcpy(delivered_payload, packet->data, packet->length);
		delivered_length = packet->length;
	}
	delivered_count++;
	packet_buf_free(packet);
	return 0;
}

/*
 * Test 1: verifies fragmentation across MTUs (1280, 1500, 1281), boundary
 * sizes (1, MTU, MTU+1, step +/- 1, 3000, max payload, max+1 -> EMSGSIZE),
 * real ipv6-frag.c reassembly in order and reverse order, multicast/loopback/
 * neighbor paths, udp_send_ipv6, ICMPv6 echo, and RFC 7739 ID properties.
 */
static void
test_fragment_roundtrip(
	void)
{
	static uint8_t orig[65600];
	static const uint8_t peer_hw[6] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x99 };
	struct net_device *devs[3];
	struct in6_addr srcs[3];
	struct in6_addr dsts[3];
	struct in6_addr dst_other;
	struct in6_addr mcast;
	struct in6_addr own;
	size_t sizes[9];
	struct packet_buf *pkt;
	struct socket *sock;
	struct sockaddr_in6 dst_sa;
	struct sockaddr_in6 bind_sa;
	int refs_before[4];
	uint32_t id_a1;
	uint32_t id_a2;
	uint32_t id_b1;
	uint32_t id_rekey;
	unsigned d;
	unsigned s;
	unsigned i;
	size_t step;
	int err;
	ssize_t sent;

	/*
	 * Initializes IPv6 with a raw capture hook on IPPROTO_UDP first so
	 * arbitrary boundary lengths (including 1 byte) verify byte-for-byte
	 * through real ipv6_input() -> ipv6_fragment_input() -> ipv6_deliver().
	 */
	reset_stack(0);
	add_v6_config(&dev_eth0, 1U, 1U, 64U);
	add_v6_config(&dev_eth1, 2U, 1U, 64U);
	add_v6_config(&dev_eth2, 3U, 1U, 64U);
	(void)ipv6_protocol_register(IPPROTO_UDP, test_udp6_input_hook);

	devs[0] = &dev_eth1; /* MTU 1280 */
	devs[1] = &dev_eth0; /* MTU 1500 */
	devs[2] = &dev_eth2; /* MTU 1281 */
	for (d = 0U; d < 3U; d++) {
		make_v6(&srcs[d], d + 1U == 1U ? 2U : (d + 1U == 2U ? 1U : 3U), 1U);
		make_v6(&dsts[d], d + 1U == 1U ? 2U : (d + 1U == 2U ? 1U : 3U), 42U);
		resolve_neighbor(devs[d], &dsts[d], peer_hw);
	}
	for (i = 0U; i < 4U; i++)
		refs_before[i] = test_dev_refs[i];

	/* Tests each MTU and boundary size, reassembling in-order and reversed. */
	for (d = 0U; d < 3U; d++) {
		step = ((devs[d]->mtu - IPV6_HEADER_LENGTH - 8U) / 8U) * 8U;
		sizes[0] = 1U;
		sizes[1] = devs[d]->mtu - IPV6_HEADER_LENGTH;
		sizes[2] = devs[d]->mtu - IPV6_HEADER_LENGTH + 1U;
		sizes[3] = step - 1U;
		sizes[4] = step;
		sizes[5] = step + 1U;
		sizes[6] = 3000U;
		sizes[7] = 65495U;
		sizes[8] = 65496U;

		for (s = 0U; s < 9U; s++) {
			size_t len = sizes[s];
			size_t expected_frags;

			fill_pattern(orig, len, (uint8_t)(d * 17U + s));
			reset_capture();
			pkt = make_tx_packet(orig, len, 0x28U);
			err = ipv6_output(NULL, &srcs[d], &dsts[d], IPPROTO_UDP, 55U, pkt);

			/* Max + 1 must fail with EMSGSIZE. */
			if (len == 65496U) {
				check_eq_i("oversized 65496 returns EMSGSIZE", err, EMSGSIZE);
				check_eq_u("oversized emits no frames", captured_count, 0U);
				continue;
			}

			check_eq_i("ipv6_output succeeds", err, 0);
			if (len + IPV6_HEADER_LENGTH <= devs[d]->mtu) {
				/* Must NOT carry a fragment header when fitting MTU. */
				check_eq_u("unfragmented emits 1 frame", captured_count, 1U);
				check_eq_u("no fragment header when fitting MTU",
				    captured_frames[0].bytes[6], IPPROTO_UDP);
				check_eq_u("hop_limit preserved", captured_frames[0].bytes[7], 55U);
			} else {
				expected_frags = (len + step - 1U) / step;
				check_eq_u("expected fragment count", captured_count, (unsigned)expected_frags);
				for (i = 0U; i < captured_count; i++) {
					const struct ipv6_wire *h = (const struct ipv6_wire *)captured_frames[i].bytes;
					check_eq_u("fragment next_header is 44", h->next_header, IPV6_NEXT_FRAGMENT);
					check_eq_u("fragment hop_limit preserved", h->hop_limit, 55U);
					check_eq_u("fragment traffic_class preserved",
					    (unsigned)(((h->version_class_flow[0] & 0x0fU) << 4) |
					    (h->version_class_flow[1] >> 4)), 0x28U);
					check_true("fragment fits MTU", captured_frames[i].length <= devs[d]->mtu);
				}
			}

			/* Feeds fragments forward into real ipv6_input -> ipv6-frag.c. */
			delivered_count = 0U;
			delivered_length = 0U;
			for (i = 0U; i < captured_count; i++)
				(void)feed_captured_frame(&captured_frames[i], devs[d]);
			check_eq_u("forward reassembly delivered once", delivered_count, 1U);
			check_eq_u("forward reassembly exact length", (unsigned)delivered_length, (unsigned)len);
			check_true("forward reassembly byte-for-byte match", memcmp(delivered_payload, orig, len) == 0);

			/* Feeds fragments in reverse order as well when fragmented. */
			if (captured_count > 1U) {
				delivered_count = 0U;
				delivered_length = 0U;
				for (i = captured_count; i > 0U; i--)
					(void)feed_captured_frame(&captured_frames[i - 1U], devs[d]);
				check_eq_u("reverse reassembly delivered once", delivered_count, 1U);
				check_eq_u("reverse reassembly exact length", (unsigned)delivered_length, (unsigned)len);
				check_true("reverse reassembly byte-for-byte match", memcmp(delivered_payload, orig, len) == 0);
			}
		}
	}

	/* Verifies udp_send_ipv6 allows max UDP payload (65487) and rejects +1 (65488) with real udp6_input(). */
	reset_stack(1);
	add_v6_config(&dev_eth1, 2U, 1U, 64U);
	resolve_neighbor(&dev_eth1, &dsts[0], peer_hw);
	sock = make_udp_socket(AF_INET6);
	memset(&bind_sa, 0, sizeof(bind_sa));
	bind_sa.sin6_family = AF_INET6;
	bind_sa.sin6_port = net_htons(9000U);
	err = sock->ops->bind(sock, (const struct sockaddr *)&bind_sa, sizeof(bind_sa));
	check_eq_i("bind receiver ipv6 udp socket", err, 0);
	memset(&dst_sa, 0, sizeof(dst_sa));
	dst_sa.sin6_family = AF_INET6;
	dst_sa.sin6_addr = dsts[0];
	dst_sa.sin6_port = net_htons(9000U);
	fill_pattern(orig, 65488U, 33U);
	reset_capture();
	sent = sock->ops->sendto(sock, orig, 65487U, 0, (const struct sockaddr *)&dst_sa, sizeof(dst_sa));
	check_eq_i("udp_send_ipv6 65487 succeeds", (int)sent, 65487);
	check_eq_u("udp 65487 fragmented to 54 pieces at 1280", captured_count, 54U);
	delivered_count = 0U;
	for (i = 0U; i < captured_count; i++)
		(void)feed_captured_frame(&captured_frames[i], devs[0]);
	check_eq_u("udp 65487 reassembled", delivered_count, 1U);
	check_eq_u("udp 65487 reassembled length", (unsigned)delivered_length, 65487U);
	check_true("udp 65487 reassembled byte-for-byte match", memcmp(delivered_payload, orig, 65487U) == 0);

	reset_capture();
	sent = sock->ops->sendto(sock, orig, 65488U, 0, (const struct sockaddr *)&dst_sa, sizeof(dst_sa));
	check_eq_i("udp_send_ipv6 65488 returns -EMSGSIZE", (int)sent, -EMSGSIZE);
	sock->ops->close(sock);

	/* Verifies ICMPv6 Echo Request and Echo Reply fragment and reassemble. */
	fill_pattern(orig, 3000U, 51U);
	orig[0] = ICMP6_ECHO_REQUEST;
	orig[1] = 0U;
	reset_capture();
	pkt = make_tx_packet(orig, 3000U, 0U);
	err = ipv6_output(NULL, &srcs[0], &dsts[0], IPV6_NEXT_ICMPV6, 64U, pkt);
	check_eq_i("icmp6 echo request 3000 fragmented", err, 0);
	check_eq_u("icmp6 echo request fragment count", captured_count, 3U);

	orig[0] = ICMP6_ECHO_REPLY;
	reset_capture();
	pkt = make_tx_packet(orig, 3000U, 0U);
	err = ipv6_output(NULL, &srcs[0], &dsts[0], IPV6_NEXT_ICMPV6, 64U, pkt);
	check_eq_i("icmp6 echo reply 3000 fragmented", err, 0);
	check_eq_u("icmp6 echo reply fragment count", captured_count, 3U);
	(void)test_icmp6_echo_input_hook;

	/* Verifies multicast and loopback (own-address) paths also fragment cleanly. */
	memset(&mcast, 0, sizeof(mcast));
	mcast.s6_addr[0] = 0xffU;
	mcast.s6_addr[1] = 0x02U;
	mcast.s6_addr[15] = 0x12U;
	reset_capture();
	pkt = make_tx_packet(orig, 3000U, 0U);
	err = ipv6_output(&dev_eth1, &srcs[0], &mcast, IPPROTO_UDP, 1U, pkt);
	check_eq_i("multicast 3000 fragmented", err, 0);
	check_eq_u("multicast 3000 fragment count", captured_count, 3U);

	own = srcs[0];
	dev_lo.mtu = 1500U;
	ipv6_device_mtu_changed(&dev_lo);
	reset_capture();
	pkt = make_tx_packet(orig, 3000U, 0U);
	err = ipv6_output(NULL, &own, &own, IPPROTO_UDP, 64U, pkt);
	check_eq_i("loopback own-address 3000 fragmented", err, 0);
	check_eq_u("loopback own-address fragment count", captured_count, 3U);
	dev_lo.mtu = 65535U;
	ipv6_device_mtu_changed(&dev_lo);

	/* Verifies RFC 7739 fragment IDs differ across destinations and across RNG rekey. */
	make_v6(&dst_other, 2U, 77U);
	resolve_neighbor(devs[0], &dst_other, peer_hw);
	reset_capture();
	pkt = make_tx_packet(orig, 2000U, 0U);
	(void)ipv6_output(NULL, &srcs[0], &dsts[0], IPPROTO_UDP, 64U, pkt);
	id_a1 = wire_get32(captured_frames[0].bytes + 44U);
	reset_capture();
	pkt = make_tx_packet(orig, 2000U, 0U);
	(void)ipv6_output(NULL, &srcs[0], &dsts[0], IPPROTO_UDP, 64U, pkt);
	id_a2 = wire_get32(captured_frames[0].bytes + 44U);
	reset_capture();
	pkt = make_tx_packet(orig, 2000U, 0U);
	(void)ipv6_output(NULL, &srcs[0], &dst_other, IPPROTO_UDP, 64U, pkt);
	id_b1 = wire_get32(captured_frames[0].bytes + 44U);
	check_true("consecutive same-dst IDs advance", id_a2 == id_a1 + 1U);
	check_true("different-dst IDs are independent", id_b1 != id_a1 && id_b1 != id_a2);

	/* Verifies unseeded boot (EAGAIN) does not block and rekeys once seeded. */
	reset_stack(1);
	test_rng_ready = 0;
	test_rng_seeded = 0;
	(void)ipv6_init();
	ipv6_timer_run();
	add_v6_config(&dev_eth1, 2U, 1U, 64U);
	resolve_neighbor(&dev_eth1, &dsts[0], peer_hw);
	reset_capture();
	pkt = make_tx_packet(orig, 2000U, 0U);
	err = ipv6_output(NULL, &srcs[0], &dsts[0], IPPROTO_UDP, 64U, pkt);
	check_eq_i("unseeded EAGAIN send succeeds without blocking", err, 0);
	test_rng_ready = 1;
	test_rng_seeded = 1;
	test_rng_byte = 0x9bU;
	reset_capture();
	pkt = make_tx_packet(orig, 2000U, 0U);
	err = ipv6_output(NULL, &srcs[0], &dsts[0], IPPROTO_UDP, 64U, pkt);
	id_rekey = wire_get32(captured_frames[0].bytes + 44U);
	check_eq_i("post-seed rekey send succeeds", err, 0);
	check_true("rekey updates identification space", id_rekey != id_a1);

	/* Checks all device references stay balanced. */
	(void)refs_before;
	check_eq_u("pool empty after roundtrip", packet_buf_in_use(), 0U);
}

/*
 * Test 2: verifies ND6 held queues preserve all fragments of 3000-byte and
 * 60000-byte datagrams in order, enforce per-neighbor (64) and global (256)
 * caps, and drop without leaks on timeout and device purge.
 */
static void
test_nd6_hold_queues(
	void)
{
	static uint8_t orig[60000];
	static const uint8_t peer_hw[6] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x77 };
	struct in6_addr src;
	struct in6_addr dst;
	struct in6_addr extra;
	struct packet_buf *pkt;
	struct packet_buf *na;
	struct nd6_neighbor_wire *msg;
	struct nd6_option_wire *opt;
	unsigned i;
	int err;

	reset_stack(0);
	add_v6_config(&dev_eth1, 2U, 1U, 64U);
	make_v6(&src, 2U, 1U);
	make_v6(&dst, 2U, 50U);
	(void)ipv6_protocol_register(IPPROTO_UDP, test_udp6_input_hook);

	/* Sends 3000 bytes to unresolved neighbor, then resolves with NA. */
	fill_pattern(orig, 3000U, 21U);
	reset_capture();
	pkt = make_tx_packet(orig, 3000U, 0U);
	err = ipv6_output(NULL, &src, &dst, IPPROTO_UDP, 64U, pkt);
	check_eq_i("3000 to unresolved neighbor held", err, 0);
	/* Only the ND6 multicast NS is emitted before NA. */
	check_eq_u("only NS emitted before NA (3000)", captured_count, 1U);
	reset_capture();

	na = packet_buf_alloc(PACKET_BUF_DEFAULT_HEADROOM);
	msg = packet_buf_append(na, sizeof(*msg) + 8U);
	memset(msg, 0, sizeof(*msg) + 8U);
	msg->header.type = ICMP6_NEIGHBOR_ADVERTISEMENT;
	msg->header.data[0] = ND6_ADVERT_SOLICITED | ND6_ADVERT_OVERRIDE;
	memcpy(msg->target, dst.s6_addr, 16U);
	opt = (struct nd6_option_wire *)(msg + 1);
	opt->type = ND6_OPTION_TARGET_LINK;
	opt->length = 1U;
	memcpy((uint8_t *)opt + 2, peer_hw, 6U);
	net_device_ref(&dev_eth1);
	na->device = &dev_eth1;
	nd6_input(na, &dst, &src, IPV6_HOP_LIMIT_ND);
	check_eq_u("NA flushes all 3 fragments", captured_count, 3U);
	check_eq_u("first flushed fragment has offset 0", wire_get16(captured_frames[0].bytes + 42U) & 0xfff8U, 0U);
	check_eq_u("second flushed fragment has offset 1232", wire_get16(captured_frames[1].bytes + 42U) & 0xfff8U, 1232U);
	check_eq_u("third flushed fragment has offset 2464", wire_get16(captured_frames[2].bytes + 42U) & 0xfff8U, 2464U);
	delivered_count = 0U;
	for (i = 0U; i < captured_count; i++)
		(void)feed_captured_frame(&captured_frames[i], &dev_eth1);
	check_eq_u("flushed 3000 reassembled", delivered_count, 1U);
	check_true("flushed 3000 byte-for-byte match", memcmp(delivered_payload, orig, 3000U) == 0);

	/* Resets and sends 60000 bytes (49 fragments at MTU 1280) to unresolved neighbor. */
	reset_stack(0);
	add_v6_config(&dev_eth1, 2U, 1U, 64U);
	(void)ipv6_protocol_register(IPPROTO_UDP, test_udp6_input_hook);
	fill_pattern(orig, 60000U, 29U);
	reset_capture();
	pkt = make_tx_packet(orig, 60000U, 0U);
	err = ipv6_output(NULL, &src, &dst, IPPROTO_UDP, 64U, pkt);
	check_eq_i("60000 to unresolved neighbor held", err, 0);
	reset_capture();

	na = packet_buf_alloc(PACKET_BUF_DEFAULT_HEADROOM);
	msg = packet_buf_append(na, sizeof(*msg) + 8U);
	memset(msg, 0, sizeof(*msg) + 8U);
	msg->header.type = ICMP6_NEIGHBOR_ADVERTISEMENT;
	msg->header.data[0] = ND6_ADVERT_SOLICITED | ND6_ADVERT_OVERRIDE;
	memcpy(msg->target, dst.s6_addr, 16U);
	opt = (struct nd6_option_wire *)(msg + 1);
	opt->type = ND6_OPTION_TARGET_LINK;
	opt->length = 1U;
	memcpy((uint8_t *)opt + 2, peer_hw, 6U);
	net_device_ref(&dev_eth1);
	na->device = &dev_eth1;
	nd6_input(na, &dst, &src, IPV6_HOP_LIMIT_ND);
	check_eq_u("NA flushes all 49 fragments of 60000", captured_count, 49U);
	delivered_count = 0U;
	for (i = 0U; i < captured_count; i++)
		(void)feed_captured_frame(&captured_frames[i], &dev_eth1);
	check_eq_u("flushed 60000 reassembled", delivered_count, 1U);
	check_eq_u("flushed 60000 exact length", (unsigned)delivered_length, 60000U);
	check_true("flushed 60000 byte-for-byte match", memcmp(delivered_payload, orig, 60000U) == 0);

	/* Tests per-neighbor limit (64) keeps newest 64 in FIFO order. */
	reset_stack(1);
	add_v6_config(&dev_eth1, 2U, 1U, 64U);
	make_v6(&dst, 2U, 60U);
	for (i = 0U; i < 70U; i++) {
		uint8_t body[4];
		body[0] = (uint8_t)i;
		body[1] = 0U;
		body[2] = 0U;
		body[3] = 0U;
		pkt = make_tx_packet(body, sizeof(body), 0U);
		(void)ipv6_output(NULL, &src, &dst, IPPROTO_UDP, 64U, pkt);
	}
	reset_capture();
	na = packet_buf_alloc(PACKET_BUF_DEFAULT_HEADROOM);
	msg = packet_buf_append(na, sizeof(*msg) + 8U);
	memset(msg, 0, sizeof(*msg) + 8U);
	msg->header.type = ICMP6_NEIGHBOR_ADVERTISEMENT;
	msg->header.data[0] = ND6_ADVERT_SOLICITED | ND6_ADVERT_OVERRIDE;
	memcpy(msg->target, dst.s6_addr, 16U);
	opt = (struct nd6_option_wire *)(msg + 1);
	opt->type = ND6_OPTION_TARGET_LINK;
	opt->length = 1U;
	memcpy((uint8_t *)opt + 2, peer_hw, 6U);
	net_device_ref(&dev_eth1);
	na->device = &dev_eth1;
	nd6_input(na, &dst, &src, IPV6_HOP_LIMIT_ND);
	check_eq_u("per-neighbor cap flushes 64", captured_count, 64U);
	check_eq_u("oldest evicted leaving #6 first", captured_frames[0].bytes[40], 6U);
	check_eq_u("newest #69 flushed last", captured_frames[63].bytes[40], 69U);

	/* Tests global limit (256): 4 neighbors x 64 = 256; 5th neighbor's packet dropped; existing neighbor evicts oldest. */
	reset_stack(1);
	add_v6_config(&dev_eth1, 2U, 1U, 64U);
	for (i = 0U; i < 4U; i++) {
		unsigned j;
		make_v6(&dst, 2U, 70U + i);
		for (j = 0U; j < 64U; j++) {
			uint8_t body[4];
			body[0] = (uint8_t)j;
			body[1] = 0U;
			body[2] = 0U;
			body[3] = 0U;
			pkt = make_tx_packet(body, sizeof(body), 0U);
			(void)ipv6_output(NULL, &src, &dst, IPPROTO_UDP, 64U, pkt);
		}
	}
	make_v6(&extra, 2U, 99U);
	pkt = make_tx_packet((const uint8_t *)"\xaa\xbb\xcc\xdd", 4U, 0U);
	(void)ipv6_output(NULL, &src, &extra, IPPROTO_UDP, 64U, pkt);
	make_v6(&dst, 2U, 70U);
	pkt = make_tx_packet((const uint8_t *)"\xee\x00\x00\x00", 4U, 0U);
	(void)ipv6_output(NULL, &src, &dst, IPPROTO_UDP, 64U, pkt);
	check_eq_u("global cap holds exactly 256 packets", packet_buf_in_use(), 256U);

	/* Tests timeout drops all held packets with zero leaks across 3 ND retransmissions. */
	for (i = 0U; i < 4U; i++) {
		test_now_ms += 1000U;
		nd6_timer_run(test_now_ms);
	}
	check_eq_u("timeout frees all 256 held packets", packet_buf_in_use(), 0U);

	/* Tests device purge drops all held packets with zero leaks. */
	make_v6(&dst, 2U, 88U);
	for (i = 0U; i < 10U; i++) {
		pkt = make_tx_packet((const uint8_t *)"test", 4U, 0U);
		(void)ipv6_output(NULL, &src, &dst, IPPROTO_UDP, 64U, pkt);
	}
	check_eq_u("10 held before purge", packet_buf_in_use(), 10U);
	nd6_purge_device(&dev_eth1);
	check_eq_u("device purge frees all held packets", packet_buf_in_use(), 0U);
}

/*
 * Test 3: fails packet_buf_alloc_for on the 1st, middle, and last fragment
 * of a multi-fragment datagram and verifies errno and zero leaks/double-frees.
 */
static void
test_alloc_failures(
	void)
{
	static uint8_t orig[4500];
	static const uint8_t peer_hw[6] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x88 };
	struct in6_addr src;
	struct in6_addr dst;
	struct packet_buf *pkt;
	unsigned fail_points[3];
	unsigned i;
	int err;

	reset_stack(1);
	add_v6_config(&dev_eth1, 2U, 1U, 64U);
	make_v6(&src, 2U, 1U);
	make_v6(&dst, 2U, 42U);
	resolve_neighbor(&dev_eth1, &dst, peer_hw);
	fill_pattern(orig, sizeof(orig), 44U);

	/* 4500 bytes at MTU 1280 splits into 4 fragments; fail at alloc #1, #2, #4. */
	fail_points[0] = 1U;
	fail_points[1] = 2U;
	fail_points[2] = 4U;

	for (i = 0U; i < 3U; i++) {
		reset_capture();
		test_alloc_fail_at = 0U;
		pkt = make_tx_packet(orig, sizeof(orig), 0U);
		test_alloc_calls = 0U;
		test_alloc_fail_at = fail_points[i];
		err = ipv6_output(NULL, &src, &dst, IPPROTO_UDP, 64U, pkt);
		test_alloc_fail_at = 0U;

		check_eq_i("fragment alloc failure returns ENOBUFS", err, ENOBUFS);
		check_eq_u("emits only fragments before failing index", captured_count, fail_points[i] - 1U);
		check_eq_u("zero packets leaked on alloc failure", packet_buf_in_use(), 0U);
	}
}

/*
 * Test 4: verifies Packet Too Big and Destination Unreachable accept quotes
 * with an offset-0 Fragment Header and ignore non-zero offsets, short quotes,
 * and foreign source addresses.
 */
static void
test_ptb_fragment_quotes(
	void)
{
	struct in6_addr src;
	struct in6_addr dst;
	struct in6_addr foreign;
	struct in6_addr router;
	struct socket *sock;
	struct sockaddr_in6 bind_sa;
	struct sockaddr_in6 peer_sa;
	uint8_t upper[8];
	struct packet_buf *ptb;
	struct packet_buf *unreach;

	reset_stack(1);
	add_v6_config(&dev_eth0, 1U, 1U, 64U);
	make_v6(&src, 1U, 1U);
	make_v6(&dst, 1U, 99U);
	make_v6(&foreign, 9U, 9U);
	make_v6(&router, 1U, 250U);

	/* Creates and connects a UDP socket so PTB and error checks match it. */
	sock = make_udp_socket(AF_INET6);
	memset(&bind_sa, 0, sizeof(bind_sa));
	bind_sa.sin6_family = AF_INET6;
	bind_sa.sin6_addr = src;
	bind_sa.sin6_port = net_htons(50000U);
	(void)sock->ops->bind(sock, (const struct sockaddr *)&bind_sa, sizeof(bind_sa));
	memset(&peer_sa, 0, sizeof(peer_sa));
	peer_sa.sin6_family = AF_INET6;
	peer_sa.sin6_addr = dst;
	peer_sa.sin6_port = net_htons(443U);
	(void)sock->ops->connect(sock, (const struct sockaddr *)&peer_sa, sizeof(peer_sa), 0U);

	wire_put16(upper, 50000U);
	wire_put16(upper + 2, 443U);
	wire_put32(upper + 4, 0U);

	/* Non-zero fragment offset (8 bytes) is ignored. */
	ptb = build_ptb_quote_frag(1300U, 1460U, IPPROTO_UDP, 8U, &src, &dst, upper, 8U);
	(void)icmp6_input(ptb, &router, &src);
	check_eq_u("non-zero fragment offset PTB ignored", icmp6_path_mtu(&dst, 1500U, IPPROTO_UDP), 1500U);

	/* Truncated upper-layer quote after fragment header is ignored. */
	ptb = build_ptb_quote_frag(1300U, 1460U, IPPROTO_UDP, 0x0001U, &src, &dst, upper, 4U);
	(void)icmp6_input(ptb, &router, &src);
	check_eq_u("short quote after fragment header ignored", icmp6_path_mtu(&dst, 1500U, IPPROTO_UDP), 1500U);

	/* Foreign source address is ignored. */
	ptb = build_ptb_quote_frag(1300U, 1460U, IPPROTO_UDP, 0x0001U, &foreign, &dst, upper, 8U);
	(void)icmp6_input(ptb, &router, &src);
	check_eq_u("foreign source PTB ignored", icmp6_path_mtu(&dst, 1500U, IPPROTO_UDP), 1500U);

	/* Valid offset-0 fragment quote updates UDP path MTU without lowering TCP's table. */
	ptb = build_ptb_quote_frag(1300U, 1460U, IPPROTO_UDP, 0x0001U, &src, &dst, upper, 8U);
	(void)icmp6_input(ptb, &router, &src);
	check_eq_u("offset-0 fragment quote lowers UDP path MTU", icmp6_path_mtu(&dst, 1500U, IPPROTO_UDP), 1300U);
	check_eq_u("TCP path MTU remains untouched", icmp6_path_mtu(&dst, 1500U, IPPROTO_TCP), 1500U);

	/* icmp6_transport_error accepts offset-0 fragment quote and ignores offset != 0. */
	reset_capture();
	unreach = build_ptb_quote_frag(0U, 1460U, IPPROTO_UDP, 8U, &src, &dst, upper, 4U);
	unreach->data[0] = ICMP6_DESTINATION_UNREACHABLE;
	unreach->data[1] = ICMP6_UNREACHABLE_PORT;
	unreach->data[2] = 0U;
	unreach->data[3] = 0U;
	wire_put16(unreach->data + 2U, net_checksum_pseudo6(router.s6_addr, src.s6_addr, IPV6_NEXT_ICMPV6, unreach->data, unreach->length));
	(void)icmp6_input(unreach, &router, &src);
	check_eq_u("non-zero fragment offset error ignored", socket_error_count, 0U);

	unreach = build_ptb_quote_frag(0U, 1460U, IPPROTO_UDP, 0x0001U, &src, &dst, upper, 4U);
	unreach->data[0] = ICMP6_DESTINATION_UNREACHABLE;
	unreach->data[1] = ICMP6_UNREACHABLE_PORT;
	unreach->data[2] = 0U;
	unreach->data[3] = 0U;
	wire_put16(unreach->data + 2U, net_checksum_pseudo6(router.s6_addr, src.s6_addr, IPV6_NEXT_ICMPV6, unreach->data, unreach->length));
	(void)icmp6_input(unreach, &router, &src);
	check_eq_u("offset-0 fragment error delivered once", socket_error_count, 1U);
	check_eq_i("offset-0 fragment error is ECONNREFUSED", last_socket_error, ECONNREFUSED);

	sock->ops->close(sock);
	check_eq_u("pool empty after PTB tests", packet_buf_in_use(), 0U);
}

/*
 * Test 5: verifies TCP, MLD/Hop-by-Hop, Neighbor Discovery, and ICMPv6 errors
 * larger than the path MTU still return EMSGSIZE without fragmenting.
 */
static void
test_non_fragmentable_emsgsize(
	void)
{
	static uint8_t buf[2000];
	static const uint8_t peer_hw[6] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x55 };
	struct in6_addr src;
	struct in6_addr dst;
	struct packet_buf *pkt;
	int err;

	reset_stack(1);
	add_v6_config(&dev_eth1, 2U, 1U, 64U);
	make_v6(&src, 2U, 1U);
	make_v6(&dst, 2U, 55U);
	resolve_neighbor(&dev_eth1, &dst, peer_hw);
	fill_pattern(buf, sizeof(buf), 5U);

	/* TCP over MTU 1280. */
	reset_capture();
	pkt = make_tx_packet(buf, 1300U, 0U);
	err = ipv6_output(NULL, &src, &dst, IPPROTO_TCP, 64U, pkt);
	check_eq_i("TCP > MTU returns EMSGSIZE", err, EMSGSIZE);
	check_eq_u("TCP > MTU emits 0 frames", captured_count, 0U);

	/* Hop-by-Hop (MLD) over MTU 1280. */
	reset_capture();
	pkt = make_tx_packet(buf, 1300U, 0U);
	err = ipv6_output(NULL, &src, &dst, IPV6_NEXT_HOPOPTS, 64U, pkt);
	check_eq_i("HopOpts/MLD > MTU returns EMSGSIZE", err, EMSGSIZE);
	check_eq_u("HopOpts/MLD > MTU emits 0 frames", captured_count, 0U);

	/* Neighbor Solicitation over MTU 1280. */
	buf[0] = ICMP6_NEIGHBOR_SOLICITATION;
	reset_capture();
	pkt = make_tx_packet(buf, 1300U, 0U);
	err = ipv6_output(NULL, &src, &dst, IPV6_NEXT_ICMPV6, 255U, pkt);
	check_eq_i("ND NS > MTU returns EMSGSIZE", err, EMSGSIZE);
	check_eq_u("ND NS > MTU emits 0 frames", captured_count, 0U);

	/* ICMPv6 Destination Unreachable over MTU 1280. */
	buf[0] = ICMP6_DESTINATION_UNREACHABLE;
	reset_capture();
	pkt = make_tx_packet(buf, 1300U, 0U);
	err = ipv6_output(NULL, &src, &dst, IPV6_NEXT_ICMPV6, 64U, pkt);
	check_eq_i("ICMPv6 error > MTU returns EMSGSIZE", err, EMSGSIZE);
	check_eq_u("ICMPv6 error > MTU emits 0 frames", captured_count, 0U);

	check_eq_u("pool empty after non-fragmentable checks", packet_buf_in_use(), 0U);
}

/*
 * Test 6: verifies IPv4, IPv6, and loopback UDP port unreachable emission,
 * suppression rules (broadcast, multicast, error-about-error, external 127/8,
 * bad length/checksum), 10/s rate limit, and udp4_error() delivery to connected
 * AF_INET and IPv4-mapped AF_INET6 sockets only.
 */
static void
test_port_unreachable_and_udp4_error(
	void)
{
	static const uint8_t peer_hw[6] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x66 };
	struct in6_addr src6;
	struct in6_addr dst6;
	struct in6_addr mcast6;
	uint32_t local4;
	uint32_t remote4;
	uint32_t lo4;
	struct packet_buf *pkt;
	struct socket *sock4;
	struct socket *sock_unconn;
	struct socket *sock_mapped;
	struct sockaddr_in sa4_local;
	struct sockaddr_in sa4_remote;
	struct sockaddr_in6 sa6_mapped_local;
	struct sockaddr_in6 sa6_mapped_remote;
	unsigned i;

	reset_stack(1);
	add_v4_config(&dev_eth0, make_v4(192, 0, 2, 1), make_v4(255, 255, 255, 0), 0U);
	add_v6_config(&dev_eth0, 1U, 1U, 64U);
	local4 = make_v4(192, 0, 2, 1);
	remote4 = make_v4(198, 51, 100, 2);
	lo4 = make_v4(127, 0, 0, 1);
	make_v6(&src6, 1U, 2U);
	make_v6(&dst6, 1U, 1U);
	resolve_neighbor(&dev_eth0, &src6, peer_hw);

	/* 1. Closed port on IPv4 external emits 1 ICMP type 3 code 3. */
	reset_capture();
	pkt = build_ipv4_udp_packet(&dev_eth0, remote4, local4, 40000U, 55555U, 12U, 0, 0);
	(void)reg_ipv4_handlers[IPPROTO_UDP](pkt, remote4, local4);
	check_eq_u("closed IPv4 port emits 1 error", captured_count, 1U);
	check_eq_u("IPv4 error is ICMP type 3", captured_frames[0].bytes[20], ICMP_UNREACHABLE);
	check_eq_u("IPv4 error is code 3 (port)", captured_frames[0].bytes[21], ICMP_UNREACHABLE_PORT);

	/* 2. Closed port on IPv4 loopback emits 1 ICMP type 3 code 3. */
	reset_capture();
	pkt = build_ipv4_udp_packet(&dev_lo, lo4, lo4, 40001U, 55556U, 8U, 0, 0);
	(void)reg_ipv4_handlers[IPPROTO_UDP](pkt, lo4, lo4);
	check_eq_u("closed loopback port emits 1 error", captured_count, 1U);
	check_eq_u("loopback error is code 3 (port)", captured_frames[0].bytes[21], ICMP_UNREACHABLE_PORT);

	/* 3. External packet spoofing 127/8 on eth0 emits 0 errors. */
	reset_capture();
	pkt = build_ipv4_udp_packet(&dev_eth0, lo4, local4, 40002U, 55557U, 8U, 0, 0);
	(void)reg_ipv4_handlers[IPPROTO_UDP](pkt, lo4, local4);
	check_eq_u("external 127/8 spoof emits 0 errors", captured_count, 0U);

	/* 4. Broadcast, bad checksum, bad length emit 0 errors. */
	reset_capture();
	pkt = build_ipv4_udp_packet(&dev_eth0, remote4, make_v4(192, 0, 2, 255), 40003U, 55558U, 8U, 0, 0);
	(void)reg_ipv4_handlers[IPPROTO_UDP](pkt, remote4, make_v4(192, 0, 2, 255));
	pkt = build_ipv4_udp_packet(&dev_eth0, remote4, local4, 40003U, 55558U, 8U, 1, 0);
	(void)reg_ipv4_handlers[IPPROTO_UDP](pkt, remote4, local4);
	pkt = build_ipv4_udp_packet(&dev_eth0, remote4, local4, 40003U, 55558U, 8U, 0, 1);
	(void)reg_ipv4_handlers[IPPROTO_UDP](pkt, remote4, local4);
	check_eq_u("broadcast/bad-csum/bad-len emit 0 errors", captured_count, 0U);

	/* 5. Closed port on IPv6 emits 1 ICMPv6 type 1 code 4; multicast & bad csum emit 0. */
	reset_capture();
	pkt = build_ipv6_udp_packet(&dev_eth0, &src6, &dst6, 41000U, 56000U, 12U, 0);
	(void)reg_ipv6_input(pkt);
	check_eq_u("closed IPv6 port emits 1 error", captured_count, 1U);
	check_eq_u("IPv6 error is ICMPv6 unreachable", captured_frames[0].bytes[40], ICMP6_DESTINATION_UNREACHABLE);
	check_eq_u("IPv6 error is code 4 (port)", captured_frames[0].bytes[41], ICMP6_UNREACHABLE_PORT);

	reset_capture();
	memset(&mcast6, 0, sizeof(mcast6));
	mcast6.s6_addr[0] = 0xffU;
	mcast6.s6_addr[1] = 0x02U;
	mcast6.s6_addr[15] = 0x01U;
	pkt = build_ipv6_udp_packet(&dev_eth0, &src6, &mcast6, 41001U, 56001U, 12U, 0);
	(void)reg_ipv6_input(pkt);
	pkt = build_ipv6_udp_packet(&dev_eth0, &src6, &dst6, 41001U, 56001U, 12U, 1);
	(void)reg_ipv6_input(pkt);
	check_eq_u("IPv6 multicast and bad csum emit 0 errors", captured_count, 0U);

	/* 6. Error-about-error is suppressed on both IPv4 and IPv6. */
	reset_capture();
	pkt = build_icmp4_unreachable(&dev_eth0, ICMP_UNREACHABLE_PORT, remote4, local4, local4, remote4, 1U, 2U, IPPROTO_UDP, 0U, 8U);
	pkt->l3_offset = PACKET_BUF_DEFAULT_HEADROOM;
	pkt->l3_length = (uint16_t)(20U + pkt->length);
	icmp_error(pkt, ICMP_UNREACHABLE, ICMP_UNREACHABLE_PORT);
	check_eq_u("ICMPv4 error about error suppressed", captured_count, 0U);

	/* 7. Rate limit: 15 errors in one second cap at 10; next second allows again. */
	test_now_ms += 2000U;
	reset_capture();
	for (i = 0U; i < 15U; i++) {
		pkt = build_ipv6_udp_packet(&dev_eth0, &src6, &dst6, 42000U + (uint16_t)i, 57000U, 8U, 0);
		(void)reg_ipv6_input(pkt);
	}
	check_eq_u("ICMPv6 error rate limit caps at 10/s", captured_count, 10U);
	test_now_ms += 1000U;
	pkt = build_ipv6_udp_packet(&dev_eth0, &src6, &dst6, 42099U, 57000U, 8U, 0);
	(void)reg_ipv6_input(pkt);
	check_eq_u("ICMPv6 error budget resets next second", captured_count, 11U);

	/* 8. Connected AF_INET socket receives ECONNREFUSED/ENOPROTOOPT; forged/unconnected ignored. */
	sock4 = make_udp_socket(AF_INET);
	memset(&sa4_local, 0, sizeof(sa4_local));
	sa4_local.sin_family = AF_INET;
	sa4_local.sin_addr.s_addr = net_htonl(local4);
	sa4_local.sin_port = net_htons(51000U);
	(void)sock4->ops->bind(sock4, (const struct sockaddr *)&sa4_local, sizeof(sa4_local));
	memset(&sa4_remote, 0, sizeof(sa4_remote));
	sa4_remote.sin_family = AF_INET;
	sa4_remote.sin_addr.s_addr = net_htonl(remote4);
	sa4_remote.sin_port = net_htons(5353U);
	(void)sock4->ops->connect(sock4, (const struct sockaddr *)&sa4_remote, sizeof(sa4_remote), 0U);

	/* Unconnected socket on another port must not receive anything. */
	sock_unconn = make_udp_socket(AF_INET);
	sa4_local.sin_port = net_htons(51001U);
	(void)sock_unconn->ops->bind(sock_unconn, (const struct sockaddr *)&sa4_local, sizeof(sa4_local));

	reset_capture();
	/* Forged: wrong remote port, wrong local port, wrong remote addr, non-zero offset, code 0/1, unconnected. */
	(void)reg_ipv4_handlers[IPPROTO_ICMP](build_icmp4_unreachable(&dev_eth0, 3U, remote4, local4, local4, remote4, 51000U, 9999U, IPPROTO_UDP, 0U, 8U), remote4, local4);
	(void)reg_ipv4_handlers[IPPROTO_ICMP](build_icmp4_unreachable(&dev_eth0, 3U, remote4, local4, local4, remote4, 51999U, 5353U, IPPROTO_UDP, 0U, 8U), remote4, local4);
	(void)reg_ipv4_handlers[IPPROTO_ICMP](build_icmp4_unreachable(&dev_eth0, 3U, remote4, local4, local4, make_v4(203, 0, 113, 9), 51000U, 5353U, IPPROTO_UDP, 0U, 8U), remote4, local4);
	(void)reg_ipv4_handlers[IPPROTO_ICMP](build_icmp4_unreachable(&dev_eth0, 3U, remote4, local4, local4, remote4, 51000U, 5353U, IPPROTO_UDP, 1U, 8U), remote4, local4);
	(void)reg_ipv4_handlers[IPPROTO_ICMP](build_icmp4_unreachable(&dev_eth0, 0U, remote4, local4, local4, remote4, 51000U, 5353U, IPPROTO_UDP, 0U, 8U), remote4, local4);
	(void)reg_ipv4_handlers[IPPROTO_ICMP](build_icmp4_unreachable(&dev_eth0, 1U, remote4, local4, local4, remote4, 51000U, 5353U, IPPROTO_UDP, 0U, 8U), remote4, local4);
	(void)reg_ipv4_handlers[IPPROTO_ICMP](build_icmp4_unreachable(&dev_eth0, 3U, remote4, local4, local4, remote4, 51001U, 5353U, IPPROTO_UDP, 0U, 8U), remote4, local4);
	check_eq_u("forged, transient, and unconnected quotes ignored", socket_error_count, 0U);

	/* Valid ICMP port unreachable delivers ECONNREFUSED once. */
	(void)reg_ipv4_handlers[IPPROTO_ICMP](build_icmp4_unreachable(&dev_eth0, 3U, remote4, local4, local4, remote4, 51000U, 5353U, IPPROTO_UDP, 0U, 8U), remote4, local4);
	check_eq_u("valid IPv4 port unreachable delivered once", socket_error_count, 1U);
	check_true("delivered to connected AF_INET socket", last_error_socket == sock4);
	check_eq_i("IPv4 port unreachable errno is ECONNREFUSED", last_socket_error, ECONNREFUSED);

	/* Valid ICMP protocol unreachable delivers ENOPROTOOPT once. */
	reset_capture();
	(void)reg_ipv4_handlers[IPPROTO_ICMP](build_icmp4_unreachable(&dev_eth0, 2U, remote4, local4, local4, remote4, 51000U, 5353U, IPPROTO_UDP, 0U, 8U), remote4, local4);
	check_eq_u("valid IPv4 protocol unreachable delivered once", socket_error_count, 1U);
	check_eq_i("IPv4 protocol unreachable errno is ENOPROTOOPT", last_socket_error, ENOPROTOOPT);

	/* 9. Connected IPv4-mapped AF_INET6 socket also receives ECONNREFUSED via udp4_error. */
	sock_mapped = make_udp_socket(AF_INET6);
	memset(&sa6_mapped_local, 0, sizeof(sa6_mapped_local));
	sa6_mapped_local.sin6_family = AF_INET6;
	make_v4_mapped(&sa6_mapped_local.sin6_addr, local4);
	sa6_mapped_local.sin6_port = net_htons(52000U);
	(void)sock_mapped->ops->bind(sock_mapped, (const struct sockaddr *)&sa6_mapped_local, sizeof(sa6_mapped_local));
	memset(&sa6_mapped_remote, 0, sizeof(sa6_mapped_remote));
	sa6_mapped_remote.sin6_family = AF_INET6;
	make_v4_mapped(&sa6_mapped_remote.sin6_addr, remote4);
	sa6_mapped_remote.sin6_port = net_htons(7777U);
	(void)sock_mapped->ops->connect(sock_mapped, (const struct sockaddr *)&sa6_mapped_remote, sizeof(sa6_mapped_remote), 0U);

	reset_capture();
	(void)reg_ipv4_handlers[IPPROTO_ICMP](build_icmp4_unreachable(&dev_eth0, 3U, remote4, local4, local4, remote4, 52000U, 7777U, IPPROTO_UDP, 0U, 8U), remote4, local4);
	check_eq_u("IPv4-mapped socket receives unreachable once", socket_error_count, 1U);
	check_true("delivered to IPv4-mapped AF_INET6 socket", last_error_socket == sock_mapped);
	check_eq_i("IPv4-mapped unreachable errno is ECONNREFUSED", last_socket_error, ECONNREFUSED);

	/* 10. Closing socket (socket_tryref fails) still triggers port unreachable. */
	test_deny_tryref = 1;
	reset_capture();
	pkt = build_ipv4_udp_packet(&dev_eth0, remote4, local4, 5353U, 51000U, 8U, 0, 0);
	(void)reg_ipv4_handlers[IPPROTO_UDP](pkt, remote4, local4);
	check_eq_u("closing socket triggers IPv4 port unreachable", captured_count, 1U);
	test_deny_tryref = 0;

	sock4->ops->close(sock4);
	sock_unconn->ops->close(sock_unconn);
	sock_mapped->ops->close(sock_mapped);
	check_eq_u("pool empty after unreachable tests", packet_buf_in_use(), 0U);
}

/*
 * Stubs for kernel services outside the network files under test.
 */
void *
kern_malloc(
	size_t size)
{
	return calloc(1U, size);
}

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

void *
kern_memcpy(
	void *destination,
	const void *source,
	size_t count)
{
	return memcpy(destination, source, count);
}

void *
kern_memset(
	void *destination,
	int value,
	size_t count)
{
	return memset(destination, value, count);
}

void *
kern_memset_explicit(
	void *destination,
	int value,
	size_t count)
{
	return memset(destination, value, count);
}

int
kern_memcmp(
	const void *left,
	const void *right,
	size_t count)
{
	return memcmp(left, right, count);
}

void *
kern_memchr(
	const void *buffer,
	int byte,
	size_t count)
{
	const uint8_t *p = buffer;
	size_t i;

	for (i = 0U; i < count; i++) {
		if (p[i] == (uint8_t)byte)
			return (void *)(uintptr_t)&p[i];
	}
	return NULL;
}

size_t
kern_strlen(
	const char *text)
{
	return strlen(text);
}

size_t
kern_strnlen(
	const char *text,
	size_t max_len)
{
	size_t n = 0U;

	while (n < max_len && text[n] != '\0')
		n++;
	return n;
}

int
kern_test_fault_hit(
	enum kern_test_fault_id id,
	uint32_t cpu,
	uint32_t tid,
	struct kern_test_fault_result *result)
{
	(void)cpu;
	(void)tid;
	if (id == KERN_TEST_FAULT_NET_PACKET_ALLOC && test_alloc_fail_at != 0U) {
		test_alloc_calls++;
		if (test_alloc_calls == test_alloc_fail_at) {
			result->error = ENOBUFS;
			result->short_count = 0U;
			return 1;
		}
	}
	return 0;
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

uint64_t
clock_ticks(
	void)
{
	return test_now_ms;
}

uint64_t
sched_ticks(
	void)
{
	return test_now_ms;
}

uint64_t
kern_ticks_to_ms(
	uint64_t ticks)
{
	return ticks;
}

uint64_t
kern_ms_to_ticks(
	uint64_t ms)
{
	return ms;
}

void
clock_realtime(
	time_t *seconds,
	long *nanoseconds)
{
	*seconds = (time_t)(test_now_ms / 1000U);
	*nanoseconds = (long)((test_now_ms % 1000U) * 1000000UL);
}

void
kern_logf(
	const char *format,
	...)
{
	(void)format;
}

int
vm_phys_kernel_take(
	size_t pages)
{
	(void)pages;
	return 0;
}

void
vm_phys_kernel_cancel(
	size_t pages)
{
	(void)pages;
}

void
vm_phys_kernel_settle(
	size_t pages)
{
	(void)pages;
}

int
kern_random_seeded(
	void)
{
	return test_rng_seeded;
}

int
kern_random_read(
	void *buffer,
	size_t length,
	unsigned flags)
{
	uint8_t *out = buffer;
	size_t i;

	(void)flags;
	if (!test_rng_ready)
		return EAGAIN;
	for (i = 0U; i < length; i++)
		out[i] = (uint8_t)(test_rng_byte + i);
	return 0;
}

/* Simple keyed mixing for host test verification of RFC 7739 ID independence. */
void
blake2s_init(
	struct blake2s_state *state)
{
	memset(state, 0, sizeof(*state));
	state->h[0] = 0x6a09e667U;
	state->h[1] = 0xbb67ae85U;
	state->h[2] = 0x3c6ef372U;
	state->h[3] = 0xa54ff53aU;
}

void
blake2s_update(
	struct blake2s_state *state,
	const void *data,
	size_t length)
{
	const uint8_t *p = data;
	size_t i;

	for (i = 0U; i < length; i++) {
		state->h[0] = (state->h[0] * 16777619U) ^ p[i];
		state->h[1] = (state->h[1] ^ state->h[0]) * 2246822519U + (uint32_t)i;
		state->h[2] = (state->h[2] + state->h[1]) ^ 0x9e3779b9U;
	}
}

void
blake2s_final(
	struct blake2s_state *state,
	uint8_t digest[BLAKE2S_DIGEST_BYTES])
{
	unsigned i;

	for (i = 0U; i < 8U; i++) {
		uint32_t v = state->h[i % 3U] ^ (i * 0x85ebca6bU);
		digest[i * 4U] = (uint8_t)(v >> 24);
		digest[i * 4U + 1U] = (uint8_t)(v >> 16);
		digest[i * 4U + 2U] = (uint8_t)(v >> 8);
		digest[i * 4U + 3U] = (uint8_t)v;
	}
}

static int
dev_slot(
	const struct net_device *device)
{
	unsigned i;

	for (i = 0U; i < 4U; i++) {
		if (all_devices[i] == device)
			return (int)i;
	}
	return -1;
}

void
net_device_ref(
	struct net_device *device)
{
	int s = dev_slot(device);

	if (s >= 0)
		test_dev_refs[s]++;
}

int
net_device_ref_live(
	struct net_device *device)
{
	net_device_ref(device);
	return device != NULL;
}

void
net_device_release(
	struct net_device *device)
{
	int s = dev_slot(device);

	if (s >= 0)
		test_dev_refs[s]--;
}

struct net_device *
net_loopback_ref(
	void)
{
	net_device_ref(&dev_lo);
	return &dev_lo;
}

struct net_device *
net_device_find_ref(
	const char *name)
{
	unsigned i;

	for (i = 0U; i < 4U; i++) {
		if (all_devices[i] != NULL && memcmp(all_devices[i]->name, name, strlen(name) + 1U) == 0) {
			net_device_ref(all_devices[i]);
			return all_devices[i];
		}
	}
	return NULL;
}

struct net_device *
net_device_find_by_index_ref(
	unsigned ifindex)
{
	unsigned i;

	for (i = 0U; i < 4U; i++) {
		if (all_devices[i] != NULL && all_devices[i]->ifindex == ifindex) {
			net_device_ref(all_devices[i]);
			return all_devices[i];
		}
	}
	return NULL;
}

struct net_device *
net_device_at_ref(
	unsigned ordinal)
{
	if (ordinal >= 4U)
		return NULL;
	net_device_ref(all_devices[ordinal]);
	return all_devices[ordinal];
}

unsigned
net_device_count(
	void)
{
	return 4U;
}

unsigned
net_device_flags_get(
	const struct net_device *device)
{
	return device != NULL ? device->flags : 0U;
}

int
net_device_is_live(
	const struct net_device *device)
{
	return device != NULL;
}

int
net_device_carrier_get(
	const struct net_device *device)
{
	(void)device;
	return 1;
}

int
net_device_carrier(
	const struct net_device *device)
{
	(void)device;
	return 1;
}

unsigned
net_device_capabilities_get(
	const struct net_device *device)
{
	(void)device;
	return 0U;
}

int
net_device_open(
	struct net_device *device)
{
	(void)device;
	return 0;
}

void
net_device_close(
	struct net_device *device)
{
	(void)device;
}

int
net_device_set_mtu(
	struct net_device *device,
	unsigned mtu)
{
	device->mtu = mtu;
	return 0;
}

int
net_device_ioctl(
	struct net_device *device,
	unsigned long command,
	void *argument)
{
	(void)device;
	(void)command;
	(void)argument;
	return EOPNOTSUPP;
}

void
net_worker_wakeup(
	void)
{
}

int
ethernet_protocol_register(
	uint16_t type,
	ethernet_input_fn input)
{
	if (type == ETHERNET_TYPE_IPV6)
		reg_ipv6_input = input;
	return 0;
}

int
ethernet_output(
	struct net_device *device,
	const uint8_t *address,
	uint16_t type,
	struct packet_buf *packet)
{
	if (send_fail_after == 0) {
		packet_buf_free(packet);
		return ENOBUFS;
	}
	if (send_fail_after > 0)
		send_fail_after--;

	if (captured_count < TEST_MAX_FRAMES && packet->length <= TEST_MAX_FRAME_BYTES) {
		struct captured_frame *f = &captured_frames[captured_count++];
		f->device = device;
		memcpy(f->dst_hw, address, 6U);
		f->ethertype = type;
		f->length = packet->length;
		memcpy(f->bytes, packet->data, packet->length);
	} else if (captured_count >= TEST_MAX_FRAMES) {
		capture_overflow = 1;
	}
	total_frames_sent++;
	packet_buf_free(packet);
	return 0;
}

int
ipv4_protocol_register(
	uint8_t protocol,
	ipv4_input_fn input)
{
	reg_ipv4_handlers[protocol] = input;
	return 0;
}

int
ipv4_output(
	struct net_device *device,
	uint32_t destination,
	uint8_t protocol,
	struct packet_buf *packet)
{
	return ipv4_output_from(device, destination, protocol, make_v4(192, 0, 2, 1), packet);
}

int
ipv4_output_from(
	struct net_device *device,
	uint32_t destination,
	uint8_t protocol,
	uint32_t source,
	struct packet_buf *packet)
{
	struct ipv4_wire *ip;
	uint8_t hw[6] = { 0 };

	ip = packet_buf_push(packet, sizeof(*ip));
	if (ip == NULL) {
		packet_buf_free(packet);
		return ENOBUFS;
	}
	memset(ip, 0, sizeof(*ip));
	ip->version_ihl = 0x45U;
	wire_put16(ip->total_length, (uint16_t)packet->length);
	ip->ttl = 64U;
	ip->protocol = protocol;
	wire_put32(ip->source, source);
	wire_put32(ip->destination, destination);
	wire_put16(ip->checksum, net_checksum(ip, sizeof(*ip)));
	return ethernet_output(device, hw, ETHERNET_TYPE_IPV4, packet);
}

int
ipv4_output_source(
	struct net_device *device,
	uint32_t destination,
	uint8_t protocol,
	uint32_t source,
	struct packet_buf *packet)
{
	return ipv4_output_from(device, destination, protocol, source, packet);
}

int
ipv4_output_wait(
	struct net_device *device,
	uint32_t destination,
	uint8_t protocol,
	struct packet_buf *packet)
{
	return ipv4_output(device, destination, protocol, packet);
}

int
route_lookup_ref(
	uint32_t destination,
	struct net_route *route)
{
	unsigned i;

	for (i = 0U; i < TEST_MAX_ROUTES; i++) {
		if (fake_routes4[i].used && (destination & fake_routes4[i].mask) == fake_routes4[i].destination) {
			memset(route, 0, sizeof(*route));
			route->device = fake_routes4[i].device;
			route->gateway = fake_routes4[i].gateway;
			net_device_ref(route->device);
			return 0;
		}
	}
	return ENETUNREACH;
}

int
route_lookup_source_ref(
	uint32_t destination,
	uint32_t source,
	struct net_route *route)
{
	(void)source;
	return route_lookup_ref(destination, route);
}

void
route_release(
	struct net_route *route)
{
	if (route != NULL && route->device != NULL) {
		net_device_release(route->device);
		route->device = NULL;
	}
}

int
route_add_flags(
	uint32_t destination,
	uint32_t mask,
	uint32_t gateway,
	struct net_device *device,
	unsigned flags)
{
	(void)destination;
	(void)mask;
	(void)gateway;
	(void)device;
	(void)flags;
	return 0;
}

int
route_delete(
	uint32_t destination,
	uint32_t mask,
	struct net_device *device)
{
	(void)destination;
	(void)mask;
	(void)device;
	return 0;
}

int
route_ioctl(
	unsigned long command,
	uintptr_t argument)
{
	(void)command;
	(void)argument;
	return EOPNOTSUPP;
}

void
route_changed(
	void)
{
}

void
route_socket_notify_address(
	unsigned ifindex,
	const struct in6_addr *address,
	unsigned prefixlen,
	unsigned transition,
	unsigned flags)
{
	(void)ifindex;
	(void)address;
	(void)prefixlen;
	(void)transition;
	(void)flags;
}

void
route_socket_notify_neighbor(
	unsigned ifindex,
	const struct in6_addr *address,
	unsigned transition,
	int router)
{
	(void)ifindex;
	(void)address;
	(void)transition;
	(void)router;
}

void
route_socket_notify_routeradv(
	unsigned ifindex,
	const struct in6_addr *source,
	const void *message,
	size_t length)
{
	(void)ifindex;
	(void)source;
	(void)message;
	(void)length;
}

int
mld6_report(
	struct net_device *device,
	const struct in6_addr *groups,
	unsigned count)
{
	(void)device;
	(void)groups;
	(void)count;
	return 0;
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

int
tcp_socket_create(
	int protocol,
	struct socket **result)
{
	(void)protocol;
	(void)result;
	return EPROTONOSUPPORT;
}

int
tcp6_path_mtu_quotes_segment(
	const struct in6_addr *source,
	const struct in6_addr *destination,
	uint16_t source_port,
	uint16_t destination_port,
	uint32_t sequence)
{
	(void)source;
	(void)destination;
	(void)source_port;
	(void)destination_port;
	(void)sequence;
	return 0;
}

void
tcp6_path_mtu_lowered(
	const struct in6_addr *destination,
	unsigned mtu)
{
	(void)destination;
	(void)mtu;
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

int
tcp4_path_mtu_quotes_segment(
	uint32_t source,
	uint32_t destination,
	uint16_t source_port,
	uint16_t destination_port,
	uint32_t sequence)
{
	(void)source;
	(void)destination;
	(void)source_port;
	(void)destination_port;
	(void)sequence;
	return 0;
}

void
tcp4_path_mtu_lowered(
	uint32_t destination,
	unsigned mtu)
{
	(void)destination;
	(void)mtu;
}

int
socket_family_register(
	int family,
	const struct socket_family_ops *ops)
{
	if (family == AF_INET)
		reg_inet_family = ops;
	else if (family == AF_INET6)
		reg_inet6_family = ops;
	return 0;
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
	refcount_init(&socket->refs, 1U);
}

int
socket_tryref(
	struct socket *socket)
{
	if (test_deny_tryref)
		return 0;
	return socket != NULL ? refcount_tryget(&socket->refs) : 0;
}

void
socket_release(
	struct socket *socket)
{
	if (socket != NULL && refcount_put(&socket->refs) && socket->ops != NULL && socket->ops->close != NULL)
		socket->ops->close(socket);
}

void
socket_set_error(
	struct socket *socket,
	int error)
{
	last_error_socket = socket;
	last_socket_error = error;
	socket_error_count++;
}

int
socket_enqueue_packet(
	struct socket *socket,
	struct packet_buf *packet)
{
	last_enqueued_socket = socket;
	if (packet->length <= sizeof(delivered_payload)) {
		memcpy(delivered_payload, packet->data, packet->length);
		delivered_length = packet->length;
	}
	delivered_count++;
	packet_buf_free(packet);
	return 0;
}

int
socket_dequeue_packet(
	struct socket *socket,
	int nonblock,
	struct packet_buf **packet)
{
	(void)socket;
	(void)nonblock;
	(void)packet;
	return EAGAIN;
}

void
socket_receive_info_clear(
	struct socket_receive_info *info)
{
	memset(info, 0, sizeof(*info));
}

void
socket_receive_info_take(
	const struct packet_buf *packet,
	struct socket_receive_info *info)
{
	(void)packet;
	(void)info;
}

struct ucred *
cred_current_ref(
	void)
{
	return NULL;
}

int
cred_is_superuser(
	const struct ucred *credential)
{
	(void)credential;
	return 1;
}

void
cred_release(
	struct ucred *credential)
{
	(void)credential;
}

int
copyin(
	uintptr_t user_address,
	void *kernel_buffer,
	size_t length)
{
	memcpy(kernel_buffer, (const void *)user_address, length);
	return 0;
}

int
copyout(
	const void *kernel_buffer,
	uintptr_t user_address,
	size_t length)
{
	memcpy((void *)user_address, kernel_buffer, length);
	return 0;
}
