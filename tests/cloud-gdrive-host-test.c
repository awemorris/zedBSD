/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test suite for cloudsync/gdrive.[ch] and tests/online-fake/gdrive.py
 * against real ol_accounts, ol_session, ol_http, ol_db, ol_queue, ol_sync_run,
 * cl_store, cl_account, and cl_engine.
 */

#include "userland/desktop/cloudsync/account.h"
#include "userland/desktop/cloudsync/engine.h"
#include "userland/desktop/cloudsync/gdrive.h"
#include "userland/desktop/cloudsync/item.h"
#include "userland/desktop/cloudsync/names.h"
#include "userland/desktop/cloudsync/order.h"
#include "userland/desktop/cloudsync/remote.h"
#include "userland/desktop/cloudsync/store.h"
#include "userland/desktop/cloudsync/tree.h"
#include "userland/desktop/libonline/accounts.h"
#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/http.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/queue.h"
#include "userland/desktop/libonline/session.h"
#include "userland/desktop/libonline/sync.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <openssl/sha.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <syslog.h>
#include <unistd.h>

#define ACCT_ID_GD		"11111111111111111111111111111111"
#define TOK_SENTINEL		"TOK_SENTINEL_GD99"
#define ADDR_SENTINEL		"ADDR_SENTINEL_GD@example.com"
#define SECRET_NAME_SENTINEL	"SECRET_NAME_SENTINEL_FILE.txt"
#define SECRET_ID_SENTINEL	"SECRET_ID_SENTINEL_XYZ"

#define CHECK(cond) do { \
	if (!(cond)) { \
		fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
		exit(1); \
	} \
} while (0)

static pthread_mutex_t g_clock_lock = PTHREAD_MUTEX_INITIALIZER;
static int64_t g_fake_mono = 1000000LL;

static const char *g_work_dir;
static const char *g_ca_file;
static unsigned g_main_port;
static unsigned g_main_ctrl;
static unsigned g_other_port;
static unsigned g_other_ctrl;
static struct ol_accounts *g_accounts;

static int64_t
fake_mono_now(void)
{
	int64_t v;

	(void)pthread_mutex_lock(&g_clock_lock);
	v = g_fake_mono;
	(void)pthread_mutex_unlock(&g_clock_lock);
	return v;
}

static void
fake_mono_advance(int64_t delta_ms)
{
	(void)pthread_mutex_lock(&g_clock_lock);
	g_fake_mono += delta_ms;
	(void)pthread_mutex_unlock(&g_clock_lock);
}

static void
on_accounts_changed(void *context)
{
	(void)context;
}

static int
wait_accounts_known(struct ol_accounts *accounts, int timeout_ms)
{
	struct ol_account list[8];
	int known;
	int elapsed;

	elapsed = 0;
	while (elapsed < timeout_ms) {
		known = 0;
		(void)ol_accounts_copy(accounts, 0U, list, 8U, &known);
		if (known != 0)
			return 1;
		(void)usleep(20000U);
		elapsed += 20;
	}
	return 0;
}

/* Sends a plain HTTP request to the fake server's control port on 127.0.0.1. */
static int
ctrl_call(unsigned port, const char *method, const char *path, const char *body, char **out_body)
{
	int fd;
	struct sockaddr_in sin;
	char req[8192];
	size_t blen;
	int n;
	size_t total;
	char *buf;
	size_t cap;
	size_t len;
	char *hdr_end;

	if (out_body != NULL)
		*out_body = NULL;

	fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd < 0)
		return -1;

	memset(&sin, 0, sizeof(sin));
	sin.sin_family = AF_INET;
	sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	sin.sin_port = htons((uint16_t)port);
	if (connect(fd, (const struct sockaddr *)&sin, sizeof(sin)) != 0) {
		(void)close(fd);
		return -1;
	}

	blen = (body != NULL) ? strlen(body) : 0U;
	n = snprintf(req,
		     sizeof(req),
		     "%s %s HTTP/1.1\r\n"
		     "Host: 127.0.0.1:%u\r\n"
		     "Connection: close\r\n"
		     "Content-Type: application/json\r\n"
		     "Content-Length: %zu\r\n\r\n",
		     method,
		     path,
		     port,
		     blen);
	CHECK(n > 0 && (size_t)n < sizeof(req));

	total = 0U;
	while (total < (size_t)n) {
		ssize_t w = write(fd, req + total, (size_t)n - total);
		CHECK(w > 0);
		total += (size_t)w;
	}
	total = 0U;
	while (total < blen) {
		ssize_t w = write(fd, body + total, blen - total);
		CHECK(w > 0);
		total += (size_t)w;
	}

	cap = 4096U;
	len = 0U;
	buf = malloc(cap);
	CHECK(buf != NULL);
	for (;;) {
		ssize_t r;

		if (len + 1024U > cap) {
			cap *= 2U;
			buf = realloc(buf, cap);
			CHECK(buf != NULL);
		}
		r = read(fd, buf + len, cap - len - 1U);
		if (r <= 0)
			break;
		len += (size_t)r;
	}
	buf[len] = '\0';
	(void)close(fd);

	hdr_end = strstr(buf, "\r\n\r\n");
	if (hdr_end != NULL && out_body != NULL) {
		*out_body = strdup(hdr_end + 4);
		CHECK(*out_body != NULL);
	}
	free(buf);
	return 0;
}

static void
ctrl_post(unsigned port, const char *path, const char *json_body)
{
	char *resp;

	resp = NULL;
	CHECK(ctrl_call(port, "POST", path, json_body, &resp) == 0);
	free(resp);
}

static struct mj_value *
ctrl_get_json(unsigned port, const char *path)
{
	char *resp;
	struct mj_value *root;

	resp = NULL;
	CHECK(ctrl_call(port, "GET", path, NULL, &resp) == 0);
	CHECK(resp != NULL);
	root = NULL;
	CHECK(ol_json_parse(resp, strlen(resp), &root) == 0);
	free(resp);
	return root;
}

static void
reset_plan_and_stats(unsigned ctrl_port)
{
	ctrl_post(ctrl_port, "/plan", "{\"rules\":[]}");
	ctrl_post(ctrl_port, "/change", "{\"op\":\"reset\"}");
	ctrl_post(ctrl_port, "/reset", "{}");
	ctrl_post(ctrl_port,
		  "/tokens",
		  "{\"valid\":[\"" TOK_SENTINEL "\"],\"require_auth\":true}");
}

/*
 * Test harness pairing one cl_gdrive + ol_session + ol_http + cl_account + ol_db.
 */
struct gd_env {
	char dir[512];
	char db_path[1024];
	char rescue_dir[1024];
	char base_url[128];
	char host_str[64];
	const char *hosts[1];
	struct ol_db *db;
	struct ol_queue *queue;
	struct cl_store *store;
	struct cl_gdrive *gd;
	struct ol_session *session;
	struct ol_http *http;
	struct cl_account *acct;
	struct cl_line line;
};

static void
hash_noop(int fd, uint64_t size, struct ol_cancel *cancel, char ver[513], char sha[65], int *err)
{
	(void)fd;
	(void)size;
	(void)cancel;
	(void)snprintf(ver, 513U, "s:0000000000000000000000000000000000000000000000000000000000000000");
	(void)snprintf(sha, 65U, "0000000000000000000000000000000000000000000000000000000000000000");
	*err = 0;
}

static void
store_lock_cb(void *context)
{
	cl_account_lock((struct cl_account *)context);
}

static void
store_unlock_cb(void *context)
{
	cl_account_unlock((struct cl_account *)context);
}

static int
store_last_cb(void *context, const char *object, const struct cl_write *write, const char *sha256, int *waiting, int *there)
{
	(void)context;
	(void)object;
	(void)write;
	(void)sha256;
	*waiting = 0;
	*there = 0;
	return 0;
}

