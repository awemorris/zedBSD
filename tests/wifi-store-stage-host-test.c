/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the credential store's staged save (wifi-store.c) and of what
 * a refused key leads to (networkd's wifi-refusal.c): a key
 * saved for a join is a manual profile until the join works (commit makes
 * it automatic), and a join that fails puts the store back as it was
 * (rollback restores the earlier key and mode, or removes the profile
 * when there was none).  It runs against a directory the runner makes, with
 * the store's own test entry points.
 *
 *   sh tests/wifi-store-stage-host-test.sh
 *
 * It prints "wifi-store-stage-host-test: PASS" at the end.
 */

#define _POSIX_C_SOURCE 200809L

#include "userland/base/net/wifi-store.h"
#include "userland/base/networkd/wifi-refusal.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The directory every case works in, and who owns what it makes. */
static int directory_fd;
static uid_t owner_uid;
static gid_t owner_gid;

/* How many checks failed. */
static unsigned failures;

/* How many checks ran. */
static unsigned checks;

static void check(int condition, const char *text, int line);
static int load(const char *target, struct wifi_conf_model *model);
static int find(const struct wifi_conf_model *model, const char *ssid);
static void expect_profile(const char *target, const char *ssid, const char *key, int automatic, int line);
static void expect_absent(const char *target, const char *ssid, int line);
static void expect_count(const char *target, size_t count, int line);
static void test_stage_new(void);
static void test_rollback_new(void);
static void test_stage_replaces_automatic(void);
static void test_stage_replaces_manual(void);
static void test_commit_and_forget_edges(void);
static void test_refused_stage_changes_nothing(void);
static void test_store_failure_changes_nothing(void);
static void test_undo_clear(void);
static void test_refused_key_removed(void);
static void test_refused_key_removed_whatever_it_did(void);
static void after_failed_join(const char *target, const char *ssid, int error, int l2_succeeded);

#define CHECK(condition) check((condition) != 0, #condition, __LINE__)

int
main(
	int argc,
	char **argv)
{
	if (argc != 2) {
		fprintf(stderr, "usage: wifi-store-stage-host-test DIRECTORY\n");
		return 2;
	}

	/* The directory the runner made (mode 0700, empty). */
	directory_fd = open(argv[1], O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (directory_fd < 0) {
		perror("open directory");
		return 2;
	}
	owner_uid = geteuid();
	owner_gid = getegid();

	test_stage_new();
	test_rollback_new();
	test_stage_replaces_automatic();
	test_stage_replaces_manual();
	test_commit_and_forget_edges();
	test_refused_stage_changes_nothing();
	test_store_failure_changes_nothing();
	test_undo_clear();
	test_refused_key_removed();
	test_refused_key_removed_whatever_it_did();

	(void)close(directory_fd);
	printf("wifi-store-stage-host-test: %u checks, %u failed\n", checks, failures);
	if (failures != 0U) {
		printf("wifi-store-stage-host-test: FAIL\n");
		return 1;
	}
	printf("wifi-store-stage-host-test: PASS\n");
	return 0;
}

/* Counts one check and says where a failed one is. */
static void
check(
	int condition,
	const char *text,
	int line)
{
	checks++;
	if (condition)
		return;
	failures++;
	printf("FAIL: line %d: %s (errno=%d)\n", line, text, errno);
}

/* Loads a store file into a model; 0 or -1. */
static int
load(
	const char *target,
	struct wifi_conf_model *model)
{
	char error[WIFI_CONF_DIAGNOSTIC_MAX];

	wifi_conf_model_init(model);
	return wifi_store_load_at(directory_fd, target, owner_uid, owner_gid, model, error, sizeof(error));
}

/* Gives the index of a network in a model, or -1. */
static int
find(
	const struct wifi_conf_model *model,
	const char *ssid)
{
	size_t length;
	size_t index;

	length = strlen(ssid);
	for (index = 0; index < model->profile_count; index++) {
		if (model->profiles[index].ssid_length != length)
			continue;
		if (memcmp(model->profiles[index].ssid, ssid, length) == 0)
			return (int)index;
	}
	return -1;
}

/* Checks that a store holds a network with a key and a mode. */
static void
expect_profile(
	const char *target,
	const char *ssid,
	const char *key,
	int automatic,
	int line)
{
	struct wifi_conf_model model;
	int index;
	int loaded;

	loaded = load(target, &model);
	check(loaded == 0, "the store loads", line);
	index = find(&model, ssid);
	check(index >= 0, "the network is saved", line);
	if (index >= 0) {
		check(model.profiles[index].passphrase_length == strlen(key), "the key's length", line);
		check(memcmp(model.profiles[index].passphrase, key, strlen(key)) == 0, "the key", line);
		check(model.profiles[index].automatic == automatic, "the mode", line);
	}
	wifi_conf_model_clear(&model);
}

/* Checks that a store does not hold a network. */
static void
expect_absent(
	const char *target,
	const char *ssid,
	int line)
{
	struct wifi_conf_model model;
	int loaded;

	loaded = load(target, &model);
	check(loaded == 0, "the store loads", line);
	check(find(&model, ssid) < 0, "the network is not saved", line);
	wifi_conf_model_clear(&model);
}

/* Checks how many networks a store holds. */
static void
expect_count(
	const char *target,
	size_t count,
	int line)
{
	struct wifi_conf_model model;
	int loaded;

	loaded = load(target, &model);
	check(loaded == 0, "the store loads", line);
	check(model.profile_count == count, "the number of networks", line);
	wifi_conf_model_clear(&model);
}

/* A key for a network that was not saved is a manual profile until the join worked. */
static void
test_stage_new(void)
{
	struct wifi_store_undo undo;
	char error[WIFI_CONF_DIAGNOSTIC_MAX];
	int result;

	memset(&undo, 0xff, sizeof(undo));
	result = wifi_store_stage_at(directory_fd, "stage-new.conf", owner_uid, owner_gid, "cafe", "first-secret-1", &undo, error, sizeof(error));
	CHECK(result == 0);
	CHECK(undo.existed == 0);

	/* Saved, but manual: the automatic search does not offer it. */
	expect_profile("stage-new.conf", "cafe", "first-secret-1", 0, __LINE__);

	/* The join worked: the same key is now automatic. */
	result = wifi_store_commit_at(directory_fd, "stage-new.conf", owner_uid, owner_gid, "cafe", error, sizeof(error));
	CHECK(result == 0);
	expect_profile("stage-new.conf", "cafe", "first-secret-1", 1, __LINE__);
	CHECK(strstr(error, "first-secret") == NULL);
}

/* A join that failed removes a network that was not saved before. */
static void
test_rollback_new(void)
{
	struct wifi_store_undo undo;
	char error[WIFI_CONF_DIAGNOSTIC_MAX];
	int result;

	/* Another network is saved already, and must stay. */
	result = wifi_store_set_key_at(directory_fd, "rollback-new.conf", owner_uid, owner_gid, "kept", 4U, "kept-secret-1", 13U, 1, error, sizeof(error));
	CHECK(result == 0);

	result = wifi_store_stage_at(directory_fd, "rollback-new.conf", owner_uid, owner_gid, "wrong", "wrong-secret-1", &undo, error, sizeof(error));
	CHECK(result == 0);
	CHECK(undo.existed == 0);
	expect_profile("rollback-new.conf", "wrong", "wrong-secret-1", 0, __LINE__);

	/* The join failed: it is gone, the other one is as it was. */
	result = wifi_store_rollback_at(directory_fd, "rollback-new.conf", owner_uid, owner_gid, "wrong", &undo, error, sizeof(error));
	CHECK(result == 0);
	expect_absent("rollback-new.conf", "wrong", __LINE__);
	expect_profile("rollback-new.conf", "kept", "kept-secret-1", 1, __LINE__);
	expect_count("rollback-new.conf", 1U, __LINE__);

	/* A store that did not exist before is left empty, not broken. */
	result = wifi_store_stage_at(directory_fd, "rollback-fresh.conf", owner_uid, owner_gid, "wrong", "wrong-secret-1", &undo, error, sizeof(error));
	CHECK(result == 0);
	result = wifi_store_rollback_at(directory_fd, "rollback-fresh.conf", owner_uid, owner_gid, "wrong", &undo, error, sizeof(error));
	CHECK(result == 0);
	expect_count("rollback-fresh.conf", 0U, __LINE__);
}

/* A new key over an automatic network is manual while it is tried, and the old one comes back when it fails. */
static void
test_stage_replaces_automatic(void)
{
	struct wifi_store_undo undo;
	char error[WIFI_CONF_DIAGNOSTIC_MAX];
	struct wifi_conf_model model;
	int result;

	result = wifi_store_set_key_at(directory_fd, "replace-auto.conf", owner_uid, owner_gid, "home", 4U, "old-secret-01", 13U, 1, error, sizeof(error));
	CHECK(result == 0);
	result = wifi_store_set_key_at(directory_fd, "replace-auto.conf", owner_uid, owner_gid, "work", 4U, "work-secret-1", 13U, 1, error, sizeof(error));
	CHECK(result == 0);

	result = wifi_store_stage_at(directory_fd, "replace-auto.conf", owner_uid, owner_gid, "home", "new-secret-01", &undo, error, sizeof(error));
	CHECK(result == 0);
	CHECK(undo.existed == 1);
	CHECK(undo.automatic == 1);
	CHECK(strcmp(undo.passphrase, "old-secret-01") == 0);
	expect_profile("replace-auto.conf", "home", "new-secret-01", 0, __LINE__);

	/* The join failed: the earlier key and mode are back, in the same place. */
	result = wifi_store_rollback_at(directory_fd, "replace-auto.conf", owner_uid, owner_gid, "home", &undo, error, sizeof(error));
	CHECK(result == 0);
	expect_profile("replace-auto.conf", "home", "old-secret-01", 1, __LINE__);
	expect_profile("replace-auto.conf", "work", "work-secret-1", 1, __LINE__);
	CHECK(load("replace-auto.conf", &model) == 0);
	CHECK(model.profile_count == 2U);
	CHECK(find(&model, "home") == 0);
	CHECK(find(&model, "work") == 1);
	wifi_conf_model_clear(&model);

	/* The same again, and this time the join worked: the new key stays and is automatic. */
	result = wifi_store_stage_at(directory_fd, "replace-auto.conf", owner_uid, owner_gid, "home", "new-secret-01", &undo, error, sizeof(error));
	CHECK(result == 0);
	result = wifi_store_commit_at(directory_fd, "replace-auto.conf", owner_uid, owner_gid, "home", error, sizeof(error));
	CHECK(result == 0);
	expect_profile("replace-auto.conf", "home", "new-secret-01", 1, __LINE__);
	expect_profile("replace-auto.conf", "work", "work-secret-1", 1, __LINE__);
}

/* A network the person had turned automatic joining off for gets that mode back on a failed join. */
static void
test_stage_replaces_manual(void)
{
	struct wifi_store_undo undo;
	char error[WIFI_CONF_DIAGNOSTIC_MAX];
	int result;

	result = wifi_store_set_key_at(directory_fd, "replace-manual.conf", owner_uid, owner_gid, "lab", 3U, "old-secret-01", 13U, 0, error, sizeof(error));
	CHECK(result == 0);

	result = wifi_store_stage_at(directory_fd, "replace-manual.conf", owner_uid, owner_gid, "lab", "new-secret-01", &undo, error, sizeof(error));
	CHECK(result == 0);
	CHECK(undo.existed == 1);
	CHECK(undo.automatic == 0);
	result = wifi_store_rollback_at(directory_fd, "replace-manual.conf", owner_uid, owner_gid, "lab", &undo, error, sizeof(error));
	CHECK(result == 0);
	expect_profile("replace-manual.conf", "lab", "old-secret-01", 0, __LINE__);
}

/* The edges: committing or rolling back what is not there, forgetting. */
static void
test_commit_and_forget_edges(void)
{
	struct wifi_store_undo undo;
	char error[WIFI_CONF_DIAGNOSTIC_MAX];
	int result;

	result = wifi_store_set_key_at(directory_fd, "edges.conf", owner_uid, owner_gid, "one", 3U, "one-secret-01", 13U, 1, error, sizeof(error));
	CHECK(result == 0);

	/* A commit of a network that is gone says so. */
	errno = 0;
	result = wifi_store_commit_at(directory_fd, "edges.conf", owner_uid, owner_gid, "gone", error, sizeof(error));
	CHECK(result != 0);
	CHECK(errno == ENOENT);

	/* A rollback of a network that was not saved and is gone is as wanted. */
	memset(&undo, 0, sizeof(undo));
	result = wifi_store_rollback_at(directory_fd, "edges.conf", owner_uid, owner_gid, "gone", &undo, error, sizeof(error));
	CHECK(result == 0);

	/* Forgetting removes the network; forgetting it again is not an error. */
	result = wifi_store_forget_at(directory_fd, "edges.conf", owner_uid, owner_gid, "one", error, sizeof(error));
	CHECK(result == 0);
	expect_absent("edges.conf", "one", __LINE__);
	result = wifi_store_forget_at(directory_fd, "edges.conf", owner_uid, owner_gid, "one", error, sizeof(error));
	CHECK(result == 0);

	/* A store that does not exist has nothing to forget either. */
	result = wifi_store_forget_at(directory_fd, "edges-missing.conf", owner_uid, owner_gid, "one", error, sizeof(error));
	CHECK(result == 0);
}

/* A key outside the bounds is refused and the store is untouched. */
static void
test_refused_stage_changes_nothing(void)
{
	struct wifi_store_undo undo;
	char error[WIFI_CONF_DIAGNOSTIC_MAX];
	int result;

	result = wifi_store_set_key_at(directory_fd, "refused.conf", owner_uid, owner_gid, "net", 3U, "net-secret-01", 13U, 1, error, sizeof(error));
	CHECK(result == 0);

	errno = 0;
	result = wifi_store_stage_at(directory_fd, "refused.conf", owner_uid, owner_gid, "net", "short", &undo, error, sizeof(error));
	CHECK(result != 0);
	CHECK(errno == EINVAL);
	expect_profile("refused.conf", "net", "net-secret-01", 1, __LINE__);
}

/* A write that fails midway leaves the store as it was, and says so. */
static void
test_store_failure_changes_nothing(void)
{
	struct wifi_store_undo undo;
	char error[WIFI_CONF_DIAGNOSTIC_MAX];
	int result;

	result = wifi_store_set_key_at(directory_fd, "failure.conf", owner_uid, owner_gid, "net", 3U, "net-secret-01", 13U, 1, error, sizeof(error));
	CHECK(result == 0);

	/* The stage cannot write: the old key and mode stay. */
	wifi_store_test_fail_once(WIFI_STORE_TEST_TEMP_WRITE, EIO);
	errno = 0;
	result = wifi_store_stage_at(directory_fd, "failure.conf", owner_uid, owner_gid, "net", "new-secret-01", &undo, error, sizeof(error));
	CHECK(result != 0);
	CHECK(errno == EIO);
	CHECK(strstr(error, "new-secret") == NULL);
	expect_profile("failure.conf", "net", "net-secret-01", 1, __LINE__);

	/* A rollback that cannot write is told, and the staged profile stays (manual). */
	result = wifi_store_stage_at(directory_fd, "failure.conf", owner_uid, owner_gid, "net", "new-secret-01", &undo, error, sizeof(error));
	CHECK(result == 0);
	wifi_store_test_fail_once(WIFI_STORE_TEST_TEMP_WRITE, EIO);
	errno = 0;
	result = wifi_store_rollback_at(directory_fd, "failure.conf", owner_uid, owner_gid, "net", &undo, error, sizeof(error));
	CHECK(result != 0);
	CHECK(errno == EIO);
	expect_profile("failure.conf", "net", "new-secret-01", 0, __LINE__);

	/* Tried again it works. */
	result = wifi_store_rollback_at(directory_fd, "failure.conf", owner_uid, owner_gid, "net", &undo, error, sizeof(error));
	CHECK(result == 0);
	expect_profile("failure.conf", "net", "net-secret-01", 1, __LINE__);
}

/* A record of what a staged key replaced is wiped. */
static void
test_undo_clear(void)
{
	struct wifi_store_undo undo;
	size_t index;
	int zero;

	undo.existed = 1;
	undo.automatic = 1;
	memset(undo.passphrase, 'k', sizeof(undo.passphrase) - 1U);
	undo.passphrase[sizeof(undo.passphrase) - 1U] = '\0';
	wifi_store_undo_clear(&undo);
	zero = 1;
	for (index = 0; index < sizeof(undo.passphrase); index++) {
		if (undo.passphrase[index] != '\0')
			zero = 0;
	}
	CHECK(zero);
	CHECK(undo.existed == 0);
}

/*
 * What networkd and the compositor do after a join of a saved network
 * failed: the saved key is removed when the network refused it, and kept
 * for any other failure (the compositor does it through a rollback of a
 * network that was not saved, networkd through a forget).
 */
static void
after_failed_join(
	const char *target,
	const char *ssid,
	int error,
	int l2_succeeded)
{
	char message[WIFI_CONF_DIAGNOSTIC_MAX];
	int removes;
	int result;

	removes = networkd_wifi_refusal_removes_key(error, l2_succeeded);
	if (!removes)
		return;
	result = wifi_store_forget_at(directory_fd, target, owner_uid, owner_gid, ssid, message, sizeof(message));
	CHECK(result == 0);
}

/* A key the network refused is removed from its store; a failure of the device or the air leaves it. */
static void
test_refused_key_removed(void)
{
	static const int kept[] = { EIO, ENXIO, ENODEV, ETIMEDOUT, ENETUNREACH, EBUSY, EPROTO };
	char error[WIFI_CONF_DIAGNOSTIC_MAX];
	size_t index;
	int result;

	result = wifi_store_set_key_at(directory_fd, "refusal-removes.conf", owner_uid, owner_gid, "home", 4U, "home-secret-1", 13U, 1, error, sizeof(error));
	CHECK(result == 0);
	result = wifi_store_set_key_at(directory_fd, "refusal-removes.conf", owner_uid, owner_gid, "work", 4U, "work-secret-1", 13U, 1, error, sizeof(error));
	CHECK(result == 0);

	/* No failure but the network's refusal removes the key. */
	for (index = 0; index < sizeof(kept) / sizeof(kept[0]); index++) {
		after_failed_join("refusal-removes.conf", "home", kept[index], 0);
		expect_profile("refusal-removes.conf", "home", "home-secret-1", 1, __LINE__);
	}

	/* A refusal after the link came up (the address, say) is not the key's fault either. */
	after_failed_join("refusal-removes.conf", "home", EACCES, 1);
	expect_profile("refusal-removes.conf", "home", "home-secret-1", 1, __LINE__);

	/* The refusal removes that key and no other. */
	after_failed_join("refusal-removes.conf", "home", EACCES, 0);
	expect_absent("refusal-removes.conf", "home", __LINE__);
	expect_profile("refusal-removes.conf", "work", "work-secret-1", 1, __LINE__);
	expect_count("refusal-removes.conf", 1U, __LINE__);

	/* A second refusal of what is already gone is no error. */
	after_failed_join("refusal-removes.conf", "home", EACCES, 0);
	expect_count("refusal-removes.conf", 1U, __LINE__);
}

/* A key that had worked before, and was made automatic by a commit, is removed all the same when the network refuses it. */
static void
test_refused_key_removed_whatever_it_did(void)
{
	struct wifi_store_undo undo;
	struct wifi_store_undo none;
	char error[WIFI_CONF_DIAGNOSTIC_MAX];
	int result;

	/* The key was typed, joined and committed (automatic), and has worked since. */
	result = wifi_store_stage_at(directory_fd, "worked.conf", owner_uid, owner_gid, "cafe", "cafe-secret-1", &undo, error, sizeof(error));
	CHECK(result == 0);
	result = wifi_store_commit_at(directory_fd, "worked.conf", owner_uid, owner_gid, "cafe", error, sizeof(error));
	CHECK(result == 0);
	expect_profile("worked.conf", "cafe", "cafe-secret-1", 1, __LINE__);

	/* The network refuses it one day: networkd's way. */
	after_failed_join("worked.conf", "cafe", EACCES, 0);
	expect_absent("worked.conf", "cafe", __LINE__);

	/* The compositor's way: a rollback with the record of a network that was not saved. */
	result = wifi_store_stage_at(directory_fd, "worked2.conf", owner_uid, owner_gid, "cafe", "cafe-secret-1", &undo, error, sizeof(error));
	CHECK(result == 0);
	result = wifi_store_commit_at(directory_fd, "worked2.conf", owner_uid, owner_gid, "cafe", error, sizeof(error));
	CHECK(result == 0);
	memset(&none, 0, sizeof(none));
	result = wifi_store_rollback_at(directory_fd, "worked2.conf", owner_uid, owner_gid, "cafe", &none, error, sizeof(error));
	CHECK(result == 0);
	expect_absent("worked2.conf", "cafe", __LINE__);
}
