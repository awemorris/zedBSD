/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of when IPv6's timers run (ipv6_timer_run,
 * ipv6_timer_next_deadline).
 *
 * The network worker calls ipv6_timer_run on every pass, and sleeps until
 * ipv6_timer_next_deadline when it has nothing to do.  A pass before
 * anything is due does no work, so whatever sets a time must bring the next
 * run forward.  The kernel's ipv6.c, nd6.c and in6*.c are built with a
 * virtual clock, three devices and an output that writes down what is sent
 * and told and when:
 *
 * - each scenario gives the times at which the work is to be done;
 * - each is run with a busy worker (a pass every millisecond) and with an
 *   idle one (a pass only when the deadline has come), and both must write
 *   the same;
 * - random operations are run both ways too, and after every pass no address
 *   and no route may be left whose time has come.
 */

#include "kern/net/ethernet.h"
#include "kern/net/net-device.h"
#include "kern/net/packet-buf.h"
#include "kern/net/route.h"
#include "kern/net/socket.h"
#include "kern/lock.h"
#include <kern/random.h>
#include <kern/random-crypto.h>
#include "src/kern/net/internal.h"
#include "src/kern/net/ipv6.h"
#include "src/kern/net/wire.h"
#include <kern/kcrt.h>

#include <uapi/errno.h>
#include <uapi/route.h>
#include <stdarg.h>

/* The host C library's functions the test calls (the kernel's headers are on the path). */
extern int printf(const char *format, ...);
extern int snprintf(char *text, size_t size, const char *format, ...);
extern void *calloc(size_t count, size_t size);
extern void free(void *pointer);
extern void *memcpy(void *destination, const void *source, size_t count);
extern void *memset(void *destination, int value, size_t count);
extern int memcmp(const void *left, const void *right, size_t count);
extern int strcmp(const char *left, const char *right);
extern char *strstr(const char *text, const char *part);

/* IPv6's news of the devices; weak, so that the test also links with a stack that looks at them on every pass. */
extern void ipv6_devices_changed(void) __attribute__((weak));

/* The most a run writes down, and the bytes of storage of a packet. */
#define TRACE_MAX	(1024U * 1024U)
#define PACKET_BYTES	2048U

/* The devices: the loopback and two Ethernets. */
#define DEVICES		3U

/* The operations of one random run, and the random runs. */
#define RANDOM_OPERATIONS	400U
#define RANDOM_RUNS		30U

/* The devices, the first `devices_live` of them in the registry. */
static struct net_device devices[DEVICES];
static unsigned devices_live;

/* The virtual clock in milliseconds, which is also the tick. */
static uint64_t now_ms;

/* 1 for the worker that passes every millisecond, 0 for the one that sleeps until the deadline. */
static int worker_busy;

/* What the run wrote down, and the text of the run before it to compare with. */
static char trace[TRACE_MAX];
static char trace_other[TRACE_MAX];
static size_t trace_length;

/* The looks at the registry of devices, the passes, and the packets not freed. */
static unsigned device_looks;
static unsigned passes;
static int packets_held;

/* The failures found. */
static unsigned failures;

/* The generator of the random runs. */
static uint32_t random_state;

/* A scenario: its name and what it does. */
struct scenario {
	const char *name;
	void (*run)(void);
};

static void write_down(const char *format, ...);
static void check(int right, const char *what);
static void expect(const char *line);
static void refuse(const char *part);
static void start(int busy, unsigned live);
static void pass(void);
static void run_until(uint64_t until_ms);
static void carrier_set(unsigned index, unsigned carrier);
static void address_make(struct in6_addr *address, unsigned high, unsigned low);
static struct packet_buf *packet_make(size_t length);
static void neighbor_advert(unsigned index, const struct in6_addr *target, unsigned flags);
static void overdue_check(void);
static void scenario_detection(void);
static void scenario_carrier(void);
static void scenario_device(void);
static void scenario_lifetime(void);
static void scenario_route(void);
static void scenario_neighbor(void);
static void scenario_reachable(void);
static void scenario_quiet(void);
static void scenario_no_carrier(void);
static uint32_t random_next(uint32_t bound);
static void random_run(uint32_t seed);

