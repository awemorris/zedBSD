/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the reading side of cloudsync's mount: the digest of content,
 * what the queue answers the store, and the mount's answers to a kernel
 * (tests/cloud-kernel-fake.[ch]) over a service (tests/cloud-remote-model.[ch]).
 *
 * Every expected value is worked out by hand from the rules, not taken from
 * what the code printed.
 */

#include "tests/cloud-kernel-fake.h"
#include "tests/cloud-remote-model.h"
#include "userland/desktop/cloudsync/account.h"
#include "userland/desktop/cloudsync/digest.h"
#include "userland/desktop/cloudsync/engine.h"
#include "userland/desktop/cloudsync/fetch.h"
#include "userland/desktop/cloudsync/mount.h"
#include "userland/desktop/cloudsync/order.h"
#include "userland/desktop/cloudsync/mount-internal.h"
#include "userland/desktop/cloudsync/store.h"
#include "userland/desktop/cloudsync/tree.h"
#include "userland/desktop/libonline/tls.h"
#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/queue.h"
#include "userland/desktop/libonline/queue-internal.h"
#include "userland/desktop/libonline/session.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <sys/wait.h>

#define CHECK(cond) do { \
	if (!(cond)) { \
		fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
		exit(1); \
	} \
} while (0)

/* SHA-256 of "abc" and of nothing (the published test vectors). */
#define SHA_ABC		"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"
#define SHA_EMPTY	"e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"

/*
 * The QuickXorHash of "abc", by hand: 'a' at bit 0, 'b' at bit 11 and 'c' at
 * bit 22 of 160, then the length 3 XORed into the last 8 bytes, in base64.
 */
#define QUICK_ABC	"YRDDGAAAAAAAAAAAAwAAAAAAAAA="

/* A mebibyte, and the size of the file the transfer tests read (three chunks). */
#define MEBIBYTE	(1024ULL * 1024ULL)
#define BIG_SIZE	(20ULL * MEBIBYTE + 12345ULL)

/* The monotonic clock of the tests runs ahead by what a test has added. */
static pthread_mutex_t clock_lock = PTHREAD_MUTEX_INITIALIZER;
static int64_t clock_ahead;

/*
 * One account with its database, queue and store, as the program starts them.
 */
struct env {
	char dir[512];
	struct ol_db *db;
	struct cl_account *account;
	struct ol_queue *queue;
	struct cl_store *store;
	struct cl_store_options options;
	struct cl_mount *mount;
	struct userfs_session *session;
	struct cl_fetch *fetch;
	unsigned payloads;	/* how many payload files were made, for their names */
};

static int64_t test_mono(void);
static void test_advance(int64_t delta_ms);
static void env_open(struct env *env, const char *base, const char *name, struct cl_model *model);
static void env_close(struct env *env);
static void env_round(struct env *env);
static int restored_none(void *context, const struct cl_write *write, char fresh[64], char name[256]);
static void write_all(int descriptor, const void *bytes, size_t length);
static void queue_content(struct env *env, const char *object, const char *parent, const char *name, const char *replaces, const char *sha256);
static void queue_plain(struct env *env, const char *object, unsigned op, const char *parent, const char *name);
static void ask(struct env *env, const char *object, const char *parent, const char *name, const char *replaces, const char *sha256, int waiting, int there, int line);
static void test_digest(const char *base);
static void test_there_or_not(const char *base);
static void expect_read(struct fake_file *file, const char *want);
static void expect_stat(struct env *env, const char *path, uint32_t mode, uint64_t size, uint64_t blocks);
static const struct fake_entry *entry_named(const struct fake_entry *entries, size_t count, const char *name);
static void *open_thread(void *argument);
static void test_listing(const char *base);
static void test_fifty_thousand(const char *base);
static void test_unsettled_is_what_opens(const char *base);
static void test_release_and_open_cross(const char *base);
static unsigned char *pattern(uint64_t size, unsigned seed);
static int read_range(struct fake_file *file, uint64_t offset, uint64_t length, const unsigned char *want);
static int read_all(struct fake_file *file, const unsigned char *want);
static int drain(struct fake_file *file);
static void add_fault(struct cl_model *model, enum cl_model_fault_kind kind, unsigned outcome, uint64_t at, int delay_ms, int64_t advance_ms);
static void put_big(struct cl_model *model, const char *name, const unsigned char *bytes, uint64_t size, char id[128]);
static void expect_no_copy(struct env *env, const char *id);
static int fetch_word(struct env *env, const char *word);
static void *reader_thread(void *argument);
static void send_changes(struct env *env);
static void write_change(struct env *env, const char *id, const char *name, const unsigned char *bytes, uint64_t size);
static void expect_not_a_payload(struct env *env, struct fake_file *file);
static void learn_speed(struct env *env, struct cl_model *model);
static void test_read_ways(const char *base);
static void trickle_reads(struct cl_model *model, int64_t trickle_ms, int delay_ms);
static void test_slow_line(const char *base);
static void test_changed_while_fetching(const char *base);
static void test_wrong_bytes(const char *base);
static void test_sending_and_read(const char *base);
static void test_moved_while_open(const char *base);
struct whole;
static void whole_done(void *context, int error);
static void whole_start(struct whole *whole);
static int whole_calls(struct whole *whole);
static int whole_end(struct whole *whole);
static unsigned reads_of(struct cl_model *model);
static void expect_whole_copy(struct env *env, const char *id);
static void test_read_ahead(const char *base);
static void test_whole(const char *base);
static long memory_line(const char *name);
static void test_one_gibibyte(const char *base);
static void run_alone(const char *base, const char *group);
struct asking;
static void asking_start(void);
static unsigned asking_begun(void);
static unsigned asking_done(void);
static unsigned asking_failed(void);
static int asking_begin(void *context, struct cl_fetch *fetch, const char *object);
static void asking_ended(void *context, int error);
static void put_small(struct cl_model *model, unsigned count, char (*ids)[128]);
static void asks_of(struct env *env, char (*ids)[128], unsigned count, struct cl_fetch_ask *asks);
static int until_done(unsigned want);
static long open_files(void);
static void test_asked_many(const char *base);
static void test_asked_queue(const char *base);
static void test_asked_beside_program(const char *base);
static void test_asked_closed(const char *base);
static void gate_reads(struct cl_model *model, int gate);
static void pass_reads(struct cl_model *model, unsigned count);
static struct cl_fetch_batch batch_of(struct env *env);
static void expect_batch(struct env *env, uint64_t files, uint64_t all, uint64_t total, int line);
static void until_batch(struct env *env, uint64_t files, uint64_t all, uint64_t total, int line);
static void expect_no_batch(struct env *env, int line);
static size_t rows_of(struct env *env, struct cl_fetch_row **rows);
static size_t row_count_of(struct env *env);
static int until_calls(struct whole *wholes, unsigned count, int want);
static uint64_t put_sized(struct cl_model *model, char letter, unsigned count, uint64_t step, char (*ids)[128], uint64_t *sizes);
static uint64_t node_of(struct env *env, const char *id);
static void test_batch_counts(const char *base);
static void test_batch_denied(const char *base);
static void test_batch_open(const char *base);
static void test_batch_queue(const char *base);
static void test_batch_flow(const char *base);
static void test_batch_again(const char *base);

/* The monotonic clock in milliseconds, ahead by what the tests added. */
static int64_t
test_mono(void)
{
	struct timespec now;
	int64_t ahead;

	CHECK(clock_gettime(CLOCK_MONOTONIC, &now) == 0);
	(void)pthread_mutex_lock(&clock_lock);
	ahead = clock_ahead;
	(void)pthread_mutex_unlock(&clock_lock);
	return (int64_t)now.tv_sec * 1000LL + (int64_t)now.tv_nsec / 1000000LL + ahead;
}

/* Moves the tests' clock forward. */
static void
test_advance(
	int64_t delta_ms)
{
	(void)pthread_mutex_lock(&clock_lock);
	clock_ahead += delta_ms;
	(void)pthread_mutex_unlock(&clock_lock);
}

/* Opens an account the way the program does. */
static void
env_open(
	struct env *env,
	const char *base,
	const char *name,
	struct cl_model *model)
{
	struct cl_account_options options;
	struct userfs_options session_options;
	struct cl_fetch_options fetch_options;
	char path[1024];
	char rescue[1024];
	char database[1024];
	unsigned damaged;

	/* The account's directory and the ones the queue and the rescue use. */
	memset(env, 0, sizeof(*env));
	(void)snprintf(env->dir, sizeof(env->dir), "%s/%s", base, name);
	CHECK(mkdir(env->dir, 0700) == 0);
	(void)snprintf(path, sizeof(path), "%s/incoming", env->dir);
	CHECK(mkdir(path, 0700) == 0);
	(void)snprintf(path, sizeof(path), "%s/payload", env->dir);
	CHECK(mkdir(path, 0700) == 0);
	(void)snprintf(rescue, sizeof(rescue), "%s/rescue", env->dir);
	CHECK(mkdir(rescue, 0700) == 0);

	/* The database, the account, the queue. */
	(void)snprintf(database, sizeof(database), "%s/data.db", env->dir);
	damaged = 0U;
	CHECK(ol_db_open(database, OL_DB_WRITE, &env->db, &damaged) == 0);
	memset(&options, 0, sizeof(options));
	options.db = env->db;
	options.directory = env->dir;
	options.remote = &model->vtable;
	options.remote_ctx = model;
	options.root_id = model->root_id;
	options.now_mono = test_mono;
	model->advance_clock = test_advance;
	CHECK(cl_account_open(&options, &env->account) == 0);
	CHECK(cl_mount_new(env->account, &env->mount) == 0);
	CHECK(ol_queue_open(env->db, env->dir, damaged, cl_engine_queue_ops(), env->account, &env->queue) == 0);

	/* The store, its queue answered by the mount. */
	env->options.db = env->db;
	env->options.directory = env->dir;
	env->options.rescue = rescue;
	env->options.boot = "boot1";
	env->options.damaged = damaged;
	cl_mount_store_options(env->account, &env->options);
	CHECK(cl_store_open(&env->options, &env->store) == 0);
	CHECK(cl_store_recover(env->store, restored_none, NULL) == 0);
	CHECK(cl_account_attach(env->account, env->queue, env->store) == 0);

	/* The mount, served by the fake kernel. */
	memset(&session_options, 0, sizeof(session_options));
	session_options.directory = env->dir;
	session_options.name = "cloud";
	CHECK(userfs_session_open(&session_options, cl_mount_operations(), env->mount, &env->session) == 0);
	memset(&fetch_options, 0, sizeof(fetch_options));
	fetch_options.mount = env->mount;
	CHECK(cl_fetch_open(&fetch_options, &env->fetch) == 0);
	cl_mount_serving(env->mount, env->session, env->fetch);
	fake_run(env->session);
}

/* Closes an account. */
static void
env_close(
	struct env *env)
{
	cl_account_stop(env->account);
	fake_halt(env->session);
	cl_fetch_close(env->fetch);
	userfs_session_close(env->session);
	cl_mount_free(env->mount);
	cl_account_close(env->account);
	cl_store_close(env->store);
	ol_queue_close(env->queue);
	ol_db_close(env->db);
}

/* Brings the service's items into the tree. */
static void
env_round(
	struct env *env)
{
	struct ol_outcome outcome;
	int again;

	/* Rounds until the service has nothing more. */
	do {
		memset(&outcome, 0, sizeof(outcome));
		again = 0;
		CHECK(cl_engine_round(env->account, NULL, &again, &outcome) == 0);
		CHECK(outcome.kind == OL_DONE);
		ol_outcome_clear(&outcome);
	} while (again != 0);
}

/* No restored writes in these tests. */
static int
restored_none(
	void *context,
	const struct cl_write *write,
	char fresh[64],
	char name[256])
{
	(void)context;
	(void)write;
	(void)fresh;
	(void)name;
	return 0;
}

/* Writes every byte or fails the test. */
static void
write_all(
	int descriptor,
	const void *bytes,
	size_t length)
{
	const unsigned char *at;
	ssize_t done;

	at = bytes;
	while (length > 0U) {
		done = write(descriptor, at, length);
		CHECK(done > 0);
		at += done;
		length -= (size_t)done;
	}
}

/*
 * Queues new content of an object, as a finished write does, with a payload
 * file of 3 bytes and the SHA-256 given.
 */
static void
queue_content(
	struct env *env,
	const char *object,
	const char *parent,
	const char *name,
	const char *replaces,
	const char *sha256)
{
	struct cl_edit edit;
	char uuid[37];
	char path[1024];
	int descriptor;

	/* The payload file under its own name. */
	env->payloads++;
	(void)snprintf(uuid, sizeof(uuid), "00000000-0000-4000-8000-%012u", env->payloads);
	(void)snprintf(path, sizeof(path), "%s/payload/%s", env->dir, uuid);
	descriptor = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
	CHECK(descriptor >= 0);
	write_all(descriptor, "abc", 3U);
	CHECK(close(descriptor) == 0);

	/* The change, through the callback the store uses. */
	memset(&edit, 0, sizeof(edit));
	edit.op = CL_CONTENT;
	edit.parent = (char *)parent;
	edit.name = (char *)name;
	edit.replaces = (char *)replaces;
	edit.version = "q:x";
	edit.modified = -1;
	env->options.lock(env->options.context);
	CHECK(env->options.add(env->options.context, object, &edit, "q:base", uuid, 3ULL, sha256) == 0);
	env->options.unlock(env->options.context);
}

/* Queues a change without bytes. */
static void
queue_plain(
	struct env *env,
	const char *object,
	unsigned op,
	const char *parent,
	const char *name)
{
	struct ol_change change;
	struct cl_edit edit;
	uint64_t sequence;

	memset(&change, 0, sizeof(change));
	change.object = (char *)object;
	change.base = "q:base";
	memset(&edit, 0, sizeof(edit));
	edit.op = op;
	edit.parent = (char *)parent;
	edit.name = (char *)name;
	edit.modified = -1;
	sequence = 0ULL;
	cl_account_lock(env->account);
	CHECK(cl_engine_add(env->account, &change, &edit, &sequence) == 0);
	cl_account_unlock(env->account);
}

