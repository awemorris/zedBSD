/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for networkd's runtime Wi-Fi state persistence and restoration
 * (userland/base/networkd/wifi-state.c).
 *
 * Verifies round-trip formatting and atomic file writing/reading (mode 0600,
 * directory mode 0700), strict rejection of malformed/corrupt/duplicate/
 * oversized records and session-limit overflows, missing-file ENOENT handling,
 * suppression of restoration when /var/db/wifi-off exists or enabled is 0,
 * and utmpx seat0 USER_PROCESS matching with username-to-UID lookup.
 *
 * Build and run:
 *   sh tests/networkd-wifi-state-host-test.sh [BUILD_DIR]
 */

#include "userland/base/networkd/wifi-state.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utmpx.h>

/* Counts of executed and failed checks. */
static unsigned checks;
static unsigned failures;

/* Base scratch directory under build/tmp supplied by the test runner. */
static const char *work_root;

/* Simulated active seat0 session UIDs for plan_restore tests. */
struct fake_active_set {
	uid_t uids[NETWORKD_WIFI_STATE_SESSION_MAX];
	size_t count;
};

/* Simulated password database entry for utmpx username-to-UID tests. */
struct fake_passwd_entry {
	const char *name;
	uid_t uid;
};

static void check_cond(int condition, const char *what, int line);
static int write_raw_file(const char *path, const char *bytes, size_t length, mode_t mode);
static int fake_session_active(uid_t uid, void *context);
static int fake_uid_lookup(const char *username, uid_t *uid, void *context);
static void test_round_trip_and_modes(void);
static void test_corrupt_and_limits(void);
static void test_missing_file_enoent(void);
static void test_wifi_off_blocks_restore(void);
static void test_disabled_keeps_active_sessions(void);
static void test_utmpx_matching_and_filtering(void);
static void test_owner_logout_restore(void);
static void test_paused_format_and_parse(void);
static void test_paused_restore_and_is_paused(void);
static void test_permission_and_symlink_safety(void);

/*
 * Runs all runtime Wi-Fi state host checks.
 */
int
main(
	int argc,
	char **argv)
{
	/* Requires the scratch directory path from the runner script. */
	if (argc < 2 || argv[1] == NULL || argv[1][0] == '\0') {
		fprintf(stderr, "usage: %s WORKDIR\n", argc > 0 ? argv[0] : "test");
		return 2;
	}
	work_root = argv[1];

	/* Runs each verification group. */
	test_round_trip_and_modes();
	test_corrupt_and_limits();
	test_missing_file_enoent();
	test_wifi_off_blocks_restore();
	test_disabled_keeps_active_sessions();
	test_utmpx_matching_and_filtering();
	test_owner_logout_restore();
	test_paused_format_and_parse();
	test_paused_restore_and_is_paused();
	test_permission_and_symlink_safety();

	/* Reports the summary and exits nonzero if any check failed. */
	printf("networkd-wifi-state-host-test: %u checks, %u failed\n", checks, failures);
	if (failures != 0U) {
		printf("networkd-wifi-state-host-test: FAIL\n");
		return 1;
	}

	/* Succeeded: all checks passed. */
	printf("networkd-wifi-state-host-test: PASS\n");
	return 0;
}

/* Records one check outcome and prints the line on failure. */
static void
check_cond(
	int condition,
	const char *what,
	int line)
{
	/* Counts every check and logs mismatches without aborting early. */
	checks++;
	if (condition)
		return;
	failures++;
	printf("FAIL: line %d: %s\n", line, what);
}

/* Writes raw bytes to path with an explicit mode for negative parser/file tests. */
static int
write_raw_file(
	const char *path,
	const char *bytes,
	size_t length,
	mode_t mode)
{
	int descriptor;
	ssize_t written;
	int chmod_ok;

	/* Creates or truncates the test fixture file. */
	descriptor = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
	if (descriptor < 0)
		return -1;
	if (length > 0U) {
		written = write(descriptor, bytes, length);
		if (written != (ssize_t)length) {
			(void)close(descriptor);
			return -1;
		}
	}
	chmod_ok = fchmod(descriptor, mode);
	(void)close(descriptor);
	if (chmod_ok != 0)
		return -1;

	/* Succeeded: fixture file written. */
	return 0;
}

/* Reports whether uid is present in the test's fake active seat0 set. */
static int
fake_session_active(
	uid_t uid,
	void *context)
{
	const struct fake_active_set *set;
	size_t index;

	/* Scans the configured active UIDs. */
	set = context;
	for (index = 0U; index < set->count; index++) {
		if (set->uids[index] == uid)
			return 1;
	}

	/* Not active. */
	return 0;
}

/* Looks up a username in the test's fake passwd table. */
static int
fake_uid_lookup(
	const char *username,
	uid_t *uid,
	void *context)
{
	const struct fake_passwd_entry *table;
	size_t index;

	/* Scans the NUL-terminated table for a matching login name. */
	table = context;
	for (index = 0U; table[index].name != NULL; index++) {
		if (strcmp(table[index].name, username) == 0) {
			*uid = table[index].uid;
			return 1;
		}
	}

	/* Unknown user. */
	return 0;
}

