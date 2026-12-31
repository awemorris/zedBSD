/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The list of the servers on the window's first panel.
 */

#ifndef REMOTEFILES_VIEW_LIST_H
#define REMOTEFILES_VIEW_LIST_H

#include "userland/desktop/remotefiles/view.h"

struct rf_list;

int rf_list_open(struct rf_list **list);
void rf_list_close(struct rf_list *list);
/* chosen: the id shown, "" for none; making: the form of a new one is open.  Returns 1 with *picked, 2 when a new one is asked for, 3 when the row of *picked was activated (a double click or tap, Enter on the list). */
int rf_list_draw(struct rf_list *list, struct rf_draw *draw, const struct kl_rect *place, struct rf_client *client, const char *chosen, int making, char picked[RF_SERVER_ID_SIZE]);

#endif
