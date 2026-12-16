/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of how Settings sorts the failures of a Wi-Fi join and of a
 * saved key (network-words.c): a refused key, a device that failed while
 * joining (the key was never checked) and a store that could not be
 * written are three different things and are never worded as one, and only
 * a key that did not work and a saved key the network refused open the
 * line for a key again.
 *
 *   sh tests/settings-network-words-host-test.sh
 *
 * It prints "settings-network-words-host-test: PASS" at the end.
 */

#include "userland/desktop/settings/network-words.h"

#include <errno.h>
#include <stdio.h>

/* How many checks ran, and how many failed. */
static unsigned checks;
static unsigned failures;

static void expect(int key_request, int error, int wifi_off, enum se_network_failure wanted, int asks_key, int line);
static void test_joins_of_saved_networks(void);
static void test_keys_typed(void);
static void test_cases_are_apart(void);

int
main(void)
{
	test_joins_of_saved_networks();
	test_keys_typed();
	test_cases_are_apart();

	printf("settings-network-words-host-test: %u checks, %u failed\n", checks, failures);
	if (failures != 0U) {
		printf("settings-network-words-host-test: FAIL\n");
		return 1;
	}
	printf("settings-network-words-host-test: PASS\n");
	return 0;
}

/* Checks the sort of an answer and whether it asks for a key again. */
static void
expect(
	int key_request,
	int error,
	int wifi_off,
	enum se_network_failure wanted,
	int asks_key,
	int line)
{
	enum se_network_failure got;
	int asked;

	got = se_network_failure_of(key_request, error, wifi_off);
	asked = se_network_failure_asks_key(key_request, error, got);
	checks++;
	if (got != wanted) {
		failures++;
		printf("FAIL: line %d: key=%d errno=%d: sorted %d, wanted %d\n", line, key_request, error, (int)got, (int)wanted);
	}
	checks++;
	if (asked != asks_key) {
		failures++;
		printf("FAIL: line %d: key=%d errno=%d: asks for a key %d, wanted %d\n", line, key_request, error, asked, asks_key);
	}
}

/* The join of a network whose key is saved. */
static void
test_joins_of_saved_networks(void)
{
	/* Joined: nothing to say, no new key. */
	expect(0, 0, 0, SE_FAILURE_NONE, 0, __LINE__);

	/* The network refused the key: it is wrong, so the line for a new key opens. */
	expect(0, EACCES, 0, SE_FAILURE_REFUSED, 1, __LINE__);

	/* The device failed or did not answer: the key is not known to be wrong, so no line opens. */
	expect(0, EIO, 0, SE_FAILURE_DEVICE, 0, __LINE__);
	expect(0, ETIMEDOUT, 0, SE_FAILURE_DEVICE, 0, __LINE__);

	/* The rest of the join's own failures. */
	expect(0, ENOENT, 0, SE_FAILURE_NO_KEY, 0, __LINE__);
	expect(0, ENETUNREACH, 0, SE_FAILURE_UNREACHABLE, 0, __LINE__);
	expect(0, EPERM, 1, SE_FAILURE_WIFI_OFF, 0, __LINE__);
	expect(0, EPERM, 0, SE_FAILURE_NOT_ALLOWED, 0, __LINE__);
	expect(0, EBUSY, 0, SE_FAILURE_OTHER, 0, __LINE__);

	/* A length error cannot come from a join: it is told with its own text. */
	expect(0, EINVAL, 0, SE_FAILURE_OTHER, 0, __LINE__);
}

/* A key typed and saved: any failure opens the line again, and each is worded by what it was. */
static void
test_keys_typed(void)
{
	expect(1, 0, 0, SE_FAILURE_NONE, 0, __LINE__);
	expect(1, EINVAL, 0, SE_FAILURE_KEY_LENGTH, 1, __LINE__);
	expect(1, EACCES, 0, SE_FAILURE_REFUSED, 1, __LINE__);
	expect(1, EIO, 0, SE_FAILURE_DEVICE, 1, __LINE__);
	expect(1, ETIMEDOUT, 0, SE_FAILURE_DEVICE, 1, __LINE__);
	expect(1, EROFS, 0, SE_FAILURE_NOT_SAVED, 1, __LINE__);
	expect(1, ENETUNREACH, 0, SE_FAILURE_UNREACHABLE, 1, __LINE__);
}

/* The store failing, the device failing and the network refusing never share a sort. */
static void
test_cases_are_apart(void)
{
	enum se_network_failure refused;
	enum se_network_failure device;
	enum se_network_failure store;
	int key_request;

	for (key_request = 0; key_request <= 1; key_request++) {
		refused = se_network_failure_of(key_request, EACCES, 0);
		device = se_network_failure_of(key_request, EIO, 0);
		store = se_network_failure_of(key_request, EROFS, 0);
		checks++;
		if (refused == device || refused == store || device == store) {
			failures++;
			printf("FAIL: key=%d: the three failures share a sort (%d %d %d)\n", key_request, (int)refused, (int)device, (int)store);
		}
	}
}