/* The scenarios. */
static const struct scenario scenarios[] = {
	{ "detection", scenario_detection },
	{ "carrier", scenario_carrier },
	{ "device", scenario_device },
	{ "lifetime", scenario_lifetime },
	{ "route", scenario_route },
	{ "neighbor", scenario_neighbor },
	{ "reachable", scenario_reachable },
	{ "quiet", scenario_quiet },
	{ "no-carrier", scenario_no_carrier }
};

/*
 * Runs every scenario and the random runs with both workers.
 */
int
main(
	int argc,
	char **argv)
{
	unsigned index;
	unsigned seed;
	int same;
	int print;

	/* --trace prints what each run wrote down, to compare two stacks. */
	print = 0;
	if (argc > 1) {
		same = strcmp(argv[1], "--trace");
		if (same == 0)
			print = 1;
	}

	/* Each scenario, busy and idle. */
	for (index = 0U; index < sizeof(scenarios) / sizeof(scenarios[0]); index++) {
		start(1, DEVICES);
		scenarios[index].run();
		if (print)
			printf("== %s\n%s", scenarios[index].name, trace);
		memcpy(trace_other, trace, sizeof(trace));

		/* The idle worker does the same at the same times. */
		start(0, DEVICES);
		scenarios[index].run();
		same = strcmp(trace, trace_other);
		check(same == 0, "the idle worker does what the busy one does");
		printf("ipv6-timer: %s: %u passes when idle\n", scenarios[index].name, passes);
	}

	/* The random runs, busy and idle. */
	for (seed = 1U; seed <= RANDOM_RUNS; seed++) {
		start(1, 1U);
		random_run(seed);
		if (print)
			printf("== random %u\n%s", seed, trace);
		memcpy(trace_other, trace, sizeof(trace));

		/* The same operations with the idle worker. */
		start(0, 1U);
		random_run(seed);
		same = strcmp(trace, trace_other);
		if (same != 0)
			printf("random run %u:\n", seed);
		check(same == 0, "the idle worker does what the busy one does");
	}

	/* The failures. */
	if (failures != 0U) {
		printf("ipv6-timer: FAIL (%u)\n", failures);
		return 1;
	}

	/* Succeeded: every time was kept. */
	printf("ipv6-timer: PASS\n");
	return 0;
}

/* An address's detection: a solicitation at once, the address the interface's a second later, then routers solicited. */
static void
scenario_detection(void)
{
	struct in6_addr address;

	/* A link-local address added at 5000. */
	run_until(5000U);
	address_make(&address, 0xfe80U, 1U);
	(void)ipv6_address_add(&devices[1], &address, 64U, 0U, IN6_LIFETIME_FOREVER, IN6_LIFETIME_FOREVER);
	run_until(30000U);

	/* The solicitation and the listener report at once, the address, and three router solicitations. */
	expect("5000 send if2 type135");
	expect("5000 report if2");
	expect("6000 address if2 ::1 change1");
	expect("6000 send if2 type133");
	expect("10000 send if2 type133");
	expect("14000 send if2 type133");
	refuse("18000 send");
}

/* A carrier that comes back: the detection starts again at once. */
static void
scenario_carrier(void)
{
	struct in6_addr address;

	/* An address detected, then the carrier gone for two and a half seconds. */
	run_until(1000U);
	address_make(&address, 0x2001U, 2U);
	(void)ipv6_address_add(&devices[1], &address, 64U, 0U, IN6_LIFETIME_FOREVER, IN6_LIFETIME_FOREVER);
	run_until(10100U);
	carrier_set(1U, 0U);
	run_until(12600U);
	carrier_set(1U, 1U);
	run_until(20000U);

	/* The busy worker sees it at once; the idle one is woken by the change here, as the drivers wake it. */
	expect("12600 send if2 type135");
	expect("12600 report if2");
	expect("13600 address if2 ::2");
}