static int
store_add_cb(void *context, const char *object, const struct cl_edit *edit, const char *base, const char *uuid, uint64_t size, const char *sha256)
{
	(void)context;
	(void)object;
	(void)edit;
	(void)base;
	(void)uuid;
	(void)size;
	(void)sha256;
	return 0;
}

static int
restored_noop(void *context, const struct cl_write *write, char fresh[64], char name[256])
{
	(void)context;
	(void)write;
	(void)fresh;
	(void)name;
	return 0;
}

static void
gd_env_open(struct gd_env *env, const char *sub, unsigned port, int use_fake_clock)
{
	struct cl_gdrive_options gopts;
	struct ol_service svc;
	struct ol_session_options sopts;
	struct cl_account_options aopts;
	struct cl_store_options stopts;
	char sub_dir[1024];
	unsigned damaged;

	memset(env, 0, sizeof(*env));
	(void)snprintf(env->dir, sizeof(env->dir), "%s/%s", g_work_dir, sub);
	(void)mkdir(env->dir, 0700);
	(void)snprintf(sub_dir, sizeof(sub_dir), "%s/incoming", env->dir);
	(void)mkdir(sub_dir, 0700);
	(void)snprintf(sub_dir, sizeof(sub_dir), "%s/payload", env->dir);
	(void)mkdir(sub_dir, 0700);
	(void)snprintf(env->rescue_dir, sizeof(env->rescue_dir), "%s/rescue", env->dir);
	(void)mkdir(env->rescue_dir, 0700);
	(void)snprintf(env->db_path, sizeof(env->db_path), "%s/data.db", env->dir);

	(void)snprintf(env->base_url, sizeof(env->base_url), "https://127.0.0.1:%u", port);
	(void)snprintf(env->host_str, sizeof(env->host_str), "127.0.0.1:%u", port);
	env->hosts[0] = env->host_str;

	memset(&gopts, 0, sizeof(gopts));
	gopts.base = env->base_url;
	gopts.hosts = env->hosts;
	gopts.host_count = 1U;
	if (use_fake_clock != 0)
		gopts.now_mono = fake_mono_now;
	CHECK(cl_gdrive_open(&gopts, &env->gd) == 0);

	memset(&svc, 0, sizeof(svc));
	svc.service = KL_ONLINE_SERVICE_GOOGLE;
	svc.base = env->base_url;
	svc.hosts = env->hosts;
	svc.host_count = 1U;
	svc.ca_file = g_ca_file;
	svc.name = OL_NAME_USER;

	memset(&sopts, 0, sizeof(sopts));
	sopts.accounts = g_accounts;
	sopts.id = ACCT_ID_GD;
	sopts.use = KL_ONLINE_USE_STORAGE;
	sopts.service = &svc;
	sopts.parallel = 3U;
	sopts.budget = CL_GDRIVE_BUDGET;
	CHECK(ol_session_open(&sopts, &env->session) == 0);
	CHECK(ol_http_open(g_ca_file, &env->http) == 0);

	env->line.session = env->session;
	env->line.http = env->http;
	env->line.cancel = NULL;

	damaged = 0U;
	CHECK(ol_db_open(env->db_path, OL_DB_WRITE, &env->db, &damaged) == 0);

	memset(&aopts, 0, sizeof(aopts));
	aopts.db = env->db;
	aopts.directory = env->dir;
	aopts.remote = cl_gdrive_remote(env->gd);
	aopts.remote_ctx = env->gd;
	aopts.root_id = "0AR";
	CHECK(cl_account_open(&aopts, &env->acct) == 0);

	CHECK(ol_queue_open(env->db, env->dir, damaged, cl_engine_queue_ops(), env->acct, &env->queue) == 0);

	memset(&stopts, 0, sizeof(stopts));
	stopts.db = env->db;
	stopts.directory = env->dir;
	stopts.rescue = env->rescue_dir;
	stopts.boot = "boot1";
	stopts.damaged = damaged;
	stopts.hash = hash_noop;
	stopts.lock = store_lock_cb;
	stopts.unlock = store_unlock_cb;
	stopts.last = store_last_cb;
	stopts.add = store_add_cb;
	stopts.context = env->acct;
	CHECK(cl_store_open(&stopts, &env->store) == 0);
	CHECK(cl_store_recover(env->store, restored_noop, NULL) == 0);

	CHECK(cl_account_attach(env->acct, env->queue, env->store) == 0);
}

static void
gd_env_close(struct gd_env *env)
{
	ol_session_stop(env->session);
	cl_account_stop(env->acct);
	cl_account_close(env->acct);
	cl_store_close(env->store);
	ol_queue_close(env->queue);
	ol_db_close(env->db);
	ol_http_close(env->http);
	ol_session_close(env->session);
	cl_gdrive_close(env->gd);
}

static void
gd_sync_round(struct gd_env *env, unsigned expected_kind)
{
	struct ol_outcome out;
	int again;

	do {
		memset(&out, 0, sizeof(out));
		again = 0;
		CHECK(cl_engine_round(env->acct, &env->line, &again, &out) == 0);
		if (out.kind != expected_kind) {
			fprintf(stderr, "round expected kind=%u got=%u status=%d word=%s\n",
				expected_kind, out.kind, out.status, out.word);
		}
		CHECK(out.kind == expected_kind);
		ol_outcome_clear(&out);
	} while (again != 0 && expected_kind == OL_DONE);
}

static void
check_tree_lookup(struct gd_env *env, const char *parent_id, const char *name, struct cl_seen *out_seen)
{
	struct cl_seen seen;
	int err;

	cl_account_lock(env->acct);
	memset(&seen, 0, sizeof(seen));
	err = cl_tree_find(env->acct->tree, parent_id, name, &seen);
	cl_account_unlock(env->acct);
	CHECK(err == 0);
	if (out_seen != NULL)
		*out_seen = seen;
}

static void
check_tree_missing(struct gd_env *env, const char *parent_id, const char *name)
{
	struct cl_seen seen;
	int err;

	cl_account_lock(env->acct);
	memset(&seen, 0, sizeof(seen));
	err = cl_tree_find(env->acct->tree, parent_id, name, &seen);
	cl_account_unlock(env->acct);
	CHECK(err == ENOENT);
}

static void
sha256_prefixed(const void *bytes, size_t len, char out[67])
{
	static const char hex[] = "0123456789abcdef";
	unsigned char dig[SHA256_DIGEST_LENGTH];
	size_t i;

	SHA256((const unsigned char *)bytes, len, dig);
	out[0] = 's';
	out[1] = ':';
	for (i = 0U; i < SHA256_DIGEST_LENGTH; i++) {
		out[2U + i * 2U] = hex[(dig[i] >> 4) & 0x0fU];
		out[2U + i * 2U + 1U] = hex[dig[i] & 0x0fU];
	}
	out[66] = '\0';
}

static void
check_mark_skipped(struct gd_env *env, int64_t expected_skipped)
{
	void *raw;
	size_t len;
	struct mj_value *root;
	int64_t sk;

	raw = NULL;
	len = 0U;
	CHECK(ol_db_get(env->db, "m/drive", &raw, &len) == 0);
	root = NULL;
	CHECK(ol_json_parse(raw, len, &root) == 0);
	free(raw);
	sk = -1;
	CHECK(ol_json_integer(root, "skipped", &sk) == 0);
	CHECK(sk == expected_skipped);
	mj_free(root);
}

/*
 * Test 1: Item conversion table, child-before-parent, 1,000-item paging,
 * shared/parentless filtering, oversized id skipped, and delta updates.
 */
