/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The cookies of TCP's handshake (tcp-cookie.h): SYN cookies and the
 * options their TSval carries, and SipHash-2-4 for Fast Open's cookies.
 *
 * Nothing here keeps state or takes a lock: the caller gives the key, the
 * four-tuple as it lays it out, and the clock's count, and the same
 * inputs always give the same cookie, which is how one that comes back is
 * checked.
 */

#include "kern/kcrt.h"
#include "kern/random-crypto.h"
#include "tcp-cookie.h"

/*
 * Where a SYN cookie keeps its count (the top five bits, the count modulo
 * 32), its index of the segment size (the next three) and its hash (the
 * low 24 bits).
 */
#define TCP_SYNCOOKIE_COUNT_SHIFT	27U
#define TCP_SYNCOOKIE_COUNT_MASK	0x1fU
#define TCP_SYNCOOKIE_MSS_SHIFT		24U
#define TCP_SYNCOOKIE_MSS_MASK		0x7U
#define TCP_SYNCOOKIE_HASH_MASK		0xffffffU

/*
 * The segment sizes a SYN cookie can say, smallest first: the most common
 * ones, a size between two of them rounded down to the smaller.
 *
 * Values referenced: FreeBSD 15.0-RELEASE sys/netinet/tcp_syncache.c
 * (tcp_sc_msstab: 216, 536, 1200, 1360, 1400, 1440, 1452, 1460).
 */
static const uint32_t tcp_syncookie_mss_table[TCP_SYNCOOKIE_MSS_COUNT] = {
	216U, 536U, 1200U, 1360U, 1400U, 1440U, 1452U, 1460U
};

static uint32_t tcp_syncookie_hash(const uint8_t *key, size_t key_length, const uint8_t *tuple, size_t tuple_length, uint8_t use, uint32_t peer_sequence, uint32_t count, unsigned mss_index);
static uint64_t tcp_siphash_load64(const uint8_t *bytes);
static uint64_t tcp_siphash_rotl(uint64_t value, unsigned shift);
static void tcp_siphash_round(uint64_t state[4]);

/*
 * Gives the index of the segment size a SYN cookie says for an offer.
 *
 * It is the largest size of the table that is not above the offer, so
 * the connection never sends larger segments than the peer takes; an
 * offer below every size gets the smallest.
 */
unsigned
tcp_syncookie_mss_index(
	uint32_t mss)
{
	unsigned index;

	/* Walks down the table from its largest size to the first that fits. */
	index = TCP_SYNCOOKIE_MSS_COUNT - 1U;
	while (index > 0 && tcp_syncookie_mss_table[index] > mss)
		index--;

	/* Succeeded: the index of the size. */
	return index;
}

/*
 * Gives the segment size an index of a SYN cookie says.
 */
uint32_t
tcp_syncookie_mss(
	unsigned index)
{
	uint32_t mss;

	/* The size, of an index in the table's range. */
	mss = tcp_syncookie_mss_table[index & TCP_SYNCOOKIE_MSS_MASK];

	/* Succeeded: the size. */
	return mss;
}

/*
 * Makes a SYN cookie: the initial sequence number of a SYN-ACK.
 *
 * count is the clock in steps of TCP_SYNCOOKIE_STEP_US; the cookie keeps
 * its low five bits, and its hash covers the whole count.
 */
uint32_t
tcp_syncookie_make(
	const uint8_t *key,
	size_t key_length,
	const uint8_t *tuple,
	size_t tuple_length,
	uint8_t use,
	uint32_t peer_sequence,
	uint32_t count,
	unsigned mss_index)
{
	uint32_t hash;
	uint32_t cookie;

	/* The keyed hash of what the cookie stands for. */
	hash = tcp_syncookie_hash(key, key_length, tuple, tuple_length, use, peer_sequence, count, mss_index);

	/* The count's low bits, the index and the hash's low bits, in their places. */
	cookie = (count & TCP_SYNCOOKIE_COUNT_MASK) << TCP_SYNCOOKIE_COUNT_SHIFT;
	cookie |= (uint32_t)(mss_index & TCP_SYNCOOKIE_MSS_MASK) << TCP_SYNCOOKIE_MSS_SHIFT;
	cookie |= hash & TCP_SYNCOOKIE_HASH_MASK;

	/* Succeeded: the cookie. */
	return cookie;
}