/*
 * Asks whether the bytes are waiting already and checks both answers.
 */
static void
ask(
	struct env *env,
	const char *object,
	const char *parent,
	const char *name,
	const char *replaces,
	const char *sha256,
	int waiting,
	int there,
	int line)
{
	struct cl_write write;
	int got_waiting;
	int got_there;
	int error;

	/* The write as a finished write would describe itself. */
	memset(&write, 0, sizeof(write));
	write.file = 1ULL;
	write.object = (char *)object;
	write.base = "q:base";
	write.parent = (char *)parent;
	write.name = (char *)name;
	write.replaces = (char *)replaces;

	got_waiting = -1;
	got_there = -1;
	env->options.lock(env->options.context);
	error = env->options.last(env->options.context, object, &write, sha256, &got_waiting, &got_there);
	env->options.unlock(env->options.context);

	/* Names the line of the table that failed. */
	if (error != 0 || got_waiting != waiting || got_there != there) {
		fprintf(stderr, "ask at line %d: error %d waiting %d (want %d) there %d (want %d)\n", line, error, got_waiting, waiting, got_there, there);
		exit(1);
	}
}

/* The digest: published values, pieces, a file, and a short file. */
static void
test_digest(
	const char *base)
{
	struct cl_digest *digest;
	char version[513];
	char sha256[65];
	char path[1024];
	int descriptor;
	int error;

	/* A 'q' digest given the bytes in two pieces. */
	CHECK(cl_digest_new('q', &digest) == 0);
	CHECK(cl_digest_add(digest, "a", 1U) == 0);
	CHECK(cl_digest_add(digest, "bc", 2U) == 0);
	CHECK(cl_digest_end(digest, version, sha256) == 0);
	CHECK(strcmp(version, "q:" QUICK_ABC) == 0);
	CHECK(strcmp(sha256, SHA_ABC) == 0);

	/* An 's' digest names the version with the SHA-256. */
	CHECK(cl_digest_new('s', &digest) == 0);
	CHECK(cl_digest_add(digest, "abc", 3U) == 0);
	CHECK(cl_digest_end(digest, version, sha256) == 0);
	CHECK(strcmp(version, "s:" SHA_ABC) == 0);
	CHECK(strcmp(sha256, SHA_ABC) == 0);

	/* No kind but these two. */
	digest = NULL;
	CHECK(cl_digest_new('e', &digest) == EINVAL);
	CHECK(digest == NULL);

	/* A file, and a file shorter than the size asked. */
	(void)snprintf(path, sizeof(path), "%s/abc", base);
	descriptor = open(path, O_RDWR | O_CREAT | O_EXCL, 0600);
	CHECK(descriptor >= 0);
	write_all(descriptor, "abc", 3U);
	error = -1;
	cl_digest_file_q(descriptor, 3ULL, NULL, version, sha256, &error);
	CHECK(error == 0);
	CHECK(strcmp(version, "q:" QUICK_ABC) == 0);
	CHECK(strcmp(sha256, SHA_ABC) == 0);
	error = -1;
	cl_digest_file_s(descriptor, 0ULL, NULL, version, sha256, &error);
	CHECK(error == 0);
	CHECK(strcmp(sha256, SHA_EMPTY) == 0);
	error = -1;
	cl_digest_file_q(descriptor, 4ULL, NULL, version, sha256, &error);
	CHECK(error == EIO);
	CHECK(close(descriptor) == 0);
}

/* The table of what the queue answers the store, and a finished write. */
static void
test_there_or_not(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct cl_write write;
	struct cl_store_result result;
	const struct cl_change *entry;
	struct ol_change change;
	char files[8][128];
	char folder_d[128];
	char folder_e[128];
	char name[32];
	const char *root;
	size_t at;
	int descriptor;
	int index;

	/* A service with two folders and some files, all seen by the tree. */
	cl_model_init(&model, 'q', 0, 0, 0U);
	root = model.root_id;
	CHECK(cl_model_mkdir(&model, root, "d", folder_d) == 0);
	CHECK(cl_model_mkdir(&model, root, "e", folder_e) == 0);
	for (index = 0; index < 8; index++) {
		(void)snprintf(name, sizeof(name), "f%d.txt", index);
		CHECK(cl_model_put_file(&model, root, name, "old", 3U, 1000, files[index]) == 0);
	}
	env_open(&env, base, "there", &model);
	env_round(&env);

	/* Nothing waits. */
	ask(&env, files[0], root, "f0.txt", "", SHA_ABC, 0, 0, __LINE__);

	/* The same bytes wait; other bytes do not count as there. */
	queue_content(&env, files[1], NULL, NULL, NULL, SHA_ABC);
	ask(&env, files[1], root, "f1.txt", "", SHA_ABC, 1, 1, __LINE__);
	ask(&env, files[1], root, "f1.txt", "", SHA_EMPTY, 1, 0, __LINE__);

	/* A newer content takes the older one's place. */
	queue_content(&env, files[1], NULL, NULL, NULL, SHA_EMPTY);
	ask(&env, files[1], root, "f1.txt", "", SHA_EMPTY, 1, 1, __LINE__);
	ask(&env, files[1], root, "f1.txt", "", SHA_ABC, 1, 0, __LINE__);

	/* A rename waiting after the content keeps the content's bytes. */
	queue_plain(&env, files[1], CL_MOVE, NULL, "r.txt");
	ask(&env, files[1], root, "r.txt", "", SHA_EMPTY, 1, 1, __LINE__);
	ask(&env, files[1], root, "f1.txt", "", SHA_EMPTY, 1, 0, __LINE__);

	/* Another name, another folder. */
	queue_content(&env, files[2], folder_d, "b.txt", NULL, SHA_ABC);
	ask(&env, files[2], folder_d, "b.txt", "", SHA_ABC, 1, 1, __LINE__);
	ask(&env, files[2], folder_d, "c.txt", "", SHA_ABC, 1, 0, __LINE__);
	ask(&env, files[2], folder_e, "b.txt", "", SHA_ABC, 1, 0, __LINE__);

	/* A thing that replaces another one. */
	queue_content(&env, files[3], root, "f3.txt", files[4], SHA_ABC);
	ask(&env, files[3], root, "f3.txt", "", SHA_ABC, 1, 0, __LINE__);
	ask(&env, files[3], root, "f3.txt", files[4], SHA_ABC, 1, 1, __LINE__);

	/* A removal waits, whatever came before it. */
	queue_content(&env, files[5], NULL, NULL, NULL, SHA_ABC);
	queue_plain(&env, files[5], CL_REMOVE, NULL, NULL);
	ask(&env, files[5], root, "f5.txt", "", SHA_ABC, 1, 0, __LINE__);

	/* A folder named by its "new-" id is the folder it became. */
	cl_account_lock(env.account);
	CHECK(cl_tree_became(env.account->tree, "new-11111111-1111-4111-8111-111111111111", folder_d) == 0);
	cl_account_unlock(env.account);
	queue_content(&env, files[6], "new-11111111-1111-4111-8111-111111111111", "n.txt", NULL, SHA_ABC);
	ask(&env, files[6], folder_d, "n.txt", "", SHA_ABC, 1, 1, __LINE__);
	ask(&env, files[6], folder_e, "n.txt", "", SHA_ABC, 1, 0, __LINE__);

	/* A new file finished through the store: its bytes are queued with both hashes. */
	descriptor = -1;
	memset(&write, 0, sizeof(write));
	CHECK(cl_store_create(env.store, "new-22222222-2222-4222-8222-222222222222", root, "new.txt", &descriptor, &write) == 0);
	write_all(descriptor, "abc", 3U);
	CHECK(close(descriptor) == 0);
	memset(&result, 0, sizeof(result));
	CHECK(cl_store_finish(env.store, write.file, 0, NULL, &result) == 0);
	CHECK(result.unchanged == 0);
	CHECK(result.made == CL_MAKE);
	cl_account_lock(env.account);
	at = 0U;
	CHECK(cl_order_of(env.account->order, result.object, &at, &entry) == 0);
	CHECK(entry->edit->op == CL_MAKE);
	CHECK(strcmp(entry->edit->version, "q:" QUICK_ABC) == 0);
	memset(&change, 0, sizeof(change));
	CHECK(ol_queue_next(env.queue, NULL, entry->seq - 1ULL, &change) == 0);
	CHECK(strcmp(change.payload_hash, SHA_ABC) == 0);
	CHECK(change.payload_size == 3ULL);
	ol_change_clear(&change);
	cl_account_unlock(env.account);
	cl_write_clear(&write);

	env_close(&env);
	cl_model_destroy(&model);
}

/* Reads the whole content and compares it with a string. */
static void
expect_read(
	struct fake_file *file,
	const char *want)
{
	char bytes[512];
	size_t got;

	got = 0U;
	CHECK(fake_read(file, 0U, bytes, sizeof(bytes), &got) == 0);
	CHECK(got == strlen(want));
	CHECK(memcmp(bytes, want, got) == 0);
}

/* Checks the attributes a path shows. */
static void
expect_stat(
	struct env *env,
	const char *path,
	uint32_t mode,
	uint64_t size,
	uint64_t blocks)
{
	struct userfs_attr attr;

	CHECK(fake_stat(env->session, path, &attr) == 0);
	if (attr.mode != mode || attr.size != size || attr.blocks != blocks) {
		fprintf(stderr, "stat %s: mode %o size %llu blocks %llu\n", path, attr.mode, (unsigned long long)attr.size, (unsigned long long)attr.blocks);
		exit(1);
	}
}

/* The entry of a list with a name, or NULL. */
static const struct fake_entry *
entry_named(
	const struct fake_entry *entries,
	size_t count,
	const char *name)
{
	size_t index;

	for (index = 0U; index < count; index++) {
		if (strcmp(entries[index].name, name) == 0)
			return &entries[index];
	}
	return NULL;
}

/* Lists, attributes, links, names given by the tree, and old numbers. */
static void
test_listing(
	const char *base)
{
	static const char doc_text[] = "[InternetShortcut]\r\nURL=https://example.com/d\r\n";
	static const char page_text[] = "[InternetShortcut]\r\nURL=https://drive.google.com/\r\n";
	struct cl_model model;
	struct env env;
	struct fake_entry *entries;
	const struct fake_entry *entry;
	struct fake_file *file;
	struct userfs_attr attr;
	struct userfs_attr top;
	char id[128];
	char folder[128];
	char a_id[128];
	size_t count;
	size_t index;
	size_t aliases;
	uint64_t old_node;
	int tries;
	int error;

	cl_model_init(&model, 'q', 0, 1, 0U);
	CHECK(strcmp(model.vtable.name, "Google Drive") == 0);
	CHECK(cl_model_put_file(&model, model.root_id, "a.txt", "hello", 5U, 1000, a_id) == 0);
	CHECK(cl_model_mkdir(&model, model.root_id, "d", folder) == 0);
	CHECK(cl_model_put_file(&model, folder, "x.txt", "x", 1U, 1000, id) == 0);
	CHECK(cl_model_put_file(&model, model.root_id, "dup.txt", "1", 1U, 1000, id) == 0);
	CHECK(cl_model_put_file(&model, model.root_id, "dup.txt", "2", 1U, 1000, id) == 0);
	CHECK(cl_model_put_file(&model, model.root_id, "x/y", "s", 1U, 1000, id) == 0);
	CHECK(cl_model_put_file(&model, model.root_id, "Doc", "", 0U, 1000, id) == 0);
	CHECK(cl_model_set_kind(&model, id, CL_DOCUMENT, "https://example.com/d", 0) == 0);
	CHECK(cl_model_put_file(&model, model.root_id, "Short", "", 0U, 1000, id) == 0);
	CHECK(cl_model_set_kind(&model, id, CL_SHORTCUT, "https://example.com/\r\nIconFile=x", 0) == 0);
	CHECK(cl_model_put_file(&model, model.root_id, "ro.txt", "ab", 2U, 1000, id) == 0);
	CHECK(cl_model_set_kind(&model, id, CL_FILE, NULL, 1) == 0);
	env_open(&env, base, "listing", &model);
	env_round(&env);

	/* The list: eight names, no "." and "..". */
	CHECK(fake_list(env.session, "", &entries, &count) == 0);
	CHECK(count == 8U);
	entry = entry_named(entries, count, "d");
	CHECK(entry != NULL && entry->type == S_IFDIR);
	entry = entry_named(entries, count, "a.txt");
	CHECK(entry != NULL && entry->type == S_IFREG);
	CHECK(entry_named(entries, count, "x_y") != NULL);
	CHECK(entry_named(entries, count, "Doc.url") != NULL);
	CHECK(entry_named(entries, count, "Short.url") != NULL);
	CHECK(entry_named(entries, count, "ro.txt") != NULL);
	CHECK(entry_named(entries, count, "dup.txt") != NULL);

	/* The second file of the same name: "dup (....).txt" with four characters of its id's hash. */
	aliases = 0U;
	for (index = 0U; index < count; index++) {
		if (strncmp(entries[index].name, "dup (", 5U) == 0 && strlen(entries[index].name) == 14U &&
		    strcmp(entries[index].name + 9, ").txt") == 0)
			aliases++;
	}
	CHECK(aliases == 1U);
	free(entries);

	/* Attributes: nothing is here yet, so no file has a block. */
	CHECK(fake_stat(env.session, "", &top) == 0);
	CHECK(top.node == 1U && top.mode == (S_IFDIR | 0700U));
	expect_stat(&env, "a.txt", S_IFREG | 0600U, 5U, 0U);
	expect_stat(&env, "d", S_IFDIR | 0700U, 0U, 0U);
	expect_stat(&env, "ro.txt", S_IFREG | 0400U, 2U, 0U);
	CHECK(fake_stat(env.session, "a.txt", &attr) == 0);
	CHECK(attr.mtime == 1000 && attr.atime == 1000 && attr.ctime == 1000 && attr.nlink == 1U);
	CHECK(fake_stat(env.session, "d", &attr) == 0);
	CHECK(attr.nlink == 2U);
	CHECK(fake_stat(env.session, "d/..", &attr) == 0);
	CHECK(attr.node == 1U);
	CHECK(fake_stat(env.session, "..", &attr) == 0);
	CHECK(attr.node == 1U);
	CHECK(fake_stat(env.session, "d/x.txt", &attr) == 0);
	CHECK(fake_stat(env.session, "nothing", &attr) == ENOENT);
	CHECK(fake_stat(env.session, "a.txt/x", &attr) == ENOTDIR);
	CHECK(fake_getattr(env.session, 999999999ULL, &attr) == ESTALE);

	/* A document and a shortcut: small read-only files, read without the service. */
	expect_stat(&env, "Doc.url", S_IFREG | 0400U, sizeof(doc_text) - 1U, 1U);
	expect_stat(&env, "Short.url", S_IFREG | 0400U, sizeof(page_text) - 1U, 1U);
	CHECK(fake_open(env.session, "Doc.url", 0U, &file) == 0);
	CHECK(fake_present(file) == 1);
	expect_read(file, doc_text);
	fake_close(file);
	CHECK(fake_open(env.session, "Short.url", 0U, &file) == 0);
	expect_read(file, page_text);
	fake_close(file);
	CHECK(model.read_count == 0U);

	/* A document is its URL: it cannot be emptied. */
	CHECK(fake_open(env.session, "Doc.url", USERFS_OPEN_TRUNCATE, &file) == EPERM);

	/* A file with no bytes here: a file with holes of the full size. */
	CHECK(fake_open(env.session, "a.txt", 0U, &file) == 0);
	CHECK(fake_present(file) == 0);
	CHECK(fake_size(file) == 5U);
	old_node = fake_node(file);
	expect_stat(&env, "a.txt", S_IFREG | 0600U, 5U, 0U);

	/* Changed at the service while open: the name gets a new number, the old one still answers. */
	CHECK(cl_model_update_file(&model, a_id, "bigger one", 10U, 2000) == 0);
	env_round(&env);
	CHECK(fake_stat(env.session, "a.txt", &attr) == 0);
	CHECK(attr.node != old_node && attr.size == 10U);
	CHECK(fake_getattr(env.session, old_node, &attr) == 0);
	CHECK(attr.size == 5U && attr.mtime == 1000);
	fake_close(file);

	/* After the RELEASE the old number is stale. */
	error = 0;
	for (tries = 0; tries < 200 && error != ESTALE; tries++) {
		error = fake_getattr(env.session, old_node, &attr);
		(void)usleep(10000U);
	}
	CHECK(error == ESTALE);

	env_close(&env);
	cl_model_destroy(&model);
}