static void
test_1_items_pagination_and_delta(void)
{
	struct gd_env env;
	struct cl_seen seen;
	char over_id[600];
	char cmd[2048];
	char want_sha[67];
	int i;

	reset_plan_and_stats(g_main_ctrl);
	gd_env_open(&env, "t1", g_main_port, 0);

	/* Seed items: child F_BEFORE appears before parent D_PARENT. */
	ctrl_post(g_main_ctrl, "/change", "{\"op\":\"set_page_size\",\"page_size\":50}");
	ctrl_post(g_main_ctrl,
		  "/change",
		  "{\"op\":\"put_file\",\"id\":\"F_BEFORE\",\"parent\":\"D_PARENT\",\"name\":\"child_first.txt\",\"content\":\"abc\"}");
	ctrl_post(g_main_ctrl,
		  "/change",
		  "{\"op\":\"mkdir\",\"id\":\"D_PARENT\",\"parent\":\"0AR\",\"name\":\"FolderA\"}");
	/* Revision-only blob (no sha256Checksum). */
	ctrl_post(g_main_ctrl,
		  "/change",
		  "{\"op\":\"put_file\",\"id\":\"F_REV\",\"parent\":\"0AR\",\"name\":\"revonly.bin\",\"content\":\"revbytes\",\"omit_hash\":true,\"headRevisionId\":\"rev42\"}");
	/* Uppercase sha256Checksum normalized to lowercase s:... */
	ctrl_post(g_main_ctrl,
		  "/change",
		  "{\"op\":\"put_file\",\"id\":\"F_UPPER\",\"parent\":\"0AR\",\"name\":\"upper.bin\",\"content\":\"\",\"sha256Checksum\":\"E3B0C44298FC1C149AFBF4C8996FB92427AE41E4649B934CA495991B7852B855\"}");
	/* Shared with parents (ownedByMe=false, canEdit=false vs true). */
	ctrl_post(g_main_ctrl,
		  "/change",
		  "{\"op\":\"put_file\",\"id\":\"F_SH_RO\",\"parent\":\"0AR\",\"name\":\"shared_ro.txt\",\"content\":\"ro\",\"ownedByMe\":false,\"capabilities\":{\"canEdit\":false,\"canDownload\":true}}");
	ctrl_post(g_main_ctrl,
		  "/change",
		  "{\"op\":\"put_file\",\"id\":\"F_SH_RW\",\"parent\":\"0AR\",\"name\":\"shared_rw.txt\",\"content\":\"rw\",\"ownedByMe\":false,\"capabilities\":{\"canEdit\":true,\"canDownload\":true}}");
	/* Parentless shared-with-me item (must NOT show and NOT count in skipped). */
	ctrl_post(g_main_ctrl,
		  "/change",
		  "{\"op\":\"put_file\",\"id\":\"F_ORPHAN\",\"parents\":null,\"name\":\"" SECRET_NAME_SENTINEL "\",\"content\":\"hidden\",\"ownedByMe\":false}");
	/* Google doc, shortcut, unknown MIME without size/hash, and unsafe blob. */
	ctrl_post(g_main_ctrl,
		  "/change",
		  "{\"op\":\"doc\",\"id\":\"D_DOC\",\"parent\":\"0AR\",\"name\":\"Minutes\",\"webViewLink\":\"https://docs.google.com/document/d/D_DOC/edit\"}");
	ctrl_post(g_main_ctrl,
		  "/change",
		  "{\"op\":\"shortcut\",\"id\":\"D_SHORT\",\"parent\":\"0AR\",\"name\":\"SharedDir\",\"webViewLink\":\"https://drive.google.com/file/d/D_SHORT/view\",\"shortcutDetails\":{\"targetId\":\"9Z\",\"targetMimeType\":\"application/vnd.google-apps.folder\"}}");
	ctrl_post(g_main_ctrl,
		  "/change",
		  "{\"op\":\"put_raw\",\"id\":\"D_UNK\",\"parent\":\"0AR\",\"name\":\"Mystery\",\"mimeType\":\"application/x-custom-thing\",\"omit_hash\":true,\"omit_size\":true,\"webViewLink\":\"https://drive.google.com/file/d/D_UNK/view\"}");
	ctrl_post(g_main_ctrl,
		  "/change",
		  "{\"op\":\"put_file\",\"id\":\"F_UNSAFE\",\"parent\":\"0AR\",\"name\":\"bad.exe\",\"content\":\"mz\",\"unsafe\":true,\"capabilities\":{\"canEdit\":true,\"canDownload\":false}}");
	/* Oversized id (>512 bytes for ol_key) -> counted in skipped (1). */
	memset(over_id, 'x', 540U);
	over_id[540] = '\0';
	(void)snprintf(cmd,
		       sizeof(cmd),
		       "{\"op\":\"put_file\",\"id\":\"%s\",\"parent\":\"0AR\",\"name\":\"toolong.txt\",\"content\":\"x\"}",
		       over_id);
	ctrl_post(g_main_ctrl, "/change", cmd);

	/* Add 1,000 items across many pages. */
	for (i = 0; i < 1000; i++) {
		(void)snprintf(cmd,
			       sizeof(cmd),
			       "{\"op\":\"put_file\",\"id\":\"BULK_%04d\",\"parent\":\"D_PARENT\",\"name\":\"b%04d.txt\",\"content\":\"k\"}",
			       i,
			       i);
		ctrl_post(g_main_ctrl, "/change", cmd);
	}

	gd_sync_round(&env, OL_DONE);

	/* Verify vtable flags. */
	CHECK(strcmp(env.acct->remote->name, "Google Drive") == 0);
	CHECK(env.acct->remote->names == CL_NAMES_ANY);
	CHECK(env.acct->remote->hash == 's');
	CHECK(env.acct->remote->same_folded == 0);

	/* Verify child-before-parent resolved properly and 1,000 bulk items exist. */
	check_tree_lookup(&env, "0AR", "FolderA", &seen);
	CHECK(seen.kind == CL_FOLDER);
	check_tree_lookup(&env, "D_PARENT", "child_first.txt", &seen);
	CHECK(seen.kind == CL_FILE && seen.size == 3ULL);
	sha256_prefixed("abc", 3U, want_sha);
	CHECK(seen.version != NULL && strcmp(seen.version, want_sha) == 0);

	check_tree_lookup(&env, "D_PARENT", "b0000.txt", &seen);
	check_tree_lookup(&env, "D_PARENT", "b0999.txt", &seen);

	check_tree_lookup(&env, "0AR", "revonly.bin", &seen);
	CHECK(seen.kind == CL_FILE && seen.version != NULL && strcmp(seen.version, "r:rev42") == 0);

	check_tree_lookup(&env, "0AR", "upper.bin", &seen);
	CHECK(seen.version != NULL && strcmp(seen.version, "s:e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855") == 0);

	check_tree_lookup(&env, "0AR", "shared_ro.txt", &seen);
	CHECK(seen.read_only == 1);
	check_tree_lookup(&env, "0AR", "shared_rw.txt", &seen);
	CHECK(seen.read_only == 0);

	check_tree_missing(&env, "0AR", SECRET_NAME_SENTINEL);
	check_mark_skipped(&env, 1);

	check_tree_lookup(&env, "0AR", "Minutes.url", &seen);
	CHECK(seen.kind == CL_DOCUMENT);
	CHECK(seen.url != NULL && strcmp(seen.url, "https://docs.google.com/document/d/D_DOC/edit") == 0);

	check_tree_lookup(&env, "0AR", "SharedDir.url", &seen);
	CHECK(seen.kind == CL_SHORTCUT);

	check_tree_lookup(&env, "0AR", "Mystery.url", &seen);
	CHECK(seen.kind == CL_DOCUMENT);

	check_tree_lookup(&env, "0AR", "bad.exe", &seen);
	CHECK(seen.kind == CL_FILE);
	{
		void *raw;
		size_t rlen;
		int gone;
		struct cl_item ci;

		raw = NULL;
		rlen = 0U;
		gone = 0;
		CHECK(ol_item_get(env.db, "i/drive/F_UNSAFE", &raw, &rlen, &gone) == 0);
		CHECK(gone == 0);
		memset(&ci, 0, sizeof(ci));
		CHECK(cl_item_read(raw, rlen, &ci) == 0);
		free(raw);
		CHECK(ci.unsafe == 1);
		cl_item_clear(&ci);
	}

	/* Test incremental delta: update, rename, drive_change (skipped), trashed, removed. */
	ctrl_post(g_main_ctrl, "/change", "{\"op\":\"drive_change\",\"changeType\":\"drive\",\"driveId\":\"SD1\"}");
	ctrl_post(g_main_ctrl, "/change", "{\"op\":\"update_file\",\"id\":\"F_BEFORE\",\"content\":\"updated!\"}");
	ctrl_post(g_main_ctrl, "/change", "{\"op\":\"update_file\",\"id\":\"F_BEFORE\",\"content\":\"updated-twice!\"}");
	ctrl_post(g_main_ctrl, "/change", "{\"op\":\"trash\",\"id\":\"F_SH_RO\"}");
	ctrl_post(g_main_ctrl, "/change", "{\"op\":\"remove\",\"id\":\"F_SH_RW\"}");

	gd_sync_round(&env, OL_DONE);

	check_tree_lookup(&env, "D_PARENT", "child_first.txt", &seen);
	sha256_prefixed("updated-twice!", 14U, want_sha);
	CHECK(seen.size == 14ULL && seen.version != NULL && strcmp(seen.version, want_sha) == 0);
	check_tree_missing(&env, "0AR", "shared_ro.txt");
	check_tree_missing(&env, "0AR", "shared_rw.txt");

	gd_env_close(&env);
	printf("test_1_items_pagination_and_delta: PASS\n");
}

