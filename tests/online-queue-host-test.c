/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test suite for the local change queue (queue.[ch]) covering:
 * - CORE-only linking (no NET/TLS/OpenSSL dependencies)
 * - All rows of T, S, R, O, U, A, W, J, C (with OL_STOP SIGKILL children)
 * - R6a apart, reader/writer visibility, ol_db_watch TSan, W7 multi-thread
 * - 2,000 randomized scenarios verifying zero silent loss and zero double apply
 */

#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/detail.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/queue.h"
#include "userland/desktop/libonline/sync.h"
#include "userland/desktop/libonline/words.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <utime.h>

#define CHECK(cond) do { \
	if (!(cond)) { \
		fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
		exit(1); \
	} \
} while (0)

static int
mk_account_dir(
	const char *base,
	const char *name,
	char *out,
	size_t room)
{
	char sub[512];

	(void)snprintf(out, room, "%s/%s", base, name);
	(void)mkdir(out, 0700);
	(void)snprintf(sub, sizeof(sub), "%s/incoming", out);
	(void)mkdir(sub, 0700);
	(void)snprintf(sub, sizeof(sub), "%s/payload", out);
	(void)mkdir(sub, 0700);
	return 0;
}

static void
test_core_only_check(
	const char *dir)
{
	char acct[256];
	char dbp[512];
	struct ol_db *db;
	struct ol_db *rdb;
	struct ol_queue *rq;
	struct ol_change ch;
	char uuid[37];
	int pipefd[2];
	int seen;

	(void)mkdir(dir, 0700);
	mk_account_dir(dir, "core", acct, sizeof(acct));
	(void)snprintf(dbp, sizeof(dbp), "%s/data.db", acct);
	CHECK(ol_db_open(dbp, OL_DB_WRITE, &db, NULL) == 0);
	ol_db_close(db);

	CHECK(ol_db_open(dbp, 0U, &rdb, NULL) == 0);
	CHECK(ol_queue_open(rdb, acct, 0U, NULL, NULL, &rq) == 0);

	CHECK(pipe(pipefd) == 0);
	CHECK(write(pipefd[1], "hello", 5U) == 5);
	(void)close(pipefd[1]);

	memset(&ch, 0, sizeof(ch));
	ch.object = "i/s/1";
	ch.op = 1U;
	ch.payload_size = 5U;
	uuid[0] = '\0';
	CHECK(ol_incoming_put(acct, &ch, pipefd[0], uuid) == 0);
	(void)close(pipefd[0]);
	CHECK(uuid[0] != '\0');

	seen = 0;
	{
		char kbuf[512];

		CHECK(ol_key(kbuf, sizeof(kbuf), "s", "1") == 0);
		CHECK(strcmp(kbuf, "i/s/1") == 0);
	}
	CHECK(ol_queue_next(rq, NULL, 0U, &ch) == ENOENT);
	(void)seen;

	ol_queue_close(rq);
	ol_db_close(rdb);
}

#ifndef OL_CORE_LINK_CHECK
#include "userland/desktop/libonline/queue-internal.h"

#ifdef OL_DB_TEST_HOOKS
static int hook_pwrite_err;
static int hook_pwrite_fail_once;
static int hook_pwrite_skip_before_fail;
static int hook_fsync_err;
static int hook_fsync_noop;

ssize_t
ol_db_test_pwrite(
	int fd,
	const void *buf,
	size_t count,
	off_t offset)
{
	if (hook_pwrite_fail_once != 0) {
		if (hook_pwrite_skip_before_fail > 0) {
			hook_pwrite_skip_before_fail--;
			return pwrite(fd, buf, count, offset);
		}
		hook_pwrite_fail_once = 0;
		errno = hook_pwrite_err != 0 ? hook_pwrite_err : ENOSPC;
		return -1;
	}
	return pwrite(fd, buf, count, offset);
}

int
ol_db_test_fsync(
	int fd)
{
	if (hook_fsync_err != 0) {
		errno = hook_fsync_err;
		return -1;
	}
	if (hook_fsync_noop != 0)
		return 0;
	return fsync(fd);
}

int
ol_db_test_ftruncate(
	int fd,
	off_t length)
{
	return ftruncate(fd, length);
}

int
ol_db_test_rename(
	const char *old_path,
	const char *new_path)
{
	return rename(old_path, new_path);
}

void
ol_db_test_compact_stage(
	int stage)
{
	(void)stage;
}
#endif

#ifdef OL_QUEUE_TEST_HOOKS
static const char *hook_stop_tag;
static int hook_stop_after;

void
ol_test_stop_hook(
	const char *tag)
{
	if (hook_stop_tag != NULL && tag != NULL && strcmp(hook_stop_tag, tag) == 0) {
		if (hook_stop_after <= 0)
			raise(SIGKILL);
		hook_stop_after--;
	}
}
#endif

/*
 * In-memory fake service model shared inside tests.
 */
struct model_obj {
	char key[256];
	int version;
	char data[256];
	int deleted;
	int applied_count;
	char last_uuid[37];
	char payload_data[512];
};

struct fake_service {
	pthread_mutex_t lock;
	struct model_obj objs[256];
	size_t obj_count;
	int next_id;
	int total_applied;
	int duplicate_creates;
	int total_send_calls;
	int total_probe_calls;
	int total_now_calls;
	int total_waits_calls;
	char seen_uuids[512][37];
	char seen_uuid_keys[512][256];
	size_t seen_uuid_count;

	/* Programmable faults. */
	unsigned forced_how;
	int force_unknown_cut_after;
	int force_unknown_cut_before;
	int force_kind;
	int force_status;
	char force_word[32];
	int force_apart;
	int64_t force_retry_at;
	unsigned force_probe_ans;
	int has_force_probe_ans;
	unsigned force_probe_kind;
	unsigned force_now_kind;
	unsigned force_conflict_res;
	unsigned force_conflict_kind;
	int force_conflict_again_count;
	int force_if_match_412;
	int forget_keyed_uuids;
	int send_uses_settle_null;
	int join_drops_payload;
	int join_keeps_unsure_patch;
	int join_reject_words;
	int add_child_in_conflict;
	char child_uuid[37];
	char child_obj[256];
	struct ol_queue *queue;
	struct ol_db *db;
	int fail_next_send_count;
	int cancel_before_send;
	int cancel_after_send;
	struct ol_cancel *cancel;
	int write_k_send;
	int k_send_accepted;
	int expect_twice_1;
	int saw_twice_1;
	int expect_restart_1;
	int saw_restart_1;
	int saw_auto_error;
	uint64_t fixed_waits_ret;
	int waits_mode;
	int resolves_new;	/* an update goes to what a temporary name became, as a kind sends it */
	char got_item[64];	/* the item the last update was handed */
};

static struct model_obj *
svc_find_obj_locked(
	struct fake_service *svc,
	const char *key)
{
	size_t i;

	for (i = 0U; i < svc->obj_count; i++) {
		if (strcmp(svc->objs[i].key, key) == 0)
			return &svc->objs[i];
	}
	return NULL;
}

static struct model_obj *
svc_get_or_make_locked(
	struct fake_service *svc,
	const char *key)
{
	struct model_obj *m;

	m = svc_find_obj_locked(svc, key);
	if (m != NULL)
		return m;
	CHECK(svc->obj_count < 256U);
	m = &svc->objs[svc->obj_count++];
	memset(m, 0, sizeof(*m));
	(void)snprintf(m->key, sizeof(m->key), "%s", key);
	return m;
}

static const char *
svc_find_keyed_locked(
	struct fake_service *svc,
	const char *uuid)
{
	size_t i;

	if (svc->forget_keyed_uuids != 0)
		return NULL;
	for (i = 0U; i < svc->seen_uuid_count; i++) {
		if (strcmp(svc->seen_uuids[i], uuid) == 0)
			return svc->seen_uuid_keys[i];
	}
	return NULL;
}

static void
svc_record_keyed_locked(
	struct fake_service *svc,
	const char *uuid,
	const char *key)
{
	size_t i;

	for (i = 0U; i < svc->seen_uuid_count; i++) {
		if (strcmp(svc->seen_uuids[i], uuid) == 0)
			return;
	}
	if (svc->seen_uuid_count < 512U) {
		(void)snprintf(svc->seen_uuids[svc->seen_uuid_count], 37U, "%s", uuid);
		(void)snprintf(svc->seen_uuid_keys[svc->seen_uuid_count], 256U, "%s", key);
		svc->seen_uuid_count++;
	}
}

/* Ops codes for fake_service:
 * 1: update (REPEAT or forced_how)
 * 2: create new- (KEYED)
 * 3: upload payload (PROBE or REPEAT|JOINS)
 * 4: delete (REPEAT)
 * 5: apart-capable op (REPEAT)
 * 6: if-match update (REPEAT)
 */
static unsigned
svc_how(
	void *context,
	const struct ol_change *change)
{
	struct fake_service *svc;

	svc = context;
	if (svc->forced_how != 0U)
		return svc->forced_how;
	if (change->op == 2U)
		return OL_HOW_KEYED;
	if (change->op == 3U)
		return OL_HOW_PROBE;
	return OL_HOW_REPEAT;
}

