/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The servers the user keeps: the list of registrations, its file
 * (~/.config/keiland/remote-servers.json), the rules a registration keeps, and
 * the label its secret is kept under (docs/architecture/remote-files.md, "The
 * list of servers").  A registration never holds a password.
 */

#ifndef REMOTEFILES_SERVERS_H
#define REMOTEFILES_SERVERS_H

#include <stddef.h>

#include "userland/desktop/mediastorage/json.h"
#include "userland/desktop/remotefiles/backend.h"
#include "userland/desktop/remotefiles/target.h"

#define RF_SERVERS_MOST		32U	/* what the status of the control socket holds */
#define RF_SERVER_ID_SIZE	17U	/* 16 digits and the NUL */

/* One server the user keeps. */
struct rf_registration {
	char id[RF_SERVER_ID_SIZE];
	char name[256];			/* of its directory; one name */
	struct rf_place place;
	char key_file[1024];
	int automatic;			/* connect when the user logs in */
	int remember;			/* keep the password */
	int guest;			/* sign in as a guest */
};

/* The list as it is in memory; the file holds the same. */
struct rf_servers {
	struct rf_registration entries[RF_SERVERS_MOST];
	size_t count;
	int broken;			/* the file is there and cannot be read: nothing is written */
};

int rf_servers_load(const char *path, struct rf_servers *servers);	/* a missing file is an empty list; 0, or an errno with broken set */
int rf_servers_save(const char *path, const struct rf_servers *servers);	/* 0 or an errno; EIO when broken */
struct rf_registration *rf_servers_find(struct rf_servers *servers, const char *id);	/* NULL: none has the id */

/*
 * Adds (id "") or replaces.  Gives a new one its id, an empty name its usual
 * one, a taken usual name of a new one a number.  EINVAL: *field names what is
 * wrong; EEXIST: another has the name; ENOENT: no one has the id; ENOSPC: the
 * list is full; EIO: the list is broken.  field may be NULL.
 */
int rf_servers_put(struct rf_servers *servers, struct rf_registration *entry, const char **field);
int rf_servers_remove(struct rf_servers *servers, const char *id);	/* 0, ENOENT or EIO */
/* The rules a registration keeps, for one that is not added: an empty name gets its usual one.  EINVAL: *field names what is wrong. */
int rf_registration_check(struct rf_registration *entry, const char **field);
int rf_servers_id_fine(const char *id);	/* 1: 16 lower-case hexadecimal digits, as every id is */

int rf_registration_from_json(struct mj_value *object, struct rf_registration *entry);	/* 0, EINVAL or ENAMETOOLONG */
int rf_registration_to_json(const struct rf_registration *entry, struct mj_value *object);	/* 0, EINVAL or ENOMEM */

/*
 * The label under which the user's secret for a question is kept.  EINVAL: no
 * secret belongs to such a question; ENAMETOOLONG: it is not kept.
 */
int rf_registration_label(const struct rf_registration *entry, enum rf_ask_kind kind, const char *subject, char *label, size_t size);

#endif