/*
 * Test 2: incomplete_listing_removes_nothing (+ 3-strike 1-hour wait), and
 * mid-listing change reconciled by delta because startPageToken precedes list.
 */
static void
test_2_incomplete_and_mid_listing_change(void)
{
	struct gd_env env;
	struct cl_seen seen;
	struct mj_value *st1;
	struct mj_value *st2;
	int64_t reqs1;
	int64_t reqs2;
	struct ol_page page;
	struct ol_outcome out;

	reset_plan_and_stats(g_main_ctrl);
	gd_env_open(&env, "t2", g_main_port, 1);

	ctrl_post(g_main_ctrl, "/change", "{\"op\":\"set_page_size\",\"page_size\":2}");
	ctrl_post(g_main_ctrl, "/change", "{\"op\":\"put_file\",\"id\":\"K1\",\"parent\":\"0AR\",\"name\":\"keep1.txt\",\"content\":\"1\"}");
	ctrl_post(g_main_ctrl, "/change", "{\"op\":\"put_file\",\"id\":\"K2\",\"parent\":\"0AR\",\"name\":\"keep2.txt\",\"content\":\"2\"}");
	ctrl_post(g_main_ctrl, "/change", "{\"op\":\"put_file\",\"id\":\"K3\",\"parent\":\"0AR\",\"name\":\"keep3.txt\",\"content\":\"3\"}");
	gd_sync_round(&env, OL_DONE);

	check_tree_lookup(&env, "0AR", "keep1.txt", &seen);
	check_tree_lookup(&env, "0AR", "keep2.txt", &seen);
	check_tree_lookup(&env, "0AR", "keep3.txt", &seen);

	/* Reset mark to FULL and inject incompleteSearch=true on page 1, then page 2. */
	CHECK(ol_sync_reset(env.db, "drive") == 0);
	ctrl_post(g_main_ctrl,
		  "/plan",
		  "{\"rules\":[{\"when\":{\"method\":\"GET\",\"path\":\"^/drive/v3/files$\",\"from\":1,\"count\":1},\"do\":{\"incomplete_search\":true}}]}");
	gd_sync_round(&env, OL_BROKEN);

	/* Nothing was deleted! */
	check_tree_lookup(&env, "0AR", "keep1.txt", &seen);
	check_tree_lookup(&env, "0AR", "keep2.txt", &seen);
	check_tree_lookup(&env, "0AR", "keep3.txt", &seen);

	/* Strike 2: page 1 succeeds, page 2 has incompleteSearch=true -> still BROKEN, keeps all items. */
	ctrl_post(g_main_ctrl,
		  "/plan",
		  "{\"rules\":[{\"when\":{\"method\":\"GET\",\"path\":\"^/drive/v3/files$\",\"from\":2,\"count\":1},\"do\":{\"incomplete_search\":true}}]}");
	gd_sync_round(&env, OL_BROKEN);
	check_tree_lookup(&env, "0AR", "keep3.txt", &seen);

	/* Strike 3: incompleteSearch=true triggers 1-hour cooldown (3600000 ms). */
	CHECK(ol_sync_reset(env.db, "drive") == 0);
	ctrl_post(g_main_ctrl,
		  "/plan",
		  "{\"rules\":[{\"when\":{\"method\":\"GET\",\"path\":\"^/drive/v3/files$\",\"from\":1,\"count\":1},\"do\":{\"incomplete_search\":true}}]}");
	memset(&page, 0, sizeof(page));
	memset(&out, 0, sizeof(out));
	env.acct->remote->page(env.gd, &env.line, NULL, 1, &page, &out);
	CHECK(out.kind == OL_BROKEN);
	CHECK(out.retry_at == fake_mono_now() + 3600000LL);
	ol_outcome_clear(&out);

	/* During the 1-hour wait, calling page makes ZERO server requests. */
	st1 = ctrl_get_json(g_main_ctrl, "/stats");
	CHECK(ol_json_integer(st1, "total_requests", &reqs1) == 0);
	mj_free(st1);

	memset(&page, 0, sizeof(page));
	memset(&out, 0, sizeof(out));
	env.acct->remote->page(env.gd, &env.line, NULL, 1, &page, &out);
	CHECK(out.kind == OL_BROKEN);
	ol_outcome_clear(&out);

	st2 = ctrl_get_json(g_main_ctrl, "/stats");
	CHECK(ol_json_integer(st2, "total_requests", &reqs2) == 0);
	mj_free(st2);
	CHECK(reqs1 == reqs2);

	/* Advance clock 1 hour, clear fault, and test mid-listing change reconciled by delta! */
	fake_mono_advance(3600000LL);
	ctrl_post(g_main_ctrl,
		  "/plan",
		  "{\"rules\":[{\"when\":{\"method\":\"GET\",\"path\":\"^/drive/v3/files$\",\"from\":1,\"count\":1},\"do\":{\"mid_change\":[{\"op\":\"put_file\",\"id\":\"K_MID\",\"parent\":\"0AR\",\"name\":\"during_list.txt\",\"content\":\"mid\"},{\"op\":\"trash\",\"id\":\"K1\"}]}}]}");
	gd_sync_round(&env, OL_DONE);

	/* Next incremental round uses the startPageToken fetched BEFORE files.list! */
	gd_sync_round(&env, OL_DONE);
	check_tree_lookup(&env, "0AR", "during_list.txt", &seen);
	check_tree_missing(&env, "0AR", "keep1.txt");
	check_tree_lookup(&env, "0AR", "keep2.txt", &seen);
	check_tree_lookup(&env, "0AR", "keep3.txt", &seen);

	gd_env_close(&env);
	printf("test_2_incomplete_and_mid_listing_change: PASS\n");
}

/*
 * Test 3: 3 duplicate names (stable numbering across resync and reversed pages),
 * backslash and single-quote escaping in child/empty, and folder trash/restore.
 */
