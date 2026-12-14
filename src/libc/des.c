/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The DES algorithm of FIPS 46-3 on arrays of bits, one bit in each byte.
 */

#include <string.h>

#include "des-internal.h"

/* The initial permutation applied to a block before the 16 rounds. */
static const unsigned char ip[64] = {
	58, 50, 42, 34, 26, 18, 10, 2, 60, 52, 44, 36, 28, 20, 12, 4, 62, 54, 46, 38, 30, 22, 14, 6,
	64, 56, 48, 40, 32, 24, 16, 8, 57, 49, 41, 33, 25, 17, 9, 1, 59, 51, 43, 35, 27, 19, 11, 3,
	61, 53, 45, 37, 29, 21, 13, 5, 63, 55, 47, 39, 31, 23, 15, 7
};

/* The final permutation, the inverse of the initial permutation, applied after the 16 rounds. */
static const unsigned char fp[64] = {
	40, 8, 48, 16, 56, 24, 64, 32, 39, 7, 47, 15, 55, 23, 63, 31, 38, 6, 46, 14, 54, 22, 62, 30,
	37, 5, 45, 13, 53, 21, 61, 29, 36, 4, 44, 12, 52, 20, 60, 28, 35, 3, 43, 11, 51, 19, 59, 27,
	34, 2, 42, 10, 50, 18, 58, 26, 33, 1, 41, 9, 49, 17, 57, 25
};

/* The expansion E that widens a 32-bit half block to 48 bits.  crypt permutes a copy of it with the salt. */
const unsigned char __libc_des_expansion[48] = {
	32, 1, 2, 3, 4, 5, 4, 5, 6, 7, 8, 9, 8, 9, 10, 11, 12, 13, 12, 13, 14, 15, 16, 17,
	16, 17, 18, 19, 20, 21, 20, 21, 22, 23, 24, 25, 24, 25, 26, 27, 28, 29, 28, 29, 30, 31, 32, 1
};

/* The permutation P applied to the 32 bits the S-boxes produce. */
static const unsigned char permutation[32] = {
	16, 7, 20, 21, 29, 12, 28, 17, 1, 15, 23, 26, 5, 18, 31, 10, 2, 8, 24, 14, 32, 27, 3, 9,
	19, 13, 30, 6, 22, 11, 4, 25
};

/* The permuted choice 1 that drops the parity bits of the key and splits it into two 28-bit halves. */
static const unsigned char pc1[56] = {
	57, 49, 41, 33, 25, 17, 9, 1, 58, 50, 42, 34, 26, 18, 10, 2, 59, 51, 43, 35, 27, 19, 11, 3,
	60, 52, 44, 36, 63, 55, 47, 39, 31, 23, 15, 7, 62, 54, 46, 38, 30, 22, 14, 6, 61, 53, 45,
	37, 29, 21, 13, 5, 28, 20, 12, 4
};

/* The permuted choice 2 that picks the 48 bits of one round key from the rotated halves. */
static const unsigned char pc2[48] = {
	14, 17, 11, 24, 1, 5, 3, 28, 15, 6, 21, 10, 23, 19, 12, 4, 26, 8, 16, 7, 27, 20, 13, 2,
	41, 52, 31, 37, 47, 55, 30, 40, 51, 45, 33, 48, 44, 49, 39, 56, 34, 53, 46, 42, 50, 36, 29, 32
};

/* How far each of the 16 rounds rotates the two key halves to the left. */
static const unsigned char rotations[16] = {
	1, 1, 2, 2, 2, 2, 2, 2, 1, 2, 2, 2, 2, 2, 2, 1
};

