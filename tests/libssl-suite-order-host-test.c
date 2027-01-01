/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the order in which libssl offers its cipher suites, on a CPU
 * with AES in hardware and on one without (sslc_tls_offered_suites).
 */

#include "sslc-tls.h"

#include <stdio.h>
#include <string.h>

/* The most suites one offer holds. */
#define TEST_SUITES_MAX	16U

/* What cryc_aes_hardware answers in the case at hand. */
static int test_hardware;

static unsigned failures;

int cryc_aes_hardware(void);
static void check(const char *name, int hardware, uint16_t min_version, uint16_t max_version, const uint16_t *wanted, size_t wanted_count);

/* Runs the cases and reports how many failed. */
int
main(
	void)
{
	static const uint16_t with[] = { 0x1301, 0x1303, 0x1302, 0xc02b, 0xcca9, 0xc02c, 0xc02f, 0xcca8, 0xc030 };
	static const uint16_t without[] = { 0x1303, 0x1301, 0x1302, 0xcca9, 0xc02b, 0xc02c, 0xcca8, 0xc02f, 0xc030 };

	check("both versions, AES in hardware", 1, SSLC_TLS12, SSLC_TLS13, with, 9U);
	check("both versions, no AES in hardware", 0, SSLC_TLS12, SSLC_TLS13, without, 9U);
	check("TLS 1.3 alone, no AES in hardware", 0, SSLC_TLS13, SSLC_TLS13, without, 3U);
	check("TLS 1.2 alone, no AES in hardware", 0, SSLC_TLS12, SSLC_TLS12, without + 3, 6U);

	/* Reports the result of all cases. */
	if (failures != 0U) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}

/* Stands for the CPU of the case. */
int
cryc_aes_hardware(
	void)
{
	return test_hardware;
}

/* Compares one offer with the numbers wanted, and with an offer cut short by one. */
static void
check(
	const char *name,
	int hardware,
	uint16_t min_version,
	uint16_t max_version,
	const uint16_t *wanted,
	size_t wanted_count)
{
	uint16_t offered[TEST_SUITES_MAX];
	size_t count;
	int differs;

	test_hardware = hardware;

	/* The whole offer. */
	count = sslc_tls_offered_suites(min_version, max_version, offered, TEST_SUITES_MAX);
	differs = 1;
	if (count == wanted_count)
		differs = memcmp(offered, wanted, wanted_count * sizeof(wanted[0]));

	/* A full list ends early, in the same order. */
	count = sslc_tls_offered_suites(min_version, max_version, offered, wanted_count - 1U);
	if (count != wanted_count - 1U || memcmp(offered, wanted, count * sizeof(wanted[0])) != 0)
		differs = 1;

	/* Counts and names a case that failed. */
	if (differs != 0) {
		printf("FAIL: %s\n", name);
		failures++;
	}
}