static void
test_3_duplicates_escapes_and_folder_trash(void)
{
	struct gd_env env;
	struct cl_seen seen;
	char shown_a[3][256];
	char shown_b[3][256];
	char shown_c[3][256];
	const char *ids[3] = { "DUP_1_NEW", "DUP_2_MID", "DUP_3_OLD" };
	char child_id[1025];
	struct cl_item child_item;
	struct ol_outcome out;
	int is_empty;
	int i;

	reset_plan_and_stats(g_main_ctrl);
	gd_env_open(&env, "t3", g_main_port, 0);

	/* 3 files with identical name; DUP_3_OLD has oldest createdTime even though lexicographically largest id. */
	ctrl_post(g_main_ctrl, "/change", "{\"op\":\"set_page_size\",\"page_size\":2}");
	ctrl_post(g_main_ctrl, "/change", "{\"op\":\"mkdir\",\"id\":\"DF1\",\"parent\":\"0AR\",\"name\":\"Dups\"}");
	ctrl_post(g_main_ctrl,
		  "/change",
		  "{\"op\":\"put_file\",\"id\":\"DUP_1_NEW\",\"parent\":\"DF1\",\"name\":\"same.txt\",\"content\":\"1\",\"createdTime\":\"2026-12-27T10:00:00.000Z\"}");
	ctrl_post(g_main_ctrl,
		  "/change",
		  "{\"op\":\"put_file\",\"id\":\"DUP_2_MID\",\"parent\":\"DF1\",\"name\":\"same.txt\",\"content\":\"2\",\"createdTime\":\"2026-12-27T09:00:00.000Z\"}");
	ctrl_post(g_main_ctrl,
		  "/change",
		  "{\"op\":\"put_file\",\"id\":\"DUP_3_OLD\",\"parent\":\"DF1\",\"name\":\"same.txt\",\"content\":\"3\",\"createdTime\":\"2026-12-27T08:00:00.000Z\"}");

	/* Backslash and single-quote names. */
	ctrl_post(g_main_ctrl, "/change", "{\"op\":\"mkdir\",\"id\":\"ESC_DIR\",\"parent\":\"0AR\",\"name\":\"dir'\\\\sub\"}");
	ctrl_post(g_main_ctrl, "/change", "{\"op\":\"put_file\",\"id\":\"ESC_FILE\",\"parent\":\"ESC_DIR\",\"name\":\"it's\\\\quoted.txt\",\"content\":\"q\"}");

	gd_sync_round(&env, OL_DONE);

	/* child() picks oldest createdTime (DUP_3_OLD). */
	memset(&child_item, 0, sizeof(child_item));
	memset(&out, 0, sizeof(out));
	env.acct->remote->child(env.gd, &env.line, "DF1", "same.txt", child_id, &child_item, &out);
	CHECK(out.kind == OL_DONE);
	CHECK(strcmp(child_id, "DUP_3_OLD") == 0);
	cl_item_clear(&child_item);
	ol_outcome_clear(&out);

	/* Capture shown names in tree. */
	cl_account_lock(env.acct);
	for (i = 0; i < 3; i++) {
		CHECK(cl_tree_get(env.acct->tree, ids[i], &seen) == 0);
		(void)snprintf(shown_a[i], sizeof(shown_a[i]), "%s", seen.name);
	}
	cl_account_unlock(env.acct);
	CHECK(strcmp(shown_a[2], "same.txt") == 0);
	CHECK(strcmp(shown_a[0], "same.txt") != 0);
	CHECK(strcmp(shown_a[1], "same.txt") != 0);
	CHECK(strcmp(shown_a[0], shown_a[1]) != 0);

	/* Resync cleanly -> identical shown names. */
	CHECK(ol_sync_reset(env.db, "drive") == 0);
	gd_sync_round(&env, OL_DONE);
	cl_account_lock(env.acct);
	for (i = 0; i < 3; i++) {
		CHECK(cl_tree_get(env.acct->tree, ids[i], &seen) == 0);
		(void)snprintf(shown_b[i], sizeof(shown_b[i]), "%s", seen.name);
	}
	cl_account_unlock(env.acct);
	for (i = 0; i < 3; i++)
		CHECK(strcmp(shown_a[i], shown_b[i]) == 0);

	/* Resync into a fresh account with reversed page order -> still identical shown names! */
	{
		struct gd_env env_rev;

		gd_env_open(&env_rev, "t3_rev", g_main_port, 0);
		ctrl_post(g_main_ctrl,
			  "/plan",
			  "{\"rules\":[{\"when\":{\"method\":\"GET\",\"path\":\"^/drive/v3/files$\",\"from\":1,\"count\":10},\"do\":{\"reverse_order\":true}}]}");
		gd_sync_round(&env_rev, OL_DONE);
		ctrl_post(g_main_ctrl, "/plan", "{\"rules\":[]}");
		cl_account_lock(env_rev.acct);
		for (i = 0; i < 3; i++) {
			CHECK(cl_tree_get(env_rev.acct->tree, ids[i], &seen) == 0);
			(void)snprintf(shown_c[i], sizeof(shown_c[i]), "%s", seen.name);
		}
		cl_account_unlock(env_rev.acct);
		for (i = 0; i < 3; i++)
			CHECK(strcmp(shown_a[i], shown_c[i]) == 0);
		gd_env_close(&env_rev);
	}

	/* Backslash & single-quote child() and empty() checks. */
	memset(&child_item, 0, sizeof(child_item));
	memset(&out, 0, sizeof(out));
	env.acct->remote->child(env.gd, &env.line, "0AR", "dir'\\sub", child_id, &child_item, &out);
	CHECK(out.kind == OL_DONE && strcmp(child_id, "ESC_DIR") == 0);
	cl_item_clear(&child_item);
	ol_outcome_clear(&out);

	memset(&child_item, 0, sizeof(child_item));
	memset(&out, 0, sizeof(out));
	env.acct->remote->child(env.gd, &env.line, "ESC_DIR", "it's\\quoted.txt", child_id, &child_item, &out);
	CHECK(out.kind == OL_DONE && strcmp(child_id, "ESC_FILE") == 0);
	cl_item_clear(&child_item);
	ol_outcome_clear(&out);

	is_empty = -1;
	memset(&out, 0, sizeof(out));
	env.acct->remote->empty(env.gd, &env.line, "ESC_DIR", &is_empty, &out);
	CHECK(out.kind == OL_DONE && is_empty == 0);
	ol_outcome_clear(&out);

	/* Folder trash without child change rows hides children; untrash restores them. */
	ctrl_post(g_main_ctrl, "/change", "{\"op\":\"trash\",\"id\":\"ESC_DIR\"}");
	gd_sync_round(&env, OL_DONE);
	check_tree_missing(&env, "0AR", "dir'\\sub");
	check_tree_missing(&env, "ESC_DIR", "it's\\quoted.txt");

	ctrl_post(g_main_ctrl, "/change", "{\"op\":\"untrash\",\"id\":\"ESC_DIR\"}");
	gd_sync_round(&env, OL_DONE);
	check_tree_lookup(&env, "0AR", "dir'\\sub", &seen);
	check_tree_lookup(&env, "ESC_DIR", "it's\\quoted.txt", &seen);

	/* Trashing ESC_FILE makes ESC_DIR empty. */
	ctrl_post(g_main_ctrl, "/change", "{\"op\":\"trash\",\"id\":\"ESC_FILE\"}");
	is_empty = -1;
	memset(&out, 0, sizeof(out));
	env.acct->remote->empty(env.gd, &env.line, "ESC_DIR", &is_empty, &out);
	CHECK(out.kind == OL_DONE && is_empty == 1);
	ol_outcome_clear(&out);

	gd_env_close(&env);
	printf("test_3_duplicates_escapes_and_folder_trash: PASS\n");
}

