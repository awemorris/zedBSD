/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test suite for incremental sync marks and page engine (sync.[ch]).
 */

#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/queue.h"
#include "userland/desktop/libonline/queue-internal.h"
#include "userland/desktop/libonline/sync.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define CHECK(cond) do { \
	if (!(cond)) { \
		fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
		exit(1); \
	} \
} while (0)

struct test_page_spec {
	struct ol_item items[16];
	size_t count;
	const char *next;
	const char *done;
	unsigned skipped;
	unsigned kind;
	int use_extra;
	const char *extra_key;
	const char *extra_val;
	int mutate_queue_on_call;
	int trigger_page_touch_after_serial;
	struct ol_db *db;
	struct ol_queue *queue;
};

struct test_fetch_ctx {
	struct test_page_spec *specs;
	size_t spec_count;
	size_t index;
	size_t calls;
	char *seen_marks[32];
	int seen_whole[32];
	struct ol_batch *last_extra;
	int repeat_next_mode;
	int ten_k_mode;
	int sweep_big_mode;
};

static char *hook_stop_tag;

void
ol_test_stop_hook(
	const char *tag)
{
	if (hook_stop_tag != NULL && tag != NULL && strcmp(hook_stop_tag, tag) == 0)
		raise(SIGKILL);
}

static void
fake_fetch(
	void *context,
	const char *mark,
	int whole,
	struct ol_page *page,
	struct ol_outcome *outcome)
{
	struct test_fetch_ctx *ctx;
	struct test_page_spec *sp;
	size_t idx;

	ctx = context;
	idx = ctx->calls;
	if (idx < 32U) {
		ctx->seen_marks[idx] = mark != NULL ? strdup(mark) : NULL;
		ctx->seen_whole[idx] = whole;
	}
	ctx->calls++;

	if (ctx->repeat_next_mode != 0) {
		page->next = "SAME_NEXT";
		outcome->kind = OL_DONE;
		return;
	}

	if (ctx->ten_k_mode != 0) {
		static char next_buf[32];

		(void)snprintf(next_buf, sizeof(next_buf), "p%zu", ctx->calls);
		page->next = next_buf;
		outcome->kind = OL_DONE;
		return;
	}

	if (ctx->index >= ctx->spec_count) {
		outcome->kind = OL_BROKEN;
		return;
	}

	sp = &ctx->specs[ctx->index++];
	if (sp->kind != OL_DONE) {
		outcome->kind = sp->kind;
		return;
	}

	if (sp->mutate_queue_on_call != 0 && sp->queue != NULL) {
		struct ol_change ch;
		uint64_t seq;
		char kbuf[OL_DB_KEY_MAX + 1U];

		(void)ol_key(kbuf, sizeof(kbuf), "inbox", "overlap");
		memset(&ch, 0, sizeof(ch));
		ch.object = kbuf;
		ch.op = 1U;
		seq = 0U;
		CHECK(ol_queue_add(sp->queue, &ch, &seq) == 0);
		ol_queue_lock(sp->queue);
		ol_queue_record_settled_locked(sp->queue, kbuf, ol_db_serial(sp->db) + 1ULL);
		ol_queue_unlock(sp->queue);
		{
			struct ol_batch *b;
			unsigned char *ibuf;
			size_t ilen;

			CHECK(ol_batch_new(&b) == 0);
			CHECK(ol_sync_format_item('L', 1U, "newer-local", 11U, &ibuf, &ilen) == 0);
			CHECK(ol_batch_put(b, kbuf, ibuf, ilen) == 0);
			free(ibuf);
			CHECK(ol_db_commit(sp->db, b) == 0);
			ol_batch_free(b);
		}
	}

	page->items = sp->items;
	page->count = sp->count;
	page->next = (char *)sp->next;
	page->done = (char *)sp->done;
	page->skipped = sp->skipped;
	if (sp->use_extra != 0) {
		CHECK(ol_batch_new(&ctx->last_extra) == 0);
		CHECK(ol_batch_put(ctx->last_extra, sp->extra_key, sp->extra_val, strlen(sp->extra_val)) == 0);
		page->extra = ctx->last_extra;
	}
	outcome->kind = OL_DONE;
}

static unsigned
noop_how(
	void *context,
	const struct ol_change *change)
{
	(void)context;
	(void)change;
	return OL_HOW_REPEAT;
}

static void
noop_send(
	void *context,
	struct ol_change *change,
	const void *item,
	size_t length,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	(void)context;
	(void)change;
	(void)item;
	(void)length;
	(void)settle;
	outcome->kind = OL_DONE;
}

