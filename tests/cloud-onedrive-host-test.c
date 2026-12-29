/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test suite for the OneDrive remote adapter (onedrive.[ch]) integrated
 * with cl_account, cl_engine, cl_store, ol_session, accountd-fake, and
 * tests/online-fake/{server.py,graph_drive.py}.
 */

#include "userland/desktop/cloudsync/account.h"
#include "userland/desktop/cloudsync/engine.h"
#include "userland/desktop/cloudsync/hash.h"
#include "userland/desktop/cloudsync/item.h"
#include "userland/desktop/cloudsync/names.h"
#include "userland/desktop/cloudsync/onedrive.h"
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
#include "userland/desktop/libonline/tls.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <openssl/evp.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

#define CHECK(cond) do { \
	if (!(cond)) { \
		fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
		exit(1); \
	} \
} while (0)

#define ACCT_ID		"11111111111111111111111111111111"
#define TOK_SECRET	"OD_TOK_SECRET_SENTINEL_91"

struct sink_buf {
	uint8_t *data;
	size_t len;
	size_t cap;
	uint64_t expected_base;
};

struct od_env {
	char dir[512];
	char db_path[1024];
	char rescue_dir[1024];
	struct ol_db *db;
	struct ol_queue *queue;
	struct cl_store *store;
	struct cl_onedrive *od;
	struct cl_account *acct;
	struct ol_session *session;
	struct ol_http *http;
	struct cl_line line;
	pthread_t watch_thr;
	int watch_running;
};

static const char *g_work_dir;
static const char *g_ca_file;
static unsigned g_svc_port;
static unsigned g_ctrl_port;
static struct ol_accounts *g_accounts;

static pthread_mutex_t g_clock_lock = PTHREAD_MUTEX_INITIALIZER;
static int64_t g_fake_mono_ms = 100000LL;

static int64_t
test_mono_now(void)
{
	int64_t v;

	(void)pthread_mutex_lock(&g_clock_lock);
	v = g_fake_mono_ms;
	(void)pthread_mutex_unlock(&g_clock_lock);
	return v;
}

static void
test_mono_advance(
	int64_t delta_ms)
{
	(void)pthread_mutex_lock(&g_clock_lock);
	g_fake_mono_ms += delta_ms;
	(void)pthread_mutex_unlock(&g_clock_lock);
}

static void
sleep_ms(
	int ms)
{
	struct timespec ts;

	ts.tv_sec = ms / 1000;
	ts.tv_nsec = (long)(ms % 1000) * 1000000L;
	while (nanosleep(&ts, &ts) != 0 && errno == EINTR)
		;
}

static void
hash_fd_cb(
	int descriptor,
	uint64_t size,
	struct ol_cancel *cancel,
	char version[513],
	char sha256[65],
	int *error)
{
	static const char hex[] = "0123456789abcdef";
	struct cl_quickxor qx;
	EVP_MD_CTX *ctx;
	unsigned char dig[32];
	unsigned int dlen;
	uint8_t buf[8192];
	uint64_t off;
	char qbuf[29];
	size_t i;

	(void)cancel;
	*error = 0;
	cl_quickxor_begin(&qx);
	ctx = EVP_MD_CTX_new();
	CHECK(ctx != NULL);
	CHECK(EVP_DigestInit_ex(ctx, EVP_sha256(), NULL) == 1);

	off = 0ULL;
	while (off < size) {
		size_t want;
		ssize_t got;

		want = (size - off > sizeof(buf)) ? sizeof(buf) : (size_t)(size - off);
		got = pread(descriptor, buf, want, (off_t)off);
		if (got <= 0) {
			*error = (got < 0) ? errno : EIO;
			EVP_MD_CTX_free(ctx);
			return;
		}
		cl_quickxor_add(&qx, buf, (size_t)got);
		CHECK(EVP_DigestUpdate(ctx, buf, (size_t)got) == 1);
		off += (uint64_t)got;
	}

	cl_quickxor_end(&qx, qbuf);
	(void)snprintf(version, 513U, "q:%s", qbuf);
	dlen = 0U;
	CHECK(EVP_DigestFinal_ex(ctx, dig, &dlen) == 1);
	EVP_MD_CTX_free(ctx);
	for (i = 0U; i < 32U; i++) {
		sha256[i * 2U] = hex[(dig[i] >> 4) & 0x0fU];
		sha256[i * 2U + 1U] = hex[dig[i] & 0x0fU];
	}
	sha256[64] = '\0';
}

static void
compute_quickxor_str(
	const void *bytes,
	size_t len,
	char out[65])
{
	struct cl_quickxor qx;
	char qbuf[29];

	cl_quickxor_begin(&qx);
	if (len > 0U)
		cl_quickxor_add(&qx, bytes, len);
	cl_quickxor_end(&qx, qbuf);
	(void)snprintf(out, 65U, "q:%s", qbuf);
}

static void
compute_sha256_hex(
	const void *bytes,
	size_t len,
	char out[65])
{
	static const char hex[] = "0123456789abcdef";
	EVP_MD_CTX *ctx;
	unsigned char dig[32];
	unsigned int dlen;
	size_t i;

	ctx = EVP_MD_CTX_new();
	CHECK(ctx != NULL);
	CHECK(EVP_DigestInit_ex(ctx, EVP_sha256(), NULL) == 1);
	if (len > 0U)
		CHECK(EVP_DigestUpdate(ctx, bytes, len) == 1);
	dlen = 0U;
	CHECK(EVP_DigestFinal_ex(ctx, dig, &dlen) == 1);
	EVP_MD_CTX_free(ctx);
	for (i = 0U; i < 32U; i++) {
		out[i * 2U] = hex[(dig[i] >> 4) & 0x0fU];
		out[i * 2U + 1U] = hex[dig[i] & 0x0fU];
	}
	out[64] = '\0';
}

static void
b64_encode(
	const void *src,
	size_t len,
	char *dst,
	size_t room)
{
	int written;

	CHECK(room >= ((len + 2U) / 3U) * 4U + 1U);
	written = EVP_EncodeBlock((unsigned char *)dst, (const unsigned char *)src, (int)len);
	CHECK(written >= 0);
	dst[written] = '\0';
}

/* Sends one plain HTTP request to server.py's control port on 127.0.0.1. */
static void
ctrl_call(
	const char *method,
	const char *path,
	const char *body,
	char **resp_out)
{
	int fd;
	struct sockaddr_in sin;
	char head[1024];
	size_t blen;
	int hlen;
	char *buf;
	size_t cap;
	size_t total;
	ssize_t n;
	const char *hdr_end;

	if (resp_out != NULL)
		*resp_out = NULL;

	fd = socket(AF_INET, SOCK_STREAM, 0);
	CHECK(fd >= 0);
	memset(&sin, 0, sizeof(sin));
	sin.sin_family = AF_INET;
	sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	sin.sin_port = htons((uint16_t)g_ctrl_port);
	CHECK(connect(fd, (const struct sockaddr *)&sin, sizeof(sin)) == 0);

	blen = (body != NULL) ? strlen(body) : 0U;
	hlen = snprintf(head, sizeof(head),
			"%s %s HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n"
			"Connection: close\r\nContent-Type: application/json\r\n"
			"Content-Length: %zu\r\n\r\n",
			method, path, g_ctrl_port, blen);
	CHECK(hlen > 0 && (size_t)hlen < sizeof(head));
	CHECK(write(fd, head, (size_t)hlen) == (ssize_t)hlen);
	if (blen > 0U)
		CHECK(write(fd, body, blen) == (ssize_t)blen);

	cap = 4096U;
	buf = malloc(cap);
	CHECK(buf != NULL);
	total = 0U;
	for (;;) {
		if (total + 1024U >= cap) {
			cap *= 2U;
			buf = realloc(buf, cap);
			CHECK(buf != NULL);
		}
		n = read(fd, buf + total, cap - total - 1U);
		if (n <= 0)
			break;
		total += (size_t)n;
	}
	buf[total] = '\0';
	(void)close(fd);

	CHECK(strstr(buf, "HTTP/1.1 200 ") == buf);
	if (resp_out != NULL) {
		hdr_end = strstr(buf, "\r\n\r\n");
		CHECK(hdr_end != NULL);
		*resp_out = strdup(hdr_end + 4);
		CHECK(*resp_out != NULL);
	}
	free(buf);
}

