/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * AES in bitsliced, constant-time form: the cipher, the inverse cipher, and
 * the counter mode (FIPS 197, SP 800-38D GCTR).
 *
 * The section numbers in the comments of this file are those of FIPS 197
 * (May 2023 update) and of NIST SP 800-38D (November 2007).
 *
 * The state.  Four blocks are held at once as eight 64-bit words, the
 * slices.  Bit p of slice i is bit i of state byte p, where p is 16 * b + n
 * for byte n of block b, n being the byte's position in the input order of
 * 3.4 (n = r + 4 * c for row r and column c).  So a 16-bit lane of a slice
 * holds one block, and the bytes of a column are four neighbouring bits.
 * A group with fewer than four blocks has zero bytes in the unused lanes
 * and nothing is read back from them.
 *
 * Getting into and out of that form.  The 64 bytes of a group are read as
 * eight little-endian 64-bit words (word k holds bytes 8k to 8k + 7).
 * Bit i of byte j of word k sits at bit 8j + i of word k.  Slice i needs it
 * at bit 8k + j.  That is the transposition of an 8 x 8 matrix of bits
 * inside every word (bit 8j + i to bit 8i + j), followed by the
 * transposition of an 8 x 8 matrix of bytes between the eight words (byte i
 * of word k to byte k of word i).  Both are done with swaps of masked
 * fields (delta swaps); the way out is the same two steps in the opposite
 * order, as each of them is its own inverse.
 *
 * The round keys.  schedule[8 * k + i] is slice i of round key k with the
 * same round key in all four lanes (bit 16 * b + n is bit i of byte n of
 * round key k).  Words after the last round key are zero.
 *
 * Nothing here indexes memory or branches with a key byte or a state byte:
 * the S-box and its inverse are circuits of AND and XOR on the slices.  The
 * loop bounds and the indices are the sizes and the round numbers, which are
 * public.
 *
 * Two forms.  The key is expanded in the form chosen when it is expanded
 * (struct cryc_aes, impl): the bitsliced one of this file, or the AES-NI
 * one of cryc-aes-x86.c on an x86-64 CPU that has the instructions.  Every
 * operation looks at impl, a public value, and calls the one form it names.
 * The CPU is asked once, in cryc_aes_init.
 *
 * Secrets in local arrays.  The helpers that work on slices keep only
 * scalar locals: the state they change is an array of the function that
 * calls them.  A function that is an entry of this file (key expansion,
 * block encryption and decryption, the counter mode) owns the arrays that
 * hold the state and the bytes, and wipes them once, before it returns.
 */

#include <string.h>

#include "cryc-aes.h"
#include "cryc-aes-x86.h"

/* The number of bit slices of a state: one per bit of a byte (3.2). */
#define AES_SLICES		8U

/* The number of blocks one group of slices holds. */
#define AES_GROUP_BLOCKS	4U

/* The bytes of one group of blocks. */
#define AES_GROUP_BYTES		(AES_GROUP_BLOCKS * CRYC_AES_BLOCK)

/* The most words a key expansion makes: 4 * (Nr + 1) for Nr = 14 (5.2, Table 3). */
#define AES_MAX_WORDS		60U

/* The bits of the state bytes whose row r is 0, 1, 2 and 3: bit p with p mod 4 equal to r (3.4). */
#define AES_ROW0		CRYC_U64(0x11111111U, 0x11111111U)
#define AES_ROW1		CRYC_U64(0x22222222U, 0x22222222U)
#define AES_ROW2		CRYC_U64(0x44444444U, 0x44444444U)
#define AES_ROW3		CRYC_U64(0x88888888U, 0x88888888U)

/* The bits in rows 0 to 2 and in row 3, the targets of the row rotation of MixColumns. */
#define AES_ROWS_LOW		CRYC_U64(0x77777777U, 0x77777777U)
#define AES_ROWS_HIGH		AES_ROW3

/* The bits in rows 0 and 1 and in rows 2 and 3, the targets of the rotation by two rows. */
#define AES_ROWS_01		CRYC_U64(0x33333333U, 0x33333333U)
#define AES_ROWS_23		CRYC_U64(0xccccccccU, 0xccccccccU)

/*
 * The bits of columns r to 3 and of columns 0 to r - 1 in every lane, for
 * the rows r = 1, 2 and 3 of ShiftRows: the part of a row that moves right
 * by 4 * r bits and the part that wraps around to the left (5.1.2).
 */
#define AES_COLUMNS_FROM1	CRYC_U64(0xfff0fff0U, 0xfff0fff0U)
#define AES_COLUMNS_BELOW1	CRYC_U64(0x000f000fU, 0x000f000fU)
#define AES_COLUMNS_FROM2	CRYC_U64(0xff00ff00U, 0xff00ff00U)
#define AES_COLUMNS_BELOW2	CRYC_U64(0x00ff00ffU, 0x00ff00ffU)
#define AES_COLUMNS_FROM3	CRYC_U64(0xf000f000U, 0xf000f000U)
#define AES_COLUMNS_BELOW3	CRYC_U64(0x0fff0fffU, 0x0fff0fffU)

/*
 * The masks of the three delta swaps that transpose the 8 x 8 bits of a
 * word (bit 8j + i to bit 8i + j), and the shifts they use (7, 14, 28):
 * the pairs of bits that are exchanged are those whose row and column
 * differ.
 */
#define AES_BITS_MASK1		CRYC_U64(0x00aa00aaU, 0x00aa00aaU)
#define AES_BITS_MASK2		CRYC_U64(0x0000ccccU, 0x0000ccccU)
#define AES_BITS_MASK4		CRYC_U64(0x00000000U, 0xf0f0f0f0U)

/* The masks of the swaps of bytes between words, for the shifts 8, 16 and 32. */
#define AES_BYTES_MASK1		CRYC_U64(0x00ff00ffU, 0x00ff00ffU)
#define AES_BYTES_MASK2		CRYC_U64(0x0000ffffU, 0x0000ffffU)
#define AES_BYTES_MASK4		CRYC_U64(0x00000000U, 0xffffffffU)

/*
 * The reduction polynomial of GF(2^8) without its top term: m(x) = x^8 +
 * x^4 + x^3 + x + 1 gives 0x1b (4.1, equation (4.1)).  Used for the
 * round constant, which is public.
 */
#define AES_REDUCTION		0x1bU