/* Tests atomic file write, mode 0700/0600 enforcement, overwrite, and read-back. */
static void
test_round_trip_and_modes(
	void)
{
	char dir[256];
	char path[320];
	struct networkd_wifi_state input;
	struct networkd_wifi_state loaded;
	struct stat dir_stat;
	struct stat file_stat;
	int wrote;
	int read_ok;
	int stat_ok;

	/* Builds paths inside the scratch workspace. */
	(void)snprintf(dir, sizeof(dir), "%s/rt-dir", work_root);
	(void)snprintf(path, sizeof(path), "%s/wifi-state", dir);

	/* Writes an enabled state with owner 1000 and two sessions. */
	networkd_wifi_state_init(&input);
	input.enabled = 1;
	input.owner_uid = (uid_t)1000;
	input.sessions[0] = (uid_t)1000;
	input.sessions[1] = (uid_t)1001;
	input.session_count = 2U;
	wrote = networkd_wifi_state_write_file(dir, path, &input);
	check_cond(wrote == 0, "write_file succeeds", __LINE__);

	/* Verifies private directory (0700) and file (0600) permissions. */
	stat_ok = lstat(dir, &dir_stat);
	check_cond(stat_ok == 0 && (dir_stat.st_mode & 0777U) == 0700U,
		   "directory mode is 0700", __LINE__);
	stat_ok = lstat(path, &file_stat);
	check_cond(stat_ok == 0 && (file_stat.st_mode & 0777U) == 0600U,
		   "state file mode is 0600", __LINE__);

	/* Reads the state back and verifies every field. */
	read_ok = networkd_wifi_state_read_file(path, &loaded);
	check_cond(read_ok == 0, "read_file succeeds", __LINE__);
	check_cond(loaded.enabled == 1, "loaded enabled == 1", __LINE__);
	check_cond(loaded.owner_uid == (uid_t)1000, "loaded owner == 1000", __LINE__);
	check_cond(loaded.session_count == 2U, "loaded session_count == 2", __LINE__);
	check_cond(loaded.sessions[0] == (uid_t)1000 && loaded.sessions[1] == (uid_t)1001,
		   "loaded sessions preserve order", __LINE__);

	/* Overwrites atomically with maximum allowed sessions and verifies round-trip. */
	networkd_wifi_state_init(&input);
	input.enabled = 1;
	input.owner_uid = (uid_t)0;
	input.session_count = NETWORKD_WIFI_STATE_SESSION_MAX;
	input.sessions[0] = (uid_t)100;
	input.sessions[1] = (uid_t)200;
	input.sessions[2] = (uid_t)300;
	input.sessions[3] = (uid_t)400;
	input.sessions[4] = (uid_t)500;
	input.sessions[5] = (uid_t)600;
	input.sessions[6] = (uid_t)700;
	input.sessions[7] = (uid_t)800;
	wrote = networkd_wifi_state_write_file(dir, path, &input);
	check_cond(wrote == 0, "overwrite with max sessions succeeds", __LINE__);
	read_ok = networkd_wifi_state_read_file(path, &loaded);
	check_cond(read_ok == 0 && loaded.owner_uid == (uid_t)0 &&
		   loaded.session_count == NETWORKD_WIFI_STATE_SESSION_MAX &&
		   loaded.sessions[7] == (uid_t)800,
		   "max sessions round-trip", __LINE__);
}

/* Tests strict rejection of corrupt records, duplicates, bad UIDs, and > max sessions. */
static void
test_corrupt_and_limits(
	void)
{
	static const char *const bad_inputs[] = {
		"",
		"enabled 2\nowner 0\n",
		"enabled 1\n",
		"owner 1000\n",
		"enabled 1\nenabled 1\nowner 0\n",
		"enabled 1\nowner 0\nowner 1000\n",
		"enabled 1\nowner -1\n",
		"enabled 1\nowner 4294967295\n",
		"enabled 1\nowner 99999999999999\n",
		"enabled 1\nowner 1000 extra\n",
		"enabled 1\nowner 1000\nsession 1000\nsession 1000\n",
		"enabled 1\nowner 1000\nunknown 1\n",
		"enabled 1\nowner 1000",
		"enabled 1\r\nowner 1000\r\n",
		"enabled 1\nowner 1000\n\n",
		"enabled 1\nowner 1000\nsession 1\nsession 2\nsession 3\nsession 4\nsession 5\nsession 6\nsession 7\nsession 8\nsession 9\n"
	};
	static const char nul_input[] = "enabled 1\nowner 1000\0\n";
	struct networkd_wifi_state parsed;
	size_t index;
	int result;

	/* Rejects each malformed or over-limit text fixture with EINVAL. */
	for (index = 0U; index < sizeof(bad_inputs) / sizeof(bad_inputs[0]); index++) {
		errno = 0;
		result = networkd_wifi_state_parse(bad_inputs[index],
						   strlen(bad_inputs[index]),
						   &parsed);
		check_cond(result == -1 && errno == EINVAL,
			   "malformed input rejected with EINVAL", __LINE__);
	}

	/* Rejects embedded NUL bytes. */
	errno = 0;
	result = networkd_wifi_state_parse(nul_input, sizeof(nul_input) - 1U, &parsed);
	check_cond(result == -1 && errno == EINVAL,
		   "embedded NUL rejected with EINVAL", __LINE__);

	/* Accepts enabled 0 without an explicit owner line (defaults owner to 0). */
	result = networkd_wifi_state_parse("enabled 0\n", 10U, &parsed);
	check_cond(result == 0 && parsed.enabled == 0 && parsed.owner_uid == (uid_t)0,
		   "enabled 0 without owner accepted", __LINE__);
}