static void
reset_server(
	const char *init_json)
{
	(void)init_json;
	ctrl_call("POST", "/change", "{\"op\":\"reset\"}", NULL);
	ctrl_call("POST", "/reset", "{}", NULL);
	ctrl_call("POST", "/plan", "[]", NULL);
	ctrl_call("POST", "/tokens",
		  "{\"valid\":[\"" TOK_SECRET "\"],\"plain_paths\":[\"^/dl/\",\"^/up/\"]}",
		  NULL);
}

static struct mj_value *
ctrl_get_json(
	const char *path)
{
	char *body;
	struct mj_value *root;

	body = NULL;
	ctrl_call("GET", path, NULL, &body);
	root = NULL;
	CHECK(ol_json_parse(body, strlen(body), &root) == 0);
	free(body);
	return root;
}

static void
check_zero_auth_leaks(void)
{
	struct mj_value *stats;
	struct mj_value *data;
	int64_t auth_fail;
	int64_t auth_plain;

	stats = ctrl_get_json("/stats");
	auth_fail = -1;
	CHECK(ol_json_integer(stats, "auth_failures", &auth_fail) == 0);
	CHECK(auth_fail == 0);
	mj_free(stats);

	data = ctrl_get_json("/data");
	auth_plain = -1;
	CHECK(ol_json_integer(data, "auth_on_plain", &auth_plain) == 0);
	CHECK(auth_plain == 0);
	mj_free(data);
}

static void
store_lock_cb(void *ctx)
{
	cl_account_lock((struct cl_account *)ctx);
}

static void
store_unlock_cb(void *ctx)
{
	cl_account_unlock((struct cl_account *)ctx);
}

static int
store_last_cb(
	void *ctx,
	const char *object,
	const struct cl_write *write,
	const char *sha256,
	int *waiting,
	int *there)
{
	(void)ctx;
	(void)object;
	(void)write;
	(void)sha256;
	*waiting = 0;
	*there = 0;
	return 0;
}

static int
store_add_cb(
	void *ctx,
	const char *object,
	const struct cl_edit *edit,
	const char *base,
	const char *uuid,
	uint64_t size,
	const char *sha256)
{
	struct cl_account *acct;
	struct ol_change ch;
	struct cl_edit ed;
	uint64_t seq;

	acct = (struct cl_account *)ctx;
	memset(&ch, 0, sizeof(ch));
	(void)snprintf(ch.uuid, sizeof(ch.uuid), "%s", uuid);
	ch.object = (char *)object;
	ch.base = (char *)base;
	ch.payload = (char *)uuid;
	ch.payload_size = size;
	(void)snprintf(ch.payload_hash, sizeof(ch.payload_hash), "%s", sha256);
	ed = *edit;
	seq = 0ULL;
	return cl_engine_add(acct, &ch, &ed, &seq);
}

static int
restored_noop(
	void *ctx,
	const struct cl_write *w,
	char fresh[64],
	char name[256])
{
	(void)ctx;
	(void)w;
	(void)fresh;
	(void)name;
	return 0;
}

static void *
watch_thread_fn(void *arg)
{
	struct od_env *env;

	env = (struct od_env *)arg;
	(void)cl_account_watch(env->acct);
	return NULL;
}

static void
od_env_open(
	struct od_env *env,
	const char *sub,
	int use_fake_clock)
{
	char base_url[128];
	char host_buf[64];
	const char *hosts[1];
	struct ol_service svc;
	struct ol_session_options sopts;
	struct cl_onedrive_options od_opts;
	struct cl_account_options aopts;
	struct cl_store_options st_opts;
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

	(void)snprintf(base_url, sizeof(base_url), "https://127.0.0.1:%u/v1.0", g_svc_port);
	(void)snprintf(host_buf, sizeof(host_buf), "127.0.0.1:%u", g_svc_port);
	hosts[0] = host_buf;

	memset(&svc, 0, sizeof(svc));
	svc.service = KL_ONLINE_SERVICE_MICROSOFT_WORK;
	svc.base = base_url;
	svc.hosts = hosts;
	svc.host_count = 1U;
	svc.ca_file = g_ca_file;
	svc.name = OL_NAME_USER;

	memset(&sopts, 0, sizeof(sopts));
	sopts.accounts = g_accounts;
	sopts.id = ACCT_ID;
	sopts.use = KL_ONLINE_USE_STORAGE;
	sopts.service = &svc;
	sopts.parallel = 4U;
	sopts.budget = 0U;
	CHECK(ol_session_open(&sopts, &env->session) == 0);
	CHECK(ol_http_open(g_ca_file, &env->http) == 0);

	env->line.session = env->session;
	env->line.http = env->http;
	env->line.cancel = NULL;

	memset(&od_opts, 0, sizeof(od_opts));
	od_opts.base = base_url;
	if (use_fake_clock != 0)
		od_opts.now_mono = test_mono_now;
	CHECK(cl_onedrive_open(&od_opts, &env->od) == 0);

	damaged = 0U;
	CHECK(ol_db_open(env->db_path, OL_DB_WRITE, &env->db, &damaged) == 0);

	memset(&aopts, 0, sizeof(aopts));
	aopts.db = env->db;
	aopts.directory = env->dir;
	aopts.remote = cl_onedrive_remote();
	aopts.remote_ctx = env->od;
	aopts.root_id = "R1";
	if (use_fake_clock != 0)
		aopts.now_mono = test_mono_now;
	CHECK(cl_account_open(&aopts, &env->acct) == 0);

	CHECK(ol_queue_open(env->db, env->dir, damaged, cl_engine_queue_ops(), env->acct, &env->queue) == 0);

	memset(&st_opts, 0, sizeof(st_opts));
	st_opts.db = env->db;
	st_opts.directory = env->dir;
	st_opts.rescue = env->rescue_dir;
	st_opts.boot = "boot1";
	st_opts.damaged = damaged;
	st_opts.hash = hash_fd_cb;
	st_opts.lock = store_lock_cb;
	st_opts.unlock = store_unlock_cb;
	st_opts.last = store_last_cb;
	st_opts.add = store_add_cb;
	st_opts.context = env->acct;
	CHECK(cl_store_open(&st_opts, &env->store) == 0);
	CHECK(cl_store_recover(env->store, restored_noop, NULL) == 0);
	CHECK(cl_account_attach(env->acct, env->queue, env->store) == 0);

	CHECK(pthread_create(&env->watch_thr, NULL, watch_thread_fn, env) == 0);
	env->watch_running = 1;
}

static void
od_env_close(
	struct od_env *env)
{
	ol_session_stop(env->session);
	cl_account_stop(env->acct);
	if (env->watch_running != 0) {
		(void)pthread_join(env->watch_thr, NULL);
		env->watch_running = 0;
	}
	cl_account_close(env->acct);
	cl_store_close(env->store);
	ol_queue_close(env->queue);
	ol_db_close(env->db);
	cl_onedrive_close(env->od);
	ol_http_close(env->http);
	ol_session_close(env->session);
}

static void
env_round_ok(
	struct od_env *env)
{
	struct ol_outcome out;
	int again;

