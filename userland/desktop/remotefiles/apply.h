/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the form's Connect or Save does, step by step: a test, leaving the old
 * place, saving, connecting; and the password typed once for all of them.
 */

#ifndef REMOTEFILES_APPLY_H
#define REMOTEFILES_APPLY_H

#include "userland/desktop/remotefiles/client.h"

struct rf_apply;	/* the way of one form: test, leave the old place, save, connect */

int rf_apply_open(struct rf_apply **apply);
void rf_apply_close(struct rf_apply *apply);
int rf_apply_start(struct rf_apply *apply, struct rf_client *client, const struct rf_registration *entry, const char *password, int connect, int tested);
void rf_apply_stop(struct rf_apply *apply, struct rf_client *client);
int rf_apply_question(struct rf_apply *apply, struct rf_client *client, const struct rf_client_question *question);	/* 1: answered or refused here; 0: the user is asked */
void rf_apply_typed(struct rf_apply *apply, const struct rf_client_question *question, const char *secret);	/* the user's answer, kept for the connection */
/* 0: not its result.  1: its own, and it goes on.  2: *failed tells why it ended (id: of what was saved before it, else "").  3: saved (and connecting) as id.  4: the shared folders came. */
int rf_apply_result(struct rf_apply *apply, struct rf_client *client, const struct rf_client_result *result, struct rf_client_result *failed, char id[RF_SERVER_ID_SIZE]);

#endif