/* Tests that a missing state file reports ENOENT cleanly (normal boot). */
static void
test_missing_file_enoent(
	void)
{
	char missing_path[256];
	char off_path[256];
	struct networkd_wifi_restore_plan plan;
	struct fake_active_set active;
	int result;

	/* Points at a non-existent runtime state file. */
	(void)snprintf(missing_path, sizeof(missing_path), "%s/does-not-exist", work_root);
	(void)snprintf(off_path, sizeof(off_path), "%s/no-wifi-off", work_root);
	memset(&active, 0, sizeof(active));
	errno = 0;
	result = networkd_wifi_state_plan_restore(missing_path,
						  off_path,
						  fake_session_active,
						  &active,
						  &plan);
	check_cond(result == -1 && errno == ENOENT,
		   "missing state file returns ENOENT", __LINE__);
	check_cond(plan.restore_enable == 0 && plan.session_count == 0U,
		   "plan stays empty on ENOENT", __LINE__);
}

/* Tests that an existing /var/db/wifi-off suppresses Wi-Fi re-enable. */
static void
test_wifi_off_blocks_restore(
	void)
{
	char dir[256];
	char state_path[320];
	char off_path[320];
	struct networkd_wifi_state state;
	struct networkd_wifi_restore_plan plan;
	struct fake_active_set active;
	int wrote;
	int result;

	/* Writes an enabled state file alongside a wifi-off marker file. */
	(void)snprintf(dir, sizeof(dir), "%s/off-dir", work_root);
	(void)snprintf(state_path, sizeof(state_path), "%s/wifi-state", dir);
	(void)snprintf(off_path, sizeof(off_path), "%s/wifi-off", work_root);
	networkd_wifi_state_init(&state);
	state.enabled = 1;
	state.owner_uid = (uid_t)1000;
	state.sessions[0] = (uid_t)1000;
	state.session_count = 1U;
	wrote = networkd_wifi_state_write_file(dir, state_path, &state);
	check_cond(wrote == 0, "write state for wifi-off test", __LINE__);
	wrote = write_raw_file(off_path, "", 0U, 0644);
	check_cond(wrote == 0, "create wifi-off fixture", __LINE__);

	/* Plans restore: session is kept, but restore_enable must be 0. */
	memset(&active, 0, sizeof(active));
	active.uids[0] = (uid_t)1000;
	active.count = 1U;
	result = networkd_wifi_state_plan_restore(state_path,
						  off_path,
						  fake_session_active,
						  &active,
						  &plan);
	check_cond(result == 0, "plan_restore succeeds with wifi-off", __LINE__);
	check_cond(plan.restore_enable == 0, "wifi-off suppresses restore_enable", __LINE__);
	check_cond(plan.session_count == 1U && plan.sessions[0] == (uid_t)1000,
		   "active session still restored when wifi-off exists", __LINE__);
}

/* Tests that enabled 0 does not re-enable Wi-Fi while still filtering sessions. */
static void
test_disabled_keeps_active_sessions(
	void)
{
	char dir[256];
	char state_path[320];
	char off_path[320];
	struct networkd_wifi_state state;
	struct networkd_wifi_restore_plan plan;
	struct fake_active_set active;
	int wrote;
	int result;

	/* Writes a disabled state with two sessions, only one active. */
	(void)snprintf(dir, sizeof(dir), "%s/dis-dir", work_root);
	(void)snprintf(state_path, sizeof(state_path), "%s/wifi-state", dir);
	(void)snprintf(off_path, sizeof(off_path), "%s/absent-wifi-off", work_root);
	networkd_wifi_state_init(&state);
	state.enabled = 0;
	state.owner_uid = (uid_t)0;
	state.sessions[0] = (uid_t)1000;
	state.sessions[1] = (uid_t)1002;
	state.session_count = 2U;
	wrote = networkd_wifi_state_write_file(dir, state_path, &state);
	check_cond(wrote == 0, "write disabled state", __LINE__);

	/* Plans restore with only uid 1002 active. */
	memset(&active, 0, sizeof(active));
	active.uids[0] = (uid_t)1002;
	active.count = 1U;
	result = networkd_wifi_state_plan_restore(state_path,
						  off_path,
						  fake_session_active,
						  &active,
						  &plan);
	check_cond(result == 0, "plan_restore succeeds for disabled state", __LINE__);
	check_cond(plan.restore_enable == 0, "disabled state keeps restore_enable == 0", __LINE__);
	check_cond(plan.session_count == 1U && plan.sessions[0] == (uid_t)1002,
		   "only active session survives filtering", __LINE__);
}

