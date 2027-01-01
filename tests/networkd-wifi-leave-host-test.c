/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of what networkd does when a teardown of the Wi-Fi connection
 * fails: whose policy is left when its owner's session closes, and what the
 * next boot is told once a disable that was retried succeeds.
 *
 * tests/networkd-wifi-leave-host-test.sh takes the functions under test out
 * of networkd's main.c into functions.inc and builds them with managed-wlan.c
 * and the stand-ins below.
 */

#include "userland/base/networkd/managed-wlan.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* The requests main.c names, and the accounts of the cases. */
#define NETWORKD_OP_WIFI_DISABLE	1U
#define NETWORKD_OP_WIFI_DISCONNECT	2U
#define NETWORKD_WLAN_RESCAN_SECONDS	30U
#define TEST_OWNER			1001U
#define TEST_OTHER			1002U

/* The members of networkd's request and control request that the functions use. */
struct networkd_wifi_request {
	const char *stage;
};
struct networkd_request {
	uid_t account;
};

static struct networkd_managed_wlan managed_wlan;
static int wifi_disable_pending;
static uint64_t automatic_retry_at;
static size_t automatic_candidate_skip;

/* Whether the next teardown and the next disable fail, and what was recorded. */
static int test_retire_fails;
static int test_stop_fails;
static int test_off_remembered;
static uid_t test_saved_owner;
static unsigned failures;

static int wifi_session_account(const struct networkd_request *request, const struct kern_peercred *peer, uid_t *account);
static void wifi_session_forget(uid_t account);
static void wifi_candidates_changed(void);
static void save_runtime_wifi(void);
static void schedule_automatic_work(unsigned seconds);
static int connection_from_store(uid_t account);
static int retire_managed_connection(enum networkd_managed_wlan_state next_state, int normalize);
static void wifi_work_begin(uint32_t opcode, int background);
static void wifi_work_end(void);
static int wifi_request_stop(struct networkd_wifi_request *work, int disable);
static void wifi_off_remember(int off) __attribute__((unused));
static void test_connect(void);
static int test_close(uid_t account);
static void check(const char *name, int passed);

#include "functions.inc"

