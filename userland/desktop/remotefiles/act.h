/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the window of Remote Files asked the daemon for, and what came of it.
 */

#ifndef REMOTEFILES_ACT_H
#define REMOTEFILES_ACT_H

#include "userland/desktop/remotefiles/view.h"

struct rf_act;		/* what the window asked for and what came of it */

int rf_act_open(struct kl_app *app, struct rf_act **act);
void rf_act_close(struct rf_act *act);
void rf_act_do(struct rf_act *act, struct rf_view *view, struct rf_client *client, const struct rf_view_wish *wish, struct kl_window *from);
void rf_act_sure(struct rf_act *act, struct rf_view *view, struct rf_client *client, enum rf_view_asking asked, const char *id);	/* the user agreed */
void rf_act_step(struct rf_act *act, struct rf_view *view, struct rf_client *client, unsigned changed);	/* after rf_client_step: the results and the questions */

#endif
