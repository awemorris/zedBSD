/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Account removal marks (forget.json / stay.json), startup purge/recovery,
 * and durable non-symlink directory deletion for online sync daemons
 * (leave.h).
 */

#include "userland/desktop/libonline/leave.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/queue.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

/* Maximum JSON file size accepted for stay.json and forget.json. */
#define LEAVE_JSON_MAX		4096U

#ifdef OL_LEAVE_TEST_HOOKS
extern void ol_leave_test_stop_hook(const char *tag);
#define LEAVE_STOP(tag)		ol_leave_test_stop_hook(tag)
#else
#define LEAVE_STOP(tag)		((void)0)
#endif

static int leave_fsync_fd(int fd);
static int leave_fsync_path(const char *path);
static int leave_read_bounded_file(const char *dir_path, const char *file_name, char **buf_out, size_t *len_out, int *not_found);
static int leave_write_atomic(const char *dir_path, const char *file_name, const char *bytes, size_t len);
static int leave_gen_hex16(char out[17]);
static int leave_dir_has_json(const char *dir_path, int *has_json);
static int leave_remove_tree_fd(int parent_fd, const char *name, dev_t root_dev, int defer_account_json);
static int leave_collect_name(char ***list, size_t *count, size_t *cap, const char *name);
static void leave_free_names(char **list, size_t count);

/*
 * Reads <acct_dir>/stay.json from disk without following symlinks.
 *
 * Sets *present to 0 and token[0] to '\0' when absent (ENOENT) and returns 0.
 * Returns a non-zero errno if stay.json exists but cannot be read or parsed.
 */
int
ol_leave_read_stay(
	const char *acct_dir,
	char *token,
	size_t room,
	int *present)
{
	char *buf;
	size_t len;
	int not_found;
	struct mj_value *root;
	const char *tok_txt;
	size_t tlen;
	int error;

	/* Validates arguments before reading disk state. */
	if (acct_dir == NULL || token == NULL || room == 0U || present == NULL)
		return EINVAL;
	token[0] = '\0';
	*present = 0;

	/* Reads stay.json boundedly without following symlinks. */
	buf = NULL;
	len = 0U;
	not_found = 0;
	error = leave_read_bounded_file(acct_dir, "stay.json", &buf, &len, &not_found);
	if (not_found != 0)
		return 0;
	if (error != 0)
		return error;

	/* Parses JSON and validates the string token field. */
	root = NULL;
	error = ol_json_parse(buf, len, &root);
	free(buf);
	if (error != 0)
		return error;

	tok_txt = ol_json_text(root, "token");
	if (tok_txt == NULL) {
		mj_free(root);
		return EINVAL;
	}
	tlen = strlen(tok_txt);
	if (tlen >= room) {
		mj_free(root);
		return ENAMETOOLONG;
	}
	memcpy(token, tok_txt, tlen + 1U);
	*present = 1;
	mj_free(root);

	/* Succeeded: stay.json token loaded from disk. */
	return 0;
}

/*
 * Persists forget.json atomically inside acct_dir with fsync on file and directory.
 */
int
ol_leave_write_forget(
	const char *acct_dir,
	const struct ol_leave_forget_mark *mark)
{
	struct mj_value *root;
	char *text;
	size_t len;
	int error;

	/* Validates arguments and removal mark bounds. */
	if (acct_dir == NULL || mark == NULL || (mark->use != 0 && mark->use != 1))
		return EINVAL;

	/* Serializes the forget.json fields through ol_json_*. */
	root = mj_new(MJ_OBJECT);
	if (root == NULL)
		return ENOMEM;
	error = ol_json_set_integer(root, "use", (int64_t)mark->use);
	if (error == 0)
		error = ol_json_set_integer(root, "through", (int64_t)mark->through);
	if (error == 0)
		error = ol_json_set_text(root, "stay", mark->stay);
	if (error == 0)
		error = ol_json_set_integer(root, "time", mark->time_s);
	if (error != 0) {
		mj_free(root);
		return error;
	}

	text = NULL;
	len = 0U;
	error = ol_json_write(root, &text, &len);
	mj_free(root);
	if (error != 0)
		return error;

	/* Writes .forget.json.tmp -> fsync -> rename -> directory fsync. */
	error = leave_write_atomic(acct_dir, "forget.json", text, len);
	free(text);
	if (error != 0)
		return error;

	/* Succeeded: forget.json is durable on disk. */
	return 0;
}