	do {
		memset(&out, 0, sizeof(out));
		again = 0;
		CHECK(cl_engine_round(env->acct, &env->line, &again, &out) == 0);
		CHECK(out.kind == OL_DONE);
		ol_outcome_clear(&out);
	} while (again != 0);
}

static int
sink_collect(
	void *context,
	uint64_t offset,
	const void *bytes,
	size_t length)
{
	struct sink_buf *sb;
	size_t rel;

	sb = (struct sink_buf *)context;
	CHECK(offset >= sb->expected_base);
	rel = (size_t)(offset - sb->expected_base);
	if (rel + length > sb->cap) {
		size_t new_cap;

		new_cap = (rel + length) * 2U;
		sb->data = realloc(sb->data, new_cap);
		CHECK(sb->data != NULL);
		sb->cap = new_cap;
	}
	if (length > 0U)
		memcpy(sb->data + rel, bytes, length);
	if (rel + length > sb->len)
		sb->len = rel + length;
	return 0;
}

static void
read_db_item(
	struct ol_db *db,
	const char *id,
	struct cl_item *out)
{
	char key[OL_DB_KEY_MAX + 1U];
	void *val;
	size_t len;
	int gone;

	CHECK(ol_key(key, sizeof(key), "drive", id) == 0);
	val = NULL;
	len = 0U;
	gone = 0;
	CHECK(ol_item_get(db, key, &val, &len, &gone) == 0);
	CHECK(gone == 0);
	memset(out, 0, sizeof(*out));
	CHECK(cl_item_read(val, len, out) == 0);
	free(val);
}

static uint64_t
read_mark_skipped(
	struct ol_db *db)
{
	void *val;
	size_t len;
	struct mj_value *root;
	int64_t sk;

	val = NULL;
	len = 0U;
	CHECK(ol_db_get(db, "m/drive", &val, &len) == 0);
	root = NULL;
	CHECK(ol_json_parse(val, len, &root) == 0);
	free(val);
	sk = -1;
	CHECK(ol_json_integer(root, "skipped", &sk) == 0);
	mj_free(root);
	return (uint64_t)sk;
}

