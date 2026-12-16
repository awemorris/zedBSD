/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the pace of networkd's automatic Wi-Fi attempts
 * (wifi-backoff.c): a failure of the device or the air doubles the wait from
 * the ordinary 5 seconds up to 300, a refused key leaves it at the ordinary
 * wait and puts it back, and a reset (a join, a change of the saved
 * networks, a request of the person) starts again.
 *
 *   sh tests/networkd-wifi-backoff-host-test.sh
 *
 * It prints "networkd-wifi-backoff-host-test: PASS" at the end.
 */

#include "userland/base/networkd/wifi-backoff.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* How many checks ran, and how many failed. */
static unsigned checks;
static unsigned failures;

static void check_wait(const char *name, unsigned got, unsigned wanted, int line);
static void test_doubles_to_the_limit(void);
static void test_refused_key_keeps_the_pace(void);
static void test_reset_starts_again(void);
static void test_unset_record(void);
static void test_every_device_error_counts(void);

int
main(void)
{
	test_doubles_to_the_limit();
	test_refused_key_keeps_the_pace();
	test_reset_starts_again();
	test_unset_record();
	test_every_device_error_counts();

	printf("networkd-wifi-backoff-host-test: %u checks, %u failed\n", checks, failures);
	if (failures != 0U) {
		printf("networkd-wifi-backoff-host-test: FAIL\n");
		return 1;
	}
	printf("networkd-wifi-backoff-host-test: PASS\n");
	return 0;
}

/* Counts a check of a wait and says where a failed one is. */
static void
check_wait(
	const char *name,
	unsigned got,
	unsigned wanted,
	int line)
{
	checks++;
	if (got == wanted)
		return;
	failures++;
	printf("FAIL: line %d: %s: waited %u, wanted %u\n", line, name, got, wanted);
}

/* A run of device failures waits 5, 10, 20, 40, 80, 160, then stays at 300. */
static void
test_doubles_to_the_limit(void)
{
	static const unsigned wanted[] = { 5U, 10U, 20U, 40U, 80U, 160U, 300U, 300U, 300U };
	struct networkd_wifi_backoff backoff;
	size_t index;
	unsigned wait;

	networkd_wifi_backoff_reset(&backoff);
	for (index = 0; index < sizeof(wanted) / sizeof(wanted[0]); index++) {
		wait = networkd_wifi_backoff_failed(&backoff, EIO);
		check_wait("device failure", wait, wanted[index], __LINE__);
	}
}

/* A key the network refused is set aside by the search, so the pace stays ordinary, and it puts back a pace that had slowed. */
static void
test_refused_key_keeps_the_pace(void)
{
	struct networkd_wifi_backoff backoff;
	unsigned wait;

	networkd_wifi_backoff_reset(&backoff);
	wait = networkd_wifi_backoff_failed(&backoff, EACCES);
	check_wait("refused key", wait, 5U, __LINE__);
	wait = networkd_wifi_backoff_failed(&backoff, EACCES);
	check_wait("refused key again", wait, 5U, __LINE__);

	/* Slowed by the device, then a refusal: the pace is ordinary again. */
	(void)networkd_wifi_backoff_failed(&backoff, EIO);
	(void)networkd_wifi_backoff_failed(&backoff, EIO);
	(void)networkd_wifi_backoff_failed(&backoff, EIO);
	wait = networkd_wifi_backoff_failed(&backoff, EACCES);
	check_wait("refusal after failures", wait, 5U, __LINE__);
	wait = networkd_wifi_backoff_failed(&backoff, EIO);
	check_wait("failure after a refusal", wait, 5U, __LINE__);
}

/* A reset (a join, a change of the saved networks, a request of the person) starts from the ordinary wait. */
static void
test_reset_starts_again(void)
{
	struct networkd_wifi_backoff backoff;
	unsigned wait;

	networkd_wifi_backoff_reset(&backoff);
	(void)networkd_wifi_backoff_failed(&backoff, ETIMEDOUT);
	(void)networkd_wifi_backoff_failed(&backoff, ETIMEDOUT);
	(void)networkd_wifi_backoff_failed(&backoff, ETIMEDOUT);
	networkd_wifi_backoff_reset(&backoff);
	wait = networkd_wifi_backoff_failed(&backoff, ETIMEDOUT);
	check_wait("after a reset", wait, 5U, __LINE__);
	wait = networkd_wifi_backoff_failed(&backoff, ETIMEDOUT);
	check_wait("second after a reset", wait, 10U, __LINE__);
}

/* A record that was never set (all zero) waits the ordinary time first, and a record beyond the limit is held to it. */
static void
test_unset_record(void)
{
	struct networkd_wifi_backoff backoff;
	unsigned wait;

	memset(&backoff, 0, sizeof(backoff));
	wait = networkd_wifi_backoff_failed(&backoff, EIO);
	check_wait("zero record", wait, 5U, __LINE__);

	backoff.seconds = 100000U;
	wait = networkd_wifi_backoff_failed(&backoff, EIO);
	check_wait("beyond the limit", wait, 300U, __LINE__);
	wait = networkd_wifi_backoff_failed(&backoff, EIO);
	check_wait("beyond the limit again", wait, 300U, __LINE__);
}

/* Every failure but a refusal counts: the device's, the air's and the unknown. */
static void
test_every_device_error_counts(void)
{
	static const int errors[] = { EIO, ETIMEDOUT, ENODEV, EBUSY, ENETDOWN, EPROTO };
	struct networkd_wifi_backoff backoff;
	size_t index;
	unsigned wait;

	for (index = 0; index < sizeof(errors) / sizeof(errors[0]); index++) {
		networkd_wifi_backoff_reset(&backoff);
		(void)networkd_wifi_backoff_failed(&backoff, errors[index]);
		wait = networkd_wifi_backoff_failed(&backoff, errors[index]);
		check_wait("second failure", wait, 10U, __LINE__);
	}
}