/* A device that comes later: its record is there on the next pass. */
static void
scenario_device(void)
{
	struct in6_addr address;
	unsigned flags;
	int error;

	/* A registry of the loopback only, for a while. */
	devices_live = 1U;
	ipv6_init();
	run_until(3333U);

	/* The Ethernet comes. */
	devices_live = 2U;
	if (ipv6_devices_changed != NULL)
		ipv6_devices_changed();
	pass();

	/* It has a record: an address of it can be asked for without one being made. */
	address_make(&address, 0xfe80U, 3U);
	error = ipv6_address_state(&devices[1], &address, &flags);
	check(error == ENOENT, "a device without the address says so");
	error = ipv6_address_list(&devices[1], NULL, 0U, &flags, &error);
	check(error == 0, "a device that came has its record on the next pass");
}

/* The lifetimes: deprecated, then gone; and renewed to be shorter and longer. */
static void
scenario_lifetime(void)
{
	struct in6_addr address;

	/* Valid for 20 seconds, preferred for 8 (the time is a millisecond after a lifetime is over). */
	run_until(1000U);
	address_make(&address, 0x2001U, 4U);
	(void)ipv6_address_add(&devices[1], &address, 64U, IN6_ADDRESS_NODAD, 20U, 8U);
	run_until(30000U);
	expect("9001 address if2 ::4 change3");
	expect("21001 address if2 ::4 change4");

	/* Forever, then renewed to be short: the earlier time holds. */
	address_make(&address, 0x2001U, 5U);
	(void)ipv6_address_add(&devices[1], &address, 64U, IN6_ADDRESS_NODAD, IN6_LIFETIME_FOREVER, IN6_LIFETIME_FOREVER);
	run_until(40500U);
	(void)ipv6_address_add(&devices[1], &address, 64U, IN6_ADDRESS_NODAD, 2U, 1U);
	run_until(60000U);
	expect("41501 address if2 ::5 change3");
	expect("42501 address if2 ::5 change4");
}

/* A route that runs out. */
static void
scenario_route(void)
{
	struct in6_route route;
	struct in6_route found;
	int error;

	/* A default route for 7 seconds. */
	run_until(1000U);
	memset(&route, 0, sizeof(route));
	route.device = &devices[1];
	route.ifindex = devices[1].ifindex;
	address_make(&route.gateway, 0xfe80U, 9U);
	route.expires_ms = 8300U;
	error = ipv6_route_add(&route);
	check(error == 0, "the route is added");

	/* There until then, and gone then. */
	run_until(8299U);
	error = ipv6_route_get(0U, &found);
	check(error == 0, "the route is there before its time");
	run_until(8301U);
	error = ipv6_route_get(0U, &found);
	check(error != 0, "the route is gone at its time");
}

/* A neighbor that never answers: solicited three times a second apart, and the packet held for it dropped. */
static void
scenario_neighbor(void)
{
	struct in6_addr address;
	struct packet_buf *packet;

	/* A packet for it at 2345. */
	run_until(2345U);
	address_make(&address, 0xfe80U, 7U);
	packet = packet_make(64U);
	(void)nd6_output(&devices[1], &address, packet);
	run_until(20000U);
	expect("2345 send if2 type135");
	expect("3345 send if2 type135");
	expect("4345 send if2 type135");
	refuse("5345 send");
	check(packets_held == 0, "the held packet is dropped");
}

/* A neighbor that answers: reachable for a while, stale, and probed when it is used again. */
static void
scenario_reachable(void)
{
	struct in6_addr address;
	struct packet_buf *packet;

	/* Solicited, and an answer after 40 milliseconds: the held packet goes. */
	run_until(1000U);
	address_make(&address, 0xfe80U, 8U);
	packet = packet_make(64U);
	(void)nd6_output(&devices[1], &address, packet);
	run_until(1040U);
	neighbor_advert(1U, &address, ND6_ADVERT_SOLICITED | ND6_ADVERT_OVERRIDE);
	expect("1040 frame if2");

	/* Stale after 30 seconds; a packet then goes at once, and nothing confirms it: probed from 5 seconds later. */
	run_until(50000U);
	packet = packet_make(64U);
	(void)nd6_output(&devices[1], &address, packet);
	run_until(70000U);
	expect("50000 frame if2");
	expect("55000 send if2 type135");
	expect("56000 send if2 type135");
	expect("57000 send if2 type135");
	refuse("58000 send");

	/* Solicited again; stale after its time; an answer then makes it reachable for a while more, and stale again. */
	packet = packet_make(64U);
	(void)nd6_output(&devices[1], &address, packet);
	neighbor_advert(1U, &address, ND6_ADVERT_SOLICITED | ND6_ADVERT_OVERRIDE);
	run_until(110000U);
	neighbor_advert(1U, &address, ND6_ADVERT_SOLICITED | ND6_ADVERT_OVERRIDE);
	run_until(150000U);
	packet = packet_make(64U);
	(void)nd6_output(&devices[1], &address, packet);
	run_until(170000U);
	expect("155000 send if2 type135");
}