struct read_sink_buf {
	uint8_t *data;
	size_t cap;
	size_t got;
};

static int
read_sink_cb(void *context, uint64_t offset, const void *bytes, size_t length)
{
	struct read_sink_buf *buf;

	buf = (struct read_sink_buf *)context;
	if (offset + length > buf->cap)
		return ENOSPC;
	memcpy(buf->data + offset, bytes, length);
	buf->got += length;
	return 0;
}

struct rate_wait_arg {
	struct gd_env *env;
	int64_t done_ms;
	unsigned kind;
};

static void *
rate_wait_worker(void *arg)
{
	struct rate_wait_arg *rw;
	struct ol_http *http;
	struct cl_line line;
	char root_id[1025];
	struct ol_outcome out;

	rw = (struct rate_wait_arg *)arg;
	CHECK(ol_http_open(g_ca_file, &http) == 0);
	line.session = rw->env->session;
	line.http = http;
	line.cancel = NULL;
	memset(&out, 0, sizeof(out));
	rw->env->acct->remote->root(rw->env->gd, &line, root_id, &out);
	rw->kind = out.kind;
	rw->done_ms = ol_clock_ms();
	ol_outcome_clear(&out);
	ol_http_close(http);
	return NULL;
}

/*
 * Test 4: mark_gone (400 & 404), read (Range, 0-byte, unsafe, fileNotDownloadable,
 * wrong Content-Range, forced 200), space (limited & unlimited), 403 error matrix
 * (rate limit WAIT across threads, quota FULL, item REFUSED, policy DENIED), and
 * zero token leakage to another host.
 */