static unsigned
noop_probe(
	void *context,
	struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	(void)context;
	(void)change;
	(void)settle;
	outcome->kind = OL_DONE;
	return OL_PROBE_DONE;
}

static void
noop_now(
	void *context,
	const struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	(void)context;
	(void)change;
	(void)settle;
	outcome->kind = OL_DONE;
}

static int
noop_same(
	void *context,
	const struct ol_change *change,
	const struct ol_settle *settle)
{
	(void)context;
	(void)change;
	(void)settle;
	return 0;
}

static unsigned
noop_conflict(
	void *context,
	struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	(void)context;
	(void)change;
	(void)settle;
	(void)outcome;
	return OL_CONFLICT_DONE;
}

static int
noop_join(
	void *context,
	struct ol_change *earlier,
	const struct ol_change *later)
{
	(void)context;
	(void)earlier;
	(void)later;
	return 0;
}

static const struct ol_queue_ops test_qops = {
	noop_how,
	noop_send,
	noop_probe,
	noop_now,
	noop_same,
	noop_conflict,
	noop_join,
	NULL
};

static void
test_key_and_time(void)
{
	char key[600];
	char big_id[600];
	int err;

	CHECK(ol_key(key, sizeof(key), "a/b%c", "id\x01/1") == 0);
	CHECK(strcmp(key, "i/a%2Fb%25c/id%01%2F1") == 0);

	memset(big_id, 'x', 520U);
	big_id[520] = '\0';
	err = ol_key(key, sizeof(key), "s", big_id);
	CHECK(err == EMSGSIZE);

	CHECK(ol_time_read(1000, 500) == 500);
	CHECK(ol_time_read(400, 500) == 400);
	CHECK(ol_time_read(0, 500) == 0);
	CHECK(ol_time_read_ahead(1000 + 1800, 1000, 1800) == 2800);
	CHECK(ol_time_read_ahead(1000 + 1801, 1000, 1800) == 1000);
}

static void
test_pages_and_extra(const char *dir)
{
	char dbp[512];
	struct ol_db *db;
	struct test_page_spec specs[4];
	struct test_fetch_ctx ctx;
	struct ol_outcome outcome;
	int again;
	void *val;
	size_t len;
	int gone;
	char k1[512];
	char k2[512];

	(void)snprintf(dbp, sizeof(dbp), "%s/pages.db", dir);
	CHECK(ol_db_open(dbp, OL_DB_WRITE, &db, NULL) == 0);

	memset(specs, 0, sizeof(specs));
	/* Empty page with next, followed by out-of-order / duplicate items, then gone + reappear + extra. */
	specs[0].kind = OL_DONE;
	specs[0].count = 0U;
	specs[0].next = "n1";

	specs[1].kind = OL_DONE;
	specs[1].items[0].id = "b";
	specs[1].items[0].value = "vb1";
	specs[1].items[0].length = 3U;
	specs[1].items[1].id = "a";
	specs[1].items[1].value = "va1";
	specs[1].items[1].length = 3U;
	specs[1].items[2].id = "b";
	specs[1].items[2].value = "vb2";
	specs[1].items[2].length = 3U;
	specs[1].count = 3U;
	specs[1].next = "n2";
	specs[1].skipped = 2U;

	specs[2].kind = OL_DONE;
	specs[2].items[0].id = "a";
	specs[2].items[0].gone = 1;
	specs[2].items[1].id = "a";
	specs[2].items[1].value = "va2";
	specs[2].items[1].length = 3U;
	specs[2].count = 2U;
	specs[2].done = "d1";
	specs[2].use_extra = 1;
	specs[2].extra_key = "k/extra";
	specs[2].extra_val = "extra-val";

	memset(&ctx, 0, sizeof(ctx));
	ctx.specs = specs;
	ctx.spec_count = 3U;
	memset(&outcome, 0, sizeof(outcome));
	CHECK(ol_sync_run(db, NULL, "inbox", "90d", fake_fetch, &ctx, NULL, &again, &outcome) == 0);
	CHECK(outcome.kind == OL_DONE);
	CHECK(ctx.calls == 3U);
	CHECK(ctx.seen_whole[0] == 1 && ctx.seen_marks[0] == NULL);
	CHECK(strcmp(ctx.seen_marks[1], "n1") == 0);
	CHECK(strcmp(ctx.seen_marks[2], "n2") == 0);

	CHECK(ol_key(k1, sizeof(k1), "inbox", "a") == 0);
	CHECK(ol_key(k2, sizeof(k2), "inbox", "b") == 0);
	CHECK(ol_item_get(db, k1, &val, &len, &gone) == 0);
	CHECK(gone == 0 && len == 3U && memcmp(val, "va2", 3U) == 0);
	free(val);

	CHECK(ol_item_get(db, k2, &val, &len, &gone) == 0);
	CHECK(gone == 0 && len == 3U && memcmp(val, "vb2", 3U) == 0);
	free(val);

	CHECK(ol_db_get(db, "k/extra", &val, &len) == 0);
	CHECK(len == 9U && memcmp(val, "extra-val", 9U) == 0);
	free(val);

	ol_batch_free(ctx.last_extra);
	free(ctx.seen_marks[0]);
	free(ctx.seen_marks[1]);
	free(ctx.seen_marks[2]);

	/* Same next twice -> OL_BROKEN. */
	memset(&ctx, 0, sizeof(ctx));
	ctx.repeat_next_mode = 1;
	CHECK(ol_sync_run(db, NULL, "inbox", "90d", fake_fetch, &ctx, NULL, &again, &outcome) == 0);
	CHECK(outcome.kind == OL_BROKEN);
	CHECK(ctx.calls == 2U);
	free(ctx.seen_marks[0]);
	free(ctx.seen_marks[1]);

	/* Missing both next and done -> OL_BROKEN. */
	memset(specs, 0, sizeof(specs));
	specs[0].kind = OL_DONE;
	memset(&ctx, 0, sizeof(ctx));
	ctx.specs = specs;
	ctx.spec_count = 1U;
	CHECK(ol_sync_run(db, NULL, "inbox", "90d", fake_fetch, &ctx, NULL, &again, &outcome) == 0);
	CHECK(outcome.kind == OL_BROKEN);
	free(ctx.seen_marks[0]);

	/* 10,000 pages cap -> OL_BROKEN. */
	memset(&ctx, 0, sizeof(ctx));
	ctx.ten_k_mode = 1;
	CHECK(ol_sync_run(db, NULL, "s10k", "all", fake_fetch, &ctx, NULL, &again, &outcome) == 0);
	CHECK(outcome.kind == OL_BROKEN);
	CHECK(ctx.calls == 10000U);
	{
		size_t i;

		for (i = 0U; i < 32U; i++)
			free(ctx.seen_marks[i]);
	}

	ol_db_close(db);
}

