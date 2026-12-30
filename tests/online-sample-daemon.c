/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reference synchronization daemon for the sample service (tests/online-fake/sample.py).
 *
 * Demonstrates one incremental stream ("items"), KEYED creation, REPEAT
 * ETag-checked updates and deletes, PROBE content uploads, extra account
 * configuration, and urgent/command handlers over libonline's ol_daemon_main.
 */

#include "userland/desktop/libonline/daemon.h"
#include "userland/desktop/libonline/detail.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/keep.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Sample queue operation numbers. */
#define SAMPLE_OP_CREATE	1U
#define SAMPLE_OP_PATCH		2U
#define SAMPLE_OP_DELETE	3U
#define SAMPLE_OP_UPLOAD	4U
#define SAMPLE_OP_APART		5U

/* Sample kind-specific control opcodes (256+). */
#define SAMPLE_CTL_URGENT	256U
#define SAMPLE_CTL_COMMAND	257U
#define SAMPLE_CTL_WRITE_CHECK	258U

#ifndef SAMPLE_DEFAULT_PORT
#define SAMPLE_DEFAULT_PORT	4443U
#endif
#ifndef SAMPLE_APART_PORT
#define SAMPLE_APART_PORT	1U
#endif
#ifndef SAMPLE_CA_FILE
#define SAMPLE_CA_FILE		NULL
#endif
#ifndef SAMPLE_HOST_STR
#define SAMPLE_HOST_STR		"127.0.0.1"
#endif

/*
 * Per-worker kind state initialized in begin and torn down in end.
 */
struct sample_worker_state {
	struct ol_worker *worker;
	char base_url[128];
	char host_buf[64];
	const char *hosts[1];
	int is_extra;
	pthread_t helper;
	int helper_started;
	pthread_mutex_t lock;
	pthread_cond_t cond;
	int stop;
	int held;
};

static const char *const sample_hosts_unused[] = { SAMPLE_HOST_STR };

/*
 * Service descriptor table; test builds override SAMPLE_DEFAULT_PORT and
 * SAMPLE_CA_FILE at compile time.
 */
static const struct ol_service sample_services[] = {
	{
		KL_ONLINE_SERVICE_MICROSOFT_WORK,
		"https://" SAMPLE_HOST_STR,
		sample_hosts_unused,
		1U,
		SAMPLE_CA_FILE,
		OL_NAME_USER
	},
	{
		KL_ONLINE_SERVICE_GOOGLE,
		"https://" SAMPLE_HOST_STR,
		sample_hosts_unused,
		1U,
		SAMPLE_CA_FILE,
		OL_NAME_USER
	}
};

/*
 * Process-wide map from worker pointers to sample_worker_state protected by
 * state_map_lock, avoiding global mutable singletons per worker.
 */
static pthread_mutex_t state_map_lock = PTHREAD_MUTEX_INITIALIZER;

/* One round's sync: the page given last, which ol_sync_run does not release. */
struct sample_sync {
	struct ol_worker *worker;
	struct ol_page page;
};
static struct sample_worker_state *state_map[64];
static unsigned sample_begin_count;
static unsigned sample_end_count;
static unsigned sample_seq_counter;
static unsigned sample_last_begin_seq;
static unsigned sample_last_end_seq;