/*
 * Reads <acct_dir>/forget.json from disk without following symlinks.
 *
 * Sets *present to 0 and returns 0 when absent.  Returns a non-zero errno when
 * present but unreadable or malformed.
 */
int
ol_leave_read_forget(
	const char *acct_dir,
	struct ol_leave_forget_mark *mark,
	int *present)
{
	char *buf;
	size_t len;
	int not_found;
	struct mj_value *root;
	int64_t use_val;
	int64_t through_val;
	int64_t time_val;
	const char *stay_txt;
	size_t slen;
	int error;

	/* Validates outputs before touching the filesystem. */
	if (acct_dir == NULL || mark == NULL || present == NULL)
		return EINVAL;
	memset(mark, 0, sizeof(*mark));
	*present = 0;

	/* Reads forget.json boundedly without following symlinks. */
	buf = NULL;
	len = 0U;
	not_found = 0;
	error = leave_read_bounded_file(acct_dir, "forget.json", &buf, &len, &not_found);
	if (not_found != 0)
		return 0;
	if (error != 0)
		return error;

	/* Parses and validates all mandatory mark fields. */
	root = NULL;
	error = ol_json_parse(buf, len, &root);
	free(buf);
	if (error != 0)
		return error;

	use_val = -1;
	through_val = -1;
	time_val = 0;
	stay_txt = ol_json_text(root, "stay");
	if (ol_json_integer(root, "use", &use_val) != 0 ||
	    (use_val != 0 && use_val != 1) ||
	    ol_json_integer(root, "through", &through_val) != 0 ||
	    through_val < 0 ||
	    stay_txt == NULL ||
	    ol_json_integer(root, "time", &time_val) != 0) {
		mj_free(root);
		return EINVAL;
	}

	slen = strlen(stay_txt);
	if (slen >= sizeof(mark->stay)) {
		mj_free(root);
		return ENAMETOOLONG;
	}

	mark->use = (int)use_val;
	mark->through = (uint64_t)through_val;
	memcpy(mark->stay, stay_txt, slen + 1U);
	mark->time_s = time_val;
	*present = 1;
	mj_free(root);

	/* Succeeded: forget.json parsed cleanly from disk. */
	return 0;
}

/*
 * Unlinks <acct_dir>/forget.json (ignoring ENOENT) and flushes acct_dir.
 */
int
ol_leave_remove_forget(
	const char *acct_dir)
{
	char path[PATH_MAX];
	int error;

	/* Validates the account directory path. */
	if (acct_dir == NULL || acct_dir[0] == '\0')
		return EINVAL;
	if (snprintf(path, sizeof(path), "%s/forget.json", acct_dir) >= (int)sizeof(path))
		return ENAMETOOLONG;

	/* Removes forget.json and flushes the parent directory entry. */
	if (unlink(path) != 0 && errno != ENOENT)
		return errno;

	error = leave_fsync_path(acct_dir);
	if (error != 0)
		return error;

	/* Succeeded: removal mark is absent from disk. */
	return 0;
}

/*
 * Reports whether kind_dir still holds any account directory, purge-* or
 * gone-* directory requiring <kind>/held to remain on disk.
 */