static void
test_4_mark_read_space_errors_and_host_isolation(void)
{
	struct gd_env env;
	struct ol_outcome out;
	struct cl_item it;
	struct read_sink_buf rbuf;
	uint8_t expect[100];
	uint64_t total;
	uint64_t left;
	struct mj_value *data_json;
	int64_t saw_abuse;
	size_t i;

	reset_plan_and_stats(g_main_ctrl);
	gd_env_open(&env, "t4", g_main_port, 0);

	for (i = 0U; i < sizeof(expect); i++)
		expect[i] = (uint8_t)('A' + (i % 26U));
	ctrl_post(g_main_ctrl,
		  "/change",
		  "{\"op\":\"put_file\",\"id\":\"R_BLOB\",\"parent\":\"0AR\",\"name\":\"blob.bin\",\"content\":\"ABCDEFGHIJKLMNOPQRSTUVWXYZABCDEFGHIJKLMNOPQRSTUVWXYZABCDEFGHIJKLMNOPQRSTUVWXYZABCDEFGHIJKLMNOPQRSTUV\"}");
	ctrl_post(g_main_ctrl,
		  "/change",
		  "{\"op\":\"put_file\",\"id\":\"R_UNSAFE\",\"parent\":\"0AR\",\"name\":\"malware.bin\",\"content\":\"bad\",\"unsafe\":true,\"capabilities\":{\"canEdit\":true,\"canDownload\":false}}");
	ctrl_post(g_main_ctrl,
		  "/change",
		  "{\"op\":\"doc\",\"id\":\"R_DOC\",\"parent\":\"0AR\",\"name\":\"Sheet\",\"mimeType\":\"application/vnd.google-apps.spreadsheet\"}");
	ctrl_post(g_main_ctrl,
		  "/change",
		  "{\"op\":\"put_file\",\"id\":\"R_NOABUSE\",\"parent\":\"0AR\",\"name\":\"ab.bin\",\"content\":\"x\",\"unsafe\":true,\"abusive_reason\":\"cannotDownloadAbusiveFile\",\"capabilities\":{\"canEdit\":true,\"canDownload\":true}}");

	gd_sync_round(&env, OL_DONE);

	/* mark_gone_twice: expire mark and return 400 once, then 404 once while a queue entry exists. */
	{
		struct ol_change ch;
		struct cl_edit ed;
		uint64_t seq;
		size_t w;
		size_t b;

		memset(&ch, 0, sizeof(ch));
		ch.object = "new-keepq";
		ch.base = "";
		memset(&ed, 0, sizeof(ed));
		ed.op = CL_MAKE;
		ed.folder = 1;
		ed.parent = "0AR";
		ed.name = "queued_folder";
		ed.modified = -1;
		cl_account_lock(env.acct);
		CHECK(cl_engine_add(env.acct, &ch, &ed, &seq) == 0);
		cl_account_unlock(env.acct);

		ctrl_post(g_main_ctrl, "/change", "{\"op\":\"expire_marks\"}");
		gd_sync_round(&env, OL_DONE);

		ctrl_post(g_main_ctrl, "/change", "{\"op\":\"expire_marks\"}");
		ctrl_post(g_main_ctrl,
			  "/plan",
			  "{\"rules\":[{\"when\":{\"method\":\"GET\",\"path\":\"^/drive/v3/changes$\",\"from\":1,\"count\":1},\"do\":{\"status\":404,\"error_shape\":\"google\",\"reason\":\"notFound\"}}]}");
		gd_sync_round(&env, OL_DONE);
		ctrl_post(g_main_ctrl, "/plan", "{\"rules\":[]}");

		ol_queue_counts(env.queue, &w, &b);
		CHECK(w == 1U && b == 0U);
		CHECK(ol_queue_discard(env.queue, seq) == 0);
	}

	/* Read tests: Range 0..49 then 50..99. */
	memset(&it, 0, sizeof(it));
	memset(&out, 0, sizeof(out));
	env.acct->remote->item(env.gd, &env.line, "R_BLOB", &it, &out);
	CHECK(out.kind == OL_DONE && it.size == 100ULL);
	ol_outcome_clear(&out);

	rbuf.data = malloc(100U);
	CHECK(rbuf.data != NULL);
	rbuf.cap = 100U;
	rbuf.got = 0U;

	memset(&out, 0, sizeof(out));
	env.acct->remote->read(env.gd, &env.line, "R_BLOB", &it, 0ULL, 50ULL, read_sink_cb, &rbuf, &out);
	CHECK(out.kind == OL_DONE);
	ol_outcome_clear(&out);
	memset(&out, 0, sizeof(out));
	env.acct->remote->read(env.gd, &env.line, "R_BLOB", &it, 50ULL, 50ULL, read_sink_cb, &rbuf, &out);
	CHECK(out.kind == OL_DONE);
	ol_outcome_clear(&out);
	CHECK(rbuf.got == 100U && memcmp(rbuf.data, expect, 100U) == 0);

	/* 0-byte read sends zero HTTP requests. */
	{
		struct mj_value *s1;
		struct mj_value *s2;
		int64_t t1;
		int64_t t2;

		s1 = ctrl_get_json(g_main_ctrl, "/stats");
		CHECK(ol_json_integer(s1, "total_requests", &t1) == 0);
		mj_free(s1);

		memset(&out, 0, sizeof(out));
		env.acct->remote->read(env.gd, &env.line, "R_BLOB", &it, 0ULL, 0ULL, read_sink_cb, &rbuf, &out);
		CHECK(out.kind == OL_DONE);
		ol_outcome_clear(&out);

		s2 = ctrl_get_json(g_main_ctrl, "/stats");
		CHECK(ol_json_integer(s2, "total_requests", &t2) == 0);
		mj_free(s2);
		CHECK(t1 == t2);
	}

	/* Wrong Content-Range total and forced 200 -> OL_BROKEN. */
	ctrl_post(g_main_ctrl,
		  "/plan",
		  "{\"rules\":[{\"when\":{\"method\":\"GET\",\"path\":\"^/drive/v3/files/R_BLOB$\",\"from\":1,\"count\":1},\"do\":{\"wrong_content_range\":\"bytes 0-49/999\"}}]}");
	memset(&out, 0, sizeof(out));
	env.acct->remote->read(env.gd, &env.line, "R_BLOB", &it, 0ULL, 50ULL, read_sink_cb, &rbuf, &out);
	CHECK(out.kind == OL_BROKEN);
	ol_outcome_clear(&out);

	ctrl_post(g_main_ctrl,
		  "/plan",
		  "{\"rules\":[{\"when\":{\"method\":\"GET\",\"path\":\"^/drive/v3/files/R_BLOB$\",\"from\":1,\"count\":1},\"do\":{\"force_200\":true}}]}");
	memset(&out, 0, sizeof(out));
	env.acct->remote->read(env.gd, &env.line, "R_BLOB", &it, 0ULL, 50ULL, read_sink_cb, &rbuf, &out);
	CHECK(out.kind == OL_BROKEN);
	ol_outcome_clear(&out);
	cl_item_clear(&it);

	/* Locally unsafe item -> OL_REFUSED "unsafe" with 0 network calls. */
	memset(&it, 0, sizeof(it));
	memset(&out, 0, sizeof(out));
	env.acct->remote->item(env.gd, &env.line, "R_UNSAFE", &it, &out);
	CHECK(out.kind == OL_DONE && it.unsafe == 1);
	ol_outcome_clear(&out);
	memset(&out, 0, sizeof(out));
	env.acct->remote->read(env.gd, &env.line, "R_UNSAFE", &it, 0ULL, 3ULL, read_sink_cb, &rbuf, &out);
	CHECK(out.kind == OL_REFUSED && strcmp(out.word, "unsafe") == 0);
	ol_outcome_clear(&out);
	cl_item_clear(&it);

	/* 403 fileNotDownloadable & cannotDownloadAbusiveFile -> OL_REFUSED "unsafe", never acknowledgeAbuse. */
	memset(&it, 0, sizeof(it));
	it.kind = CL_FILE;
	it.size = 10ULL;
	memset(&out, 0, sizeof(out));
	env.acct->remote->read(env.gd, &env.line, "R_DOC", &it, 0ULL, 10ULL, read_sink_cb, &rbuf, &out);
	CHECK(out.kind == OL_REFUSED && strcmp(out.word, "unsafe") == 0);
	ol_outcome_clear(&out);

	memset(&out, 0, sizeof(out));
	env.acct->remote->read(env.gd, &env.line, "R_NOABUSE", &it, 0ULL, 1ULL, read_sink_cb, &rbuf, &out);
	CHECK(out.kind == OL_REFUSED && strcmp(out.word, "unsafe") == 0);
	ol_outcome_clear(&out);

	data_json = ctrl_get_json(g_main_ctrl, "/data");
	CHECK(ol_json_integer(data_json, "saw_acknowledge_abuse", &saw_abuse) == 0);
	CHECK(saw_abuse == 0);
	mj_free(data_json);
	free(rbuf.data);

	/* space(): limited and unlimited (no limit -> UINT64_MAX). */
	ctrl_post(g_main_ctrl, "/change", "{\"op\":\"set_quota\",\"limit\":10000,\"usage\":2500}");
	memset(&out, 0, sizeof(out));
	env.acct->remote->space(env.gd, &env.line, &total, &left, &out);
	CHECK(out.kind == OL_DONE && total == 10000ULL && left == 7500ULL);
	ol_outcome_clear(&out);

	ctrl_post(g_main_ctrl, "/change", "{\"op\":\"set_quota\",\"limit\":null,\"usage\":2500}");
	memset(&out, 0, sizeof(out));
	env.acct->remote->space(env.gd, &env.line, &total, &left, &out);
	CHECK(out.kind == OL_DONE && total == UINT64_MAX && left == UINT64_MAX);
	ol_outcome_clear(&out);

	/* 403 classification matrix + shared WAIT gate across threads. */
	{
		static const char *const wait_reasons[] = {
			"userRateLimitExceeded",
			"rateLimitExceeded",
			"sharingRateLimitExceeded",
			"dailyLimitExceeded"
		};
		char plan_buf[512];
		char root_id[1025];

		for (i = 0U; i < 4U; i++) {
			(void)snprintf(plan_buf,
				       sizeof(plan_buf),
				       "{\"rules\":[{\"when\":{\"method\":\"GET\",\"path\":\"^/drive/v3/files/root$\",\"from\":1,\"count\":3},\"do\":{\"status\":403,\"error_shape\":\"google\",\"reason\":\"%s\",\"retry_after\":1}}]}",
				       wait_reasons[i]);
			ctrl_post(g_main_ctrl, "/plan", plan_buf);
			memset(&out, 0, sizeof(out));
			env.acct->remote->root(env.gd, &env.line, root_id, &out);
			CHECK(out.kind == OL_WAIT);
			ol_outcome_clear(&out);
		}
		ctrl_post(g_main_ctrl, "/plan", "{\"rules\":[]}");

		/* Trigger a 2-second Retry-After on 403 userRateLimitExceeded and verify a second thread waits! */
		ctrl_post(g_main_ctrl,
			  "/plan",
			  "{\"rules\":[{\"when\":{\"method\":\"GET\",\"path\":\"^/drive/v3/files/root$\",\"from\":1,\"count\":3},\"do\":{\"status\":403,\"error_shape\":\"google\",\"reason\":\"userRateLimitExceeded\",\"retry_after\":2}}]}");
		{
			int64_t t0;
			pthread_t thr;
			struct rate_wait_arg rwa;

			t0 = ol_clock_ms();
			memset(&out, 0, sizeof(out));
			env.acct->remote->root(env.gd, &env.line, root_id, &out);
			CHECK(out.kind == OL_WAIT);
			ol_outcome_clear(&out);

			ctrl_post(g_main_ctrl, "/plan", "{\"rules\":[]}");
			memset(&rwa, 0, sizeof(rwa));
			rwa.env = &env;
			CHECK(pthread_create(&thr, NULL, rate_wait_worker, &rwa) == 0);
			(void)pthread_join(thr, NULL);
			CHECK(rwa.kind == OL_DONE);
			CHECK(rwa.done_ms - t0 >= 1800LL);
		}

		/* 403 storageQuotaExceeded & activeItemCreationLimitExceeded -> OL_FULL. */
		ctrl_post(g_main_ctrl,
			  "/plan",
			  "{\"rules\":[{\"when\":{\"method\":\"GET\",\"path\":\"^/drive/v3/files/root$\",\"from\":1,\"count\":1},\"do\":{\"status\":403,\"error_shape\":\"google\",\"reason\":\"storageQuotaExceeded\"}}]}");
		memset(&out, 0, sizeof(out));
		env.acct->remote->root(env.gd, &env.line, root_id, &out);
		CHECK(out.kind == OL_FULL);
		ol_outcome_clear(&out);

		ctrl_post(g_main_ctrl,
			  "/plan",
			  "{\"rules\":[{\"when\":{\"method\":\"GET\",\"path\":\"^/drive/v3/files/root$\",\"from\":1,\"count\":1},\"do\":{\"status\":403,\"error_shape\":\"google\",\"reason\":\"activeItemCreationLimitExceeded\"}}]}");
		memset(&out, 0, sizeof(out));
		env.acct->remote->root(env.gd, &env.line, root_id, &out);
		CHECK(out.kind == OL_FULL);
		ol_outcome_clear(&out);

		/* 403 item-only reasons -> OL_REFUSED. */
		ctrl_post(g_main_ctrl,
			  "/plan",
			  "{\"rules\":[{\"when\":{\"method\":\"GET\",\"path\":\"^/drive/v3/files/root$\",\"from\":1,\"count\":1},\"do\":{\"status\":403,\"error_shape\":\"google\",\"reason\":\"insufficientFilePermissions\"}}]}");
		memset(&out, 0, sizeof(out));
		env.acct->remote->root(env.gd, &env.line, root_id, &out);
		CHECK(out.kind == OL_REFUSED);
		ol_outcome_clear(&out);

		/* 403 domainPolicy & appNotAuthorizedToFile -> OL_DENIED. */
		ctrl_post(g_main_ctrl,
			  "/plan",
			  "{\"rules\":[{\"when\":{\"method\":\"GET\",\"path\":\"^/drive/v3/files/root$\",\"from\":1,\"count\":1},\"do\":{\"status\":403,\"error_shape\":\"google\",\"reason\":\"domainPolicy\"}}]}");
		memset(&out, 0, sizeof(out));
		env.acct->remote->root(env.gd, &env.line, root_id, &out);
		CHECK(out.kind == OL_DENIED);
		ol_outcome_clear(&out);

		ctrl_post(g_main_ctrl,
			  "/plan",
			  "{\"rules\":[{\"when\":{\"method\":\"GET\",\"path\":\"^/drive/v3/files/root$\",\"from\":1,\"count\":1},\"do\":{\"status\":403,\"error_shape\":\"google\",\"reason\":\"appNotAuthorizedToFile\"}}]}");
		memset(&out, 0, sizeof(out));
		env.acct->remote->root(env.gd, &env.line, root_id, &out);
		CHECK(out.kind == OL_DENIED);
		ol_outcome_clear(&out);
	}

	/* Token is NEVER sent to another host (0 times). */
	{
		struct cl_gdrive_options bad_opts;
		struct cl_gdrive *bad_gd;
		char other_base[128];
		char root_id[1025];
		struct mj_value *st;
		int64_t tot;
		int64_t af;

		reset_plan_and_stats(g_other_ctrl);
		(void)snprintf(other_base, sizeof(other_base), "https://127.0.0.1:%u", g_other_port);
		memset(&bad_opts, 0, sizeof(bad_opts));
		bad_opts.base = other_base;
		bad_gd = NULL;
		CHECK(cl_gdrive_open(&bad_opts, &bad_gd) == 0);

		/* env.session allowlist is ONLY 127.0.0.1:g_main_port -> OL_BROKEN, 0 requests to other! */
		memset(&out, 0, sizeof(out));
		cl_gdrive_remote(bad_gd)->root(bad_gd, &env.line, root_id, &out);
		CHECK(out.kind == OL_BROKEN);
		ol_outcome_clear(&out);
		cl_gdrive_close(bad_gd);

		st = ctrl_get_json(g_other_ctrl, "/stats");
		CHECK(ol_json_integer(st, "total_requests", &tot) == 0);
		CHECK(ol_json_integer(st, "auth_failures", &af) == 0);
		CHECK(tot == 0 && af == 0);
		mj_free(st);
	}

	gd_env_close(&env);
	printf("test_4_mark_read_space_errors_and_host_isolation: PASS\n");
}