/* Applies the S-box of 5.1.1 to every byte of the slices at once (a Boolean circuit of 128 gates). */
static void aes_sub_slices(uint64_t *slices);

/* Applies the inverse affine transformation of 5.3.2 to every byte of the slices (equation (5.16)). */
static void aes_inverse_affine(uint64_t *slices);

/* Applies the inverse S-box of 5.3.2 to every byte of the slices: the inverse affine transformation (5.16), then the inverse of 4.4. */
static void aes_inv_sub_slices(uint64_t *slices);

/* Rotates the bytes of every column up by one row: the byte of row r + 1 moves to row r (the row 0 byte moves to row 3). */
static uint64_t aes_rotate_rows(uint64_t slice);

/* Rotates the bytes of every column by two rows: the bytes of rows 2 and 3 move to rows 0 and 1, and the other way. */
static uint64_t aes_rotate_rows2(uint64_t slice);

/* Applies ShiftRows to the slices (5.1.2). */
static void aes_shift_rows(uint64_t *slices);

/* Applies MixColumns to the slices (5.1.3). */
static void aes_mix_columns(uint64_t *slices);

/* Applies InvShiftRows to the slices (5.3.1). */
static void aes_inv_shift_rows(uint64_t *slices);

/* Applies InvMixColumns to the slices (5.3.3). */
static void aes_inv_mix_columns(uint64_t *slices);

/* Exchanges the bits of x that mask selects with the bits shift places higher (one delta swap). */
static uint64_t aes_delta_swap(uint64_t x, uint64_t mask, unsigned int shift);

/* Exchanges the bits of *high that mask selects with the bits of *low shift places higher (a swap of masked fields between two words). */
static void aes_swap_move(uint64_t *low, uint64_t *high, uint64_t mask, unsigned int shift);

/* Transposes the 8 x 8 bits of a word: bit 8j + i moves to bit 8i + j. */
static uint64_t aes_transpose_bits(uint64_t word);

/* Transposes the 8 x 8 bytes of eight words: byte i of word k moves to byte k of word i. */
static void aes_transpose_bytes(uint64_t *words);

/* Reads 64 bytes into the slices. */
static void aes_pack(uint64_t *slices, const uint8_t *in);

/* Turns the slices into the eight little-endian words of the 64 bytes they hold; the slices are used up. */
static void aes_unpack(uint64_t *slices);

/* Makes the slices of a round key (16 bytes) with the key in all four lanes. */
static void aes_load_round_key(uint64_t *slices, const uint8_t *round_key);

/* Applies SubWord (5.2) to a word: the S-box on each of its four bytes, with eight words of scratch. */
static uint32_t aes_sub_word(uint32_t word, uint64_t *scratch);

/* Encrypts up to four blocks held as slices with the round keys (Algorithm 1, 5.1). */
static void aes_cipher_slices(const struct cryc_aes *aes, uint64_t *slices);

/* Decrypts up to four blocks held as slices with the round keys (InvCipher, Algorithm 3, 5.3). */
static void aes_inv_cipher_slices(const struct cryc_aes *aes, uint64_t *slices);

/*
 * Applies the S-box of 5.1.1 to every byte of the slices: the
 * multiplicative inverse in GF(2^8) of 4.4 (0 maps to 0), then the affine
 * transformation of equation (5.3).
 *
 * The circuit has 128 gates, of which 34 are AND, and a depth of 16 gates:
 * it is the depth-16 circuit of Boyar and Peralta.  Its last linear layer
 * includes the affine transformation.  Its eight inputs U0 to U7 are the
 * bits of the byte from the most significant (U0 is slice 7), and its
 * outputs are written in the same order.  The four XNOR gates (the
 * complemented outputs) add the constant c = {63} of (5.3).  Every gate
 * works on all 64 bytes of the group at once.
 *
 * Procedure referenced: J. Boyar and R. Peralta, "A depth-16 circuit for
 * the AES S-box", in Information Security and Privacy Research, SEC 2012,
 * IFIP AICT 376, Springer, 2012 (IACR ePrint 2011/332); the first version
 * of the technique is in "A new combinational logic minimization technique
 * with applications to cryptology", SEA 2010, LNCS 6049 (IACR ePrint
 * 2009/191).  The unit tests compare all 256 bytes with Table 4 of
 * FIPS 197.
 */