/* A folder of 50,000 names is listed within a second. */
static void
test_fifty_thousand(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct fake_entry *entries;
	struct cl_item item;
	struct timespec before;
	struct timespec after;
	char folder[128];
	char id[32];
	char name[32];
	size_t count;
	unsigned index;
	double seconds;

	cl_model_init(&model, 'q', 0, 0, 0U);
	CHECK(cl_model_mkdir(&model, model.root_id, "big", folder) == 0);
	env_open(&env, base, "fifty", &model);
	env_round(&env);

	/* The items are put straight into the tree: the sync of them is not what is timed. */
	cl_account_lock(env.account);
	for (index = 0U; index < 50000U; index++) {
		(void)snprintf(id, sizeof(id), "item-%05u", index);
		(void)snprintf(name, sizeof(name), "f%05u", index);
		memset(&item, 0, sizeof(item));
		item.parent = folder;
		item.name = name;
		item.version = "q:v";
		item.kind = CL_FILE;
		item.size = 1U;
		CHECK(cl_tree_put(env.account->tree, id, &item, NULL, 0U, NULL) == 0);
	}
	cl_account_unlock(env.account);

	CHECK(clock_gettime(CLOCK_MONOTONIC, &before) == 0);
	CHECK(fake_list(env.session, "big", &entries, &count) == 0);
	CHECK(clock_gettime(CLOCK_MONOTONIC, &after) == 0);
	CHECK(count == 50000U);
	CHECK(entry_named(entries, count, "f00000") != NULL);
	CHECK(entry_named(entries, count, "f49999") != NULL);
	free(entries);
	seconds = (double)(after.tv_sec - before.tv_sec) + (double)(after.tv_nsec - before.tv_nsec) / 1e9;
	printf("cloud-read: 50000 names listed in %.3f s\n", seconds);
	CHECK(seconds < 1.0);

	env_close(&env);
	cl_model_destroy(&model);
}

/* A write that is not settled is what opens, not the service's bytes. */
static void
test_unsettled_is_what_opens(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct cl_write as;
	struct cl_write write;
	struct cl_write again;
	struct cl_seen seen;
	struct fake_file *file;
	char id[128];
	char version[513];
	int descriptor;
	int tries;
	int error;

	cl_model_init(&model, 'q', 0, 0, 0U);
	CHECK(cl_model_put_file(&model, model.root_id, "w.txt", "remote", 6U, 1000, id) == 0);
	env_open(&env, base, "unsettled", &model);
	env_round(&env);

	/* A write of a file at the service, not finished. */
	cl_account_lock(env.account);
	CHECK(cl_tree_get(env.account->tree, id, &seen) == 0);
	(void)snprintf(version, sizeof(version), "%s", seen.version);
	cl_account_unlock(env.account);
	memset(&as, 0, sizeof(as));
	as.object = id;
	as.base = version;
	as.parent = model.root_id;
	as.name = "w.txt";
	as.modified = -1;
	descriptor = -1;
	CHECK(cl_store_truncate(env.store, &as, &descriptor, &write) == 0);
	write_all(descriptor, "changed", 7U);
	CHECK(close(descriptor) == 0);

	/* Not open or open: the written file's size, the one an OPEN hands out. */
	expect_stat(&env, "w.txt", S_IFREG | 0600U, 7U, 1U);
	CHECK(fake_open(env.session, "w.txt", 0U, &file) == 0);
	CHECK(fake_present(file) == 1);
	CHECK(fake_size(file) == 7U);
	expect_stat(&env, "w.txt", S_IFREG | 0600U, 7U, 1U);
	expect_read(file, "changed");
	fake_close(file);
	cl_write_clear(&write);

	/* Closed, it is settled: the change waits, and the size stays. */
	for (tries = 0; tries < 500; tries++) {
		error = cl_store_write_of(env.store, id, &again);
		if (error == ENOENT)
			break;
		CHECK(error == 0);
		cl_write_clear(&again);
		expect_stat(&env, "w.txt", S_IFREG | 0600U, 7U, 1U);
		(void)usleep(10000U);
	}
	CHECK(error == ENOENT);
	expect_stat(&env, "w.txt", S_IFREG | 0600U, 7U, 1U);

	/* A new file not at the service at all. */
	descriptor = -1;
	CHECK(cl_store_create(env.store, "new-33333333-3333-4333-8333-333333333333", model.root_id, "made.txt", &descriptor, &write) == 0);
	write_all(descriptor, "local bytes", 11U);
	CHECK(close(descriptor) == 0);
	cl_write_clear(&write);
	CHECK(fake_open(env.session, "made.txt", 0U, &file) == 0);
	expect_read(file, "local bytes");
	fake_close(file);
	CHECK(model.read_count == 0U);

	env_close(&env);
	cl_model_destroy(&model);
}

/* Bytes that differ everywhere, so that a wrong place shows. */
static unsigned char *
pattern(
	uint64_t size,
	unsigned seed)
{
	unsigned char *bytes;
	uint64_t index;

	bytes = malloc((size_t)size);
	CHECK(bytes != NULL);
	for (index = 0ULL; index < size; index++)
		bytes[index] = (unsigned char)(index * 31ULL + (index >> 16) * 7ULL + seed);
	return bytes;
}

/* Reads a range and compares it; the errno of a failed read. */
static int
read_range(
	struct fake_file *file,
	uint64_t offset,
	uint64_t length,
	const unsigned char *want)
{
	unsigned char *bytes;
	size_t got;
	int error;

	bytes = malloc((size_t)length);
	CHECK(bytes != NULL);
	got = 0U;
	error = fake_read(file, offset, bytes, (size_t)length, &got);
	if (error == 0) {
		CHECK(got == (size_t)length);
		CHECK(memcmp(bytes, want + offset, (size_t)length) == 0);
	}
	free(bytes);
	return error;
}

/* Reads a whole file in pieces, as cp does; the errno of the first failure. */
static int
read_all(
	struct fake_file *file,
	const unsigned char *want)
{
	uint64_t size;
	uint64_t offset;
	uint64_t length;
	int error;

	size = fake_size(file);
	for (offset = 0ULL; offset < size; offset += length) {
		length = MEBIBYTE;
		if (size - offset < length)
			length = size - offset;
		error = read_range(file, offset, length, want);
		if (error != 0)
			return error;
	}
	return 0;
}

/* Reads a whole file without looking at it; the errno of the first failure. */
static int
drain(
	struct fake_file *file)
{
	unsigned char *bytes;
	uint64_t size;
	uint64_t offset;
	size_t got;
	int error;

	bytes = malloc((size_t)MEBIBYTE);
	CHECK(bytes != NULL);
	size = fake_size(file);
	error = 0;
	for (offset = 0ULL; offset < size && error == 0; offset += MEBIBYTE) {
		got = 0U;
		error = fake_read(file, offset, bytes, (size_t)MEBIBYTE, &got);
	}
	free(bytes);
	return error;
}

/* One fault of the next read call. */
static void
add_fault(
	struct cl_model *model,
	enum cl_model_fault_kind kind,
	unsigned outcome,
	uint64_t at,
	int delay_ms,
	int64_t advance_ms)
{
	struct cl_model_fault fault;

	memset(&fault, 0, sizeof(fault));
	fault.active = 1;
	fault.op_filter = 8;
	fault.kind = kind;
	fault.outcome_kind = outcome;
	fault.cut_mid_bytes = at;
	fault.delay_ms = delay_ms;
	fault.advance_mono_ms = advance_ms;
	cl_model_add_fault(model, &fault);
}

/* Puts a file into the top of the service. */
static void
put_big(
	struct cl_model *model,
	const char *name,
	const unsigned char *bytes,
	uint64_t size,
	char id[128])
{
	CHECK(cl_model_put_file(model, model->root_id, name, bytes, (size_t)size, 1000, id) == 0);
}

/* The store holds no copy of an object, once the RELEASE has been served. */
static void
expect_no_copy(
	struct env *env,
	const char *id)
{
	struct cl_copy copy;
	unsigned waited;
	int error;

	for (waited = 0U; waited < 500U; waited++) {
		error = cl_store_copy(env->store, id, &copy);
		if (error == ENOENT)
			return;
		CHECK(error == 0);
		cl_copy_clear(&copy);
		(void)usleep(10000U);
	}
	CHECK(!"a copy was kept");
}

/* 1 when the account's list of failed downloads names a word. */
static int
fetch_word(
	struct env *env,
	const char *word)
{
	size_t index;
	int found;

	found = 0;
	cl_account_lock(env->account);
	for (index = 0U; index < env->account->fetch_fail_count; index++) {
		if (strcmp(env->account->fetch_fails[index].word, word) == 0)
			found = 1;
	}
	cl_account_unlock(env->account);
	return found;
}

/* One program that reads the same place of an open file. */
struct reading {
	struct fake_file *file;
	const unsigned char *want;
	int error;
};

/* Reads a MiB at 9 MiB. */
static void *
reader_thread(
	void *argument)
{
	struct reading *reading;

	reading = argument;
	reading->error = read_range(reading->file, 0ULL, MEBIBYTE, reading->want);
	return NULL;
}

/* Sends every change that waits, without waiting for its timer. */
static void
send_changes(
	struct env *env)
{
	char cursor[OL_DB_KEY_MAX + 1U];
	char key[OL_DB_KEY_MAX + 1U];
	struct ol_batch *batch;
	struct ol_change change;
	int64_t next_time;
	int has_cursor;
	int unreadable;
	int dirty;
	int again;

	do {
		test_advance(15000LL);
		ol_queue_lock(env->queue);
		CHECK(ol_batch_new(&batch) == 0);
		has_cursor = 0;
		dirty = 0;
		while (ol_db_next(env->db, "q/", has_cursor != 0 ? cursor : NULL, key, sizeof(key)) == 0) {
			(void)snprintf(cursor, sizeof(cursor), "%s", key);
			has_cursor = 1;
			memset(&change, 0, sizeof(change));
			unreadable = 0;
			if (ol_queue_db_read_change(env->db, key, &change, &unreadable) == 0 && unreadable == 0 &&
			    change.state == OL_CHANGE_WAITING && change.next_time > 0) {
				change.next_time = 0;
				CHECK(ol_queue_db_put_change(batch, &change) == 0);
				dirty = 1;
			}
			ol_change_clear(&change);
		}
		if (dirty != 0) {
			CHECK(ol_db_commit(env->db, batch) == 0);
			ol_queue_note_db_commit_locked(env->queue);
		}
		ol_batch_free(batch);
		ol_queue_unlock(env->queue);
		next_time = 0;
		again = 0;
		CHECK(cl_engine_sender_step(env->account, NULL, &next_time, &again) == 0);
	} while (again != 0);
}