static void
test_invalidation_and_x(const char *dir)
{
	char sub[256];
	char dbp[512];
	struct ol_db *db;
	struct ol_queue *q;
	struct test_page_spec specs[3];
	struct test_fetch_ctx ctx;
	struct ol_outcome outcome;
	int again;
	char k1[512];
	char k2[512];
	void *val;
	size_t len;
	int gone;
	struct ol_change qch;
	uint64_t qseq;

	(void)snprintf(sub, sizeof(sub), "%s/inv", dir);
	(void)mkdir(sub, 0700);
	(void)snprintf(dbp, sizeof(dbp), "%s/data.db", sub);
	CHECK(ol_db_open(dbp, OL_DB_WRITE, &db, NULL) == 0);
	CHECK(ol_queue_open(db, sub, 0U, &test_qops, NULL, &q) == 0);

	/* Seed items "keep" and "drop" via initial sync. */
	memset(specs, 0, sizeof(specs));
	specs[0].kind = OL_DONE;
	specs[0].items[0].id = "keep";
	specs[0].items[0].value = "vkeep";
	specs[0].items[0].length = 5U;
	specs[0].items[1].id = "drop";
	specs[0].items[1].value = "vdrop";
	specs[0].items[1].length = 5U;
	specs[0].count = 2U;
	specs[0].done = "d1";

	memset(&ctx, 0, sizeof(ctx));
	ctx.specs = specs;
	ctx.spec_count = 1U;
	CHECK(ol_sync_run(db, q, "inbox", "30d", fake_fetch, &ctx, NULL, &again, &outcome) == 0);
	CHECK(outcome.kind == OL_DONE);
	free(ctx.seen_marks[0]);

	/* Queue a local change on "keep" so it must survive as 'X' when gone or swept. */
	CHECK(ol_key(k1, sizeof(k1), "inbox", "keep") == 0);
	CHECK(ol_key(k2, sizeof(k2), "inbox", "drop") == 0);
	memset(&qch, 0, sizeof(qch));
	qch.object = k1;
	qch.op = 1U;
	CHECK(ol_queue_add(q, &qch, &qseq) == 0);

	/* Scope change triggers FULL; existing items survive until SWEEP finishes. */
	memset(specs, 0, sizeof(specs));
	specs[0].kind = OL_DONE;
	specs[0].items[0].id = "newone";
	specs[0].items[0].value = "vnew";
	specs[0].items[0].length = 4U;
	specs[0].count = 1U;
	specs[0].next = "n1";

	specs[1].kind = OL_SERVER;

	memset(&ctx, 0, sizeof(ctx));
	ctx.specs = specs;
	ctx.spec_count = 2U;
	CHECK(ol_sync_run(db, q, "inbox", "90d", fake_fetch, &ctx, NULL, &again, &outcome) == 0);
	CHECK(outcome.kind == OL_SERVER);
	free(ctx.seen_marks[0]);
	free(ctx.seen_marks[1]);
	/* "drop" must still be visible while FULL is incomplete! */
	CHECK(ol_item_get(db, k2, &val, &len, &gone) == 0);
	free(val);

	/* Complete FULL sync: SWEEP deletes "drop" and turns "keep" into 'X'. */
	memset(specs, 0, sizeof(specs));
	specs[0].kind = OL_DONE;
	specs[0].done = "d2";
	memset(&ctx, 0, sizeof(ctx));
	ctx.specs = specs;
	ctx.spec_count = 1U;
	CHECK(ol_sync_run(db, q, "inbox", "90d", fake_fetch, &ctx, NULL, &again, &outcome) == 0);
	CHECK(outcome.kind == OL_DONE);
	free(ctx.seen_marks[0]);

	CHECK(ol_item_get(db, k2, &val, &len, &gone) == ENOENT);
	CHECK(ol_item_get(db, k1, &val, &len, &gone) == 0);
	CHECK(gone == 1 && len == 5U && memcmp(val, "vkeep", 5U) == 0);
	free(val);

	/* Deleting m/inbox externally forces FULL and still sweeps gone items cleanly. */
	{
		struct ol_batch *b;

		CHECK(ol_batch_new(&b) == 0);
		CHECK(ol_batch_delete(b, "m/inbox") == 0);
		CHECK(ol_db_commit(db, b) == 0);
		ol_batch_free(b);
	}
	memset(specs, 0, sizeof(specs));
	specs[0].kind = OL_DONE;
	specs[0].done = "d3";
	memset(&ctx, 0, sizeof(ctx));
	ctx.specs = specs;
	ctx.spec_count = 1U;
	CHECK(ol_sync_run(db, q, "inbox", "90d", fake_fetch, &ctx, NULL, &again, &outcome) == 0);
	CHECK(outcome.kind == OL_DONE);
	CHECK(ctx.seen_whole[0] == 1);
	free(ctx.seen_marks[0]);

	/* ol_sync_reset followed by ol_sync_run drops unreferenced items on completion. */
	CHECK(ol_sync_reset(db, "inbox") == 0);
	memset(specs, 0, sizeof(specs));
	specs[0].kind = OL_DONE;
	specs[0].done = "d4";
	memset(&ctx, 0, sizeof(ctx));
	ctx.specs = specs;
	ctx.spec_count = 1U;
	CHECK(ol_sync_run(db, q, "inbox", "90d", fake_fetch, &ctx, NULL, &again, &outcome) == 0);
	CHECK(outcome.kind == OL_DONE);
	CHECK(ctx.seen_whole[0] == 1);
	free(ctx.seen_marks[0]);
	{
		char knew[512];

		CHECK(ol_key(knew, sizeof(knew), "inbox", "newone") == 0);
		CHECK(ol_item_get(db, knew, &val, &len, &gone) == ENOENT);
	}

	/* MARK_GONE: 1st..3rd reset retries once immediately; 4th sets 6h retry_at. */
	memset(specs, 0, sizeof(specs));
	specs[0].kind = OL_MARK_GONE;
	specs[1].kind = OL_DONE;
	specs[1].done = "d5";
	memset(&ctx, 0, sizeof(ctx));
	ctx.specs = specs;
	ctx.spec_count = 2U;
	CHECK(ol_sync_run(db, q, "inbox", "90d", fake_fetch, &ctx, NULL, &again, &outcome) == 0);
	CHECK(outcome.kind == OL_DONE && ctx.calls == 2U);
	free(ctx.seen_marks[0]);
	free(ctx.seen_marks[1]);

	/* 2nd, 3rd, and 4th MARK_GONE within 24h -> 4th enters 6-hour wait. */
	specs[0].kind = OL_MARK_GONE;
	specs[1].kind = OL_DONE;
	specs[1].done = "d6";
	memset(&ctx, 0, sizeof(ctx));
	ctx.specs = specs;
	ctx.spec_count = 2U;
	CHECK(ol_sync_run(db, q, "inbox", "90d", fake_fetch, &ctx, NULL, &again, &outcome) == 0);
	free(ctx.seen_marks[0]);
	free(ctx.seen_marks[1]);

	memset(&ctx, 0, sizeof(ctx));
	ctx.specs = specs;
	ctx.spec_count = 2U;
	CHECK(ol_sync_run(db, q, "inbox", "90d", fake_fetch, &ctx, NULL, &again, &outcome) == 0);
	free(ctx.seen_marks[0]);
	free(ctx.seen_marks[1]);

	memset(specs, 0, sizeof(specs));
	specs[0].kind = OL_MARK_GONE;
	memset(&ctx, 0, sizeof(ctx));
	ctx.specs = specs;
	ctx.spec_count = 1U;
	CHECK(ol_sync_run(db, q, "inbox", "90d", fake_fetch, &ctx, NULL, &again, &outcome) == 0);
	CHECK(outcome.kind == OL_MARK_GONE);
	CHECK(outcome.retry_at > 0);
	free(ctx.seen_marks[0]);

	/* Immediate re-run respects 6-hour wait without calling fetch. */
	memset(&ctx, 0, sizeof(ctx));
	ctx.specs = specs;
	ctx.spec_count = 1U;
	CHECK(ol_sync_run(db, q, "inbox", "90d", fake_fetch, &ctx, NULL, &again, &outcome) == 0);
	CHECK(outcome.kind == OL_MARK_GONE && ctx.calls == 0U);

	/* ol_sync_forget removes mark and unqueued items, preserving X for queued ones. */
	CHECK(ol_sync_forget(db, "inbox") == 0);
	CHECK(ol_db_get(db, "m/inbox", &val, &len) == ENOENT);
	CHECK(ol_item_get(db, k1, &val, &len, &gone) == 0);
	CHECK(gone == 1);
	free(val);

	ol_queue_close(q);
	ol_db_close(db);
}