static void
aes_sub_slices(
	uint64_t *slices)
{
	uint64_t U0, U1, U2, U3, U4, U5, U6, U7;
	uint64_t T1, T2, T3, T4, T5, T6, T7, T8, T9, T10, T11, T12, T13, T14;
	uint64_t T15, T16, T17, T18, T19, T20, T21, T22, T23, T24, T25, T26, T27;
	uint64_t M1, M2, M3, M4, M5, M6, M7, M8, M9, M10, M11, M12, M13, M14, M15, M16, M17, M18, M19, M20, M21;
	uint64_t M22, M23, M24, M25, M26, M27, M28, M29, M30, M31, M32, M33, M34, M35, M36, M37, M38, M39, M40, M41, M42;
	uint64_t M43, M44, M45, M46, M47, M48, M49, M50, M51, M52, M53, M54, M55, M56, M57, M58, M59, M60, M61, M62, M63;
	uint64_t L0, L1, L2, L3, L4, L5, L6, L7, L8, L9, L10, L11, L12, L13, L14, L15;
	uint64_t L16, L17, L18, L19, L20, L21, L22, L23, L24, L25, L26, L27, L28, L29;

	/* The eight slices are the inputs of the circuit, the most significant bit first. */
	U0 = slices[7];
	U1 = slices[6];
	U2 = slices[5];
	U3 = slices[4];
	U4 = slices[3];
	U5 = slices[2];
	U6 = slices[1];
	U7 = slices[0];

	/* The top linear layer: sums of input bits. */
	T1 = U0 ^ U3;
	T2 = U0 ^ U5;
	T3 = U0 ^ U6;
	T4 = U3 ^ U5;
	T5 = U4 ^ U6;
	T6 = T1 ^ T5;
	T7 = U1 ^ U2;
	T8 = U7 ^ T6;
	T9 = U7 ^ T7;
	T10 = T6 ^ T7;
	T11 = U1 ^ U5;
	T12 = U2 ^ U5;
	T13 = T3 ^ T4;
	T14 = T6 ^ T11;
	T15 = T5 ^ T11;
	T16 = T5 ^ T12;
	T17 = T9 ^ T16;
	T18 = U3 ^ U7;
	T19 = T7 ^ T18;
	T20 = T1 ^ T19;
	T21 = U6 ^ U7;
	T22 = T7 ^ T21;
	T23 = T2 ^ T22;
	T24 = T2 ^ T10;
	T25 = T20 ^ T17;
	T26 = T3 ^ T16;
	T27 = T1 ^ T12;

	/* The nonlinear middle: the inversion, from the AND gates and the sums between them. */
	M1 = T13 & T6;
	M2 = T23 & T8;
	M3 = T14 ^ M1;
	M4 = T19 & U7;
	M5 = M4 ^ M1;
	M6 = T3 & T16;
	M7 = T22 & T9;
	M8 = T26 ^ M6;
	M9 = T20 & T17;
	M10 = M9 ^ M6;
	M11 = T1 & T15;
	M12 = T4 & T27;
	M13 = M12 ^ M11;
	M14 = T2 & T10;
	M15 = M14 ^ M11;
	M16 = M3 ^ M2;
	M17 = M5 ^ T24;
	M18 = M8 ^ M7;
	M19 = M10 ^ M15;
	M20 = M16 ^ M13;
	M21 = M17 ^ M15;
	M22 = M18 ^ M13;
	M23 = M19 ^ T25;
	M24 = M22 ^ M23;
	M25 = M22 & M20;
	M26 = M21 ^ M25;
	M27 = M20 ^ M21;
	M28 = M23 ^ M25;
	M29 = M28 & M27;
	M30 = M26 & M24;
	M31 = M20 & M23;
	M32 = M27 & M31;
	M33 = M27 ^ M25;
	M34 = M21 & M22;
	M35 = M24 & M34;
	M36 = M24 ^ M25;
	M37 = M21 ^ M29;
	M38 = M32 ^ M33;
	M39 = M23 ^ M30;
	M40 = M35 ^ M36;
	M41 = M38 ^ M40;
	M42 = M37 ^ M39;
	M43 = M37 ^ M38;
	M44 = M39 ^ M40;
	M45 = M42 ^ M41;
	M46 = M44 & T6;
	M47 = M40 & T8;
	M48 = M39 & U7;
	M49 = M43 & T16;
	M50 = M38 & T9;
	M51 = M37 & T17;
	M52 = M42 & T15;
	M53 = M45 & T27;
	M54 = M41 & T10;
	M55 = M44 & T13;
	M56 = M40 & T23;
	M57 = M39 & T19;
	M58 = M43 & T3;
	M59 = M38 & T22;
	M60 = M37 & T20;
	M61 = M42 & T1;
	M62 = M45 & T4;
	M63 = M41 & T2;

	/* The bottom linear layer, which includes the affine transformation of (5.3). */
	L0 = M61 ^ M62;
	L1 = M50 ^ M56;
	L2 = M46 ^ M48;
	L3 = M47 ^ M55;
	L4 = M54 ^ M58;
	L5 = M49 ^ M61;
	L6 = M62 ^ L5;
	L7 = M46 ^ L3;
	L8 = M51 ^ M59;
	L9 = M52 ^ M53;
	L10 = M53 ^ L4;
	L11 = M60 ^ L2;
	L12 = M48 ^ M51;
	L13 = M50 ^ L0;
	L14 = M52 ^ M61;
	L15 = M55 ^ L1;
	L16 = M56 ^ L0;
	L17 = M57 ^ L1;
	L18 = M58 ^ L8;
	L19 = M63 ^ L4;
	L20 = L0 ^ L1;
	L21 = L1 ^ L7;
	L22 = L3 ^ L12;
	L23 = L18 ^ L2;
	L24 = L15 ^ L9;
	L25 = L6 ^ L10;
	L26 = L7 ^ L9;
	L27 = L8 ^ L10;
	L28 = L11 ^ L14;
	L29 = L11 ^ L17;

	/* The output slices, the constant {63} of (5.3) as complements. */
	slices[7] = L6 ^ L24;
	slices[6] = ~(L16 ^ L26);
	slices[5] = ~(L19 ^ L28);
	slices[4] = L6 ^ L21;
	slices[3] = L20 ^ L22;
	slices[2] = L25 ^ L29;
	slices[1] = ~(L13 ^ L27);
	slices[0] = ~(L6 ^ L23);
}

/*
 * The inverse affine transformation of InvSubBytes, equation (5.16):
 * output bit i is the XOR of the input bits i + 2, i + 5 and i + 7 (mod 8),
 * complemented where d has bit i.
 *
 * Values referenced: FIPS 197 (May 2023 update) 5.3.2, equation (5.16),
 * d = {05} = 00000101 (bits 0 and 2 set).
 */
static void
aes_inverse_affine(
	uint64_t *slices)
{
	uint64_t n0;
	uint64_t n1;
	uint64_t n2;
	uint64_t n3;
	uint64_t n4;
	uint64_t n5;
	uint64_t n6;
	uint64_t n7;

	/* Bits 0 and 2 of the output are complemented, as bits 0 and 2 of d are 1. */
	n0 = ~(slices[2] ^ slices[5] ^ slices[7]);
	n1 = slices[3] ^ slices[6] ^ slices[0];
	n2 = ~(slices[4] ^ slices[7] ^ slices[1]);
	n3 = slices[5] ^ slices[0] ^ slices[2];
	n4 = slices[6] ^ slices[1] ^ slices[3];
	n5 = slices[7] ^ slices[2] ^ slices[4];
	n6 = slices[0] ^ slices[3] ^ slices[5];
	n7 = slices[1] ^ slices[4] ^ slices[6];

	/* Replaces the slices. */
	slices[0] = n0;
	slices[1] = n1;
	slices[2] = n2;
	slices[3] = n3;
	slices[4] = n4;
	slices[5] = n5;
	slices[6] = n6;
	slices[7] = n7;
}

/*
 * Applies the inverse S-box (5.3.2): the inverse of the affine
 * transformation (5.16), then the multiplicative inverse of 4.4.  The
 * multiplicative inverse of y is the inverse of the affine transformation
 * of the S-box of y, as the S-box is that inverse followed by the affine
 * transformation; so the S-box circuit is run on the result of (5.16) and
 * its output goes through (5.16) again.
 */
