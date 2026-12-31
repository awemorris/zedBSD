/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The card of a question a connection asks: a password, the passphrase of a
 * key, or a server's new key.
 */

#ifndef REMOTEFILES_ASK_H
#define REMOTEFILES_ASK_H

#include "userland/desktop/remotefiles/view.h"

struct rf_ask;		/* the card of one question, with what is typed into it */

int rf_ask_open(struct rf_ask **ask);
void rf_ask_close(struct rf_ask *ask);
void rf_ask_show(struct rf_ask *ask, const struct rf_client_question *question);	/* another one, or NULL, wipes what was typed */
int rf_ask_draw(struct rf_ask *ask, struct rf_draw *draw, int x, int y, int width, int drawing, struct rf_view_wish *wish);	/* the bottom of the card */
const char *rf_ask_secret(const struct rf_ask *ask);
void rf_ask_wipe(struct rf_ask *ask);

#endif