/* The eight substitution boxes; each maps 6 input bits (row from the outer two, column from the inner four) to 4 output bits. */
static const unsigned char sbox[8][64] = {
	{14, 4, 13, 1, 2, 15, 11, 8, 3, 10, 6, 12, 5, 9, 0, 7, 0, 15, 7, 4, 14, 2, 13, 1, 10, 6, 12, 11, 9, 5, 3, 8, 4, 1, 14, 8, 13, 6, 2, 11, 15, 12, 9, 7, 3, 10, 5, 0, 15, 12, 8, 2, 4, 9, 1, 7, 5, 11, 3, 14, 10, 0, 6, 13},
	{15, 1, 8, 14, 6, 11, 3, 4, 9, 7, 2, 13, 12, 0, 5, 10, 3, 13, 4, 7, 15, 2, 8, 14, 12, 0, 1, 10, 6, 9, 11, 5, 0, 14, 7, 11, 10, 4, 13, 1, 5, 8, 12, 6, 9, 3, 2, 15, 13, 8, 10, 1, 3, 15, 4, 2, 11, 6, 7, 12, 0, 5, 14, 9},
	{10, 0, 9, 14, 6, 3, 15, 5, 1, 13, 12, 7, 11, 4, 2, 8, 13, 7, 0, 9, 3, 4, 6, 10, 2, 8, 5, 14, 12, 11, 15, 1, 13, 6, 4, 9, 8, 15, 3, 0, 11, 1, 2, 12, 5, 10, 14, 7, 1, 10, 13, 0, 6, 9, 8, 7, 4, 15, 14, 3, 11, 5, 2, 12},
	{7, 13, 14, 3, 0, 6, 9, 10, 1, 2, 8, 5, 11, 12, 4, 15, 13, 8, 11, 5, 6, 15, 0, 3, 4, 7, 2, 12, 1, 10, 14, 9, 10, 6, 9, 0, 12, 11, 7, 13, 15, 1, 3, 14, 5, 2, 8, 4, 3, 15, 0, 6, 10, 1, 13, 8, 9, 4, 5, 11, 12, 7, 2, 14},
	{2, 12, 4, 1, 7, 10, 11, 6, 8, 5, 3, 15, 13, 0, 14, 9, 14, 11, 2, 12, 4, 7, 13, 1, 5, 0, 15, 10, 3, 9, 8, 6, 4, 2, 1, 11, 10, 13, 7, 8, 15, 9, 12, 5, 6, 3, 0, 14, 11, 8, 12, 7, 1, 14, 2, 13, 6, 15, 0, 9, 10, 4, 5, 3},
	{12, 1, 10, 15, 9, 2, 6, 8, 0, 13, 3, 4, 14, 7, 5, 11, 10, 15, 4, 2, 7, 12, 9, 5, 6, 1, 13, 14, 0, 11, 3, 8, 9, 14, 15, 5, 2, 8, 12, 3, 7, 0, 4, 10, 1, 13, 11, 6, 4, 3, 2, 12, 9, 5, 15, 10, 11, 14, 1, 7, 6, 0, 8, 13},
	{4, 11, 2, 14, 15, 0, 8, 13, 3, 12, 9, 7, 5, 10, 6, 1, 13, 0, 11, 7, 4, 9, 1, 10, 14, 3, 5, 12, 2, 15, 8, 6, 1, 4, 11, 13, 12, 3, 7, 14, 10, 15, 6, 8, 0, 5, 9, 2, 6, 11, 13, 8, 1, 4, 10, 7, 9, 5, 0, 15, 14, 2, 3, 12},
	{13, 2, 8, 4, 6, 15, 11, 1, 10, 9, 3, 14, 5, 0, 12, 7, 1, 15, 13, 8, 10, 3, 7, 4, 12, 5, 6, 11, 0, 14, 9, 2, 7, 11, 4, 1, 9, 12, 14, 2, 0, 6, 10, 13, 15, 3, 5, 8, 2, 1, 14, 7, 4, 10, 8, 13, 15, 12, 9, 0, 3, 5, 6, 11}
};


/*
 * Makes the 16 round keys from a 64-bit key.
 *
 * Each of the 64 key bytes is read as one bit (zero or not zero).  The
 * parity bits are not used.
 */