static void
aes_inv_sub_slices(
	uint64_t *slices)
{
	/* The inverse affine transformation, the S-box, the inverse affine transformation. */
	aes_inverse_affine(slices);
	aes_sub_slices(slices);
	aes_inverse_affine(slices);
}

/*
 * Moves the byte of row r + 1 of every column to row r.  Bit p of the
 * result is bit p + 1 of the input for the rows 0 to 2, and for row 3 it is
 * bit p - 3 of the input (row 0 of the same column).
 */
static uint64_t
aes_rotate_rows(
	uint64_t slice)
{
	uint64_t rotated;

	/* Rows 1, 2 and 3 take the place of rows 0, 1 and 2; row 0 becomes row 3. */
	rotated = (slice >> 1) & AES_ROWS_LOW;
	rotated |= (slice << 3) & AES_ROWS_HIGH;

	/* Reports the lane with every row moved. */
	return rotated;
}

/*
 * Moves the byte of row r + 2 of every column to row r (mod 4): bit p of
 * the result is bit p + 2 of the input for the rows 0 and 1, and bit p - 2
 * for the rows 2 and 3.
 */
static uint64_t
aes_rotate_rows2(
	uint64_t slice)
{
	uint64_t rotated;

	/* Rows 2 and 3 take the place of rows 0 and 1, rows 0 and 1 that of rows 2 and 3. */
	rotated = (slice >> 2) & AES_ROWS_01;
	rotated |= (slice << 2) & AES_ROWS_23;

	/* Reports the lane with every row moved. */
	return rotated;
}

/*
 * ShiftRows (5.1.2, equation (5.5)): s'[r, c] = s[r, (c + r) mod 4], so
 * the bytes of row r move right (toward column 0) by r columns, that is by
 * 4 * r bit positions, and the ones that leave on the right of the lane
 * wrap around to the left end of the same row of the same lane.
 */
static void
aes_shift_rows(
	uint64_t *slices)
{
	uint64_t slice;
	uint64_t shifted;
	unsigned int i;

	/* Each slice is shifted on its own. */
	for (i = 0; i < AES_SLICES; i++) {
		slice = slices[i];

		/* Row 0 stays. */
		shifted = slice & AES_ROW0;

		/* Row 1 by one column. */
		shifted |= (slice & AES_ROW1 & AES_COLUMNS_FROM1) >> 4;
		shifted |= (slice & AES_ROW1 & AES_COLUMNS_BELOW1) << 12;

		/* Row 2 by two columns. */
		shifted |= (slice & AES_ROW2 & AES_COLUMNS_FROM2) >> 8;
		shifted |= (slice & AES_ROW2 & AES_COLUMNS_BELOW2) << 8;

		/* Row 3 by three columns. */
		shifted |= (slice & AES_ROW3 & AES_COLUMNS_FROM3) >> 12;
		shifted |= (slice & AES_ROW3 & AES_COLUMNS_BELOW3) << 4;

		/* Replaces the lane with its shifted form. */
		slices[i] = shifted;
	}
}

/*
 * MixColumns (5.1.3): s'[r] = {02} * s[r] + {03} * s[r + 1] + s[r + 2] +
 * s[r + 3] (indices mod 4) in every column.  With a[r] = s[r] + s[r + 1]
 * that is {02} * a[r] + s[r + 1] + a[r + 2], since s[r + 2] + s[r + 3] is
 * a[r + 2].  The multiplication by {02} is XTIMES (4.5) on the slices:
 * output slice i takes slice i - 1 of the operand (slice 0 takes slice 7),
 * and slices 1, 3 and 4 also add slice 7, which is the reduction by m(x).
 * So output slice i is a_(i-1) + [i in {1, 3, 4}] a_7 + rot1(s_i) +
 * rot2(a_i), where rot1 and rot2 bring the byte of row r + 1 and of row
 * r + 2 to row r.
 */
static void
aes_mix_columns(
	uint64_t *slices)
{
	uint64_t r0, r1, r2, r3, r4, r5, r6, r7;
	uint64_t a0, a1, a2, a3, a4, a5, a6, a7;

	/* The bytes one row further down in the column. */
	r0 = aes_rotate_rows(slices[0]);
	r1 = aes_rotate_rows(slices[1]);
	r2 = aes_rotate_rows(slices[2]);
	r3 = aes_rotate_rows(slices[3]);
	r4 = aes_rotate_rows(slices[4]);
	r5 = aes_rotate_rows(slices[5]);
	r6 = aes_rotate_rows(slices[6]);
	r7 = aes_rotate_rows(slices[7]);

	/* a[r] = s[r] + s[r + 1]. */
	a0 = slices[0] ^ r0;
	a1 = slices[1] ^ r1;
	a2 = slices[2] ^ r2;
	a3 = slices[3] ^ r3;
	a4 = slices[4] ^ r4;
	a5 = slices[5] ^ r5;
	a6 = slices[6] ^ r6;
	a7 = slices[7] ^ r7;

	/* The output slices, with the reduction of the top bit in slices 0, 1, 3 and 4. */
	slices[0] = a7 ^ r0 ^ aes_rotate_rows2(a0);
	slices[1] = a0 ^ a7 ^ r1 ^ aes_rotate_rows2(a1);
	slices[2] = a1 ^ r2 ^ aes_rotate_rows2(a2);
	slices[3] = a2 ^ a7 ^ r3 ^ aes_rotate_rows2(a3);
	slices[4] = a3 ^ a7 ^ r4 ^ aes_rotate_rows2(a4);
	slices[5] = a4 ^ r5 ^ aes_rotate_rows2(a5);
	slices[6] = a5 ^ r6 ^ aes_rotate_rows2(a6);
	slices[7] = a6 ^ r7 ^ aes_rotate_rows2(a7);
}

/*
 * InvShiftRows (5.3.1, equation (5.13)): s'[r, (c + r) mod 4] = s[r, c],
 * so the bytes of row r move left (toward column 3) by r columns, that is
 * by 4 * r bit positions, and the ones that leave on the left of the lane
 * wrap around to the right end of the same row of the same lane.
 */