/* A program's write of a file at the service, finished and not sent yet. */
static void
write_change(
	struct env *env,
	const char *id,
	const char *name,
	const unsigned char *bytes,
	uint64_t size)
{
	struct cl_write as;
	struct cl_write write;
	struct cl_store_result result;
	struct cl_seen seen;
	char version[513];
	char root[1025];
	int descriptor;

	cl_account_lock(env->account);
	CHECK(cl_tree_get(env->account->tree, id, &seen) == 0);
	(void)snprintf(version, sizeof(version), "%s", seen.version);
	(void)snprintf(root, sizeof(root), "%s", env->account->root_id);
	cl_account_unlock(env->account);
	memset(&as, 0, sizeof(as));
	as.object = (char *)id;
	as.base = version;
	as.parent = root;
	as.name = (char *)name;
	as.modified = -1;
	descriptor = -1;
	CHECK(cl_store_truncate(env->store, &as, &descriptor, &write) == 0);
	write_all(descriptor, bytes, (size_t)size);
	CHECK(close(descriptor) == 0);
	CHECK(cl_store_finish(env->store, write.file, 0, NULL, &result) == 0);
	cl_write_clear(&write);
}

/* The file handed over is none of the payloads. */
static void
expect_not_a_payload(
	struct env *env,
	struct fake_file *file)
{
	struct stat given;
	struct stat info;
	struct dirent *entry;
	DIR *directory;
	char path[1024];
	unsigned files;

	CHECK(fstat(fake_descriptor(file), &given) == 0);
	(void)snprintf(path, sizeof(path), "%s/payload", env->dir);
	directory = opendir(path);
	CHECK(directory != NULL);
	files = 0U;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		if (entry->d_name[0] == '.')
			continue;
		(void)snprintf(path, sizeof(path), "%s/payload/%s", env->dir, entry->d_name);
		CHECK(stat(path, &info) == 0);
		CHECK(info.st_dev != given.st_dev || info.st_ino != given.st_ino);
		files++;
	}
	CHECK(closedir(directory) == 0);
	CHECK(files == 1U);
}

/* Reads a small file first, so that the fetcher knows the line is fast and asks for whole chunks. */
static void
learn_speed(
	struct env *env,
	struct cl_model *model)
{
	struct fake_file *file;
	unsigned char *bytes;
	unsigned reads;

	reads = reads_of(model);
	bytes = pattern(MEBIBYTE, 9U);
	CHECK(fake_open(env->session, "speed.bin", 0U, &file) == 0);
	CHECK(read_all(file, bytes) == 0);
	fake_close(file);
	CHECK(reads_of(model) == reads + 1U);
	free(bytes);
}

/* Reading from the head, here and there, by many at once, and through faults. */
static void
test_read_ways(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct fake_file *file;
	struct reading readings[8];
	pthread_t threads[8];
	unsigned char *big;
	unsigned char *other;
	unsigned char *speed;
	char id[128];
	unsigned index;
	unsigned reads;

	cl_model_init(&model, 'q', 0, 0, 0U);
	big = pattern(BIG_SIZE, 1U);
	other = pattern(9ULL * MEBIBYTE, 2U);
	put_big(&model, "big.bin", big, BIG_SIZE, id);
	put_big(&model, "jump.bin", big, BIG_SIZE, id);
	put_big(&model, "same.bin", other, 9ULL * MEBIBYTE, id);
	put_big(&model, "cut.bin", other, 9ULL * MEBIBYTE, id);
	put_big(&model, "short.bin", other, 9ULL * MEBIBYTE, id);
	put_big(&model, "slow.bin", other, MEBIBYTE, id);
	put_big(&model, "who.bin", other, MEBIBYTE, id);
	put_big(&model, "none.bin", NULL, 0ULL, id);
	speed = pattern(MEBIBYTE, 9U);
	put_big(&model, "speed.bin", speed, MEBIBYTE, id);
	free(speed);
	env_open(&env, base, "ways", &model);
	env_round(&env);
	learn_speed(&env, &model);

	/* From the head: three chunks of at most 8 MiB, then the copy. */
	reads = model.read_count;
	CHECK(fake_open(env.session, "big.bin", 0U, &file) == 0);
	CHECK(fake_present(file) == 0);
	CHECK(read_all(file, big) == 0);
	CHECK(model.read_count == reads + 3U);
	fake_close(file);
	CHECK(fake_open(env.session, "big.bin", 0U, &file) == 0);
	CHECK(fake_present(file) == 1);
	CHECK(read_all(file, big) == 0);
	CHECK(model.read_count == reads + 3U);
	fake_close(file);
	/* 20 MiB and 12345 bytes are 40961 blocks of 512, and 24 more. */
	expect_stat(&env, "big.bin", S_IFREG | 0600U, BIG_SIZE, 40985U);

	/* Here and there: 15 to 20 MiB, 0 to 8, 10 to 15, then what is left. */
	reads = model.read_count;
	CHECK(fake_open(env.session, "jump.bin", 0U, &file) == 0);
	CHECK(read_range(file, 15ULL * MEBIBYTE, 4096ULL, big) == 0);
	CHECK(read_range(file, 0ULL, 4096ULL, big) == 0);
	CHECK(read_range(file, 10ULL * MEBIBYTE, 4096ULL, big) == 0);
	CHECK(model.read_count == reads + 3U);
	CHECK(read_all(file, big) == 0);
	fake_close(file);

	/* Eight at once at the same place: one transfer serves them. */
	reads = model.read_count;
	CHECK(fake_open(env.session, "same.bin", 0U, &file) == 0);
	add_fault(&model, CL_MODEL_FAULT_NONE, OL_DONE, 0ULL, 200, 0);
	for (index = 0U; index < 8U; index++) {
		readings[index].file = file;
		readings[index].want = other;
		CHECK(pthread_create(&threads[index], NULL, reader_thread, &readings[index]) == 0);
	}
	for (index = 0U; index < 8U; index++) {
		CHECK(pthread_join(threads[index], NULL) == 0);
		CHECK(readings[index].error == 0);
	}
	CHECK(model.read_count == reads + 1U);
	fake_close(file);

	/* A line that drops: unreachable now, and the next read goes on. */
	CHECK(fake_open(env.session, "cut.bin", 0U, &file) == 0);
	add_fault(&model, CL_MODEL_FAULT_CUT_MID, OL_OFFLINE, MEBIBYTE, 0, 0);
	CHECK(read_range(file, 0ULL, MEBIBYTE, other) == ENETUNREACH);
	CHECK(fetch_word(&env, "failing") == 0);
	CHECK(read_all(file, other) == 0);
	fake_close(file);

	/* Fewer bytes than asked: nothing more of this content. */
	CHECK(fake_open(env.session, "short.bin", 0U, &file) == 0);
	add_fault(&model, CL_MODEL_FAULT_CUT_MID, OL_DONE, MEBIBYTE, 0, 0);
	CHECK(read_range(file, 0ULL, MEBIBYTE, other) == EIO);
	CHECK(read_range(file, 0ULL, MEBIBYTE, other) == EIO);
	CHECK(fetch_word(&env, "failing") == 1);
	fake_close(file);
	CHECK(fake_open(env.session, "short.bin", 0U, &file) == 0);
	CHECK(read_all(file, other) == 0);
	fake_close(file);

	/* A service that sends nothing for a minute. */
	CHECK(fake_open(env.session, "slow.bin", 0U, &file) == 0);
	add_fault(&model, CL_MODEL_FAULT_NONE, OL_DONE, 0ULL, 20000, 61000);
	CHECK(read_range(file, 0ULL, MEBIBYTE, other) == ETIMEDOUT);
	CHECK(fetch_word(&env, "stalled") == 1);
	CHECK(read_all(file, other) == 0);
	CHECK(fetch_word(&env, "stalled") == 0);
	fake_close(file);

	/* A sign in that is gone. */
	CHECK(fake_open(env.session, "who.bin", 0U, &file) == 0);
	add_fault(&model, CL_MODEL_FAULT_OUTCOME, OL_SIGN_IN, 0ULL, 0, 0);
	CHECK(read_range(file, 0ULL, MEBIBYTE, other) == EACCES);
	CHECK(fetch_word(&env, "denied") == 1);
	fake_close(file);

	/* An empty file has every byte at once. */
	reads = model.read_count;
	CHECK(fake_open(env.session, "none.bin", 0U, &file) == 0);
	CHECK(fake_present(file) == 1);
	fake_close(file);
	CHECK(model.read_count == reads);

	free(big);
	free(other);
	env_close(&env);
	cl_model_destroy(&model);
}

/* The next read's bytes come slowly, for so long on the clock, and then none for delay_ms. */
static void
trickle_reads(
	struct cl_model *model,
	int64_t trickle_ms,
	int delay_ms)
{
	struct cl_model_fault fault;

	memset(&fault, 0, sizeof(fault));
	fault.active = 1;
	fault.op_filter = 8;
	fault.trickle_ms = trickle_ms;
	fault.delay_ms = delay_ms;
	cl_model_add_fault(model, &fault);
}

/* A line that brings a chunk in more than a minute is no stall while bytes come. */
static void
test_slow_line(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct fake_file *file;
	struct reading reading;
	pthread_t thread;
	unsigned char *bytes;
	unsigned char *longer;
	char id[128];
	int64_t before;
	int64_t now;
	unsigned reads;

	cl_model_init(&model, 'q', 0, 0, 0U);
	longer = pattern(9ULL * MEBIBYTE, 4U);
	put_big(&model, "long.bin", longer, 9ULL * MEBIBYTE, id);
	bytes = pattern(MEBIBYTE, 3U);
	put_big(&model, "steady.bin", bytes, MEBIBYTE, id);
	put_big(&model, "dried.bin", bytes, MEBIBYTE, id);
	env_open(&env, base, "slowly", &model);
	env_round(&env);

	/* 1 MiB at first; after two minutes for it, 128 KiB; after a fast chunk, up to 8 MiB again. */
	CHECK(fake_open(env.session, "long.bin", 0U, &file) == 0);
	trickle_reads(&model, 120000LL, 0);
	CHECK(read_range(file, 0ULL, 4096ULL, longer) == 0);
	CHECK(model.read_length == MEBIBYTE);
	CHECK(read_range(file, 4ULL * MEBIBYTE, 4096ULL, longer) == 0);
	CHECK(model.read_length == 131072ULL);
	CHECK(read_range(file, 6ULL * MEBIBYTE, 4096ULL, longer) == 0);
	CHECK(model.read_length == 3ULL * MEBIBYTE);
	CHECK(read_all(file, longer) == 0);
	fake_close(file);

	/* Two minutes, some bytes every half a minute: one transfer brings them. */
	reads = reads_of(&model);
	CHECK(fake_open(env.session, "steady.bin", 0U, &file) == 0);
	trickle_reads(&model, 120000LL, 0);
	CHECK(read_all(file, bytes) == 0);
	CHECK(model.read_count == reads + 1U);
	CHECK(fetch_word(&env, "stalled") == 0);
	fake_close(file);

	/* Bytes for two minutes, then none for a minute: the transfer is cancelled. */
	CHECK(fake_open(env.session, "dried.bin", 0U, &file) == 0);
	trickle_reads(&model, 120000LL, 20000);
	reading.file = file;
	reading.want = bytes;
	before = test_mono();
	CHECK(pthread_create(&thread, NULL, reader_thread, &reading) == 0);
	do {
		(void)usleep(10000U);
		now = test_mono();
	} while (now - before < 120000LL);
	(void)usleep(500000U);
	test_advance(61000LL);
	CHECK(pthread_join(thread, NULL) == 0);
	CHECK(reading.error == ETIMEDOUT);
	CHECK(fetch_word(&env, "stalled") == 1);

	/* The next read brings the file. */
	CHECK(read_all(file, bytes) == 0);
	CHECK(fetch_word(&env, "stalled") == 0);
	fake_close(file);

	free(longer);
	free(bytes);
	env_close(&env);
	cl_model_destroy(&model);
}

/* The service's file changes while it is read. */
static void
test_changed_while_fetching(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct fake_file *file;
	unsigned char *old;
	unsigned char *new;
	char id[128];
	char id2[128];
	unsigned reads;

	cl_model_init(&model, 'q', 0, 0, 0U);
	old = pattern(BIG_SIZE, 1U);
	new = pattern(BIG_SIZE, 9U);
	put_big(&model, "c.bin", old, BIG_SIZE, id);
	put_big(&model, "d.bin", old, BIG_SIZE, id2);
	env_open(&env, base, "changed", &model);
	env_round(&env);

	/* Within a minute of the look: the new bytes fail the hash at the end. */
	CHECK(fake_open(env.session, "c.bin", 0U, &file) == 0);
	CHECK(read_range(file, 0ULL, MEBIBYTE, old) == 0);
	CHECK(cl_model_update_file(&model, id, new, (size_t)BIG_SIZE, 2000) == 0);
	CHECK(read_range(file, 9ULL * MEBIBYTE, MEBIBYTE, new) == 0);
	CHECK(drain(file) == EIO);
	CHECK(drain(file) == EIO);
	fake_close(file);
	expect_no_copy(&env, id);

	/* After the next round the new version opens. */
	env_round(&env);
	CHECK(fake_open(env.session, "c.bin", 0U, &file) == 0);
	CHECK(read_all(file, new) == 0);
	fake_close(file);

	/* After a minute the look sees it before any byte is taken. */
	CHECK(fake_open(env.session, "d.bin", 0U, &file) == 0);
	CHECK(read_range(file, 0ULL, MEBIBYTE, old) == 0);
	CHECK(cl_model_update_file(&model, id2, new, (size_t)BIG_SIZE, 2000) == 0);
	test_advance(61000LL);
	reads = model.read_count;
	CHECK(read_range(file, 9ULL * MEBIBYTE, MEBIBYTE, new) == EIO);
	CHECK(model.read_count == reads);
	fake_close(file);
	expect_no_copy(&env, id2);

	free(old);
	free(new);
	env_close(&env);
	cl_model_destroy(&model);
}