/* Nothing to do: the worker's passes do not look at the devices, and an idle worker is woken once a second. */
static void
scenario_quiet(void)
{
	struct in6_addr address;
	unsigned looks;
	unsigned before;

	/* Settled. */
	run_until(1000U);
	address_make(&address, 0x2001U, 6U);
	(void)ipv6_address_add(&devices[1], &address, 64U, 0U, IN6_LIFETIME_FOREVER, IN6_LIFETIME_FOREVER);
	run_until(20000U);

	/* Ten seconds: the look at the carrier each second only (one more or less for the ends). */
	looks = device_looks;
	before = passes;
	run_until(30000U);
	looks = device_looks - looks;
	check(ipv6_devices_changed == NULL || looks <= 11U * (DEVICES + 1U), "a pass with nothing due does not look at the devices");
	if (!worker_busy)
		check(passes - before <= 11U, "an idle worker is woken once a second");
}

/* An address on a device without carrier and one on the loopback device: they wait, and the worker sleeps. */
static void
scenario_no_carrier(void)
{
	struct in6_addr address;
	unsigned before;

	/* Neither has a time to run. */
	carrier_set(1U, 0U);
	run_until(1000U);
	address_make(&address, 0x2001U, 10U);
	(void)ipv6_address_add(&devices[1], &address, 64U, 0U, IN6_LIFETIME_FOREVER, IN6_LIFETIME_FOREVER);
	(void)ipv6_address_add(&devices[0], &address, 64U, 0U, IN6_LIFETIME_FOREVER, IN6_LIFETIME_FOREVER);
	before = passes;
	run_until(11000U);
	if (!worker_busy && ipv6_devices_changed != NULL)
		check(passes - before <= 12U, "a time that cannot run does not keep the worker awake");
	refuse("send if2");

	/* The carrier comes: detected at once. */
	carrier_set(1U, 1U);
	run_until(13000U);
	expect("11000 send if2 type135");
}

