/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Durable per-account local file store for cached remote copies and in-flight
 * local writes.
 */

#ifndef CLOUDSYNC_STORE_H
#define CLOUDSYNC_STORE_H

#include <stddef.h>
#include <stdint.h>
#include "userland/desktop/cloudsync/item.h"

#define CL_WHY_REMOVED		1U
#define CL_WHY_DISCARDED	2U

struct ol_db;
struct ol_cancel;

/*
 * Opaque per-account backing file store, safe for concurrent thread use.
 */
struct cl_store;

/*
 * Configuration and queue callbacks passed to cl_store_open.
 *
 * Queue callbacks (lock, unlock, last, add) are invoked with no internal store
 * lock held.
 */
struct cl_store_options {
	struct ol_db *db;
	const char *directory;
	const char *rescue;
	const char *boot;
	unsigned damaged;
	void (*hash)(int descriptor, uint64_t size, struct ol_cancel *cancel, char version[513], char sha256[65], int *error);
	int64_t (*now)(void);
	void (*lock)(void *context);
	void (*unlock)(void *context);
	int (*last)(void *context, const char *object, const struct cl_write *write, const char *sha256, int *waiting, int *there);
	int (*add)(void *context, const char *object, const struct cl_edit *edit, const char *base, const char *uuid, uint64_t size, const char *sha256);
	void *context;
};

/*
 * Outcome reported by cl_store_finish after settling an edited backing file.
 */
struct cl_store_result {
	char object[1025];
	int unchanged;
	int made;
};

int cl_store_open(const struct cl_store_options *options, struct cl_store **store);
void cl_store_close(struct cl_store *store);
uint32_t cl_store_start(const struct cl_store *store);

int cl_store_copy(struct cl_store *store, const char *object, struct cl_copy *copy);
int cl_store_new_copy(struct cl_store *store, const char *object, const char *version, uint64_t size, int *descriptor, struct cl_copy *copy);
int cl_store_open_copy(struct cl_store *store, const char *object, const struct cl_copy *copy, int *descriptor, int *shared);
int cl_store_filled(struct cl_store *store, const char *object, uint64_t file, const struct cl_ranges *ranges, const char *sha256);
int cl_store_forget(struct cl_store *store, const char *object, uint64_t file);
int cl_store_let_go(struct cl_store *store, uint64_t file);
void cl_store_hold(struct cl_store *store, uint64_t file, int held);

int cl_store_create(struct cl_store *store, const char *object, const char *parent, const char *name, int *descriptor, struct cl_write *write);
int cl_store_modify(struct cl_store *store, const struct cl_write *as, struct cl_write *write);
int cl_store_truncate(struct cl_store *store, const struct cl_write *as, int *descriptor, struct cl_write *write);
int cl_store_write(struct cl_store *store, uint64_t file, struct cl_write *write);
int cl_store_write_of(struct cl_store *store, const char *object, struct cl_write *write);
int cl_store_open_write(struct cl_store *store, uint64_t file, int *descriptor, int *shared);
int cl_store_write_changed(struct cl_store *store, const struct cl_write *write);
int cl_store_finish(struct cl_store *store, uint64_t file, int unused, struct ol_cancel *cancel, struct cl_store_result *result);
int cl_store_drop(struct cl_store *store, uint64_t file, unsigned why);
int cl_store_became(struct cl_store *store, const char *from, const char *to, const char *version);
int cl_store_forked(struct cl_store *store, const char *object, const char *fresh, const char *parent, const char *name);

int cl_store_recover(struct cl_store *store, int (*restored)(void *context, const struct cl_write *write, char fresh[64], char name[256]), void *context);
int cl_store_unfinished(struct cl_store *store, uint64_t *file);
int cl_store_strays(struct cl_store *store, size_t *at, uint64_t *file, uint64_t *size);
int cl_store_open_stray(struct cl_store *store, uint64_t file, int *descriptor);
int cl_store_rescue(struct cl_store *store, struct ol_cancel *cancel, unsigned *moved);
int cl_store_make_room(struct cl_store *store, uint64_t bytes, uint64_t *freed);
int cl_store_room(struct cl_store *store, uint64_t *bytes);	/* what a download may take: free and unused copies above what stays free; 0 when short */

#endif