static struct sample_worker_state *sample_find_state(const struct ol_worker *worker);
static void sample_register_state(struct sample_worker_state *st);
static void sample_unregister_state(struct sample_worker_state *st);
static void *sample_helper_fn(void *arg);
static void sample_call(struct ol_worker *worker, const char *method, const char *path, const char *etag, const char *body, size_t body_len, int body_fd, int64_t body_file_len, unsigned flags, struct ol_outcome *outcome);
static void sample_fetch_page(void *context, const char *mark, int whole, struct ol_page *page, struct ol_outcome *outcome);
static void sample_page_release(struct ol_page *page);
static unsigned sample_how(void *context, const struct ol_change *change);
static void sample_send(void *context, struct ol_change *change, const void *item, size_t length, struct ol_settle *settle, struct ol_outcome *outcome);
static unsigned sample_probe(void *context, struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
static void sample_now(void *context, const struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
static int sample_same(void *context, const struct ol_change *change, const struct ol_settle *settle);
static unsigned sample_conflict(void *context, struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
static int sample_begin(struct ol_worker *worker);
static void sample_round(struct ol_worker *worker, unsigned why, struct ol_outcome *outcome);
static void sample_end(struct ol_worker *worker);
static int sample_command(struct ol_worker *worker, unsigned op, struct mj_value *json, struct mj_value **answer);
static int sample_urgent(struct ol_worker *worker, unsigned op, struct mj_value *json, struct mj_value **answer);
static struct ol_extra *sample_extra(size_t *count);
static int sample_unsent(struct ol_worker *worker, struct ol_unsent *unsent);
static int sample_keep(struct ol_worker *worker, char *parent, size_t parent_room, char *name, size_t name_room);
static int sample_forget(struct ol_worker *worker);
#ifdef SAMPLE_ENABLE_HOLD
static int sample_hold(struct ol_worker *worker, int on);
#endif

static const struct ol_queue_ops sample_queue_ops = {
	sample_how,
	sample_send,
	sample_probe,
	sample_now,
	sample_same,
	sample_conflict,
	NULL,
	NULL
};

static const struct ol_daemon_kind sample_kind = {
	"sample",
	KL_ONLINE_USE_MAIL,
	sample_services,
	sizeof(sample_services) / sizeof(sample_services[0]),
	2U,
	NULL,
	&sample_queue_ops,
	sample_begin,
	sample_round,
	sample_end,
	sample_command,
	5000LL,
	300000LL,
	900000LL,
	"sample.background",
	NULL,
	sample_extra,
	sample_urgent,
	NULL,
	NULL,
	sample_unsent,
	sample_keep,
	sample_forget,
#ifdef SAMPLE_ENABLE_HOLD
	sample_hold
#else
	NULL
#endif
};

/*
 * Entry point running the sample synchronization daemon.
 */
int
main(
	int argc,
	char **argv)
{
	return ol_daemon_main(&sample_kind, argc, argv);
}

/* Finds the sample_worker_state associated with worker. */
static struct sample_worker_state *
sample_find_state(
	const struct ol_worker *worker)
{
	size_t i;
	struct sample_worker_state *found;

	found = NULL;
	(void)pthread_mutex_lock(&state_map_lock);
	for (i = 0U; i < 64U; i++) {
		if (state_map[i] != NULL && state_map[i]->worker == worker) {
			found = state_map[i];
			break;
		}
	}
	(void)pthread_mutex_unlock(&state_map_lock);
	return found;
}

/* Registers st in state_map. */
static void
sample_register_state(
	struct sample_worker_state *st)
{
	size_t i;

	(void)pthread_mutex_lock(&state_map_lock);
	for (i = 0U; i < 64U; i++) {
		if (state_map[i] == NULL) {
			state_map[i] = st;
			break;
		}
	}
	(void)pthread_mutex_unlock(&state_map_lock);
}

/* Removes st from state_map. */
static void
sample_unregister_state(
	struct sample_worker_state *st)
{
	size_t i;

	(void)pthread_mutex_lock(&state_map_lock);
	for (i = 0U; i < 64U; i++) {
		if (state_map[i] == st) {
			state_map[i] = NULL;
			break;
		}
	}
	(void)pthread_mutex_unlock(&state_map_lock);
}

/* Background per-worker helper thread stopped cleanly in sample_end. */
static void *
sample_helper_fn(
	void *arg)
{
	struct sample_worker_state *st;

	st = (struct sample_worker_state *)arg;
	(void)pthread_mutex_lock(&st->lock);
	while (st->stop == 0)
		(void)pthread_cond_wait(&st->cond, &st->lock);
	(void)pthread_mutex_unlock(&st->lock);
	return NULL;
}

/* Performs one HTTPS call using ol_session (accountd) or ol_http (extra). */
static void
sample_call(
	struct ol_worker *worker,
	const char *method,
	const char *path,
	const char *etag,
	const char *body,
	size_t body_len,
	int body_fd,
	int64_t body_file_len,
	unsigned flags,
	struct ol_outcome *outcome)
{
	struct sample_worker_state *st;
	struct ol_call call;
	struct ol_header hdr;
	char url[512];
	int err;

	memset(outcome, 0, sizeof(*outcome));
	st = sample_find_state(worker);
	if (st == NULL) {
		outcome->kind = OL_FAILED;
		return;
	}

	if (strncmp(path, "https://", 8) == 0)
		(void)snprintf(url, sizeof(url), "%s", path);
	else
		(void)snprintf(url, sizeof(url), "%s%s", st->base_url, path);

	memset(&call, 0, sizeof(call));
	ol_request_init(&call.request);
	call.request.method = method;
	call.request.url = url;
	call.request.hosts = st->hosts;
	call.request.host_count = 1U;
	call.request.body = body;
	call.request.body_length = body_len;
	call.request.body_file = body_fd;
	call.request.body_file_length = body_file_len;
	call.request.cancel = ol_worker_cancel(worker);
	if (etag != NULL && etag[0] != '\0') {
		hdr.name = "If-Match";
		hdr.value = etag;
		call.request.headers = &hdr;
		call.request.header_count = 1U;
	}
	call.flags = flags;
	call.cost = 1U;

	if (ol_worker_session(worker) != NULL && (flags & OL_CALL_PLAIN) == 0U) {
		ol_session_call(ol_worker_session(worker), ol_worker_http(worker), &call, outcome);
		return;
	}

	call.request.auth = OL_AUTH_NONE;
	err = ol_http_exchange(ol_worker_http(worker), &call.request, &outcome->reply);
	outcome->status = outcome->reply.status;
	if (err == ECANCELED) {
		outcome->kind = OL_CANCELLED;
	} else if (err != 0) {
		outcome->kind = (flags & OL_CALL_WRITE) != 0U && outcome->reply.sent != 0 ? OL_UNKNOWN : OL_OFFLINE;
	} else if (outcome->reply.status >= 200 && outcome->reply.status < 300) {
		outcome->kind = OL_DONE;
	} else if (outcome->reply.status == 404) {
		outcome->kind = (flags & OL_CALL_MARK) != 0U ? OL_MARK_GONE : OL_MISSING;
	} else if (outcome->reply.status == 409 || outcome->reply.status == 412) {
		outcome->kind = OL_CONFLICT;
	} else if (outcome->reply.status == 410) {
		outcome->kind = OL_MARK_GONE;
	} else if (outcome->reply.status == 429 || outcome->reply.status == 503) {
		outcome->kind = OL_WAIT;
	} else {
		outcome->kind = OL_REFUSED;
	}
}

/* Fetches one delta page from /v1/items/changes for ol_sync_run. */
static void
sample_fetch_page(
	void *context,
	const char *mark,
	int whole,
	struct ol_page *page,
	struct ol_outcome *outcome)
{
	struct sample_sync *sync;
	struct ol_worker *worker;
	char path[512];
	struct mj_value *root;
	struct mj_value *items;
	struct mj_value *it;
	size_t count;
	size_t idx;
	const char *next_url;
	const char *done_url;

	(void)whole;
	sync = (struct sample_sync *)context;
	worker = sync->worker;
	sample_page_release(&sync->page);
	memset(page, 0, sizeof(*page));

	if (mark != NULL && mark[0] != '\0')
		(void)snprintf(path, sizeof(path), "%s", mark);
	else
		(void)snprintf(path, sizeof(path), "/v1/items/changes?mark=0&top=10");

	sample_call(worker, "GET", path, NULL, NULL, 0U, -1, 0, OL_CALL_MARK, outcome);
	if (outcome->kind != OL_DONE)
		return;

	root = NULL;
	if (ol_json_parse(outcome->reply.body, outcome->reply.length, &root) != 0) {
		outcome->kind = OL_BROKEN;
		return;
	}
	items = ol_json_array(root, "items");
	count = 0U;
	if (items != NULL) {
		for (it = items->child; it != NULL; it = it->next)
			count++;
	}
	if (count > 0U) {
		page->items = calloc(count, sizeof(*page->items));
		if (page->items == NULL) {
			mj_free(root);
			outcome->kind = OL_FAILED;
			return;
		}
	}

	idx = 0U;
	if (items != NULL) {
		for (it = items->child; it != NULL; it = it->next) {
			const char *id_s;
			int deleted_b;
			char *it_json;
			size_t it_len;

			id_s = ol_json_text(it, "id");
			if (id_s == NULL || id_s[0] == '\0')
				continue;
			deleted_b = 0;
			(void)ol_json_boolean(it, "deleted", &deleted_b);
			page->items[idx].id = strdup(id_s);
			page->items[idx].gone = deleted_b != 0 ? 1 : 0;
			if (deleted_b == 0) {
				it_json = NULL;
				it_len = 0U;
				if (ol_json_write(it, &it_json, &it_len) == 0) {
					page->items[idx].value = it_json;
					page->items[idx].length = it_len;
				}
			}
			idx++;
		}
	}
	page->count = idx;
	next_url = ol_json_text(root, "next");
	done_url = ol_json_text(root, "mark");
	if (next_url != NULL && next_url[0] != '\0')
		page->next = strdup(next_url);
	if (done_url != NULL && done_url[0] != '\0')
		page->done = strdup(done_url);
	mj_free(root);
	sync->page = *page;
}

/* Releases what a page holds. */
static void
sample_page_release(
	struct ol_page *page)
{
	size_t at;

	for (at = 0U; at < page->count; at++) {
		free(page->items[at].id);
		free(page->items[at].value);
	}
	free(page->items);
	free(page->next);
	free(page->done);
	memset(page, 0, sizeof(*page));
}

/* Returns delivery idempotency mode for each sample op. */
static unsigned
sample_how(
	void *context,
	const struct ol_change *change)
{
	(void)context;
	if (change->op == SAMPLE_OP_CREATE)
		return OL_HOW_KEYED;
	if (change->op == SAMPLE_OP_UPLOAD)
		return OL_HOW_PROBE;
	return OL_HOW_REPEAT;
}

/* Extracts the item id after the "i/items/" prefix, or returns NULL. */
static const char *
sample_item_id(
	const char *object)
{
	if (object != NULL && strncmp(object, "i/items/", 8) == 0)
		return object + 8;
	return object;
}

/* Sends one queued sample change to the service. */
static void
sample_send(
	void *context,
	struct ol_change *change,
	const void *item,
	size_t length,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct ol_worker *worker;
	const char *title;
	char body[1024];
	char path[256];
	char key_buf[256];
	const char *id;
	struct mj_value *srv_obj;

	(void)item;
	(void)length;
	worker = (struct ol_worker *)context;
	memset(settle, 0, sizeof(*settle));
	memset(outcome, 0, sizeof(*outcome));

	title = change->patch != NULL ? ol_json_text(change->patch, "title") : "";
	if (title == NULL)
		title = "";

	if (change->op == SAMPLE_OP_CREATE) {
		(void)snprintf(body, sizeof(body), "{\"title\":\"%s\",\"client_id\":\"%s\"}", title, change->uuid);
		sample_call(worker, "POST", "/v1/items", NULL, body, strlen(body), -1, 0, OL_CALL_WRITE, outcome);
		if (outcome->kind == OL_DONE) {
			srv_obj = NULL;
			if (ol_json_parse(outcome->reply.body, outcome->reply.length, &srv_obj) != 0) {
				outcome->kind = OL_UNKNOWN;
				return;
			}
			id = ol_json_text(srv_obj, "id");
			if (id != NULL && id[0] != '\0') {
				(void)ol_key(key_buf, sizeof(key_buf), "items", id);
				settle->key = strdup(key_buf);
				settle->value = malloc(outcome->reply.length);
				if (settle->value != NULL) {
					memcpy(settle->value, outcome->reply.body, outcome->reply.length);
					settle->length = outcome->reply.length;
				}
			}
			mj_free(srv_obj);
		}
		return;
	}

	id = sample_item_id(change->object);
	if (change->op == SAMPLE_OP_PATCH) {
		(void)snprintf(path, sizeof(path), "/v1/items/%s", id);
		(void)snprintf(body, sizeof(body), "{\"title\":\"%s\"}", title);
		sample_call(worker, "PATCH", path, change->base, body, strlen(body), -1, 0, OL_CALL_WRITE, outcome);
		if (outcome->kind == OL_DONE) {
			(void)ol_key(key_buf, sizeof(key_buf), "items", id);
			settle->key = strdup(key_buf);
			settle->value = malloc(outcome->reply.length);
			if (settle->value != NULL) {
				memcpy(settle->value, outcome->reply.body, outcome->reply.length);
				settle->length = outcome->reply.length;
			}
		}
		return;
	}

	if (change->op == SAMPLE_OP_DELETE) {
		(void)snprintf(path, sizeof(path), "/v1/items/%s", id);
		sample_call(worker, "DELETE", path, change->base, NULL, 0U, -1, 0, OL_CALL_WRITE, outcome);
		if (outcome->kind == OL_DONE || outcome->kind == OL_MISSING) {
			outcome->kind = OL_DONE;
			(void)ol_key(key_buf, sizeof(key_buf), "items", id);
			settle->key = strdup(key_buf);
			settle->gone = 1;
		}
		return;
	}

	if (change->op == SAMPLE_OP_UPLOAD) {
		char pay_path[PATH_MAX];
		int pfd;
		struct stat pst;

		(void)snprintf(pay_path, sizeof(pay_path), "%s/payload/%s", ol_worker_directory(worker), change->payload != NULL ? change->payload : "");
		pfd = open(pay_path, O_RDONLY | O_CLOEXEC);
		if (pfd < 0 || fstat(pfd, &pst) != 0) {
			if (pfd >= 0)
				(void)close(pfd);
			outcome->kind = OL_REFUSED;
			(void)snprintf(outcome->word, sizeof(outcome->word), "source");
			return;
		}
		(void)snprintf(path, sizeof(path), "/v1/items/%s/content", id);
		sample_call(worker, "PUT", path, change->base, NULL, 0U, pfd, (int64_t)pst.st_size, OL_CALL_WRITE, outcome);
		(void)close(pfd);
		return;
	}

	if (change->op == SAMPLE_OP_APART) {
		(void)snprintf(path, sizeof(path), "https://127.0.0.1:%u/v1/items/%s", (unsigned)SAMPLE_APART_PORT, id);
		(void)snprintf(body, sizeof(body), "{\"title\":\"%s\"}", title);
		sample_call(worker, "PATCH", path, change->base, body, strlen(body), -1, 0, OL_CALL_WRITE | OL_CALL_PLAIN, outcome);
		if (outcome->kind == OL_OFFLINE || outcome->kind == OL_WAIT || outcome->kind == OL_SERVER)
			outcome->apart = 1;
		return;
	}

	outcome->kind = OL_REFUSED;
}

/* Probes the service when an uncertain change is retried. */
static unsigned
sample_probe(
	void *context,
	struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct ol_worker *worker;
	const char *id;
	char path[256];
	char key_buf[256];

	worker = (struct ol_worker *)context;
	memset(settle, 0, sizeof(*settle));
	memset(outcome, 0, sizeof(*outcome));

	if (change->op == SAMPLE_OP_CREATE) {
		/* Repeats keyed POST; 409 carries the created item id in sample.py. */
		sample_send(context, change, NULL, 0U, settle, outcome);
		if (outcome->kind == OL_DONE)
			return OL_PROBE_DONE;
		if (outcome->kind == OL_CONFLICT && outcome->reply.body != NULL) {
			struct mj_value *obj;
			const char *eid;

			obj = NULL;
			if (ol_json_parse(outcome->reply.body, outcome->reply.length, &obj) == 0) {
				eid = ol_json_text(obj, "id");
				if (eid != NULL && eid[0] != '\0') {
					(void)snprintf(path, sizeof(path), "/v1/items/%s", eid);
					sample_call(worker, "GET", path, NULL, NULL, 0U, -1, 0, 0U, outcome);
					if (outcome->kind == OL_DONE) {
						(void)ol_key(key_buf, sizeof(key_buf), "items", eid);
						settle->key = strdup(key_buf);
						settle->value = malloc(outcome->reply.length);
						if (settle->value != NULL) {
							memcpy(settle->value, outcome->reply.body, outcome->reply.length);
							settle->length = outcome->reply.length;
						}
						mj_free(obj);
						return OL_PROBE_DONE;
					}
				}
				mj_free(obj);
			}
		}
		return OL_PROBE_LATER;
	}

	id = sample_item_id(change->object);
	if (change->op == SAMPLE_OP_UPLOAD) {
		(void)snprintf(path, sizeof(path), "/v1/items/%s/content", id);
		sample_call(worker, "GET", path, NULL, NULL, 0U, -1, 0, 0U, outcome);
		if (outcome->kind == OL_DONE && (uint64_t)outcome->reply.length == change->payload_size)
			return OL_PROBE_DONE;
		return outcome->kind == OL_DONE ? OL_PROBE_NOT_DONE : OL_PROBE_LATER;
	}

	sample_now(context, change, settle, outcome);
	if (outcome->kind != OL_DONE)
		return OL_PROBE_LATER;
	if (sample_same(context, change, settle) != 0)
		return OL_PROBE_DONE;
	return OL_PROBE_NOT_DONE;
}

/* Fetches the current server state for conflict comparison. */
static void
sample_now(
	void *context,
	const struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct ol_worker *worker;
	const char *id;
	char path[256];
	char key_buf[256];

	worker = (struct ol_worker *)context;
	memset(settle, 0, sizeof(*settle));
	memset(outcome, 0, sizeof(*outcome));

	id = sample_item_id(change->object);
	(void)snprintf(path, sizeof(path), "/v1/items/%s", id);
	sample_call(worker, "GET", path, NULL, NULL, 0U, -1, 0, 0U, outcome);
	if (outcome->kind == OL_MISSING) {
		outcome->kind = OL_DONE;
		(void)ol_key(key_buf, sizeof(key_buf), "items", id);
		settle->key = strdup(key_buf);
		settle->gone = 1;
		return;
	}
	if (outcome->kind == OL_DONE) {
		(void)ol_key(key_buf, sizeof(key_buf), "items", id);
		settle->key = strdup(key_buf);
		settle->value = malloc(outcome->reply.length);
		if (settle->value != NULL) {
			memcpy(settle->value, outcome->reply.body, outcome->reply.length);
			settle->length = outcome->reply.length;
		}
	}
}

/* Returns 1 when settle already contains change's mutation. */
static int
sample_same(
	void *context,
	const struct ol_change *change,
	const struct ol_settle *settle)
{
	struct mj_value *obj;
	const char *srv_title;
	const char *want_title;
	int same;

	(void)context;
	if (change->op == SAMPLE_OP_DELETE)
		return settle->gone != 0 ? 1 : 0;
	if (settle->gone != 0 || settle->value == NULL || change->patch == NULL)
		return 0;
	want_title = ol_json_text(change->patch, "title");
	if (want_title == NULL)
		return 0;
	obj = NULL;
	if (ol_json_parse(settle->value, settle->length, &obj) != 0)
		return 0;
	srv_title = ol_json_text(obj, "title");
	same = (srv_title != NULL && strcmp(srv_title, want_title) == 0) ? 1 : 0;
	mj_free(obj);
	return same;
}

/* Blocks conflicting modifications for user choice. */
static unsigned
sample_conflict(
	void *context,
	struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	(void)context;
	(void)change;
	(void)settle;
	(void)outcome;
	return OL_CONFLICT_BLOCK;
}

/* Initializes per-worker state, helper thread and damaged-DB breadcrumb. */
static int
sample_begin(
	struct ol_worker *worker)
{
	struct sample_worker_state *st;
	const char *settings_json;
	unsigned port;

	st = calloc(1U, sizeof(*st));
	if (st == NULL)
		return ENOMEM;
	st->worker = worker;
	(void)pthread_mutex_init(&st->lock, NULL);
	(void)pthread_cond_init(&st->cond, NULL);

	port = (unsigned)SAMPLE_DEFAULT_PORT;
	settings_json = ol_worker_settings(worker);
	if (settings_json != NULL) {
		struct mj_value *obj;
		int64_t pval;

		st->is_extra = 1;
		obj = NULL;
		if (ol_json_parse(settings_json, strlen(settings_json), &obj) == 0) {
			if (ol_json_integer(obj, "port", &pval) == 0 && pval > 0)
				port = (unsigned)pval;
			mj_free(obj);
		}
	}

	(void)snprintf(st->host_buf, sizeof(st->host_buf), "%s:%u", SAMPLE_HOST_STR, port);
	st->hosts[0] = st->host_buf;
	(void)snprintf(st->base_url, sizeof(st->base_url), "https://%s:%u", SAMPLE_HOST_STR, port);

	{
		void *sp_val;
		size_t sp_len;
		char port_str[32];
		int need_forget;

		(void)snprintf(port_str, sizeof(port_str), "%u", port);
		sp_val = NULL;
		sp_len = 0U;
		need_forget = 0;
		if (ol_db_get(ol_worker_db(worker), "k/server_port", &sp_val, &sp_len) == 0) {
			if (strcmp((const char *)sp_val, port_str) != 0)
				need_forget = 1;
			free(sp_val);
		} else {
			need_forget = 0;
		}
		if (need_forget != 0)
			(void)ol_sync_forget(ol_worker_db(worker), "items");
		if (need_forget != 0 || sp_val == NULL) {
			struct ol_batch *sb;

			if (ol_batch_new(&sb) == 0) {
				(void)ol_batch_put(sb, "k/server_port", port_str, strlen(port_str));
				(void)ol_db_commit(ol_worker_db(worker), sb);
				ol_batch_free(sb);
			}
		}
	}

	if (ol_worker_damaged(worker) != 0) {
		char cursor[OL_DB_KEY_MAX + 1U];
		int has_cursor;
		size_t item_count;
		struct ol_batch *b;
		char note[128];

		item_count = 0U;
		has_cursor = 0;
		for (;;) {
			char key[OL_DB_KEY_MAX + 1U];

			if (ol_db_next(ol_worker_db(worker), "i/items/", has_cursor != 0 ? cursor : NULL, key, sizeof(key)) != 0)
				break;
			(void)snprintf(cursor, sizeof(cursor), "%s", key);
			has_cursor = 1;
			item_count++;
		}
		if (ol_batch_new(&b) == 0) {
			(void)snprintf(note, sizeof(note), "damaged:%zu", item_count);
			(void)ol_batch_put(b, "k/damaged_seen", note, strlen(note));
			(void)ol_db_commit(ol_worker_db(worker), b);
			ol_batch_free(b);
		}
	}

	sample_register_state(st);
	(void)pthread_mutex_lock(&state_map_lock);
	sample_begin_count++;
	sample_seq_counter++;
	sample_last_begin_seq = sample_seq_counter;
	(void)pthread_mutex_unlock(&state_map_lock);
	if (pthread_create(&st->helper, NULL, sample_helper_fn, st) == 0)
		st->helper_started = 1;
	return 0;
}

/* Executes one incremental delta sync round for the "items" stream. */
static void
sample_round(
	struct ol_worker *worker,
	unsigned why,
	struct ol_outcome *outcome)
{
	struct sample_sync sync;
	int again;

	(void)why;
	again = 0;
	memset(&sync, 0, sizeof(sync));
	sync.worker = worker;
	(void)ol_sync_run(ol_worker_db(worker),
			  ol_worker_queue(worker),
			  "items",
			  "all",
			  sample_fetch_page,
			  &sync,
			  ol_worker_cancel(worker),
			  &again,
			  outcome);
	sample_page_release(&sync.page);
}

/* Stops helper threads and cleans up per-worker state before begin/exit. */
static void
sample_end(
	struct ol_worker *worker)
{
	struct sample_worker_state *st;

	st = sample_find_state(worker);
	if (st == NULL)
		return;
	(void)pthread_mutex_lock(&st->lock);
	st->stop = 1;
	(void)pthread_cond_broadcast(&st->cond);
	(void)pthread_mutex_unlock(&st->lock);
	if (st->helper_started != 0)
		(void)pthread_join(st->helper, NULL);
	(void)pthread_mutex_lock(&state_map_lock);
	sample_end_count++;
	sample_seq_counter++;
	sample_last_end_seq = sample_seq_counter;
	(void)pthread_mutex_unlock(&state_map_lock);
	sample_unregister_state(st);
	(void)pthread_cond_destroy(&st->cond);
	(void)pthread_mutex_destroy(&st->lock);
	free(st);
}

/* Handles non-urgent kind commands (op 257 and 258) on the worker's thread. */
static int
sample_command(
	struct ol_worker *worker,
	unsigned op,
	struct mj_value *json,
	struct mj_value **answer)
{
	struct mj_value *ans;
	struct sample_worker_state *st;

	(void)json;
	if (op == SAMPLE_CTL_WRITE_CHECK) {
		st = sample_find_state(worker);
		if (st != NULL) {
			int is_held;

			(void)pthread_mutex_lock(&st->lock);
			is_held = st->held;
			(void)pthread_mutex_unlock(&st->lock);
			if (is_held != 0)
				return EROFS;
		}
		ans = mj_new(MJ_OBJECT);
		if (ans == NULL)
			return ENOMEM;
		(void)ol_json_set_integer(ans, "writable", 1);
		*answer = ans;
		return 0;
	}
	if (op != SAMPLE_CTL_COMMAND)
		return ENOTSUP;
	ans = mj_new(MJ_OBJECT);
	if (ans == NULL)
		return ENOMEM;
	(void)ol_json_set_integer(ans, "command", 1);
	(void)ol_json_set_integer(ans, "paused", ol_worker_paused(worker));
	*answer = ans;
	return 0;
}

/* Handles urgent kind commands (op 256) immediately on the main thread. */
static int
sample_urgent(
	struct ol_worker *worker,
	unsigned op,
	struct mj_value *json,
	struct mj_value **answer)
{
	struct mj_value *ans;
	unsigned bc;
	unsigned ec;
	unsigned bs;
	unsigned es;

	(void)worker;
	(void)json;
	if (op != SAMPLE_CTL_URGENT)
		return ENOTSUP;
	ans = mj_new(MJ_OBJECT);
	if (ans == NULL)
		return ENOMEM;
	(void)pthread_mutex_lock(&state_map_lock);
	bc = sample_begin_count;
	ec = sample_end_count;
	bs = sample_last_begin_seq;
	es = sample_last_end_seq;
	(void)pthread_mutex_unlock(&state_map_lock);
	(void)ol_json_set_integer(ans, "urgent", 1);
	(void)ol_json_set_integer(ans, "begin_count", (int64_t)bc);
	(void)ol_json_set_integer(ans, "end_count", (int64_t)ec);
	(void)ol_json_set_integer(ans, "last_begin_seq", (int64_t)bs);
	(void)ol_json_set_integer(ans, "last_end_seq", (int64_t)es);
	*answer = ans;
	return 0;
}

/* Reads optional extra accounts from $HOME/.config/keiland/sample-extra.json. */
static struct ol_extra *
sample_extra(
	size_t *count)
{
	const char *home;
	char path[PATH_MAX];
	int fd;
	struct stat st;
	char *buf;
	size_t off;
	ssize_t got;
	struct mj_value *root;
	struct mj_value *arr;
	struct mj_value *it;
	size_t n;
	struct ol_extra *list;
	size_t idx;

	*count = 0U;
	home = getenv("HOME");
	if (home == NULL || home[0] != '/')
		return NULL;
	if (snprintf(path, sizeof(path), "%s/.config/keiland/sample-extra.json", home) >= (int)sizeof(path))
		return NULL;
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		if (errno == ENOENT)
			errno = 0;
		return NULL;
	}
	if (fstat(fd, &st) != 0 || st.st_size <= 0 || st.st_size > 65536) {
		(void)close(fd);
		errno = EIO;
		return NULL;
	}
	buf = malloc((size_t)st.st_size + 1U);
	if (buf == NULL) {
		(void)close(fd);
		errno = ENOMEM;
		return NULL;
	}
	off = 0U;
	while (off < (size_t)st.st_size) {
		got = read(fd, buf + off, (size_t)st.st_size - off);
		if (got <= 0)
			break;
		off += (size_t)got;
	}
	(void)close(fd);
	buf[off] = '\0';

	root = NULL;
	if (ol_json_parse(buf, off, &root) != 0) {
		free(buf);
		errno = EIO;
		return NULL;
	}
	free(buf);

	arr = ol_json_array(root, "accounts");
	n = 0U;
	if (arr != NULL) {
		for (it = arr->child; it != NULL; it = it->next)
			n++;
	}
	if (n == 0U) {
		mj_free(root);
		errno = 0;
		return NULL;
	}

	list = calloc(n, sizeof(*list));
	if (list == NULL) {
		mj_free(root);
		errno = ENOMEM;
		return NULL;
	}

	idx = 0U;
	for (it = arr->child; it != NULL && idx < n; it = it->next) {
		const char *id_s;
		const char *addr_s;
		int64_t port_v;
		int64_t svc_v;
		char sbuf[128];

		id_s = ol_json_text(it, "id");
		addr_s = ol_json_text(it, "address");
		port_v = (int64_t)SAMPLE_DEFAULT_PORT;
		(void)ol_json_integer(it, "port", &port_v);
		svc_v = (int64_t)KL_ONLINE_SERVICE_MICROSOFT_WORK;
		(void)ol_json_integer(it, "service", &svc_v);
		if (id_s == NULL || id_s[0] == '\0')
			continue;
		(void)snprintf(list[idx].account.id, sizeof(list[idx].account.id), "%s", id_s);
		list[idx].account.service = (unsigned)svc_v;
		list[idx].account.uses = KL_ONLINE_USE_MAIL;
		list[idx].account.state = KL_ONLINE_OK;
		if (addr_s != NULL)
			(void)snprintf(list[idx].account.address, sizeof(list[idx].account.address), "%s", addr_s);
		(void)snprintf(sbuf, sizeof(sbuf), "{\"port\":%lld}", (long long)port_v);
		list[idx].settings = strdup(sbuf);
		idx++;
	}
	mj_free(root);
	*count = idx;
	errno = 0;
	return list;
}

/* Computes a 64-bit mark from <dir>/sample-drafts.txt when present. */
static uint64_t
sample_drafts_mark(
	const char *dir,
	uint64_t *size_out,
	unsigned *count_out)
{
	char path[PATH_MAX];
	int fd;
	struct stat st;
	unsigned char buf[4096];
	uint64_t h;
	unsigned lines;
	ssize_t nr;
	ssize_t i;

	if (size_out != NULL)
		*size_out = 0U;
	if (count_out != NULL)
		*count_out = 0U;
	if (snprintf(path, sizeof(path), "%s/sample-drafts.txt", dir) >= (int)sizeof(path))
		return 0U;
	fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0)
		return 0U;
	if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
		(void)close(fd);
		return 0U;
	}

	h = 14695981039346656037ULL;
	lines = 0U;
	for (;;) {
		nr = read(fd, buf, sizeof(buf));
		if (nr < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (nr == 0)
			break;
		for (i = 0; i < nr; i++) {
			h ^= (uint64_t)buf[i];
			h *= 1099511628211ULL;
			if (buf[i] == '\n')
				lines++;
		}
	}
	(void)close(fd);
	if (lines == 0U && st.st_size > 0)
		lines = 1U;
	h ^= (uint64_t)st.st_size;
	h |= (1ULL << 63);
	if (size_out != NULL)
		*size_out = (uint64_t)st.st_size;
	if (count_out != NULL)
		*count_out = lines;
	return h;
}

/* Adds or increments an item category in ol_unsent. */
static void
sample_unsent_add(
	struct ol_unsent *unsent,
	const char *word,
	uint32_t count,
	int copy)
{
	size_t i;

	if (count == 0U)
		return;
	for (i = 0U; i < unsent->count; i++) {
		if (strcmp(unsent->items[i].word, word) == 0 && unsent->items[i].copy == copy) {
			unsent->items[i].count += count;
			return;
		}
	}
	if (unsent->count < 7U) {
		(void)snprintf(unsent->items[unsent->count].word, sizeof(unsent->items[unsent->count].word), "%s", word);
		unsent->items[unsent->count].count = count;
		unsent->items[unsent->count].copy = copy;
		unsent->count++;
	}
}

/* Counts unsent queue items and out-of-queue drafts for UNSENT and KEEP. */
static int
sample_unsent(
	struct ol_worker *worker,
	struct ol_unsent *unsent)
{
	struct ol_queue *q;
	struct ol_db *db;
	uint64_t after;
	struct ol_change ch;
	uint64_t dsize;
	unsigned dcount;
	uint64_t dmark;
	char mhex[17];
	struct ol_batch *b;
	int err;

	memset(unsent, 0, sizeof(*unsent));
	q = ol_worker_queue(worker);
	db = ol_worker_db(worker);
	if (q == NULL || db == NULL)
		return EIO;

	after = 0U;
	for (;;) {
		const char *word;
		int copy;

		memset(&ch, 0, sizeof(ch));
		if (ol_queue_next(q, NULL, after, &ch) != 0)
			break;
		after = ch.seq;
		if (ch.state == OL_CHANGE_BLOCKED &&
		    (strcmp(ch.error, "unreadable") == 0 || strcmp(ch.error, "damaged") == 0)) {
			ol_change_clear(&ch);
			continue;
		}
		if (ch.unsure != 0) {
			word = "sending";
			copy = 1;
		} else if (ch.op == SAMPLE_OP_CREATE) {
			word = "new";
			copy = 1;
		} else if (ch.op == SAMPLE_OP_DELETE) {
			word = "removed";
			copy = 0;
		} else {
			word = "changed";
			copy = 1;
		}
		sample_unsent_add(unsent, word, 1U, copy);
		if (copy != 0)
			unsent->bytes += ch.payload_size > 0U ? ch.payload_size : 128U;
		ol_change_clear(&ch);
	}

	dsize = 0U;
	dcount = 0U;
	dmark = sample_drafts_mark(ol_worker_directory(worker), &dsize, &dcount);
	if (dcount > 0U) {
		sample_unsent_add(unsent, "draft", dcount, 1);
		unsent->bytes += dsize;
	}
	unsent->mark = dmark;

	(void)snprintf(mhex, sizeof(mhex), "%016llx", (unsigned long long)dmark);
	err = ol_batch_new(&b);
	if (err != 0)
		return err;
	err = ol_batch_put(b, "k/sample_drafts_mark", mhex, strlen(mhex));
	if (err == 0)
		err = ol_db_commit(db, b);
	ol_batch_free(b);
	return err;
}

/* Forwards ol_keep byte progress to ol_worker_progress. */
static void
sample_keep_progress(
	void *context,
	uint64_t done,
	uint64_t total)
{
	ol_worker_progress((struct ol_worker *)context, (int64_t)done, (int64_t)total);
}

/* Exports copyable unsent changes and drafts outside the account directory. */
static int
sample_keep(
	struct ol_worker *worker,
	char *parent,
	size_t parent_room,
	char *name,
	size_t name_room)
{
	const char *home;
	char docs_dir[PATH_MAX];
	char addr_clean[321];
	const struct ol_account *acct;
	time_t now_s;
	struct tm tm_now;
	char date_buf[32];
	char desired_name[512];
	struct ol_unsent u;
	struct ol_keep *k;
	struct ol_queue *q;
	uint64_t after;
	struct ol_change ch;
	char draft_path[PATH_MAX];
	int dfd;
	struct stat dst;
	size_t i;
	int err;

	parent[0] = '\0';
	name[0] = '\0';
	home = getenv("HOME");
	if (home == NULL || home[0] != '/')
		return EINVAL;

	if (snprintf(docs_dir, sizeof(docs_dir), "%s/Documents", home) >= (int)sizeof(docs_dir))
		return ENAMETOOLONG;
	(void)mkdir(docs_dir, 0700);
	if (snprintf(parent, parent_room, "%s/Sample", docs_dir) >= (int)parent_room)
		return ENAMETOOLONG;
	if (mkdir(parent, 0700) != 0 && errno != EEXIST)
		return errno;

	err = sample_unsent(worker, &u);
	if (err != 0)
		return err;

	acct = ol_worker_account(worker);
	(void)snprintf(addr_clean, sizeof(addr_clean), "%s",
		       (acct != NULL && acct->address[0] != '\0') ? acct->address : "account");
	for (i = 0U; addr_clean[i] != '\0'; i++) {
		unsigned char uc = (unsigned char)addr_clean[i];
		if (uc == '/' || uc < 0x20U || uc == 0x7fU)
			addr_clean[i] = '_';
	}
	now_s = time(NULL);
	memset(&tm_now, 0, sizeof(tm_now));
	(void)localtime_r(&now_s, &tm_now);
	(void)strftime(date_buf, sizeof(date_buf), "%Y-%m-%d", &tm_now);
	(void)snprintf(desired_name, sizeof(desired_name), "Unsent %s %s", addr_clean, date_buf);
	if (strlen(desired_name) > 200U)
		desired_name[200] = '\0';

	k = NULL;
	err = ol_keep_open(parent, desired_name, u.bytes, ol_worker_cancel(worker), &k);
	if (err != 0)
		return err;
	ol_keep_set_progress(k, sample_keep_progress, worker);

	q = ol_worker_queue(worker);
	after = 0U;
	for (;;) {
		char rel[128];
		char body_buf[512];
		const char *title;
		int blen;

		memset(&ch, 0, sizeof(ch));
		if (ol_queue_next(q, NULL, after, &ch) != 0)
			break;
		after = ch.seq;
		if (ch.op == SAMPLE_OP_DELETE && ch.unsure == 0) {
			ol_change_clear(&ch);
			continue;
		}
		if (ch.state == OL_CHANGE_BLOCKED &&
		    (strcmp(ch.error, "unreadable") == 0 || strcmp(ch.error, "damaged") == 0)) {
			ol_change_clear(&ch);
			continue;
		}

		title = ch.patch != NULL ? ol_json_text(ch.patch, "title") : "";
		if (title == NULL)
			title = "";
		(void)snprintf(rel, sizeof(rel), "change-%llu-%s.json", (unsigned long long)ch.seq, ch.uuid);
		blen = snprintf(body_buf, sizeof(body_buf), "{\"op\":%u,\"title\":\"%s\"}", ch.op, title);
		if (blen < 0 || (size_t)blen >= sizeof(body_buf))
			blen = (int)(sizeof(body_buf) - 1U);
		err = ol_keep_bytes(k, rel, body_buf, (size_t)blen);
		if (err == 0 && ch.payload != NULL && ch.payload[0] != '\0') {
			char pay_path[PATH_MAX];
			int pfd;
			struct stat pst;

			if (snprintf(pay_path, sizeof(pay_path), "%s/payload/%s",
				     ol_worker_directory(worker), ch.payload) < (int)sizeof(pay_path)) {
				pfd = open(pay_path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
				if (pfd >= 0 && fstat(pfd, &pst) == 0) {
					(void)snprintf(rel, sizeof(rel), "payload-%llu-%s.bin",
						       (unsigned long long)ch.seq, ch.uuid);
					err = ol_keep_file(k, rel, pfd, (uint64_t)pst.st_size, NULL, 0);
				}
				if (pfd >= 0)
					(void)close(pfd);
			}
		}
		ol_change_clear(&ch);
		if (err != 0) {
			ol_keep_abort(k);
			return err;
		}
	}

	if (snprintf(draft_path, sizeof(draft_path), "%s/sample-drafts.txt",
		     ol_worker_directory(worker)) < (int)sizeof(draft_path)) {
		dfd = open(draft_path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
		if (dfd >= 0) {
			if (fstat(dfd, &dst) == 0 && S_ISREG(dst.st_mode))
				err = ol_keep_file(k, "drafts.txt", dfd, (uint64_t)dst.st_size, NULL, (int64_t)dst.st_mtime);
			(void)close(dfd);
			if (err != 0) {
				ol_keep_abort(k);
				return err;
			}
		}
	}

	err = ol_keep_finish(k, name, name_room);
	if (err != 0) {
		ol_keep_abort(k);
		return err;
	}
	return 0;
}

/* Verifies out-of-queue draft mark and optional busy test marker for FORGET and purge. */
static int
sample_forget(
	struct ol_worker *worker)
{
	struct ol_db *db;
	void *val;
	size_t len;
	uint64_t cur_mark;
	char cur_hex[17];
	char busy_path[PATH_MAX];
	struct stat st;

	db = ol_worker_db(worker);
	if (db == NULL)
		return EIO;

	val = NULL;
	len = 0U;
	if (ol_db_get(db, "k/sample_drafts_mark", &val, &len) != 0)
		return EAGAIN;
	cur_mark = sample_drafts_mark(ol_worker_directory(worker), NULL, NULL);
	(void)snprintf(cur_hex, sizeof(cur_hex), "%016llx", (unsigned long long)cur_mark);
	if (len != 16U || memcmp(val, cur_hex, 16U) != 0) {
		free(val);
		return EAGAIN;
	}
	free(val);

	if (snprintf(busy_path, sizeof(busy_path), "%s/sample-in-use", ol_worker_directory(worker)) < (int)sizeof(busy_path) &&
	    lstat(busy_path, &st) == 0) {
		return EBUSY;
	}
	return 0;
}

#ifdef SAMPLE_ENABLE_HOLD
/* Refuses new writes while held and returns EBUSY if an in-progress write exists. */
static int
sample_hold(
	struct ol_worker *worker,
	int on)
{
	struct sample_worker_state *st;
	char wr_path[PATH_MAX];
	struct stat wst;

	st = sample_find_state(worker);
	if (st == NULL)
		return EIO;

	(void)pthread_mutex_lock(&st->lock);
	if (on != 0) {
		st->held = 1;
		if (snprintf(wr_path, sizeof(wr_path), "%s/sample-writing", ol_worker_directory(worker)) < (int)sizeof(wr_path) &&
		    lstat(wr_path, &wst) == 0) {
			st->held = 0;
			(void)pthread_mutex_unlock(&st->lock);
			return EBUSY;
		}
	} else {
		st->held = 0;
	}
	(void)pthread_mutex_unlock(&st->lock);
	return 0;
}
#endif
