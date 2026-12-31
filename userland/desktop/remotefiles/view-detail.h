/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The details of one server on the window's second panel.
 */

#ifndef REMOTEFILES_VIEW_DETAIL_H
#define REMOTEFILES_VIEW_DETAIL_H

#include "userland/desktop/remotefiles/view.h"

struct rf_detail;

int rf_detail_open(struct rf_detail **detail);
void rf_detail_close(struct rf_detail *detail);
/* server NULL: what the window shows without one.  Returns 1 when Edit was chosen, 2 when a new one is asked for. */
int rf_detail_draw(struct rf_detail *detail, struct rf_draw *draw, const struct kl_rect *place, struct rf_client *client, const struct rf_client_server *server, const char *trouble, struct rf_view_wish *wish);

#endif
