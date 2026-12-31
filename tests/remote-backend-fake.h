/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A backend of Remote Files that keeps its server in memory, for tests.  Each
 * host name is one server whose files stay when a connection closes.  A plan
 * makes the server slow, fail, cut the connection or be read only, and other
 * calls change files as another client would.
 *
 * rf_fake_reset and rf_fake_set are made while no connection of the host is in
 * a call; rf_fake_reset also while none is open.
 */

#ifndef TESTS_REMOTE_BACKEND_FAKE_H
#define TESTS_REMOTE_BACKEND_FAKE_H

#include <stddef.h>
#include <stdint.h>

#include "userland/desktop/remotefiles/backend.h"

/* How one fake server behaves. */
struct rf_fake_plan {
	unsigned can;				/* RF_CAN_* it claims */
	unsigned long grain_ns;			/* what its times are rounded down to */
	int delay_ms;				/* before every answer; ends early as rf_call_ended says */
	const char *operation;			/* "write", "rename", ...; NULL: any */
	unsigned after;				/* how many matching calls pass first */
	int error;				/* answered instead of doing it, for every matching call; 0: none */
	int cut;				/* once: 1 the connection ends before it is done, 2 after (unsure) */
	int read_only;
	uint64_t room;				/* bytes left on the server; UINT64_MAX: endless */
	unsigned hide;				/* RF_INFO_* the server does not tell */
	int partial;				/* a write without room for all of it writes what fits, then says ENOSPC */
	uint64_t request;			/* a write cut after it (cut 2) goes as requests of this many bytes; 0: the whole write is done */
	uint64_t requests;			/* of which the server does only these, bit n the nth; a gap before one done is zeros */
};

extern const struct rf_backend rf_fake_backend;	/* target->host names the store, which survives close and open */

void rf_fake_reset(const char *host);		/* an empty server with the plain plan */
void rf_fake_plain(struct rf_fake_plan *plan);	/* the plain plan: everything it can do, no trouble */
void rf_fake_set(const char *host, const struct rf_fake_plan *plan);
int rf_fake_put(const char *host, const char *path, const void *bytes, size_t size, unsigned mode, int64_t modified_s);	/* somebody else's change */
int rf_fake_link(const char *host, const char *path, const char *target);
int rf_fake_take(const char *host, const char *path);
int rf_fake_get(const char *host, const char *path, void **bytes, size_t *size);	/* the caller frees *bytes */
unsigned rf_fake_calls(const char *host, const char *operation);
void rf_fake_cut(const char *host);		/* ends every open connection */
void rf_fake_stall(const char *host, int on);	/* the server answers nothing while on */

#endif