/* Tests utmpx seat0 matching and session filtering in restore planning. */
static void
test_utmpx_matching_and_filtering(
	void)
{
	static const struct fake_passwd_entry passwd_table[] = {
		{ "alice", (uid_t)1000 },
		{ "bob", (uid_t)1001 },
		{ "maxuser8", (uid_t)1008 },
		{ NULL, (uid_t)0 }
	};
	char full_user[8];
	char dir[256];
	char state_path[320];
	char off_path[320];
	struct networkd_wifi_state state;
	struct networkd_wifi_restore_plan plan;
	struct fake_active_set active;
	int matched;
	int wrote;
	int result;

	/* Exact seat0 USER_PROCESS match for alice (uid 1000). */
	matched = networkd_wifi_state_utmpx_matches(USER_PROCESS,
						    "seat0", 6U,
						    "alice", 6U,
						    (uid_t)1000,
						    fake_uid_lookup,
						    (void *)passwd_table);
	check_cond(matched == 1, "seat0 USER_PROCESS alice matches uid 1000", __LINE__);

	/* Non-seat0 line must be rejected. */
	matched = networkd_wifi_state_utmpx_matches(USER_PROCESS,
						    "ttyv0", 6U,
						    "alice", 6U,
						    (uid_t)1000,
						    fake_uid_lookup,
						    (void *)passwd_table);
	check_cond(matched == 0, "ttyv0 line is rejected", __LINE__);

	/* Non-USER_PROCESS record (DEAD_PROCESS) must be rejected. */
	matched = networkd_wifi_state_utmpx_matches(DEAD_PROCESS,
						    "seat0", 6U,
						    "alice", 6U,
						    (uid_t)1000,
						    fake_uid_lookup,
						    (void *)passwd_table);
	check_cond(matched == 0, "DEAD_PROCESS is rejected", __LINE__);

	/* Different UID must be rejected. */
	matched = networkd_wifi_state_utmpx_matches(USER_PROCESS,
						    "seat0", 6U,
						    "bob", 4U,
						    (uid_t)1000,
						    fake_uid_lookup,
						    (void *)passwd_table);
	check_cond(matched == 0, "bob does not match uid 1000", __LINE__);

	/* Unknown login name must be rejected. */
	matched = networkd_wifi_state_utmpx_matches(USER_PROCESS,
						    "seat0", 6U,
						    "ghost", 6U,
						    (uid_t)1000,
						    fake_uid_lookup,
						    (void *)passwd_table);
	check_cond(matched == 0, "unknown login is rejected", __LINE__);

	/* Full-width non-NUL-terminated ut_user field is handled safely. */
	memcpy(full_user, "maxuser8", 8U);
	matched = networkd_wifi_state_utmpx_matches(USER_PROCESS,
						    "seat0", 5U,
						    full_user, sizeof(full_user),
						    (uid_t)1008,
						    fake_uid_lookup,
						    (void *)passwd_table);
	check_cond(matched == 1, "non-NUL-terminated fixed-width ut_user matches", __LINE__);

	/* End-to-end restore plan drops inactive UIDs while keeping active ones and owner. */
	(void)snprintf(dir, sizeof(dir), "%s/flt-dir", work_root);
	(void)snprintf(state_path, sizeof(state_path), "%s/wifi-state", dir);
	(void)snprintf(off_path, sizeof(off_path), "%s/absent-wifi-off", work_root);
	networkd_wifi_state_init(&state);
	state.enabled = 1;
	state.owner_uid = (uid_t)1000;
	state.sessions[0] = (uid_t)2000;
	state.sessions[1] = (uid_t)1000;
	state.sessions[2] = (uid_t)2001;
	state.sessions[3] = (uid_t)1001;
	state.session_count = 4U;
	wrote = networkd_wifi_state_write_file(dir, state_path, &state);
	check_cond(wrote == 0, "write state for filtering test", __LINE__);

	memset(&active, 0, sizeof(active));
	active.uids[0] = (uid_t)1000;
	active.uids[1] = (uid_t)1001;
	active.count = 2U;
	result = networkd_wifi_state_plan_restore(state_path,
						  off_path,
						  fake_session_active,
						  &active,
						  &plan);
	check_cond(result == 0, "plan_restore succeeds for enabled state", __LINE__);
	check_cond(plan.restore_enable == 1 && plan.owner_uid == (uid_t)1000,
		   "plan enables wifi for owner 1000", __LINE__);
	check_cond(plan.session_count == 2U &&
		   plan.sessions[0] == (uid_t)1000 &&
		   plan.sessions[1] == (uid_t)1001,
		   "inactive UIDs dropped and active UIDs keep oldest-first order", __LINE__);
}