/* One wrong byte anywhere: a program that reads all of the file gets an error. */
static void
test_wrong_bytes(
	const char *base)
{
	static const char hashes[] = { 'q', 's' };
	static const uint64_t places[] = { 3ULL * 1024ULL * 1024ULL, 19ULL * 1024ULL * 1024ULL };
	struct cl_model model;
	struct env env;
	struct fake_file *file;
	unsigned char *big;
	unsigned char *speed;
	char id[128];
	char name[16];
	char label[32];
	unsigned hash;
	unsigned place;

	big = pattern(BIG_SIZE, 3U);
	for (hash = 0U; hash < 2U; hash++) {
		cl_model_init(&model, hashes[hash], 0, 0, 0U);
		put_big(&model, "w0.bin", big, BIG_SIZE, id);
		put_big(&model, "w1.bin", big, BIG_SIZE, id);
		speed = pattern(MEBIBYTE, 9U);
		put_big(&model, "speed.bin", speed, MEBIBYTE, id);
		free(speed);
		(void)snprintf(label, sizeof(label), "wrong-%c", hashes[hash]);
		env_open(&env, base, label, &model);
		env_round(&env);
		learn_speed(&env, &model);
		for (place = 0U; place < 2U; place++) {
			(void)snprintf(name, sizeof(name), "w%u.bin", place);
			CHECK(fake_open(env.session, name, 0U, &file) == 0);
			if (place == 1U) {
				CHECK(read_range(file, 0ULL, 16ULL * MEBIBYTE, big) == 0);
			}
			add_fault(&model, CL_MODEL_FAULT_WRONG_BYTE, OL_DONE, places[place], 0, 0);
			CHECK(drain(file) == EIO);
			fake_close(file);
			CHECK(fake_open(env.session, name, 0U, &file) == 0);
			CHECK(fake_present(file) == 0);
			CHECK(read_all(file, big) == 0);
			fake_close(file);
		}
		env_close(&env);
		cl_model_destroy(&model);
	}

	/* A version without a hash: the item is looked at again before the end. */
	cl_model_init(&model, 'e', 0, 0, 0U);
	put_big(&model, "e.bin", big, BIG_SIZE, id);
	env_open(&env, base, "wrong-e", &model);
	env_round(&env);
	CHECK(fake_open(env.session, "e.bin", 0U, &file) == 0);
	CHECK(read_all(file, big) == 0);
	fake_close(file);
	env_close(&env);
	cl_model_destroy(&model);
	free(big);
}

/* A file whose bytes are not sent yet is read from them. */
static void
test_sending_and_read(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct fake_file *file;
	unsigned char *old;
	unsigned char *new;
	char id[128];
	char id2[128];

	cl_model_init(&model, 'q', 0, 0, 0U);
	old = pattern(MEBIBYTE, 4U);
	new = pattern(BIG_SIZE, 5U);
	put_big(&model, "s.bin", old, MEBIBYTE, id);
	put_big(&model, "h.bin", old, MEBIBYTE, id2);
	env_open(&env, base, "sending", &model);
	env_round(&env);

	/* Half read, closed, read again: nothing comes from the service. */
	write_change(&env, id2, "h.bin", new, BIG_SIZE);
	CHECK(fake_open(env.session, "h.bin", 0U, &file) == 0);
	CHECK(read_range(file, 0ULL, MEBIBYTE, new) == 0);
	fake_close(file);
	CHECK(fake_open(env.session, "h.bin", 0U, &file) == 0);
	CHECK(read_all(file, new) == 0);
	fake_close(file);
	CHECK(model.read_count == 0U);
	send_changes(&env);

	/* Half read, then sent, and the service rewrites it: the rest is what it was. */
	write_change(&env, id, "s.bin", new, BIG_SIZE);
	CHECK(fake_open(env.session, "s.bin", 0U, &file) == 0);
	CHECK(fake_size(file) == BIG_SIZE);
	expect_not_a_payload(&env, file);
	CHECK(read_range(file, 0ULL, MEBIBYTE, new) == 0);
	model.rewrite_bytes = 1;
	send_changes(&env);
	CHECK(read_all(file, new) == 0);
	fake_close(file);
	CHECK(model.read_count == 0U);

	free(old);
	free(new);
	env_close(&env);
	cl_model_destroy(&model);
}

/* A thing gets another id while it is open: the rest is asked by that id. */
static void
test_moved_while_open(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct fake_file *file;
	unsigned char *big;
	char id[128];
	char other[128];

	cl_model_init(&model, 'q', 0, 0, 0U);
	big = pattern(BIG_SIZE, 6U);
	put_big(&model, "m.bin", big, BIG_SIZE, id);
	put_big(&model, "n.bin", big, BIG_SIZE, other);
	env_open(&env, base, "moved", &model);
	env_round(&env);

	CHECK(fake_open(env.session, "m.bin", 0U, &file) == 0);
	CHECK(read_range(file, 0ULL, MEBIBYTE, big) == 0);
	CHECK(cl_model_trash(&model, id) == 0);
	cl_account_lock(env.account);
	env.account->hooks.moved(env.account->hooks.context, id, other);
	cl_account_unlock(env.account);
	CHECK(read_all(file, big) == 0);
	fake_close(file);

	free(big);
	env_close(&env);
	cl_model_destroy(&model);
}

/* How a whole file that was asked for ended. */
struct whole {
	pthread_mutex_t lock;
	int calls;
	int error;
};

/* The done of cl_fetch_whole. */
static void
whole_done(
	void *context,
	int error)
{
	struct whole *whole;

	whole = context;
	(void)pthread_mutex_lock(&whole->lock);
	whole->calls++;
	whole->error = error;
	(void)pthread_mutex_unlock(&whole->lock);
}

/* Starts counting. */
static void
whole_start(
	struct whole *whole)
{
	memset(whole, 0, sizeof(*whole));
	CHECK(pthread_mutex_init(&whole->lock, NULL) == 0);
}

/* How often done was called so far. */
static int
whole_calls(
	struct whole *whole)
{
	int calls;

	(void)pthread_mutex_lock(&whole->lock);
	calls = whole->calls;
	(void)pthread_mutex_unlock(&whole->lock);
	return calls;
}

/* Waits for done, which comes once; what it was told. */
static int
whole_end(
	struct whole *whole)
{
	unsigned waited;
	int calls;

	for (waited = 0U; waited < 3000U; waited++) {
		calls = whole_calls(whole);
		if (calls != 0)
			break;
		(void)usleep(10000U);
	}
	CHECK(whole_calls(whole) == 1);
	return whole->error;
}

/* The calls of read the service has had. */
static unsigned
reads_of(
	struct cl_model *model)
{
	unsigned reads;

	(void)pthread_mutex_lock(&model->lock);
	reads = model->read_count;
	(void)pthread_mutex_unlock(&model->lock);
	return reads;
}

/* The store's copy of an object is whole, once the fetcher has recorded it. */
static void
expect_whole_copy(
	struct env *env,
	const char *id)
{
	struct cl_copy copy;
	unsigned waited;
	int whole;

	whole = 0;
	for (waited = 0U; waited < 500U && whole == 0; waited++) {
		if (cl_store_copy(env->store, id, &copy) == 0) {
			whole = copy.ranges.whole != 0U;
			cl_copy_clear(&copy);
		}
		if (whole == 0)
			(void)usleep(10000U);
	}
	CHECK(whole != 0);
}

/* A program that reads on gets the next chunk before it asks. */
static void
test_read_ahead(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct fake_file *file;
	unsigned char *big;
	unsigned char *speed;
	char id[128];
	unsigned reads;
	unsigned waited;

	cl_model_init(&model, 'q', 0, 0, 0U);
	big = pattern(40ULL * MEBIBYTE, 7U);
	put_big(&model, "a.bin", big, 40ULL * MEBIBYTE, id);
	speed = pattern(MEBIBYTE, 9U);
	put_big(&model, "speed.bin", speed, MEBIBYTE, id);
	free(speed);
	env_open(&env, base, "ahead", &model);
	env_round(&env);
	learn_speed(&env, &model);
	reads = reads_of(&model);

	CHECK(fake_open(env.session, "a.bin", 0U, &file) == 0);
	CHECK(read_range(file, 0ULL, MEBIBYTE, big) == 0);
	CHECK(reads_of(&model) == reads + 1U);

	/* On from the end of the first chunk: that chunk, and one more ahead. */
	CHECK(read_range(file, 8ULL * MEBIBYTE, MEBIBYTE, big) == 0);
	for (waited = 0U; waited < 500U && reads_of(&model) < reads + 3U; waited++)
		(void)usleep(10000U);
	(void)usleep(200000U);
	CHECK(reads_of(&model) == reads + 3U);
	CHECK(read_range(file, 17ULL * MEBIBYTE, MEBIBYTE, big) == 0);
	CHECK(reads_of(&model) == reads + 3U);

	/* A jump reads nothing ahead. */
	CHECK(read_range(file, 33ULL * MEBIBYTE, MEBIBYTE, big) == 0);
	(void)usleep(200000U);
	CHECK(reads_of(&model) == reads + 4U);
	CHECK(read_all(file, big) == 0);
	fake_close(file);

	free(big);
	env_close(&env);
	cl_model_destroy(&model);
}

/* The user asks for whole files: not open, open, opened meanwhile, closed. */
static void
test_whole(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct fake_file *file;
	struct whole whole;
	struct whole other_whole;
	unsigned char *big;
	char id[128];
	char open_id[128];
	char adopted_id[128];
	char closed_id[128];
	char empty_id[128];
	char late_id[128];
	unsigned reads;

	cl_model_init(&model, 'q', 0, 0, 0U);
	big = pattern(BIG_SIZE, 8U);
	put_big(&model, "w.bin", big, BIG_SIZE, id);
	put_big(&model, "o.bin", big, BIG_SIZE, open_id);
	put_big(&model, "p.bin", big, BIG_SIZE, adopted_id);
	put_big(&model, "q.bin", big, BIG_SIZE, closed_id);
	put_big(&model, "z.bin", NULL, 0ULL, empty_id);
	put_big(&model, "l.bin", big, BIG_SIZE, late_id);
	env_open(&env, base, "whole", &model);
	env_round(&env);

	/* Not open: three chunks, the copy whole, and the program then reads it. */
	whole_start(&whole);
	CHECK(cl_fetch_whole(env.fetch, id, whole_done, &whole) == 0);
	CHECK(whole_end(&whole) == 0);
	CHECK(reads_of(&model) == 3U);
	expect_whole_copy(&env, id);
	CHECK(fake_open(env.session, "w.bin", 0U, &file) == 0);
	CHECK(fake_present(file) == 1);
	CHECK(read_all(file, big) == 0);
	fake_close(file);

	/* Asked again, and an empty file: nothing to bring. */
	reads = reads_of(&model);
	whole_start(&whole);
	CHECK(cl_fetch_whole(env.fetch, id, whole_done, &whole) == 0);
	CHECK(whole_end(&whole) == 0);
	whole_start(&whole);
	CHECK(cl_fetch_whole(env.fetch, empty_id, whole_done, &whole) == 0);
	CHECK(whole_end(&whole) == 0);
	CHECK(reads_of(&model) == reads);
	CHECK(cl_fetch_whole(env.fetch, "nothing", whole_done, &whole) == ENOENT);

	/* While a program has it open. */
	CHECK(fake_open(env.session, "o.bin", 0U, &file) == 0);
	CHECK(read_range(file, 0ULL, MEBIBYTE, big) == 0);
	whole_start(&whole);
	CHECK(cl_fetch_whole(env.fetch, open_id, whole_done, &whole) == 0);
	CHECK(whole_end(&whole) == 0);
	reads = reads_of(&model);
	CHECK(read_all(file, big) == 0);
	CHECK(reads_of(&model) == reads);
	fake_close(file);
	expect_whole_copy(&env, open_id);

	/* A program opens it while it is being fetched: the OPEN takes it over. */
	add_fault(&model, CL_MODEL_FAULT_NONE, OL_DONE, 0ULL, 300, 0);
	whole_start(&whole);
	CHECK(cl_fetch_whole(env.fetch, adopted_id, whole_done, &whole) == 0);
	(void)usleep(50000U);
	CHECK(fake_open(env.session, "p.bin", 0U, &file) == 0);
	CHECK(fake_present(file) == 0);
	CHECK(read_all(file, big) == 0);
	CHECK(whole_end(&whole) == 0);
	fake_close(file);
	expect_whole_copy(&env, adopted_id);

	/* The program closes it while the user's fetch goes on. */
	CHECK(fake_open(env.session, "q.bin", 0U, &file) == 0);
	add_fault(&model, CL_MODEL_FAULT_NONE, OL_DONE, 0ULL, 300, 0);
	whole_start(&whole);
	CHECK(cl_fetch_whole(env.fetch, closed_id, whole_done, &whole) == 0);
	whole_start(&other_whole);
	CHECK(cl_fetch_whole(env.fetch, closed_id, whole_done, &other_whole) == 0);
	fake_close(file);
	CHECK(whole_end(&whole) == 0);
	CHECK(whole_end(&other_whole) == 0);
	expect_whole_copy(&env, closed_id);

	/* Closing the account ends what is still waited for. */
	add_fault(&model, CL_MODEL_FAULT_NONE, OL_DONE, 0ULL, 30000, 0);
	whole_start(&whole);
	CHECK(cl_fetch_whole(env.fetch, late_id, whole_done, &whole) == 0);
	(void)usleep(50000U);
	CHECK(whole_calls(&whole) == 0);

	env_close(&env);
	CHECK(whole_calls(&whole) == 1);
	CHECK(whole.error == ECANCELED);
	free(big);
	cl_model_destroy(&model);
}

/* A line of /proc/self/status in KiB. */
static long
memory_line(
	const char *name)
{
	char line[256];
	FILE *status;
	long value;
	size_t length;

	status = fopen("/proc/self/status", "r");
	CHECK(status != NULL);
	length = strlen(name);
	value = -1L;
	while (fgets(line, sizeof(line), status) != NULL) {
		if (strncmp(line, name, length) == 0)
			value = strtol(line + length, NULL, 10);
	}
	CHECK(fclose(status) == 0);
	CHECK(value >= 0L);
	return value;
}

