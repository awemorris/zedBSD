/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef ZEDBSD_LIBC_DES_INTERNAL_H
#define ZEDBSD_LIBC_DES_INTERNAL_H

/*
 * The DES algorithm of FIPS 46-3 on arrays of bits, one bit in each byte
 * (0 or 1), most significant bit first.  setkey, encrypt and crypt share it.
 */

/* The expansion table E, which crypt's salt permutes. */
extern const unsigned char __libc_des_expansion[48];

/* Makes the 16 round keys from a 64-bit key; the parity bits are ignored. */
void __libc_des_schedule(const unsigned char key[64], unsigned char subkeys[16][48]);

/*
 * Enciphers (decrypt 0) or deciphers (decrypt 1) one 64-bit block in
 * place, with the given expansion table.
 */
void __libc_des_crypt_block(unsigned char block[64], const unsigned char subkeys[16][48],
			    const unsigned char expansion[48], int decrypt);

#endif