/* One random run: devices, addresses, routes, neighbors, carriers and time, in any order. */
static void
random_run(
	uint32_t seed)
{
	struct in6_addr address;
	struct in6_route route;
	struct packet_buf *packet;
	unsigned operation;
	unsigned choice;
	unsigned index;
	unsigned carrier;
	uint32_t valid;

	/* The operations. */
	random_state = seed * 2654435761U;
	for (operation = 0U; operation < RANDOM_OPERATIONS; operation++) {
		index = random_next(DEVICES);
		address_make(&address, random_next(2U) != 0U ? 0xfe80U : 0x2001U, 1U + random_next(12U));
		choice = random_next(12U);
		switch (choice) {
		case 0U:
		case 1U:
			valid = 1U + random_next(20U);
			(void)ipv6_address_add(&devices[index], &address, 64U, random_next(3U) == 0U ? IN6_ADDRESS_NODAD : 0U,
			    valid, random_next(valid + 1U));
			break;
		case 2U:
			(void)ipv6_address_add(&devices[index], &address, 64U, 0U, IN6_LIFETIME_FOREVER, IN6_LIFETIME_FOREVER);
			break;
		case 3U:
			(void)ipv6_address_remove(&devices[index], &address);
			break;
		case 4U:
			memset(&route, 0, sizeof(route));
			route.destination = address;
			route.prefixlen = 128U;
			route.device = &devices[index];
			route.ifindex = devices[index].ifindex;
			if (random_next(4U) != 0U)
				route.expires_ms = now_ms + 1U + random_next(9000U);
			(void)ipv6_route_add(&route);
			break;
		case 5U:
			carrier = random_next(3U) != 0U;
			carrier_set(1U + random_next(DEVICES - 1U), carrier);
			break;
		case 6U:
			(void)ipv6_enable(&devices[index], random_next(4U) != 0U);
			break;
		case 7U:
		case 8U:
			packet = packet_make(64U);
			(void)nd6_output(&devices[1U + random_next(DEVICES - 1U)], &address, packet);
			break;
		case 9U:
			neighbor_advert(1U + random_next(DEVICES - 1U), &address,
			    (random_next(2U) != 0U ? ND6_ADVERT_SOLICITED : 0U) | (random_next(2U) != 0U ? ND6_ADVERT_OVERRIDE : 0U));
			break;
		case 10U:
			ipv6_duplicate(&devices[index], &address);
			break;
		default:
			if (devices_live < DEVICES) {
				devices_live++;
				if (ipv6_devices_changed != NULL)
					ipv6_devices_changed();
			}

			break;
		}

		/* Time goes on: often not at all, sometimes seconds. */
		choice = random_next(8U);
		if (choice < 4U)
			run_until(now_ms + random_next(300U));
		if (choice == 4U)
			run_until(now_ms + random_next(7000U));
	}

	/* What is left settles. */
	run_until(now_ms + 60000U);
	check(packets_held == 0, "no packet is held at the end");
}

/* Begins a run: everything forgotten, the clock at 0, the devices with carrier. */
static void
start(
	int busy,
	unsigned live)
{
	unsigned index;

	/* The devices. */
	memset(devices, 0, sizeof(devices));
	for (index = 0U; index < DEVICES; index++) {
		devices[index].ifindex = index + 1U;
		devices[index].mtu = 1500U;
		devices[index].hwaddr_len = 6U;
		devices[index].hwaddr[5] = (uint8_t)(index + 1U);
		devices[index].carrier = 1U;
	}

	/* The first is the loopback. */
	devices[0].flags = NET_DEVICE_LOOPBACK;
	devices_live = live;

	/* The run. */
	worker_busy = busy;
	now_ms = 0U;
	trace_length = 0U;
	trace[0] = '\0';
	device_looks = 0U;
	passes = 0U;
	packets_held = 0;
	(void)ipv6_init();
	if (ipv6_devices_changed != NULL)
		ipv6_devices_changed();
}

/* One pass of the worker. */
static void
pass(void)
{
	/* The timers, and nothing left that was due. */
	passes++;
	ipv6_timer_run();
	overdue_check();
}

/* Lets the worker work until a time: each operation woke it, so it passes at once and then as it is due. */
static void
run_until(
	uint64_t until_ms)
{
	uint64_t deadline;

	/* Each millisecond. */
	pass();
	while (now_ms < until_ms) {
		now_ms++;
		deadline = ipv6_timer_next_deadline();
		if (worker_busy || (deadline != 0U && deadline <= now_ms))
			pass();
	}
}

/*
 * No address and no route is left whose time came, where the timers move
 * them on, unless the next pass is due at once (one takes a few at a time).
 */
static void
overdue_check(void)
{
	struct in6_address entries[IN6_ADDRESSES_MAX];
	struct in6_route route;
	unsigned index;
	unsigned entry;
	unsigned count;
	uint64_t deadline;
	int enabled;
	int error;

	/* The next pass is due already. */
	deadline = ipv6_timer_next_deadline();
	if (deadline <= now_ms)
		return;

	/* Each Ethernet's addresses, while it has carrier. */
	for (index = 1U; index < devices_live; index++) {
		error = ipv6_address_list(&devices[index], entries, IN6_ADDRESSES_MAX, &count, &enabled);
		if (error != 0 || !enabled || !devices[index].carrier)
			continue;
		for (entry = 0U; entry < count; entry++) {
			check(entries[entry].valid_ms == 0U || entries[entry].valid_ms > now_ms, "no address outlives its time");
			check(entries[entry].dad_ms == 0U || entries[entry].dad_ms > now_ms, "no detection is late");
		}
	}

	/* The routes. */
	for (index = 0U;; index++) {
		error = ipv6_route_get(index, &route);
		if (error != 0)
			break;
		check(route.expires_ms == 0U || route.expires_ms > now_ms, "no route outlives its time");
	}
}

