/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The requests of the control socket of the parent: the list, the connections,
 * the questions of the children and who answers them, the status and the
 * notifications (docs/architecture/remote-files.md, "The requests of the
 * parent").  It is owned by the parent's one thread.
 */

#ifndef REMOTEFILES_REQUESTS_H
#define REMOTEFILES_REQUESTS_H

#include <stddef.h>
#include <stdint.h>

#include "userland/desktop/libonline/control.h"
#include "userland/desktop/mediastorage/json.h"
#include "userland/desktop/remotefiles/children.h"
#include "userland/desktop/remotefiles/servers.h"

/* The operations of the "remote" kind. */
#define RF_OP_PROBLEMS		(OL_OP_KIND_BASE + 0U)
#define RF_OP_MOUNTS		(OL_OP_KIND_BASE + 2U)
#define RF_OP_LIST		(OL_OP_KIND_BASE + 14U)
#define RF_OP_SAVE		(OL_OP_KIND_BASE + 15U)
#define RF_OP_REMOVE		(OL_OP_KIND_BASE + 16U)
#define RF_OP_CONNECT		(OL_OP_KIND_BASE + 17U)
#define RF_OP_DISCONNECT	(OL_OP_KIND_BASE + 18U)
#define RF_OP_QUESTIONS		(OL_OP_KIND_BASE + 19U)
#define RF_OP_ANSWER		(OL_OP_KIND_BASE + 20U)
#define RF_OP_RESOLVE		(OL_OP_KIND_BASE + 21U)
#define RF_OP_BROWSE		(OL_OP_KIND_BASE + 22U)
#define RF_OP_TEST		(OL_OP_KIND_BASE + 23U)

/* The account a STORE_CHANGED names for a question of a test, which the status does not show. */
#define RF_QUESTIONS_OF_TESTS	"test"

/* What the parent does for the requests. */
struct rf_requests_calls {
	void (*notify)(void *context, const char *title, const char *body);
	const char *(*words)(void *context, const char *english);	/* a notification's words in the user's language; NULL: English */
	void (*hold)(void *context);	/* a registration is there: keep the held marker */
	void *context;
};

/* What the requests work on; all of it belongs to the parent and outlives them. */
struct rf_requests_sources {
	struct ol_control_server *control;
	struct rf_children *children;
	struct rf_servers *servers;
	const char *config;		/* the file of the list */
	const char *directory;		/* ~/.local/share/keiland/remote */
};

struct rf_requests;

int rf_requests_open(const struct rf_requests_sources *sources, const struct rf_requests_calls *calls, struct rf_requests **requests);	/* 0 or an errno */
void rf_requests_close(struct rf_requests *requests);
void rf_requests_take(struct rf_requests *requests, int ending);	/* every request that waits; ending: each is told ECANCELED */
void rf_requests_step(struct rf_requests *requests);			/* lets go of what clients that went had */
const char *rf_requests_status(struct rf_requests *requests, size_t *length);

/* What the children say (struct rf_children_calls). */
void rf_requests_changed(struct rf_requests *requests, const char *id);
void rf_requests_question(struct rf_requests *requests, const char *id, struct mj_value *body);
void rf_requests_question_gone(struct rf_requests *requests, const char *id, uint32_t number);
void rf_requests_result(struct rf_requests *requests, const char *id, uint64_t token, struct mj_value *body);

/* The folder of a removed server is kept, as changes in it were not sent. */
void rf_requests_left(struct rf_requests *requests, const char *id);

/* How many changes in <directory>/<id>/edit/ were not sent; 1 when it cannot be read. */
unsigned rf_requests_unsent(const char *directory, const char *id);

#endif
