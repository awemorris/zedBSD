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
#include "userland/desktop/libonline/queue-internal.h"
#include "userland/desktop/libonline/session.h"
#include "userland/desktop/libonline/sync.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <openssl/evp.h>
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

/* 1: the account runs on the fake clocks, so a send waits for no real time. */
static int g_account_clock;
static int64_t g_fake_wall = 1700000000LL;
static void (*g_moved_hook)(void *context, const char *from, const char *to);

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

static int64_t
fake_wall_now(void)
{
	int64_t v;

	(void)pthread_mutex_lock(&g_clock_lock);
	v = g_fake_wall;
	(void)pthread_mutex_unlock(&g_clock_lock);
	return v;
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
hash_sha(int fd, uint64_t size, struct ol_cancel *cancel, char ver[513], char sha[65], int *err)
{
	static const char hex[] = "0123456789abcdef";
	EVP_MD_CTX *ctx;
	unsigned char dig[SHA256_DIGEST_LENGTH];
	uint8_t buf[65536];
	uint64_t off;
	size_t i;

	(void)cancel;
	*err = 0;
	ctx = EVP_MD_CTX_new();
	CHECK(ctx != NULL);
	CHECK(EVP_DigestInit_ex(ctx, EVP_sha256(), NULL) == 1);
	off = 0ULL;
	while (off < size) {
		size_t want;
		ssize_t got;

		want = (size - off > sizeof(buf)) ? sizeof(buf) : (size_t)(size - off);
		got = pread(fd, buf, want, (off_t)off);
		if (got <= 0) {
			*err = (got < 0) ? errno : EIO;
			EVP_MD_CTX_free(ctx);
			return;
		}
		CHECK(EVP_DigestUpdate(ctx, buf, (size_t)got) == 1);
		off += (uint64_t)got;
	}
	CHECK(EVP_DigestFinal_ex(ctx, dig, NULL) == 1);
	EVP_MD_CTX_free(ctx);
	for (i = 0U; i < SHA256_DIGEST_LENGTH; i++) {
		sha[i * 2U] = hex[(dig[i] >> 4) & 0x0fU];
		sha[i * 2U + 1U] = hex[dig[i] & 0x0fU];
	}
	sha[64] = '\0';
	(void)snprintf(ver, 513U, "s:%s", sha);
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
	struct ol_change ch;
	struct cl_edit ed;
	uint64_t seq;

	memset(&ch, 0, sizeof(ch));
	(void)snprintf(ch.uuid, sizeof(ch.uuid), "%s", uuid);
	ch.object = (char *)object;
	ch.base = (char *)base;
	ch.payload = (char *)uuid;
	ch.payload_size = size;
	(void)snprintf(ch.payload_hash, sizeof(ch.payload_hash), "%s", sha256);

	ed = *edit;
	seq = 0ULL;
	return cl_engine_add((struct cl_account *)context, &ch, &ed, &seq);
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
	if (g_account_clock != 0) {
		aopts.now_wall = fake_wall_now;
		aopts.now_mono = fake_mono_now;
	}
	aopts.hooks.moved = g_moved_hook;
	aopts.hooks.context = env;
	CHECK(cl_account_open(&aopts, &env->acct) == 0);

	CHECK(ol_queue_open(env->db, env->dir, damaged, cl_engine_queue_ops(), env->acct, &env->queue) == 0);

	memset(&stopts, 0, sizeof(stopts));
	stopts.db = env->db;
	stopts.directory = env->dir;
	stopts.rescue = env->rescue_dir;
	stopts.boot = "boot1";
	stopts.damaged = damaged;
	stopts.hash = hash_sha;
	stopts.now = g_account_clock != 0 ? fake_wall_now : NULL;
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
	unsigned heard;		/* how often the line told of bytes */
	unsigned heard_first;	/* and how often before the sink's first bytes */
	uint64_t heard_done;	/* the last it told */
};

static int
read_sink_cb(void *context, uint64_t offset, const void *bytes, size_t length)
{
	struct read_sink_buf *buf;

	buf = (struct read_sink_buf *)context;
	if (buf->got == 0U)
		buf->heard_first = buf->heard;
	if (offset + length > buf->cap)
		return ENOSPC;
	memcpy(buf->data + offset, bytes, length);
	buf->got += length;
	return 0;
}

/* Counts what a line tells while bytes arrive. */
static void
read_hear_cb(void *context, uint64_t done, uint64_t total)
{
	struct read_sink_buf *buf;

	(void)total;
	buf = (struct read_sink_buf *)context;
	buf->heard++;
	buf->heard_done = done;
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
	memset(&line, 0, sizeof(line));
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

	/* The line tells of the bytes as they arrive, before the sink gets them all at once. */
	{
		static char put[300000];
		struct read_sink_buf large;
		struct cl_item big;
		int length;

		length = snprintf(put, sizeof(put), "{\"op\":\"put_file\",\"id\":\"R_LARGE\",\"parent\":\"0AR\",\"name\":\"large.bin\",\"content\":\"%0262144d\"}", 0);
		CHECK(length > 0 && (size_t)length < sizeof(put));
		ctrl_post(g_main_ctrl, "/change", put);
		memset(&big, 0, sizeof(big));
		memset(&out, 0, sizeof(out));
		env.acct->remote->item(env.gd, &env.line, "R_LARGE", &big, &out);
		CHECK(out.kind == OL_DONE && big.size == 262144ULL);
		ol_outcome_clear(&out);

		memset(&large, 0, sizeof(large));
		large.cap = 262144U;
		large.data = malloc(large.cap);
		CHECK(large.data != NULL);
		env.line.progress = read_hear_cb;
		env.line.progress_context = &large;
		env.acct->remote->read(env.gd, &env.line, "R_LARGE", &big, 0ULL, big.size, read_sink_cb, &large, &out);
		env.line.progress = NULL;
		CHECK(out.kind == OL_DONE && large.got == 262144U);
		CHECK(large.heard_first >= 2U && large.heard_done == big.size);
		free(large.data);
		ol_outcome_clear(&out);
		cl_item_clear(&big);
		ctrl_post(g_main_ctrl, "/change", "{\"op\":\"trash\",\"id\":\"R_LARGE\"}");
	}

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

/*
 * The write side: what the machine changes arrives at the service once, and
 * no content a machine saved is lost.
 */

#define MIB		(1024U * 1024U)
#define GD_ITEMS_MAX	512U
#define GD_SHAS_MAX	2048U
#define GD_CONFLICT	"Conflict"

/* One item of the fake service, as GET /data tells it. */
struct gd_item {
	char id[128];
	char name[256];
	char parent[128];
	char sha[65];
	int folder;
	int live;
};

/* The whole fake service at one moment. */
struct gd_world {
	struct gd_item item[GD_ITEMS_MAX];
	size_t count;
	char sha[GD_SHAS_MAX][65];	/* every content any item holds or held */
	size_t sha_count;
	int64_t deletes;
	int64_t upload_bytes;
	int64_t sessions;
	int64_t auth_on_upload;
};

static struct gd_world g_gd_world;

/* Reads the fake service's items. */
static struct gd_world *
gd_look(void)
{
	struct gd_world *w;
	struct mj_value *root;
	struct mj_value *items;
	struct mj_value *entry;
	struct mj_value *list;
	struct mj_value *one;

	w = &g_gd_world;
	memset(w, 0, sizeof(*w));
	root = ctrl_get_json(g_main_ctrl, "/data");
	items = ol_json_object(root, "items");
	CHECK(items != NULL);
	CHECK(ol_json_integer(root, "deletes", &w->deletes) == 0);
	CHECK(ol_json_integer(root, "upload_bytes", &w->upload_bytes) == 0);
	CHECK(ol_json_integer(root, "sessions_opened", &w->sessions) == 0);
	CHECK(ol_json_integer(root, "auth_on_upload", &w->auth_on_upload) == 0);

	for (entry = items->child; entry != NULL; entry = entry->next) {
		struct gd_item *it;
		const char *text;
		int trashed;
		int removed;

		CHECK(w->count < GD_ITEMS_MAX);
		it = &w->item[w->count++];
		(void)snprintf(it->id, sizeof(it->id), "%s", ol_json_text(entry, "id"));
		(void)snprintf(it->name, sizeof(it->name), "%s", ol_json_text(entry, "name"));
		list = ol_json_array(entry, "parents");
		if (list != NULL && list->child != NULL)
			(void)snprintf(it->parent, sizeof(it->parent), "%s", list->child->text);
		text = ol_json_text(entry, "mimeType");
		it->folder = strcmp(text, "application/vnd.google-apps.folder") == 0 ? 1 : 0;
		trashed = 0;
		removed = 0;
		CHECK(ol_json_boolean(entry, "effective_trashed", &trashed) == 0);
		CHECK(ol_json_boolean(entry, "removed", &removed) == 0);
		it->live = (trashed == 0 && removed == 0) ? 1 : 0;
		(void)snprintf(it->sha, sizeof(it->sha), "%s", ol_json_text(entry, "content_sha256"));
		if (it->folder == 0) {
			CHECK(w->sha_count < GD_SHAS_MAX);
			memcpy(w->sha[w->sha_count++], it->sha, sizeof(it->sha));
		}
		list = ol_json_array(entry, "revisions");
		for (one = list != NULL ? list->child : NULL; one != NULL; one = one->next) {
			CHECK(w->sha_count < GD_SHAS_MAX);
			(void)snprintf(w->sha[w->sha_count++], 65U, "%s", one->text);
		}
	}
	mj_free(root);
	return w;
}

/* Counts the live items of one name in one folder. */
static size_t
gd_count(const struct gd_world *w, const char *parent, const char *name)
{
	size_t i;
	size_t n;

	n = 0U;
	for (i = 0U; i < w->count; i++) {
		if (w->item[i].live != 0 && strcmp(w->item[i].parent, parent) == 0 &&
		    strcmp(w->item[i].name, name) == 0)
			n++;
	}
	return n;
}

/* The one live item of a name. */
static const struct gd_item *
gd_one(const struct gd_world *w, const char *parent, const char *name)
{
	size_t i;

	CHECK(gd_count(w, parent, name) == 1U);
	for (i = 0U; i < w->count; i++) {
		if (w->item[i].live != 0 && strcmp(w->item[i].parent, parent) == 0 &&
		    strcmp(w->item[i].name, name) == 0)
			return &w->item[i];
	}
	return NULL;
}

/* Counts the live items. */
static size_t
gd_live(const struct gd_world *w)
{
	size_t i;
	size_t n;

	n = 0U;
	for (i = 0U; i < w->count; i++) {
		if (w->item[i].live != 0)
			n++;
	}
	return n;
}

/* Counts the live items whose name marks a conflict copy. */
static size_t
gd_copies(const struct gd_world *w)
{
	size_t i;
	size_t n;

	n = 0U;
	for (i = 0U; i < w->count; i++) {
		if (w->item[i].live != 0 && strstr(w->item[i].name, GD_CONFLICT) != NULL)
			n++;
	}
	return n;
}

/* The hex SHA-256 of bytes. */
static void
gd_sha(const void *bytes, size_t len, char out[65])
{
	char prefixed[67];

	sha256_prefixed(bytes, len, prefixed);
	(void)snprintf(out, 65U, "%s", prefixed + 2);
}

/* 1: some item of the service holds or held these bytes. */
static int
gd_has_bytes(const struct gd_world *w, const void *bytes, size_t len)
{
	char sha[65];
	size_t i;

	gd_sha(bytes, len, sha);
	for (i = 0U; i < w->sha_count; i++) {
		if (strcmp(w->sha[i], sha) == 0)
			return 1;
	}
	return 0;
}

/* Makes len bytes that differ for every seed. */
static uint8_t *
gd_bytes(unsigned seed, size_t len)
{
	uint8_t *bytes;
	uint64_t mix;
	size_t i;

	bytes = malloc(len + 1U);
	CHECK(bytes != NULL);
	mix = 0x9e3779b97f4a7c15ULL * (uint64_t)(seed + 1U);
	for (i = 0U; i < len; i++) {
		if (i % 8U == 0U) {
			mix ^= mix << 13;
			mix ^= mix >> 7;
			mix ^= mix << 17;
		}
		bytes[i] = (uint8_t)(mix >> ((i % 8U) * 8U));
	}
	return bytes;
}

static void
gd_write_fd(int fd, const void *bytes, size_t len)
{
	size_t off;

	off = 0U;
	while (off < len) {
		ssize_t put;

		put = write(fd, (const uint8_t *)bytes + off, len - off);
		CHECK(put > 0);
		off += (size_t)put;
	}
}

/* The machine's user makes a file. */
static void
gd_create(struct gd_env *env, const char *object, const char *parent, const char *name, const void *bytes, size_t len)
{
	struct cl_write write_of;
	struct cl_store_result result;
	int fd;

	CHECK(cl_store_create(env->store, object, parent, name, &fd, &write_of) == 0);
	if (len > 0U)
		gd_write_fd(fd, bytes, len);
	(void)close(fd);
	CHECK(cl_store_finish(env->store, write_of.file, 0, NULL, &result) == 0);
	cl_write_clear(&write_of);
}

/* The machine's user saves other bytes over a file it shows. */
static void
gd_modify(struct gd_env *env, const char *object, const char *base, const char *parent, const char *name,
	  const void *bytes, size_t len)
{
	struct cl_write as;
	struct cl_write write_of;
	struct cl_copy copy;
	struct cl_store_result result;
	uint64_t file;
	int fd;
	int shared;

	file = 0ULL;
	memset(&copy, 0, sizeof(copy));
	if (cl_store_copy(env->store, object, &copy) == 0) {
		if (copy.version == NULL || strcmp(copy.version, base) != 0) {
			(void)cl_store_forget(env->store, object, copy.file);
		} else {
			fd = -1;
			shared = 0;
			if (cl_store_open_copy(env->store, object, &copy, &fd, &shared) == 0) {
				(void)close(fd);
				if (shared == 0)
					file = copy.file;
			}
		}
		cl_copy_clear(&copy);
	}
	if (file == 0ULL) {
		struct cl_ranges ranges;

		fd = -1;
		memset(&copy, 0, sizeof(copy));
		CHECK(cl_store_new_copy(env->store, object, base, 0ULL, &fd, &copy) == 0);
		(void)close(fd);
		memset(&ranges, 0, sizeof(ranges));
		CHECK(cl_store_filled(env->store, object, copy.file, &ranges,
				      "0000000000000000000000000000000000000000000000000000000000000000") == 0);
		cl_ranges_clear(&ranges);
		file = copy.file;
		cl_copy_clear(&copy);
	}

	memset(&as, 0, sizeof(as));
	as.file = file;
	as.object = (char *)object;
	as.base = (char *)base;
	as.parent = (char *)parent;
	as.name = (char *)name;
	as.modified = -1;
	CHECK(cl_store_modify(env->store, &as, &write_of) == 0);
	fd = -1;
	shared = 0;
	CHECK(cl_store_open_write(env->store, write_of.file, &fd, &shared) == 0);
	CHECK(ftruncate(fd, 0) == 0);
	if (len > 0U)
		gd_write_fd(fd, bytes, len);
	(void)close(fd);
	CHECK(cl_store_finish(env->store, write_of.file, 0, NULL, &result) == 0);
	cl_write_clear(&write_of);
}

/* Queues a change without bytes: a folder, a rename, a move or a removal. */
static void
gd_queue(struct gd_env *env, const char *object, unsigned op, int folder, const char *parent, const char *name,
	 const char *base, const char *version, int tree)
{
	struct ol_change ch;
	struct cl_edit ed;
	uint64_t seq;

	memset(&ch, 0, sizeof(ch));
	ch.object = (char *)object;
	ch.base = (char *)base;
	memset(&ed, 0, sizeof(ed));
	ed.op = op;
	ed.folder = folder;
	ed.parent = (char *)parent;
	ed.name = (char *)name;
	ed.version = (char *)version;
	ed.modified = -1;
	ed.tree = tree;
	cl_account_lock(env->acct);
	CHECK(cl_engine_add(env->acct, &ch, &ed, &seq) == 0);
	cl_account_unlock(env->acct);
}

/* Makes every queued change due: waiting ones now, blocked ones retried. */
static void
gd_due(struct gd_env *env)
{
	char cursor[OL_DB_KEY_MAX + 1U];
	struct ol_batch *batch;
	int has_cursor;
	int dirty;

	ol_queue_wake(env->queue);
	ol_queue_lock(env->queue);
	batch = NULL;
	CHECK(ol_batch_new(&batch) == 0);
	dirty = 0;
	has_cursor = 0;
	for (;;) {
		char key[OL_DB_KEY_MAX + 1U];
		struct ol_change ch;
		int unread;

		if (ol_db_next(env->db, "q/", has_cursor != 0 ? cursor : NULL, key, sizeof(key)) != 0)
			break;
		(void)snprintf(cursor, sizeof(cursor), "%s", key);
		has_cursor = 1;
		memset(&ch, 0, sizeof(ch));
		unread = 0;
		if (ol_queue_db_read_change(env->db, key, &ch, &unread) == 0 && unread == 0 &&
		    ch.state == OL_CHANGE_WAITING && ch.next_time > 0) {
			ch.next_time = 0;
			CHECK(ol_queue_db_put_change(batch, &ch) == 0);
			dirty = 1;
		}
		ol_change_clear(&ch);
	}
	if (dirty != 0) {
		CHECK(ol_db_commit(env->db, batch) == 0);
		ol_queue_note_db_commit_locked(env->queue);
	}
	ol_batch_free(batch);
	ol_queue_unlock(env->queue);
}

/* Sends what waits, once. */
static void
gd_send(struct gd_env *env)
{
	int64_t next_time;
	int again;
	unsigned turns;

	ol_session_network_changed(env->session);
	gd_due(env);
	turns = 0U;
	do {
		fake_mono_advance(15000LL);
		next_time = 0;
		again = 0;
		CHECK(cl_engine_sender_step(env->acct, &env->line, &next_time, &again) == 0);
	} while (again != 0 && ++turns < 64U);
}

/* Reads the service's changes; 1: all read. */
static int
gd_round(struct gd_env *env)
{
	struct ol_outcome out;
	int again;
	int done;

	ol_session_network_changed(env->session);
	do {
		memset(&out, 0, sizeof(out));
		again = 0;
		(void)cl_engine_round(env->acct, &env->line, &again, &out);
		done = out.kind == OL_DONE ? 1 : 0;
		if (done == 0)
			again = 0;
		ol_outcome_clear(&out);
	} while (again != 0);
	return done;
}

/* The changes still queued, and the word of the first blocked one. */
static size_t
gd_left(struct gd_env *env, char word[64])
{
	size_t waiting;
	size_t blocked;
	uint64_t after;

	if (word != NULL) {
		word[0] = '\0';
		after = 0ULL;
		for (;;) {
			struct ol_change ch;

			memset(&ch, 0, sizeof(ch));
			if (ol_queue_next(env->queue, NULL, after, &ch) != 0)
				break;
			after = ch.seq;
			if (ch.state == OL_CHANGE_BLOCKED && word[0] == '\0')
				(void)snprintf(word, 64U, "%s", ch.error);
			ol_change_clear(&ch);
		}
	}
	ol_queue_counts(env->queue, &waiting, &blocked);
	return waiting + blocked;
}

/* Sends and reads until nothing waits; fails when something stays. */
static void
gd_drain(struct gd_env *env)
{
	char word[64];
	unsigned turn;

	for (turn = 0U; turn < 30U; turn++) {
		gd_send(env);
		(void)gd_round(env);
		if (gd_left(env, NULL) == 0U)
			break;
	}
	if (gd_left(env, word) != 0U)
		fprintf(stderr, "queue not drained: %zu left, word %s\n", gd_left(env, NULL), word);
	CHECK(gd_left(env, NULL) == 0U);
	CHECK(gd_round(env) == 1);
}

/* Puts one fault rule on the service. */
static void
gd_fault(const char *method, const char *path, unsigned from, unsigned count, const char *action)
{
	char rule[1024];

	(void)snprintf(rule, sizeof(rule),
		       "{\"rules\":[{\"when\":{\"method\":\"%s\",\"path\":\"%s\",\"from\":%u,\"count\":%u},\"do\":{%s}}]}",
		       method, path, from, count, action);
	ctrl_post(g_main_ctrl, "/plan", rule);
}

static void
gd_calm(void)
{
	ctrl_post(g_main_ctrl, "/plan", "{\"rules\":[]}");
}

/* Makes a fresh environment on an empty service. */
static void
gd_fresh(struct gd_env *env, const char *sub)
{
	reset_plan_and_stats(g_main_ctrl);
	ctrl_post(g_main_ctrl, "/tokens",
		  "{\"valid\":[\"" TOK_SENTINEL "\"],\"require_auth\":true,\"plain_paths\":[\"^/upload/drive/v3/files\"]}");
	gd_env_open(env, sub, g_main_port, 0);
	CHECK(gd_round(env) == 1);
}

/* The tree's entry of a name. */
static struct cl_seen
gd_seen(struct gd_env *env, const char *parent, const char *name)
{
	struct cl_seen seen;

	memset(&seen, 0, sizeof(seen));
	check_tree_lookup(env, parent, name, &seen);
	return seen;
}

/*
 * Test 6: folders, empty, small and multi-piece files arrive; content, name,
 * place and removal follow; removals go to the trash.
 */
static void
test_6_writes_reach_the_service(void)
{
	struct gd_env env;
	struct gd_world *w;
	struct cl_seen seen;
	const struct gd_item *it;
	uint8_t *small;
	uint8_t *other;
	uint8_t *big;
	char sha[65];
	char old_sha[65];
	char docs[128];
	char object[128];
	char version[80];

	gd_fresh(&env, "w6");
	small = gd_bytes(1U, 1000U);
	other = gd_bytes(2U, 2000U);
	big = gd_bytes(3U, 17U * MIB);

	gd_queue(&env, "new-d1", CL_MAKE, 1, "0AR", "docs", NULL, "", 0);
	gd_create(&env, "new-f1", "new-d1", SECRET_NAME_SENTINEL, small, 1000U);
	gd_create(&env, "new-f2", "0AR", "empty.txt", NULL, 0U);
	gd_create(&env, "new-f3", "0AR", "big.bin", big, 17U * MIB);
	gd_drain(&env);

	w = gd_look();
	it = gd_one(w, "0AR", "docs");
	CHECK(it->folder != 0 && strncmp(it->id, "gen-", 4U) == 0);
	(void)snprintf(docs, sizeof(docs), "%s", it->id);
	gd_sha(small, 1000U, sha);
	CHECK(strcmp(gd_one(w, docs, SECRET_NAME_SENTINEL)->sha, sha) == 0);
	gd_sha(NULL, 0U, sha);
	CHECK(strcmp(gd_one(w, "0AR", "empty.txt")->sha, sha) == 0);
	gd_sha(big, 17U * MIB, sha);
	CHECK(strcmp(gd_one(w, "0AR", "big.bin")->sha, sha) == 0);
	CHECK(gd_live(w) == 4U);
	CHECK(w->sessions == 2);
	CHECK(w->auth_on_upload == 0 && w->deletes == 0);

	/* New bytes go into the same file; the old ones stay as a revision. */
	seen = gd_seen(&env, docs, SECRET_NAME_SENTINEL);
	(void)snprintf(object, sizeof(object), "%s", seen.object);
	(void)snprintf(version, sizeof(version), "%s", seen.version);
	gd_modify(&env, object, version, docs, SECRET_NAME_SENTINEL, other, 2000U);
	gd_drain(&env);
	w = gd_look();
	gd_sha(other, 2000U, sha);
	gd_sha(small, 1000U, old_sha);
	CHECK(strcmp(gd_one(w, docs, SECRET_NAME_SENTINEL)->sha, sha) == 0);
	CHECK(gd_has_bytes(w, small, 1000U) == 1);
	CHECK(strcmp(sha, old_sha) != 0);
	CHECK(gd_live(w) == 4U && gd_copies(w) == 0U);

	/* An empty save over a file, then bytes again. */
	seen = gd_seen(&env, "0AR", "empty.txt");
	(void)snprintf(object, sizeof(object), "%s", seen.object);
	(void)snprintf(version, sizeof(version), "%s", seen.version);
	gd_modify(&env, object, version, "0AR", "empty.txt", small, 1000U);
	gd_drain(&env);
	seen = gd_seen(&env, "0AR", "empty.txt");
	(void)snprintf(version, sizeof(version), "%s", seen.version);
	gd_modify(&env, object, version, "0AR", "empty.txt", NULL, 0U);
	gd_drain(&env);
	w = gd_look();
	gd_sha(NULL, 0U, sha);
	CHECK(strcmp(gd_one(w, "0AR", "empty.txt")->sha, sha) == 0);
	CHECK(gd_live(w) == 4U && gd_copies(w) == 0U);

	/* Rename and move, then both kinds of removal. */
	seen = gd_seen(&env, docs, SECRET_NAME_SENTINEL);
	(void)snprintf(object, sizeof(object), "%s", seen.object);
	gd_queue(&env, object, CL_MOVE, 0, "0AR", "moved.txt", "", NULL, 0);
	gd_drain(&env);
	w = gd_look();
	gd_sha(other, 2000U, sha);
	CHECK(strcmp(gd_one(w, "0AR", "moved.txt")->sha, sha) == 0);
	CHECK(gd_count(w, docs, SECRET_NAME_SENTINEL) == 0U);

	seen = gd_seen(&env, "0AR", "moved.txt");
	(void)snprintf(object, sizeof(object), "%s", seen.object);
	(void)snprintf(version, sizeof(version), "%s", seen.version);
	gd_queue(&env, object, CL_REMOVE, 0, NULL, NULL, version, NULL, 0);
	gd_drain(&env);
	gd_queue(&env, docs, CL_REMOVE, 1, NULL, NULL, "", NULL, 1);
	gd_drain(&env);
	w = gd_look();
	CHECK(gd_count(w, "0AR", "moved.txt") == 0U && gd_count(w, "0AR", "docs") == 0U);
	CHECK(gd_live(w) == 2U);
	CHECK(gd_has_bytes(w, other, 2000U) == 1);
	CHECK(w->deletes == 0 && w->auth_on_upload == 0);

	free(small);
	free(other);
	free(big);
	gd_env_close(&env);
	printf("test_6_writes_reach_the_service: PASS\n");
}

/*
 * Test 7: the service takes a request and its answer is lost.  Every change
 * arrives exactly once, with no conflict copy.
 */
static void
test_7_answers_lost(void)
{
	static const struct {
		const char *method;
		const char *path;
		unsigned from;
		unsigned count;
		int what;	/* 0 folder, 1 empty file, 2 small, 3 three pieces, 4 content, 5 rename, 6 removal */
	} cases[] = {
		{ "POST", "^/drive/v3/files$", 1U, 1U, 0 },
		{ "POST", "^/drive/v3/files$", 1U, 5U, 0 },
		{ "POST", "^/drive/v3/files$", 1U, 1U, 1 },
		{ "POST", "^/upload/", 1U, 1U, 2 },
		{ "PUT", "^/upload/", 1U, 1U, 2 },
		{ "PUT", "^/upload/", 2U, 1U, 3 },
		{ "PUT", "^/upload/", 3U, 1U, 3 },
		{ "PATCH", "^/upload/", 1U, 1U, 4 },
		{ "PUT", "^/upload/", 1U, 1U, 4 },
		{ "PATCH", "^/drive/v3/files/", 1U, 1U, 5 },
		{ "PATCH", "^/drive/v3/files/", 1U, 1U, 6 }
	};
	struct gd_env env;
	struct gd_world *w;
	struct cl_seen seen;
	uint8_t *first;
	uint8_t *second;
	char sub[16];
	char sha[65];
	char object[128];
	char version[80];
	size_t i;
	size_t len;
	int what;

	first = gd_bytes(11U, 17U * MIB);
	second = gd_bytes(12U, 3000U);
	for (i = 0U; i < sizeof(cases) / sizeof(cases[0]); i++) {
		(void)snprintf(sub, sizeof(sub), "w7_%zu", i);
		gd_fresh(&env, sub);
		what = cases[i].what;
		len = what == 3 ? 17U * MIB : 1000U;
		if (what >= 4) {
			gd_create(&env, "new-a", "0AR", "a.txt", first, 1000U);
			gd_drain(&env);
		}
		gd_fault(cases[i].method, cases[i].path, cases[i].from, cases[i].count, "\"cut_after\":true");

		if (what == 0) {
			gd_queue(&env, "new-a", CL_MAKE, 1, "0AR", "a.txt", NULL, "", 0);
		} else if (what == 1) {
			gd_create(&env, "new-a", "0AR", "a.txt", NULL, 0U);
		} else if (what == 2 || what == 3) {
			gd_create(&env, "new-a", "0AR", "a.txt", first, len);
		} else {
			seen = gd_seen(&env, "0AR", "a.txt");
			(void)snprintf(object, sizeof(object), "%s", seen.object);
			(void)snprintf(version, sizeof(version), "%s", seen.version);
			if (what == 4)
				gd_modify(&env, object, version, "0AR", "a.txt", second, 3000U);
			else if (what == 5)
				gd_queue(&env, object, CL_MOVE, 0, "0AR", "b.txt", "", NULL, 0);
			else
				gd_queue(&env, object, CL_REMOVE, 0, NULL, NULL, version, NULL, 0);
		}
		gd_drain(&env);
		gd_calm();

		w = gd_look();
		if (w->count != 1U)
			fprintf(stderr, "case %zu: %zu items\n", i, w->count);
		CHECK(w->count == 1U && gd_copies(w) == 0U && w->deletes == 0 && w->auth_on_upload == 0);
		if (what == 6) {
			CHECK(gd_live(w) == 0U);
		} else {
			const struct gd_item *it;

			it = gd_one(w, "0AR", what == 5 ? "b.txt" : "a.txt");
			if (what == 4)
				gd_sha(second, 3000U, sha);
			else
				gd_sha(first, what == 1 ? 0U : len, sha);
			CHECK(what == 0 || strcmp(it->sha, sha) == 0);
		}
		gd_env_close(&env);
	}
	free(first);
	free(second);
	printf("test_7_answers_lost: PASS\n");
}

/*
 * Test 8: an upload goes on from what the service says it has, over a lost
 * network and a restart; partial answers, a forgotten session, and the id
 * saved before the first request.
 */
static void
test_8_resume_and_restart(void)
{
	struct gd_env env;
	struct gd_world *w;
	uint8_t *big;
	char sha[65];
	size_t len;

	/* 100 MiB: the network goes after four pieces and the daemon restarts. */
	len = 100U * MIB;
	big = gd_bytes(21U, len);
	gd_fresh(&env, "w8a");
	gd_create(&env, "new-a", "0AR", "big.bin", big, len);
	gd_fault("PUT", "^/upload/", 5U, 100000U, "\"cut_before\":true");
	gd_send(&env);
	CHECK(gd_left(&env, NULL) == 1U);
	gd_env_close(&env);
	gd_calm();
	gd_env_open(&env, "w8a", g_main_port, 0);
	gd_drain(&env);
	w = gd_look();
	gd_sha(big, len, sha);
	CHECK(strcmp(gd_one(w, "0AR", "big.bin")->sha, sha) == 0);
	CHECK(w->count == 1U && w->sessions == 1);
	CHECK(w->upload_bytes <= (int64_t)len + 10 * (int64_t)MIB);
	gd_env_close(&env);

	/* A piece taken only in part, and an answer without a Range. */
	len = 20U * MIB;
	gd_fresh(&env, "w8b");
	gd_create(&env, "new-a", "0AR", "part.bin", big, len);
	ctrl_post(g_main_ctrl, "/plan",
		  "{\"rules\":[{\"when\":{\"method\":\"PUT\",\"path\":\"^/upload/\",\"from\":1,\"count\":1},"
		  "\"do\":{\"ack_bytes\":262144}},"
		  "{\"when\":{\"method\":\"PUT\",\"path\":\"^/upload/\",\"from\":2,\"count\":1},"
		  "\"do\":{\"drop_range\":true}}]}");
	gd_drain(&env);
	gd_calm();
	w = gd_look();
	gd_sha(big, len, sha);
	CHECK(strcmp(gd_one(w, "0AR", "part.bin")->sha, sha) == 0);
	CHECK(w->count == 1U && gd_copies(w) == 0U);
	gd_env_close(&env);

	/* The service forgets the session: a new one, the same file. */
	gd_fresh(&env, "w8c");
	gd_create(&env, "new-a", "0AR", "lost.bin", big, len);
	gd_fault("PUT", "^/upload/", 2U, 1U, "\"expire_session\":true");
	gd_drain(&env);
	gd_calm();
	w = gd_look();
	CHECK(strcmp(gd_one(w, "0AR", "lost.bin")->sha, sha) == 0);
	CHECK(w->count == 1U && w->sessions == 2 && gd_copies(w) == 0U);
	gd_env_close(&env);

	/* The id is saved before the request: a restart asks for the same one. */
	gd_fresh(&env, "w8d");
	gd_create(&env, "new-a", "0AR", "once.txt", big, 100U);
	gd_fault("POST", "^/upload/", 1U, 100000U, "\"cut_before\":true");
	gd_send(&env);
	CHECK(gd_left(&env, NULL) == 1U);
	gd_env_close(&env);
	gd_calm();
	gd_env_open(&env, "w8d", g_main_port, 0);
	gd_drain(&env);
	w = gd_look();
	CHECK(w->count == 1U);
	CHECK(strcmp(gd_one(w, "0AR", "once.txt")->id, "gen-1") == 0);
	gd_env_close(&env);

	free(big);
	printf("test_8_resume_and_restart: PASS\n");
}

/*
 * Test 9: the service changed first.  Its bytes are not overwritten; the
 * machine's bytes arrive beside them.
 */
static void
test_9_changed_there_first(void)
{
	struct gd_env env;
	struct gd_world *w;
	struct cl_seen seen;
	uint8_t *mine;
	uint8_t *base;
	char rule[1024];
	char object[128];
	char version[80];
	char id[128];
	char word[64];
	const char *theirs;
	size_t len;
	unsigned which;

	theirs = "their bytes";
	base = gd_bytes(31U, 1000U);

	/*
	 * 0: before the send; 1: during the first piece; 2: during the last one;
	 * 3: after the last one was taken, before its lost answer is asked for.
	 */
	for (which = 0U; which < 4U; which++) {
		char sub[16];
		unsigned at;

		len = which == 1U ? 20U * MIB : 3000U;
		mine = gd_bytes(32U + which, len);
		(void)snprintf(sub, sizeof(sub), "w9_%u", which);
		gd_fresh(&env, sub);
		gd_create(&env, "new-a", "0AR", "a.txt", base, 1000U);
		gd_drain(&env);
		seen = gd_seen(&env, "0AR", "a.txt");
		(void)snprintf(object, sizeof(object), "%s", seen.object);
		(void)snprintf(version, sizeof(version), "%s", seen.version);
		(void)snprintf(id, sizeof(id), "%s", gd_one(gd_look(), "0AR", "a.txt")->id);
		gd_modify(&env, object, version, "0AR", "a.txt", mine, len);

		if (which == 0U) {
			(void)snprintf(rule, sizeof(rule), "{\"op\":\"update_file\",\"id\":\"%s\",\"content\":\"%s\"}",
				       id, theirs);
			ctrl_post(g_main_ctrl, "/change", rule);
		} else if (which == 3U) {
			(void)snprintf(rule, sizeof(rule),
				       "{\"rules\":[{\"when\":{\"method\":\"PUT\",\"path\":\"^/upload/\",\"from\":1,\"count\":1},"
				       "\"do\":{\"cut_after\":true}},"
				       "{\"when\":{\"method\":\"PUT\",\"path\":\"^/upload/\",\"from\":2,\"count\":1},"
				       "\"do\":{\"mid_change\":{\"op\":\"update_file\",\"id\":\"%s\",\"content\":\"%s\"}}}]}",
				       id, theirs);
			ctrl_post(g_main_ctrl, "/plan", rule);
		} else {
			at = 1U;
			(void)snprintf(rule, sizeof(rule),
				       "\"mid_change\":{\"op\":\"update_file\",\"id\":\"%s\",\"content\":\"%s\"}",
				       id, theirs);
			gd_fault("PUT", "^/upload/", at, 1U, rule);
		}
		gd_send(&env);
		gd_drain(&env);
		gd_calm();

		w = gd_look();
		CHECK(gd_has_bytes(w, theirs, strlen(theirs)) == 1);
		CHECK(gd_has_bytes(w, mine, len) == 1);
		CHECK(gd_has_bytes(w, base, 1000U) == 1);
		if (which != 2U) {
			char sha[65];

			/* Theirs keeps the name, mine stands beside it. */
			gd_sha(theirs, strlen(theirs), sha);
			CHECK(strcmp(gd_one(w, "0AR", "a.txt")->sha, sha) == 0);
			CHECK(gd_live(w) == 2U && gd_copies(w) == 1U);
		} else {
			/* Too late to see: theirs is the revision before mine. */
			char sha[65];

			gd_sha(mine, len, sha);
			CHECK(strcmp(gd_one(w, "0AR", "a.txt")->sha, sha) == 0);
			CHECK(gd_live(w) == 1U);
		}
		CHECK(w->deletes == 0);
		free(mine);
		gd_env_close(&env);
	}

	/* The file went into the trash there: the saved bytes still arrive. */
	gd_fresh(&env, "w9t");
	mine = gd_bytes(40U, 3000U);
	gd_create(&env, "new-a", "0AR", "a.txt", base, 1000U);
	gd_drain(&env);
	seen = gd_seen(&env, "0AR", "a.txt");
	(void)snprintf(object, sizeof(object), "%s", seen.object);
	(void)snprintf(version, sizeof(version), "%s", seen.version);
	(void)snprintf(rule, sizeof(rule), "{\"op\":\"trash\",\"id\":\"%s\"}", gd_one(gd_look(), "0AR", "a.txt")->id);
	ctrl_post(g_main_ctrl, "/change", rule);
	gd_modify(&env, object, version, "0AR", "a.txt", mine, 3000U);
	gd_send(&env);
	gd_drain(&env);
	w = gd_look();
	CHECK(gd_live(w) == 1U);
	{
		char sha[65];
		size_t i;
		size_t found;

		gd_sha(mine, 3000U, sha);
		found = 0U;
		for (i = 0U; i < w->count; i++) {
			if (w->item[i].live != 0 && strcmp(w->item[i].sha, sha) == 0)
				found++;
		}
		CHECK(found == 1U);
	}
	gd_env_close(&env);
	free(mine);

	/* A new file for a folder that went into the trash waits, then moves. */
	gd_fresh(&env, "w9g");
	gd_queue(&env, "new-d1", CL_MAKE, 1, "0AR", "docs", NULL, "", 0);
	gd_drain(&env);
	(void)snprintf(id, sizeof(id), "%s", gd_one(gd_look(), "0AR", "docs")->id);
	(void)snprintf(rule, sizeof(rule), "{\"op\":\"trash\",\"id\":\"%s\"}", id);
	ctrl_post(g_main_ctrl, "/change", rule);
	gd_create(&env, "new-a", id, "in.txt", base, 1000U);
	gd_send(&env);
	CHECK(gd_left(&env, word) == 1U);
	CHECK(strcmp(word, "gone") == 0);
	CHECK(gd_look()->count == 1U);
	gd_queue(&env, "new-a", CL_MOVE, 0, "0AR", "in.txt", "", NULL, 0);
	gd_drain(&env);
	w = gd_look();
	CHECK(gd_count(w, "0AR", "in.txt") == 1U);
	gd_env_close(&env);

	/* A folder removed here that was filled there is not trashed. */
	gd_fresh(&env, "w9f");
	gd_queue(&env, "new-d1", CL_MAKE, 1, "0AR", "docs", NULL, "", 0);
	gd_drain(&env);
	(void)snprintf(id, sizeof(id), "%s", gd_one(gd_look(), "0AR", "docs")->id);
	(void)snprintf(rule, sizeof(rule),
		       "{\"op\":\"put_file\",\"id\":\"THEIRS\",\"parent\":\"%s\",\"name\":\"t.txt\",\"content\":\"%s\"}",
		       id, theirs);
	ctrl_post(g_main_ctrl, "/change", rule);
	gd_queue(&env, id, CL_REMOVE, 1, NULL, NULL, "", NULL, 0);
	gd_send(&env);
	(void)gd_round(&env);
	w = gd_look();
	CHECK(gd_count(w, "0AR", "docs") == 1U && gd_count(w, id, "t.txt") == 1U);
	gd_env_close(&env);

	free(base);
	printf("test_9_changed_there_first: PASS\n");
}

/*
 * Test 10: what the service refuses waits with a word, and goes when the
 * reason goes.
 */
static void
test_10_refused(void)
{
	struct gd_env env;
	struct gd_world *w;
	struct cl_seen seen;
	uint8_t *bytes;
	char word[64];
	char version[80];
	char object[128];
	unsigned which;

	bytes = gd_bytes(50U, 5000U);
	for (which = 0U; which < 3U; which++) {
		char sub[16];

		(void)snprintf(sub, sizeof(sub), "w10_%u", which);
		gd_fresh(&env, sub);
		ctrl_post(g_main_ctrl, "/change",
			  "{\"op\":\"put_file\",\"id\":\"THEIRS\",\"parent\":\"0AR\",\"name\":\"t.txt\",\"content\":\"abc\","
			  "\"capabilities\":{\"canEdit\":false,\"canTrash\":false,\"canRename\":false}}");
		CHECK(gd_round(&env) == 1);
		seen = gd_seen(&env, "0AR", "t.txt");
		(void)snprintf(object, sizeof(object), "%s", seen.object);
		(void)snprintf(version, sizeof(version), "%s", seen.version);
		if (which == 0U)
			gd_modify(&env, object, version, "0AR", "t.txt", bytes, 5000U);
		else if (which == 1U)
			gd_queue(&env, object, CL_MOVE, 0, "0AR", "u.txt", "", NULL, 0);
		else
			gd_queue(&env, object, CL_REMOVE, 0, NULL, NULL, version, NULL, 0);
		gd_send(&env);
		CHECK(gd_left(&env, word) == 1U);
		if (strcmp(word, "read_only") != 0)
			fprintf(stderr, "case %u: word %s\n", which, word);
		CHECK(strcmp(word, "read_only") == 0);
		w = gd_look();
		CHECK(gd_count(w, "0AR", "t.txt") == 1U && w->count == 1U);
		gd_env_close(&env);
	}

	/* No room: the change waits and arrives when there is room. */
	gd_fresh(&env, "w10q");
	ctrl_post(g_main_ctrl, "/change", "{\"op\":\"set_quota\",\"limit\":100,\"usage\":0}");
	gd_create(&env, "new-a", "0AR", "a.txt", bytes, 5000U);
	gd_send(&env);
	CHECK(gd_left(&env, NULL) == 1U);
	CHECK(gd_look()->count == 0U);
	ctrl_post(g_main_ctrl, "/change", "{\"op\":\"set_quota\",\"limit\":null,\"usage\":0}");
	gd_env_close(&env);
	gd_env_open(&env, "w10q", g_main_port, 0);
	{
		char sha[65];
		struct ol_outcome none;
		unsigned turn;

		memset(&none, 0, sizeof(none));
		for (turn = 0U; turn < 20U && gd_left(&env, NULL) != 0U; turn++) {
			fake_mono_advance(3600000LL);
			(void)pthread_mutex_lock(&g_clock_lock);
			g_fake_wall += 3600;
			(void)pthread_mutex_unlock(&g_clock_lock);
			gd_send(&env);
		}
		CHECK(gd_left(&env, NULL) == 0U);
		gd_sha(bytes, 5000U, sha);
		CHECK(strcmp(gd_one(gd_look(), "0AR", "a.txt")->sha, sha) == 0);
	}
	gd_env_close(&env);
	free(bytes);
	printf("test_10_refused: PASS\n");
}

/*
 * Test 11: two machines make a folder of the same name; it becomes one folder
 * holding both machines' files.
 */
static void
test_11_same_folder_two_machines(void)
{
	struct gd_env a;
	struct gd_env b;
	struct gd_world *w;
	uint8_t *bytes;
	char id[128];

	bytes = gd_bytes(60U, 500U);
	gd_fresh(&a, "w11a");
	gd_env_open(&b, "w11b", g_main_port, 0);
	CHECK(gd_round(&b) == 1);

	gd_queue(&a, "new-d1", CL_MAKE, 1, "0AR", "shared", NULL, "", 0);
	gd_create(&a, "new-a", "new-d1", "from-a.txt", bytes, 500U);
	gd_queue(&b, "new-d2", CL_MAKE, 1, "0AR", "shared", NULL, "", 0);
	gd_create(&b, "new-b", "new-d2", "from-b.txt", bytes, 400U);
	gd_send(&a);
	gd_send(&b);
	gd_drain(&a);
	gd_drain(&b);

	w = gd_look();
	(void)snprintf(id, sizeof(id), "%s", gd_one(w, "0AR", "shared")->id);
	CHECK(gd_count(w, id, "from-a.txt") == 1U && gd_count(w, id, "from-b.txt") == 1U);
	CHECK(gd_live(w) == 3U);
	gd_env_close(&a);
	gd_env_close(&b);
	free(bytes);
	printf("test_11_same_folder_two_machines: PASS\n");
}

/*
 * Test 12: two machines work at random on one service: create, save, rename,
 * move, remove, trash a folder, restart, send with requests or answers lost,
 * while files also change at the service.  Afterwards both trees show the
 * service's tree, and every content a machine saved is at the service (a
 * live file, a trashed one or a revision), unless the same machine replaced
 * or removed it before it was sent.
 */

#define TWO_SEEDS	200U
#define TWO_STEPS	30U
#define TWO_BYTES	200U
#define TWO_CONTENTS	200U
#define TWO_VIEW	96U
#define TWO_LASTS	128U

/* What a machine last saved under an object. */
struct two_last {
	char object[128];
	int content;
};

struct two_machine {
	struct gd_env env;
	char sub[32];
	struct two_last last[TWO_LASTS];
	size_t last_count;
};

struct two_seen {
	char object[128];
	char parent[128];
	char name[256];
	char version[80];
	unsigned kind;
	unsigned waiting;
};

struct two_world {
	struct two_machine machine[2];
	uint8_t bytes[TWO_CONTENTS][TWO_BYTES];
	int excused[TWO_CONTENTS];
	size_t contents;
	uint64_t random;
	unsigned seed;
	unsigned step;
	unsigned serial;
	int quiet_service;	/* 1: nothing changes at the service and nothing is lost */
	int writers;		/* 1: only machine 0 changes anything */
};

struct two_totals {
	size_t contents;
	size_t excused;
	size_t copies;
	size_t doubled;
	size_t lost_requests;
};

static struct two_world *g_two;

static unsigned
two_random(struct two_world *w, unsigned limit)
{
	w->random ^= w->random << 13;
	w->random ^= w->random >> 7;
	w->random ^= w->random << 17;
	return (unsigned)((w->random >> 11) % limit);
}

static void
two_fail(const struct two_world *w, const char *what)
{
	fprintf(stderr, "two_machines: seed %u step %u writers %d: %s\n", w->seed, w->step, w->writers, what);
	exit(1);
}

/* Follows an object that became another. */
static void
two_moved(void *context, const char *from, const char *to)
{
	struct two_machine *m;
	size_t i;
	size_t at;

	if (g_two == NULL)
		return;
	m = context == (void *)&g_two->machine[0].env ? &g_two->machine[0] : &g_two->machine[1];
	for (i = 0U; i < m->last_count; i++) {
		if (strcmp(m->last[i].object, from) != 0)
			continue;
		for (at = 0U; at < m->last_count; at++) {
			if (at != i && strcmp(m->last[at].object, to) == 0)
				m->last[at].object[0] = '\0';
		}
		(void)snprintf(m->last[i].object, sizeof(m->last[i].object), "%s", to);
	}
}

static struct two_last *
two_last_of(struct two_machine *m, const char *object, int add)
{
	size_t i;

	for (i = 0U; i < m->last_count; i++) {
		if (strcmp(m->last[i].object, object) == 0)
			return &m->last[i];
	}
	if (add == 0)
		return NULL;
	CHECK(m->last_count < TWO_LASTS);
	(void)snprintf(m->last[m->last_count].object, sizeof(m->last[0].object), "%s", object);
	m->last[m->last_count].content = -1;
	return &m->last[m->last_count++];
}

/* The user of m replaced or removed object: bytes never sent are let go. */
static void
two_supersede(struct two_world *w, struct two_machine *m, const char *object)
{
	struct two_last *last;

	last = two_last_of(m, object, 0);
	if (last == NULL || last->content < 0)
		return;
	if (gd_has_bytes(gd_look(), w->bytes[last->content], TWO_BYTES) == 0)
		w->excused[last->content] = 1;
	last->content = -1;
}

static int
two_new_content(struct two_world *w)
{
	uint64_t mix;
	size_t i;
	uint8_t *bytes;

	CHECK(w->contents < TWO_CONTENTS);
	bytes = w->bytes[w->contents];
	mix = ((uint64_t)w->seed << 32) ^ (uint64_t)(w->contents + 1U) * 0x9e3779b97f4a7c15ULL;
	for (i = 0U; i < TWO_BYTES; i++) {
		mix ^= mix << 13;
		mix ^= mix >> 7;
		mix ^= mix << 17;
		bytes[i] = (uint8_t)(mix >> 24);
	}
	w->excused[w->contents] = 0;
	return (int)w->contents++;
}

static size_t
two_view(struct two_machine *m, struct two_seen *view)
{
	struct cl_seen seen;
	const char *folder;
	size_t count;
	size_t next;
	size_t at;

	cl_account_lock(m->env.acct);
	count = 0U;
	next = 0U;
	folder = "0AR";
	for (;;) {
		at = 0U;
		while (cl_tree_each(m->env.acct->tree, folder, &at, &seen) == 0) {
			CHECK(count < TWO_VIEW);
			(void)snprintf(view[count].object, sizeof(view[0].object), "%s", seen.object);
			(void)snprintf(view[count].parent, sizeof(view[0].parent), "%s", folder);
			(void)snprintf(view[count].name, sizeof(view[0].name), "%s", seen.name);
			(void)snprintf(view[count].version, sizeof(view[0].version), "%s",
				       seen.version != NULL ? seen.version : "");
			view[count].kind = seen.kind;
			view[count].waiting = seen.waiting;
			count++;
		}
		while (next < count && view[next].kind != (unsigned)CL_FOLDER)
			next++;
		if (next >= count)
			break;
		folder = view[next].object;
		next++;
	}
	cl_account_unlock(m->env.acct);
	return count;
}

static int
two_pick(struct two_world *w, const struct two_seen *view, size_t count, int kind)
{
	int found[TWO_VIEW];
	size_t total;
	size_t i;

	total = 0U;
	for (i = 0U; i < count; i++) {
		if (kind < 0 || view[i].kind == (unsigned)kind)
			found[total++] = (int)i;
	}
	if (total == 0U)
		return -1;
	return found[two_random(w, (unsigned)total)];
}

static int
two_name_used(const struct two_seen *view, size_t count, const char *folder, const char *name)
{
	size_t i;

	for (i = 0U; i < count; i++) {
		if (strcmp(view[i].parent, folder) == 0 && strcmp(view[i].name, name) == 0)
			return 1;
	}
	return 0;
}

static int
two_under(const struct two_seen *view, size_t count, const char *entry, const char *folder)
{
	char at[128];
	size_t i;
	unsigned depth;

	(void)snprintf(at, sizeof(at), "%s", entry);
	for (depth = 0U; depth < 32U; depth++) {
		if (strcmp(at, folder) == 0)
			return 1;
		for (i = 0U; i < count; i++) {
			if (strcmp(view[i].object, at) == 0)
				break;
		}
		if (i == count)
			return 0;
		(void)snprintf(at, sizeof(at), "%s", view[i].parent);
	}
	return 0;
}

/* Removes a thing that may not be at the service yet. */
static void
two_give_up_make(struct two_machine *m, const struct two_seen *entry)
{
	struct ol_change make;
	uint64_t after;
	int done;

	done = 0;
	after = 0ULL;
	for (;;) {
		memset(&make, 0, sizeof(make));
		if (ol_queue_next(m->env.queue, NULL, after, &make) != 0)
			break;
		after = make.seq;
		if (make.op == CL_MAKE && make.object != NULL && strcmp(make.object, entry->object) == 0) {
			if ((make.tried == 0 || make.unsure == 0) && ol_queue_discard(m->env.queue, make.seq) == 0)
				done = 1;
			ol_change_clear(&make);
			break;
		}
		ol_change_clear(&make);
	}
	if (done == 0)
		gd_queue(&m->env, entry->object, CL_REMOVE, entry->kind == (unsigned)CL_FOLDER, NULL, NULL,
			 entry->version, NULL, entry->kind == (unsigned)CL_FOLDER);
	cl_account_lock(m->env.acct);
	cl_account_unlock(m->env.acct);
}

/* One change the machine's user makes. */
static void
two_user(struct two_world *w, int which)
{
	static const char *const names[5] = { "a.txt", "b.txt", "c.txt", "d", "e" };
	struct two_machine *m;
	struct two_seen view[TWO_VIEW];
	struct two_last *last;
	const char *name;
	const char *folder;
	char object[64];
	size_t count;
	size_t i;
	unsigned what;
	int content;
	int pick;

	m = &w->machine[which];
	count = two_view(m, view);
	name = names[two_random(w, 5U)];
	pick = two_pick(w, view, count, CL_FOLDER);
	folder = (pick >= 0 && two_random(w, 2U) != 0U) ? view[pick].object : "0AR";
	what = two_random(w, 18U);

	if (what < 4U) {
		if (count >= TWO_VIEW / 3U || two_name_used(view, count, folder, name) != 0)
			return;
		(void)snprintf(object, sizeof(object), "new-%u-%u-%u", w->seed, (unsigned)which, ++w->serial);
		content = two_new_content(w);
		last = two_last_of(m, object, 1);
		last->content = content;
		gd_create(&m->env, object, folder, name, w->bytes[content], TWO_BYTES);
	} else if (what < 6U) {
		if (count >= TWO_VIEW / 3U || two_name_used(view, count, folder, name) != 0)
			return;
		(void)snprintf(object, sizeof(object), "new-d%u-%u-%u", w->seed, (unsigned)which, ++w->serial);
		gd_queue(&m->env, object, CL_MAKE, 1, folder, name, NULL, "", 0);
	} else if (what < 11U) {
		pick = two_pick(w, view, count, CL_FILE);
		if (pick < 0)
			return;
		two_supersede(w, m, view[pick].object);
		content = two_new_content(w);
		last = two_last_of(m, view[pick].object, 1);
		last->content = content;
		gd_modify(&m->env, view[pick].object, view[pick].version, view[pick].parent, view[pick].name,
			  w->bytes[content], TWO_BYTES);
	} else if (what < 13U) {
		pick = two_pick(w, view, count, CL_FILE);
		if (pick < 0)
			return;
		two_supersede(w, m, view[pick].object);
		if (strncmp(view[pick].object, "new-", 4U) == 0)
			two_give_up_make(m, &view[pick]);
		else
			gd_queue(&m->env, view[pick].object, CL_REMOVE, 0, NULL, NULL, view[pick].version, NULL, 0);
	} else if (what == 13U) {
		/* A folder into the trash with all in it, only when nothing in it waits. */
		pick = two_pick(w, view, count, CL_FOLDER);
		if (pick < 0 || view[pick].waiting != 0U || strncmp(view[pick].object, "new-", 4U) == 0)
			return;
		for (i = 0U; i < count; i++) {
			if (view[i].waiting != 0U && two_under(view, count, view[i].object, view[pick].object) != 0)
				return;
		}
		gd_queue(&m->env, view[pick].object, CL_REMOVE, 1, NULL, NULL, "", NULL, 1);
	} else if (what < 16U) {
		pick = two_pick(w, view, count, -1);
		if (pick < 0 || two_name_used(view, count, view[pick].parent, name) != 0)
			return;
		gd_queue(&m->env, view[pick].object, CL_MOVE, view[pick].kind == (unsigned)CL_FOLDER,
			 view[pick].parent, name, "", NULL, 0);
	} else {
		pick = two_pick(w, view, count, -1);
		if (pick < 0 || strcmp(view[pick].parent, folder) == 0 ||
		    two_under(view, count, folder, view[pick].object) != 0 ||
		    two_name_used(view, count, folder, view[pick].name) != 0)
			return;
		gd_queue(&m->env, view[pick].object, CL_MOVE, view[pick].kind == (unsigned)CL_FOLDER,
			 folder, view[pick].name, "", NULL, 0);
	}
}

/* Another user edits or trashes a file at the service, or takes one out of the trash. */
static void
two_elsewhere(struct two_world *w)
{
	struct gd_world *look;
	char change[512];
	size_t start;
	size_t i;
	unsigned what;

	look = gd_look();
	if (look->count == 0U)
		return;
	what = two_random(w, 4U);
	start = two_random(w, (unsigned)look->count);
	for (i = 0U; i < look->count; i++) {
		const struct gd_item *it;

		it = &look->item[(start + i) % look->count];
		if (what < 2U && it->live != 0 && it->folder == 0) {
			(void)snprintf(change, sizeof(change),
				       "{\"op\":\"update_file\",\"id\":\"%s\",\"content\":\"theirs %u %u\"}",
				       it->id, w->seed, ++w->serial);
		} else if (what == 2U && it->live != 0) {
			(void)snprintf(change, sizeof(change), "{\"op\":\"trash\",\"id\":\"%s\"}", it->id);
		} else if (what == 3U && it->live == 0) {
			(void)snprintf(change, sizeof(change), "{\"op\":\"untrash\",\"id\":\"%s\"}", it->id);
		} else {
			continue;
		}
		ctrl_post(g_main_ctrl, "/change", change);
		return;
	}
}

/* Sends with a request or an answer lost now and then. */
static void
two_send(struct two_world *w, struct two_machine *m, struct two_totals *totals)
{
	unsigned draw;

	draw = w->quiet_service != 0 ? 100U : two_random(w, 100U);
	if (draw < 30U) {
		gd_fault("POST|PATCH|PUT", ".*", 1U + two_random(w, 3U), 1U,
			 draw < 20U ? "\"cut_after\":true" : "\"cut_before\":true");
		totals->lost_requests++;
	}
	gd_send(&m->env);
	if (draw < 30U)
		gd_calm();
}

/* The user moves a change out of a folder that is gone to the top. */
static void
two_answer_gone(struct two_world *w, struct two_machine *m)
{
	struct ol_change change;
	uint64_t after;
	char object[128];
	char name[64];
	int folder;

	after = 0ULL;
	for (;;) {
		memset(&change, 0, sizeof(change));
		if (ol_queue_next(m->env.queue, NULL, after, &change) != 0)
			break;
		after = change.seq;
		if (change.state != OL_CHANGE_BLOCKED || strcmp(change.error, "gone") != 0) {
			ol_change_clear(&change);
			continue;
		}
		if (cl_account_decode_item_key(change.object, object, sizeof(object)) != 0)
			(void)snprintf(object, sizeof(object), "%s", change.object);
		folder = change.op == CL_MAKE && strncmp(change.object, "new-d", 5U) == 0 ? 1 : 0;
		(void)snprintf(name, sizeof(name), "kept-%u", ++w->serial);
		ol_change_clear(&change);
		gd_queue(&m->env, object, CL_MOVE, folder, "0AR", name, "", NULL, 0);
	}
}

/* Makes the blocked changes the queue retries by itself due now. */
static void
two_retry_blocked(struct two_machine *m)
{
	char cursor[OL_DB_KEY_MAX + 1U];
	struct ol_batch *batch;
	int has_cursor;
	int dirty;

	ol_queue_lock(m->env.queue);
	batch = NULL;
	CHECK(ol_batch_new(&batch) == 0);
	dirty = 0;
	has_cursor = 0;
	for (;;) {
		char key[OL_DB_KEY_MAX + 1U];
		struct ol_change ch;
		int unread;

		if (ol_db_next(m->env.db, "q/", has_cursor != 0 ? cursor : NULL, key, sizeof(key)) != 0)
			break;
		(void)snprintf(cursor, sizeof(cursor), "%s", key);
		has_cursor = 1;
		memset(&ch, 0, sizeof(ch));
		unread = 0;
		if (ol_queue_db_read_change(m->env.db, key, &ch, &unread) == 0 && unread == 0 &&
		    ch.state == OL_CHANGE_BLOCKED && ch.next_time > 0) {
			ch.next_time = 1;
			CHECK(ol_queue_db_put_change(batch, &ch) == 0);
			dirty = 1;
		}
		ol_change_clear(&ch);
	}
	if (dirty != 0) {
		CHECK(ol_db_commit(m->env.db, batch) == 0);
		ol_queue_note_db_commit_locked(m->env.queue);
	}
	ol_batch_free(batch);
	ol_queue_unlock(m->env.queue);
}

/* Lets both machines finish on a service that answers. */
static void
two_settle(struct two_world *w)
{
	unsigned round;
	unsigned quiet;
	int k;

	gd_calm();
	quiet = 0U;
	for (round = 0U; round < 60U && quiet < 2U; round++) {
		for (k = 0; k < 2; k++) {
			two_retry_blocked(&w->machine[k]);
			fake_mono_advance(600000LL);
			(void)pthread_mutex_lock(&g_clock_lock);
			g_fake_wall += 600;
			(void)pthread_mutex_unlock(&g_clock_lock);
			gd_send(&w->machine[k].env);
			(void)gd_round(&w->machine[k].env);
		}
		if (gd_left(&w->machine[0].env, NULL) + gd_left(&w->machine[1].env, NULL) == 0U) {
			quiet++;
			continue;
		}
		quiet = 0U;
		if (round % 4U == 3U) {
			for (k = 0; k < 2; k++)
				two_answer_gone(w, &w->machine[k]);
		}
	}
	if (quiet < 2U) {
		for (k = 0; k < 2; k++) {
			struct ol_change change;
			uint64_t after;

			after = 0ULL;
			while (memset(&change, 0, sizeof(change)),
			       ol_queue_next(w->machine[k].env.queue, NULL, after, &change) == 0) {
				after = change.seq;
				fprintf(stderr, "machine %d: seq %llu object %s op %u state %d error %s\n",
					k, (unsigned long long)change.seq, change.object, change.op,
					change.state, change.error);
				ol_change_clear(&change);
			}
		}
		two_fail(w, "changes still wait or are stuck after settling");
	}
}

/* The trees are the service's, nothing is lost and nothing was made twice. */
static void
two_check(struct two_world *w, struct two_totals *totals)
{
	struct two_seen view[TWO_VIEW];
	struct gd_world *look;
	size_t count;
	size_t i;
	size_t j;
	size_t copies;
	size_t doubled;
	int k;

	for (k = 0; k < 2; k++) {
		if (gd_round(&w->machine[k].env) == 0)
			two_fail(w, "a machine cannot read the service's changes after settling");
		count = two_view(&w->machine[k], view);
		look = gd_look();
		for (i = 0U; i < look->count; i++) {
			const struct gd_item *it;
			char version[80];

			it = &look->item[i];
			if (it->live == 0)
				continue;
			for (j = 0U; j < count; j++) {
				if (strcmp(view[j].object, it->id) == 0)
					break;
			}
			(void)snprintf(version, sizeof(version), "s:%s", it->sha);
			if (j == count || strcmp(view[j].parent, it->parent) != 0 ||
			    view[j].kind != (it->folder != 0 ? (unsigned)CL_FOLDER : (unsigned)CL_FILE) ||
			    (it->folder == 0 && strcmp(view[j].version, version) != 0)) {
				fprintf(stderr, "machine %d and %s %s differ\n", k, it->id, it->name);
				two_fail(w, "a tree shows the service otherwise than it is");
			}
		}
		if (gd_live(look) != count)
			two_fail(w, "a tree shows a thing the service does not have");
	}

	look = gd_look();
	for (i = 0U; i < w->contents; i++) {
		if (w->excused[i] == 0 && gd_has_bytes(look, w->bytes[i], TWO_BYTES) == 0) {
			fprintf(stderr, "content %zu is nowhere\n", i);
			two_fail(w, "a saved content is lost");
		}
		if (w->excused[i] != 0)
			totals->excused++;
	}
	if (look->deletes != 0 || look->auth_on_upload != 0)
		two_fail(w, "a permanent delete or a credential sent to a session URL");

	copies = gd_copies(look);
	doubled = 0U;
	for (i = 0U; i < look->count; i++) {
		if (look->item[i].live == 0 || look->item[i].folder != 0)
			continue;
		for (j = 0U; j < i; j++) {
			if (look->item[j].live != 0 && look->item[j].folder == 0 &&
			    strcmp(look->item[j].sha, look->item[i].sha) == 0) {
				doubled++;
				break;
			}
		}
	}
	if (doubled != 0U)
		two_fail(w, "the same content in two files");
	if (w->writers == 1 && w->quiet_service != 0 && copies != 0U)
		two_fail(w, "a conflict copy where only one machine changed anything");
	totals->contents += w->contents;
	totals->copies += copies;
	totals->doubled += doubled;
}

static void
two_run(unsigned seed, struct two_totals *totals)
{
	struct two_world *w;
	int k;

	w = calloc(1U, sizeof(*w));
	CHECK(w != NULL);
	w->seed = seed;
	w->random = 0x2545f4914f6cdd1dULL * (uint64_t)(seed + 1U);
	w->writers = seed % 4U < 2U ? 2 : 1;
	w->quiet_service = seed % 8U >= 6U ? 1 : 0;
	g_two = w;
	for (k = 0; k < 2; k++)
		(void)snprintf(w->machine[k].sub, sizeof(w->machine[k].sub), "two_%u_%d", seed, k);
	gd_fresh(&w->machine[0].env, w->machine[0].sub);
	gd_env_open(&w->machine[1].env, w->machine[1].sub, g_main_port, 0);
	CHECK(gd_round(&w->machine[1].env) == 1);

	for (w->step = 0U; w->step < TWO_STEPS; w->step++) {
		unsigned what;

		k = two_random(w, 2U) == 0U ? 0 : 1;
		what = two_random(w, 100U);
		if (what < 55U) {
			two_user(w, w->writers == 1 ? 0 : k);
		} else if (what < 75U) {
			two_send(w, &w->machine[k], totals);
		} else if (what < 90U) {
			(void)gd_round(&w->machine[k].env);
		} else if (what < 97U) {
			if (w->quiet_service == 0)
				two_elsewhere(w);
		} else {
			gd_env_close(&w->machine[k].env);
			gd_env_open(&w->machine[k].env, w->machine[k].sub, g_main_port, 0);
		}
	}
	two_settle(w);
	two_check(w, totals);
	gd_env_close(&w->machine[0].env);
	gd_env_close(&w->machine[1].env);
	g_two = NULL;
	free(w);
}

static void
test_12_two_machines(void)
{
	struct two_totals totals;
	const char *first_text;
	const char *count_text;
	unsigned first;
	unsigned count;
	unsigned seed;

	/* A range of seeds can be run alone to look at one. */
	first_text = getenv("CLOUD_GDRIVE_SEED");
	count_text = getenv("CLOUD_GDRIVE_SEEDS");
	first = first_text != NULL ? (unsigned)atoi(first_text) : 0U;
	count = count_text != NULL ? (unsigned)atoi(count_text) : TWO_SEEDS;

	memset(&totals, 0, sizeof(totals));
	g_moved_hook = two_moved;
	for (seed = first; seed < first + count; seed++)
		two_run(seed, &totals);
	g_moved_hook = NULL;
	printf("test_12_two_machines: %u seeds, %zu contents, %zu let go unsent, %zu conflict copies, %zu lost requests or answers\n",
	       count, totals.contents, totals.excused, totals.copies, totals.lost_requests);
	printf("test_12_two_machines: PASS\n");
}

/*
 * Test 13: one machine renames a file onto a name another machine gave a file
 * it has not heard of yet.  The service keeps both under that name, and each
 * machine shows both, under two different names.
 */
static void
test_13_same_name_after_rename(void)
{
	struct gd_env a;
	struct gd_env b;
	struct gd_env *each[2];
	struct gd_world *w;
	struct cl_seen seen;
	uint8_t *first;
	uint8_t *second;
	char first_sha[65];
	char second_sha[65];
	char object[128];
	unsigned which;

	first = gd_bytes(70U, 700U);
	second = gd_bytes(71U, 900U);
	gd_fresh(&a, "w13a");
	gd_env_open(&b, "w13b", g_main_port, 0);
	CHECK(gd_round(&b) == 1);

	gd_create(&a, "new-a", "0AR", "a.txt", first, 700U);
	gd_drain(&a);
	gd_create(&b, "new-b", "0AR", "y.txt", second, 900U);
	gd_drain(&b);

	/* The first machine still sees only its own file. */
	check_tree_missing(&a, "0AR", "y.txt");
	seen = gd_seen(&a, "0AR", "a.txt");
	(void)snprintf(object, sizeof(object), "%s", seen.object);
	gd_queue(&a, object, CL_MOVE, 0, "0AR", "y.txt", "", NULL, 0);
	gd_drain(&a);
	CHECK(gd_round(&b) == 1);

	w = gd_look();
	CHECK(gd_count(w, "0AR", "y.txt") == 2U && gd_live(w) == 2U);

	gd_sha(first, 700U, first_sha);
	gd_sha(second, 900U, second_sha);
	each[0] = &a;
	each[1] = &b;
	for (which = 0U; which < 2U; which++) {
		struct cl_seen entry;
		char names[2][256];
		size_t at;
		size_t count;
		unsigned firsts;
		unsigned seconds;

		count = 0U;
		firsts = 0U;
		seconds = 0U;
		at = 0U;
		cl_account_lock(each[which]->acct);
		while (cl_tree_each(each[which]->acct->tree, "0AR", &at, &entry) == 0) {
			CHECK(count < 2U);
			(void)snprintf(names[count], sizeof(names[0]), "%s", entry.name);
			CHECK(entry.version != NULL);
			if (strcmp(entry.version + 2, first_sha) == 0)
				firsts++;
			if (strcmp(entry.version + 2, second_sha) == 0)
				seconds++;
			count++;
		}
		cl_account_unlock(each[which]->acct);
		CHECK(count == 2U && firsts == 1U && seconds == 1U);
		CHECK(strcmp(names[0], names[1]) != 0);
		CHECK(strcmp(names[0], "y.txt") == 0 || strcmp(names[1], "y.txt") == 0);
		CHECK(strncmp(names[0], "y", 1U) == 0 && strncmp(names[1], "y", 1U) == 0);
	}

	gd_env_close(&a);
	gd_env_close(&b);
	free(first);
	free(second);
	printf("test_13_same_name_after_rename: PASS\n");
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
	memset(&line, 0, sizeof(line));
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
		g_account_clock = 1;
		test_6_writes_reach_the_service();
		test_7_answers_lost();
		test_8_resume_and_restart();
		test_9_changed_there_first();
		test_10_refused();
		test_11_same_folder_two_machines();
		test_12_two_machines();
		test_13_same_name_after_rename();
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