static void
aes_inv_shift_rows(
	uint64_t *slices)
{
	uint64_t slice;
	uint64_t shifted;
	unsigned int i;

	/* Each slice is shifted on its own. */
	for (i = 0; i < AES_SLICES; i++) {
		slice = slices[i];

		/* Row 0 stays. */
		shifted = slice & AES_ROW0;

		/* Row 1 by one column: columns 0 to 2 move up, column 3 wraps to column 0. */
		shifted |= (slice & AES_ROW1 & AES_COLUMNS_BELOW3) << 4;
		shifted |= (slice & AES_ROW1 & AES_COLUMNS_FROM3) >> 12;

		/* Row 2 by two columns. */
		shifted |= (slice & AES_ROW2 & AES_COLUMNS_BELOW2) << 8;
		shifted |= (slice & AES_ROW2 & AES_COLUMNS_FROM2) >> 8;

		/* Row 3 by three columns: column 0 moves to column 3, columns 1 to 3 wrap to 0 to 2. */
		shifted |= (slice & AES_ROW3 & AES_COLUMNS_BELOW1) << 12;
		shifted |= (slice & AES_ROW3 & AES_COLUMNS_FROM1) >> 4;

		/* Replaces the lane with its shifted form. */
		slices[i] = shifted;
	}
}

/*
 * InvMixColumns (5.3.3): the column is multiplied by the circulant matrix
 * of {0e}, {0b}, {0d}, {09} (equation (5.15)).  That matrix is the product
 * of the MixColumns matrix (equation (5.7)) and the circulant matrix of
 * {05}, {00}, {04}, {00}, as the products of the rows check: {02}{05} +
 * {01}{04} = {0e}, {03}{05} + {01}{04} = {0b}, {02}{04} + {01}{05} = {0d},
 * {03}{04} + {01}{05} = {09}.  So each byte first takes s[r] + {04} * (s[r]
 * + s[r + 2]), and MixColumns follows (circulant matrices commute, so the
 * order does not matter).
 *
 * With b = s[r] + s[r + 2], the multiplication by {04} is XTIMES (4.5)
 * twice; written out on the slices, output slice 0 is b6, slice 1 is
 * b6 + b7, slice 2 is b0 + b7, slice 3 is b1 + b6, slice 4 is b2 + b6 + b7,
 * slice 5 is b3 + b7, slice 6 is b4 and slice 7 is b5.
 *
 * Procedure referenced: BoringSSL (as in Chromium 158.0.8127.65)
 * aes_nohw.cc.inc, the split of the inverse matrix into these two factors,
 * which that file credits to Jussi Kivilinna.
 */
static void
aes_inv_mix_columns(
	uint64_t *slices)
{
	uint64_t b0, b1, b2, b3, b4, b5, b6, b7;

	/* b = s[r] + s[r + 2]: the byte two rows further down is a rotation by two rows. */
	b0 = slices[0] ^ aes_rotate_rows2(slices[0]);
	b1 = slices[1] ^ aes_rotate_rows2(slices[1]);
	b2 = slices[2] ^ aes_rotate_rows2(slices[2]);
	b3 = slices[3] ^ aes_rotate_rows2(slices[3]);
	b4 = slices[4] ^ aes_rotate_rows2(slices[4]);
	b5 = slices[5] ^ aes_rotate_rows2(slices[5]);
	b6 = slices[6] ^ aes_rotate_rows2(slices[6]);
	b7 = slices[7] ^ aes_rotate_rows2(slices[7]);

	/* Adds {04} * b to every byte. */
	slices[0] ^= b6;
	slices[1] ^= b6 ^ b7;
	slices[2] ^= b0 ^ b7;
	slices[3] ^= b1 ^ b6;
	slices[4] ^= b2 ^ b6 ^ b7;
	slices[5] ^= b3 ^ b7;
	slices[6] ^= b4;
	slices[7] ^= b5;

	/* Then MixColumns. */
	aes_mix_columns(slices);
}

/*
 * One delta swap: the bit of x at a position that mask selects and the bit
 * shift places higher change places.  Written as the XOR of the two bits
 * (t) added to both, which is the exchange when they differ and nothing
 * when they are equal.
 *
 * Procedure referenced: H. S. Warren, Hacker's Delight, 2nd ed., section
 * 7-3 (transposing a bit matrix), and D. E. Knuth, The Art of Computer
 * Programming 4A, section 7.1.3 (delta swaps).
 */
static uint64_t
aes_delta_swap(
	uint64_t x,
	uint64_t mask,
	unsigned int shift)
{
	uint64_t t;

	/* The positions where the bit and the one shift places higher differ. */
	t = (x ^ (x >> shift)) & mask;

	/* Adds the difference to both of the bits. */
	return x ^ t ^ (t << shift);
}

/*
 * A swap of masked fields between two words: the bits of *high that mask
 * selects change places with the bits of *low that are shift places
 * higher (the same computation as aes_delta_swap, with the two bits in two
 * words).
 */
static void
aes_swap_move(
	uint64_t *low,
	uint64_t *high,
	uint64_t mask,
	unsigned int shift)
{
	uint64_t t;

	/* The positions where the two bits differ. */
	t = ((*low >> shift) ^ *high) & mask;

	/* Adds the difference to both of the bits. */
	*high ^= t;
	*low ^= t << shift;
}

/*
 * Transposes the 8 x 8 matrix of bits a word holds, bit 8j + i going to bit
 * 8i + j: three delta swaps, of the bits that are 1, 2 and 4 rows and
 * columns apart.
 */
static uint64_t
aes_transpose_bits(
	uint64_t word)
{
	/* The bits one row and one column apart (a difference of 7 places). */
	word = aes_delta_swap(word, AES_BITS_MASK1, 7U);

	/* Two rows and two columns apart (14 places). */
	word = aes_delta_swap(word, AES_BITS_MASK2, 14U);

	/* Four rows and four columns apart (28 places). */
	word = aes_delta_swap(word, AES_BITS_MASK4, 28U);

	/* Reports the transposed word. */
	return word;
}

/*
 * Transposes the 8 x 8 matrix of bytes the eight words hold, byte i of
 * word k going to byte k of word i: swaps of fields of 8, 16 and 32 bits
 * between the words 1, 2 and 4 apart.
 */