struct tsan_worker_arg {
	struct gd_env *env;
	int idx;
};

static void *
tsan_worker_fn(void *arg)
{
	struct tsan_worker_arg *wa;
	struct ol_http *http;
	struct cl_line line;
	struct ol_outcome out;
	struct cl_item it;
	char cid[1025];
	uint64_t tot;
	uint64_t left;
	uint8_t buf[64];
	struct read_sink_buf rb;
	int i;

	wa = (struct tsan_worker_arg *)arg;
	CHECK(ol_http_open(g_ca_file, &http) == 0);
	line.session = wa->env->session;
	line.http = http;
	line.cancel = NULL;

	for (i = 0; i < 10; i++) {
		memset(&it, 0, sizeof(it));
		memset(&out, 0, sizeof(out));
		wa->env->acct->remote->item(wa->env->gd, &line, "T_FILE", &it, &out);
		CHECK(out.kind == OL_DONE);
		ol_outcome_clear(&out);

		rb.data = buf;
		rb.cap = sizeof(buf);
		rb.got = 0U;
		memset(&out, 0, sizeof(out));
		wa->env->acct->remote->read(wa->env->gd, &line, "T_FILE", &it, 0ULL, 12ULL, read_sink_cb, &rb, &out);
		CHECK(out.kind == OL_DONE && rb.got == 12U);
		ol_outcome_clear(&out);
		cl_item_clear(&it);

		memset(&it, 0, sizeof(it));
		memset(&out, 0, sizeof(out));
		wa->env->acct->remote->child(wa->env->gd, &line, "0AR", "tsan.txt", cid, &it, &out);
		CHECK(out.kind == OL_DONE);
		cl_item_clear(&it);
		ol_outcome_clear(&out);

		memset(&out, 0, sizeof(out));
		wa->env->acct->remote->space(wa->env->gd, &line, &tot, &left, &out);
		CHECK(out.kind == OL_DONE);
		ol_outcome_clear(&out);
	}

	ol_http_close(http);
	return NULL;
}

/*
 * Test 5: Concurrent TSan stress across 4 worker threads sharing cl_gdrive & ol_session.
 */
static void
test_5_tsan(void)
{
	struct gd_env env;
	pthread_t thrs[4];
	struct tsan_worker_arg args[4];
	int i;

	reset_plan_and_stats(g_main_ctrl);
	gd_env_open(&env, "t5", g_main_port, 0);

	ctrl_post(g_main_ctrl,
		  "/change",
		  "{\"op\":\"put_file\",\"id\":\"T_FILE\",\"parent\":\"0AR\",\"name\":\"tsan.txt\",\"content\":\"hello-tsan!!\"}");
	gd_sync_round(&env, OL_DONE);

	for (i = 0; i < 4; i++) {
		args[i].env = &env;
		args[i].idx = i;
		CHECK(pthread_create(&thrs[i], NULL, tsan_worker_fn, &args[i]) == 0);
	}
	for (i = 0; i < 4; i++)
		(void)pthread_join(thrs[i], NULL);

	gd_env_close(&env);
	printf("test_5_tsan: PASS\n");
}

int
main(int argc, char **argv)
{
	const char *mode;

	if (argc != 8) {
		fprintf(stderr, "usage: %s <all|tsan> DIR CA MAIN_PORT MAIN_CTRL OTHER_PORT OTHER_CTRL\n", argv[0]);
		return 2;
	}
	mode = argv[1];
	g_work_dir = argv[2];
	g_ca_file = argv[3];
	g_main_port = (unsigned)atoi(argv[4]);
	g_main_ctrl = (unsigned)atoi(argv[5]);
	g_other_port = (unsigned)atoi(argv[6]);
	g_other_ctrl = (unsigned)atoi(argv[7]);

	(void)mkdir(g_work_dir, 0700);
	(void)signal(SIGPIPE, SIG_IGN);
	(void)setvbuf(stdout, NULL, _IOLBF, 0);
	openlog("cloud-gdrive-test", LOG_PERROR, LOG_USER);

	g_accounts = NULL;
	CHECK(ol_accounts_open(on_accounts_changed, NULL, &g_accounts) == 0);
	CHECK(g_accounts != NULL);
	CHECK(wait_accounts_known(g_accounts, 5000) == 1);

	if (strcmp(mode, "all") == 0) {
		test_1_items_pagination_and_delta();
		test_2_incomplete_and_mid_listing_change();
		test_3_duplicates_escapes_and_folder_trash();
		test_4_mark_read_space_errors_and_host_isolation();
		printf("cloud-gdrive (all): PASS\n");
	} else if (strcmp(mode, "tsan") == 0) {
		test_5_tsan();
		printf("cloud-gdrive (tsan): PASS\n");
	} else {
		fprintf(stderr, "unknown mode: %s\n", mode);
		ol_accounts_close(g_accounts);
		closelog();
		return 2;
	}

	ol_accounts_close(g_accounts);
	closelog();
	return 0;
}