/* Reading 1 GiB takes no more than 64 MiB of memory. */
static void
test_one_gibibyte(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct fake_file *file;
	unsigned char *piece;
	unsigned char *content;
	unsigned char *bytes;
	char id[128];
	uint64_t size;
	uint64_t offset;
	uint64_t index;
	long before;
	long peak;
	size_t got;
	int descriptor;
	int error;
	unsigned waited;

	size = 1024ULL * MEBIBYTE;
	cl_model_init(&model, 's', 0, 0, 0U);
	content = pattern(size, 11U);
	put_big(&model, "g.bin", content, size, id);
	free(content);
	env_open(&env, base, "gibibyte", &model);
	env_round(&env);
	CHECK(fake_open(env.session, "g.bin", 0U, &file) == 0);
	piece = malloc((size_t)MEBIBYTE);
	bytes = malloc((size_t)MEBIBYTE);
	CHECK(piece != NULL && bytes != NULL);

	/* The peak counts from here: the service's copy is there already, and freed memory is given back. */
	(void)malloc_trim(0U);
	descriptor = open("/proc/self/clear_refs", O_WRONLY);
	CHECK(descriptor >= 0);
	CHECK(write(descriptor, "5", 1U) == 1);
	CHECK(close(descriptor) == 0);
	before = memory_line("VmRSS:");

	for (offset = 0ULL; offset < size; offset += MEBIBYTE) {
		got = 0U;
		CHECK(fake_read(file, offset, bytes, (size_t)MEBIBYTE, &got) == 0);
		CHECK(got == (size_t)MEBIBYTE);
		for (index = 0ULL; index < MEBIBYTE; index++)
			piece[index] = (unsigned char)((offset + index) * 31ULL + ((offset + index) >> 16) * 7ULL + 11U);
		CHECK(memcmp(bytes, piece, (size_t)MEBIBYTE) == 0);
	}
	peak = memory_line("VmHWM:");
	printf("cloud-read: 1 GiB read, peak %ld KiB over %ld KiB\n", peak - before, before);
	CHECK(peak - before <= 64L * 1024L);
	free(piece);
	free(bytes);
	fake_close(file);

	/* Gives the space back. */
	for (waited = 0U; waited < 500U; waited++) {
		error = cl_store_forget(env.store, id, 0U);
		if (error != EBUSY)
			break;
		(void)usleep(10000U);
	}
	CHECK(error == 0);
	env_close(&env);
	cl_model_destroy(&model);
}

/*
 * Runs one group in a process of its own, so that the memory other groups
 * have used does not hide what it uses.
 */