int
ol_leave_has_held_entries(
	const char *kind_dir)
{
	DIR *dp;
	struct dirent *de;
	int found;

	/* Treats unreadable directories conservatively as empty. */
	if (kind_dir == NULL || kind_dir[0] == '\0')
		return 0;
	dp = opendir(kind_dir);
	if (dp == NULL)
		return 0;

	/* Checks for purge-*, gone-* or account.json-bearing subdirectories. */
	found = 0;
	while ((de = readdir(dp)) != NULL) {
		struct stat st;
		char acct_json[PATH_MAX * 2];

		if (de->d_name[0] == '.')
			continue;
		if (fstatat(dirfd(dp), de->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISDIR(st.st_mode))
			continue;
		if (strncmp(de->d_name, "purge-", 6) == 0 || strncmp(de->d_name, "gone-", 5) == 0) {
			found = 1;
			break;
		}
		if (strncmp(de->d_name, "tmp-", 4) == 0)
			continue;
		if (snprintf(acct_json, sizeof(acct_json), "%s/%s/account.json", kind_dir, de->d_name) < (int)sizeof(acct_json) &&
		    lstat(acct_json, &st) == 0) {
			found = 1;
			break;
		}
	}

	(void)closedir(dp);
	return found;
}

/*
 * Finishes deleting leftover gone-* trees and restores interrupted purge-*
 * directories to <id>/ before account scanning or list reconciliation begins.
 */
int
ol_leave_startup_cleanup(
	const char *kind_dir)
{
	int kind_fd;
	struct stat kind_st;
	DIR *dp;
	struct dirent *de;
	char **gone_list;
	size_t gone_count;
	size_t gone_cap;
	char **purge_list;
	size_t purge_count;
	size_t purge_cap;
	size_t i;
	int dirty;
	int error;

	/* Opens kind_dir safely without following symlinks on startup. */
	if (kind_dir == NULL || kind_dir[0] == '\0')
		return EINVAL;
	kind_fd = open(kind_dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (kind_fd < 0)
		return errno == ENOENT ? 0 : errno;
	if (fstat(kind_fd, &kind_st) != 0) {
		error = errno;
		(void)close(kind_fd);
		return error;
	}

	dp = fdopendir(kind_fd);
	if (dp == NULL) {
		error = errno;
		(void)close(kind_fd);
		return error;
	}

	/* Collects gone-* and purge-* entries before mutating directory contents. */
	gone_list = NULL;
	gone_count = 0U;
	gone_cap = 0U;
	purge_list = NULL;
	purge_count = 0U;
	purge_cap = 0U;
	while ((de = readdir(dp)) != NULL) {
		struct stat est;

		if (de->d_name[0] == '.')
			continue;
		if (fstatat(dirfd(dp), de->d_name, &est, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISDIR(est.st_mode))
			continue;
		if (strncmp(de->d_name, "gone-", 5) == 0) {
			if (leave_collect_name(&gone_list, &gone_count, &gone_cap, de->d_name) != 0)
				break;
		} else if (strncmp(de->d_name, "purge-", 6) == 0) {
			if (leave_collect_name(&purge_list, &purge_count, &purge_cap, de->d_name) != 0)
				break;
		}
	}

	dirty = 0;

	/* Unconditionally continues deleting committed gone-* trees. */
	for (i = 0U; i < gone_count; i++) {
		int rm_err;

		rm_err = leave_remove_tree_fd(dirfd(dp), gone_list[i], kind_st.st_dev, 1);
		if (rm_err != 0)
			syslog(LOG_ERR, "leave: deferred cleanup of gone directory: errno=%d", rm_err);
		else
			dirty = 1;
	}

	/* Restores interrupted purge-<id> directories to <id> for full condition re-evaluation. */
	for (i = 0U; i < purge_count; i++) {
		const char *orig_id;
		struct stat est;

		orig_id = purge_list[i] + 6;
		if (orig_id[0] == '\0' || strchr(orig_id, '/') != NULL)
			continue;
		if (fstatat(dirfd(dp), orig_id, &est, AT_SYMLINK_NOFOLLOW) == 0 || errno != ENOENT) {
			syslog(LOG_ERR, "leave: destination already exists for pending purge recovery");
			continue;
		}
		if (renameat(dirfd(dp), purge_list[i], dirfd(dp), orig_id) != 0) {
			syslog(LOG_ERR, "leave: failed to restore pending purge directory: errno=%d", errno);
			continue;
		}
		dirty = 1;
	}

	if (dirty != 0)
		(void)leave_fsync_fd(dirfd(dp));

	leave_free_names(gone_list, gone_count);
	leave_free_names(purge_list, purge_count);
	(void)closedir(dp);

	/* Succeeded: startup purge recovery pass finished. */
	return 0;
}

/*
 * Evaluates the account removal rules (conditions 1..4) and executes the
 * two-phase purge sequence (purge-<id> -> re-verify -> gone-<id>-<rand> -> delete)
 * only when every condition holds on freshly re-read disk state.
 */
unsigned
ol_leave_decide_and_purge(
	const struct ol_leave_request *req)
{
	struct ol_leave_forget_mark mark;
	int forget_present;
	int read_err;
	int cond2;
	char stay_disk[65];
	int stay_present;
	int stay_err;
	int cond1_token;
	int beyond;
	int beyond_err;
	int hold_err;
	int end_err;
	int kind_rc;
	char purge_name[128];
	char purge_dir[PATH_MAX];
	char purge_inc[PATH_MAX];
	char hex16[17];
	char gone_name[128];
	char stay_after[65];
	int stay_after_present;
	int stay_after_err;
	int has_inc_json;
	int kind_fd;
	struct stat kind_st;
	int rm_err;

	/* Validates input parameters. */
	if (req == NULL || req->kind_dir == NULL || req->acct_id == NULL || req->acct_dir == NULL ||
	    req->has_forget == NULL || req->grace_since_mono == NULL ||
	    req->retry_mono == NULL || req->ebusy_seen == NULL) {
		return OL_LEAVE_NONE;
	}

	/* Reads forget.json; corrupted marks behave as absent without deleting data. */
	forget_present = 0;
	read_err = ol_leave_read_forget(req->acct_dir, &mark, &forget_present);
	if (read_err != 0 || forget_present == 0) {
		*req->has_forget = 0;
		return OL_LEAVE_NONE;
	}
	*req->has_forget = 1;

	/* Never deletes while the database could not be opened (ENOTSUP/ENOSPC/EIO). */
	if (req->db_ready == 0 || req->queue_ref == NULL || *req->queue_ref == NULL)
		return OL_LEAVE_RETRY_LATER;

	/* Condition 2: requires a known account snapshot where account/use is absent. */
	if (req->list_known == 0)
		return OL_LEAVE_RETRY_LATER;
	cond2 = (mark.use == 0) ? (req->in_list_any_use == 0) : (req->in_list_for_use == 0);

	/* Re-reads both forget.json and stay.json from disk AFTER checking the list. */
	forget_present = 0;
	read_err = ol_leave_read_forget(req->acct_dir, &mark, &forget_present);
	if (read_err != 0 || forget_present == 0) {
		*req->has_forget = 0;
		return OL_LEAVE_NONE;
	}
	stay_present = 0;
	stay_disk[0] = '\0';
	stay_err = ol_leave_read_stay(req->acct_dir, stay_disk, sizeof(stay_disk), &stay_present);
	cond1_token = (stay_err == 0 && strcmp(mark.stay, stay_disk) == 0) ? 1 : 0;

	/* When the account/use is still present, waits for client or 60s then self-cancels via returned. */
	if (cond2 == 0) {
		if (req->client_connected != 0) {
			*req->grace_since_mono = 0;
			return OL_LEAVE_RETRY_LATER;
		}
		if (*req->grace_since_mono == 0)
			*req->grace_since_mono = req->now_ms;
		if (req->now_ms - *req->grace_since_mono < req->grace_ms)
			return OL_LEAVE_RETRY_LATER;

		hold_err = ol_queue_hold(*req->queue_ref, "returned");
		if (hold_err != 0) {
			*req->retry_mono = req->now_ms + req->enospc_retry_ms;
			return OL_LEAVE_RETRY_LATER;
		}
		LEAVE_STOP("after_hold_returned");
		(void)ol_leave_remove_forget(req->acct_dir);
		*req->has_forget = 0;
		*req->grace_since_mono = 0;
		*req->retry_mono = 0;
		*req->ebusy_seen = 0;
		return OL_LEAVE_RETURNED_SYNC;
	}

	/* Condition 3: checks for changes beyond through (taking incoming/ first). */
	beyond = 1;
	beyond_err = ol_queue_beyond(*req->queue_ref, mark.through, &beyond);
	if (cond1_token == 0 || beyond_err != 0 || beyond != 0) {
		hold_err = ol_queue_hold(*req->queue_ref, "returned");
		if (hold_err != 0) {
			*req->retry_mono = req->now_ms + req->enospc_retry_ms;
			return OL_LEAVE_RETRY_LATER;
		}
		(void)ol_leave_remove_forget(req->acct_dir);
		*req->has_forget = 0;
		*req->grace_since_mono = 0;
		*req->retry_mono = 0;
		*req->ebusy_seen = 0;
		return OL_LEAVE_RETURNED_MISSING;
	}

	/* Conditions 1, 2 and 3 hold: ends kind (unmounting if hold kind) before checking condition 4. */
	if (req->end_cb != NULL) {
		end_err = req->end_cb(req->cb_context);
		if (end_err != 0) {
			*req->retry_mono = req->now_ms + req->enospc_retry_ms;
			return OL_LEAVE_RETRY_LATER;
		}
	}

	/* Condition 4: asks kind->forget whether out-of-queue state or open handles remain. */
	kind_rc = 0;
	if (req->forget_cb != NULL)
		kind_rc = req->forget_cb(req->cb_context);
	if (kind_rc == EBUSY) {
		*req->retry_mono = req->now_ms + (*req->ebusy_seen != 0 ? req->ebusy_next_ms : req->ebusy_first_ms);
		*req->ebusy_seen = 1;
		return OL_LEAVE_RETRY_LATER;
	}
	if (kind_rc != 0) {
		hold_err = ol_queue_hold(*req->queue_ref, "returned");
		if (hold_err != 0) {
			*req->retry_mono = req->now_ms + req->enospc_retry_ms;
			return OL_LEAVE_RETRY_LATER;
		}
		(void)ol_leave_remove_forget(req->acct_dir);
		*req->has_forget = 0;
		*req->grace_since_mono = 0;
		*req->retry_mono = 0;
		*req->ebusy_seen = 0;
		return OL_LEAVE_RETURNED_MISSING;
	}

	/* Step 1: closes DB and queue handles, then renames <id>/ to purge-<id>/ and flushes parent. */
	LEAVE_STOP("before_purge_rename");
	if (req->close_store_cb != NULL)
		req->close_store_cb(req->cb_context);

	if (snprintf(purge_name, sizeof(purge_name), "purge-%s", req->acct_id) >= (int)sizeof(purge_name) ||
	    snprintf(purge_dir, sizeof(purge_dir), "%s/%s", req->kind_dir, purge_name) >= (int)sizeof(purge_dir) ||
	    snprintf(purge_inc, sizeof(purge_inc), "%s/incoming", purge_dir) >= (int)sizeof(purge_inc)) {
		if (req->reopen_store_cb != NULL)
			(void)req->reopen_store_cb(req->cb_context);
		return OL_LEAVE_RETRY_LATER;
	}

	if (rename(req->acct_dir, purge_dir) != 0) {
		if (req->reopen_store_cb != NULL)
			(void)req->reopen_store_cb(req->cb_context);
		*req->retry_mono = req->now_ms + req->enospc_retry_ms;
		return OL_LEAVE_RETRY_LATER;
	}
	(void)leave_fsync_path(req->kind_dir);
	LEAVE_STOP("after_purge_rename");

	/* Step 2: re-checks incoming JSON files and stay.json inside purge-<id>/ before committing. */
	has_inc_json = 0;
	if (leave_dir_has_json(purge_inc, &has_inc_json) != 0)
		has_inc_json = 1;
	stay_after_present = 0;
	stay_after[0] = '\0';
	stay_after_err = ol_leave_read_stay(purge_dir, stay_after, sizeof(stay_after), &stay_after_present);
	if (has_inc_json != 0 || stay_after_err != 0 || strcmp(mark.stay, stay_after) != 0) {
		if (rename(purge_dir, req->acct_dir) != 0) {
			syslog(LOG_ERR, "leave: failed to rename purge directory back: errno=%d", errno);
			return OL_LEAVE_PURGE_STUCK;
		}
		(void)leave_fsync_path(req->kind_dir);
		if (req->reopen_store_cb != NULL && req->reopen_store_cb(req->cb_context) != 0) {
			*req->retry_mono = req->now_ms + req->enospc_retry_ms;
			return OL_LEAVE_RETRY_LATER;
		}
		if (*req->queue_ref == NULL) {
			*req->retry_mono = req->now_ms + req->enospc_retry_ms;
			return OL_LEAVE_RETRY_LATER;
		}
		hold_err = ol_queue_hold(*req->queue_ref, "returned");
		if (hold_err != 0) {
			*req->retry_mono = req->now_ms + req->enospc_retry_ms;
			return OL_LEAVE_RETRY_LATER;
		}
		(void)ol_leave_remove_forget(req->acct_dir);
		*req->has_forget = 0;
		*req->grace_since_mono = 0;
		*req->retry_mono = 0;
		*req->ebusy_seen = 0;
		return OL_LEAVE_RETURNED_MISSING;
	}

	/* Step 3: renames purge-<id>/ to gone-<id>-<16hex>/ (commit point) and flushes parent. */
	(void)leave_gen_hex16(hex16);
	if (snprintf(gone_name, sizeof(gone_name), "gone-%s-%s", req->acct_id, hex16) >= (int)sizeof(gone_name))
		return OL_LEAVE_PURGE_STUCK;

	kind_fd = open(req->kind_dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (kind_fd < 0)
		return OL_LEAVE_PURGE_STUCK;
	if (fstat(kind_fd, &kind_st) != 0) {
		(void)close(kind_fd);
		return OL_LEAVE_PURGE_STUCK;
	}
	if (renameat(kind_fd, purge_name, kind_fd, gone_name) != 0) {
		(void)close(kind_fd);
		return OL_LEAVE_PURGE_STUCK;
	}
	(void)leave_fsync_fd(kind_fd);
	LEAVE_STOP("after_gone_rename");

	/* Step 4: deletes contents without following symlinks, keeping account.json for last. */
	rm_err = leave_remove_tree_fd(kind_fd, gone_name, kind_st.st_dev, 1);
	(void)close(kind_fd);
	if (rm_err != 0)
		syslog(LOG_ERR, "leave: incomplete removal of gone directory: errno=%d", rm_err);

	/* Succeeded: account directory committed to gone-* and purged. */
	return OL_LEAVE_PURGED;
}

/* Flushes fd to disk, retrying EINTR. */
static int
leave_fsync_fd(
	int fd)
{
	for (;;) {
		if (fsync(fd) == 0)
			return 0;
		if (errno != EINTR)
			return errno;
	}
}

/* Flushes directory or file metadata at path to disk. */
static int
leave_fsync_path(
	const char *path)
{
	int fd;
	int err;

	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return errno;
	err = leave_fsync_fd(fd);
	(void)close(fd);
	return err;
}

/* Reads dir_path/file_name without following symlinks within LEAVE_JSON_MAX. */
static int
leave_read_bounded_file(
	const char *dir_path,
	const char *file_name,
	char **buf_out,
	size_t *len_out,
	int *not_found)
{
	int dfd;
	int fd;
	struct stat st;
	char *buf;
	size_t off;
	int err;

	*buf_out = NULL;
	*len_out = 0U;
	*not_found = 0;

	dfd = open(dir_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (dfd < 0) {
		if (errno == ENOENT) {
			*not_found = 1;
			return 0;
		}
		return errno;
	}

	fd = openat(dfd, file_name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	(void)close(dfd);
	if (fd < 0) {
		if (errno == ENOENT) {
			*not_found = 1;
			return 0;
		}
		return errno;
	}

	if (fstat(fd, &st) != 0) {
		err = errno;
		(void)close(fd);
		return err;
	}
	if (!S_ISREG(st.st_mode) || st.st_size <= 0 || (uint64_t)st.st_size > LEAVE_JSON_MAX) {
		(void)close(fd);
		return EINVAL;
	}

	buf = malloc((size_t)st.st_size + 1U);
	if (buf == NULL) {
		(void)close(fd);
		return ENOMEM;
	}

	off = 0U;
	err = 0;
	while (off < (size_t)st.st_size) {
		ssize_t nr;

		nr = read(fd, buf + off, (size_t)st.st_size - off);
		if (nr < 0) {
			if (errno == EINTR)
				continue;
			err = errno;
			break;
		}
		if (nr == 0)
			break;
		off += (size_t)nr;
	}
	(void)close(fd);
	if (err != 0) {
		free(buf);
		return err;
	}
	buf[off] = '\0';
	*buf_out = buf;
	*len_out = off;
	return 0;
}

/* Writes bytes atomically to dir_path/file_name via temp + fsync + rename + dir fsync. */
static int
leave_write_atomic(
	const char *dir_path,
	const char *file_name,
	const char *bytes,
	size_t len)
{
	char tmp_path[PATH_MAX];
	char dst_path[PATH_MAX];
	int fd;
	size_t off;
	int err;

	if (snprintf(tmp_path, sizeof(tmp_path), "%s/.%s.tmp", dir_path, file_name) >= (int)sizeof(tmp_path) ||
	    snprintf(dst_path, sizeof(dst_path), "%s/%s", dir_path, file_name) >= (int)sizeof(dst_path)) {
		return ENAMETOOLONG;
	}

	fd = open(tmp_path, O_CREAT | O_WRONLY | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (fd < 0)
		return errno;

	off = 0U;
	err = 0;
	while (off < len) {
		ssize_t nw;

		nw = write(fd, bytes + off, len - off);
		if (nw < 0) {
			if (errno == EINTR)
				continue;
			err = errno;
			break;
		}
		off += (size_t)nw;
	}
	if (err == 0)
		err = leave_fsync_fd(fd);
	(void)close(fd);
	if (err != 0) {
		(void)unlink(tmp_path);
		return err;
	}
	if (rename(tmp_path, dst_path) != 0) {
		err = errno;
		(void)unlink(tmp_path);
		return err;
	}
	err = leave_fsync_path(dir_path);
	if (err == 0)
		LEAVE_STOP("after_forget_write");
	return err;
}

/* Generates 16 lowercase random hex digits for gone-<id>-<rand> names. */
static int
leave_gen_hex16(
	char out[17])
{
	unsigned char rnd[8];
	int fd;
	size_t off;
	size_t i;

	off = 0U;
	fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
	if (fd >= 0) {
		while (off < sizeof(rnd)) {
			ssize_t nr;

			nr = read(fd, rnd + off, sizeof(rnd) - off);
			if (nr <= 0)
				break;
			off += (size_t)nr;
		}
		(void)close(fd);
	}
	if (off < sizeof(rnd)) {
		uint64_t seed;

		seed = (uint64_t)time(NULL) ^ ((uint64_t)getpid() << 16);
		for (i = 0U; i < sizeof(rnd); i++) {
			seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
			rnd[i] = (unsigned char)(seed >> 56);
		}
	}
	for (i = 0U; i < 8U; i++)
		(void)snprintf(out + i * 2U, 3U, "%02x", rnd[i]);
	out[16] = '\0';
	return 0;
}

/* Checks whether dir_path contains any .json spool entry. */
static int
leave_dir_has_json(
	const char *dir_path,
	int *has_json)
{
	DIR *dp;
	struct dirent *de;

	*has_json = 0;
	dp = opendir(dir_path);
	if (dp == NULL)
		return errno == ENOENT ? 0 : errno;

	while ((de = readdir(dp)) != NULL) {
		size_t nlen;

		if (de->d_name[0] == '.')
			continue;
		nlen = strlen(de->d_name);
		if (nlen > 5U && strcmp(de->d_name + nlen - 5U, ".json") == 0) {
			*has_json = 1;
			break;
		}
	}
	(void)closedir(dp);
	return 0;
}

/*
 * Recursively deletes directory name under parent_fd without following
 * symlinks, stopping immediately if a mount point (st_dev mismatch) is hit,
 * and removing account.json last.
 */
static int
leave_remove_tree_fd(
	int parent_fd,
	const char *name,
	dev_t root_dev,
	int defer_account_json)
{
	int dfd;
	struct stat dst;
	DIR *dp;
	struct dirent *de;
	int saw_account_json;
	int first_err;

	dfd = openat(parent_fd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (dfd < 0) {
		if (errno == ENOTDIR || errno == ELOOP) {
			if (unlinkat(parent_fd, name, 0) == 0 || errno == ENOENT)
				return 0;
			return errno;
		}
		return errno == ENOENT ? 0 : errno;
	}
	if (fstat(dfd, &dst) != 0) {
		int err;

		err = errno;
		(void)close(dfd);
		return err;
	}
	if (dst.st_dev != root_dev) {
		syslog(LOG_ERR, "leave: mount boundary encountered while deleting directory; stopping");
		(void)close(dfd);
		return EBUSY;
	}

	dp = fdopendir(dfd);
	if (dp == NULL) {
		int err;

		err = errno;
		(void)close(dfd);
		return err;
	}

	saw_account_json = 0;
	first_err = 0;
	while ((de = readdir(dp)) != NULL) {
		struct stat est;

		if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
			continue;
		if (defer_account_json != 0 && strcmp(de->d_name, "account.json") == 0) {
			saw_account_json = 1;
			continue;
		}
		if (fstatat(dirfd(dp), de->d_name, &est, AT_SYMLINK_NOFOLLOW) != 0) {
			if (first_err == 0 && errno != ENOENT)
				first_err = errno;
			continue;
		}
		if (S_ISDIR(est.st_mode)) {
			int sub_err;

			if (est.st_dev != root_dev) {
				syslog(LOG_ERR, "leave: mount boundary encountered inside directory; stopping");
				if (first_err == 0)
					first_err = EBUSY;
				continue;
			}
			sub_err = leave_remove_tree_fd(dirfd(dp), de->d_name, root_dev, 0);
			if (first_err == 0 && sub_err != 0)
				first_err = sub_err;
		} else {
			if (unlinkat(dirfd(dp), de->d_name, 0) != 0 && errno != ENOENT && first_err == 0)
				first_err = errno;
		}
	}

	if (defer_account_json != 0)
		LEAVE_STOP("mid_gone_delete");

	if (first_err == 0 && saw_account_json != 0) {
		if (unlinkat(dirfd(dp), "account.json", 0) != 0 && errno != ENOENT)
			first_err = errno;
	}

	if (defer_account_json != 0)
		LEAVE_STOP("before_gone_rmdir");

	(void)closedir(dp);
	if (first_err == 0) {
		if (unlinkat(parent_fd, name, AT_REMOVEDIR) != 0 && errno != ENOENT)
			first_err = errno;
		else
			(void)leave_fsync_fd(parent_fd);
	}
	return first_err;
}

/* Appends a duplicated directory entry name onto a growable string array. */
static int
leave_collect_name(
	char ***list,
	size_t *count,
	size_t *cap,
	const char *name)
{
	char *copy;

	if (*count == *cap) {
		size_t ncap;
		char **grown;

		ncap = *cap == 0U ? 8U : (*cap * 2U);
		grown = realloc(*list, ncap * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		*list = grown;
		*cap = ncap;
	}
	copy = strdup(name);
	if (copy == NULL)
		return ENOMEM;
	(*list)[(*count)++] = copy;
	return 0;
}

/* Frees a string array created by leave_collect_name. */
static void
leave_free_names(
	char **list,
	size_t count)
{
	size_t i;

	if (list == NULL)
		return;
	for (i = 0U; i < count; i++)
		free(list[i]);
	free(list);
}
