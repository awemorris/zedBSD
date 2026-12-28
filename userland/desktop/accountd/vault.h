/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The encrypted file of one user's accounts and secrets.
 *
 * The file is named by the uid in decimal and holds, all little endian:
 * "KLACCT1\n", the uid (u32), the login name's length (u32) and bytes, the
 * ciphertext's length (u32), a 16-byte IV, the ciphertext (AES-256-CBC with
 * PKCS#7 padding over the records of records.h) and an HMAC-SHA256 over all
 * that precedes it.  The two keys are derived from the machine key, the uid and
 * the name, so that a file opens for no other user.
 */

#ifndef ACCOUNTD_VAULT_H
#define ACCOUNTD_VAULT_H

#include "records.h"

#ifdef __cplusplus
extern "C" {
#endif

int ac_vault_read(int directory, const unsigned char key[32], uid_t uid, const char *login, struct ac_user *user);
int ac_vault_same(int directory, const struct ac_user *user);
int ac_vault_write(int directory, const unsigned char key[32], struct ac_user *user, int create);

#ifdef __cplusplus
}
#endif

#endif