static void
aes_transpose_bytes(
	uint64_t *words)
{
	/* Words 1 apart, bytes 1 apart. */
	aes_swap_move(&words[0], &words[1], AES_BYTES_MASK1, 8U);
	aes_swap_move(&words[2], &words[3], AES_BYTES_MASK1, 8U);
	aes_swap_move(&words[4], &words[5], AES_BYTES_MASK1, 8U);
	aes_swap_move(&words[6], &words[7], AES_BYTES_MASK1, 8U);

	/* Words 2 apart, bytes 2 apart. */
	aes_swap_move(&words[0], &words[2], AES_BYTES_MASK2, 16U);
	aes_swap_move(&words[1], &words[3], AES_BYTES_MASK2, 16U);
	aes_swap_move(&words[4], &words[6], AES_BYTES_MASK2, 16U);
	aes_swap_move(&words[5], &words[7], AES_BYTES_MASK2, 16U);

	/* Words 4 apart, bytes 4 apart. */
	aes_swap_move(&words[0], &words[4], AES_BYTES_MASK4, 32U);
	aes_swap_move(&words[1], &words[5], AES_BYTES_MASK4, 32U);
	aes_swap_move(&words[2], &words[6], AES_BYTES_MASK4, 32U);
	aes_swap_move(&words[3], &words[7], AES_BYTES_MASK4, 32U);
}

/*
 * Reads the 64 bytes of a group as eight little-endian words (so the result
 * is the same on a big-endian machine) and transposes them into the
 * slices.  The bytes are read through cryc_load_le64, never through a cast
 * of the pointer to a 64-bit type, as the bytes may be unaligned.
 */
static void
aes_pack(
	uint64_t *slices,
	const uint8_t *in)
{
	unsigned int k;

	/* The words, each transposed in itself. */
	for (k = 0; k < AES_SLICES; k++)
		slices[k] = aes_transpose_bits(cryc_load_le64(in + 8U * k));

	/* Then the bytes between the words. */
	aes_transpose_bytes(slices);
}

/*
 * The way out: the same two transpositions in the opposite order give the
 * eight little-endian words of the bytes.
 */
static void
aes_unpack(
	uint64_t *slices)
{
	unsigned int k;

	/* The bytes between the words, then the bits in each word. */
	aes_transpose_bytes(slices);
	for (k = 0; k < AES_SLICES; k++)
		slices[k] = aes_transpose_bits(slices[k]);
}

/*
 * Makes the slices of one round key: 16 bytes, the same in each of the four
 * lanes.  A lane value collects bit i of the 16 bytes (bit n for byte n, so
 * it has 16 bits), and shifting and or-ing it copies it to all four lanes.
 * There is no multiplication here: on some machines its time depends on
 * the operand, which is the secret key.
 */
static void
aes_load_round_key(
	uint64_t *slices,
	const uint8_t *round_key)
{
	uint64_t lane;
	unsigned int byte;
	unsigned int i;

	/* One slice for every bit of a byte. */
	for (i = 0; i < AES_SLICES; i++) {
		lane = 0;
		for (byte = 0; byte < CRYC_AES_BLOCK; byte++)
			lane |= (uint64_t)((round_key[byte] >> i) & 1U) << byte;
		slices[i] = lane | (lane << 16) | (lane << 32) | (lane << 48);
	}
}

/*
 * SubWord (5.2): the four bytes of the word go through the S-box circuit
 * as the first four byte positions of one group of slices (bit n of slice
 * i is bit i of the n-th byte of the word, the most significant first).
 * The eight words of scratch belong to the caller, who wipes them.
 */
static uint32_t
aes_sub_word(
	uint32_t word,
	uint64_t *scratch)
{
	uint32_t result;
	uint32_t byte;
	unsigned int n;
	unsigned int i;

	/* The slices of the four bytes. */
	for (i = 0; i < AES_SLICES; i++) {
		scratch[i] = 0;
		for (n = 0; n < 4U; n++) {
			byte = (word >> (24U - 8U * n)) & 0xffU;
			scratch[i] |= (uint64_t)((byte >> i) & 1U) << n;
		}
	}

	/* The S-box on each byte. */
	aes_sub_slices(scratch);

	/* The word back from the slices. */
	result = 0;
	for (n = 0; n < 4U; n++) {
		byte = 0;
		for (i = 0; i < AES_SLICES; i++)
			byte |= (uint32_t)((scratch[i] >> n) & 1U) << i;
		result |= byte << (24U - 8U * n);
	}

	/* Reports the substituted word. */
	return result;
}

/*
 * Cipher (5.1, Algorithm 1): AddRoundKey with round key 0; Nr - 1 rounds of
 * SubBytes, ShiftRows, MixColumns and AddRoundKey; a last round without
 * MixColumns.
 */
static void
aes_cipher_slices(
	const struct cryc_aes *aes,
	uint64_t *slices)
{
	unsigned int round;
	unsigned int i;

	/* Round key 0. */
	for (i = 0; i < AES_SLICES; i++)
		slices[i] ^= aes->schedule[i];

	/* The rounds 1 to Nr - 1. */
	for (round = 1; round < aes->rounds; round++) {
		aes_sub_slices(slices);
		aes_shift_rows(slices);
		aes_mix_columns(slices);
		for (i = 0; i < AES_SLICES; i++)
			slices[i] ^= aes->schedule[round * AES_SLICES + i];
	}

	/* The last round, without MixColumns. */
	aes_sub_slices(slices);
	aes_shift_rows(slices);
	for (i = 0; i < AES_SLICES; i++)
		slices[i] ^= aes->schedule[aes->rounds * AES_SLICES + i];
}

/*
 * InvCipher (5.3, Algorithm 3): AddRoundKey with round key Nr; Nr - 1
 * rounds of InvShiftRows, InvSubBytes, AddRoundKey and InvMixColumns with
 * the round keys Nr - 1 down to 1; a last round of InvShiftRows,
 * InvSubBytes and AddRoundKey with round key 0.  The round keys are those
 * of the cipher (5.2), used in reverse order.
 */
static void
aes_inv_cipher_slices(
	const struct cryc_aes *aes,
	uint64_t *slices)
{
	unsigned int round;
	unsigned int round_key;
	unsigned int i;

	/* Round key Nr. */
	for (i = 0; i < AES_SLICES; i++)
		slices[i] ^= aes->schedule[aes->rounds * AES_SLICES + i];

	/* The rounds Nr - 1 down to 1 (none for a wiped key, whose Nr is 0). */
	for (round = aes->rounds; round > 1U; round--) {
		round_key = round - 1U;
		aes_inv_shift_rows(slices);
		aes_inv_sub_slices(slices);
		for (i = 0; i < AES_SLICES; i++)
			slices[i] ^= aes->schedule[round_key * AES_SLICES + i];
		aes_inv_mix_columns(slices);
	}

	/* The last round, without InvMixColumns, with round key 0. */
	aes_inv_shift_rows(slices);
	aes_inv_sub_slices(slices);
	for (i = 0; i < AES_SLICES; i++)
		slices[i] ^= aes->schedule[i];
}