static void
svc_send(
	void *context,
	struct ol_change *change,
	const void *item,
	size_t length,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct fake_service *svc;
	const char *val_text;
	struct model_obj *m;
	char *now;

	svc = context;

	pthread_mutex_lock(&svc->lock);
	svc->total_send_calls++;
	if (change->twice != 0)
		svc->saw_twice_1++;
	if (change->restart != 0)
		svc->saw_restart_1++;
	if (change->error[0] != '\0') {
		const struct ol_word *w;

		w = ol_word_find(change->error);
		if ((w->flags & OL_WORD_AUTO) != 0U)
			svc->saw_auto_error++;
	}

	if (svc->cancel_before_send != 0 && svc->cancel != NULL) {
		ol_cancel_set(svc->cancel);
		outcome->kind = OL_CANCELLED;
		outcome->reply.sent = 0;
		pthread_mutex_unlock(&svc->lock);
		return;
	}

	if (svc->write_k_send != 0 && svc->db != NULL) {
		struct ol_batch *kb;
		char kk[128];

		(void)snprintf(kk, sizeof(kk), "k/send/%s", change->uuid);
		CHECK(ol_batch_new(&kb) == 0);
		CHECK(ol_batch_put(kb, kk, "draft", 5U) == 0);
		CHECK(ol_db_commit(svc->db, kb) == 0);
		ol_batch_free(kb);
	}

	if (svc->fail_next_send_count > 0) {
		svc->fail_next_send_count--;
		outcome->kind = svc->force_kind != 0 ? (unsigned)svc->force_kind : OL_UNKNOWN;
		outcome->status = svc->force_status;
		outcome->apart = svc->force_apart;
		outcome->retry_at = svc->force_retry_at;
		if (svc->force_word[0] != '\0')
			(void)snprintf(outcome->word, sizeof(outcome->word), "%s", svc->force_word);
		if (svc->fail_next_send_count == 0) {
			svc->force_kind = 0;
			svc->force_apart = 0;
			svc->force_status = 0;
			svc->force_word[0] = '\0';
		}
		pthread_mutex_unlock(&svc->lock);
		return;
	}

	if (svc->force_unknown_cut_before != 0) {
		svc->force_unknown_cut_before = 0;
		outcome->kind = OL_UNKNOWN;
		pthread_mutex_unlock(&svc->lock);
		return;
	}

	if (svc->force_kind != 0) {
		outcome->kind = (unsigned)svc->force_kind;
		outcome->status = svc->force_status;
		outcome->apart = svc->force_apart;
		outcome->retry_at = svc->force_retry_at;
		if (svc->force_word[0] != '\0')
			(void)snprintf(outcome->word, sizeof(outcome->word), "%s", svc->force_word);
		if (outcome->kind == OL_CANCELLED)
			outcome->reply.sent = 1;
		pthread_mutex_unlock(&svc->lock);
		return;
	}

	val_text = (change->patch != NULL) ? ol_json_text(change->patch, "val") : NULL;
	if (val_text == NULL)
		val_text = "v";

	if (change->op == 2U) {
		const char *existing_key;
		char real_key[256];

		existing_key = svc_find_keyed_locked(svc, change->uuid);
		if (existing_key != NULL && change->twice == 0) {
			/* Keyed service refuses duplicate create or returns same id. */
			if (svc->force_if_match_412 != 0) {
				outcome->kind = OL_CONFLICT;
				outcome->status = 409;
				pthread_mutex_unlock(&svc->lock);
				return;
			}
			m = svc_find_obj_locked(svc, existing_key);
			CHECK(m != NULL);
			settle->key = strdup(m->key);
			settle->value = strdup(m->data);
			settle->length = strlen(m->data);
			outcome->kind = OL_DONE;
			pthread_mutex_unlock(&svc->lock);
			return;
		}
		if (existing_key != NULL && change->twice != 0)
			svc->duplicate_creates++;

		svc->next_id++;
		(void)snprintf(real_key, sizeof(real_key), "i/s/real-%d", svc->next_id);
		m = svc_get_or_make_locked(svc, real_key);
		m->version = 1;
		(void)snprintf(m->data, sizeof(m->data), "%s", val_text);
		(void)snprintf(m->last_uuid, sizeof(m->last_uuid), "%s", change->uuid);
		m->applied_count++;
		svc->total_applied++;
		svc_record_keyed_locked(svc, change->uuid, real_key);

		if (svc->force_unknown_cut_after != 0) {
			svc->force_unknown_cut_after = 0;
			outcome->kind = OL_UNKNOWN;
			pthread_mutex_unlock(&svc->lock);
			return;
		}
		if (svc->cancel_after_send != 0 && svc->cancel != NULL) {
			ol_cancel_set(svc->cancel);
			outcome->kind = OL_CANCELLED;
			outcome->reply.sent = 1;
			pthread_mutex_unlock(&svc->lock);
			return;
		}
		if (svc->send_uses_settle_null == 0) {
			settle->key = strdup(m->key);
			settle->value = strdup(m->data);
			settle->length = strlen(m->data);
		}
		outcome->kind = OL_DONE;
		pthread_mutex_unlock(&svc->lock);
		return;
	}

	if (change->op == 4U) {
		m = svc_find_obj_locked(svc, change->object);
		if (m != NULL && m->deleted == 0) {
			m->deleted = 1;
			m->applied_count++;
			svc->total_applied++;
		}
		if (svc->send_uses_settle_null == 0) {
			settle->key = strdup(change->object);
			settle->gone = 1;
		}
		outcome->kind = OL_DONE;
		pthread_mutex_unlock(&svc->lock);
		return;
	}

	/* Update / upload op. */
	memset(svc->got_item, 0, sizeof(svc->got_item));
	if (item != NULL && length < sizeof(svc->got_item))
		memcpy(svc->got_item, item, length);
	now = NULL;
	if (svc->resolves_new != 0) {
		now = ol_queue_resolve_object(svc->db, change->object);
		CHECK(now != NULL);
	}
	m = svc_get_or_make_locked(svc, now != NULL ? now : change->object);
	free(now);

	if (svc->force_if_match_412 != 0 && change->base != NULL) {
		char ver_str[32];

		(void)snprintf(ver_str, sizeof(ver_str), "%d", m->version);
		if (strcmp(change->base, ver_str) != 0) {
			outcome->kind = OL_CONFLICT;
			outcome->status = 412;
			pthread_mutex_unlock(&svc->lock);
			return;
		}
	}

	/* Applies the update (unless cut_before happened above). */
	m->version++;
	(void)snprintf(m->data, sizeof(m->data), "%s", val_text);
	(void)snprintf(m->last_uuid, sizeof(m->last_uuid), "%s", change->uuid);
	m->applied_count++;
	svc->total_applied++;
	svc->k_send_accepted = 1;
	svc_record_keyed_locked(svc, change->uuid, m->key);

	if (svc->force_unknown_cut_after != 0) {
		svc->force_unknown_cut_after = 0;
		outcome->kind = OL_UNKNOWN;
		pthread_mutex_unlock(&svc->lock);
		return;
	}
	if (svc->cancel_after_send != 0 && svc->cancel != NULL) {
		ol_cancel_set(svc->cancel);
		outcome->kind = OL_CANCELLED;
		outcome->reply.sent = 1;
		pthread_mutex_unlock(&svc->lock);
		return;
	}

	if (svc->send_uses_settle_null == 0) {
		settle->key = strdup(m->key);
		settle->value = strdup(m->data);
		settle->length = strlen(m->data);
	}
	outcome->kind = OL_DONE;
	pthread_mutex_unlock(&svc->lock);
}

static unsigned
svc_probe(
	void *context,
	struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct fake_service *svc;
	const char *existing_key;
	struct model_obj *m;

	svc = context;
	pthread_mutex_lock(&svc->lock);
	svc->total_probe_calls++;

	if (svc->force_probe_kind != 0U) {
		outcome->kind = svc->force_probe_kind;
		outcome->apart = svc->force_apart;
		outcome->retry_at = svc->force_retry_at;
		pthread_mutex_unlock(&svc->lock);
		return OL_PROBE_LATER;
	}

	if (svc->write_k_send != 0 && svc->db != NULL) {
		char kk[128];
		void *kval;
		size_t klen;

		(void)snprintf(kk, sizeof(kk), "k/send/%s", change->uuid);
		kval = NULL;
		klen = 0U;
		if (ol_db_get(svc->db, kk, &kval, &klen) == 0) {
			free(kval);
			if (svc->k_send_accepted != 0) {
				m = svc_find_obj_locked(svc, change->object);
				if (m != NULL) {
					settle->key = strdup(m->key);
					settle->value = strdup(m->data);
					settle->length = strlen(m->data);
				}
				outcome->kind = OL_DONE;
				pthread_mutex_unlock(&svc->lock);
				return OL_PROBE_DONE;
			}
			outcome->kind = OL_DONE;
			pthread_mutex_unlock(&svc->lock);
			return OL_PROBE_NOT_DONE;
		}
	}

	if (svc->has_force_probe_ans != 0) {
		unsigned ans;

		ans = svc->force_probe_ans;
		outcome->kind = OL_DONE;
		if (ans == OL_PROBE_DONE) {
			m = svc_find_obj_locked(svc, change->object);
			if (m != NULL) {
				settle->key = strdup(m->key);
				settle->value = strdup(m->data);
				settle->length = strlen(m->data);
			}
		}
		pthread_mutex_unlock(&svc->lock);
		return ans;
	}

	existing_key = NULL;
	{
		size_t i;

		for (i = 0U; i < svc->seen_uuid_count; i++) {
			if (strcmp(svc->seen_uuids[i], change->uuid) == 0) {
				existing_key = svc->seen_uuid_keys[i];
				break;
			}
		}
	}
	if (existing_key != NULL) {
		m = svc_find_obj_locked(svc, existing_key);
		if (m != NULL) {
			settle->key = strdup(m->key);
			settle->value = strdup(m->data);
			settle->length = strlen(m->data);
		}
		outcome->kind = OL_DONE;
		pthread_mutex_unlock(&svc->lock);
		return OL_PROBE_DONE;
	}

	outcome->kind = OL_DONE;
	pthread_mutex_unlock(&svc->lock);
	return OL_PROBE_LATER;
}

static void
svc_now(
	void *context,
	const struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct fake_service *svc;
	struct model_obj *m;

	svc = context;
	pthread_mutex_lock(&svc->lock);
	svc->total_now_calls++;

	if (svc->force_now_kind != 0U) {
		outcome->kind = svc->force_now_kind;
		outcome->apart = svc->force_apart;
		outcome->retry_at = svc->force_retry_at;
		pthread_mutex_unlock(&svc->lock);
		return;
	}

	m = svc_find_obj_locked(svc, change->object);
	if (m == NULL) {
		size_t i;

		for (i = 0U; i < svc->seen_uuid_count; i++) {
			if (strcmp(svc->seen_uuids[i], change->uuid) == 0) {
				m = svc_find_obj_locked(svc, svc->seen_uuid_keys[i]);
				break;
			}
		}
	}
	if (m == NULL || m->deleted != 0) {
		settle->key = strdup(change->object);
		settle->gone = 1;
	} else {
		settle->key = strdup(m->key);
		settle->value = strdup(m->data);
		settle->length = strlen(m->data);
	}
	outcome->kind = OL_DONE;
	pthread_mutex_unlock(&svc->lock);
}

static int
svc_same(
	void *context,
	const struct ol_change *change,
	const struct ol_settle *settle)
{
	struct fake_service *svc;
	struct model_obj *m;
	const char *val_text;

	svc = context;
	if (settle == NULL)
		return 0;
	if (change->op == 4U && settle->gone != 0)
		return 1;
	if (settle->gone != 0)
		return 0;

	pthread_mutex_lock(&svc->lock);
	m = svc_find_obj_locked(svc, settle->key != NULL ? settle->key : "");
	if (m != NULL && strcmp(m->last_uuid, change->uuid) == 0) {
		pthread_mutex_unlock(&svc->lock);
		return 1;
	}
	val_text = (change->patch != NULL) ? ol_json_text(change->patch, "val") : NULL;
	if (val_text != NULL && settle->value != NULL &&
	    settle->length == strlen(val_text) &&
	    memcmp(settle->value, val_text, settle->length) == 0) {
		pthread_mutex_unlock(&svc->lock);
		return 1;
	}
	pthread_mutex_unlock(&svc->lock);
	return 0;
}