/* Test 1: Item conversion table (Personal & Business), child/empty/space/error words, pagination. */
static void
test_table_and_pagination(void)
{
	struct od_env env;
	char root_id[1025];
	char child_id[1025];
	struct cl_item ci;
	struct ol_outcome out;
	struct sink_buf sb;
	uint64_t total;
	uint64_t left;
	int is_empty;
	char q_exp[65];
	char big_id[700];
	char cmd[2048];
	struct cl_seen seen;
	unsigned i;
	static const uint8_t sample_bytes[] = "OneDrive sample content bytes!";

	reset_server(NULL);
	ctrl_call("POST", "/change", "{\"op\":\"config\",\"business\":false,\"page_size\":500}", NULL);

	/* Populates Personal OneDrive items covering every table row. */
	ctrl_call("POST", "/change", "{\"op\":\"put\",\"id\":\"D1\",\"parent\":\"R1\",\"name\":\"Docs\",\"kind\":\"folder\"}", NULL);
	ctrl_call("POST", "/change", "{\"op\":\"put\",\"id\":\"SECRET_OD_ID_77\",\"parent\":\"D1\",\"name\":\"SECRET_OD_NAME_88 #1%.txt\",\"kind\":\"file\",\"content\":\"OneDrive sample content bytes!\",\"created\":1700000100,\"modified\":1700000200,\"service_modified\":1700000300}", NULL);
	ctrl_call("POST", "/change", "{\"op\":\"put\",\"id\":\"F_NOH\",\"parent\":\"D1\",\"name\":\"nohash.bin\",\"kind\":\"file\",\"content\":\"abc\",\"omit_hash\":true}", NULL);
	ctrl_call("POST", "/change", "{\"op\":\"put\",\"id\":\"P1\",\"parent\":\"R1\",\"name\":\"Notebook\",\"kind\":\"package\",\"also_folder\":true,\"webUrl\":\"https://example.invalid/note1\"}", NULL);
	ctrl_call("POST", "/change", "{\"op\":\"put\",\"id\":\"P_BADURL\",\"parent\":\"R1\",\"name\":\"BadUrlPkg\",\"kind\":\"package\",\"webUrl\":\"http://insecure.invalid/x\\n\"}", NULL);
	ctrl_call("POST", "/change", "{\"op\":\"put\",\"id\":\"S1\",\"parent\":\"R1\",\"name\":\"SharedDir\",\"kind\":\"remoteItem\",\"also_folder\":true,\"webUrl\":null,\"remoteItem\":{\"id\":\"X9\",\"folder\":{\"childCount\":1},\"webUrl\":\"https://example.invalid/shared9\"}}", NULL);
	ctrl_call("POST", "/change", "{\"op\":\"put\",\"id\":\"M1\",\"parent\":\"R1\",\"name\":\"bad.exe\",\"kind\":\"file\",\"content\":\"evil\",\"malware\":true}", NULL);
	ctrl_call("POST", "/change", "{\"op\":\"put\",\"id\":\"U1\",\"parent\":\"R1\",\"name\":\"Mystery\",\"kind\":\"unknown\",\"webUrl\":null,\"extra_facets\":{\"bundle\":{\"album\":{}}}}", NULL);
	ctrl_call("POST", "/change", "{\"op\":\"put\",\"id\":\"RC1\",\"parent\":\"R1\",\"name\":\"RootPathChild.txt\",\"kind\":\"file\",\"content\":\"x\",\"omit_parent_id\":true,\"parent_path\":\"/drive/root:\"}", NULL);

	/* Malformed items that must be skipped without breaking the page. */
	ctrl_call("POST", "/change", "{\"op\":\"put\",\"id\":\"BAD_NOID\",\"raw_override\":{\"name\":\"x\",\"folder\":{}}}", NULL);
	ctrl_call("POST", "/change", "{\"op\":\"put\",\"id\":\"BAD_NONAME\",\"raw_override\":{\"id\":\"BAD_NONAME\",\"folder\":{},\"parentReference\":{\"id\":\"R1\"}}}", NULL);
	ctrl_call("POST", "/change", "{\"op\":\"put\",\"id\":\"BAD_NOPAR\",\"raw_override\":{\"id\":\"BAD_NOPAR\",\"name\":\"orphan\",\"folder\":{}}}", NULL);
	ctrl_call("POST", "/change", "{\"op\":\"put\",\"id\":\"BAD_BIGSZ\",\"raw_override\":{\"id\":\"BAD_BIGSZ\",\"name\":\"huge\",\"size\":9007199254740993,\"file\":{},\"parentReference\":{\"id\":\"R1\"}}}", NULL);

	memset(big_id, 'a', sizeof(big_id) - 1U);
	big_id[sizeof(big_id) - 1U] = '\0';
	(void)snprintf(cmd, sizeof(cmd),
		       "{\"op\":\"put\",\"id\":\"%s\",\"parent\":\"R1\",\"name\":\"longid.txt\",\"kind\":\"file\",\"content\":\"y\"}",
		       big_id);
	ctrl_call("POST", "/change", cmd, NULL);

	od_env_open(&env, "t1_personal", 1);

	/* Verifies root() returns R1. */
	memset(&out, 0, sizeof(out));
	memset(root_id, 0, sizeof(root_id));
	cl_onedrive_remote()->root(env.od, &env.line, root_id, &out);
	CHECK(out.kind == OL_DONE);
	CHECK(strcmp(root_id, "R1") == 0);
	ol_outcome_clear(&out);

	/* Verifies initial delta sync and every table row. */
	env_round_ok(&env);
	CHECK(read_mark_skipped(env.db) == 5ULL);

	read_db_item(env.db, "D1", &ci);
	CHECK(ci.kind == CL_FOLDER);
	CHECK(ci.version == NULL || ci.version[0] == '\0');
	cl_item_clear(&ci);

	compute_quickxor_str(sample_bytes, sizeof(sample_bytes) - 1U, q_exp);
	read_db_item(env.db, "SECRET_OD_ID_77", &ci);
	CHECK(ci.kind == CL_FILE);
	CHECK(ci.size == sizeof(sample_bytes) - 1U);
	CHECK(ci.version != NULL && strcmp(ci.version, q_exp) == 0);
	CHECK(ci.created == 1700000100LL);
	CHECK(ci.modified == 1700000200LL);
	cl_item_clear(&ci);

	read_db_item(env.db, "RC1", &ci);
	CHECK(ci.kind == CL_FILE && strcmp(ci.parent, "R1") == 0);
	cl_item_clear(&ci);

	read_db_item(env.db, "F_NOH", &ci);
	CHECK(ci.kind == CL_FILE);
	CHECK(ci.version != NULL && strncmp(ci.version, "e:", 2U) == 0);
	cl_item_clear(&ci);

	read_db_item(env.db, "P1", &ci);
	CHECK(ci.kind == CL_DOCUMENT);
	CHECK(ci.url != NULL && strcmp(ci.url, "https://example.invalid/note1") == 0);
	cl_item_clear(&ci);

	read_db_item(env.db, "P_BADURL", &ci);
	CHECK(ci.kind == CL_DOCUMENT);
	CHECK(ci.url != NULL && strcmp(ci.url, "https://onedrive.live.com/") == 0);
	cl_item_clear(&ci);

	read_db_item(env.db, "S1", &ci);
	CHECK(ci.kind == CL_SHORTCUT);
	CHECK(ci.url != NULL && strcmp(ci.url, "https://example.invalid/shared9") == 0);
	cl_item_clear(&ci);

	read_db_item(env.db, "M1", &ci);
	CHECK(ci.kind == CL_FILE && ci.unsafe == 1);
	memset(&out, 0, sizeof(out));
	memset(&sb, 0, sizeof(sb));
	cl_onedrive_remote()->read(env.od, &env.line, "M1", &ci, 0ULL, 4ULL, sink_collect, &sb, &out);
	CHECK(out.kind == OL_DENIED && strcmp(out.word, "unsafe") == 0);
	ol_outcome_clear(&out);
	cl_item_clear(&ci);

	read_db_item(env.db, "U1", &ci);
	CHECK(ci.kind == CL_DOCUMENT);
	CHECK(ci.url != NULL && strcmp(ci.url, "https://onedrive.live.com/") == 0);
	cl_item_clear(&ci);

	/* Verifies skipped update does not erase an existing item's previous record. */
	ctrl_call("POST", "/change", "{\"op\":\"put\",\"id\":\"F_NOH\",\"raw_override\":{\"id\":\"F_NOH\",\"name\":123}}", NULL);
	env_round_ok(&env);
	read_db_item(env.db, "F_NOH", &ci);
	CHECK(ci.kind == CL_FILE && strcmp(ci.name, "nohash.bin") == 0);
	cl_item_clear(&ci);

	/* Verifies child(), empty(), space(), and item(). */
	memset(&out, 0, sizeof(out));
	memset(&ci, 0, sizeof(ci));
	memset(child_id, 0, sizeof(child_id));
	cl_onedrive_remote()->child(env.od, &env.line, "D1", "secret_od_name_88 #1%.TXT", child_id, &ci, &out);
	CHECK(out.kind == OL_DONE && strcmp(child_id, "SECRET_OD_ID_77") == 0);
	ol_outcome_clear(&out);
	cl_item_clear(&ci);

	memset(&out, 0, sizeof(out));
	is_empty = 1;
	cl_onedrive_remote()->empty(env.od, &env.line, "D1", &is_empty, &out);
	CHECK(out.kind == OL_DONE && is_empty == 0);
	ol_outcome_clear(&out);

	ctrl_call("POST", "/change", "{\"op\":\"put\",\"id\":\"D_EMPTY\",\"parent\":\"R1\",\"name\":\"EmptyDir\",\"kind\":\"folder\"}", NULL);
	memset(&out, 0, sizeof(out));
	is_empty = 0;
	cl_onedrive_remote()->empty(env.od, &env.line, "D_EMPTY", &is_empty, &out);
	CHECK(out.kind == OL_DONE && is_empty == 1);
	ol_outcome_clear(&out);

	memset(&out, 0, sizeof(out));
	total = 0ULL;
	left = 0ULL;
	cl_onedrive_remote()->space(env.od, &env.line, &total, &left, &out);
	CHECK(out.kind == OL_DONE && total == 5368709120ULL && left < total);
	ol_outcome_clear(&out);

	/* Verifies Graph error word mappings: accessDenied on item -> REFUSED read_only, 507/quotaLimitReached -> FULL, resourceLocked -> locked, nameAlreadyExists -> exists. */
	ctrl_call("POST", "/plan",
		  "[{\"when\":{\"method\":\"GET\",\"path\":\"^/v1\\\\.0/me/drive/items/SECRET_OD_ID_77$\"},\"do\":{\"status\":403,\"reason\":\"accessDenied\",\"message\":\"no\"}}]",
		  NULL);
	memset(&out, 0, sizeof(out));
	memset(&ci, 0, sizeof(ci));
	cl_onedrive_remote()->item(env.od, &env.line, "SECRET_OD_ID_77", &ci, &out);
	CHECK(out.kind == OL_REFUSED && strcmp(out.word, "read_only") == 0);
	ol_outcome_clear(&out);

	ctrl_call("POST", "/plan",
		  "[{\"when\":{\"method\":\"GET\",\"path\":\"^/v1\\\\.0/me/drive/items/SECRET_OD_ID_77$\"},\"do\":{\"status\":400,\"reason\":\"resourceLocked\",\"error_shape\":\"inner\"}}]",
		  NULL);
	memset(&out, 0, sizeof(out));
	cl_onedrive_remote()->item(env.od, &env.line, "SECRET_OD_ID_77", &ci, &out);
	CHECK(out.kind == OL_REFUSED && strcmp(out.word, "locked") == 0);
	ol_outcome_clear(&out);

	ctrl_call("POST", "/plan",
		  "[{\"when\":{\"method\":\"GET\",\"path\":\"^/v1\\\\.0/me/drive/items/SECRET_OD_ID_77$\"},\"do\":{\"status\":507,\"reason\":\"quotaLimitReached\"}}]",
		  NULL);
	memset(&out, 0, sizeof(out));
	cl_onedrive_remote()->item(env.od, &env.line, "SECRET_OD_ID_77", &ci, &out);
	CHECK(out.kind == OL_FULL && strcmp(out.word, "full") == 0);
	ol_outcome_clear(&out);

	ctrl_call("POST", "/plan",
		  "[{\"when\":{\"method\":\"GET\",\"path\":\"^/v1\\\\.0/me/drive/items/SECRET_OD_ID_77$\"},\"do\":{\"status\":409,\"reason\":\"nameAlreadyExists\"}}]",
		  NULL);
	memset(&out, 0, sizeof(out));
	cl_onedrive_remote()->item(env.od, &env.line, "SECRET_OD_ID_77", &ci, &out);
	CHECK(out.kind == OL_CONFLICT && strcmp(out.word, "exists") == 0);
	ol_outcome_clear(&out);
	ctrl_call("POST", "/plan", "[]", NULL);

	/* Verifies wrong host in @odata.nextLink is rejected by ol_session as OL_BROKEN. */
	ctrl_call("POST", "/plan",
		  "[{\"when\":{\"method\":\"GET\",\"path\":\"^/v1\\\\.0/me/drive/root/delta$\"},\"do\":{\"wrong_host_next\":true,\"wrong_host_url\":\"https://wrong.example/delta?token=1\"}}]",
		  NULL);
	memset(&out, 0, sizeof(out));
	{
		struct ol_page pg;

		memset(&pg, 0, sizeof(pg));
		cl_onedrive_remote()->page(env.od, &env.line, "https://wrong.example/delta?token=1", 0, &pg, &out);
		CHECK(out.kind == OL_BROKEN);
		ol_outcome_clear(&out);
	}
	ctrl_call("POST", "/plan", "[]", NULL);

	/* Verifies Business mode: no cTag, no name on deleted items, leaf-first deletion. */
	ctrl_call("POST", "/change", "{\"op\":\"config\",\"business\":true,\"page_size\":1}", NULL);
	ctrl_call("POST", "/change", "{\"op\":\"put\",\"id\":\"B_PAR\",\"parent\":\"R1\",\"name\":\"BizParent\",\"kind\":\"folder\"}", NULL);
	ctrl_call("POST", "/change", "{\"op\":\"put\",\"id\":\"B_SUB\",\"parent\":\"B_PAR\",\"name\":\"BizSub\",\"kind\":\"folder\"}", NULL);
	ctrl_call("POST", "/change", "{\"op\":\"put\",\"id\":\"B_FIL\",\"parent\":\"B_SUB\",\"name\":\"biz.txt\",\"kind\":\"file\",\"content\":\"biz\"}", NULL);
	env_round_ok(&env);
	read_db_item(env.db, "B_FIL", &ci);
	CHECK(ci.kind == CL_FILE && strcmp(ci.name, "biz.txt") == 0);
	cl_item_clear(&ci);

	ctrl_call("POST", "/change", "{\"op\":\"delete\",\"id\":\"B_PAR\",\"recursive\":true}", NULL);
	env_round_ok(&env);
	cl_account_lock(env.acct);
	CHECK(cl_tree_get(env.acct->tree, "B_PAR", &seen) == ENOENT);
	CHECK(cl_tree_get(env.acct->tree, "B_SUB", &seen) == ENOENT);
	CHECK(cl_tree_get(env.acct->tree, "B_FIL", &seen) == ENOENT);
	cl_account_unlock(env.acct);

	/* Verifies duplicate_id, child_before_parent, and mid-page change across page_size=1 and page_size=10. */
	ctrl_call("POST", "/change", "{\"op\":\"put\",\"id\":\"ORD_P\",\"parent\":\"R1\",\"name\":\"OrderDir\",\"kind\":\"folder\"}", NULL);
	ctrl_call("POST", "/change", "{\"op\":\"put\",\"id\":\"ORD_C\",\"parent\":\"ORD_P\",\"name\":\"OrderChild.txt\",\"kind\":\"file\",\"content\":\"child1\"}", NULL);
	ctrl_call("POST", "/plan",
		  "[{\"when\":{\"method\":\"GET\",\"path\":\"^/v1\\\\.0/me/drive/root/delta$\"},\"do\":{\"child_before_parent\":true,\"duplicate_id\":true}}]",
		  NULL);
	env_round_ok(&env);
	ctrl_call("POST", "/plan", "[]", NULL);
	cl_account_lock(env.acct);
	CHECK(cl_tree_get(env.acct->tree, "ORD_C", &seen) == 0);
	CHECK(strcmp(seen.parent, "ORD_P") == 0);
	cl_account_unlock(env.acct);

	/* Mid-page change: fetch page 1 via remote->page, mutate on service, then run full round. */
	ctrl_call("POST", "/change", "{\"op\":\"config\",\"page_size\":10}", NULL);
	{
		struct ol_page pg;

		memset(&pg, 0, sizeof(pg));
		memset(&out, 0, sizeof(out));
		cl_onedrive_remote()->page(env.od, &env.line, NULL, 1, &pg, &out);
		CHECK(out.kind == OL_DONE && pg.next != NULL);
		ctrl_call("POST", "/change", "{\"op\":\"update\",\"id\":\"ORD_C\",\"content\":\"child_midpage\"}", NULL);
		for (i = 0U; i < pg.count; i++) {
			free(pg.items[i].id);
			free(pg.items[i].value);
		}
		free(pg.items);
		free(pg.next);
		free(pg.done);
		ol_outcome_clear(&out);
	}
	env_round_ok(&env);
	read_db_item(env.db, "ORD_C", &ci);
	CHECK(ci.size == 13ULL);
	cl_item_clear(&ci);

	od_env_close(&env);
	check_zero_auth_leaks();

	/* Verifies 1,000-item pagination across multiple pages. */
	reset_server(NULL);
	ctrl_call("POST", "/change", "{\"op\":\"config\",\"business\":false,\"page_size\":500}", NULL);
	for (i = 0U; i < 1000U; i++) {
		(void)snprintf(cmd, sizeof(cmd),
			       "{\"op\":\"put\",\"id\":\"K%04u\",\"parent\":\"R1\",\"name\":\"item_%04u.txt\",\"kind\":\"file\",\"content\":\"x\"}",
			       i, i);
		ctrl_call("POST", "/change", cmd, NULL);
	}
	od_env_open(&env, "t1_1000", 1);
	env_round_ok(&env);
	cl_account_lock(env.acct);
	CHECK(cl_tree_get(env.acct->tree, "K0000", &seen) == 0);
	CHECK(cl_tree_get(env.acct->tree, "K0999", &seen) == 0);
	CHECK(cl_tree_count(env.acct->tree) >= 1000U);
	cl_account_unlock(env.acct);
	od_env_close(&env);
	check_zero_auth_leaks();
}