/* Changes a device's carrier and tells IPv6, as net_device_set_carrier does. */
static void
carrier_set(
	unsigned index,
	unsigned carrier)
{
	/* Only a change is told. */
	if (devices[index].carrier == carrier)
		return;
	devices[index].carrier = carrier;
	if (ipv6_devices_changed != NULL)
		ipv6_devices_changed();
}

/* Makes the address high::low. */
static void
address_make(
	struct in6_addr *address,
	unsigned high,
	unsigned low)
{
	memset(address, 0, sizeof(*address));
	address->s6_addr[0] = (uint8_t)(high >> 8);
	address->s6_addr[1] = (uint8_t)high;
	address->s6_addr[15] = (uint8_t)low;
}

/* Makes a packet of zeros. */
static struct packet_buf *
packet_make(
	size_t length)
{
	struct packet_buf *packet;

	/* A packet with room before its data. */
	packet = packet_buf_alloc(PACKET_BUF_DEFAULT_HEADROOM);
	(void)packet_buf_append(packet, length);

	/* The caller's. */
	return packet;
}

/* Receives a neighbor's advertisement with its link address. */
static void
neighbor_advert(
	unsigned index,
	const struct in6_addr *target,
	unsigned flags)
{
	struct packet_buf *packet;
	struct nd6_neighbor_wire *message;
	struct in6_addr destination;

	/* The message and the target link address option. */
	packet = packet_make(sizeof(*message) + 8U);
	message = (struct nd6_neighbor_wire *)packet->data;
	message->header.type = ICMP6_NEIGHBOR_ADVERTISEMENT;
	message->header.data[0] = (uint8_t)flags;
	memcpy(message->target, target->s6_addr, 16U);
	packet->data[sizeof(*message)] = ND6_OPTION_TARGET_LINK;
	packet->data[sizeof(*message) + 1U] = 1U;
	packet->data[sizeof(*message) + 7U] = target->s6_addr[15];
	packet->device = &devices[index];

	/* To an address of ours, from the link. */
	address_make(&destination, 0xfe80U, 100U);
	nd6_input(packet, target, &destination, IPV6_HOP_LIMIT_ND);
}

/* Writes a line down with the time. */
static void
write_down(
	const char *format,
	...)
{
	extern int vsnprintf(char *text, size_t size, const char *form, va_list arguments);
	va_list arguments;

	/* Room for a line. */
	if (trace_length + 256U > TRACE_MAX) {
		check(0, "the trace has room");
		return;
	}

	/* The time and the line. */
	trace_length += (size_t)snprintf(trace + trace_length, 32U, "%llu ", (unsigned long long)now_ms);
	va_start(arguments, format);
	trace_length += (size_t)vsnprintf(trace + trace_length, 200U, format, arguments);
	va_end(arguments);
	trace_length += (size_t)snprintf(trace + trace_length, 8U, "\n");
}

/* Counts a failure and says what was to hold. */
static void
check(
	int right,
	const char *what)
{
	/* Held. */
	if (right)
		return;

	/* Not: the first ones are printed. */
	failures++;
	if (failures <= 20U)
		printf("ipv6-timer: at %llu (%s): not so: %s\n", (unsigned long long)now_ms, worker_busy ? "busy" : "idle", what);
}

/* A line that begins so was to be written down. */
static void
expect(
	const char *line)
{
	const char *found;

	/* Anywhere in what was written. */
	found = strstr(trace, line);
	check(found != NULL && (found == trace || found[-1] == '\n'), line);
}

/* Nothing written down is to have this in it. */
static void
refuse(
	const char *part)
{
	const char *found;

	/* Nowhere. */
	found = strstr(trace, part);
	check(found == NULL, part);
}

