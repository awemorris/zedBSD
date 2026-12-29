/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the reading side of cloudsync's mount: the digest of content,
 * and what the queue answers the store (tests/cloud-remote-model.[ch] stands
 * for the service).
 *
 * Every expected value is worked out by hand from the rules, not taken from
 * what the code printed.
 */

#include "tests/cloud-remote-model.h"
#include "userland/desktop/cloudsync/account.h"
#include "userland/desktop/cloudsync/digest.h"
#include "userland/desktop/cloudsync/engine.h"
#include "userland/desktop/cloudsync/mount.h"
#include "userland/desktop/cloudsync/order.h"
#include "userland/desktop/cloudsync/store.h"
#include "userland/desktop/cloudsync/tree.h"
#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/queue.h"
#include "userland/desktop/libonline/session.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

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
	unsigned payloads;	/* how many payload files were made, for their names */
};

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

/* Opens an account the way the program does. */
static void
env_open(
	struct env *env,
	const char *base,
	const char *name,
	struct cl_model *model)
{
	struct cl_account_options options;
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
	CHECK(cl_account_open(&options, &env->account) == 0);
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
}

/* Closes an account. */
static void
env_close(
	struct env *env)
{
	cl_account_stop(env->account);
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

int
main(
	int argc,
	char **argv)
{
	const char *base;

	if (argc != 2) {
		fprintf(stderr, "usage: %s DIR\n", argv[0]);
		return 2;
	}
	base = argv[1];
	(void)mkdir(base, 0700);

	test_digest(base);
	printf("cloud-read: digest ok\n");
	test_there_or_not(base);
	printf("cloud-read: there_or_not ok\n");
	printf("cloud-read: PASS\n");
	return 0;
}