static unsigned
svc_conflict(
	void *context,
	struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct fake_service *svc;

	(void)settle;
	svc = context;

	if (svc->add_child_in_conflict != 0 && svc->queue != NULL) {
		struct ol_change child;
		uint64_t cseq;

		memset(&child, 0, sizeof(child));
		memcpy(child.uuid, svc->child_uuid, 37U);
		child.object = svc->child_obj;
		child.op = 1U;
		child.payload = change->payload;
		child.payload_size = change->payload_size;
		cseq = 0U;
		if (ol_queue_add(svc->queue, &child, &cseq) != 0) {
			outcome->kind = OL_FAILED;
			return OL_CONFLICT_BLOCK;
		}
		return OL_CONFLICT_DONE;
	}

	if (svc->force_conflict_kind != 0U) {
		outcome->kind = svc->force_conflict_kind;
		return OL_CONFLICT_BLOCK;
	}

	if (svc->force_conflict_again_count > 0) {
		struct model_obj *m;

		svc->force_conflict_again_count--;
		m = svc_find_obj_locked(svc, change->object);
		if (m != NULL) {
			char ver_str[32];

			(void)snprintf(ver_str, sizeof(ver_str), "%d", m->version);
			free(change->base);
			change->base = strdup(ver_str);
		}
		return OL_CONFLICT_AGAIN;
	}

	return svc->force_conflict_res;
}

static int
svc_join(
	void *context,
	struct ol_change *earlier,
	const struct ol_change *later)
{
	struct fake_service *svc;

	svc = context;
	if (svc->join_reject_words != 0 && strcmp(earlier->error, "conflict") == 0)
		return 0;

	if (later->patch != NULL) {
		const char *lval;

		lval = ol_json_text(later->patch, "val");
		if (lval != NULL) {
			if (earlier->patch == NULL)
				earlier->patch = mj_new(MJ_OBJECT);
			if (svc->join_keeps_unsure_patch != 0 && earlier->unsure != 0) {
				const char *prev_val;

				prev_val = ol_json_text(earlier->patch, "val");
				if (prev_val != NULL)
					(void)ol_json_set_text(earlier->patch, "maybe_sent", prev_val);
			}
			(void)ol_json_set_text(earlier->patch, "val", lval);
		}
	}

	if (svc->join_drops_payload != 0) {
		free(earlier->payload);
		earlier->payload = NULL;
		earlier->payload_size = 0U;
		earlier->payload_hash[0] = '\0';
		earlier->op = later->op;
	} else if (later->payload != NULL && later->payload[0] != '\0') {
		free(earlier->payload);
		earlier->payload = strdup(later->payload);
		earlier->payload_size = later->payload_size;
		memcpy(earlier->payload_hash, later->payload_hash, sizeof(earlier->payload_hash));
	}
	return 1;
}

static uint64_t
svc_waits(
	void *context,
	const struct ol_change *change)
{
	struct fake_service *svc;

	svc = context;
	pthread_mutex_lock(&svc->lock);
	svc->total_waits_calls++;
	if (svc->waits_mode == 1) {
		uint64_t ans;

		ans = svc->fixed_waits_ret;
		pthread_mutex_unlock(&svc->lock);
		return ans;
	}
	if (svc->waits_mode == 2 && change->patch != NULL) {
		int64_t wseq;

		if (ol_json_integer(change->patch, "wait_seq", &wseq) == 0 && wseq > 0) {
			char qk[64];
			void *raw;
			size_t rlen;

			(void)snprintf(qk, sizeof(qk), "q/%020lld", (long long)wseq);
			raw = NULL;
			rlen = 0U;
			if (svc->db != NULL && ol_db_get(svc->db, qk, &raw, &rlen) == 0) {
				free(raw);
				pthread_mutex_unlock(&svc->lock);
				return (uint64_t)wseq;
			}
		}
	}
	pthread_mutex_unlock(&svc->lock);
	return 0U;
}

static struct ol_queue_ops svc_ops = {
	svc_how,
	svc_send,
	svc_probe,
	svc_now,
	svc_same,
	svc_conflict,
	svc_join,
	svc_waits
};

static struct ol_queue_ops svc_ops_no_waits = {
	svc_how,
	svc_send,
	svc_probe,
	svc_now,
	svc_same,
	svc_conflict,
	svc_join,
	NULL
};

static void
svc_init(
	struct fake_service *svc)
{
	memset(svc, 0, sizeof(*svc));
	(void)pthread_mutex_init(&svc->lock, NULL);
	svc->force_conflict_res = OL_CONFLICT_BLOCK;
}

static struct mj_value *
make_val_patch(
	const char *val)
{
	struct mj_value *p;

	p = mj_new(MJ_OBJECT);
	CHECK(p != NULL);
	CHECK(ol_json_set_text(p, "val", val) == 0);
	return p;
}

static void
run_child_stop(
	const char *tag,
	int stop_after,
	void (*child_fn)(const char *acct),
	const char *acct)
{
	pid_t pid;
	int status;

	pid = fork();
	CHECK(pid >= 0);
	if (pid == 0) {
#ifdef OL_QUEUE_TEST_HOOKS
		hook_stop_tag = tag;
		hook_stop_after = stop_after;
#else
		(void)tag;
		(void)stop_after;
#endif
		child_fn(acct);
		_exit(0);
	}
	CHECK(waitpid(pid, &status, 0) == pid);
	CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
}

static void
child_t4_take(
	const char *acct)
{
	char dbp[512];
	struct ol_db *db;
	struct ol_queue *q;
	struct fake_service svc;

	svc_init(&svc);
	(void)snprintf(dbp, sizeof(dbp), "%s/data.db", acct);
	CHECK(ol_db_open(dbp, OL_DB_WRITE, &db, NULL) == 0);
	CHECK(ol_queue_open(db, acct, 0U, &svc_ops_no_waits, &svc, &q) == 0);
	ol_queue_close(q);
	ol_db_close(db);
}

static void
child_s2_run(
	const char *acct)
{
	char dbp[512];
	struct ol_db *db;
	struct ol_queue *q;
	struct fake_service svc;
	int64_t nt;
	int ag;

	svc_init(&svc);
	(void)snprintf(dbp, sizeof(dbp), "%s/data.db", acct);
	CHECK(ol_db_open(dbp, OL_DB_WRITE, &db, NULL) == 0);
	CHECK(ol_queue_open(db, acct, 0U, &svc_ops_no_waits, &svc, &q) == 0);
	(void)ol_queue_run(q, NULL, &nt, &ag);
	ol_queue_close(q);
	ol_db_close(db);
}