/* The next random number below a bound. */
static uint32_t
random_next(
	uint32_t bound)
{
	/* A step of xorshift. */
	random_state ^= random_state << 13;
	random_state ^= random_state >> 17;
	random_state ^= random_state << 5;
	return random_state % bound;
}

/*
 * What the stack calls: the clock.
 */
uint64_t
clock_ticks(void)
{
	return now_ms;
}

/* Milliseconds are ticks here. */
uint64_t
kern_ms_to_ticks(
	uint64_t milliseconds)
{
	return milliseconds;
}

/* Ticks are milliseconds here. */
uint64_t
kern_ticks_to_ms(
	uint64_t ticks)
{
	return ticks;
}

/* The locks of one thread. */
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

/* Takes nothing. */
unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	(void)lock;
	return 0UL;
}

/* Releases nothing. */
void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long flags)
{
	(void)lock;
	(void)flags;
}

/* The memory functions of the kernel. */
void *
kern_memcpy(
	void *destination,
	const void *source,
	size_t length)
{
	return memcpy(destination, source, length);
}

/* Fills memory. */
void *
kern_memset(
	void *destination,
	int value,
	size_t length)
{
	return memset(destination, value, length);
}

/* The log is silent. */
void
kern_logf(
	const char *format,
	...)
{
	(void)format;
}

/* A device of the registry, held. */
struct net_device *
net_device_at_ref(
	unsigned index)
{
	device_looks++;
	if (index >= devices_live)
		return NULL;
	return &devices[index];
}

/* The devices are never freed. */
void
net_device_ref(
	struct net_device *device)
{
	(void)device;
}

/* Every device of the registry is live. */
int
net_device_ref_live(
	struct net_device *device)
{
	return device < &devices[devices_live];
}

/* Nothing to let go. */
void
net_device_release(
	struct net_device *device)
{
	(void)device;
}

/* A device's flags. */
unsigned
net_device_flags_get(
	const struct net_device *device)
{
	return device->flags;
}

/* A device's carrier. */
int
net_device_carrier(
	const struct net_device *device)
{
	return device->carrier != 0U;
}

/* The loopback device, held. */
struct net_device *
net_loopback_ref(void)
{
	return &devices[0];
}

/* The worker is run by the test after each operation. */
void
net_worker_wakeup(void)
{
}

/* A packet with room before its data. */
struct packet_buf *
packet_buf_alloc(
	size_t headroom)
{
	struct packet_buf *packet;

	/* The packet and its storage. */
	packet = calloc(1U, sizeof(*packet));
	packet->storage = calloc(1U, PACKET_BYTES);
	packet->capacity = PACKET_BYTES;
	packet->data = packet->storage + headroom;
	packets_held++;
	return packet;
}

/* A packet sized for a caller's payload after headroom. */
struct packet_buf *
packet_buf_alloc_for(
	size_t headroom,
	size_t length,
	unsigned flags,
	int *error)
{
	(void)length;
	(void)flags;
	*error = 0;
	return packet_buf_alloc(headroom);
}

/* Stubs for RNG, BLAKE2s and explicit scrub used by ipv6.c fragment ID generation. */
int
kern_random_seeded(
	void)
{
	return 1;
}

int
kern_random_read(
	void *buffer,
	size_t length,
	unsigned flags)
{
	(void)flags;
	memset(buffer, 0x42, length);
	return 0;
}

void
blake2s_init(
	struct blake2s_state *state)
{
	memset(state, 0, sizeof(*state));
}

void
blake2s_update(
	struct blake2s_state *state,
	const void *data,
	size_t length)
{
	(void)state;
	(void)data;
	(void)length;
}

void
blake2s_final(
	struct blake2s_state *state,
	uint8_t digest[BLAKE2S_DIGEST_BYTES])
{
	(void)state;
	memset(digest, 0, BLAKE2S_DIGEST_BYTES);
}

void *
kern_memset_explicit(
	void *pointer,
	int value,
	size_t length)
{
	return memset(pointer, value, length);
}

