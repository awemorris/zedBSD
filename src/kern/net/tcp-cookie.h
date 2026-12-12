/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The cookies of TCP's handshake, apart from TCP's state so that they can
 * be checked on their own.
 *
 * A SYN cookie (RFC 4987 section 3.6) is the initial sequence number of a
 * SYN-ACK that a listener sends without keeping the half-open connection:
 * the acknowledgement of it brings back, in its acknowledgement number,
 * what the connection needs.  Its top five bits are a count of 64-second
 * steps, the next three an index into a table of segment sizes (the
 * largest of the table not above the size the SYN offered), and the low
 * 24 bits a keyed hash of the four-tuple, the peer's initial sequence
 * number, the whole count and the index.  The hash is BLAKE2s-256 of a
 * secret key, the four-tuple as the caller lays it out, a byte that names
 * the use, the peer's number and the count, so that no one without the
 * key makes one that checks.  A cookie checks within two steps of the
 * count it was made at, so it lives from 64 to 128 seconds.
 *
 * With timestamps, the low six bits of the SYN-ACK's TSval carry the
 * options the SYN offered: the window scale in four bits (all four set:
 * none), SACK-Permitted in the next and ECN in the last.  The
 * acknowledgement echoes the TSval, so the options come back with it.
 *
 * A Fast Open cookie (RFC 7413) is SipHash-2-4 of the client's address
 * under a key of the server's, 8 bytes; a client given a key shared with
 * the server sends SipHash-2-4 of the server's cookie under that key.
 *
 * Procedure referenced: RFC 4987 section 3.6 and its appendix A (D. J.
 * Bernstein's layout: five bits of time, three of segment size, 24 of a
 * keyed hash); Linux net/ipv4/syncookies.c (the options in the low six
 * bits of TSval, the TSval not above the clock); J.-P. Aumasson and D. J.
 * Bernstein, "SipHash: a fast short-input PRF" (2012).
 */

#ifndef KERN_KERN_NET_TCP_COOKIE_H
#define KERN_KERN_NET_TCP_COOKIE_H

#include <stddef.h>
#include <stdint.h>

/* The length of a SYN cookie's count step, in microseconds, and how many steps a cookie checks within. */
#define TCP_SYNCOOKIE_STEP_US	64000000ULL
#define TCP_SYNCOOKIE_AGE	2U

/* The entries of the table of segment sizes, which three bits index. */
#define TCP_SYNCOOKIE_MSS_COUNT	8U

/* The bits of the options a SYN cookie's TSval carries, and the window scale that says none. */
#define TCP_SYNCOOKIE_TS_BITS		6U
#define TCP_SYNCOOKIE_TS_MASK		0x3fU
#define TCP_SYNCOOKIE_TS_WSCALE_MASK	0xfU
#define TCP_SYNCOOKIE_TS_SACK		0x10U
#define TCP_SYNCOOKIE_TS_ECN		0x20U

/* The options of a SYN cookie's TSval, as tcp_syncookie_ts_decode gives them back (wscale -1: none). */
struct tcp_syncookie_options {
	int wscale;
	int sack;
	int ecn;
};

/* The length of a SipHash key and of its output. */
#define TCP_SIPHASH_KEY_BYTES	16U
#define TCP_SIPHASH_BYTES	8U

unsigned
tcp_syncookie_mss_index(
	uint32_t mss);

uint32_t
tcp_syncookie_mss(
	unsigned index);

uint32_t
tcp_syncookie_make(
	const uint8_t *key,
	size_t key_length,
	const uint8_t *tuple,
	size_t tuple_length,
	uint8_t use,
	uint32_t peer_sequence,
	uint32_t count,
	unsigned mss_index);

int
tcp_syncookie_check(
	const uint8_t *key,
	size_t key_length,
	const uint8_t *tuple,
	size_t tuple_length,
	uint8_t use,
	uint32_t peer_sequence,
	uint32_t count,
	uint32_t cookie,
	unsigned *mss_index);

unsigned
tcp_syncookie_ts_options(
	const struct tcp_syncookie_options *options);

uint32_t
tcp_syncookie_tsval(
	uint32_t now,
	unsigned options);

void
tcp_syncookie_ts_decode(
	uint32_t echo,
	struct tcp_syncookie_options *options);

void
tcp_siphash24(
	const uint8_t key[TCP_SIPHASH_KEY_BYTES],
	const void *data,
	size_t length,
	uint8_t out[TCP_SIPHASH_BYTES]);

#endif