/*
 * Expands key (KeyExpansion, 5.2) into *aes.
 *
 * The words w[0..4 * (Nr + 1) - 1] are made as Algorithm 2 says (the
 * values of RotWord, SubWord and Rcon are those of equations (5.10) and
 * (5.11) and Table 5), in both forms; every fourth word makes a round key,
 * which is turned into slices or put in the AES-NI schedule.
 */
int
cryc_aes_init(
	struct cryc_aes *aes,
	const uint8_t *key,
	size_t key_size)
{
	/* The best form this CPU has. */
	return cryc_aes_init_impl(aes, key, key_size, CRYC_AES_IMPL_AUTO);
}

/*
 * Expands key in the form impl.
 */
int
cryc_aes_init_impl(
	struct cryc_aes *aes,
	const uint8_t *key,
	size_t key_size,
	unsigned impl)
{
	uint32_t words[AES_MAX_WORDS];
	uint64_t scratch[AES_SLICES];
	uint8_t round_keys[AES_MAX_WORDS * 4U];
	uint32_t temp;
	uint32_t rcon;
	unsigned int key_words;
	unsigned int total_words;
	unsigned int word_index;
	unsigned int group_position;
	unsigned int round;
	unsigned int part;

	/* Starts wiped, so that every error leaves the structure wiped. */
	cryc_wipe(aes, sizeof(*aes));

	/* The size of the key sets the number of rounds (Table 3). */
	if (key_size != CRYC_AES128_KEY &&
	    key_size != CRYC_AES192_KEY &&
	    key_size != CRYC_AES256_KEY)
		return EINVAL;

	/* A missing key is a caller's mistake, refused the same way. */
	if (key == NULL)
		return EINVAL;

	/* The form: the best one for AUTO, and a form the CPU does not have is refused. */
	if (impl == CRYC_AES_IMPL_AUTO) {
		if (cryc_aesni_available())
			impl = CRYC_AES_IMPL_X86;
		else
			impl = CRYC_AES_IMPL_BITSLICE;
	} else if (impl == CRYC_AES_IMPL_X86) {
		if (!cryc_aesni_available())
			return ENOTSUP;
	} else if (impl != CRYC_AES_IMPL_BITSLICE) {
		return EINVAL;
	}

	/* Nk, Nr and the number of words of the expansion. */
	key_words = (unsigned int)(key_size / 4U);
	aes->rounds = key_words + 6U;
	total_words = 4U * (aes->rounds + 1U);

	/* The first Nk words are the key (Algorithm 2, 3.4). */
	for (word_index = 0; word_index < key_words; word_index++)
		words[word_index] = cryc_load_be32(key + 4U * word_index);

	/*
	 * The other words.  The round constant is x^(j - 1) for the j-th group
	 * of Nk words (Table 5), found by repeated XTIMES; it is public.
	 */
	rcon = 1U;
	group_position = 0;
	for (word_index = key_words; word_index < total_words; word_index++) {
		temp = words[word_index - 1U];
		if (group_position == 0U) {
			/* RotWord, SubWord, then the round constant in the first byte. */
			temp = (temp << 8) | (temp >> 24);
			temp = aes_sub_word(temp, scratch);
			temp ^= rcon << 24;
			rcon <<= 1;
			if ((rcon & 0x100U) != 0U)
				rcon = (rcon ^ 0x100U) ^ AES_REDUCTION;
		} else if (key_words > 6U && group_position == 4U) {
			/* AES-256 only: a SubWord in the middle of the group. */
			temp = aes_sub_word(temp, scratch);
		}

		/* The new word is the one a key length back, combined with the transformed one. */
		words[word_index] = words[word_index - key_words] ^ temp;

		/* The position in the group of Nk words, kept by a counter so that no division or multiplication is made. */
		group_position++;
		if (group_position == key_words)
			group_position = 0;
	}

	/* Each round key is four words, as 16 bytes. */
	for (round = 0; round <= aes->rounds; round++) {
		for (part = 0; part < 4U; part++)
			cryc_store_be32(round_keys + 16U * round + 4U * part, words[4U * round + part]);
	}

	/* Then the form's own: slices, or the round keys of the instructions with those of the inverse cipher. */
	aes->impl = impl;
	if (impl == CRYC_AES_IMPL_X86) {
		cryc_aesni_expand(aes, round_keys);
	} else {
		for (round = 0; round <= aes->rounds; round++)
			aes_load_round_key(aes->schedule + AES_SLICES * round, round_keys + 16U * round);
	}

	/* The words, the scratch slices and the bytes are the key. */
	cryc_wipe(words, sizeof(words));
	cryc_wipe(scratch, sizeof(scratch));
	cryc_wipe(round_keys, sizeof(round_keys));

	/* Succeeded: *aes holds the round keys. */
	return 0;
}

/*
 * Encrypts count blocks of 16 bytes (Cipher, 5.1, Algorithm 1) from in to
 * out, four at a time; the last group may have fewer blocks.
 */
void
cryc_aes_encrypt_blocks(
	const struct cryc_aes *aes,
	const uint8_t *in,
	uint8_t *out,
	size_t count)
{
	uint64_t slices[AES_SLICES];
	uint8_t bytes[AES_GROUP_BYTES];
	size_t group;
	size_t size;
	unsigned int k;

	/* The AES-NI form. */
	if (aes->impl == CRYC_AES_IMPL_X86) {
		cryc_aesni_encrypt_blocks(aes, in, out, count);
		return;
	}

	/* Each group is read completely before it is written, so in may be out. */
	while (count > 0) {
		group = count;
		if (group > AES_GROUP_BLOCKS)
			group = AES_GROUP_BLOCKS;
		size = group * CRYC_AES_BLOCK;

		if (group == AES_GROUP_BLOCKS) {
			/* A whole group, straight from in to out. */
			aes_pack(slices, in);
			aes_cipher_slices(aes, slices);
			aes_unpack(slices);
			for (k = 0; k < AES_SLICES; k++)
				cryc_store_le64(out + 8U * k, slices[k]);
		} else {
			/* A short group goes through a zero-padded buffer. */
			memset(bytes, 0, sizeof(bytes));
			memcpy(bytes, in, size);
			aes_pack(slices, bytes);
			aes_cipher_slices(aes, slices);
			aes_unpack(slices);
			for (k = 0; k < AES_SLICES; k++)
				cryc_store_le64(bytes + 8U * k, slices[k]);
			memcpy(out, bytes, size);
		}

		/* Moves on to the next group. */
		in += size;
		out += size;
		count -= group;
	}

	/* The slices and the buffer hold plaintext and ciphertext. */
	cryc_wipe(slices, sizeof(slices));
	cryc_wipe(bytes, sizeof(bytes));
}

