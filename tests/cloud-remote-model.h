/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Configurable in-memory fake cloud service implementing cl_remote for
 * host testing of cloudsync components.
 */

#ifndef TESTS_CLOUD_REMOTE_MODEL_H
#define TESTS_CLOUD_REMOTE_MODEL_H

#include <pthread.h>
#include <stddef.h>
#include <stdint.h>

#include "userland/desktop/cloudsync/item.h"
#include "userland/desktop/cloudsync/remote.h"

#define CL_MODEL_MAX_ITEMS	1024U
#define CL_MODEL_MAX_EVENTS	4096U
#define CL_MODEL_MAX_HISTORY	16U

/*
 * One historical content version recorded for an item.
 */
struct cl_model_history {
	char version[80];
	uint8_t *bytes;
	size_t len;
	int64_t modified;
};

/*
 * One item stored in the fake remote service.
 */
struct cl_model_item {
	int used;
	char id[128];
	char parent[128];
	char name[256];
	unsigned kind;
	uint8_t *bytes;
	size_t len;
	char version[80];
	char etag[65];
	int64_t modified;
	int64_t created;
	int read_only;
	int unsafe;
	char url[512];		/* for a document or a shortcut; "": none */
	int trashed;
	struct cl_model_history *history;
	size_t history_count;
	size_t history_cap;
};

/*
 * One delta event appended on every remote mutation for paginated delta sync.
 */
struct cl_model_event {
	char id[128];
	int gone;
};

/*
 * Fault modes applied per operation or globally by the fake service.
 */
enum cl_model_fault_kind {
	CL_MODEL_FAULT_NONE = 0,
	CL_MODEL_FAULT_CUT_AFTER,
	CL_MODEL_FAULT_CUT_BEFORE,
	CL_MODEL_FAULT_CUT_MID,
	CL_MODEL_FAULT_OUTCOME,
	CL_MODEL_FAULT_WRONG_BYTE	/* read: the byte at file offset cut_mid_bytes comes with a bit turned */
};

/*
 * One queued or sticky fault rule matched against incoming remote calls.
 */
struct cl_model_fault {
	int active;
	int op_filter;			/* 0: any, 1: make, 2: content, 3: change, 4: bin, 5: page, 6: item, 7: child, 8: read */
	char target_name[256];		/* "": any */
	enum cl_model_fault_kind kind;
	unsigned outcome_kind;
	int status;
	char word[65];
	uint64_t cut_mid_bytes;
	int sticky;			/* 0: one-shot, 1: repeats */
	int64_t advance_mono_ms;
	int delay_ms;			/* read: waits so long before the first byte; a cancel ends the wait */
	int64_t trickle_ms;		/* read: the bytes take so long on the clock, some every 30 s, before the sink gets them */
};

/*
 * Complete fake cloud service state shared by one or more cl_account instances.
 */
struct cl_model {
	pthread_mutex_t lock;
	struct cl_remote vtable;

	char root_id[128];
	char hash_mode;			/* 'q', 's', or 'e' */
	unsigned names_rules;
	int same_folded;
	int allow_same_name;
	size_t page_size;
	int rewrite_bytes;
	uint64_t quota_total;
	uint64_t quota_used;
	int io_delay_ms;
	int64_t (*now_wall)(void);
	void (*advance_clock)(int64_t delta_ms);

	struct cl_model_item *items;
	size_t item_count;
	size_t item_cap;
	uint64_t next_id;
	uint64_t next_ver;

	struct cl_model_event *events;
	size_t event_count;
	size_t event_cap;
	uint64_t mark_epoch;

	struct cl_model_fault faults[32];
	size_t fault_count;

	int active_calls;
	int max_concurrent_calls;
	unsigned make_count;
	unsigned content_count;
	unsigned change_count;
	unsigned bin_count;
	unsigned page_count;
	unsigned cut_mid_hits;
	unsigned read_count;		/* calls of read, whatever came of them */
	uint64_t read_length;		/* what the last of them asked for */
	int read_gate;			/* 1: a read waits before its first byte for a pass or a cancel */
	unsigned read_passes;		/* how many of the held reads may go on */

	int bump_before_last;
	char bump_target_id[128];
};

void cl_model_init(struct cl_model *m, char hash_mode, int same_folded, int allow_same_name, unsigned names_rules);
void cl_model_destroy(struct cl_model *m);
void cl_model_add_fault(struct cl_model *m, const struct cl_model_fault *f);
void cl_model_clear_faults(struct cl_model *m);

int cl_model_put_file(struct cl_model *m, const char *parent, const char *name, const void *bytes, size_t len, int64_t modified, char id_out[128]);
int cl_model_mkdir(struct cl_model *m, const char *parent, const char *name, char id_out[128]);
int cl_model_update_file(struct cl_model *m, const char *id, const void *bytes, size_t len, int64_t modified);
int cl_model_move(struct cl_model *m, const char *id, const char *new_parent, const char *new_name);
int cl_model_trash(struct cl_model *m, const char *id);
int cl_model_set_kind(struct cl_model *m, const char *id, unsigned kind, const char *url, int read_only);
int cl_model_restore(struct cl_model *m, const char *id);
void cl_model_invalidate_marks(struct cl_model *m);

int cl_model_find_live(struct cl_model *m, const char *parent, const char *name, struct cl_model_item *out);
size_t cl_model_count_live(struct cl_model *m, const char *parent, const char *name);
int cl_model_get_item(struct cl_model *m, const char *id, struct cl_model_item *out);
int cl_model_has_bytes(struct cl_model *m, const void *bytes, size_t len);

#endif
