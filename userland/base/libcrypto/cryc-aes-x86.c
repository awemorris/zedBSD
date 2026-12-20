/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * AES with AES-NI and GHASH with PCLMULQDQ, on the x86-64.
 *
 * The instructions take the same time for every operand, so the key, the
 * state and H are never an address or a branch.  Every loop here is counted
 * by the sizes and the number of rounds, which are public.
 *
 * The round keys.  The schedule of struct cryc_aes holds, for this form,
 * the 16-byte round keys of FIPS 197 5.2 in byte order, and after them (at
 * CRYC_AESNI_INVERSE_OFFSET) the round keys of the equivalent inverse
 * cipher of 5.3.5: the last round key, then InvMixColumns (AESIMC) of the
 * round keys Nr - 1 down to 1, then round key 0.  The round keys are read
 * from the schedule where they are used and are not copied into arrays.
 *
 * GHASH.  A 128-bit value is held as the 128-bit integer whose bit 127 - i
 * is the coefficient of x^i (the block's bytes in reverse order, the first
 * byte the most significant), the form cryc-gcm.c uses for its products by
 * integer multiplication.  The 255-bit carry-less product of two such
 * values (three PCLMULQDQ by Karatsuba's splitting) is shifted left by one
 * bit and reduced modulo x^128 + x^7 + x^2 + x + 1 with the same shifts as
 * cryc-gcm.c.  Four blocks are multiplied by H^4, H^3, H^2 and H and added
 * before the one reduction (the reduction is linear).
 *
 * Secrets in registers and in the stack the compiler uses for them are not
 * wiped.  The arrays this file declares (the keystream bytes of a partial
 * block) are.
 */

#include <string.h>

#include "cryc-aes-x86.h"

#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))

#include "../../desktop/portable.h"

#endif

#ifdef PORTABLE_X86_VECTORS

/* The round keys of both directions fit the schedule (a negative array size is an error). */
typedef char ni_schedule_fits[(CRYC_AESNI_INVERSE_OFFSET + 16U * 15U <= CRYC_AES_SCHEDULE_WORDS * 8U) ? 1 : -1];

/*
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual, Volume 2, CPUID leaf 01H: the feature bits of ECX are PCLMULQDQ
 * (bit 1), SSSE3 (bit 9) and AES (bit 25).
 */

/* The bits of CPUID.01H:ECX this code needs: PCLMULQDQ (bit 1), SSSE3 (bit 9) and AES (bit 25). */
#define NI_CPUID_ECX_PCLMULQDQ	0x00000002U
#define NI_CPUID_ECX_SSSE3	0x00000200U
#define NI_CPUID_ECX_AES	0x02000000U

/* The blocks the counter mode and the electronic codebook work on together. */
#define NI_WIDE_BLOCKS		8U

/* The bytes of one block, and of eight. */
#define NI_BLOCK		16U
#define NI_WIDE_BYTES		128U

/* The bytes of the four blocks GHASH takes with one reduction. */
#define NI_GHASH_BYTES		64U

/* The shuffle that reverses the 16 bytes. */
static const uint8_t ni_reverse_bytes[16] = {
	15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0
};

/* The shuffle that reverses the four bytes of the last 32-bit lane (the counter) and keeps the others. */
static const uint8_t ni_reverse_counter[16] = {
	0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 15, 14, 13, 12
};

/* The shuffle that moves the low 64 bits to the high 64 bits and clears the low ones. */
static const uint8_t ni_shift_up[16] = {
	0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0, 1, 2, 3, 4, 5, 6, 7
};

/* The shuffle that moves the high 64 bits to the low 64 bits and clears the high ones. */
static const uint8_t ni_shift_down[16] = {
	8, 9, 10, 11, 12, 13, 14, 15, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80
};

/* The shuffle that exchanges the two 64-bit halves. */
static const uint8_t ni_swap_halves[16] = {
	8, 9, 10, 11, 12, 13, 14, 15, 0, 1, 2, 3, 4, 5, 6, 7
};

/* The 32-bit value 1 in the last 32-bit lane: what is added to the counter of a block to get the next. */
static const uint8_t ni_one_counter[16] = {
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0
};

/* Reads 16 bytes, which need not be aligned. */
static portable_v128 ni_load(const uint8_t *bytes);

/* Writes 16 bytes, which need not be aligned. */
static void ni_store(uint8_t *bytes, portable_v128 value);

/* Moves the low 64 bits of a value up to the high 64 bits, with zero in the low ones. */
static PORTABLE_X86_TARGET portable_v128 ni_up(portable_v128 value);

/* Moves the high 64 bits of a value down to the low 64 bits, with zero in the high ones. */
static PORTABLE_X86_TARGET portable_v128 ni_down(portable_v128 value);

/* Encrypts one block with the round keys at keys. */
static PORTABLE_X86_TARGET portable_v128 ni_encrypt_block(const uint8_t *keys, unsigned int rounds, portable_v128 block);

/* Decrypts one block with the round keys of the inverse cipher at keys. */
static PORTABLE_X86_TARGET portable_v128 ni_decrypt_block(const uint8_t *keys, unsigned int rounds, portable_v128 block);

/* Adds the carry-less products of 128-bit values a and b to the three running sums of Karatsuba's splitting (low halves, high halves, and the product of the sums of the halves). */
static PORTABLE_ALWAYS_INLINE PORTABLE_X86_TARGET void ni_product_add(portable_v128 *low, portable_v128 *high, portable_v128 *middle, portable_v128 a, portable_v128 b);

/* Makes the reduced product, in the integer form, from the three sums of the splitting. */
static PORTABLE_X86_TARGET portable_v128 ni_product_finish(portable_v128 low, portable_v128 high, portable_v128 middle);

/* Multiplies two values of GF(2^128) in the integer form. */
static PORTABLE_X86_TARGET portable_v128 ni_multiply(portable_v128 a, portable_v128 b);

/*
 * Returns 1 when the CPU has what this file needs.
 */
int
cryc_aesni_available(void)
{
	uint32_t eax;
	uint32_t ebx;
	uint32_t ecx;
	uint32_t edx;
	uint32_t wanted;

	/* CPUID leaf 1, sub-leaf 0: the feature bits are in ECX. */
	eax = 1U;
	ecx = 0U;
	__asm__ __volatile__("cpuid" : "+a"(eax), "=b"(ebx), "+c"(ecx), "=d"(edx));
	(void)eax;
	(void)ebx;
	(void)edx;

	/* All three features are needed. */
	wanted = NI_CPUID_ECX_PCLMULQDQ | NI_CPUID_ECX_SSSE3 | NI_CPUID_ECX_AES;
	return (ecx & wanted) == wanted;
}

/*
 * Puts the round keys of the cipher in the schedule, and makes those of the
 * inverse cipher after them (FIPS 197 5.3.5).
 *
 * Procedure referenced: Intel, "Intel Advanced Encryption Standard (AES)
 * New Instructions Set" white paper: the round keys are used by AESENC in
 * the order of FIPS 197 5.2, and the round keys of the inverse cipher
 * (AESDEC) are those of the cipher in reverse order with AESIMC
 * (InvMixColumns) applied to all but the first and the last.  The
 * algorithm only.
 */
PORTABLE_X86_TARGET void
cryc_aesni_expand(
	struct cryc_aes *aes,
	const uint8_t *round_keys)
{
	uint8_t *keys;
	unsigned int rounds;
	unsigned int round;

	/* The schedule as bytes. */
	keys = (uint8_t *)aes->schedule;
	rounds = aes->rounds;

	/* The round keys of the cipher, as they are. */
	memcpy(keys, round_keys, NI_BLOCK * (rounds + 1U));

	/* The inverse cipher: the last round key, InvMixColumns of the middle ones in reverse order, and round key 0. */
	memcpy(keys + CRYC_AESNI_INVERSE_OFFSET, keys + NI_BLOCK * rounds, NI_BLOCK);
	for (round = 1; round < rounds; round++)
		ni_store(keys + CRYC_AESNI_INVERSE_OFFSET + NI_BLOCK * round, PORTABLE_X86_AESIMC(ni_load(keys + NI_BLOCK * (rounds - round))));
	memcpy(keys + CRYC_AESNI_INVERSE_OFFSET + NI_BLOCK * rounds, keys, NI_BLOCK);
}

/*
 * Encrypts count blocks, eight at a time.
 */
PORTABLE_X86_TARGET void
cryc_aesni_encrypt_blocks(
	const struct cryc_aes *aes,
	const uint8_t *in,
	uint8_t *out,
	size_t count)
{
	const uint8_t *keys;
	portable_v128 key;
	portable_v128 s0, s1, s2, s3, s4, s5, s6, s7;
	unsigned int rounds;
	unsigned int round;

	keys = (const uint8_t *)aes->schedule;
	rounds = aes->rounds;

	/* Eight blocks together, so that the instructions overlap. Each group is read before it is written. */
	while (count >= NI_WIDE_BLOCKS) {
		key = ni_load(keys);
		s0 = PORTABLE_V128_XOR(ni_load(in), key);
		s1 = PORTABLE_V128_XOR(ni_load(in + 16), key);
		s2 = PORTABLE_V128_XOR(ni_load(in + 32), key);
		s3 = PORTABLE_V128_XOR(ni_load(in + 48), key);
		s4 = PORTABLE_V128_XOR(ni_load(in + 64), key);
		s5 = PORTABLE_V128_XOR(ni_load(in + 80), key);
		s6 = PORTABLE_V128_XOR(ni_load(in + 96), key);
		s7 = PORTABLE_V128_XOR(ni_load(in + 112), key);
		for (round = 1; round < rounds; round++) {
			key = ni_load(keys + NI_BLOCK * round);
			s0 = PORTABLE_X86_AESENC(s0, key);
			s1 = PORTABLE_X86_AESENC(s1, key);
			s2 = PORTABLE_X86_AESENC(s2, key);
			s3 = PORTABLE_X86_AESENC(s3, key);
			s4 = PORTABLE_X86_AESENC(s4, key);
			s5 = PORTABLE_X86_AESENC(s5, key);
			s6 = PORTABLE_X86_AESENC(s6, key);
			s7 = PORTABLE_X86_AESENC(s7, key);
		}
		key = ni_load(keys + NI_BLOCK * rounds);
		ni_store(out, PORTABLE_X86_AESENCLAST(s0, key));
		ni_store(out + 16, PORTABLE_X86_AESENCLAST(s1, key));
		ni_store(out + 32, PORTABLE_X86_AESENCLAST(s2, key));
		ni_store(out + 48, PORTABLE_X86_AESENCLAST(s3, key));
		ni_store(out + 64, PORTABLE_X86_AESENCLAST(s4, key));
		ni_store(out + 80, PORTABLE_X86_AESENCLAST(s5, key));
		ni_store(out + 96, PORTABLE_X86_AESENCLAST(s6, key));
		ni_store(out + 112, PORTABLE_X86_AESENCLAST(s7, key));
		in += NI_WIDE_BYTES;
		out += NI_WIDE_BYTES;
		count -= NI_WIDE_BLOCKS;
	}

	/* The last blocks, one at a time. */
	while (count > 0) {
		ni_store(out, ni_encrypt_block(keys, rounds, ni_load(in)));
		in += NI_BLOCK;
		out += NI_BLOCK;
		count--;
	}
}

/*
 * Decrypts count blocks, eight at a time.
 */
PORTABLE_X86_TARGET void
cryc_aesni_decrypt_blocks(
	const struct cryc_aes *aes,
	const uint8_t *in,
	uint8_t *out,
	size_t count)
{
	const uint8_t *keys;
	portable_v128 key;
	portable_v128 s0, s1, s2, s3, s4, s5, s6, s7;
	unsigned int rounds;
	unsigned int round;

	/* The round keys of the inverse cipher. */
	keys = (const uint8_t *)aes->schedule + CRYC_AESNI_INVERSE_OFFSET;
	rounds = aes->rounds;

	/* Eight blocks together. Each group is read before it is written. */
	while (count >= NI_WIDE_BLOCKS) {
		key = ni_load(keys);
		s0 = PORTABLE_V128_XOR(ni_load(in), key);
		s1 = PORTABLE_V128_XOR(ni_load(in + 16), key);
		s2 = PORTABLE_V128_XOR(ni_load(in + 32), key);
		s3 = PORTABLE_V128_XOR(ni_load(in + 48), key);
		s4 = PORTABLE_V128_XOR(ni_load(in + 64), key);
		s5 = PORTABLE_V128_XOR(ni_load(in + 80), key);
		s6 = PORTABLE_V128_XOR(ni_load(in + 96), key);
		s7 = PORTABLE_V128_XOR(ni_load(in + 112), key);
		for (round = 1; round < rounds; round++) {
			key = ni_load(keys + NI_BLOCK * round);
			s0 = PORTABLE_X86_AESDEC(s0, key);
			s1 = PORTABLE_X86_AESDEC(s1, key);
			s2 = PORTABLE_X86_AESDEC(s2, key);
			s3 = PORTABLE_X86_AESDEC(s3, key);
			s4 = PORTABLE_X86_AESDEC(s4, key);
			s5 = PORTABLE_X86_AESDEC(s5, key);
			s6 = PORTABLE_X86_AESDEC(s6, key);
			s7 = PORTABLE_X86_AESDEC(s7, key);
		}
		key = ni_load(keys + NI_BLOCK * rounds);
		ni_store(out, PORTABLE_X86_AESDECLAST(s0, key));
		ni_store(out + 16, PORTABLE_X86_AESDECLAST(s1, key));
		ni_store(out + 32, PORTABLE_X86_AESDECLAST(s2, key));
		ni_store(out + 48, PORTABLE_X86_AESDECLAST(s3, key));
		ni_store(out + 64, PORTABLE_X86_AESDECLAST(s4, key));
		ni_store(out + 80, PORTABLE_X86_AESDECLAST(s5, key));
		ni_store(out + 96, PORTABLE_X86_AESDECLAST(s6, key));
		ni_store(out + 112, PORTABLE_X86_AESDECLAST(s7, key));
		in += NI_WIDE_BYTES;
		out += NI_WIDE_BYTES;
		count -= NI_WIDE_BLOCKS;
	}

	/* The last blocks, one at a time. */
	while (count > 0) {
		ni_store(out, ni_decrypt_block(keys, rounds, ni_load(in)));
		in += NI_BLOCK;
		out += NI_BLOCK;
		count--;
	}
}

/*
 * XORs the keystream into the data, eight blocks at a time.
 *
 * The counter blocks are made in a register with the 32-bit counter in the
 * last lane as a native integer (the last four bytes reversed), so that one
 * 32-bit addition counts, wraps modulo 2^32 and never touches the first 12
 * bytes.  Nothing is compared with the counter.
 */
PORTABLE_X86_TARGET void
cryc_aesni_ctr32_xor(
	const struct cryc_aes *aes,
	uint8_t *counter,
	const uint8_t *in,
	uint8_t *out,
	size_t size)
{
	uint8_t keystream[NI_BLOCK];
	const uint8_t *keys;
	portable_v128 reverse;
	portable_v128 one;
	portable_v128 key;
	portable_v128 count;
	portable_v128 block;
	portable_v128 s0, s1, s2, s3, s4, s5, s6, s7;
	uint32_t count32;
	size_t blocks;
	size_t used;
	unsigned int rounds;
	unsigned int round;

	/* With no bytes the counter stays as it is. */
	if (size == 0)
		return;

	keys = (const uint8_t *)aes->schedule;
	rounds = aes->rounds;
	reverse = ni_load(ni_reverse_counter);
	one = ni_load(ni_one_counter);

	/* The counter block with its last four bytes as a native integer; count32 is what the counter is after the call. */
	count = PORTABLE_V128_SHUFFLE(ni_load(counter), reverse);
	count32 = cryc_load_be32(counter + 12);
	blocks = (size >> 4) + (size_t)((size & 15U) != 0U);
	count32 = count32 + (uint32_t)blocks;

	/* Eight blocks at a time. */
	while (size >= NI_WIDE_BYTES) {
		key = ni_load(keys);
		s0 = PORTABLE_V128_XOR(PORTABLE_V128_SHUFFLE(count, reverse), key);
		count = PORTABLE_V128_ADD32(count, one);
		s1 = PORTABLE_V128_XOR(PORTABLE_V128_SHUFFLE(count, reverse), key);
		count = PORTABLE_V128_ADD32(count, one);
		s2 = PORTABLE_V128_XOR(PORTABLE_V128_SHUFFLE(count, reverse), key);
		count = PORTABLE_V128_ADD32(count, one);
		s3 = PORTABLE_V128_XOR(PORTABLE_V128_SHUFFLE(count, reverse), key);
		count = PORTABLE_V128_ADD32(count, one);
		s4 = PORTABLE_V128_XOR(PORTABLE_V128_SHUFFLE(count, reverse), key);
		count = PORTABLE_V128_ADD32(count, one);
		s5 = PORTABLE_V128_XOR(PORTABLE_V128_SHUFFLE(count, reverse), key);
		count = PORTABLE_V128_ADD32(count, one);
		s6 = PORTABLE_V128_XOR(PORTABLE_V128_SHUFFLE(count, reverse), key);
		count = PORTABLE_V128_ADD32(count, one);
		s7 = PORTABLE_V128_XOR(PORTABLE_V128_SHUFFLE(count, reverse), key);
		count = PORTABLE_V128_ADD32(count, one);
		for (round = 1; round < rounds; round++) {
			key = ni_load(keys + NI_BLOCK * round);
			s0 = PORTABLE_X86_AESENC(s0, key);
			s1 = PORTABLE_X86_AESENC(s1, key);
			s2 = PORTABLE_X86_AESENC(s2, key);
			s3 = PORTABLE_X86_AESENC(s3, key);
			s4 = PORTABLE_X86_AESENC(s4, key);
			s5 = PORTABLE_X86_AESENC(s5, key);
			s6 = PORTABLE_X86_AESENC(s6, key);
			s7 = PORTABLE_X86_AESENC(s7, key);
		}
		key = ni_load(keys + NI_BLOCK * rounds);
		ni_store(out, PORTABLE_V128_XOR(PORTABLE_X86_AESENCLAST(s0, key), ni_load(in)));
		ni_store(out + 16, PORTABLE_V128_XOR(PORTABLE_X86_AESENCLAST(s1, key), ni_load(in + 16)));
		ni_store(out + 32, PORTABLE_V128_XOR(PORTABLE_X86_AESENCLAST(s2, key), ni_load(in + 32)));
		ni_store(out + 48, PORTABLE_V128_XOR(PORTABLE_X86_AESENCLAST(s3, key), ni_load(in + 48)));
		ni_store(out + 64, PORTABLE_V128_XOR(PORTABLE_X86_AESENCLAST(s4, key), ni_load(in + 64)));
		ni_store(out + 80, PORTABLE_V128_XOR(PORTABLE_X86_AESENCLAST(s5, key), ni_load(in + 80)));
		ni_store(out + 96, PORTABLE_V128_XOR(PORTABLE_X86_AESENCLAST(s6, key), ni_load(in + 96)));
		ni_store(out + 112, PORTABLE_V128_XOR(PORTABLE_X86_AESENCLAST(s7, key), ni_load(in + 112)));
		in += NI_WIDE_BYTES;
		out += NI_WIDE_BYTES;
		size -= NI_WIDE_BYTES;
	}

	/* The last blocks, one at a time; the last one may be partial. */
	while (size > 0) {
		block = ni_encrypt_block(keys, rounds, PORTABLE_V128_SHUFFLE(count, reverse));
		count = PORTABLE_V128_ADD32(count, one);
		if (size >= NI_BLOCK) {
			ni_store(out, PORTABLE_V128_XOR(block, ni_load(in)));
			used = NI_BLOCK;
		} else {
			/* The keystream as bytes, the bytes in use XORed, the rest dropped. */
			ni_store(keystream, block);
			for (used = 0; used < size; used++)
				out[used] = (uint8_t)(in[used] ^ keystream[used]);
		}
		in += used;
		out += used;
		size -= used;
	}

	/* Hands the next counter block back: only its last four bytes change. */
	cryc_store_be32(counter + 12, count32);

	/* The keystream of the partial block is secret. */
	cryc_wipe(keystream, sizeof(keystream));
}

/*
 * Absorbs size bytes into the GHASH state y.
 */
PORTABLE_X86_TARGET void
cryc_aesni_ghash(
	uint8_t *y,
	const uint8_t *h,
	const uint8_t *data,
	size_t size)
{
	uint8_t padded[NI_BLOCK];
	portable_v128 reverse;
	portable_v128 state;
	portable_v128 h1, h2, h3, h4;
	portable_v128 x0, x1, x2, x3;
	portable_v128 low, high, middle;

	/* H and the state in the integer form. */
	reverse = ni_load(ni_reverse_bytes);
	h1 = PORTABLE_V128_SHUFFLE(ni_load(h), reverse);
	state = PORTABLE_V128_SHUFFLE(ni_load(y), reverse);

	/* The powers of H, only when four blocks at a time are going to be made. */
	h2 = h1;
	h3 = h1;
	h4 = h1;
	if (size >= NI_GHASH_BYTES) {
		h2 = ni_multiply(h1, h1);
		h3 = ni_multiply(h2, h1);
		h4 = ni_multiply(h3, h1);
	}

	/* Four blocks: (y + X1) H^4 + X2 H^3 + X3 H^2 + X4 H, with one reduction. */
	while (size >= NI_GHASH_BYTES) {
		x0 = PORTABLE_V128_XOR(PORTABLE_V128_SHUFFLE(ni_load(data), reverse), state);
		x1 = PORTABLE_V128_SHUFFLE(ni_load(data + 16), reverse);
		x2 = PORTABLE_V128_SHUFFLE(ni_load(data + 32), reverse);
		x3 = PORTABLE_V128_SHUFFLE(ni_load(data + 48), reverse);
		low = PORTABLE_V128_XOR(x0, x0);
		high = low;
		middle = low;
		ni_product_add(&low, &high, &middle, x0, h4);
		ni_product_add(&low, &high, &middle, x1, h3);
		ni_product_add(&low, &high, &middle, x2, h2);
		ni_product_add(&low, &high, &middle, x3, h1);
		state = ni_product_finish(low, high, middle);
		data += NI_GHASH_BYTES;
		size -= NI_GHASH_BYTES;
	}

	/* The whole blocks left, one at a time. */
	while (size >= NI_BLOCK) {
		x0 = PORTABLE_V128_SHUFFLE(ni_load(data), reverse);
		state = ni_multiply(PORTABLE_V128_XOR(state, x0), h1);
		data += NI_BLOCK;
		size -= NI_BLOCK;
	}

	/* A last short block, padded with zeros on the right. */
	if (size > 0) {
		memset(padded, 0, sizeof(padded));
		memcpy(padded, data, size);
		x0 = PORTABLE_V128_SHUFFLE(ni_load(padded), reverse);
		state = ni_multiply(PORTABLE_V128_XOR(state, x0), h1);
		cryc_wipe(padded, sizeof(padded));
	}

	/* The state back in the byte order of the block. */
	ni_store(y, PORTABLE_V128_SHUFFLE(state, reverse));
}

/*
 * Reads 16 bytes.  A copy through memory is how standard C reads a vector
 * from bytes that are not aligned; the compiler makes it one load.
 */
static portable_v128
ni_load(
	const uint8_t *bytes)
{
	portable_v128 value;

	memcpy(&value, bytes, sizeof(value));
	return value;
}

/*
 * Writes 16 bytes.
 */
static void
ni_store(
	uint8_t *bytes,
	portable_v128 value)
{
	memcpy(bytes, &value, sizeof(value));
}

/*
 * Moves the low 64 bits of a value up, with zeros below.
 */
static PORTABLE_X86_TARGET portable_v128
ni_up(
	portable_v128 value)
{
	return PORTABLE_V128_SHUFFLE(value, ni_load(ni_shift_up));
}

/*
 * Moves the high 64 bits of a value down, with zeros above.
 */
static PORTABLE_X86_TARGET portable_v128
ni_down(
	portable_v128 value)
{
	return PORTABLE_V128_SHUFFLE(value, ni_load(ni_shift_down));
}

/*
 * Encrypts one block: round key 0 added, Nr - 1 rounds, the last round.
 */
static PORTABLE_X86_TARGET portable_v128
ni_encrypt_block(
	const uint8_t *keys,
	unsigned int rounds,
	portable_v128 block)
{
	unsigned int round;

	block = PORTABLE_V128_XOR(block, ni_load(keys));
	for (round = 1; round < rounds; round++)
		block = PORTABLE_X86_AESENC(block, ni_load(keys + NI_BLOCK * round));
	return PORTABLE_X86_AESENCLAST(block, ni_load(keys + NI_BLOCK * rounds));
}

/*
 * Decrypts one block with the round keys of the inverse cipher.
 */
static PORTABLE_X86_TARGET portable_v128
ni_decrypt_block(
	const uint8_t *keys,
	unsigned int rounds,
	portable_v128 block)
{
	unsigned int round;

	block = PORTABLE_V128_XOR(block, ni_load(keys));
	for (round = 1; round < rounds; round++)
		block = PORTABLE_X86_AESDEC(block, ni_load(keys + NI_BLOCK * round));
	return PORTABLE_X86_AESDECLAST(block, ni_load(keys + NI_BLOCK * rounds));
}

/*
 * Adds the product of a and b to the three sums.  With a = a1 x^64 + a0 and
 * b = b1 x^64 + b0 the product is a1 b1 x^128 + (a1 b0 + a0 b1) x^64 +
 * a0 b0, and the middle term is (a1 + a0)(b1 + b0) + a1 b1 + a0 b0 (the
 * splitting of Karatsuba): three carry-less products of 64-bit halves.  The
 * sums of the halves are made in both 64-bit lanes by adding the value with
 * its halves exchanged, and the product of the low lanes is taken.
 */
static PORTABLE_ALWAYS_INLINE PORTABLE_X86_TARGET void
ni_product_add(
	portable_v128 *low,
	portable_v128 *high,
	portable_v128 *middle,
	portable_v128 a,
	portable_v128 b)
{
	portable_v128 swap;
	portable_v128 a_sum;
	portable_v128 b_sum;

	/* a1 + a0 and b1 + b0 in the low lanes. */
	swap = ni_load(ni_swap_halves);
	a_sum = PORTABLE_V128_XOR(a, PORTABLE_V128_SHUFFLE(a, swap));
	b_sum = PORTABLE_V128_XOR(b, PORTABLE_V128_SHUFFLE(b, swap));

	/* The three products, added to the sums. */
	*low = PORTABLE_V128_XOR(*low, PORTABLE_X86_CLMUL(a, b, 0x00));
	*high = PORTABLE_V128_XOR(*high, PORTABLE_X86_CLMUL(a, b, 0x11));
	*middle = PORTABLE_V128_XOR(*middle, PORTABLE_X86_CLMUL(a_sum, b_sum, 0x00));
}

/*
 * Makes the reduced product from the three sums.
 *
 * The 256-bit product is high x^128 + (middle + low + high) x^64 + low.  Its
 * coefficient of x^d (the polynomial of GCM, the leftmost bit x^0) is at bit
 * 254 - d, so it is shifted left by one bit to put it at bit 255 - d: the
 * high 128 bits are then the degrees below 128 and the low 128 bits the
 * degrees from 128 up, which are replaced as x^(128 + k) = x^(k + 7) + x^(k
 * + 2) + x^(k + 1) + x^k.  The terms whose images are again of degree 128
 * or more (the last bits of the low half) are added into the low half first,
 * with the left shifts by 127, 126 and 121, which only the low 64-bit lane
 * feeds.  The shifts of a 128-bit value are the shifts of the two 64-bit
 * lanes with the bits that leave one lane put into the other.
 *
 * Procedure referenced: S. Gueron and M. Kounavis, "Intel Carry-Less
 * Multiplication Instruction and its Usage for Computing the GCM Mode"
 * (Intel white paper, rev. 2.02, 2014): the carry-less product of 128-bit
 * values from PCLMULQDQ by Karatsuba's splitting, the shift of the product
 * by one bit (the reflection of the bit order), the reduction modulo
 * x^128 + x^7 + x^2 + x + 1 and its aggregation over several blocks.  The
 * algorithms only.
 */
static PORTABLE_X86_TARGET portable_v128
ni_product_finish(
	portable_v128 low,
	portable_v128 high,
	portable_v128 middle)
{
	portable_v128 carry_low;
	portable_v128 carry_high;
	portable_v128 left;
	portable_v128 right;
	portable_v128 spill;

	/* The three parts of the 256-bit value in two 128-bit halves. */
	middle = PORTABLE_V128_XOR(middle, PORTABLE_V128_XOR(low, high));
	low = PORTABLE_V128_XOR(low, ni_up(middle));
	high = PORTABLE_V128_XOR(high, ni_down(middle));

	/* The shift left by one bit of the 256 bits. */
	carry_low = PORTABLE_V128_SHR64(low, 63);
	carry_high = PORTABLE_V128_SHR64(high, 63);
	low = PORTABLE_V128_XOR(PORTABLE_V128_SHL64(low, 1), ni_up(carry_low));
	high = PORTABLE_V128_XOR(PORTABLE_V128_XOR(PORTABLE_V128_SHL64(high, 1), ni_up(carry_high)), ni_down(carry_low));

	/* L2 = L + L << 127 + L << 126 + L << 121: the high lane takes shifts of the low lane. */
	left = PORTABLE_V128_XOR(PORTABLE_V128_XOR(PORTABLE_V128_SHL64(low, 63), PORTABLE_V128_SHL64(low, 62)), PORTABLE_V128_SHL64(low, 57));
	low = PORTABLE_V128_XOR(low, ni_up(left));

	/* The high half takes L2 + L2 >> 1 + L2 >> 2 + L2 >> 7; the low lane of each shift also gets the bits of the high lane. */
	right = PORTABLE_V128_XOR(PORTABLE_V128_XOR(PORTABLE_V128_SHR64(low, 1), PORTABLE_V128_SHR64(low, 2)), PORTABLE_V128_SHR64(low, 7));
	spill = PORTABLE_V128_XOR(PORTABLE_V128_XOR(PORTABLE_V128_SHL64(low, 63), PORTABLE_V128_SHL64(low, 62)), PORTABLE_V128_SHL64(low, 57));
	return PORTABLE_V128_XOR(PORTABLE_V128_XOR(high, low), PORTABLE_V128_XOR(right, ni_down(spill)));
}

/*
 * Multiplies two values: the splitting and the reduction.
 */
static PORTABLE_X86_TARGET portable_v128
ni_multiply(
	portable_v128 a,
	portable_v128 b)
{
	portable_v128 low;
	portable_v128 high;
	portable_v128 middle;

	/* Zero sums, then the one product. */
	low = PORTABLE_V128_XOR(a, a);
	high = low;
	middle = low;
	ni_product_add(&low, &high, &middle, a, b);
	return ni_product_finish(low, high, middle);
}

#else

/*
 * A build that cannot use the instructions: there is no AES-NI here, and
 * nothing selects this form (cryc_aes_init answers ENOTSUP when it is asked
 * for), so the other functions are never called.
 */

int
cryc_aesni_available(void)
{
	return 0;
}

void
cryc_aesni_expand(
	struct cryc_aes *aes,
	const uint8_t *round_keys)
{
	UNUSED_PARAMETER(aes);
	UNUSED_PARAMETER(round_keys);
}

void
cryc_aesni_encrypt_blocks(
	const struct cryc_aes *aes,
	const uint8_t *in,
	uint8_t *out,
	size_t count)
{
	UNUSED_PARAMETER(aes);
	UNUSED_PARAMETER(in);
	UNUSED_PARAMETER(out);
	UNUSED_PARAMETER(count);
}

void
cryc_aesni_decrypt_blocks(
	const struct cryc_aes *aes,
	const uint8_t *in,
	uint8_t *out,
	size_t count)
{
	UNUSED_PARAMETER(aes);
	UNUSED_PARAMETER(in);
	UNUSED_PARAMETER(out);
	UNUSED_PARAMETER(count);
}

void
cryc_aesni_ctr32_xor(
	const struct cryc_aes *aes,
	uint8_t *counter,
	const uint8_t *in,
	uint8_t *out,
	size_t size)
{
	UNUSED_PARAMETER(aes);
	UNUSED_PARAMETER(counter);
	UNUSED_PARAMETER(in);
	UNUSED_PARAMETER(out);
	UNUSED_PARAMETER(size);
}

void
cryc_aesni_ghash(
	uint8_t *y,
	const uint8_t *h,
	const uint8_t *data,
	size_t size)
{
	UNUSED_PARAMETER(y);
	UNUSED_PARAMETER(h);
	UNUSED_PARAMETER(data);
	UNUSED_PARAMETER(size);
}

#endif
