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
#include "userland/desktop/cloudsync/mount.h"
#include "userland/desktop/cloudsync/order.h"
#include "userland/desktop/cloudsync/store.h"
#include "userland/desktop/cloudsync/tree.h"
#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/queue.h"
#include "userland/desktop/libonline/session.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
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
	struct cl_mount *mount;
	struct userfs_session *session;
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
static void expect_read(struct fake_file *file, const char *want);
static void expect_stat(struct env *env, const char *path, uint32_t mode, uint64_t size, uint64_t blocks);
static const struct fake_entry *entry_named(const struct fake_entry *entries, size_t count, const char *name);
static void *open_thread(void *argument);
static void test_listing(const char *base);
static void test_fifty_thousand(const char *base);
static void test_unsettled_is_what_opens(const char *base);
static void test_release_and_open_cross(const char *base);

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
	cl_mount_serving(env->mount, env->session, NULL);
	fake_run(env->session);
}

/* Closes an account. */
static void
env_close(
	struct env *env)
{
	cl_account_stop(env->account);
	fake_halt(env->session);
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

	/* Opening to truncate is writing. */
	CHECK(fake_open(env.session, "a.txt", USERFS_OPEN_TRUNCATE, &file) == EROFS);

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

	/* Not open: the tree's size; open: the written file's. */
	expect_stat(&env, "w.txt", S_IFREG | 0600U, 6U, 1U);
	CHECK(fake_open(env.session, "w.txt", 0U, &file) == 0);
	CHECK(fake_present(file) == 1);
	CHECK(fake_size(file) == 7U);
	expect_stat(&env, "w.txt", S_IFREG | 0600U, 7U, 1U);
	expect_read(file, "changed");
	fake_close(file);
	cl_write_clear(&write);

	/* The record stays: this side does not settle it. */
	CHECK(cl_store_write_of(env.store, id, &again) == 0);
	cl_write_clear(&again);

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
	test_listing(base);
	printf("cloud-read: listing ok\n");
	test_fifty_thousand(base);
	printf("cloud-read: fifty_thousand ok\n");
	test_unsettled_is_what_opens(base);
	printf("cloud-read: unsettled_is_what_opens ok\n");
	test_release_and_open_cross(base);
	printf("cloud-read: release_and_open_cross ok\n");
	printf("cloud-read: PASS\n");
	return 0;
}
