/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Process-wide account list cache and synchronous token helper over
 * <keiland/keiland_online_account.h> for libonline.
 *
 * A single dedicated worker thread owns kl_online_accounts_wait and
 * kl_online_accounts_take, keeping the last valid account list across LOST
 * and failed LIST replies and waking waiting token callers by request number
 * on a monotonic condition variable.
 */

#ifndef LIBONLINE_ACCOUNTS_H
#define LIBONLINE_ACCOUNTS_H

#include "userland/desktop/libonline/tls.h"

#include <keiland/keiland_online_account.h>

#include <stddef.h>
#include <stdint.h>

/*
 * Snapshot of one online account cached from accountd.
 */
struct ol_account {
	char id[33];
	unsigned service;
	unsigned uses;
	unsigned state;
	char address[321];
};

/*
 * Access token or Basic password retrieved from accountd.
 *
 * Passwords are never cached across calls (until == 0) and every secret is
 * wiped with ol_token_clear once used.
 */
struct ol_token {
	char *secret;
	size_t length;
	int password;
	char *user;
	uint64_t serial;
	int64_t until;
};

/*
 * Handle holding one connection to accountd and its dedicated event thread.
 */
struct ol_accounts;

int ol_accounts_open(void (*changed)(void *context), void *context, struct ol_accounts **accounts);
void ol_accounts_close(struct ol_accounts *accounts);
size_t ol_accounts_copy(struct ol_accounts *accounts, unsigned use, struct ol_account *list, size_t capacity, int *known);
unsigned ol_accounts_token(struct ol_accounts *accounts, const char *id, unsigned use, uint64_t rejected, struct ol_cancel *cancel, struct ol_token *token, uint32_t *retry_after);
void ol_token_clear(struct ol_token *token);
uint64_t ol_accounts_epoch(struct ol_accounts *accounts);

#endif