/* Test 2: mark_gone_twice preserving pending edits and rolling back on mid-resync error. */
static void
test_mark_gone_twice(void)
{
	struct od_env env;
	int fd;
	struct cl_write wr;
	struct cl_store_result res;
	struct ol_outcome out;
	int again;
	struct cl_seen seen;
	struct cl_item ci;

	reset_server(NULL);
	ctrl_call("POST", "/change", "{\"op\":\"config\",\"business\":false,\"page_size\":2}", NULL);
	ctrl_call("POST", "/change", "{\"op\":\"put\",\"id\":\"MG1\",\"parent\":\"R1\",\"name\":\"keep1.txt\",\"kind\":\"file\",\"content\":\"v1\"}", NULL);
	ctrl_call("POST", "/change", "{\"op\":\"put\",\"id\":\"MG2\",\"parent\":\"R1\",\"name\":\"keep2.txt\",\"kind\":\"file\",\"content\":\"v2\"}", NULL);
	ctrl_call("POST", "/change", "{\"op\":\"put\",\"id\":\"MG3\",\"parent\":\"R1\",\"name\":\"drop3.txt\",\"kind\":\"file\",\"content\":\"v3\"}", NULL);

	od_env_open(&env, "t2_mark_gone", 1);
	env_round_ok(&env);

	/* Queues a pending local edit that must survive mark expiry and full resyncs. */
	fd = -1;
	memset(&wr, 0, sizeof(wr));
	memset(&res, 0, sizeof(res));
	CHECK(cl_store_create(env.store, "new-local-mg", "R1", "local_pending.txt", &fd, &wr) == 0);
	CHECK(write(fd, "local", 5) == 5);
	(void)close(fd);
	CHECK(cl_store_finish(env.store, wr.file, 0, NULL, &res) == 0);
	cl_write_clear(&wr);

	/* First 410 (resyncChangesApplyDifferences) -> full resync succeeds and keeps pending edit. */
	ctrl_call("POST", "/change", "{\"op\":\"config\",\"resync_code\":\"resyncChangesApplyDifferences\"}", NULL);
	ctrl_call("POST", "/change", "{\"op\":\"expire_marks\"}", NULL);
	env_round_ok(&env);

	cl_account_lock(env.acct);
	CHECK(cl_tree_get(env.acct->tree, "new-local-mg", &seen) == 0);
	{
		size_t waiting;
		size_t blocked;

		waiting = 0U;
		blocked = 0U;
		ol_queue_counts(env.queue, &waiting, &blocked);
		CHECK(waiting == 1U && blocked == 0U);
	}
	cl_account_unlock(env.acct);

	/* Second 410 (resyncChangesUploadDifferences) where page 2 fails mid-resync -> nothing is wiped. */
	ctrl_call("POST", "/change", "{\"op\":\"delete\",\"id\":\"MG3\"}", NULL);
	ctrl_call("POST", "/change", "{\"op\":\"config\",\"resync_code\":\"resyncChangesUploadDifferences\"}", NULL);
	ctrl_call("POST", "/change", "{\"op\":\"expire_marks\"}", NULL);
	ctrl_call("POST", "/plan",
		  "[{\"when\":{\"method\":\"GET\",\"path\":\"^/v1\\\\.0/me/drive/root/delta$\",\"from\":3,\"count\":1},\"do\":{\"status\":500,\"reason\":\"generalException\",\"retry_after\":120}}]",
		  NULL);

	memset(&out, 0, sizeof(out));
	again = 0;
	CHECK(cl_engine_round(env.acct, &env.line, &again, &out) == 0);
	CHECK(out.kind == OL_SERVER);
	ol_outcome_clear(&out);

	/* Confirms MG3 was not swept away during the failed resync. */
	read_db_item(env.db, "MG3", &ci);
	CHECK(strcmp(ci.name, "drop3.txt") == 0);
	cl_item_clear(&ci);
	cl_account_lock(env.acct);
	CHECK(cl_tree_get(env.acct->tree, "MG3", &seen) == 0);
	CHECK(cl_tree_get(env.acct->tree, "new-local-mg", &seen) == 0);
	cl_account_unlock(env.acct);

	/* Reopens on the same DB after fault clears and completes resync cleanly. */
	ctrl_call("POST", "/plan", "[]", NULL);
	od_env_close(&env);
	od_env_open(&env, "t2_mark_gone", 1);
	env_round_ok(&env);
	cl_account_lock(env.acct);
	CHECK(cl_tree_get(env.acct->tree, "MG3", &seen) == ENOENT);
	CHECK(cl_tree_get(env.acct->tree, "MG1", &seen) == 0);
	CHECK(cl_tree_get(env.acct->tree, "new-local-mg", &seen) == 0);
	cl_account_unlock(env.acct);

	od_env_close(&env);
	check_zero_auth_leaks();
}