/* Runs the cases and reports how many failed. */
int
main(
	void)
{
	int closed;

	/* The owner leaves and the connection ends at once: root searches. */
	test_connect();
	closed = test_close(TEST_OWNER);
	check("the owner leaves", closed == 0 && managed_wlan.owner_uid == 0 && managed_wlan.state == NETWORKD_WLAN_AUTO_SEARCHING);

	/* The teardown fails: the policy is root's all the same, now, in the record, and after the retry. */
	test_connect();
	test_retire_fails = 1;
	closed = test_close(TEST_OWNER);
	check("the failure is reported", closed != 0 && managed_wlan.state == NETWORKD_WLAN_RETIRING);
	check("the owner is root at once", managed_wlan.owner_uid == 0 && test_saved_owner == 0);
	test_retire_fails = 0;
	retry_managed_retirement();
	check("root searches after the retry", managed_wlan.owner_uid == 0 && managed_wlan.state == NETWORKD_WLAN_AUTO_SEARCHING);

	/* Another account's session changes no owner. */
	test_connect();
	closed = test_close(TEST_OTHER);
	check("another account leaves", closed == 0 && managed_wlan.owner_uid == TEST_OWNER && managed_wlan.state == NETWORKD_WLAN_CONNECTED);

	/* A disable that waits for its next try is not undone by the owner's leaving. */
	test_connect();
	wifi_disable_pending = 1;
	(void)networkd_managed_wlan_begin_retire(&managed_wlan, NETWORKD_WLAN_MANUAL_DISCONNECTED);
	closed = test_close(TEST_OWNER);
	check("the disable goes on", closed == 0 && managed_wlan.owner_uid == 0 && managed_wlan.state == NETWORKD_WLAN_RETIRING);

	/* It fails once more, and then succeeds: only then is the next boot told. */
	test_stop_fails = 1;
	retry_managed_retirement();
	check("a disable that failed is not remembered", test_off_remembered == 0);
	test_stop_fails = 0;
	retry_managed_retirement();
	check("a disable that succeeded later is remembered", test_off_remembered == 1 && managed_wlan.state == NETWORKD_WLAN_DISABLED);

	/* Reports the result of all cases. */
	if (failures != 0U) {
		printf("networkd-wifi-leave-host-test: %u failed\nFAIL\n", failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}

/* Names the account of the request, which every sender may. */
static int
wifi_session_account(
	const struct networkd_request *request,
	const struct kern_peercred *peer,
	uid_t *account)
{
	(void)peer;
	*account = request->account;
	return 0;
}

/* Stands for taking the account off the open sessions. */
static void
wifi_session_forget(
	uid_t account)
{
	(void)account;
}

/* Stands for starting the search over. */
static void
wifi_candidates_changed(
	void)
{
}

/* Keeps the owner that the record for a restart would name. */
static void
save_runtime_wifi(
	void)
{
	test_saved_owner = managed_wlan.owner_uid;
}

/* Stands for scheduling the next wave of the search. */
static void
schedule_automatic_work(
	unsigned seconds)
{
	(void)seconds;
}

/* No case joins with the key of another account than the owner. */
static int
connection_from_store(
	uid_t account)
{
	(void)account;
	return 0;
}

/* Ends the connection, or leaves it to a retry as the daemon does. */
static int
retire_managed_connection(
	enum networkd_managed_wlan_state next_state,
	int normalize)
{
	int error;

	(void)normalize;
	error = networkd_managed_wlan_begin_retire(&managed_wlan, next_state);
	if (error != 0)
		return -1;
	if (test_retire_fails) {
		errno = EIO;
		return -1;
	}
	return networkd_managed_wlan_finish_connection(&managed_wlan, next_state);
}

/* Stands for the start of a transaction. */
static void
wifi_work_begin(
	uint32_t opcode,
	int background)
{
	(void)opcode;
	(void)background;
}

/* Stands for the end of a transaction. */
static void
wifi_work_end(
	void)
{
}

/* Turns the policy off, or leaves it to a retry. */
static int
wifi_request_stop(
	struct networkd_wifi_request *work,
	int disable)
{
	(void)work;
	(void)disable;
	if (test_stop_fails) {
		errno = EIO;
		return -1;
	}
	networkd_managed_wlan_init(&managed_wlan);
	wifi_disable_pending = 0;
	return 0;
}

/* Keeps what the next boot is told. */
static void
wifi_off_remember(
	int off)
{
	test_off_remembered = off;
}

/* Starts a case: the owner's policy, with a connection. */
static void
test_connect(
	void)
{
	memset(&managed_wlan, 0, sizeof(managed_wlan));
	managed_wlan.owner_uid = TEST_OWNER;
	managed_wlan.owner_valid = 1;
	managed_wlan.state = NETWORKD_WLAN_CONNECTED;
	strcpy(managed_wlan.connection.interface, "wlan0");
	managed_wlan.connection.ifindex = 3U;
	wifi_disable_pending = 0;
	test_retire_fails = 0;
	test_off_remembered = 0;
	test_saved_owner = TEST_OWNER;
}

/* Closes the session of an account, and returns what the daemon answers. */
static int
test_close(
	uid_t account)
{
	struct networkd_wifi_request work;
	struct networkd_request request;
	struct kern_peercred peer;

	memset(&work, 0, sizeof(work));
	memset(&request, 0, sizeof(request));
	memset(&peer, 0, sizeof(peer));
	request.account = account;
	return wifi_session_close(&work, &request, &peer);
}

/* Counts and names a check that failed. */
static void
check(
	const char *name,
	int passed)
{
	if (passed)
		return;
	printf("FAIL: %s\n", name);
	failures++;
}
