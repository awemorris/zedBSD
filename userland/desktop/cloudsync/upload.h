/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Where an interrupted resumable upload stands, kept through the engine's
 * saved and save callbacks (remote.h), for any service that uploads a large
 * file through a session URL of its own.
 *
 * The state names what the session was opened for: the target and the version
 * it was opened against, and the local bytes.  A state made for anything else
 * is not used, so bytes of two different uploads are never joined.  The session
 * URL grants writing by itself: it is kept only in the state, and it is removed
 * from any text shown to the user.
 */

#ifndef CLOUDSYNC_UPLOAD_H
#define CLOUDSYNC_UPLOAD_H

#include <stddef.h>
#include <stdint.h>

struct cl_send;
struct ol_outcome;

/*
 * One open upload session as it is kept across runs.
 */
struct cl_upload {
	char *url;		/* a secret */
	int64_t until;		/* seconds since the epoch; 0: none was named */
};

int cl_upload_identity(const struct cl_send *send, const char *const *parts, size_t count, char **identity);
int cl_upload_load(const struct cl_send *send, const char *identity, struct cl_upload *upload);
int cl_upload_save(const struct cl_send *send, const char *identity, const struct cl_upload *upload, uint64_t at);
void cl_upload_forget(const struct cl_send *send);
void cl_upload_clear(struct cl_upload *upload);
void cl_upload_hide(const char *url, struct ol_outcome *outcome);

#endif