/*
 * Decrypts count blocks of 16 bytes (InvCipher, 5.3, Algorithm 3) from in
 * to out, four at a time; the last group may have fewer blocks.
 */
void
cryc_aes_decrypt_blocks(
	const struct cryc_aes *aes,
	const uint8_t *in,
	uint8_t *out,
	size_t count)
{
	uint64_t slices[AES_SLICES];
	uint8_t bytes[AES_GROUP_BYTES];
	size_t group;
	size_t size;
	unsigned int k;

	/* The AES-NI form. */
	if (aes->impl == CRYC_AES_IMPL_X86) {
		cryc_aesni_decrypt_blocks(aes, in, out, count);
		return;
	}

	/* Each group is read completely before it is written, so in may be out. */
	while (count > 0) {
		group = count;
		if (group > AES_GROUP_BLOCKS)
			group = AES_GROUP_BLOCKS;
		size = group * CRYC_AES_BLOCK;

		if (group == AES_GROUP_BLOCKS) {
			/* A whole group, straight from in to out. */
			aes_pack(slices, in);
			aes_inv_cipher_slices(aes, slices);
			aes_unpack(slices);
			for (k = 0; k < AES_SLICES; k++)
				cryc_store_le64(out + 8U * k, slices[k]);
		} else {
			/* A short group goes through a zero-padded buffer. */
			memset(bytes, 0, sizeof(bytes));
			memcpy(bytes, in, size);
			aes_pack(slices, bytes);
			aes_inv_cipher_slices(aes, slices);
			aes_unpack(slices);
			for (k = 0; k < AES_SLICES; k++)
				cryc_store_le64(bytes + 8U * k, slices[k]);
			memcpy(out, bytes, size);
		}

		/* Moves on to the next group. */
		in += size;
		out += size;
		count -= group;
	}

	/* The slices and the buffer hold ciphertext and plaintext. */
	cryc_wipe(slices, sizeof(slices));
	cryc_wipe(bytes, sizeof(bytes));
}

/*
 * XORs size bytes of in with the keystream E(CB), E(inc32(CB)), ... (SP
 * 800-38D 6.5, GCTR).  Four counter blocks are made and encrypted together
 * in every pass, whether or not all of them are used; inc32 (6.2) adds 1
 * modulo 2^32 to the last four bytes.  Nothing here branches on the
 * counter: the passes are counted by size, and the 32-bit counter is
 * added to and stored, never compared (when the IV of GCM is not 96 bits
 * long, the counter comes from GHASH under the secret H).
 */
void
cryc_aes_ctr32_xor(
	const struct cryc_aes *aes,
	uint8_t *counter,
	const uint8_t *in,
	uint8_t *out,
	size_t size)
{
	uint8_t bytes[AES_GROUP_BYTES];
	uint64_t slices[AES_SLICES];
	uint32_t count32;
	size_t chunk;
	size_t block_count;
	size_t block;
	size_t index;
	unsigned int k;

	/* With no bytes the counter stays as it is. */
	if (size == 0)
		return;

	/* The AES-NI form. */
	if (aes->impl == CRYC_AES_IMPL_X86) {
		cryc_aesni_ctr32_xor(aes, counter, in, out, size);
		return;
	}

	/* The last four bytes of the counter block are the 32-bit counter. */
	count32 = cryc_load_be32(counter + 12);

	/* Each pass handles up to 64 bytes. */
	while (size > 0) {
		chunk = size;
		if (chunk > AES_GROUP_BYTES)
			chunk = AES_GROUP_BYTES;
		block_count = (chunk + CRYC_AES_BLOCK - 1U) / CRYC_AES_BLOCK;

		/* The four counter blocks of the pass: the first 12 bytes are the counter's, the last four count up. */
		for (block = 0; block < AES_GROUP_BLOCKS; block++) {
			memcpy(bytes + block * CRYC_AES_BLOCK, counter, 12);
			cryc_store_be32(bytes + block * CRYC_AES_BLOCK + 12, count32 + (uint32_t)block);
		}

		/* The counter value after this chunk. */
		count32 = count32 + (uint32_t)block_count;

		/* The keystream, as eight little-endian words. */
		aes_pack(slices, bytes);
		aes_cipher_slices(aes, slices);
		aes_unpack(slices);

		if (chunk == AES_GROUP_BYTES) {
			/* A whole pass: XORs a word at a time. */
			for (k = 0; k < AES_SLICES; k++)
				cryc_store_le64(out + 8U * k, cryc_load_le64(in + 8U * k) ^ slices[k]);
		} else {
			/* The last, short pass: the keystream as bytes, the bytes in use XORed, the rest dropped. */
			for (k = 0; k < AES_SLICES; k++)
				cryc_store_le64(bytes + 8U * k, slices[k]);
			for (index = 0; index < chunk; index++)
				out[index] = (uint8_t)(in[index] ^ bytes[index]);
		}

		/* Moves on to the next chunk. */
		in += chunk;
		out += chunk;
		size -= chunk;
	}

	/* Hands the next counter block back. */
	cryc_store_be32(counter + 12, count32);

	/* The keystream is secret. */
	cryc_wipe(slices, sizeof(slices));
	cryc_wipe(bytes, sizeof(bytes));
}

/*
 * Says whether the AES-NI form is what cryc_aes_init chooses.
 */
int
cryc_aes_hardware(void)
{
	return cryc_aesni_available();
}

/*
 * Wipes the expanded key.
 */
void
cryc_aes_clear(
	struct cryc_aes *aes)
{
	/* The round keys and the round count. */
	cryc_wipe(aes, sizeof(*aes));
}
