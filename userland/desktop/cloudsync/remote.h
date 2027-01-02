/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Remote cloud service vtable and per-thread/per-upload call descriptors.
 */

#ifndef CLOUDSYNC_REMOTE_H
#define CLOUDSYNC_REMOTE_H

#include <stddef.h>
#include <stdint.h>

struct cl_edit;
struct cl_item;
struct ol_cancel;
struct ol_http;
struct ol_outcome;
struct ol_page;
struct ol_session;

/*
 * Per-thread transport handles passed to remote service operations.
 *
 * progress is called, on the thread of the call, each time bytes of an answer
 * arrive, long before the operation returns or a sink gets them.
 */
struct cl_line {
	struct ol_session *session;
	struct ol_http *http;
	struct ol_cancel *cancel;
	void (*progress)(void *context, uint64_t done, uint64_t total);	/* NULL: not wanted; else as in struct ol_request */
	void *progress_context;
};

/*
 * Upload state, checkpoint callbacks, and stall/version guards for one file.
 */
struct cl_send {
	const char *uuid;
	int source;
	uint64_t size;
	const char *version;
	int64_t modified;
	int restart;
	int (*saved)(void *context, char **state);
	int (*save)(void *context, const char *state);
	int (*progress)(void *context, uint64_t confirmed);
	int (*last)(void *context);
	void *context;
};

/*
 * Service adapter function table implemented by each cloud provider or fake.
 *
 * content, change, and bin report OL_CONFLICT when the remote state differs
 * from seen.  Create and rename collisions report OL_CONFLICT with word
 * "exists", and missing parents report OL_REFUSED with word "gone".
 */
struct cl_remote {
	const char *name;
	unsigned names;
	char hash;
	int same_folded;
	void (*root)(void *remote, struct cl_line *line, char id[1025], struct ol_outcome *outcome);
	void (*page)(void *remote, struct cl_line *line, const char *mark, int whole, struct ol_page *page, struct ol_outcome *outcome);
	void (*item)(void *remote, struct cl_line *line, const char *id, struct cl_item *item, struct ol_outcome *outcome);
	void (*child)(void *remote, struct cl_line *line, const char *parent, const char *name, char id[1025], struct cl_item *item, struct ol_outcome *outcome);
	void (*empty)(void *remote, struct cl_line *line, const char *id, int *empty, struct ol_outcome *outcome);
	void (*read)(void *remote, struct cl_line *line, const char *id, const struct cl_item *item, uint64_t offset, uint64_t length, int (*sink)(void *context, uint64_t offset, const void *bytes, size_t length), void *context, struct ol_outcome *outcome);
	void (*make)(void *remote, struct cl_line *line, const struct cl_edit *edit, struct cl_send *send, char id[1025], struct cl_item *item, struct ol_outcome *outcome);
	void (*content)(void *remote, struct cl_line *line, const char *id, const struct cl_item *seen, struct cl_send *send, struct cl_item *item, struct ol_outcome *outcome);
	void (*change)(void *remote, struct cl_line *line, const char *id, const struct cl_item *seen, const struct cl_edit *edit, struct cl_item *item, struct ol_outcome *outcome);
	void (*bin)(void *remote, struct cl_line *line, const char *id, const struct cl_item *seen, struct ol_outcome *outcome);
	void (*space)(void *remote, struct cl_line *line, uint64_t *total, uint64_t *left, struct ol_outcome *outcome);
};

#endif
