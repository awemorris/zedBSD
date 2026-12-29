/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The accounts and named secrets of one user, as accountd holds them in
 * memory, and the plaintext record form they are saved in.
 *
 * The plaintext is a run of records: uint16_t kind, uint16_t 0, uint32_t
 * length, then the content, all little endian.  The content of an account
 * record and of a named secret record is TLV items as the protocol writes
 * them.  A record of a kind this version does not know is kept and written
 * back as it came, and so is an account record of a service, or with a use,
 * that this version does not know.  Encrypting the records into a user's file
 * is vault.c.
 */

#ifndef ACCOUNTD_RECORDS_H
#define ACCOUNTD_RECORDS_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The most accounts and named secrets one user has, and the largest file. */
#define AC_ACCOUNTS_MAX	16U
#define AC_SECRETS_MAX	256U
#define AC_FILE_MAX	(1024U * 1024U)

/*
 * One external account of one user.  It lives in its user's array of
 * accounts until it is removed or the user's state is freed.
 */
struct ac_account {
	char id[33]; unsigned service; unsigned uses; unsigned state;
	char subject[256]; char address[256]; char name[129]; char user[256];
	char secret[8193];		/* the refresh token, or the password */
	char scopes[2048]; char claims[4097];
	int64_t created; int64_t used;
	/* Kept in memory alone. */
	uint32_t version;
};

/*
 * One secret a program saved under a label.  The label and the bytes are
 * owned by the user's state.
 */
struct ac_secret { char *label; unsigned char *data; size_t size; };

/*
 * One record this version does not know (another kind, or an account of another
 * service or use), kept so that writing the file again does not lose it.
 */
struct ac_unknown { uint16_t kind; unsigned char *data; size_t size; };

/*
 * Everything saved for one user.  A zeroed structure is empty; ac_user_free
 * releases what it holds.
 */
struct ac_user {
	uid_t uid; char login[65];
	struct ac_account *accounts; size_t account_count;
	struct ac_secret *secrets; size_t secret_count;
	struct ac_unknown *unknown; size_t unknown_count;	/* records of a later version, written back as they came */
	int on_disk; ino_t inode; struct timespec changed;	/* the file last read or written */
};

void ac_user_free(struct ac_user *user);		/* wipes */
struct ac_account *ac_account_find(struct ac_user *user, const char *id);
struct ac_account *ac_account_match(struct ac_user *user, unsigned service, const char *subject);
int ac_account_add(struct ac_user *user, struct ac_account **account);	/* ENOSPC; a fresh random id */
void ac_account_remove(struct ac_user *user, struct ac_account *account);
int ac_secret_put(struct ac_user *user, const char *label, const void *data, size_t size);
const struct ac_secret *ac_secret_find(const struct ac_user *user, const char *label);
int ac_secret_remove(struct ac_user *user, const char *label);		/* ENOENT */
int ac_records_read(const void *bytes, size_t length, struct ac_user *user);	/* 0, EINVAL for a damaged record, ENOMEM */
int ac_records_write(const struct ac_user *user, void *bytes, size_t size, size_t *length);	/* 0, EINVAL, ENOSPC, ENOMEM */

#ifdef __cplusplus
}
#endif

#endif