/* Tests policy owner handling across all recorded-session logout combinations. */
static void
test_owner_logout_restore(
	void)
{
	char dir[256];
	char state_path[320];
	char off_path[320];
	struct networkd_wifi_state state;
	struct networkd_wifi_restore_plan plan;
	struct fake_active_set active;
	int wrote;
	int result;

	/* Prepares shared scratch paths with no /var/db/wifi-off marker. */
	(void)snprintf(dir, sizeof(dir), "%s/owner-dir", work_root);
	(void)snprintf(state_path, sizeof(state_path), "%s/wifi-state", dir);
	(void)snprintf(off_path, sizeof(off_path), "%s/absent-wifi-off", work_root);

	/* Owner 1000 with session 1000 still active on seat0 keeps ownership. */
	networkd_wifi_state_init(&state);
	state.enabled = 1;
	state.owner_uid = (uid_t)1000;
	state.sessions[0] = (uid_t)1000;
	state.session_count = 1U;
	wrote = networkd_wifi_state_write_file(dir, state_path, &state);
	check_cond(wrote == 0, "write owner 1000 session 1000 state", __LINE__);
	memset(&active, 0, sizeof(active));
	active.uids[0] = (uid_t)1000;
	active.count = 1U;
	result = networkd_wifi_state_plan_restore(state_path,
						  off_path,
						  fake_session_active,
						  &active,
						  &plan);
	check_cond(result == 0 && plan.restore_enable == 1 &&
		   plan.owner_uid == (uid_t)1000 &&
		   plan.session_count == 1U && plan.sessions[0] == (uid_t)1000,
		   "active owner keeps ownership", __LINE__);

	/* Owner 1000 with session 1000 no longer active falls back to uid 0. */
	memset(&active, 0, sizeof(active));
	result = networkd_wifi_state_plan_restore(state_path,
						  off_path,
						  fake_session_active,
						  &active,
						  &plan);
	check_cond(result == 0 && plan.restore_enable == 1 &&
		   plan.owner_uid == (uid_t)0 && plan.session_count == 0U,
		   "logged-out owner falls back to uid 0", __LINE__);

	/* Owner 1000 gone while uid 1001 logged in still falls back to uid 0. */
	memset(&active, 0, sizeof(active));
	active.uids[0] = (uid_t)1001;
	active.count = 1U;
	result = networkd_wifi_state_plan_restore(state_path,
						  off_path,
						  fake_session_active,
						  &active,
						  &plan);
	check_cond(result == 0 && plan.restore_enable == 1 &&
		   plan.owner_uid == (uid_t)0 && plan.session_count == 0U,
		   "logged-out owner falls back to uid 0 when another user logs in", __LINE__);

	/* Owner 1000 who logged out and back in is active again and keeps ownership. */
	memset(&active, 0, sizeof(active));
	active.uids[0] = (uid_t)1000;
	active.count = 1U;
	result = networkd_wifi_state_plan_restore(state_path,
						  off_path,
						  fake_session_active,
						  &active,
						  &plan);
	check_cond(result == 0 && plan.restore_enable == 1 &&
		   plan.owner_uid == (uid_t)1000 &&
		   plan.session_count == 1U && plan.sessions[0] == (uid_t)1000,
		   "re-logged-in owner retains ownership", __LINE__);

	/* NULL session_active treats all sessions as inactive -> owner 0. */
	result = networkd_wifi_state_plan_restore(state_path,
						  off_path,
						  NULL,
						  NULL,
						  &plan);
	check_cond(result == 0 && plan.restore_enable == 1 &&
		   plan.owner_uid == (uid_t)0 && plan.session_count == 0U,
		   "NULL session callback drops owner recorded in sessions", __LINE__);

	/* Owner 1000 leaving while session 1001 stays resets owner to 0 and keeps 1001. */
	networkd_wifi_state_init(&state);
	state.enabled = 1;
	state.owner_uid = (uid_t)1000;
	state.sessions[0] = (uid_t)1000;
	state.sessions[1] = (uid_t)1001;
	state.session_count = 2U;
	wrote = networkd_wifi_state_write_file(dir, state_path, &state);
	check_cond(wrote == 0, "write owner 1000 sessions 1000 and 1001 state", __LINE__);
	memset(&active, 0, sizeof(active));
	active.uids[0] = (uid_t)1001;
	active.count = 1U;
	result = networkd_wifi_state_plan_restore(state_path,
						  off_path,
						  fake_session_active,
						  &active,
						  &plan);
	check_cond(result == 0 && plan.restore_enable == 1 &&
		   plan.owner_uid == (uid_t)0 &&
		   plan.session_count == 1U && plan.sessions[0] == (uid_t)1001,
		   "owner leaving resets owner to 0 while keeping remaining session", __LINE__);

	/* Non-owner 1001 leaving while owner 1000 stays keeps owner 1000. */
	memset(&active, 0, sizeof(active));
	active.uids[0] = (uid_t)1000;
	active.count = 1U;
	result = networkd_wifi_state_plan_restore(state_path,
						  off_path,
						  fake_session_active,
						  &active,
						  &plan);
	check_cond(result == 0 && plan.restore_enable == 1 &&
		   plan.owner_uid == (uid_t)1000 &&
		   plan.session_count == 1U && plan.sessions[0] == (uid_t)1000,
		   "non-owner leaving keeps owner 1000", __LINE__);

	/* Owner 1000 not listed in sessions (terminal/ssh enable) keeps ownership. */
	networkd_wifi_state_init(&state);
	state.enabled = 1;
	state.owner_uid = (uid_t)1000;
	state.sessions[0] = (uid_t)1001;
	state.session_count = 1U;
	wrote = networkd_wifi_state_write_file(dir, state_path, &state);
	check_cond(wrote == 0, "write non-session owner 1000 state", __LINE__);
	memset(&active, 0, sizeof(active));
	result = networkd_wifi_state_plan_restore(state_path,
						  off_path,
						  fake_session_active,
						  &active,
						  &plan);
	check_cond(result == 0 && plan.restore_enable == 1 &&
		   plan.owner_uid == (uid_t)1000 && plan.session_count == 0U,
		   "owner not listed in sessions keeps ownership", __LINE__);

	/* Root owner with root session logged out keeps owner 0. */
	networkd_wifi_state_init(&state);
	state.enabled = 1;
	state.owner_uid = (uid_t)0;
	state.sessions[0] = (uid_t)0;
	state.session_count = 1U;
	wrote = networkd_wifi_state_write_file(dir, state_path, &state);
	check_cond(wrote == 0, "write owner 0 session 0 state", __LINE__);
	memset(&active, 0, sizeof(active));
	result = networkd_wifi_state_plan_restore(state_path,
						  off_path,
						  fake_session_active,
						  &active,
						  &plan);
	check_cond(result == 0 && plan.restore_enable == 1 &&
		   plan.owner_uid == (uid_t)0 && plan.session_count == 0U,
		   "root logout keeps owner 0", __LINE__);
}