static void
run_alone(
	const char *base,
	const char *group)
{
	pid_t child;
	int status;

	(void)fflush(stdout);
	child = fork();
	CHECK(child >= 0);
	if (child == 0) {
		(void)execl("/proc/self/exe", "cloud-read", base, group, (char *)NULL);
		_exit(127);
	}
	CHECK(waitpid(child, &status, 0) == child);
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

/* What a thread that opens a file came back with. */
struct opening {
	struct userfs_session *session;
	const char *path;
	struct fake_file *file;
	int error;
	int done;
	pthread_mutex_t lock;
};

/* Opens a file and says when it did. */
static void *
open_thread(
	void *argument)
{
	struct opening *opening;
	struct fake_file *file;
	int error;

	opening = argument;
	file = NULL;
	error = fake_open(opening->session, opening->path, 0U, &file);
	(void)pthread_mutex_lock(&opening->lock);
	opening->file = file;
	opening->error = error;
	opening->done = 1;
	(void)pthread_mutex_unlock(&opening->lock);
	return NULL;
}

/* An OPEN that overtakes the RELEASE before it waits for it. */
static void
test_release_and_open_cross(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct fake_file *first;
	struct opening opening;
	pthread_t thread;
	char id[128];
	uint64_t content;
	int done;

	cl_model_init(&model, 'q', 0, 0, 0U);
	CHECK(cl_model_put_file(&model, model.root_id, "r.txt", "abc", 3U, 1000, id) == 0);
	env_open(&env, base, "cross", &model);
	env_round(&env);

	CHECK(fake_open(env.session, "r.txt", 0U, &first) == 0);
	content = fake_content(first);
	fake_hold_releases(env.session);
	fake_close(first);

	memset(&opening, 0, sizeof(opening));
	opening.session = env.session;
	opening.path = "r.txt";
	CHECK(pthread_mutex_init(&opening.lock, NULL) == 0);
	CHECK(pthread_create(&thread, NULL, open_thread, &opening) == 0);
	(void)usleep(200000U);
	(void)pthread_mutex_lock(&opening.lock);
	done = opening.done;
	(void)pthread_mutex_unlock(&opening.lock);
	CHECK(done == 0);
	fake_deliver_releases(env.session);
	CHECK(pthread_join(thread, NULL) == 0);
	CHECK(opening.error == 0);
	CHECK(fake_content(opening.file) != content);
	fake_close(opening.file);
	(void)pthread_mutex_destroy(&opening.lock);

	env_close(&env);
	cl_model_destroy(&model);
}

/* What the fetcher did with the files asked for (cl_fetch_ask). */
static struct asking {
	pthread_mutex_t lock;
	unsigned begun;			/* calls of begin */
	unsigned done;			/* ends told */
	unsigned failed;		/* ... with an error */
	int refuse;			/* begin answers ENOSPC once */
} asking = { PTHREAD_MUTEX_INITIALIZER, 0U, 0U, 0U, 0 };

/* Starts counting again. */
static void
asking_start(void)
{
	(void)pthread_mutex_lock(&asking.lock);
	asking.begun = 0U;
	asking.done = 0U;
	asking.failed = 0U;
	asking.refuse = 0;
	(void)pthread_mutex_unlock(&asking.lock);
}

/* How many times begin was called. */
static unsigned
asking_begun(void)
{
	unsigned begun;

	(void)pthread_mutex_lock(&asking.lock);
	begun = asking.begun;
	(void)pthread_mutex_unlock(&asking.lock);
	return begun;
}

/* How many fetches ended. */
static unsigned
asking_done(void)
{
	unsigned done;

	(void)pthread_mutex_lock(&asking.lock);
	done = asking.done;
	(void)pthread_mutex_unlock(&asking.lock);
	return done;
}

/* How many of them failed. */
static unsigned
asking_failed(void)
{
	unsigned failed;

	(void)pthread_mutex_lock(&asking.lock);
	failed = asking.failed;
	(void)pthread_mutex_unlock(&asking.lock);
	return failed;
}

/* The begin of cl_fetch_ask, as the control gives it: the file is asked for whole. */
static int
asking_begin(
	void *context,
	struct cl_fetch *fetch,
	const char *object)
{
	int refuse;
	int error;

	CHECK(strcmp((const char *)context, "acct") == 0);
	(void)pthread_mutex_lock(&asking.lock);
	asking.begun++;
	refuse = asking.refuse;
	asking.refuse = 0;
	(void)pthread_mutex_unlock(&asking.lock);
	if (refuse != 0)
		return ENOSPC;
	error = cl_fetch_whole(fetch, object, asking_ended, NULL);

	/* One that did not start, as when the fetcher closes meanwhile, is told no end. */
	if (error != 0) {
		(void)pthread_mutex_lock(&asking.lock);
		asking.begun--;
		(void)pthread_mutex_unlock(&asking.lock);
	}
	return error;
}

/* The end of one of them. */
static void
asking_ended(
	void *context,
	int error)
{
	(void)context;
	(void)pthread_mutex_lock(&asking.lock);
	asking.done++;
	if (error != 0)
		asking.failed++;
	(void)pthread_mutex_unlock(&asking.lock);
}

/* Small files of 5 bytes at the top of the service. */
static void
put_small(
	struct cl_model *model,
	unsigned count,
	char (*ids)[128])
{
	char name[32];
	unsigned i;

	for (i = 0U; i < count; i++) {
		(void)snprintf(name, sizeof(name), "s%03u.bin", i);
		CHECK(cl_model_put_file(model, model->root_id, name, "small", 5U, 1000, ids[i]) == 0);
	}
}

/* The nodes of the files, as cl_fetch_ask takes them. */
static void
asks_of(
	struct env *env,
	char (*ids)[128],
	unsigned count,
	struct cl_fetch_ask *asks)
{
	struct cl_seen seen;
	unsigned i;

	cl_account_lock(env->account);
	for (i = 0U; i < count; i++) {
		CHECK(cl_tree_get(env->account->tree, ids[i], &seen) == 0);
		asks[i].node = seen.node;
		asks[i].size = seen.size;
	}
	cl_account_unlock(env->account);
}

/* Waits until want fetches ended; 0 when they did not in time. */
static int
until_done(
	unsigned want)
{
	unsigned waited;

	for (waited = 0U; waited < 3000U; waited++) {
		if (asking_done() >= want)
			return 1;
		(void)usleep(10000U);
	}
	return 0;
}

/* How many files this process has open (the reading of the list itself counted too). */
static long
open_files(void)
{
	struct dirent *entry;
	DIR *list;
	long count;

	list = opendir("/proc/self/fd");
	CHECK(list != NULL);
	count = 0L;
	while ((entry = readdir(list)) != NULL) {
		if (entry->d_name[0] != '.')
			count++;
	}
	(void)closedir(list);
	return count;
}

/*
 * 200 files asked at once all come, with only a few open at a time: the
 * process may hold 40 more files than it did.
 */
static void
test_asked_many(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct cl_fetch_ask asks[200];
	static char ids[200][128];
	struct rlimit before;
	struct rlimit tight;
	long start;
	long most;
	unsigned waited;
	unsigned i;

	cl_model_init(&model, 'q', 0, 0, 0U);
	put_small(&model, 200U, ids);
	env_open(&env, base, "asked_many", &model);
	env_round(&env);
	asks_of(&env, ids, 200U, asks);
	asking_start();

	start = open_files();
	CHECK(getrlimit(RLIMIT_NOFILE, &before) == 0);
	tight = before;
	tight.rlim_cur = (rlim_t)start + 40U;
	CHECK(setrlimit(RLIMIT_NOFILE, &tight) == 0);
	CHECK(cl_fetch_ask(env.fetch, asks, 200U, asking_begin, "acct") == 0);
	most = 0L;
	/* Every file is written and recorded; a busy disk takes a while over 200. */
	for (waited = 0U; waited < 60000U && asking_done() < 200U; waited++) {
		if (open_files() - start > most)
			most = open_files() - start;
		(void)usleep(1000U);
	}
	CHECK(setrlimit(RLIMIT_NOFILE, &before) == 0);
	printf("cloud-read: asked_many, most files open over the start: %ld\n", most);
	CHECK(asking_done() == 200U);
	CHECK(asking_failed() == 0U);
	CHECK(most <= 20L);
	for (i = 0U; i < 200U; i++)
		expect_whole_copy(&env, ids[i]);

	env_close(&env);
	cl_model_destroy(&model);
}

/* The queue: held, resting, refused by begin, asked twice, taken back. */
static void
test_asked_queue(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct cl_fetch_ask asks[10];
	struct cl_fetch_ask none;
	static char ids[10][128];

	cl_model_init(&model, 'q', 0, 0, 0U);
	put_small(&model, 10U, ids);
	env_open(&env, base, "asked_queue", &model);
	env_round(&env);
	asks_of(&env, ids, 10U, asks);
	asking_start();

	/* Held: nothing begins; a file asked twice is there once. */
	cl_fetch_hold(env.fetch, 1);
	CHECK(cl_fetch_ask(env.fetch, asks, 2U, asking_begin, "acct") == 0);
	CHECK(cl_fetch_ask(env.fetch, asks, 1U, asking_begin, "acct") == 0);
	(void)usleep(300000U);
	CHECK(asking_begun() == 0U);
	cl_fetch_hold(env.fetch, 0);
	CHECK(until_done(2U));
	(void)usleep(100000U);
	CHECK(asking_begun() == 2U);

	/* A rest of a minute: nothing begins until it is over. */
	cl_fetch_rest(env.fetch, 60000);
	CHECK(cl_fetch_ask(env.fetch, asks + 2, 1U, asking_begin, "acct") == 0);
	(void)usleep(300000U);
	CHECK(asking_begun() == 2U);
	test_advance(60001);
	CHECK(until_done(3U));

	/* begin cannot start one for want of room: it waits half a minute, then goes. */
	(void)pthread_mutex_lock(&asking.lock);
	asking.refuse = 1;
	(void)pthread_mutex_unlock(&asking.lock);
	CHECK(cl_fetch_ask(env.fetch, asks + 3, 1U, asking_begin, "acct") == 0);
	(void)usleep(300000U);
	CHECK(asking_begun() == 4U && asking_done() == 3U);
	test_advance(30001);
	CHECK(until_done(4U));
	CHECK(asking_begun() == 5U);

	/* One of three taken back, then all. */
	cl_fetch_hold(env.fetch, 1);
	CHECK(cl_fetch_ask(env.fetch, asks + 4, 3U, asking_begin, "acct") == 0);
	cl_fetch_unask(env.fetch, &asks[5].node, 1U);
	cl_fetch_hold(env.fetch, 0);
	CHECK(until_done(6U));
	(void)usleep(100000U);
	CHECK(asking_done() == 6U);
	expect_whole_copy(&env, ids[4]);
	expect_whole_copy(&env, ids[6]);
	expect_no_copy(&env, ids[5]);
	cl_fetch_hold(env.fetch, 1);
	CHECK(cl_fetch_ask(env.fetch, asks + 7, 2U, asking_begin, "acct") == 0);
	cl_fetch_unask(env.fetch, NULL, 0U);
	cl_fetch_hold(env.fetch, 0);
	(void)usleep(300000U);
	CHECK(asking_done() == 6U);
	expect_no_copy(&env, ids[7]);
	expect_no_copy(&env, ids[8]);

	/* A node that is gone is dropped. */
	none.node = 999999999ULL;
	none.size = 5U;
	CHECK(cl_fetch_ask(env.fetch, &none, 1U, asking_begin, "acct") == 0);
	CHECK(cl_fetch_ask(env.fetch, asks + 9, 1U, asking_begin, "acct") == 0);
	CHECK(until_done(7U));
	CHECK(asking_failed() == 0U);
	CHECK(asking_begun() == 8U);

	env_close(&env);
	cl_model_destroy(&model);
}

/* A program's read is answered while the files asked for still wait. */
static void
test_asked_beside_program(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct fake_file *file;
	struct cl_fetch_ask asks[20];
	static char ids[20][128];
	struct cl_model_fault fault;
	unsigned char *big;
	char big_id[128];

	cl_model_init(&model, 'q', 0, 0, 0U);
	put_small(&model, 20U, ids);
	big = pattern(2U * MEBIBYTE, 3U);
	put_big(&model, "p.bin", big, 2U * MEBIBYTE, big_id);
	env_open(&env, base, "asked_program", &model);
	env_round(&env);
	asks_of(&env, ids, 20U, asks);
	asking_start();

	memset(&fault, 0, sizeof(fault));
	fault.active = 1;
	fault.op_filter = 8;
	fault.kind = CL_MODEL_FAULT_NONE;
	fault.outcome_kind = OL_DONE;
	fault.delay_ms = 200;
	fault.sticky = 1;
	cl_model_add_fault(&model, &fault);
	CHECK(cl_fetch_ask(env.fetch, asks, 20U, asking_begin, "acct") == 0);
	(void)usleep(100000U);
	CHECK(fake_open(env.session, "p.bin", 0U, &file) == 0);
	CHECK(read_range(file, 0ULL, MEBIBYTE, big) == 0);
	CHECK(asking_done() < 20U);
	fake_close(file);
	CHECK(until_done(20U));
	cl_model_clear_faults(&model);

	env_close(&env);
	free(big);
	cl_model_destroy(&model);
}

/* Closing with most of the queue waiting ends what began, and drops the rest. */
static void
test_asked_closed(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct cl_fetch_ask asks[100];
	static char ids[100][128];
	struct cl_model_fault fault;

	cl_model_init(&model, 'q', 0, 0, 0U);
	put_small(&model, 100U, ids);
	env_open(&env, base, "asked_closed", &model);
	env_round(&env);
	asks_of(&env, ids, 100U, asks);
	asking_start();

	memset(&fault, 0, sizeof(fault));
	fault.active = 1;
	fault.op_filter = 8;
	fault.kind = CL_MODEL_FAULT_NONE;
	fault.outcome_kind = OL_DONE;
	fault.delay_ms = 300;
	fault.sticky = 1;
	cl_model_add_fault(&model, &fault);
	CHECK(cl_fetch_ask(env.fetch, asks, 100U, asking_begin, "acct") == 0);
	(void)usleep(100000U);
	env_close(&env);
	CHECK(asking_begun() < 100U);
	CHECK(asking_done() == asking_begun());
	cl_model_destroy(&model);
}

/* Holds the service's reads (1), or lets them all through (0). */
static void
gate_reads(
	struct cl_model *model,
	int gate)
{
	(void)pthread_mutex_lock(&model->lock);
	model->read_gate = gate;
	model->read_passes = 0U;
	(void)pthread_mutex_unlock(&model->lock);
}

/* Lets so many of the held reads go on. */
static void
pass_reads(
	struct cl_model *model,
	unsigned count)
{
	(void)pthread_mutex_lock(&model->lock);
	model->read_passes += count;
	(void)pthread_mutex_unlock(&model->lock);
}

/* What the fetcher counts now. */
static struct cl_fetch_batch
batch_of(
	struct env *env)
{
	struct cl_fetch_batch batch;

	memset(&batch, 0xff, sizeof(batch));
	cl_fetch_batch(env->fetch, &batch);
	return batch;
}

/* The counts of files and the bytes of all are as given. */
static void
expect_batch(
	struct env *env,
	uint64_t files,
	uint64_t all,
	uint64_t total,
	int line)
{
	struct cl_fetch_batch batch;

	batch = batch_of(env);
	if (batch.files != files || batch.all != all || batch.total != total || batch.done > batch.total) {
		fprintf(stderr, "batch at line %d: files %llu all %llu done %llu total %llu (want %llu %llu - %llu)\n", line,
			(unsigned long long)batch.files, (unsigned long long)batch.all,
			(unsigned long long)batch.done, (unsigned long long)batch.total,
			(unsigned long long)files, (unsigned long long)all, (unsigned long long)total);
		exit(1);
	}
}

/* Waits until the counts are as given: a file just taken off the queue may be counted twice for a moment. */
static void
until_batch(
	struct env *env,
	uint64_t files,
	uint64_t all,
	uint64_t total,
	int line)
{
	struct cl_fetch_batch batch;
	unsigned waited;

	for (waited = 0U; waited < 3000U; waited++) {
		batch = batch_of(env);
		if (batch.files == files && batch.all == all)
			break;
		(void)usleep(10000U);
	}
	expect_batch(env, files, all, total, line);
}

/* No batch: every number is 0. */
static void
expect_no_batch(
	struct env *env,
	int line)
{
	struct cl_fetch_batch batch;

	batch = batch_of(env);
	if (batch.files != 0U || batch.all != 0U || batch.done != 0U || batch.total != 0U) {
		fprintf(stderr, "batch at line %d: files %llu all %llu done %llu total %llu (want none)\n", line,
			(unsigned long long)batch.files, (unsigned long long)batch.all,
			(unsigned long long)batch.done, (unsigned long long)batch.total);
		exit(1);
	}
}

/* The rows of the files being fetched, the earliest asked first; the caller frees them. */
static size_t
rows_of(
	struct env *env,
	struct cl_fetch_row **rows)
{
	size_t count;
	size_t at;

	*rows = NULL;
	count = 0U;
	CHECK(cl_fetch_rows(env->fetch, rows, &count) == 0);
	CHECK((count == 0U) == (*rows == NULL));
	for (at = 1U; at < count; at++)
		CHECK((*rows)[at - 1U].number < (*rows)[at].number);
	return count;
}

/* How many rows there are. */
static size_t
row_count_of(
	struct env *env)
{
	struct cl_fetch_row *rows;
	size_t count;

	count = rows_of(env, &rows);
	free(rows);
	return count;
}

/* Waits until the dones of wholes were called want times together. */
static int
until_calls(
	struct whole *wholes,
	unsigned count,
	int want)
{
	unsigned waited;
	unsigned i;
	int calls;

	calls = 0;
	for (waited = 0U; waited < 3000U && calls < want; waited++) {
		calls = 0;
		for (i = 0U; i < count; i++)
			calls += whole_calls(&wholes[i]);
		if (calls < want)
			(void)usleep(10000U);
	}
	return calls == want;
}

/* Files of different sizes at the top of the service; the sum of the sizes. */
static uint64_t
put_sized(
	struct cl_model *model,
	char letter,
	unsigned count,
	uint64_t step,
	char (*ids)[128],
	uint64_t *sizes)
{
	unsigned char *bytes;
	char name[32];
	uint64_t sum;
	unsigned i;

	sum = 0U;
	for (i = 0U; i < count; i++) {
		sizes[i] = step * (uint64_t)(i + 1U);
		sum += sizes[i];
		bytes = pattern(sizes[i], i + 1U);
		(void)snprintf(name, sizeof(name), "%c%u.bin", letter, i);
		CHECK(cl_model_put_file(model, model->root_id, name, bytes, (size_t)sizes[i], 1000, ids[i]) == 0);
		free(bytes);
	}
	return sum;
}

/* A file's number in the tree. */
static uint64_t
node_of(
	struct env *env,
	const char *id)
{
	struct cl_seen seen;

	cl_account_lock(env->account);
	CHECK(cl_tree_get(env->account->tree, id, &seen) == 0);
	cl_account_unlock(env->account);
	return seen.node;
}

/* Eight files asked and let through one by one. */
static void
test_batch_counts(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct cl_fetch_batch batch;
	struct cl_fetch_row *rows;
	struct whole wholes[8];
	static char ids[8][128];
	uint64_t sizes[8];
	uint64_t nodes[8];
	uint64_t sum;
	uint64_t done;
	size_t count;
	size_t at;
	unsigned i;

	cl_model_init(&model, 'q', 0, 0, 0U);
	sum = put_sized(&model, 'b', 8U, 70000U, ids, sizes);
	env_open(&env, base, "batch_counts", &model);
	env_round(&env);
	for (i = 0U; i < 8U; i++)
		nodes[i] = node_of(&env, ids[i]);
	expect_no_batch(&env, __LINE__);
	CHECK(row_count_of(&env) == 0U);

	/* All asked and held: none came, and each has its row. */
	gate_reads(&model, 1);
	for (i = 0U; i < 8U; i++) {
		whole_start(&wholes[i]);
		CHECK(cl_fetch_whole(env.fetch, ids[i], whole_done, &wholes[i]) == 0);
	}
	expect_batch(&env, 0U, 8U, sum, __LINE__);
	CHECK(batch_of(&env).done == 0U);
	count = rows_of(&env, &rows);
	CHECK(count == 8U);
	for (at = 0U; at < count; at++) {
		CHECK(rows[at].node == nodes[at]);
		CHECK(rows[at].size == sizes[at]);
		CHECK(rows[at].done == 0U);
	}
	free(rows);

	/* One by one: one more file and more bytes each time, of the same eight. */
	done = 0U;
	for (i = 1U; i < 8U; i++) {
		pass_reads(&model, 1U);
		CHECK(until_calls(wholes, 8U, (int)i));
		expect_batch(&env, i, 8U, sum, __LINE__);
		batch = batch_of(&env);
		CHECK(batch.done > done);
		done = batch.done;
		CHECK(row_count_of(&env) == 8U - i);
	}

	/* The last one ends the batch: the next look says none. */
	pass_reads(&model, 1U);
	CHECK(until_calls(wholes, 8U, 8));
	expect_no_batch(&env, __LINE__);
	CHECK(row_count_of(&env) == 0U);

	env_close(&env);
	cl_model_destroy(&model);
}

/* A file that fails leaves the batch; an empty one and one asked twice are counted. */
static void
test_batch_denied(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct cl_fetch_row *rows;
	struct cl_model_fault fault;
	struct whole wholes[8];
	struct whole held[3];
	struct whole empty;
	static char ids[8][128];
	static char more[2][128];
	uint64_t sizes[8];
	uint64_t more_sizes[2];
	uint64_t sum;
	char empty_id[128];
	unsigned i;

	cl_model_init(&model, 'q', 0, 0, 0U);
	sum = put_sized(&model, 'd', 8U, 1000U, ids, sizes);
	(void)put_sized(&model, 'e', 2U, 1000U, more, more_sizes);
	put_big(&model, "z.bin", NULL, 0ULL, empty_id);
	env_open(&env, base, "batch_denied", &model);
	env_round(&env);

	/* The first one is refused while the others are held. */
	memset(&fault, 0, sizeof(fault));
	fault.active = 1;
	fault.op_filter = 8;
	(void)snprintf(fault.target_name, sizeof(fault.target_name), "d0.bin");
	fault.kind = CL_MODEL_FAULT_OUTCOME;
	fault.outcome_kind = OL_DENIED;
	fault.sticky = 1;
	cl_model_add_fault(&model, &fault);
	gate_reads(&model, 1);
	for (i = 0U; i < 8U; i++) {
		whole_start(&wholes[i]);
		CHECK(cl_fetch_whole(env.fetch, ids[i], whole_done, &wholes[i]) == 0);
	}
	CHECK(whole_end(&wholes[0]) != 0);
	expect_batch(&env, 0U, 7U, sum - sizes[0], __LINE__);
	gate_reads(&model, 0);
	CHECK(until_calls(wholes, 8U, 8));
	expect_no_batch(&env, __LINE__);
	cl_model_clear_faults(&model);

	/* With one thread held, an empty file comes at once and adds no byte. */
	gate_reads(&model, 1);
	whole_start(&held[0]);
	CHECK(cl_fetch_whole(env.fetch, more[0], whole_done, &held[0]) == 0);
	whole_start(&empty);
	CHECK(cl_fetch_whole(env.fetch, empty_id, whole_done, &empty) == 0);
	CHECK(whole_end(&empty) == 0);
	expect_batch(&env, 1U, 2U, more_sizes[0], __LINE__);

	/* Asked a second time, a file is two of the batch and one row, the earlier one. */
	whole_start(&held[1]);
	CHECK(cl_fetch_whole(env.fetch, more[1], whole_done, &held[1]) == 0);
	whole_start(&held[2]);
	CHECK(cl_fetch_whole(env.fetch, more[0], whole_done, &held[2]) == 0);
	expect_batch(&env, 1U, 4U, 2U * more_sizes[0] + more_sizes[1], __LINE__);
	CHECK(rows_of(&env, &rows) == 2U);
	CHECK(rows[0].node == node_of(&env, more[0]));
	CHECK(rows[1].node == node_of(&env, more[1]));
	free(rows);

	gate_reads(&model, 0);
	CHECK(until_calls(held, 3U, 3));
	expect_no_batch(&env, __LINE__);

	env_close(&env);
	cl_model_destroy(&model);
}

/*
 * A program's reads are not counted; a file it has open is one file before and
 * after it closes it; the bytes present are counted; closing ends it all.
 */
static void
test_batch_open(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct cl_fetch_batch batch;
	struct cl_fetch_row *rows;
	struct fake_file *file;
	struct cl_open *content;
	struct reading reading;
	uint64_t big_node;
	struct whole whole;
	struct whole wholes[3];
	static char ids[3][128];
	uint64_t sizes[3];
	unsigned char *big;
	char big_id[128];
	char read_id[128];
	char part_id[128];
	pthread_t reader;
	unsigned reads;
	unsigned waited;
	unsigned i;
	int open_left;

	cl_model_init(&model, 'q', 0, 0, 0U);
	big = pattern(BIG_SIZE, 11U);
	put_big(&model, "o.bin", big, BIG_SIZE, big_id);
	put_big(&model, "r.bin", big, BIG_SIZE, read_id);
	put_big(&model, "s.bin", big, BIG_SIZE, part_id);
	(void)put_sized(&model, 'c', 3U, 1000U, ids, sizes);
	env_open(&env, base, "batch_open", &model);
	env_round(&env);

	/* A program that reads is not counted. */
	CHECK(fake_open(env.session, "r.bin", 0U, &file) == 0);
	gate_reads(&model, 1);
	reads = reads_of(&model);
	reading.file = file;
	reading.want = big;
	reading.error = -1;
	CHECK(pthread_create(&reader, NULL, reader_thread, &reading) == 0);
	for (waited = 0U; waited < 3000U && reads_of(&model) == reads; waited++)
		(void)usleep(10000U);
	CHECK(reads_of(&model) == reads + 1U);
	expect_no_batch(&env, __LINE__);
	CHECK(row_count_of(&env) == 0U);
	gate_reads(&model, 0);
	CHECK(pthread_join(reader, NULL) == 0);
	CHECK(reading.error == 0);
	fake_close(file);

	/* Asked while a program has it open, then closed: one file throughout. */
	CHECK(fake_open(env.session, "o.bin", 0U, &file) == 0);
	gate_reads(&model, 1);
	whole_start(&whole);
	CHECK(cl_fetch_whole(env.fetch, big_id, whole_done, &whole) == 0);
	expect_batch(&env, 0U, 1U, BIG_SIZE, __LINE__);
	/* The node first: the account is not locked with mount->lock held. */
	big_node = node_of(&env, big_id);
	fake_close(file);
	open_left = 1;
	for (waited = 0U; waited < 3000U && open_left != 0; waited++) {
		(void)pthread_mutex_lock(&env.mount->lock);
		content = cl_mount_content_of_node_locked(env.mount, big_node);
		open_left = content != NULL && content->content != 0U;
		(void)pthread_mutex_unlock(&env.mount->lock);
		if (open_left != 0)
			(void)usleep(10000U);
	}
	CHECK(open_left == 0);
	expect_batch(&env, 0U, 1U, BIG_SIZE, __LINE__);

	gate_reads(&model, 0);
	CHECK(whole_end(&whole) == 0);
	expect_no_batch(&env, __LINE__);

	/* A chunk that came counts before the file does. */
	gate_reads(&model, 1);
	whole_start(&whole);
	CHECK(cl_fetch_whole(env.fetch, part_id, whole_done, &whole) == 0);
	pass_reads(&model, 1U);
	batch = batch_of(&env);
	for (waited = 0U; waited < 3000U && batch.done == 0U; waited++) {
		(void)usleep(10000U);
		batch = batch_of(&env);
	}
	CHECK(batch.done == 8ULL * MEBIBYTE);
	expect_batch(&env, 0U, 1U, BIG_SIZE, __LINE__);
	CHECK(rows_of(&env, &rows) == 1U);
	CHECK(rows[0].node == node_of(&env, part_id));
	CHECK(rows[0].size == BIG_SIZE);
	CHECK(rows[0].done == 8ULL * MEBIBYTE);
	free(rows);
	gate_reads(&model, 0);
	CHECK(whole_end(&whole) == 0);
	expect_no_batch(&env, __LINE__);

	/* Closed in the middle of asks: every one is told, and nothing breaks. */
	gate_reads(&model, 1);
	for (i = 0U; i < 3U; i++) {
		whole_start(&wholes[i]);
		CHECK(cl_fetch_whole(env.fetch, ids[i], whole_done, &wholes[i]) == 0);
	}
	env_close(&env);
	CHECK(until_calls(wholes, 3U, 3));
	free(big);
	cl_model_destroy(&model);
}

/* The files waiting in the queue are counted without a row. */
static void
test_batch_queue(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct cl_fetch_row *rows;
	struct cl_fetch_ask asks[20];
	static char ids[20][128];
	uint64_t sizes[20];
	uint64_t gone[5];
	uint64_t sum;
	uint64_t first_eight;
	uint64_t taken;
	unsigned waited;
	unsigned i;

	cl_model_init(&model, 'q', 0, 0, 0U);
	sum = put_sized(&model, 'q', 20U, 1000U, ids, sizes);
	env_open(&env, base, "batch_queue", &model);
	env_round(&env);
	asks_of(&env, ids, 20U, asks);
	asking_start();
	first_eight = 0U;
	for (i = 0U; i < 8U; i++)
		first_eight += sizes[i];

	/* Held: all wait, none has a row, and asked again they are no more. */
	cl_fetch_hold(env.fetch, 1);
	gate_reads(&model, 1);
	CHECK(cl_fetch_ask(env.fetch, asks, 20U, asking_begin, "acct") == 0);
	expect_batch(&env, 0U, 20U, sum, __LINE__);
	CHECK(cl_fetch_ask(env.fetch, asks, 20U, asking_begin, "acct") == 0);
	expect_batch(&env, 0U, 20U, sum, __LINE__);
	CHECK(row_count_of(&env) == 0U);

	/* Let go: eight have begun and have rows, the others are only counted. */
	cl_fetch_hold(env.fetch, 0);
	for (waited = 0U; waited < 3000U && row_count_of(&env) < CL_FETCH_ASKED_JOBS; waited++)
		(void)usleep(10000U);
	until_batch(&env, 0U, 20U, sum, __LINE__);
	CHECK(batch_of(&env).done == 0U);
	CHECK(rows_of(&env, &rows) == CL_FETCH_ASKED_JOBS);
	for (i = 0U; i < CL_FETCH_ASKED_JOBS; i++) {
		CHECK(rows[i].node == asks[i].node);
		CHECK(rows[i].size == sizes[i]);
	}
	free(rows);

	/* The ones that still wait, asked again, are no more. */
	CHECK(cl_fetch_ask(env.fetch, asks + 8, 12U, asking_begin, "acct") == 0);
	expect_batch(&env, 0U, 20U, sum, __LINE__);

	/* Held again, the eight come and the count of all stays. */
	cl_fetch_hold(env.fetch, 1);
	pass_reads(&model, 8U);
	CHECK(until_done(8U));
	expect_batch(&env, 8U, 20U, sum, __LINE__);
	CHECK(batch_of(&env).done == first_eight);
	(void)usleep(300000U);
	expect_batch(&env, 8U, 20U, sum, __LINE__);
	CHECK(row_count_of(&env) == 0U);

	/* Five taken off the queue leave the batch. */
	taken = 0U;
	for (i = 0U; i < 5U; i++) {
		gone[i] = asks[15U + i].node;
		taken += sizes[15U + i];
	}
	cl_fetch_unask(env.fetch, gone, 5U);
	expect_batch(&env, 8U, 15U, sum - taken, __LINE__);

	/* One that finds no room goes back to the queue: the counts stay. */
	(void)pthread_mutex_lock(&asking.lock);
	asking.refuse = 1;
	(void)pthread_mutex_unlock(&asking.lock);
	cl_fetch_hold(env.fetch, 0);
	for (waited = 0U; waited < 3000U && asking_begun() < 9U; waited++)
		(void)usleep(10000U);
	CHECK(asking_begun() == 9U);
	(void)usleep(300000U);
	expect_batch(&env, 8U, 15U, sum - taken, __LINE__);
	CHECK(row_count_of(&env) == 0U);

	/* After the rest the others begin, and with them through the batch ends. */
	test_advance(30001);
	for (waited = 0U; waited < 3000U && row_count_of(&env) < 7U; waited++)
		(void)usleep(10000U);
	until_batch(&env, 8U, 15U, sum - taken, __LINE__);
	gate_reads(&model, 0);
	CHECK(until_done(15U));
	expect_no_batch(&env, __LINE__);
	CHECK(asking_failed() == 0U);

	env_close(&env);
	cl_model_destroy(&model);
}

/* While the files come one after another, no look counts fewer than were asked. */
static void
test_batch_flow(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct cl_fetch_batch batch;
	struct cl_fetch_ask asks[20];
	static char ids[20][128];
	uint64_t sizes[20];
	uint64_t files;
	unsigned reads;
	unsigned looks;

	cl_model_init(&model, 'q', 0, 0, 0U);
	(void)put_sized(&model, 'f', 20U, 1000U, ids, sizes);
	env_open(&env, base, "batch_flow", &model);
	env_round(&env);
	asks_of(&env, ids, 20U, asks);
	asking_start();
	reads = reads_of(&model);

	gate_reads(&model, 1);
	CHECK(cl_fetch_ask(env.fetch, asks, 20U, asking_begin, "acct") == 0);
	files = 0U;
	for (looks = 0U; looks < 300000U; looks++) {
		batch = batch_of(&env);
		if (batch.all == 0U)
			break;
		CHECK(batch.all >= 20U);
		CHECK(batch.files >= files);
		CHECK(batch.done <= batch.total);
		files = batch.files;
		if (looks % 20U == 0U)
			pass_reads(&model, 1U);
		(void)usleep(100U);
	}

	/* It ended only once every file had been read. */
	CHECK(batch.all == 0U);
	CHECK(reads_of(&model) - reads == 20U);
	CHECK(until_done(20U));
	expect_no_batch(&env, __LINE__);
	CHECK(asking_failed() == 0U);

	env_close(&env);
	cl_model_destroy(&model);
}

/*
 * Asked again after some have begun, those are queued a second time and counted
 * twice; their bytes are still read from the service once.
 */
static void
test_batch_again(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct cl_fetch_ask asks[20];
	static char ids[20][128];
	uint64_t sizes[20];
	uint64_t sum;
	uint64_t first_eight;
	unsigned reads;
	unsigned waited;
	unsigned i;

	cl_model_init(&model, 'q', 0, 0, 0U);
	sum = put_sized(&model, 'a', 20U, 1000U, ids, sizes);
	env_open(&env, base, "batch_again", &model);
	env_round(&env);
	asks_of(&env, ids, 20U, asks);
	asking_start();
	reads = reads_of(&model);
	first_eight = 0U;
	for (i = 0U; i < 8U; i++)
		first_eight += sizes[i];

	/* Eight begin and are held; then the same twenty are asked again. */
	gate_reads(&model, 1);
	CHECK(cl_fetch_ask(env.fetch, asks, 20U, asking_begin, "acct") == 0);
	for (waited = 0U; waited < 3000U && row_count_of(&env) < CL_FETCH_ASKED_JOBS; waited++)
		(void)usleep(10000U);
	until_batch(&env, 0U, 20U, sum, __LINE__);
	CHECK(cl_fetch_ask(env.fetch, asks, 20U, asking_begin, "acct") == 0);
	expect_batch(&env, 0U, 28U, sum + first_eight, __LINE__);
	CHECK(row_count_of(&env) == CL_FETCH_ASKED_JOBS);

	/* Every ask ends, and the service was read once a file. */
	gate_reads(&model, 0);
	CHECK(until_done(28U));
	CHECK(asking_failed() == 0U);
	CHECK(reads_of(&model) - reads == 20U);
	expect_no_batch(&env, __LINE__);

	env_close(&env);
	cl_model_destroy(&model);
}

int
main(
	int argc,
	char **argv)
{
	const char *base;

	if (argc != 2 && argc != 3) {
		fprintf(stderr, "usage: %s DIR [gibibyte]\n", argv[0]);
		return 2;
	}
	base = argv[1];
	(void)mkdir(base, 0700);

	/* The one group that runs in a process of its own. */
	if (argc == 3) {
		CHECK(strcmp(argv[2], "gibibyte") == 0);
		test_one_gibibyte(base);
		return 0;
	}

	test_digest(base);
	printf("cloud-read: digest ok\n");
	test_there_or_not(base);
	printf("cloud-read: there_or_not ok\n");
	test_listing(base);
	printf("cloud-read: listing ok\n");
	test_fifty_thousand(base);
	printf("cloud-read: fifty_thousand ok\n");
	test_unsettled_is_what_opens(base);
	printf("cloud-read: unsettled_is_what_opens ok\n");
	test_release_and_open_cross(base);
	printf("cloud-read: release_and_open_cross ok\n");
	test_read_ways(base);
	printf("cloud-read: read_ways ok\n");
	test_slow_line(base);
	test_changed_while_fetching(base);
	printf("cloud-read: changed_while_fetching ok\n");
	test_wrong_bytes(base);
	printf("cloud-read: wrong_bytes ok\n");
	test_sending_and_read(base);
	printf("cloud-read: sending_and_read ok\n");
	test_moved_while_open(base);
	printf("cloud-read: moved_while_open ok\n");
	test_read_ahead(base);
	printf("cloud-read: read_ahead ok\n");
	test_whole(base);
	printf("cloud-read: whole ok\n");
	test_asked_many(base);
	printf("cloud-read: asked_many ok\n");
	test_asked_queue(base);
	printf("cloud-read: asked_queue ok\n");
	test_asked_beside_program(base);
	printf("cloud-read: asked_beside_program ok\n");
	test_asked_closed(base);
	printf("cloud-read: asked_closed ok\n");
	test_batch_counts(base);
	printf("cloud-read: batch_counts ok\n");
	test_batch_denied(base);
	printf("cloud-read: batch_denied ok\n");
	test_batch_open(base);
	printf("cloud-read: batch_open ok\n");
	test_batch_queue(base);
	printf("cloud-read: batch_queue ok\n");
	test_batch_flow(base);
	printf("cloud-read: batch_flow ok\n");
	test_batch_again(base);
	printf("cloud-read: batch_again ok\n");
	run_alone(base, "gibibyte");
	printf("cloud-read: one_gibibyte ok\n");
	printf("cloud-read: PASS\n");
	return 0;
}
