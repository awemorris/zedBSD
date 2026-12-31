/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * AES-CMAC, the block-cipher MAC of NIST SP 800-38B (RFC 4493), which SMB 3.0
 * signs its messages with.
 *
 * Constant time.  The key, the subkeys and the chained block are secret.  No
 * branch and no memory address depends on them: the doubling of 6.1 uses a
 * mask for the reduction, and the blocks of the message are chained in the
 * same way whatever they hold.
 */

#ifndef LIBCRYPTO_CRYC_CMAC_H
#define LIBCRYPTO_CRYC_CMAC_H

#include "cryc-aes.h"

/* The size of a MAC in bytes. */
#define CRYC_CMAC_SIZE		16U

/*
 * An AES-CMAC key and the state of one message.  Secret; owns no memory;
 * wiped by cryc_cmac_clear.  chain is the block chained so far; block holds
 * the last used bytes not chained yet (1 to 16 once a byte has come, because
 * only cryc_cmac_final knows which block is the last).
 */
struct cryc_cmac {
	struct cryc_aes aes;
	uint8_t k1[16];
	uint8_t k2[16];
	uint8_t chain[16];
	uint8_t block[16];
	size_t used;
};

/* Expands key (16, 24 or 32 bytes) and starts a message.  Returns 0 or EINVAL (*cmac is then wiped). */
int cryc_cmac_init(struct cryc_cmac *cmac, const uint8_t *key, size_t key_size);

/* The same in the form impl (CRYC_AES_IMPL_*); ENOTSUP for a form this CPU or build does not have. */
int cryc_cmac_init_impl(struct cryc_cmac *cmac, const uint8_t *key, size_t key_size, unsigned impl);

/* Adds size bytes to the message; data may be NULL only when size is 0. */
void cryc_cmac_update(struct cryc_cmac *cmac, const uint8_t *data, size_t size);

/* Writes the MAC (16 bytes) and starts a new message with the same key. */
void cryc_cmac_final(struct cryc_cmac *cmac, uint8_t *mac);

/* Wipes everything. */
void cryc_cmac_clear(struct cryc_cmac *cmac);

#endif