/* Tests formatting, parsing, compatibility, and validation of the paused field. */
static void
test_paused_format_and_parse(
	void)
{
	static const char *const bad_paused_inputs[] = {
		"enabled 1\nowner 1000\npaused 2\n",
		"enabled 1\nowner 1000\npaused 1\npaused 1\n",
		"enabled 1\nowner 1000\npaused 0\npaused 1\n",
		"enabled 1\nowner 1000\npaused\n",
		"enabled 1\nowner 1000\npaused \n",
		"enabled 1\nowner 1000\npaused 1 x\n"
	};
	char dir[256];
	char path[320];
	char formatted[256];
	struct networkd_wifi_state input;
	struct networkd_wifi_state loaded;
	size_t formatted_length;
	size_t index;
	int result;

	/* Formats and round-trips paused == 1 through both memory and disk. */
	(void)snprintf(dir, sizeof(dir), "%s/paused-dir", work_root);
	(void)snprintf(path, sizeof(path), "%s/wifi-state", dir);
	networkd_wifi_state_init(&input);
	input.enabled = 1;
	input.owner_uid = (uid_t)1000;
	input.paused = 1;
	input.sessions[0] = (uid_t)1000;
	input.session_count = 1U;
	result = networkd_wifi_state_format(&input,
					    formatted,
					    sizeof(formatted),
					    &formatted_length);
	check_cond(result == 0 &&
		   strcmp(formatted, "enabled 1\nowner 1000\npaused 1\nsession 1000\n") == 0,
		   "paused 1 formats directly after owner", __LINE__);
	result = networkd_wifi_state_write_file(dir, path, &input);
	check_cond(result == 0, "write paused 1 state file", __LINE__);
	result = networkd_wifi_state_read_file(path, &loaded);
	check_cond(result == 0 && loaded.enabled == 1 &&
		   loaded.owner_uid == (uid_t)1000 && loaded.paused == 1 &&
		   loaded.session_count == 1U && loaded.sessions[0] == (uid_t)1000,
		   "paused 1 round-trips through disk", __LINE__);

	/* Formats paused == 0 without emitting a paused line. */
	networkd_wifi_state_init(&input);
	input.enabled = 1;
	input.owner_uid = (uid_t)1000;
	input.paused = 0;
	result = networkd_wifi_state_format(&input,
					    formatted,
					    sizeof(formatted),
					    &formatted_length);
	check_cond(result == 0 && strstr(formatted, "paused") == NULL,
		   "paused 0 omits paused line", __LINE__);

	/* Parses an older record without a paused line as paused == 0. */
	result = networkd_wifi_state_parse("enabled 1\nowner 1000\nsession 1000\n",
					   34U,
					   &loaded);
	check_cond(result == 0 && loaded.enabled == 1 &&
		   loaded.owner_uid == (uid_t)1000 && loaded.paused == 0,
		   "record without paused line parses as paused == 0", __LINE__);

	/* Accepts explicit paused 0 line. */
	result = networkd_wifi_state_parse("enabled 1\nowner 1000\npaused 0\n",
					   30U,
					   &loaded);
	check_cond(result == 0 && loaded.paused == 0,
		   "explicit paused 0 line accepted", __LINE__);

	/* Allows enabled 0 with paused 1 in format and parse (ignored on restore). */
	networkd_wifi_state_init(&input);
	input.enabled = 0;
	input.owner_uid = (uid_t)1000;
	input.paused = 1;
	result = networkd_wifi_state_format(&input,
					    formatted,
					    sizeof(formatted),
					    &formatted_length);
	check_cond(result == 0, "format allows enabled 0 with paused 1", __LINE__);
	result = networkd_wifi_state_parse(formatted, formatted_length, &loaded);
	check_cond(result == 0 && loaded.enabled == 0 && loaded.paused == 1,
		   "parse allows enabled 0 with paused 1", __LINE__);

	/* Rejects out-of-range paused values in format with EINVAL. */
	networkd_wifi_state_init(&input);
	input.enabled = 1;
	input.paused = 2;
	errno = 0;
	result = networkd_wifi_state_format(&input,
					    formatted,
					    sizeof(formatted),
					    &formatted_length);
	check_cond(result == -1 && errno == EINVAL,
		   "format rejects paused == 2 with EINVAL", __LINE__);
	input.paused = -1;
	errno = 0;
	result = networkd_wifi_state_format(&input,
					    formatted,
					    sizeof(formatted),
					    &formatted_length);
	check_cond(result == -1 && errno == EINVAL,
		   "format rejects paused == -1 with EINVAL", __LINE__);

	/* Rejects malformed or duplicate paused lines with EINVAL. */
	for (index = 0U;
	     index < sizeof(bad_paused_inputs) / sizeof(bad_paused_inputs[0]);
	     index++) {
		errno = 0;
		result = networkd_wifi_state_parse(bad_paused_inputs[index],
						   strlen(bad_paused_inputs[index]),
						   &loaded);
		check_cond(result == -1 && errno == EINVAL,
			   "malformed paused input rejected with EINVAL", __LINE__);
	}
}