/* Bytes at the end of a packet. */
void *
packet_buf_append(
	struct packet_buf *packet,
	size_t length)
{
	uint8_t *end;

	/* The end moves on. */
	end = packet->data + packet->length;
	packet->length += length;
	return end;
}

/* Bytes before a packet. */
void *
packet_buf_push(
	struct packet_buf *packet,
	size_t length)
{
	packet->data -= length;
	packet->length += length;
	return packet->data;
}

/* Bytes taken off the front. */
void *
packet_buf_pull(
	struct packet_buf *packet,
	size_t length)
{
	packet->data += length;
	packet->length -= length;
	return packet->data;
}

/* The end cut. */
int
packet_buf_trim(
	struct packet_buf *packet,
	size_t length)
{
	packet->length = length;
	return 0;
}

/* The packet is gone. */
void
packet_buf_free(
	struct packet_buf *packet)
{
	packets_held--;
	free(packet->storage);
	free(packet);
}

/* A frame sent. */
int
ethernet_output(
	struct net_device *device,
	const uint8_t *address,
	uint16_t type,
	struct packet_buf *packet)
{
	(void)type;
	write_down("frame if%u to %u", device->ifindex, (unsigned)address[5]);
	packet_buf_free(packet);
	return 0;
}

/* The stack takes the IPv6 frames; the test gives it messages directly. */
int
ethernet_protocol_register(
	uint16_t type,
	ethernet_input_fn input)
{
	(void)type;
	(void)input;
	return 0;
}

/* A neighbor discovery message sent. */
int
icmp6_send(
	struct net_device *device,
	const struct in6_addr *source,
	const struct in6_addr *destination,
	unsigned hop_limit,
	struct packet_buf *packet)
{
	(void)source;
	(void)hop_limit;
	write_down("send if%u type%u ::%u", device->ifindex, (unsigned)packet->data[0], (unsigned)destination->s6_addr[15]);
	packet_buf_free(packet);
	return 0;
}

/* A listener report sent. */
int
mld6_report(
	struct net_device *device,
	const struct in6_addr *groups,
	unsigned count)
{
	(void)groups;
	write_down("report if%u groups%u", device->ifindex, count);
	return 0;
}

/* An address's change told. */
void
route_socket_notify_address(
	unsigned ifindex,
	const struct in6_addr *address,
	unsigned prefixlen,
	unsigned transition,
	unsigned flags)
{
	(void)prefixlen;
	write_down("address if%u ::%u change%u flags%u", ifindex, (unsigned)address->s6_addr[15], transition, flags);
}

/* A neighbor's change told. */
void
route_socket_notify_neighbor(
	unsigned ifindex,
	const struct in6_addr *address,
	unsigned transition,
	int router)
{
	write_down("neighbor if%u ::%u change%u router%d", ifindex, (unsigned)address->s6_addr[15], transition, router);
}

/* No router advertises here. */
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

/* The routes' generation, which nothing here reads. */
void
route_changed(void)
{
}

/* The rest of the stack is not reached. */
void
icmp6_init(void)
{
}

/* Drops the message. */
int
icmp6_input(
	struct packet_buf *packet,
	const struct in6_addr *source,
	const struct in6_addr *destination)
{
	(void)source;
	(void)destination;
	packet_buf_free(packet);
	return 0;
}

/* Drops the packet. */
void
icmp6_error(
	struct packet_buf *packet,
	uint8_t type,
	uint8_t code,
	uint32_t data)
{
	(void)type;
	(void)code;
	(void)data;
	packet_buf_free(packet);
}

/* No path has an MTU of its own. */
unsigned
icmp6_path_mtu(
	const struct in6_addr *destination,
	unsigned link_mtu,
	uint8_t next_header)
{
	(void)destination;
	(void)next_header;
	return link_mtu;
}

/* Nothing to forget. */
void
icmp6_path_mtu_purge(void)
{
}

/* No fragments come. */
int
ipv6_fragment_input(
	struct packet_buf **packet,
	uint8_t *next_header,
	size_t *offset,
	size_t *field)
{
	(void)packet;
	(void)next_header;
	(void)offset;
	(void)field;
	return 0;
}
