/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The form on the window's second panel that adds a server or changes one.
 */

#ifndef REMOTEFILES_FORM_H
#define REMOTEFILES_FORM_H

#include "userland/desktop/remotefiles/view.h"

struct rf_form;

int rf_form_open(struct rf_form **form);
void rf_form_close(struct rf_form *form);
void rf_form_show(struct rf_form *form, const struct rf_registration *entry);	/* NULL: a new one */
/* window: the whole window, for its question.  Returns 0 for nothing, 1 when the form may go (it was cancelled, or its changes were given up), 2 when the user kept it after being asked (the view forgets where they were going). */
int rf_form_draw(struct rf_form *form, struct rf_draw *draw, const struct kl_rect *place, const struct kl_rect *window, struct rf_view_wish *wish);
int rf_form_leave(struct rf_form *form);		/* 1: nothing would be lost; 0: it asks, and rf_form_draw tells the answer (1 or 2) */
void rf_form_busy(struct rf_form *form, int busy);	/* its Connect or Save is under way */
void rf_form_failed(struct rf_form *form, const struct rf_client_result *result);	/* a test's word, a wrong field, or an errno */
void rf_form_shares(struct rf_form *form, const struct rf_client_share *shares, size_t count, int more);	/* copied */
int rf_form_signed_in(const struct rf_form *form);	/* 1: a test with these fields listed the folders, so none is needed again */
int rf_form_take_password(struct rf_form *form, char *password, size_t size);	/* copies it; 0: the field is empty */
void rf_form_wipe(struct rf_form *form);		/* the password */

#endif