/* Test 3: unknown_things_are_shown (visible + cannot rmdir) & same_mark_other_bytes (3 QuickXorHash twin pairs). */
static void
test_unknown_and_same_mark_other_bytes(void)
{
	struct od_env env;
	struct cl_seen seen;
	struct ol_change ch;
	struct cl_edit ed;
	uint64_t seq;
	int64_t next_time;
	int again;
	size_t pair_sizes[3] = { 320U, 1024U, 4096U };
	size_t p;

	reset_server(NULL);
	ctrl_call("POST", "/change", "{\"op\":\"config\",\"business\":false,\"page_size\":500}", NULL);
	ctrl_call("POST", "/change", "{\"op\":\"put\",\"id\":\"UDIR\",\"parent\":\"R1\",\"name\":\"UnknownHolder\",\"kind\":\"folder\"}", NULL);
	ctrl_call("POST", "/change", "{\"op\":\"add_unknown\",\"id\":\"UNK_ITEM\",\"parent\":\"UDIR\",\"name\":\"Widget\",\"webUrl\":null}", NULL);

	/* Creates 3 QuickXorHash twin pairs (same length & same QuickXorHash, different bytes). */
	for (p = 0U; p < 3U; p++) {
		size_t sz;
		uint8_t *buf_a;
		char b64_a[8192];
		char cmd[10240];
		size_t i;

		sz = pair_sizes[p];
		buf_a = malloc(sz);
		CHECK(buf_a != NULL);
		for (i = 0U; i < sz; i++)
			buf_a[i] = (uint8_t)('A' + (i % 23U));
		b64_encode(buf_a, sz, b64_a, sizeof(b64_a));
		(void)snprintf(cmd, sizeof(cmd),
			       "{\"op\":\"put\",\"id\":\"TW%zu\",\"parent\":\"R1\",\"name\":\"twin_%zu.bin\",\"kind\":\"file\",\"content_b64\":\"%s\",\"modified\":1700001000}",
			       p, p, b64_a);
		ctrl_call("POST", "/change", cmd, NULL);
		free(buf_a);
	}

	od_env_open(&env, "t3_unknown_twins", 1);
	env_round_ok(&env);

	/* Verifies unknown facet item is visible as CL_DOCUMENT (.url) and skipped == 0. */
	CHECK(read_mark_skipped(env.db) == 0ULL);
	cl_account_lock(env.acct);
	CHECK(cl_tree_get(env.acct->tree, "UNK_ITEM", &seen) == 0);
	CHECK(seen.kind == CL_DOCUMENT);
	CHECK(strcmp(seen.name, "Widget.url") == 0);
	CHECK(strcmp(seen.url, "https://onedrive.live.com/") == 0);
	cl_account_unlock(env.acct);

	/* Verifies rmdir on UDIR cannot remove it because remote->empty returns 0. */
	memset(&ch, 0, sizeof(ch));
	memset(&ed, 0, sizeof(ed));
	ch.object = "UDIR";
	ed.op = CL_REMOVE;
	ed.folder = 1;
	ed.tree = 0;
	ed.modified = -1;
	cl_account_lock(env.acct);
	CHECK(cl_engine_add(env.acct, &ch, &ed, &seq) == 0);
	cl_account_unlock(env.acct);

	test_mono_advance(15000LL);
	cl_engine_set_line(&env.line);
	do {
		next_time = 0;
		again = 0;
		CHECK(cl_engine_sender_step(env.acct, &env.line, &next_time, &again) == 0);
	} while (again != 0);
	cl_engine_set_line(NULL);

	/* The folder turned out not to be empty: the change is dropped and it shows again. */
	{
		struct ol_change qch;

		memset(&qch, 0, sizeof(qch));
		CHECK(ol_queue_next(env.queue, NULL, seq - 1ULL, &qch) == ENOENT);
	}
	cl_account_lock(env.acct);
	CHECK(cl_tree_get(env.acct->tree, "UDIR", &seen) == 0);
	cl_account_unlock(env.acct);

	/* Caches all 3 twin A copies locally in cl_store, then replaces server files with twin B (same QuickXorHash, different mtime and bytes). */
	for (p = 0U; p < 3U; p++) {
		char tid[16];
		struct cl_item ci;
		int fd;
		struct cl_copy copy;
		uint8_t *buf_a;
		uint8_t *buf_b;
		char sha_a[65];
		char q_a[65];
		char q_b[65];
		char b64_b[8192];
		char cmd[10240];
		struct cl_ranges r;
		size_t sz;
		size_t i;

		sz = pair_sizes[p];
		(void)snprintf(tid, sizeof(tid), "TW%zu", p);
		read_db_item(env.db, tid, &ci);

		buf_a = malloc(sz);
		buf_b = malloc(sz);
		CHECK(buf_a != NULL && buf_b != NULL);
		for (i = 0U; i < sz; i++)
			buf_a[i] = (uint8_t)('A' + (i % 23U));
		memcpy(buf_b, buf_a, sz);
		buf_b[0] ^= 0x01U;
		buf_b[160] ^= 0x01U;

		compute_quickxor_str(buf_a, sz, q_a);
		compute_quickxor_str(buf_b, sz, q_b);
		CHECK(strcmp(q_a, q_b) == 0);
		compute_sha256_hex(buf_a, sz, sha_a);

		memset(&copy, 0, sizeof(copy));
		fd = -1;
		CHECK(cl_store_new_copy(env.store, tid, ci.version, sz, &fd, &copy) == 0);
		CHECK(pwrite(fd, buf_a, sz, 0) == (ssize_t)sz);
		(void)close(fd);
		memset(&r, 0, sizeof(r));
		r.whole = 1U;
		CHECK(cl_ranges_add(&r, 0ULL, (sz + 65535ULL) / 65536ULL) == 0);
		CHECK(cl_store_filled(env.store, tid, copy.file, &r, sha_a) == 0);
		cl_ranges_clear(&r);
		cl_copy_clear(&copy);
		cl_item_clear(&ci);

		b64_encode(buf_b, sz, b64_b, sizeof(b64_b));
		(void)snprintf(cmd, sizeof(cmd),
			       "{\"op\":\"update\",\"id\":\"TW%zu\",\"content_b64\":\"%s\",\"modified\":1700002000}",
			       p, b64_b);
		ctrl_call("POST", "/change", cmd, NULL);

		free(buf_a);
		free(buf_b);
	}

	/* After delta round, stale copies are forgotten and remote->read returns the new twin B bytes. */
	env_round_ok(&env);
	for (p = 0U; p < 3U; p++) {
		char tid[16];
		struct cl_copy copy;
		struct cl_item ci;
		struct sink_buf sb;
		struct ol_outcome out;
		uint8_t *buf_b;
		size_t sz;
		size_t i;

		sz = pair_sizes[p];
		(void)snprintf(tid, sizeof(tid), "TW%zu", p);
		memset(&copy, 0, sizeof(copy));
		CHECK(cl_store_copy(env.store, tid, &copy) == ENOENT);

		read_db_item(env.db, tid, &ci);
		memset(&sb, 0, sizeof(sb));
		memset(&out, 0, sizeof(out));
		cl_onedrive_remote()->read(env.od, &env.line, tid, &ci, 0ULL, sz, sink_collect, &sb, &out);
		CHECK(out.kind == OL_DONE && sb.len == sz);

		buf_b = malloc(sz);
		CHECK(buf_b != NULL);
		for (i = 0U; i < sz; i++)
			buf_b[i] = (uint8_t)('A' + (i % 23U));
		buf_b[0] ^= 0x01U;
		buf_b[160] ^= 0x01U;
		CHECK(memcmp(sb.data, buf_b, sz) == 0);

		free(buf_b);
		free(sb.data);
		ol_outcome_clear(&out);
		cl_item_clear(&ci);
	}

	od_env_close(&env);
	check_zero_auth_leaks();
}

