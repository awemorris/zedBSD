/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Declares the zedBSD userland dhcp interface.
 */

#ifndef KERN_USER_DHCP_H
#define KERN_USER_DHCP_H

#include <stddef.h>
#include <stdint.h>

#define DHCP_DISCOVER 1U
#define DHCP_OFFER 2U
#define DHCP_REQUEST 3U
#define DHCP_ACK 5U
#define DHCP_NAK 6U

/*
 * How a refresh of a recorded lease ended, besides 0 (extended as it was)
 * and 1 (no answer, the interface left as it was): the server changed the
 * configuration, or the lease is gone (refused, ended, or not recorded).
 */
#define DHCP_EXIT_CHANGED 3
#define DHCP_EXIT_LOST 4

/* A lease, T1 or T2 of 0xffffffff never runs out (RFC 2132 section 9.2). */
#define DHCP_INFINITE 0xffffffffU

/*
 * Where dhcpc keeps each interface's IPv4 lease.  The runtime copy is in
 * the memory-backed /run, which is writable whatever state the root file
 * system is in, and is the one read first.  The copy under /var/db
 * outlives a restart and is kept as far as that file system lets it.  Each
 * directory is made when missing.  A host test points them elsewhere.
 */
#ifndef DHCP_RUNTIME_PARENT
#define DHCP_RUNTIME_PARENT "/run"
#endif
#ifndef DHCP_RUNTIME_DIRECTORY
#define DHCP_RUNTIME_DIRECTORY "/run/dhcpc"
#endif
#ifndef DHCP_RUNTIME_FORMAT
#define DHCP_RUNTIME_FORMAT "/run/dhcpc/%s.dhcp4"
#endif
#ifndef DHCP_RECORD_PARENT
#define DHCP_RECORD_PARENT "/var/db"
#endif
#ifndef DHCP_RECORD_DIRECTORY
#define DHCP_RECORD_DIRECTORY "/var/db/dhcpc"
#endif
#ifndef DHCP_RECORD_FORMAT
#define DHCP_RECORD_FORMAT "/var/db/dhcpc/%s.dhcp4"
#endif
#define DHCP_RECORD_PATH_MAX 64U

/*
 * The earliest wall-clock second a recorded lease's times are trusted at:
 * a clock before it has not been set since the machine started (no RTC, or
 * one that lost its time), so a lease cannot be measured against it.
 */
#define DHCP_CLOCK_FLOOR 1767225600ULL

/*
 * The state a DHCPREQUEST is sent from (RFC 2131 section 4.3.2), which
 * decides its ciaddr, its options 50 and 54, and how it is addressed.
 */
enum dhcp_request_state {
	/* Answering an offer: option 50 and the offering server's option 54. */
	DHCP_REQUEST_SELECTING,

	/* Asking again for a remembered address: option 50 only, ciaddr 0. */
	DHCP_REQUEST_INIT_REBOOT,

	/* Extending a lease with its server: ciaddr only, sent unicast. */
	DHCP_REQUEST_RENEWING,

	/* Extending a lease with any server: ciaddr only, broadcast. */
	DHCP_REQUEST_REBINDING
};

/*
 * The domain search list a lease keeps: the names, separated by a space,
 * six at most and short enough that "search", a space, the list and a
 * newline fit in a line of 256 bytes.
 */
#define DHCP_SEARCH_MAX 249U
#define DHCP_SEARCH_NAMES 6U

struct dhcp_lease {
	uint32_t address;
	uint32_t netmask;
	uint32_t broadcast;
	uint32_t routers[4];
	unsigned router_count;
	uint32_t dns_servers[3];
	unsigned dns_count;
	uint32_t server_identifier;
	uint32_t lease_time;
	uint32_t renewal_time;
	uint32_t rebinding_time;
	uint8_t message_type;

	/* Option 119 (RFC 3397), or option 15 when there is none, as above. */
	char search[DHCP_SEARCH_MAX];
};

/*
 * The step a held lease takes next (RFC 2131 section 4.4.5): none yet,
 * renew it with its server at T1, rebind it with any server at T2, give
 * it up when it has run out, or confirm it first (INIT-REBOOT) after the
 * link or the machine may have moved.
 */
enum dhcp_step {
	DHCP_STEP_NONE,
	DHCP_STEP_RENEW,
	DHCP_STEP_REBIND,
	DHCP_STEP_EXPIRE,
	DHCP_STEP_VERIFY
};

/*
 * One held lease's times on a monotonic clock, in microseconds.
 *
 * T1, T2 and the end are fixed when the lease is had, counted from when
 * its transaction began.  DUE is when the next step is taken: T1 at
 * first, and later than the step before it when that step was not
 * answered.  A time of 0 is never: a lease that never runs out has none.
 */
struct dhcp_schedule {
	uint64_t renew_at;
	uint64_t rebind_at;
	uint64_t expire_at;
	uint64_t due;

	/* The lease is to be confirmed (INIT-REBOOT) before it is renewed. */
	int verify;
};

/* The shortest wait before a refresh no server answered is tried again (RFC 2131 section 4.4.5). */
#define DHCP_RETRANSMIT_MINIMUM_US 60000000ULL

int dhcp_build(uint8_t *, size_t, size_t *, uint8_t, uint32_t, const uint8_t[6],
	       uint32_t, uint32_t);
int dhcp_build_request(uint8_t *, size_t, size_t *, enum dhcp_request_state, uint32_t,
		       const uint8_t[6], uint32_t, uint32_t);
int dhcp_parse(const uint8_t *, size_t, uint32_t, const uint8_t[6],
	       struct dhcp_lease *);
void dhcp_lease_times(const struct dhcp_lease *, uint32_t *, uint32_t *);
int dhcp_lease_same(const struct dhcp_lease *, const struct dhcp_lease *);
int dhcp_record_path(char *, size_t, const char *);
int dhcp_record_runtime_path(char *, size_t, const char *);
int dhcp_record_exists(const char *);
int dhcp_record_format(char *, size_t, const struct dhcp_lease *, uint64_t);
int dhcp_record_parse(const char *, struct dhcp_lease *, uint64_t *);
int dhcp_record_write(const char *, const struct dhcp_lease *, uint64_t);
int dhcp_record_read(const char *, struct dhcp_lease *, uint64_t *);
int dhcp_record_forget(const char *);
void dhcp_schedule_start(struct dhcp_schedule *, uint64_t, uint32_t, uint32_t, uint32_t);
enum dhcp_step dhcp_schedule_step(const struct dhcp_schedule *, uint64_t);
void dhcp_schedule_unanswered(struct dhcp_schedule *, uint64_t);
void dhcp_schedule_verify(struct dhcp_schedule *, uint64_t);
uint64_t dhcp_schedule_next(const struct dhcp_schedule *);
uint32_t dhcp_schedule_left(const struct dhcp_schedule *, uint64_t);

#endif