/* Tests paused restore planning and the pure paused-state classifier. */
static void
test_paused_restore_and_is_paused(
	void)
{
	char dir[256];
	char state_path[320];
	char off_path[320];
	char present_off_path[320];
	struct networkd_wifi_state state;
	struct networkd_wifi_restore_plan plan;
	struct fake_active_set active;
	int wrote;
	int result;
	int paused;

	/* Prepares scratch paths with both absent and present wifi-off markers. */
	(void)snprintf(dir, sizeof(dir), "%s/paused-plan-dir", work_root);
	(void)snprintf(state_path, sizeof(state_path), "%s/wifi-state", dir);
	(void)snprintf(off_path, sizeof(off_path), "%s/absent-wifi-off", work_root);
	(void)snprintf(present_off_path, sizeof(present_off_path), "%s/paused-wifi-off", work_root);
	wrote = write_raw_file(present_off_path, "", 0U, 0644);
	check_cond(wrote == 0, "create paused wifi-off marker", __LINE__);

	/* Writes an enabled paused state owned by uid 1000 with session 1000. */
	networkd_wifi_state_init(&state);
	state.enabled = 1;
	state.owner_uid = (uid_t)1000;
	state.paused = 1;
	state.sessions[0] = (uid_t)1000;
	state.session_count = 1U;
	wrote = networkd_wifi_state_write_file(dir, state_path, &state);
	check_cond(wrote == 0, "write paused enabled state", __LINE__);

	/* Active owner keeps both ownership and paused == 1 on restore. */
	memset(&active, 0, sizeof(active));
	active.uids[0] = (uid_t)1000;
	active.count = 1U;
	result = networkd_wifi_state_plan_restore(state_path,
						  off_path,
						  fake_session_active,
						  &active,
						  &plan);
	check_cond(result == 0 && plan.restore_enable == 1 &&
		   plan.owner_uid == (uid_t)1000 && plan.paused == 1,
		   "paused record restores with restore_enable == 1 and paused == 1", __LINE__);

	/* Logged-out owner resets both owner_uid to 0 and paused to 0. */
	memset(&active, 0, sizeof(active));
	result = networkd_wifi_state_plan_restore(state_path,
						  off_path,
						  fake_session_active,
						  &active,
						  &plan);
	check_cond(result == 0 && plan.restore_enable == 1 &&
		   plan.owner_uid == (uid_t)0 && plan.paused == 0,
		   "logged-out owner clears paused and resets owner to 0", __LINE__);

	/* Present /var/db/wifi-off suppresses restore_enable and keeps paused == 0. */
	memset(&active, 0, sizeof(active));
	active.uids[0] = (uid_t)1000;
	active.count = 1U;
	result = networkd_wifi_state_plan_restore(state_path,
						  present_off_path,
						  fake_session_active,
						  &active,
						  &plan);
	check_cond(result == 0 && plan.restore_enable == 0 && plan.paused == 0,
		   "wifi-off suppresses paused restore", __LINE__);

	/* Disabled record with paused == 1 ignores paused on restore. */
	networkd_wifi_state_init(&state);
	state.enabled = 0;
	state.owner_uid = (uid_t)1000;
	state.paused = 1;
	state.sessions[0] = (uid_t)1000;
	state.session_count = 1U;
	wrote = networkd_wifi_state_write_file(dir, state_path, &state);
	check_cond(wrote == 0, "write disabled paused state", __LINE__);
	result = networkd_wifi_state_plan_restore(state_path,
						  off_path,
						  fake_session_active,
						  &active,
						  &plan);
	check_cond(result == 0 && plan.restore_enable == 0 && plan.paused == 0,
		   "disabled state ignores paused on restore", __LINE__);

	/* Root owner with root session logged out keeps owner 0 and paused == 1. */
	networkd_wifi_state_init(&state);
	state.enabled = 1;
	state.owner_uid = (uid_t)0;
	state.paused = 1;
	state.sessions[0] = (uid_t)0;
	state.session_count = 1U;
	wrote = networkd_wifi_state_write_file(dir, state_path, &state);
	check_cond(wrote == 0, "write root paused state", __LINE__);
	memset(&active, 0, sizeof(active));
	result = networkd_wifi_state_plan_restore(state_path,
						  off_path,
						  fake_session_active,
						  &active,
						  &plan);
	check_cond(result == 0 && plan.restore_enable == 1 &&
		   plan.owner_uid == (uid_t)0 && plan.paused == 1,
		   "root logout preserves paused == 1", __LINE__);

	/* Non-session owner (e.g. ssh) keeps ownership and paused == 1. */
	networkd_wifi_state_init(&state);
	state.enabled = 1;
	state.owner_uid = (uid_t)1000;
	state.paused = 1;
	state.session_count = 0U;
	wrote = networkd_wifi_state_write_file(dir, state_path, &state);
	check_cond(wrote == 0, "write non-session paused state", __LINE__);
	memset(&active, 0, sizeof(active));
	result = networkd_wifi_state_plan_restore(state_path,
						  off_path,
						  fake_session_active,
						  &active,
						  &plan);
	check_cond(result == 0 && plan.restore_enable == 1 &&
		   plan.owner_uid == (uid_t)1000 && plan.paused == 1,
		   "non-session owner preserves paused == 1", __LINE__);

	/* Asleep with MANUAL live state and CONNECTED recorded is not paused. */
	paused = networkd_wifi_state_is_paused(NETWORKD_WLAN_MANUAL_DISCONNECTED,
					       NETWORKD_WLAN_MANUAL_DISCONNECTED,
					       1,
					       NETWORKD_WLAN_CONNECTED,
					       0);
	check_cond(paused == 0, "asleep with recorded CONNECTED is not paused", __LINE__);

	/* Asleep with MANUAL live state and MANUAL recorded stays paused. */
	paused = networkd_wifi_state_is_paused(NETWORKD_WLAN_MANUAL_DISCONNECTED,
					       NETWORKD_WLAN_AUTO_SEARCHING,
					       1,
					       NETWORKD_WLAN_MANUAL_DISCONNECTED,
					       0);
	check_cond(paused == 1, "asleep with recorded MANUAL is paused", __LINE__);

	/* Pending wake resume back to automatic search is not paused. */
	paused = networkd_wifi_state_is_paused(NETWORKD_WLAN_MANUAL_DISCONNECTED,
					       NETWORKD_WLAN_MANUAL_DISCONNECTED,
					       0,
					       NETWORKD_WLAN_CONNECTED,
					       1);
	check_cond(paused == 0, "search_due overrides live MANUAL as not paused", __LINE__);

	/* Retiring toward MANUAL_DISCONNECTED is paused. */
	paused = networkd_wifi_state_is_paused(NETWORKD_WLAN_RETIRING,
					       NETWORKD_WLAN_MANUAL_DISCONNECTED,
					       0,
					       NETWORKD_WLAN_DISABLED,
					       0);
	check_cond(paused == 1, "RETIRING toward MANUAL is paused", __LINE__);

	/* Retiring toward AUTO_SEARCHING is not paused. */
	paused = networkd_wifi_state_is_paused(NETWORKD_WLAN_RETIRING,
					       NETWORKD_WLAN_AUTO_SEARCHING,
					       0,
					       NETWORKD_WLAN_MANUAL_DISCONNECTED,
					       0);
	check_cond(paused == 0, "RETIRING toward AUTO is not paused", __LINE__);

	/* Awake CONNECTED is not paused. */
	paused = networkd_wifi_state_is_paused(NETWORKD_WLAN_CONNECTED,
					       NETWORKD_WLAN_MANUAL_DISCONNECTED,
					       0,
					       NETWORKD_WLAN_MANUAL_DISCONNECTED,
					       0);
	check_cond(paused == 0, "CONNECTED is not paused", __LINE__);

	/* Awake MANUAL_DISCONNECTED is paused. */
	paused = networkd_wifi_state_is_paused(NETWORKD_WLAN_MANUAL_DISCONNECTED,
					       NETWORKD_WLAN_AUTO_SEARCHING,
					       0,
					       NETWORKD_WLAN_DISABLED,
					       0);
	check_cond(paused == 1, "awake MANUAL_DISCONNECTED is paused", __LINE__);

	/* Awake AUTO_SEARCHING is not paused. */
	paused = networkd_wifi_state_is_paused(NETWORKD_WLAN_AUTO_SEARCHING,
					       NETWORKD_WLAN_MANUAL_DISCONNECTED,
					       0,
					       NETWORKD_WLAN_DISABLED,
					       0);
	check_cond(paused == 0, "awake AUTO_SEARCHING is not paused", __LINE__);
}

