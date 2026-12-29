/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Account removal marks (forget.json / stay.json), startup purge/recovery,
 * and durable non-symlink directory deletion for online sync daemons
 * (libonline NET).
 */

#ifndef LIBONLINE_LEAVE_H
#define LIBONLINE_LEAVE_H

#include <stddef.h>
#include <stdint.h>

struct ol_queue;

/*
 * Outcome actions returned by ol_leave_decide_and_purge.
 */
#define OL_LEAVE_NONE			0U
#define OL_LEAVE_PURGED			1U
#define OL_LEAVE_RETURNED_SYNC		2U
#define OL_LEAVE_RETURNED_MISSING	3U
#define OL_LEAVE_PURGE_STUCK		4U
#define OL_LEAVE_RETRY_LATER		5U

/*
 * Persisted user removal authorization written to <id>/forget.json.
 */
struct ol_leave_forget_mark {
	int use;
	uint64_t through;
	char stay[65];
	int64_t time_s;
};

/*
 * Inputs and callbacks for ol_leave_decide_and_purge.
 */
struct ol_leave_request {
	const char *kind_dir;
	const char *acct_id;
	const char *acct_dir;
	int db_ready;
	struct ol_queue **queue_ref;
	int list_known;
	int in_list_for_use;
	int in_list_any_use;
	int client_connected;
	int64_t now_ms;
	int64_t grace_ms;
	int64_t ebusy_first_ms;
	int64_t ebusy_next_ms;
	int64_t enospc_retry_ms;
	int (*end_cb)(void *context);
	int (*forget_cb)(void *context);
	void (*close_store_cb)(void *context);
	int (*reopen_store_cb)(void *context);
	void *cb_context;
	int *has_forget;
	int64_t *grace_since_mono;
	int64_t *retry_mono;
	int *ebusy_seen;
};

int ol_leave_read_stay(const char *acct_dir, char *token, size_t room, int *present);
int ol_leave_write_forget(const char *acct_dir, const struct ol_leave_forget_mark *mark);
int ol_leave_read_forget(const char *acct_dir, struct ol_leave_forget_mark *mark, int *present);
int ol_leave_remove_forget(const char *acct_dir);
int ol_leave_has_held_entries(const char *kind_dir);
int ol_leave_startup_cleanup(const char *kind_dir);
unsigned ol_leave_decide_and_purge(const struct ol_leave_request *req);

#endif