void
__libc_des_schedule(
	const unsigned char key[64],
	unsigned char subkeys[16][48])
{
	unsigned char halves[56];
	unsigned char rotated[56];
	unsigned round;
	unsigned index;
	unsigned shift;

	/* Drops the parity bits and splits the key into two halves. */
	for (index = 0; index < 56; index++)
		halves[index] = key[pc1[index] - 1] != 0;

	/* Makes the round key of each round from the rotated halves. */
	shift = 0;
	for (round = 0; round < 16; round++) {
		shift = (shift + rotations[round]) % 28;

		/* Rotates each half to the left by the total so far. */
		for (index = 0; index < 28; index++) {
			rotated[index] = halves[(index + shift) % 28];
			rotated[index + 28] = halves[28 + (index + shift) % 28];
		}

		/* Picks the 48 bits of this round key. */
		for (index = 0; index < 48; index++)
			subkeys[round][index] = rotated[pc2[index] - 1];
	}

	/* Leaves no key material behind. */
	memset(halves, 0, sizeof(halves));
	memset(rotated, 0, sizeof(rotated));
}

/*
 * Enciphers or deciphers one 64-bit block in place.
 *
 * The expansion table is a parameter because crypt changes it with the salt.
 * Deciphering uses the round keys in the reverse order.
 */
void
__libc_des_crypt_block(
	unsigned char block[64],
	const unsigned char subkeys[16][48],
	const unsigned char expansion[48],
	int decrypt)
{
	unsigned char data[64];
	unsigned char next[64];
	unsigned char mixed[48];
	unsigned char boxed[32];
	unsigned round;
	unsigned index;
	unsigned key_round;
	unsigned base;
	unsigned row;
	unsigned column;
	unsigned value;

	/* Applies the initial permutation. */
	for (index = 0; index < 64; index++)
		data[index] = block[ip[index] - 1] != 0;

	/* Runs the 16 rounds. */
	for (round = 0; round < 16; round++) {
		/* Deciphering uses the round keys in the reverse order. */
		if (decrypt == 0)
			key_round = round;
		else
			key_round = 15 - round;

		/* Expands the right half and mixes in the round key. */
		for (index = 0; index < 48; index++)
			mixed[index] = data[32 + expansion[index] - 1] ^ subkeys[key_round][index];

		/* Substitutes each group of 6 bits with 4 bits. */
		for (index = 0; index < 8; index++) {
			base = index * 6;
			row = mixed[base] * 2U + mixed[base + 5];
			column = mixed[base + 1] * 8U + mixed[base + 2] * 4U + mixed[base + 3] * 2U + mixed[base + 4];
			value = sbox[index][row * 16 + column];
			boxed[index * 4] = (unsigned char)(value >> 3);
			boxed[index * 4 + 1] = (unsigned char)((value >> 2) & 1);
			boxed[index * 4 + 2] = (unsigned char)((value >> 1) & 1);
			boxed[index * 4 + 3] = (unsigned char)(value & 1);
		}

		/* Swaps the halves, mixing the permuted substitution into the new right half. */
		for (index = 0; index < 32; index++) {
			next[index] = data[index + 32];
			next[index + 32] = data[index] ^ boxed[permutation[index] - 1];
		}

		/* Takes the new halves as the data of the next round. */
		memcpy(data, next, sizeof(data));
	}

	/* Undoes the last swap of the halves. */
	for (index = 0; index < 32; index++) {
		next[index] = data[index + 32];
		next[index + 32] = data[index];
	}

	/* Applies the final permutation and stores the result. */
	for (index = 0; index < 64; index++)
		block[index] = next[fp[index] - 1];

	/* Leaves no data behind. */
	memset(data, 0, sizeof(data));
	memset(next, 0, sizeof(next));
	memset(mixed, 0, sizeof(mixed));
	memset(boxed, 0, sizeof(boxed));
}