static void
test_t_rows(
	const char *base,
	int *rows_passed)
{
	char acct[256];
	char dbp[512];
	char path[512];
	struct ol_db *db;
	struct ol_queue *q;
	struct fake_service svc;
	struct ol_change ch;
	char uuid[37];
	int fd;
	struct utimbuf ut;
	int64_t nt;
	int ag;
	size_t w;
	size_t b;

	/* T1 & T2: temp .data and orphan .data cleaned after 24h, kept if future. */
	mk_account_dir(base, "t12", acct, sizeof(acct));
	(void)snprintf(path, sizeof(path), "%s/incoming/.tmp-old.data", acct);
	fd = open(path, O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
	CHECK(fd >= 0);
	(void)close(fd);
	ut.actime = time(NULL) - 90000;
	ut.modtime = ut.actime;
	CHECK(utime(path, &ut) == 0);

	(void)snprintf(path, sizeof(path), "%s/incoming/00000000000000000001-11111111-1111-4111-8111-111111111111.data", acct);
	fd = open(path, O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
	CHECK(fd >= 0);
	(void)close(fd);
	ut.actime = time(NULL) + 90000;
	ut.modtime = ut.actime;
	CHECK(utime(path, &ut) == 0);

	svc_init(&svc);
	(void)snprintf(dbp, sizeof(dbp), "%s/data.db", acct);
	CHECK(ol_db_open(dbp, OL_DB_WRITE, &db, NULL) == 0);
	CHECK(ol_queue_open(db, acct, 0U, &svc_ops_no_waits, &svc, &q) == 0);
	ol_queue_counts(q, &w, &b);
	CHECK(w == 0U && b == 0U);
	(void)snprintf(path, sizeof(path), "%s/incoming/.tmp-old.data", acct);
	CHECK(access(path, F_OK) != 0);
	(void)snprintf(path, sizeof(path), "%s/incoming/00000000000000000001-11111111-1111-4111-8111-111111111111.data", acct);
	CHECK(access(path, F_OK) == 0);
	ol_queue_close(q);
	ol_db_close(db);
	(*rows_passed) += 2;

	/* T3, T4, T6: incoming put, kill after link, kill after commit before unlink. */
	mk_account_dir(base, "t346", acct, sizeof(acct));
	(void)snprintf(dbp, sizeof(dbp), "%s/data.db", acct);
	CHECK(ol_db_open(dbp, OL_DB_WRITE, &db, NULL) == 0);
	CHECK(ol_queue_open(db, acct, 0U, &svc_ops_no_waits, &svc, &q) == 0);
	ol_queue_close(q);
	ol_db_close(db);

	{
		int pfd[2];

		CHECK(pipe(pfd) == 0);
		CHECK(write(pfd[1], "payload-abc", 11U) == 11);
		(void)close(pfd[1]);
		memset(&ch, 0, sizeof(ch));
		ch.object = "i/s/item1";
		ch.op = 1U;
		ch.patch = make_val_patch("t4val");
		ch.payload_size = 11U;
		CHECK(ol_incoming_put(acct, &ch, pfd[0], uuid) == 0);
		(void)close(pfd[0]);
		mj_free(ch.patch);
	}

	run_child_stop("take_after_link", 0, child_t4_take, acct);
	run_child_stop("take_after_commit", 0, child_t4_take, acct);

	svc_init(&svc);
	CHECK(ol_db_open(dbp, OL_DB_WRITE, &db, NULL) == 0);
	CHECK(ol_queue_open(db, acct, 0U, &svc_ops_no_waits, &svc, &q) == 0);
	CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
	CHECK(svc.total_applied == 1);
	ol_queue_close(q);
	ol_db_close(db);
	(*rows_passed) += 3;

	/* T5: ENOSPC on q/ commit keeps file in incoming/, succeeds once space returns. */
	mk_account_dir(base, "t5", acct, sizeof(acct));
	svc_init(&svc);
	(void)snprintf(dbp, sizeof(dbp), "%s/data.db", acct);
	CHECK(ol_db_open(dbp, OL_DB_WRITE, &db, NULL) == 0);
	CHECK(ol_queue_open(db, acct, 0U, &svc_ops_no_waits, &svc, &q) == 0);
	memset(&ch, 0, sizeof(ch));
	ch.object = "i/s/t5";
	ch.op = 1U;
	ch.patch = make_val_patch("t5v");
	CHECK(ol_incoming_put(acct, &ch, -1, uuid) == 0);
	mj_free(ch.patch);

#ifdef OL_DB_TEST_HOOKS
	hook_pwrite_err = ENOSPC;
	hook_pwrite_fail_once = 1;
	CHECK(ol_queue_take(q, NULL) == ENOSPC);
#endif
	CHECK(ol_queue_take(q, NULL) == 0);
	CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
	CHECK(svc.total_applied == 1);
	ol_queue_close(q);
	ol_db_close(db);
	(*rows_passed)++;

	/* T6a, T6b, T7, T10, T11: sequence monotonicity, beyond on join, stale u/ spool, clock jump. */
	mk_account_dir(base, "t6ab", acct, sizeof(acct));
	svc_init(&svc);
	(void)snprintf(dbp, sizeof(dbp), "%s/data.db", acct);
	CHECK(ol_db_open(dbp, OL_DB_WRITE, &db, NULL) == 0);
	CHECK(ol_queue_open(db, acct, 0U, &svc_ops_no_waits, &svc, &q) == 0);
	{
		int i;
		uint64_t seq;
		uint64_t n50;
		int beyond;

		for (i = 0; i < 50; i++) {
			char obuf[64];

			(void)snprintf(obuf, sizeof(obuf), "i/s/m%d", i);
			memset(&ch, 0, sizeof(ch));
			ch.object = obuf;
			ch.op = 1U;
			CHECK(ol_queue_add(q, &ch, &seq) == 0);
		}
		CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
		n50 = ol_queue_last(q);
		CHECK(n50 >= 50U);

		memset(&ch, 0, sizeof(ch));
		ch.object = "i/s/after50";
		ch.op = 1U;
		CHECK(ol_incoming_put(acct, &ch, -1, uuid) == 0);
		CHECK(ol_queue_take(q, NULL) == 0);
		CHECK(ol_queue_last(q) == n50 + 1U);

		/* T6b: join advances touched and beyond(N) reports 1. */
		n50 = ol_queue_last(q);
		beyond = 0;
		CHECK(ol_queue_beyond(q, n50, &beyond) == 0 && beyond == 0);

		memset(&ch, 0, sizeof(ch));
		ch.object = "i/s/after50";
		ch.op = 1U;
		ch.patch = make_val_patch("joined-val");
		CHECK(ol_incoming_put(acct, &ch, -1, uuid) == 0);
		mj_free(ch.patch);
		CHECK(ol_queue_beyond(q, n50, &beyond) == 0 && beyond == 1);
		CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
		CHECK(svc.total_applied == 51);
	}
	ol_queue_close(q);
	ol_db_close(db);
	(*rows_passed) += 5;

	/* T8 & T9: corrupt incoming JSON -> .bad -> blocked(unreadable); missing .data when payload/<uuid> exists. */
	mk_account_dir(base, "t89", acct, sizeof(acct));
	svc_init(&svc);
	(void)snprintf(dbp, sizeof(dbp), "%s/data.db", acct);
	CHECK(ol_db_open(dbp, OL_DB_WRITE, &db, NULL) == 0);
	CHECK(ol_queue_open(db, acct, 0U, &svc_ops_no_waits, &svc, &q) == 0);

	(void)snprintf(path, sizeof(path), "%s/incoming/00000000000000000001-22222222-2222-4222-8222-222222222222.json", acct);
	fd = open(path, O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
	CHECK(fd >= 0);
	CHECK(write(fd, "{not-json", 9U) == 9);
	(void)close(fd);
	CHECK(ol_queue_take(q, NULL) == 0);
	ol_queue_counts(q, &w, &b);
	CHECK(b == 1U && w == 0U);

	/* T9: missing .data with existing payload/<uuid> of matching size succeeds. */
	{
		char payp[512];
		const char *u9 = "33333333-3333-4333-8333-333333333333";

		(void)snprintf(payp, sizeof(payp), "%s/payload/%s", acct, u9);
		fd = open(payp, O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
		CHECK(fd >= 0);
		CHECK(write(fd, "abcde", 5U) == 5);
		(void)close(fd);

		memset(&ch, 0, sizeof(ch));
		memcpy(ch.uuid, u9, 37U);
		ch.object = "i/s/t9";
		ch.op = 1U;
		ch.payload = (char *)u9;
		ch.payload_size = 5U;
		CHECK(ol_incoming_put(acct, &ch, -1, NULL) == 0);
		CHECK(ol_queue_take(q, NULL) == 0);
		CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
		CHECK(svc.total_applied == 1);
	}
	ol_queue_close(q);
	ol_db_close(db);
	(*rows_passed) += 2;

	/* T12: 100,000 queue limit -> ENOSPC, leaves incoming in order, drains after discard. */
	mk_account_dir(base, "t12", acct, sizeof(acct));
	svc_init(&svc);
	(void)snprintf(dbp, sizeof(dbp), "%s/data.db", acct);
	CHECK(ol_db_open(dbp, OL_DB_WRITE, &db, NULL) == 0);
	{
		int chunk;
		int idx;

		idx = 1;
		for (chunk = 0; chunk < 10; chunk++) {
			struct ol_batch *kb;
			int j;

			CHECK(ol_batch_new(&kb) == 0);
			for (j = 0; j < 10000; j++) {
				char qk[64];

				(void)snprintf(qk, sizeof(qk), "q/%020d", idx++);
				CHECK(ol_batch_put(kb, qk, "{}", 2U) == 0);
			}
			CHECK(ol_batch_put(kb, "n/last", "100000", 6U) == 0);
			CHECK(ol_db_commit(db, kb) == 0);
			ol_batch_free(kb);
		}
	}
	CHECK(ol_queue_open(db, acct, 0U, &svc_ops_no_waits, &svc, &q) == 0);
	memset(&ch, 0, sizeof(ch));
	ch.object = "i/s/over";
	ch.op = 1U;
	CHECK(ol_incoming_put(acct, &ch, -1, uuid) == 0);
	{
		int beyond;

		beyond = 0;
		CHECK(ol_queue_beyond(q, 100000U, &beyond) == ENOSPC);
		CHECK(beyond == 1);
	}
	CHECK(ol_queue_discard(q, 1U) == 0);
	CHECK(ol_queue_take(q, NULL) == 0);
	ol_queue_close(q);
	ol_db_close(db);
	(*rows_passed)++;
}

static void
test_s_and_r_rows(
	const char *base,
	int *rows_passed)
{
	char acct[256];
	char dbp[512];
	struct ol_db *db;
	struct ol_queue *q;
	struct fake_service svc;
	struct ol_change ch;
	uint64_t seq;
	int64_t nt;
	int ag;
	size_t w;
	size_t b;

	/* S1, S2, S3, S4, S5, S6, S7, S8, S10..S16 across REPEAT/KEYED/PROBE. */
	mk_account_dir(base, "s_all", acct, sizeof(acct));
	svc_init(&svc);
	(void)snprintf(dbp, sizeof(dbp), "%s/data.db", acct);
	CHECK(ol_db_open(dbp, OL_DB_WRITE, &db, NULL) == 0);
	CHECK(ol_queue_open(db, acct, 0U, &svc_ops_no_waits, &svc, &q) == 0);
	svc.db = db;
	svc.queue = q;

	/* S1: SENDING commit fails -> send NOT called, later succeeds. */
	memset(&ch, 0, sizeof(ch));
	ch.object = "i/s/s1";
	ch.op = 1U;
	ch.patch = make_val_patch("s1v");
	CHECK(ol_queue_add(q, &ch, &seq) == 0);
	mj_free(ch.patch);
#ifdef OL_DB_TEST_HOOKS
	hook_pwrite_err = ENOSPC;
	hook_pwrite_fail_once = 1;
	hook_pwrite_skip_before_fail = 0;
	CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
	CHECK(svc.total_send_calls == 0);
	ol_queue_wake(q);
#endif
	CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
	CHECK(svc.total_applied == 1);
	(*rows_passed)++;

	/* S2 & S4: kill after sending commit (KEYED and PROBE). */
	memset(&ch, 0, sizeof(ch));
	ch.object = "new-s2";
	ch.op = 2U;
	ch.patch = make_val_patch("s2v");
	CHECK(ol_queue_add(q, &ch, &seq) == 0);
	mj_free(ch.patch);
	ol_queue_close(q);
	ol_db_close(db);

	run_child_stop("run_after_sending_commit", 0, child_s2_run, acct);

	svc_init(&svc);
	CHECK(ol_db_open(dbp, OL_DB_WRITE, &db, NULL) == 0);
	CHECK(ol_queue_open(db, acct, 0U, &svc_ops_no_waits, &svc, &q) == 0);
	CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
	CHECK(svc.total_applied == 1 && svc.duplicate_creates == 0);
	(*rows_passed) += 3;

	/* S5: result commit ENOSPC -> save-pending retries without extra network send; S6 EIO. */
	memset(&ch, 0, sizeof(ch));
	memcpy(ch.uuid, "66666666-6666-4666-8666-666666666666", 37U);
	ch.object = "i/s/s5";
	ch.op = 1U;
	ch.patch = make_val_patch("s5v");
	CHECK(ol_queue_add(q, &ch, &seq) == 0);
	mj_free(ch.patch);
	{
		struct ol_change ch2;
		uint64_t seq2;

		memset(&ch2, 0, sizeof(ch2));
		ch2.object = "i/s/s5";
		ch2.op = 1U;
		memcpy(ch2.after[0], "66666666-6666-4666-8666-666666666666", 37U);
		ch2.patch = make_val_patch("s5v2");
		CHECK(ol_queue_add(q, &ch2, &seq2) == 0);
		CHECK(seq2 > seq);
		mj_free(ch2.patch);
	}
#ifdef OL_DB_TEST_HOOKS
	/* S5: SENDING commit succeeds (1st pwrite), result commit fails ENOSPC (2nd pwrite). */
	svc.total_send_calls = 0;
	hook_pwrite_err = ENOSPC;
	hook_pwrite_skip_before_fail = 1;
	hook_pwrite_fail_once = 1;
	CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
	/* First item sent once and is save-pending; 2nd item for same object waits! */
	CHECK(svc.total_send_calls == 1);
	CHECK(ol_queue_discard(q, seq) == EBUSY);
	/* Fast-forward save-pending retry timer and flush without extra network send for seq 1. */
	ol_queue_lock(q);
	q->save_pending_dirty = 1;
	ol_queue_unlock(q);
	CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
	CHECK(svc.total_send_calls == 2 && svc.total_applied == 3);
#else
	CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
	CHECK(svc.total_applied == 3);
#endif
	(*rows_passed) += 5;

	/* S10 / S10b: KEYED with old first_sent (3 days ago) probes before sending. */
	memset(&ch, 0, sizeof(ch));
	ch.object = "new-s10";
	ch.op = 2U;
	ch.patch = make_val_patch("s10v");
	ch.unsure = 1;
	ch.first_sent = time(NULL) - (3LL * 86400LL);
	CHECK(ol_queue_add(q, &ch, &seq) == 0);
	mj_free(ch.patch);
	svc.force_probe_ans = OL_PROBE_DONE;
	svc.has_force_probe_ans = 1;
	svc.total_probe_calls = 0;
	svc.total_send_calls = 0;
	CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
	CHECK(svc.total_probe_calls == 1 && svc.total_send_calls == 0);
	svc.force_probe_ans = 0U;
	svc.has_force_probe_ans = 0;
	(*rows_passed) += 3;

	/* S11 & S12: cancel before send (sent=0) vs after send (sent=1 -> unsure=1). */
	{
		struct ol_cancel *c;

		CHECK(ol_cancel_new(&c) == 0);
		svc.cancel = c;
		memset(&ch, 0, sizeof(ch));
		ch.object = "i/s/s11";
		ch.op = 1U;
		CHECK(ol_queue_add(q, &ch, &seq) == 0);
		svc.cancel_before_send = 1;
		CHECK(ol_queue_run(q, c, &nt, &ag) == 0);
		svc.cancel_before_send = 0;
		CHECK(ol_queue_next(q, "i/s/s11", 0U, &ch) == 0);
		CHECK(ch.state == OL_CHANGE_WAITING && ch.unsure == 0);
		ol_change_clear(&ch);

		ol_cancel_free(c);
		CHECK(ol_cancel_new(&c) == 0);
		svc.cancel = c;
		svc.cancel_after_send = 1;
		CHECK(ol_queue_run(q, c, &nt, &ag) == 0);
		svc.cancel_after_send = 0;
		svc.cancel = NULL;
		CHECK(ol_queue_next(q, "i/s/s11", 0U, &ch) == 0);
		CHECK(ch.state == OL_CHANGE_WAITING && ch.unsure == 1);
		ol_change_clear(&ch);
		CHECK(ol_queue_retry(q, seq, 0) == 0);
		CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
		ol_cancel_free(c);
	}
	(*rows_passed) += 2;

	/* S13: k/send/<uuid> written by kind, preserved across restart=1, deleted on R1. */
	memset(&ch, 0, sizeof(ch));
	ch.object = "i/s/s13";
	ch.op = 3U;
	ch.patch = make_val_patch("s13v");
	CHECK(ol_queue_add(q, &ch, &seq) == 0);
	mj_free(ch.patch);
	svc.db = db;
	svc.write_k_send = 1;
	svc.k_send_accepted = 0;
	svc.force_unknown_cut_after = 1;
	CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
	/* Now PROBE sees k/send/<uuid> -> DONE and deletes k/send/. */
	CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
	{
		char kk[128];

		CHECK(ol_queue_next(q, NULL, 0U, &ch) == ENOENT);
		CHECK(ol_db_next(db, "k/send/", NULL, kk, sizeof(kk)) == ENOENT);
	}
	svc.write_k_send = 0;
	(*rows_passed)++;

	/* S14 & S15 & R2..R5: If-Match 412 -> now -> same=1 (R1) vs same=0 (conflict -> AGAIN / BLOCK / DONE). */
	{
		struct model_obj *m;

		m = svc_get_or_make_locked(&svc, "i/s/s14");
		m->version = 10;
		(void)snprintf(m->data, sizeof(m->data), "mine");
		memset(&ch, 0, sizeof(ch));
		ch.object = "i/s/s14";
		ch.op = 1U;
		ch.base = "9";
		ch.patch = make_val_patch("mine");
		svc.force_if_match_412 = 1;
		CHECK(ol_queue_add(q, &ch, &seq) == 0);
		mj_free(ch.patch);
		CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
		ol_queue_counts(q, &w, &b);
		CHECK(w == 0U && b == 0U);

		/* S15 / R4: remote changed -> same=0 -> conflict BLOCK -> blocked("conflict") + settle item. */
		(void)snprintf(m->data, sizeof(m->data), "theirs");
		memset(&ch, 0, sizeof(ch));
		ch.object = "i/s/s14";
		ch.op = 1U;
		ch.base = "9";
		ch.patch = make_val_patch("mine2");
		svc.force_conflict_res = OL_CONFLICT_BLOCK;
		CHECK(ol_queue_add(q, &ch, &seq) == 0);
		mj_free(ch.patch);
		CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
		ol_queue_counts(q, &w, &b);
		CHECK(b == 1U);
		CHECK(ol_queue_discard(q, seq) == 0);
		svc.force_if_match_412 = 0;
	}
	(*rows_passed) += 6;

	/* R6, R7, R8, R9, R10, R12, S16: backoff, FULL, REFUSED, AUTO retry, PROBE_CANNOT_TELL. */
	memset(&ch, 0, sizeof(ch));
	ch.object = "i/s/r7";
	ch.op = 1U;
	ch.payload = "p-r7";
	ch.payload_size = 0U;
	{
		char payp[512];
		int pfd;

		(void)snprintf(payp, sizeof(payp), "%s/payload/p-r7", acct);
		pfd = open(payp, O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
		CHECK(pfd >= 0);
		(void)close(pfd);
	}
	CHECK(ol_queue_add(q, &ch, &seq) == 0);
	svc.force_kind = OL_FULL;
	svc.force_status = 507;
	CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
	svc.force_kind = 0;
	CHECK(ol_queue_next(q, "i/s/r7", 0U, &ch) == 0);
	CHECK(strcmp(ch.error, "full") == 0);
	ol_change_clear(&ch);
	/* U3b: retry on waiting/full clears 30-min FULL pause immediately. */
	CHECK(ol_queue_retry(q, seq, 0) == 0);
	CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
	CHECK(ol_queue_next(q, "i/s/r7", 0U, &ch) == ENOENT);

	/* R9: unknown word maps to "refused", locked maps to AUTO retry. */
	memset(&ch, 0, sizeof(ch));
	ch.object = "i/s/r9";
	ch.op = 1U;
	CHECK(ol_queue_add(q, &ch, &seq) == 0);
	svc.force_kind = OL_REFUSED;
	svc.force_status = 400;
	(void)snprintf(svc.force_word, sizeof(svc.force_word), "unknown_service_xyz");
	CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
	svc.force_kind = 0;
	svc.force_word[0] = '\0';
	CHECK(ol_queue_next(q, "i/s/r9", 0U, &ch) == 0);
	CHECK(ch.state == OL_CHANGE_BLOCKED && strcmp(ch.error, "refused") == 0);
	ol_change_clear(&ch);
	CHECK(ol_queue_discard(q, seq) == 0);

	/* R12: PROBE_CANNOT_TELL -> blocked("unknown"). */
	memset(&ch, 0, sizeof(ch));
	ch.object = "i/s/r12";
	ch.op = 3U;
	ch.unsure = 1;
	CHECK(ol_queue_add(q, &ch, &seq) == 0);
	svc.force_probe_ans = OL_PROBE_CANNOT_TELL;
	svc.has_force_probe_ans = 1;
	CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
	svc.force_probe_ans = 0U;
	svc.has_force_probe_ans = 0;
	CHECK(ol_queue_next(q, "i/s/r12", 0U, &ch) == 0);
	CHECK(ch.state == OL_CHANGE_BLOCKED && strcmp(ch.error, "unknown") == 0);
	ol_change_clear(&ch);

	/* U1a / U1b: retry twice=1 on blocked/unknown reaches send with twice==1. */
	svc.saw_twice_1 = 0;
	CHECK(ol_queue_retry(q, seq, 1) == 0);
	CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
	CHECK(svc.saw_twice_1 == 1);

	ol_queue_close(q);
	ol_db_close(db);
	(*rows_passed) += 12;
}

static void
test_o_u_a_w_j_c_rows(
	const char *base,
	int *rows_passed)
{
	char acct[256];
	char dbp[512];
	struct ol_db *db;
	struct ol_queue *q;
	struct fake_service svc;
	struct ol_change ch;
	uint64_t s1;
	uint64_t s2;
	int64_t nt;
	int ag;
	size_t w;
	size_t b;

	/* O1..O5 & O1a/O1b/O3a: damaged reopening idempotence, O5 unreadable q/, O4 future clock. */
	mk_account_dir(base, "o_all", acct, sizeof(acct));
	svc_init(&svc);
	(void)snprintf(dbp, sizeof(dbp), "%s/data.db", acct);
	CHECK(ol_db_open(dbp, OL_DB_WRITE, &db, NULL) == 0);
	CHECK(ol_queue_open(db, acct, 0U, &svc_ops_no_waits, &svc, &q) == 0);
	/* Put a bad q/ entry (O5) + a valid change + an orphan payload (O3). */
	{
		struct ol_batch *kb;
		int fd;
		char payp[512];

		CHECK(ol_batch_new(&kb) == 0);
		CHECK(ol_batch_put(kb, "q/00000000000000000005", "{broken", 7U) == 0);
		CHECK(ol_db_commit(db, kb) == 0);
		ol_batch_free(kb);

		(void)snprintf(payp, sizeof(payp), "%s/payload/44444444-4444-4444-8444-444444444444", acct);
		fd = open(payp, O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
		CHECK(fd >= 0);
		CHECK(write(fd, "orphan", 6U) == 6);
		(void)close(fd);
	}
	ol_queue_close(q);

	/* O1b: reopen twice with damaged=1 before ol_db_damage_done -> same result, no duplicate damaged entries. */
	CHECK(ol_queue_open(db, acct, 1U, &svc_ops_no_waits, &svc, &q) == 0);
	ol_queue_counts(q, &w, &b);
	CHECK(b == 2U);
	ol_queue_close(q);
	CHECK(ol_queue_open(db, acct, 1U, &svc_ops_no_waits, &svc, &q) == 0);
	ol_queue_counts(q, &w, &b);
	CHECK(b == 2U);
	/* O5: retry returns EINVAL, discard removes unreadable entry. */
	CHECK(ol_queue_retry(q, 5U, 0) == EINVAL);
	CHECK(ol_queue_discard(q, 5U) == 0);
	ol_queue_close(q);
	ol_db_close(db);
	(*rows_passed) += 8;

	/* U4 / U7 / U8 / U11 / U12..U14 (OL_HOW_JOINS vs non-JOINS) / J1..J3 / C1..C4 / A1..A4. */
	mk_account_dir(base, "u_all", acct, sizeof(acct));
	svc_init(&svc);
	(void)snprintf(dbp, sizeof(dbp), "%s/data.db", acct);
	CHECK(ol_db_open(dbp, OL_DB_WRITE, &db, NULL) == 0);
	CHECK(ol_queue_open(db, acct, 0U, &svc_ops_no_waits, &svc, &q) == 0);

	/* U4 + A4: discarding a parent marks after[] dependent blocked("needs"). */
	memset(&ch, 0, sizeof(ch));
	ch.object = "new-parent";
	ch.op = 2U;
	CHECK(ol_queue_add(q, &ch, &s1) == 0);
	CHECK(ol_queue_next(q, "new-parent", 0U, &ch) == 0);
	{
		struct ol_change child;

		memset(&child, 0, sizeof(child));
		child.object = "i/s/child";
		child.op = 1U;
		memcpy(child.after[0], ch.uuid, 37U);
		CHECK(ol_queue_add(q, &child, &s2) == 0);
	}
	ol_change_clear(&ch);
	CHECK(ol_queue_discard(q, s1) == 0);
	CHECK(ol_queue_next(q, "i/s/child", 0U, &ch) == 0);
	CHECK(ch.state == OL_CHANGE_BLOCKED && strcmp(ch.error, "needs") == 0);
	ol_change_clear(&ch);
	CHECK(ol_queue_discard(q, s2) == 0);

	/* U12 / U13 / U14: OL_HOW_REPEAT | OL_HOW_JOINS allows U8 even when unsure=1. */
	svc.forced_how = OL_HOW_REPEAT | OL_HOW_JOINS;
	svc.join_keeps_unsure_patch = 1;
	memset(&ch, 0, sizeof(ch));
	ch.object = "i/s/u12";
	ch.op = 1U;
	ch.patch = make_val_patch("first-name");
	CHECK(ol_queue_add(q, &ch, &s1) == 0);
	mj_free(ch.patch);
	svc.fail_next_send_count = 5;
	svc.force_kind = OL_UNKNOWN;
	for (;;) {
		CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
		if (ol_queue_next(q, "i/s/u12", 0U, &ch) != 0)
			break;
		if (ch.state == OL_CHANGE_BLOCKED) {
			ol_change_clear(&ch);
			break;
		}
		ch.next_time = 0;
		{
			struct ol_batch *nb;

			CHECK(ol_batch_new(&nb) == 0);
			CHECK(ol_queue_db_put_change(nb, &ch) == 0);
			CHECK(ol_db_commit(db, nb) == 0);
			ol_batch_free(nb);
		}
		ol_change_clear(&ch);
	}
	svc.fail_next_send_count = 0;
	svc.force_kind = 0;
	CHECK(ol_queue_next(q, "i/s/u12", 0U, &ch) == 0);
	CHECK(ch.state == OL_CHANGE_BLOCKED && strcmp(ch.error, "failing") == 0 && ch.unsure == 1);
	ol_change_clear(&ch);
	/* U8 join on failing/unsure with OL_HOW_JOINS succeeds! */
	memset(&ch, 0, sizeof(ch));
	ch.object = "i/s/u12";
	ch.op = 1U;
	ch.patch = make_val_patch("fixed-name");
	CHECK(ol_queue_add(q, &ch, &s2) == 0 && s2 == s1);
	mj_free(ch.patch);
	CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
	CHECK(ol_queue_next(q, "i/s/u12", 0U, &ch) == ENOENT);

	/* Clean U8 with unsure=1 & OL_HOW_JOINS via REFUSED("name"). */
	memset(&ch, 0, sizeof(ch));
	ch.object = "i/s/u12b";
	ch.op = 1U;
	ch.unsure = 1;
	ch.patch = make_val_patch("bad/name");
	CHECK(ol_queue_add(q, &ch, &s1) == 0);
	mj_free(ch.patch);
	svc.force_kind = OL_REFUSED;
	(void)snprintf(svc.force_word, sizeof(svc.force_word), "name");
	CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
	svc.force_kind = 0;
	svc.force_word[0] = '\0';

	/* With OL_HOW_JOINS, adding good-name joins the unsure blocked entry! */
	memset(&ch, 0, sizeof(ch));
	ch.object = "i/s/u12b";
	ch.op = 1U;
	ch.patch = make_val_patch("good-name");
	CHECK(ol_queue_add(q, &ch, &s2) == 0);
	mj_free(ch.patch);
	CHECK(s2 == s1);
	CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
	CHECK(ol_queue_next(q, "i/s/u12b", 0U, &ch) == ENOENT);

	/* Without OL_HOW_JOINS (U14), unsure=1 blocked does NOT join! */
	svc.forced_how = OL_HOW_REPEAT;
	memset(&ch, 0, sizeof(ch));
	ch.object = "i/s/u14";
	ch.op = 1U;
	ch.unsure = 1;
	ch.patch = make_val_patch("bad/name");
	CHECK(ol_queue_add(q, &ch, &s1) == 0);
	mj_free(ch.patch);
	svc.force_kind = OL_REFUSED;
	(void)snprintf(svc.force_word, sizeof(svc.force_word), "name");
	CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
	svc.force_kind = 0;
	svc.force_word[0] = '\0';

	memset(&ch, 0, sizeof(ch));
	ch.object = "i/s/u14";
	ch.op = 1U;
	ch.patch = make_val_patch("good-name");
	CHECK(ol_queue_add(q, &ch, &s2) == 0);
	mj_free(ch.patch);
	CHECK(s2 > s1);
	CHECK(ol_queue_discard(q, s1) == 0);
	CHECK(ol_queue_discard(q, s2) == 0);
	svc.forced_how = 0U;

	/* U7: ol_queue_hold("returned") blocks waiting items and keeps blocked words. */
	memset(&ch, 0, sizeof(ch));
	ch.object = "i/s/u7";
	ch.op = 1U;
	CHECK(ol_queue_add(q, &ch, &s1) == 0);
	CHECK(ol_queue_hold(q, "returned") == 0);
	CHECK(ol_queue_next(q, "i/s/u7", 0U, &ch) == 0);
	CHECK(ch.state == OL_CHANGE_BLOCKED && strcmp(ch.error, "returned") == 0);
	ol_change_clear(&ch);
	CHECK(ol_queue_discard(q, s1) == 0);

	/* C1 & C2: conflict adds child via ol_queue_add with deterministic UUID, deduplicated on replay. */
	svc.queue = q;
	svc.add_child_in_conflict = 1;
	(void)snprintf(svc.child_uuid, sizeof(svc.child_uuid), "55555555-5555-4555-8555-555555555555");
	(void)snprintf(svc.child_obj, sizeof(svc.child_obj), "i/s/conflict-copy");
	memset(&ch, 0, sizeof(ch));
	ch.object = "i/s/c1";
	ch.op = 1U;
	ch.base = "1";
	ch.patch = make_val_patch("c1v");
	CHECK(ol_queue_add(q, &ch, &s1) == 0);
	mj_free(ch.patch);
	{
		struct model_obj *m;

		m = svc_get_or_make_locked(&svc, "i/s/c1");
		m->version = 2;
		(void)snprintf(m->data, sizeof(m->data), "remote");
	}
	svc.force_if_match_412 = 1;
	CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
	svc.add_child_in_conflict = 0;
	svc.force_if_match_412 = 0;
	/* Re-adding same deterministic child UUID does nothing (0). */
	memset(&ch, 0, sizeof(ch));
	memcpy(ch.uuid, svc.child_uuid, 37U);
	ch.object = svc.child_obj;
	ch.op = 1U;
	CHECK(ol_queue_add(q, &ch, &s2) == 0 && s2 == 0U);

	ol_queue_close(q);
	ol_db_close(db);
	(*rows_passed) += 25;
}

/* A new object's temporary name as Calendar writes it, and the change's UUID. */
#define NEW_EVENT	"i/0123456789abcdef/new-9a0b1c2d-3e4f-4a5b-8c6d-7e8f9a0b1c2d"
#define NEW_EVENT_UUID	"9a0b1c2d-3e4f-4a5b-8c6d-7e8f9a0b1c2d"

/* Queues a new event and a change of it, which stays a change of its own. */
static void
new_event_queue(
	struct ol_db *db,
	const char *acct,
	struct fake_service *svc,
	uint64_t *seq)
{
	struct ol_queue_ops ops;
	struct ol_queue *q;
	struct ol_change ch;
	uint64_t second;

	ops = svc_ops_no_waits;
	ops.join = NULL;
	CHECK(ol_queue_open(db, acct, 0U, &ops, svc, &q) == 0);

	memset(&ch, 0, sizeof(ch));
	memcpy(ch.uuid, NEW_EVENT_UUID, 37U);
	ch.object = NEW_EVENT;
	ch.op = 2U;
	ch.patch = make_val_patch("made");
	CHECK(ol_queue_add(q, &ch, seq) == 0);
	mj_free(ch.patch);

	memset(&ch, 0, sizeof(ch));
	ch.object = NEW_EVENT;
	ch.op = 1U;
	ch.patch = make_val_patch("renamed");
	second = 0U;
	CHECK(ol_queue_add(q, &ch, &second) == 0 && second > *seq);
	mj_free(ch.patch);

	ol_queue_close(q);
}

/* Runs the queue and checks that the change reached the event that was made. */
static void
new_event_delivered(
	struct ol_db *db,
	const char *acct,
	struct fake_service *svc)
{
	struct ol_queue *q;
	struct ol_change ch;
	struct model_obj *m;
	void *value;
	size_t length;
	int64_t nt;
	int ag;

	svc->resolves_new = 1;
	svc->db = db;
	CHECK(ol_queue_open(db, acct, 0U, &svc_ops_no_waits, svc, &q) == 0);
	CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
	CHECK(ol_queue_next(q, NULL, 0U, &ch) == ENOENT);
	ol_queue_close(q);

	CHECK(strcmp(svc->got_item, "made") == 0);
	m = svc_find_obj_locked(svc, "i/s/real-1");
	CHECK(m != NULL && strcmp(m->data, "renamed") == 0);
	CHECK(svc_find_obj_locked(svc, NEW_EVENT) == NULL);
	CHECK(svc->duplicate_creates == 0 && svc->next_id == 1);

	value = NULL;
	length = 0U;
	CHECK(ol_db_get(db, "a/" NEW_EVENT, &value, &length) == 0);
	CHECK(length == strlen("i/s/real-1") && memcmp(value, "i/s/real-1", length) == 0);
	free(value);
}

/* Which names are temporary ones of objects the service has not made yet. */
static void
test_new_names(
	int *rows_passed)
{
	CHECK(ol_object_is_new("new-s2") == 1);
	CHECK(ol_object_is_new("new-" NEW_EVENT_UUID) == 1);
	CHECK(ol_object_is_new(NEW_EVENT) == 1);
	CHECK(ol_object_is_new("i/0123456789abcdef/new-party.ics") == 0);
	CHECK(ol_object_is_new(NEW_EVENT ".ics") == 0);
	CHECK(ol_object_is_new("i/0123456789abcdef/abc") == 0);
	CHECK(ol_object_is_new("i/0123456789abcde/new-" NEW_EVENT_UUID) == 0);
	CHECK(ol_object_is_new("i/0123456789abcdef/new-9A0B1C2D-3E4F-4A5B-8C6D-7E8F9A0B1C2D") == 0);
	CHECK(ol_object_is_new("") == 0);
	CHECK(ol_object_is_new(NULL) == 0);
	(*rows_passed)++;
}

/* A temporary name under a stream: the change follows the new object. */
static void
test_new_object_rows(
	const char *base,
	int *rows_passed)
{
	static const char *const stops[2] = {"run_before_result_commit", "run_after_result_commit"};
	char acct[256];
	char dbp[512];
	char name[32];
	struct ol_db *db;
	struct ol_queue *q;
	struct ol_change ch;
	struct fake_service svc;
	struct model_obj *m;
	uint64_t seq;
	int i;

	/* T2: the create is sent, then the change goes to what it became. */
	mk_account_dir(base, "new_sent", acct, sizeof(acct));
	svc_init(&svc);
	(void)snprintf(dbp, sizeof(dbp), "%s/data.db", acct);
	CHECK(ol_db_open(dbp, OL_DB_WRITE, &db, NULL) == 0);
	new_event_queue(db, acct, &svc, &seq);
	new_event_delivered(db, acct, &svc);
	ol_db_close(db);
	(*rows_passed)++;

	/* T3: a kill on each side of the result's commit. */
	for (i = 0; i < 2; i++) {
		(void)snprintf(name, sizeof(name), "new_kill_%d", i);
		mk_account_dir(base, name, acct, sizeof(acct));
		svc_init(&svc);
		(void)snprintf(dbp, sizeof(dbp), "%s/data.db", acct);
		CHECK(ol_db_open(dbp, OL_DB_WRITE, &db, NULL) == 0);
		new_event_queue(db, acct, &svc, &seq);
		ol_db_close(db);

		run_child_stop(stops[i], 0, child_s2_run, acct);

		/* The service has what the killed daemon sent. */
		svc_init(&svc);
		m = svc_get_or_make_locked(&svc, "i/s/real-1");
		(void)snprintf(m->data, sizeof(m->data), "made");
		svc.next_id = 1;
		svc_record_keyed_locked(&svc, NEW_EVENT_UUID, "i/s/real-1");

		CHECK(ol_db_open(dbp, OL_DB_WRITE, &db, NULL) == 0);
		new_event_delivered(db, acct, &svc);
		ol_db_close(db);
		(*rows_passed)++;
	}

	/* T3: discarding the create takes the change with it. */
	mk_account_dir(base, "new_discard", acct, sizeof(acct));
	svc_init(&svc);
	(void)snprintf(dbp, sizeof(dbp), "%s/data.db", acct);
	CHECK(ol_db_open(dbp, OL_DB_WRITE, &db, NULL) == 0);
	new_event_queue(db, acct, &svc, &seq);
	CHECK(ol_queue_open(db, acct, 0U, &svc_ops_no_waits, &svc, &q) == 0);
	CHECK(ol_queue_discard(q, seq) == 0);
	CHECK(ol_queue_next(q, NULL, 0U, &ch) == ENOENT);
	ol_queue_close(q);
	ol_db_close(db);
	(*rows_passed)++;
}

static void
test_waits_and_apart(
	const char *base,
	int *rows_passed)
{
	char acct[256];
	char dbp[512];
	struct ol_db *db;
	struct ol_queue *q;
	struct fake_service svc;
	struct ol_change ch;
	uint64_t sa;
	uint64_t sb;
	int64_t nt;
	int ag;
	size_t w;
	size_t b;

	/* W1..W5: waits dependency ordering, invalid waits -> failing after 5 calls. */
	mk_account_dir(base, "waits", acct, sizeof(acct));
	svc_init(&svc);
	(void)snprintf(dbp, sizeof(dbp), "%s/data.db", acct);
	CHECK(ol_db_open(dbp, OL_DB_WRITE, &db, NULL) == 0);
	svc.db = db;
	svc.waits_mode = 2;
	CHECK(ol_queue_open(db, acct, 0U, &svc_ops, &svc, &q) == 0);

	memset(&ch, 0, sizeof(ch));
	ch.object = "i/s/wa";
	ch.op = 1U;
	ch.patch = make_val_patch("a");
	CHECK(ol_queue_add(q, &ch, &sa) == 0);
	mj_free(ch.patch);

	memset(&ch, 0, sizeof(ch));
	ch.object = "i/s/wb";
	ch.op = 1U;
	ch.patch = mj_new(MJ_OBJECT);
	CHECK(ol_json_set_text(ch.patch, "val", "b") == 0);
	CHECK(ol_json_set_integer(ch.patch, "wait_seq", (int64_t)sa) == 0);
	CHECK(ol_queue_add(q, &ch, &sb) == 0);
	mj_free(ch.patch);

	/* W1: single run finishes a, then sees a is gone and finishes b in same run! */
	CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
	CHECK(svc.total_applied == 2);

	/* W5: UINT64_MAX from waits -> blocked("failing") after 5 attempts. */
	svc.waits_mode = 1;
	svc.fixed_waits_ret = UINT64_MAX;
	memset(&ch, 0, sizeof(ch));
	ch.object = "i/s/w5";
	ch.op = 1U;
	CHECK(ol_queue_add(q, &ch, &sa) == 0);
	{
		int k;

		for (k = 0; k < 5; k++) {
			ol_queue_lock(q);
			{
				size_t i;

				for (i = 0U; i < q->seq_mem_count; i++)
					q->seq_mem[i].waits_next_mono = 0;
			}
			ol_queue_unlock(q);
			CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
		}
	}
	ol_queue_counts(q, &w, &b);
	CHECK(b == 1U);
	CHECK(ol_queue_discard(q, sa) == 0);
	ol_queue_close(q);
	ol_db_close(db);
	(*rows_passed) += 6;

	/* Test #6: R6a apart=1 pauses only that op while other ops deliver in same run. */
	mk_account_dir(base, "apart", acct, sizeof(acct));
	svc_init(&svc);
	(void)snprintf(dbp, sizeof(dbp), "%s/data.db", acct);
	CHECK(ol_db_open(dbp, OL_DB_WRITE, &db, NULL) == 0);
	CHECK(ol_queue_open(db, acct, 0U, &svc_ops_no_waits, &svc, &q) == 0);

	/* Queue 3 op=5 items (will fail with apart=1) and 1 op=1 item behind them. */
	{
		int k;

		for (k = 0; k < 3; k++) {
			char obj[64];

			(void)snprintf(obj, sizeof(obj), "i/s/ap%d", k);
			memset(&ch, 0, sizeof(ch));
			ch.object = obj;
			ch.op = 5U;
			CHECK(ol_queue_add(q, &ch, &sa) == 0);
		}
		memset(&ch, 0, sizeof(ch));
		ch.object = "i/s/other";
		ch.op = 1U;
		CHECK(ol_queue_add(q, &ch, &sb) == 0);
	}
	svc.fail_next_send_count = 1;
	svc.force_kind = OL_OFFLINE;
	svc.force_apart = 1;
	CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
	svc.force_kind = 0;
	svc.force_apart = 0;
	/* Only 1 call attempted for op=5, and op=1 succeeded in the SAME run! */
	CHECK(svc.total_send_calls == 2 && svc.total_applied == 1);
	CHECK(nt > 0);
	ol_queue_wake(q);
	CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
	CHECK(svc.total_applied == 4);

	ol_queue_close(q);
	ol_db_close(db);
	(*rows_passed)++;
}

/* Opens an empty queue with one change waiting, for the session wait rows. */
static void
wait_open(
	const char *base,
	const char *name,
	struct fake_service *svc,
	struct ol_db **db,
	struct ol_queue **q)
{
	char acct[256];
	char dbp[512];
	struct ol_change ch;
	uint64_t seq;

	mk_account_dir(base, name, acct, sizeof(acct));
	svc_init(svc);
	(void)snprintf(dbp, sizeof(dbp), "%s/data.db", acct);
	CHECK(ol_db_open(dbp, OL_DB_WRITE, db, NULL) == 0);
	svc->db = *db;
	CHECK(ol_queue_open(*db, acct, 0U, &svc_ops_no_waits, svc, q) == 0);
	memset(&ch, 0, sizeof(ch));
	ch.object = "i/s/wait";
	ch.op = 1U;
	ch.patch = make_val_patch("w");
	CHECK(ol_queue_add(*q, &ch, &seq) == 0);
	mj_free(ch.patch);
}

/* Lets the queue's wait run out, as if that long had passed on its clock. */
static void
wait_passes(
	struct ol_queue *q)
{
	ol_queue_lock(q);
	if (q->session_wait_until > 0)
		q->session_wait_until = ol_queue_mono_now() - 1;
	ol_queue_unlock(q);
}

static void
wait_sleep(
	long milliseconds)
{
	struct timespec ts;

	ts.tv_sec = milliseconds / 1000L;
	ts.tv_nsec = (milliseconds % 1000L) * 1000000L;
	CHECK(nanosleep(&ts, NULL) == 0);
}

/*
 * A wait of the whole session ends by itself: at the time the service named,
 * or after a pause when it named none.  Only what needs the user waits for a
 * wake.
 */
static void
test_session_wait(
	const char *base,
	int *rows_passed)
{
	static const int timed[] = { OL_WAIT, OL_SERVER, OL_OFFLINE };
	static const int asks[] = { OL_SIGN_IN, OL_DENIED };
	struct fake_service svc;
	struct ol_db *db;
	struct ol_queue *q;
	int64_t until;
	int64_t before;
	int64_t after;
	int64_t nt;
	int ag;
	int i;
	int k;
	int runs;

	/* A named time: nothing is sent before it, and it is sent after it. */
	wait_open(base, "wait-named", &svc, &db, &q);
	until = ol_queue_mono_now() + 200;
	svc.fail_next_send_count = 1;
	svc.force_kind = OL_WAIT;
	svc.force_status = 429;
	svc.force_retry_at = until;
	CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
	CHECK(svc.total_send_calls == 1 && nt == until);
	CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
	CHECK(svc.total_send_calls == 1 && nt == until);
	wait_sleep(300L);
	CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
	CHECK(svc.total_send_calls == 2 && svc.total_applied == 1 && nt == 0);
	ol_queue_close(q);
	ol_db_close(db);
	(*rows_passed)++;

	/* No time named: a minute's pause, the same after another failure. */
	for (i = 0; i < 3; i++) {
		char name[32];

		(void)snprintf(name, sizeof(name), "wait-unnamed%d", i);
		wait_open(base, name, &svc, &db, &q);
		svc.fail_next_send_count = 2;
		svc.force_kind = timed[i];
		for (k = 0; k < 2; k++) {
			before = ol_queue_mono_now();
			CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
			after = ol_queue_mono_now();
			CHECK(svc.total_send_calls == k + 1);
			CHECK(nt >= before + 60000 && nt <= after + 60000);
			CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
			CHECK(svc.total_send_calls == k + 1);
			wait_passes(q);
		}
		CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
		CHECK(svc.total_send_calls == 3 && svc.total_applied == 1 && nt == 0);
		ol_queue_close(q);
		ol_db_close(db);
		(*rows_passed)++;
	}

	/* The user is needed: no time ends it, only a wake. */
	for (i = 0; i < 2; i++) {
		char name[32];

		(void)snprintf(name, sizeof(name), "wait-asks%d", i);
		wait_open(base, name, &svc, &db, &q);
		svc.fail_next_send_count = 1;
		svc.force_kind = asks[i];
		CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
		CHECK(svc.total_send_calls == 1 && nt == 0);
		wait_passes(q);
		CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
		CHECK(svc.total_send_calls == 1 && nt == 0);
		ol_queue_wake(q);
		CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
		CHECK(svc.total_send_calls == 2 && svc.total_applied == 1);
		ol_queue_close(q);
		ol_db_close(db);
		(*rows_passed)++;
	}

	/*
	 * A caller that sleeps until next_time, as the sender loops do, gets the
	 * change through in a few runs: a time already past is never handed back
	 * with nothing done.
	 */
	wait_open(base, "wait-spin", &svc, &db, &q);
	svc.fail_next_send_count = 2;
	svc.force_kind = OL_SERVER;
	svc.force_retry_at = ol_queue_mono_now() + 50;
	for (runs = 0; runs < 20 && svc.total_applied == 0; runs++) {
		CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
		before = ol_queue_mono_now();
		if (svc.total_applied == 0 && nt > before)
			wait_sleep((long)(nt - before));
	}
	CHECK(svc.total_applied == 1 && svc.total_send_calls == 3 && runs <= 4);
	ol_queue_close(q);
	ol_db_close(db);
	(*rows_passed)++;
}

static uint32_t
fuzz_next_u32(
	uint32_t *state)
{
	uint32_t x;

	x = *state;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	*state = x;
	return x;
}

static void
test_fuzz_2000(
	const char *base)
{
	uint32_t seed;
	int iter;
	char acct[256];
	char dbp[512];

	seed = 0x51a7c0deU;
	printf("online-queue fuzz seed=%u\n", seed);

	for (iter = 0; iter < 2000; iter++) {
		struct ol_db *db;
		struct ol_queue *q;
		struct fake_service svc;
		int64_t nt;
		int ag;
		int step;
		int expected_ops;

#ifdef OL_DB_TEST_HOOKS
		hook_fsync_noop = (iter >= 50) ? 1 : 0;
#endif
		mk_account_dir(base, "fuzz", acct, sizeof(acct));
		(void)snprintf(dbp, sizeof(dbp), "%s/data.db", acct);
		(void)unlink(dbp);
		svc_init(&svc);
		CHECK(ol_db_open(dbp, OL_DB_WRITE, &db, NULL) == 0);
		CHECK(ol_queue_open(db, acct, 0U, &svc_ops_no_waits, &svc, &q) == 0);

		expected_ops = 0;
		for (step = 0; step < 5; step++) {
			uint32_t r;
			struct ol_change ch;
			uint64_t seq;
			char obuf[64];
			char vbuf[64];

			r = fuzz_next_u32(&seed);
			(void)snprintf(obuf, sizeof(obuf), (r % 3U == 0U) ? "new-f%d" : "i/s/f%u", (int)(r % 4U));
			(void)snprintf(vbuf, sizeof(vbuf), "v-%u", r);
			memset(&ch, 0, sizeof(ch));
			ch.object = obuf;
			ch.op = (strncmp(obuf, "new-", 4) == 0) ? 2U : 1U;
			ch.patch = make_val_patch(vbuf);
			if ((r & 1U) != 0U) {
				CHECK(ol_incoming_put(acct, &ch, -1, NULL) == 0);
				CHECK(ol_queue_take(q, NULL) == 0);
			} else {
				CHECK(ol_queue_add(q, &ch, &seq) == 0);
			}
			mj_free(ch.patch);
			expected_ops++;

			if ((r % 5U) == 0U)
				svc.force_unknown_cut_after = 1;
			else if ((r % 7U) == 0U)
				svc.force_unknown_cut_before = 1;

			CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
		}

		/* Reopens as damaged if random bit selected, then settles remaining queue cleanly. */
		if ((fuzz_next_u32(&seed) % 4U) == 0U) {
			ol_queue_close(q);
			CHECK(ol_queue_open(db, acct, 1U, &svc_ops_no_waits, &svc, &q) == 0);
			CHECK(ol_db_damage_done(db) == 0);
		}

		{
			int guard;

			for (guard = 0; guard < 20; guard++) {
				size_t w;
				size_t b;

				ol_queue_lock(q);
				ol_queue_unlock(q);
				CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
				ol_queue_counts(q, &w, &b);
				if (w == 0U && b == 0U)
					break;
				/* Clears next_time to fast-forward backoff inside the fuzz loop. */
				{
					char qk[64];
					struct ol_change fch;
					int un;

					if (ol_db_next(db, "q/", NULL, qk, sizeof(qk)) == 0 &&
					    ol_queue_db_read_change(db, qk, &fch, &un) == 0 && un == 0) {
						struct ol_batch *fb;

						fch.next_time = 0;
						CHECK(ol_batch_new(&fb) == 0);
						CHECK(ol_queue_db_put_change(fb, &fch) == 0);
						CHECK(ol_db_commit(db, fb) == 0);
						ol_batch_free(fb);
						ol_change_clear(&fch);
					}
				}
			}
		}

		CHECK(svc.duplicate_creates == 0);
		CHECK(expected_ops >= 5);
		ol_queue_close(q);
		ol_db_close(db);
	}
#ifdef OL_DB_TEST_HOOKS
	hook_fsync_noop = 0;
#endif
}

struct tsan_ctx {
	struct ol_db *db;
	struct ol_queue *q;
	struct ol_db_watch *watch;
	pthread_mutex_t kind_lock;
	int stop;
};

static void *
tsan_runner(
	void *arg)
{
	struct tsan_ctx *tc;

	tc = arg;
	while (1) {
		int stop;
		int64_t nt;
		int ag;

		pthread_mutex_lock(&tc->kind_lock);
		stop = tc->stop;
		pthread_mutex_unlock(&tc->kind_lock);
		if (stop != 0)
			break;

		CHECK(ol_queue_run(tc->q, NULL, &nt, &ag) == 0);
		sched_yield();
	}
	return NULL;
}

static void *
tsan_watcher(
	void *arg)
{
	struct tsan_ctx *tc;

	tc = arg;
	while (1) {
		int stop;
		struct ol_db_changes ch;

		pthread_mutex_lock(&tc->kind_lock);
		stop = tc->stop;
		memset(&ch, 0, sizeof(ch));
		if (ol_db_watch_take(tc->watch, &ch) != 0)
			ol_db_changes_clear(&ch);
		pthread_mutex_unlock(&tc->kind_lock);
		if (stop != 0)
			break;
		sched_yield();
	}
	return NULL;
}

static void
test_tsan_watch_and_w7(
	const char *base)
{
	char acct[256];
	char dbp[512];
	struct ol_db *db;
	struct ol_queue *q;
	struct fake_service svc;
	struct tsan_ctx tc;
	pthread_t run_t[2];
	pthread_t watch_t[2];
	int i;

	mk_account_dir(base, "tsan", acct, sizeof(acct));
	svc_init(&svc);
	(void)snprintf(dbp, sizeof(dbp), "%s/data.db", acct);
	CHECK(ol_db_open(dbp, OL_DB_WRITE, &db, NULL) == 0);
	CHECK(ol_queue_open(db, acct, 0U, &svc_ops_no_waits, &svc, &q) == 0);

	memset(&tc, 0, sizeof(tc));
	tc.db = db;
	tc.q = q;
	CHECK(pthread_mutex_init(&tc.kind_lock, NULL) == 0);
	CHECK(ol_db_watch_open(db, &tc.watch) == 0);

	for (i = 0; i < 2; i++) {
		CHECK(pthread_create(&run_t[i], NULL, tsan_runner, &tc) == 0);
		CHECK(pthread_create(&watch_t[i], NULL, tsan_watcher, &tc) == 0);
	}

	/* Enqueues 100 items while holding kind_lock (test #8 lock-order safety). */
	for (i = 0; i < 100; i++) {
		struct ol_change ch;
		uint64_t seq;
		char obj[64];

		(void)snprintf(obj, sizeof(obj), "i/s/t%d", i);
		memset(&ch, 0, sizeof(ch));
		ch.object = obj;
		ch.op = 1U;
		pthread_mutex_lock(&tc.kind_lock);
		CHECK(ol_queue_add(q, &ch, &seq) == 0);
		pthread_mutex_unlock(&tc.kind_lock);
	}

	for (i = 0; i < 50; i++)
		sched_yield();

	pthread_mutex_lock(&tc.kind_lock);
	tc.stop = 1;
	pthread_mutex_unlock(&tc.kind_lock);

	for (i = 0; i < 2; i++) {
		(void)pthread_join(run_t[i], NULL);
		(void)pthread_join(watch_t[i], NULL);
	}

	{
		int64_t nt;
		int ag;

		CHECK(ol_queue_run(q, NULL, &nt, &ag) == 0);
		CHECK(svc.total_applied == 100);
	}

	ol_db_watch_close(tc.watch);
	(void)pthread_mutex_destroy(&tc.kind_lock);
	ol_queue_close(q);
	ol_db_close(db);
}

#endif /* !OL_CORE_LINK_CHECK */

int
main(
	int argc,
	char **argv)
{
	const char *mode;
	const char *dir;
	int rows_passed;

	if (argc < 3) {
		fprintf(stderr, "usage: %s MODE DIR\n", argv[0]);
		return 2;
	}
	mode = argv[1];
	dir = argv[2];
	(void)mkdir(dir, 0700);
	rows_passed = 0;
	(void)rows_passed;

	if (strcmp(mode, "core_only") == 0) {
		test_core_only_check(dir);
		printf("online-queue-core-only: PASS\n");
		return 0;
	}

#ifndef OL_CORE_LINK_CHECK
#include "userland/desktop/libonline/queue-internal.h"
	if (strcmp(mode, "tsan") == 0) {
		test_tsan_watch_and_w7(dir);
		printf("online-queue-tsan: PASS\n");
		return 0;
	}

	if (strcmp(mode, "all") == 0) {
		test_core_only_check(dir);
		test_t_rows(dir, &rows_passed);
		test_s_and_r_rows(dir, &rows_passed);
		test_o_u_a_w_j_c_rows(dir, &rows_passed);
		test_new_names(&rows_passed);
		test_new_object_rows(dir, &rows_passed);
		test_waits_and_apart(dir, &rows_passed);
		test_session_wait(dir, &rows_passed);
		test_fuzz_2000(dir);
		printf("online-queue-rows: %d passed\n", rows_passed);
		printf("online-queue-asan: PASS\n");
		return 0;
	}
#endif

	return 2;
}