static void
test_overlap_retry_and_4th(const char *dir)
{
	char sub[256];
	char dbp[512];
	struct ol_db *db;
	struct ol_queue *q;
	struct test_page_spec specs[5];
	struct test_fetch_ctx ctx;
	struct ol_outcome outcome;
	int again;
	char k[512];
	void *val;
	size_t len;
	int gone;

	(void)snprintf(sub, sizeof(sub), "%s/overlap", dir);
	(void)mkdir(sub, 0700);
	(void)snprintf(dbp, sizeof(dbp), "%s/data.db", sub);
	CHECK(ol_db_open(dbp, OL_DB_WRITE, &db, NULL) == 0);
	CHECK(ol_queue_open(db, sub, 0U, &test_qops, NULL, &q) == 0);

	/* Every fetch attempt hits an overlap settled after serial_before: retries 3 times, commits 4th with *again = 1. */
	memset(specs, 0, sizeof(specs));
	{
		size_t i;

		for (i = 0U; i < 4U; i++) {
			specs[i].kind = OL_DONE;
			specs[i].items[0].id = "overlap";
			specs[i].items[0].value = "from-page";
			specs[i].items[0].length = 9U;
			specs[i].count = 1U;
			specs[i].done = "d-ov";
			specs[i].mutate_queue_on_call = 1;
			specs[i].db = db;
			specs[i].queue = q;
		}
	}

	memset(&ctx, 0, sizeof(ctx));
	ctx.specs = specs;
	ctx.spec_count = 4U;
	CHECK(ol_sync_run(db, q, "inbox", "all", fake_fetch, &ctx, NULL, &again, &outcome) == 0);
	CHECK(outcome.kind == OL_DONE);
	CHECK(ctx.calls == 4U);
	CHECK(again == 1);

	CHECK(ol_key(k, sizeof(k), "inbox", "overlap") == 0);
	CHECK(ol_item_get(db, k, &val, &len, &gone) == 0);
	CHECK(len == 9U && memcmp(val, "from-page", 9U) == 0);
	free(val);

	{
		size_t i;

		for (i = 0U; i < 4U; i++)
			free(ctx.seen_marks[i]);
	}

	ol_queue_close(q);
	ol_db_close(db);
}

int
main(
	int argc,
	char **argv)
{
	const char *dir;

	if (argc < 2) {
		fprintf(stderr, "usage: %s DIR\n", argv[0]);
		return 2;
	}
	dir = argv[1];

	test_key_and_time();
	test_pages_and_extra(dir);
	test_invalidation_and_x(dir);
	test_overlap_retry_and_4th(dir);

	printf("online-sync: PASS\n");
	return 0;
}
