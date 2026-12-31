/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The parent's children: one process for each registration that is connected,
 * and short ones for a test of a connection and for forgetting a removed
 * registration (docs/architecture/remote-files.md, "The parent and its
 * children").  Everything here runs on the parent's one thread and never
 * waits.
 *
 * A child of a test is named "t" followed by the 15 hexadecimal digits of its
 * token; no registration's id holds a "t".
 */

#ifndef REMOTEFILES_CHILDREN_H
#define REMOTEFILES_CHILDREN_H

#include <poll.h>
#include <stddef.h>
#include <stdint.h>

#include "userland/desktop/mediastorage/json.h"
#include "userland/desktop/remotefiles/servers.h"

/* The token of a result that says what a removed registration left could not be cleared; no request may use it. */
#define RF_CHILDREN_FORGET_TOKEN	UINT64_MAX

/* What the parent knows of one registration's child. */
struct rf_child_view {
	char phase[12];			/* "off", "connecting", "connected", "offline", "question", "failed" */
	char error[33];			/* a word of words.h, or "" */
	char detail[256];
	char path[1024];		/* "" while it is not mounted */
	uint64_t total;
	uint64_t left;
	uint32_t pending;
	uint32_t blocked;
};

/*
 * A child said something; called from the functions below, on the parent's one
 * thread.  question_gone with number 0 means that the child ended and every
 * question of it with it.  A result has the token given when it was asked for;
 * its "error" is a word, "" for success, "lost" when the child ended without
 * answering, and "canceled" when a later "now" took the place of an "ask".
 * Every token a request was taken with gets exactly one result; a disconnect
 * of a test only cancels it, and the test's own result answers that.  A result with
 * RF_CHILDREN_FORGET_TOKEN ("error" "forget") says that a removed
 * registration's folder or secret is left.  The bodies belong to the caller of
 * these functions.
 */
struct rf_children_calls {
	void (*changed)(void *context, const char *id);
	void (*question)(void *context, const char *id, struct mj_value *body);
	void (*question_gone)(void *context, const char *id, uint32_t number);
	void (*result)(void *context, const char *id, uint64_t token, struct mj_value *body);
	void *context;
};

struct rf_children;

int rf_children_open(const char *program, const char *directory, const char *boot, const struct rf_children_calls *calls, struct rf_children **children);
int rf_children_start(struct rf_children *children, const struct rf_registration *entry, int answers);	/* runs already: tries now */
int rf_children_try(struct rf_children *children, const struct rf_registration *entry, uint64_t token);	/* one connection for a test; result has the token; EAGAIN: four run */
int rf_children_disconnect(struct rf_children *children, const char *id, const char *how, uint64_t token);	/* ENOTCONN: no child runs for it; EALREADY: one is under way, and only a "now" takes an "ask"'s place */
int rf_children_forget(struct rf_children *children, const struct rf_registration *entry, int folder, int secret);	/* to clear the folder, a connected one is disconnected first */
void rf_children_test_id(uint64_t token, char id[RF_SERVER_ID_SIZE]);	/* the name of the slot of a test */
int rf_children_send(struct rf_children *children, const char *id, unsigned op, const struct mj_value *body, int secret);	/* id NULL: all */
void rf_children_view(struct rf_children *children, const char *id, struct rf_child_view *view);
int rf_children_idle(const struct rf_children *children);	/* 1: no child runs or waits to be started again */
size_t rf_children_fill_poll(struct rf_children *children, struct pollfd *fds, size_t capacity);
void rf_children_step(struct rf_children *children, const struct pollfd *fds, size_t count, int64_t now_ms, int64_t *wake_ms);	/* *wake_ms is lowered to when the next step is wanted; now_ms is CLOCK_MONOTONIC */
int rf_children_end(struct rf_children *children);	/* tells all to end; 1 when none is left */
void rf_children_close(struct rf_children *children);	/* kills what is left */

#endif