/* Tests that world/group-accessible files and symlinks are refused. */
static void
test_permission_and_symlink_safety(
	void)
{
	char loose_path[256];
	char link_path[256];
	char target_path[256];
	struct networkd_wifi_state state;
	int wrote;
	int result;

	/* Rejects a group/world-readable state file (0644) with EPERM. */
	(void)snprintf(loose_path, sizeof(loose_path), "%s/loose-state", work_root);
	wrote = write_raw_file(loose_path, "enabled 1\nowner 0\n", 18U, 0644);
	check_cond(wrote == 0, "create loose-mode fixture", __LINE__);
	errno = 0;
	result = networkd_wifi_state_read_file(loose_path, &state);
	check_cond(result == -1 && errno == EPERM,
		   "0644 state file rejected with EPERM", __LINE__);

	/* Rejects a symlink in place of the state file (O_NOFOLLOW -> ELOOP). */
	(void)snprintf(target_path, sizeof(target_path), "%s/symlink-target", work_root);
	(void)snprintf(link_path, sizeof(link_path), "%s/symlink-state", work_root);
	wrote = write_raw_file(target_path, "enabled 1\nowner 0\n", 18U, 0600);
	check_cond(wrote == 0, "create symlink target fixture", __LINE__);
	(void)unlink(link_path);
	wrote = symlink(target_path, link_path);
	check_cond(wrote == 0, "create symlink fixture", __LINE__);
	errno = 0;
	result = networkd_wifi_state_read_file(link_path, &state);
	check_cond(result == -1 && errno == ELOOP,
		   "symlink state file rejected with ELOOP", __LINE__);
}
