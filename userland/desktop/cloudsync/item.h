/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Serialized metadata records stored for cloud items, local cached copies,
 * active local writes, and queued change patches.
 */

#ifndef CLOUDSYNC_ITEM_H
#define CLOUDSYNC_ITEM_H

#include <stddef.h>
#include <stdint.h>
#include "userland/desktop/cloudsync/ranges.h"

#define CL_ID_MAX	1024U
#define CL_NAME_MAX	1024U
#define CL_URL_MAX	8192U
#define CL_VERSION_MAX	512U
#define CL_ETAG_MAX	512U
#define CL_SENT_MAX	8U

/*
 * Object kind reported by the remote cloud service.
 */
enum cl_kind {
	CL_FOLDER = 0,
	CL_FILE,
	CL_DOCUMENT,
	CL_SHORTCUT
};	/* document: only its URL can be had; shortcut: points outside the tree */

/*
 * Queued change operation kind.
 */
enum cl_op {
	CL_MAKE = 1,
	CL_CONTENT,
	CL_MOVE,
	CL_REMOVE
};

/*
 * Remote metadata snapshot for one item in the cloud tree.
 */
struct cl_item {
	char *parent;
	char *name;
	char *version;
	char *ours;
	char *etag;
	char *url;
	unsigned kind;
	uint64_t size;
	int64_t modified;
	int64_t created;
	int read_only;
	int unsafe;
};	/* unsafe: the service does not hand over the bytes */

/*
 * Local backing file state and verified hash for a cached remote item.
 */
struct cl_copy {
	uint64_t file;
	uint64_t size;
	char *version;
	char sha256[65];
	struct cl_ranges ranges;
};	/* sha256 "": not known: parts are missing, or the whole was never checked */

/*
 * Active local edit record keyed by backing file number until settled.
 */
struct cl_write {
	uint64_t file;		/* 1 to UINT64_MAX */
	char *object;		/* an item's id or "new-<uuid>" */
	char boot[33];		/* which run of the machine */
	char *base;		/* the version it began from; "": a new thing at the service */
	char base_sha256[65];	/* of the bytes it began with; "": there were none, or not known */
	char *parent;
	char *name;		/* always there. base "": where it is. Else what to go by when the service has the thing no more */
	char *replaces;
	char *replaces_version;	/* the thing whose name it takes over when it is settled; "": none */
	int64_t modified;	/* -1: go by the file */
	int64_t since;
};	/* one file in edit/ that a program writes, or that is not settled yet; found by the number of the file */

/*
 * Outcome that an earlier uncertain upload attempt may have left at the service.
 */
struct cl_sent {
	char *parent;
	char *name;
	char *version;
};	/* what an earlier try may have left at the service; parent and name NULL but for a thing that was being made */

/*
 * Pending change patch queued for upload to the cloud service.
 */
struct cl_edit {
	unsigned op;
	int folder;
	char *parent;
	char *name;
	char *version;
	char *replaces;
	char *replaces_version;
	int64_t modified;
	int tree;
	int early;			/* may be joined to an earlier change: nothing added since stands in its way */
	struct cl_sent sent[CL_SENT_MAX];
	unsigned sent_count;		/* oldest first */
};	/* a change's patch; what does not change is NULL, modified -1 */

int cl_item_store(const struct cl_item *item, char **text, size_t *length);
int cl_item_read(const void *bytes, size_t length, struct cl_item *item);
void cl_item_clear(struct cl_item *item);
int cl_item_same(const struct cl_item *item, const char *version);	/* version or ours; 1 does not say that the bytes are the same */

int cl_copy_store(const struct cl_copy *copy, char **text, size_t *length);
int cl_copy_read(const void *bytes, size_t length, struct cl_copy *copy);
void cl_copy_clear(struct cl_copy *copy);

int cl_write_store(const struct cl_write *write, char **text, size_t *length);
int cl_write_read(const void *bytes, size_t length, struct cl_write *write);
void cl_write_clear(struct cl_write *write);

int cl_edit_store(const struct cl_edit *edit, char **text, size_t *length);
int cl_edit_read(const void *bytes, size_t length, struct cl_edit *edit);
void cl_edit_clear(struct cl_edit *edit);

#endif