/*
 * Checks a SYN cookie that came back, against the clock's count now.
 *
 * It checks when its count is within TCP_SYNCOOKIE_AGE steps of now and
 * it is the cookie this four-tuple, peer's sequence number and index make
 * at that count.  Gives 1 and the index of the segment size when it
 * checks, 0 when it does not.
 */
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
	unsigned *mss_index)
{
	uint32_t made_count;
	uint32_t age;
	uint32_t expected;
	unsigned index;

	/* How many steps ago it was made, from the count's low bits; too old, or from the future, it fails. */
	age = (count - (cookie >> TCP_SYNCOOKIE_COUNT_SHIFT)) & TCP_SYNCOOKIE_COUNT_MASK;
	if (age >= TCP_SYNCOOKIE_AGE)
		return 0;

	/* The whole count it was made at, and the index it says. */
	made_count = count - age;
	index = (unsigned)((cookie >> TCP_SYNCOOKIE_MSS_SHIFT) & TCP_SYNCOOKIE_MSS_MASK);

	/* The cookie those make; any other is refused. */
	expected = tcp_syncookie_make(key, key_length, tuple, tuple_length, use, peer_sequence, made_count, index);
	if (expected != cookie)
		return 0;

	/* Succeeded: it checks, with its index. */
	*mss_index = index;
	return 1;
}

/*
 * Gives the six bits of options a SYN cookie's TSval carries.
 */
unsigned
tcp_syncookie_ts_options(
	const struct tcp_syncookie_options *options)
{
	unsigned bits;

	/* The window scale, or all four bits for none (a scale above 14 is never offered). */
	bits = TCP_SYNCOOKIE_TS_WSCALE_MASK;
	if (options->wscale >= 0 && options->wscale < (int)TCP_SYNCOOKIE_TS_WSCALE_MASK)
		bits = (unsigned)options->wscale;

	/* SACK-Permitted and ECN. */
	if (options->sack)
		bits |= TCP_SYNCOOKIE_TS_SACK;

	/* Carries ECN support in the cookie timestamp. */
	if (options->ecn)
		bits |= TCP_SYNCOOKIE_TS_ECN;

	/* Succeeded: the bits. */
	return bits;
}

/*
 * Gives the TSval of a SYN cookie's SYN-ACK: the clock with its low six
 * bits replaced by the options, moved back a step when that would put it
 * after the clock, so a later TSval of the connection is never below it.
 */
uint32_t
tcp_syncookie_tsval(
	uint32_t now,
	unsigned options)
{
	uint32_t value;

	/* The clock's high bits and the options. */
	value = (now & ~(uint32_t)TCP_SYNCOOKIE_TS_MASK) | (options & TCP_SYNCOOKIE_TS_MASK);

	/* Not after the clock, modulo 2^32. */
	if ((int32_t)(value - now) > 0)
		value -= 1U << TCP_SYNCOOKIE_TS_BITS;

	/* Succeeded: the TSval. */
	return value;
}

/*
 * Gives back the options from the TSval an acknowledgement of a SYN
 * cookie echoes.
 */
void
tcp_syncookie_ts_decode(
	uint32_t echo,
	struct tcp_syncookie_options *options)
{
	unsigned wscale;

	/* The window scale, all four bits saying none. */
	wscale = echo & TCP_SYNCOOKIE_TS_WSCALE_MASK;
	options->wscale = -1;
	if (wscale != TCP_SYNCOOKIE_TS_WSCALE_MASK)
		options->wscale = (int)wscale;

	/* SACK-Permitted and ECN. */
	options->sack = (echo & TCP_SYNCOOKIE_TS_SACK) != 0;
	options->ecn = (echo & TCP_SYNCOOKIE_TS_ECN) != 0;
}

/*
 * Computes SipHash-2-4 of a message under a 128-bit key, its 64 bits of
 * output written least significant byte first (the reference
 * implementation's order).
 */
void
tcp_siphash24(
	const uint8_t key[TCP_SIPHASH_KEY_BYTES],
	const void *data,
	size_t length,
	uint8_t out[TCP_SIPHASH_BYTES])
{
	const uint8_t *bytes = data;
	uint64_t state[4];
	uint64_t k0;
	uint64_t k1;
	uint64_t word;
	uint64_t result;
	size_t blocks;
	size_t index;
	size_t left;
	unsigned shift;

	/* The state from the key and the constants ("somepseudorandomlygeneratedbytes"). */
	k0 = tcp_siphash_load64(key);
	k1 = tcp_siphash_load64(key + 8U);
	state[0] = k0 ^ 0x736f6d6570736575ULL;
	state[1] = k1 ^ 0x646f72616e646f6dULL;
	state[2] = k0 ^ 0x6c7967656e657261ULL;
	state[3] = k1 ^ 0x7465646279746573ULL;

	/* Each whole eight bytes, through two rounds. */
	blocks = length / 8U;
	for (index = 0; index < blocks; index++) {
		word = tcp_siphash_load64(bytes + index * 8U);
		state[3] ^= word;
		tcp_siphash_round(state);
		tcp_siphash_round(state);
		state[0] ^= word;
	}

	/* The bytes left, with the length's low byte at the top. */
	word = (uint64_t)(length & 0xffU) << 56;
	left = length - blocks * 8U;
	for (index = 0; index < left; index++) {
		shift = (unsigned)(8U * index);
		word |= (uint64_t)bytes[blocks * 8U + index] << shift;
	}

	/* Absorbs that last word into the state. */
	state[3] ^= word;
	tcp_siphash_round(state);
	tcp_siphash_round(state);
	state[0] ^= word;

	/* The finalization, through four rounds. */
	state[2] ^= 0xffU;
	tcp_siphash_round(state);
	tcp_siphash_round(state);
	tcp_siphash_round(state);
	tcp_siphash_round(state);
	result = state[0] ^ state[1] ^ state[2] ^ state[3];

	/* The output, least significant byte first. */
	for (index = 0; index < TCP_SIPHASH_BYTES; index++)
		out[index] = (uint8_t)(result >> (8U * index));
}