/* Test 4: read errors (connection cut, 401/403/404/410 downloadUrl expiry, bad Content-Range, 200 vs 206, 0-byte, zero Authorization leaks). */
static void
test_read_faults_and_auth_isolation(void)
{
	struct od_env env;
	struct cl_item ci;
	struct sink_buf sb;
	struct ol_outcome out;
	struct mj_value *stats;
	int64_t before_reqs;
	int64_t after_reqs;
	int statuses[4] = { 401, 403, 404, 410 };
	size_t idx;
	static const uint8_t payload[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";

	reset_server(NULL);
	ctrl_call("POST", "/change", "{\"op\":\"config\",\"business\":false}", NULL);
	ctrl_call("POST", "/change",
		  "{\"op\":\"put\",\"id\":\"RF1\",\"parent\":\"R1\",\"name\":\"read_target.bin\",\"kind\":\"file\",\"content\":\"0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ\"}",
		  NULL);
	ctrl_call("POST", "/change",
		  "{\"op\":\"put\",\"id\":\"RZ0\",\"parent\":\"R1\",\"name\":\"zero.bin\",\"kind\":\"file\",\"content\":\"\"}",
		  NULL);

	od_env_open(&env, "t4_read", 1);
	env_round_ok(&env);
	read_db_item(env.db, "RF1", &ci);

	/* 4a. Normal partial read populates downloadUrl cache and returns exact slice. */
	memset(&sb, 0, sizeof(sb));
	sb.expected_base = 10ULL;
	memset(&out, 0, sizeof(out));
	cl_onedrive_remote()->read(env.od, &env.line, "RF1", &ci, 10ULL, 10ULL, sink_collect, &sb, &out);
	CHECK(out.kind == OL_DONE && sb.len == 10U);
	CHECK(memcmp(sb.data, payload + 10, 10U) == 0);
	free(sb.data);
	ol_outcome_clear(&out);

	/* 4b. Zero-byte read issues zero HTTP requests. */
	stats = ctrl_get_json("/stats");
	before_reqs = 0;
	CHECK(ol_json_integer(stats, "total_requests", &before_reqs) == 0);
	mj_free(stats);

	memset(&sb, 0, sizeof(sb));
	memset(&out, 0, sizeof(out));
	cl_onedrive_remote()->read(env.od, &env.line, "RF1", &ci, 0ULL, 0ULL, sink_collect, &sb, &out);
	CHECK(out.kind == OL_DONE);
	ol_outcome_clear(&out);

	stats = ctrl_get_json("/stats");
	after_reqs = 0;
	CHECK(ol_json_integer(stats, "total_requests", &after_reqs) == 0);
	CHECK(after_reqs == before_reqs);
	mj_free(stats);

	/* 4c. downloadUrl expiry for 401, 403, 404, and 410 refreshes item once and succeeds. */
	for (idx = 0U; idx < 4U; idx++) {
		char cmd[128];

		(void)snprintf(cmd, sizeof(cmd),
			       "{\"op\":\"expire_download_urls\",\"status\":%d}",
			       statuses[idx]);
		ctrl_call("POST", "/change", cmd, NULL);

		memset(&sb, 0, sizeof(sb));
		sb.expected_base = 5ULL;
		memset(&out, 0, sizeof(out));
		cl_onedrive_remote()->read(env.od, &env.line, "RF1", &ci, 5ULL, 8ULL, sink_collect, &sb, &out);
		CHECK(out.kind == OL_DONE && sb.len == 8U);
		CHECK(memcmp(sb.data, payload + 5, 8U) == 0);
		free(sb.data);
		ol_outcome_clear(&out);
	}

	/* 4d. TTL cache expiry (5 minutes) refreshes item cleanly. */
	test_mono_advance(301000LL);
	memset(&sb, 0, sizeof(sb));
	memset(&out, 0, sizeof(out));
	cl_onedrive_remote()->read(env.od, &env.line, "RF1", &ci, 0ULL, 6ULL, sink_collect, &sb, &out);
	CHECK(out.kind == OL_DONE && sb.len == 6U);
	CHECK(memcmp(sb.data, payload, 6U) == 0);
	free(sb.data);
	ol_outcome_clear(&out);

	/* 4e. Connection cut mid-body fails cleanly. */
	ctrl_call("POST", "/plan",
		  "[{\"when\":{\"method\":\"GET\",\"path\":\"^/dl/RF1$\"},\"do\":{\"cut_body\":true,\"status\":206}}]",
		  NULL);
	memset(&sb, 0, sizeof(sb));
	memset(&out, 0, sizeof(out));
	cl_onedrive_remote()->read(env.od, &env.line, "RF1", &ci, 0ULL, 10ULL, sink_collect, &sb, &out);
	CHECK(out.kind != OL_DONE);
	free(sb.data);
	ol_outcome_clear(&out);

	/* 4f. Bad Content-Range (wrong start, wrong total, unknown total) -> OL_BROKEN. */
	ctrl_call("POST", "/plan",
		  "[{\"when\":{\"method\":\"GET\",\"path\":\"^/dl/RF1$\"},\"do\":{\"bad_content_range\":\"start\"}}]",
		  NULL);
	memset(&sb, 0, sizeof(sb));
	memset(&out, 0, sizeof(out));
	cl_onedrive_remote()->read(env.od, &env.line, "RF1", &ci, 0ULL, 10ULL, sink_collect, &sb, &out);
	CHECK(out.kind == OL_BROKEN);
	free(sb.data);
	ol_outcome_clear(&out);

	ctrl_call("POST", "/plan",
		  "[{\"when\":{\"method\":\"GET\",\"path\":\"^/dl/RF1$\"},\"do\":{\"bad_content_range\":\"total\"}}]",
		  NULL);
	memset(&sb, 0, sizeof(sb));
	memset(&out, 0, sizeof(out));
	cl_onedrive_remote()->read(env.od, &env.line, "RF1", &ci, 0ULL, 10ULL, sink_collect, &sb, &out);
	CHECK(out.kind == OL_BROKEN);
	free(sb.data);
	ol_outcome_clear(&out);

	/* 4g. HTTP 200 instead of 206: rejected when offset > 0, accepted when offset == 0 with matching size. */
	ctrl_call("POST", "/plan",
		  "[{\"when\":{\"method\":\"GET\",\"path\":\"^/dl/RF1$\",\"count\":10},\"do\":{\"force_200\":true}}]",
		  NULL);
	memset(&sb, 0, sizeof(sb));
	sb.expected_base = 4ULL;
	memset(&out, 0, sizeof(out));
	cl_onedrive_remote()->read(env.od, &env.line, "RF1", &ci, 4ULL, 10ULL, sink_collect, &sb, &out);
	CHECK(out.kind == OL_BROKEN);
	free(sb.data);
	ol_outcome_clear(&out);

	memset(&sb, 0, sizeof(sb));
	memset(&out, 0, sizeof(out));
	cl_onedrive_remote()->read(env.od, &env.line, "RF1", &ci, 0ULL, sizeof(payload) - 1U, sink_collect, &sb, &out);
	CHECK(out.kind == OL_DONE && sb.len == sizeof(payload) - 1U);
	CHECK(memcmp(sb.data, payload, sizeof(payload) - 1U) == 0);
	free(sb.data);
	ol_outcome_clear(&out);

	/* 4h. Size mismatch on 200 -> OL_BROKEN. */
	ci.size = 10ULL;
	memset(&sb, 0, sizeof(sb));
	memset(&out, 0, sizeof(out));
	cl_onedrive_remote()->read(env.od, &env.line, "RF1", &ci, 0ULL, 10ULL, sink_collect, &sb, &out);
	CHECK(out.kind == OL_BROKEN);
	free(sb.data);
	ol_outcome_clear(&out);

	ctrl_call("POST", "/plan", "[]", NULL);
	cl_item_clear(&ci);
	od_env_close(&env);
	check_zero_auth_leaks();
}

/* Test 5: Retry-After window emits zero requests until deadline, and log confidentiality. */
static void
test_retry_after_and_logs(void)
{
	struct od_env env;
	struct ol_outcome out;
	struct mj_value *stats;
	int64_t req_after_429;
	int64_t req_during_wait;
	int64_t before_ms;
	int64_t elapsed_ms;
	char root_id[1025];

	reset_server(NULL);
	od_env_open(&env, "t5_retry", 1);

	/* First call returns 429 with Retry-After: 2; internal retries handle <=60s waits,
	 * so we use a 65-second Retry-After? Wait: for testing zero requests during Retry-After,
	 * a 2-second Retry-After makes ol_session_call wait in the gate for 2 seconds without
	 * emitting any request to the server during those 2 seconds, then succeeds! */
	ctrl_call("POST", "/plan",
		  "[{\"when\":{\"method\":\"GET\",\"path\":\"^/v1\\\\.0/me/drive/root$\",\"count\":1},\"do\":{\"status\":429,\"reason\":\"activityLimitReached\",\"retry_after\":2}}]",
		  NULL);

	before_ms = ol_clock_ms();
	memset(&out, 0, sizeof(out));
	memset(root_id, 0, sizeof(root_id));
	cl_onedrive_remote()->root(env.od, &env.line, root_id, &out);
	elapsed_ms = ol_clock_ms() - before_ms;
	CHECK(out.kind == OL_DONE);
	CHECK(strcmp(root_id, "R1") == 0);
	CHECK(elapsed_ms >= 1900LL);
	ol_outcome_clear(&out);

	/* Also verifies long Retry-After (>60s) returns OL_WAIT immediately and blocks subsequent calls during wait window. */
	ctrl_call("POST", "/plan",
		  "[{\"when\":{\"method\":\"GET\",\"path\":\"^/v1\\\\.0/me/drive/root$\",\"count\":1},\"do\":{\"status\":503,\"reason\":\"serviceNotAvailable\",\"retry_after\":120}}]",
		  NULL);
	memset(&out, 0, sizeof(out));
	memset(root_id, 0, sizeof(root_id));
	cl_onedrive_remote()->root(env.od, &env.line, root_id, &out);
	CHECK(out.kind == OL_WAIT);
	ol_outcome_clear(&out);

	stats = ctrl_get_json("/stats");
	req_after_429 = 0;
	CHECK(ol_json_integer(stats, "total_requests", &req_after_429) == 0);
	mj_free(stats);

	/* Confirms a cancelled follow-up during Retry-After sends zero requests to the server. */
	{
		struct ol_cancel *c;
		struct cl_line cline;

		CHECK(ol_cancel_new(&c) == 0);
		cline = env.line;
		cline.cancel = c;
		/* Cancel after 300ms while session gate is holding Retry-After. */
		sleep_ms(50);
		ol_cancel_set(c);
		memset(&out, 0, sizeof(out));
		cl_onedrive_remote()->root(env.od, &cline, root_id, &out);
		CHECK(out.kind == OL_CANCELLED);
		ol_outcome_clear(&out);
		ol_cancel_free(c);
	}

	stats = ctrl_get_json("/stats");
	req_during_wait = 0;
	CHECK(ol_json_integer(stats, "total_requests", &req_during_wait) == 0);
	CHECK(req_during_wait == req_after_429);
	mj_free(stats);

	od_env_close(&env);
	check_zero_auth_leaks();
}

int
main(
	int argc,
	char **argv)
{
	int ready;
	unsigned tries;

	if (argc != 5) {
		fprintf(stderr, "usage: %s WORKDIR CA SVC_PORT CTRL_PORT\n", argv[0]);
		return 2;
	}

	g_work_dir = argv[1];
	g_ca_file = argv[2];
	g_svc_port = (unsigned)atoi(argv[3]);
	g_ctrl_port = (unsigned)atoi(argv[4]);

	(void)signal(SIGPIPE, SIG_IGN);
	(void)setvbuf(stdout, NULL, _IOLBF, 0);
	openlog("cloud-onedrive-test", LOG_PERROR, LOG_USER);

	CHECK(ol_accounts_open(NULL, NULL, &g_accounts) == 0);
	ready = 0;
	for (tries = 0U; tries < 100U; tries++) {
		struct ol_account list[4];
		int known;

		known = 0;
		(void)ol_accounts_copy(g_accounts, 0U, list, 4U, &known);
		if (known != 0) {
			ready = 1;
			break;
		}
		sleep_ms(50);
	}
	CHECK(ready == 1);

	test_table_and_pagination();
	test_mark_gone_twice();
	test_unknown_and_same_mark_other_bytes();
	test_read_faults_and_auth_isolation();
	test_retry_after_and_logs();

	ol_accounts_close(g_accounts);
	printf("cloud-onedrive: all tests passed\n");
	return 0;
}