/*
 * Hashes what a SYN cookie stands for: BLAKE2s-256 of the key, the
 * four-tuple, the use's byte, the peer's sequence number, the count and
 * the index, its low 32 bits.
 */
static uint32_t
tcp_syncookie_hash(
	const uint8_t *key,
	size_t key_length,
	const uint8_t *tuple,
	size_t tuple_length,
	uint8_t use,
	uint32_t peer_sequence,
	uint32_t count,
	unsigned mss_index)
{
	struct blake2s_state hash;
	uint8_t digest[BLAKE2S_DIGEST_BYTES];
	uint8_t tail[9];
	uint32_t value;

	/* The peer's sequence number, the count and the index, in network byte order. */
	tail[0] = (uint8_t)(peer_sequence >> 24);
	tail[1] = (uint8_t)(peer_sequence >> 16);
	tail[2] = (uint8_t)(peer_sequence >> 8);
	tail[3] = (uint8_t)peer_sequence;
	tail[4] = (uint8_t)(count >> 24);
	tail[5] = (uint8_t)(count >> 16);
	tail[6] = (uint8_t)(count >> 8);
	tail[7] = (uint8_t)count;
	tail[8] = (uint8_t)(mss_index & TCP_SYNCOOKIE_MSS_MASK);

	/* The hash of the secret key first, then of what it covers (BLAKE2s has no length extension). */
	blake2s_init(&hash);
	blake2s_update(&hash, key, key_length);
	blake2s_update(&hash, tuple, tuple_length);
	blake2s_update(&hash, &use, 1U);
	blake2s_update(&hash, tail, sizeof(tail));
	blake2s_final(&hash, digest);
	value = ((uint32_t)digest[0] << 24) | ((uint32_t)digest[1] << 16) |
	    ((uint32_t)digest[2] << 8) | (uint32_t)digest[3];

	/* Clears what the key went through, so the stack does not keep it. */
	kern_memset_explicit(&hash, 0, sizeof(hash));
	kern_memset_explicit(digest, 0, sizeof(digest));

	/* Succeeded: the hash. */
	return value;
}

/* Loads eight bytes, least significant first. */
static uint64_t
tcp_siphash_load64(
	const uint8_t *bytes)
{
	uint64_t value;
	unsigned index;

	/* Each byte in its place. */
	value = 0;
	for (index = 0; index < 8U; index++)
		value |= (uint64_t)bytes[index] << (8U * index);

	/* Succeeded: the word. */
	return value;
}

/* Rotates a 64-bit word left. */
static uint64_t
tcp_siphash_rotl(
	uint64_t value,
	unsigned shift)
{
	uint64_t rotated;

	/* The bits shifted out at the top come in at the bottom. */
	rotated = (value << shift) | (value >> (64U - shift));

	/* Succeeded: the rotated word. */
	return rotated;
}

/* Runs one SipRound on the state. */
static void
tcp_siphash_round(
	uint64_t state[4])
{
	/* The two halves' additions, rotations and exclusive ors, as the reference has them. */
	state[0] += state[1];
	state[1] = tcp_siphash_rotl(state[1], 13U);
	state[1] ^= state[0];
	state[0] = tcp_siphash_rotl(state[0], 32U);
	state[2] += state[3];
	state[3] = tcp_siphash_rotl(state[3], 16U);
	state[3] ^= state[2];
	state[0] += state[3];
	state[3] = tcp_siphash_rotl(state[3], 21U);
	state[3] ^= state[0];
	state[2] += state[1];
	state[1] = tcp_siphash_rotl(state[1], 17U);
	state[1] ^= state[2];
	state[2] = tcp_siphash_rotl(state[2], 32U);
}
