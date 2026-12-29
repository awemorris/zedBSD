/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of where dhcpc keeps a DHCPv4 lease record (net/dhcp.c): the
 * runtime copy is written whatever state the persistent file system is in,
 * and is the one read first; the copy that outlives a restart is written as
 * far as its file system lets it and is read when there is no runtime copy;
 * forgetting removes both.  The two directories are relative ones here
 * (the build points them at "run" and "db"), made in a fresh directory per
 * case.
 *
 *   sh tests/dhcp-record-host-test.sh
 *
 * It prints "dhcp-record-host-test: PASS" at the end.
 */

#include "userland/base/net/dhcp.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The directory the cases are made under, and how many checks ran and failed. */
static const char *base_directory;
static unsigned checks;
static unsigned failures;

static void check(const char *name, int condition, int line);
static void new_case(void);
static void make_lease(struct dhcp_lease *lease, uint32_t address);
static int file_exists(const char *path);
static void make_blocker(const char *path);
static void test_both_written(void);
static void test_persistent_refused(void);
static void test_runtime_refused(void);
static void test_runtime_read_first(void);
static void test_runtime_damaged_is_not_skipped(void);
static void test_forget_removes_both(void);
static void test_forget_persistent_only(void);
static void test_exists(void);
static void test_foreign_directory_refused(void);
static void test_search_round_trip(void);

int
main(int argc, char **argv)
{
	/* The directory the cases go under. */
	if (argc != 2) {
		fprintf(stderr, "usage: dhcp-record-host-test DIRECTORY\n");
		return 2;
	}
	base_directory = argv[1];

	/* Each case starts from an empty directory. */
	test_both_written();
	test_persistent_refused();
	test_runtime_refused();
	test_runtime_read_first();
	test_runtime_damaged_is_not_skipped();
	test_forget_removes_both();
	test_forget_persistent_only();
	test_exists();
	test_foreign_directory_refused();
	test_search_round_trip();

	/* The outcome. */
	printf("dhcp-record-host-test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U) {
		printf("dhcp-record-host-test: FAIL\n");
		return 1;
	}
	printf("dhcp-record-host-test: PASS\n");
	return 0;
}

/* Counts one check and says where a failed one is. */
static void
check(
	const char *name,
	int condition,
	int line)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL line %d: %s\n", line, name);
	}
}

#define CHECK(condition) check(#condition, (condition) != 0, __LINE__)

/* Goes into a new empty directory, where the record directories are made. */
static void
new_case(void)
{
	char pattern[512];
	char *made;
	int failed;

	(void)snprintf(pattern, sizeof(pattern), "%s/case.XXXXXX", base_directory);
	made = mkdtemp(pattern);
	if (made == NULL) {
		perror("mkdtemp");
		exit(2);
	}
	failed = chdir(made);
	if (failed != 0) {
		perror("chdir");
		exit(2);
	}
}

/* Makes a lease for ADDRESS. */
static void
make_lease(
	struct dhcp_lease *lease,
	uint32_t address)
{
	memset(lease, 0, sizeof(*lease));
	lease->address = address;
	lease->netmask = 0xffffff00U;
	lease->broadcast = address | 0xffU;
	lease->routers[0] = (address & 0xffffff00U) | 1U;
	lease->router_count = 1U;
	lease->dns_servers[0] = (address & 0xffffff00U) | 2U;
	lease->dns_count = 1U;
	lease->server_identifier = (address & 0xffffff00U) | 3U;
	lease->lease_time = 3600U;
	lease->renewal_time = 1800U;
	lease->rebinding_time = 3150U;
	lease->message_type = DHCP_ACK;
}

/* Tells whether PATH names something. */
static int
file_exists(
	const char *path)
{
	struct stat status;

	return stat(path, &status) == 0;
}

/* Puts a plain file at PATH, so that nothing can be made under it. */
static void
make_blocker(
	const char *path)
{
	int descriptor;

	descriptor = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (descriptor < 0) {
		perror("open");
		exit(2);
	}
	(void)close(descriptor);
}

/* A record is written to both places and read back. */
static void
test_both_written(void)
{
	struct dhcp_lease lease;
	struct dhcp_lease back;
	uint64_t obtained;
	int result;

	new_case();
	make_lease(&lease, 0x0a000010U);
	result = dhcp_record_write("ue0", &lease, 1800000000ULL);
	CHECK(result == 0);
	CHECK(file_exists("run/dhcpc/ue0.dhcp4"));
	CHECK(file_exists("db/dhcpc/ue0.dhcp4"));
	memset(&back, 0, sizeof(back));
	obtained = 0;
	result = dhcp_record_read("ue0", &back, &obtained);
	CHECK(result == 0);
	CHECK(dhcp_lease_same(&lease, &back));
	CHECK(back.lease_time == 3600U);
	CHECK(obtained == 1800000000ULL);
}

/* A persistent file system that refuses writes does not make the record fail. */
static void
test_persistent_refused(void)
{
	struct dhcp_lease lease;
	struct dhcp_lease back;
	uint64_t obtained;
	int result;

	new_case();
	make_blocker("db");
	make_lease(&lease, 0x0a000020U);
	result = dhcp_record_write("ue0", &lease, 1800000001ULL);
	CHECK(result == 0);
	CHECK(file_exists("run/dhcpc/ue0.dhcp4"));
	memset(&back, 0, sizeof(back));
	result = dhcp_record_read("ue0", &back, &obtained);
	CHECK(result == 0);
	CHECK(dhcp_lease_same(&lease, &back));
}

/* A runtime directory that cannot be written is the record's failure, and the other copy stays. */
static void
test_runtime_refused(void)
{
	struct dhcp_lease lease;
	struct dhcp_lease back;
	uint64_t obtained;
	int result;

	new_case();
	make_blocker("run");
	make_lease(&lease, 0x0a000030U);
	result = dhcp_record_write("ue0", &lease, 1800000002ULL);
	CHECK(result == -1);
	CHECK(file_exists("db/dhcpc/ue0.dhcp4"));
	memset(&back, 0, sizeof(back));
	result = dhcp_record_read("ue0", &back, &obtained);
	CHECK(result == 0);
	CHECK(dhcp_lease_same(&lease, &back));
}

/* The runtime copy wins over an older persistent one. */
static void
test_runtime_read_first(void)
{
	struct dhcp_lease old;
	struct dhcp_lease fresh;
	struct dhcp_lease back;
	uint64_t obtained;
	int result;

	new_case();
	make_lease(&old, 0x0a000040U);
	make_lease(&fresh, 0x0a000050U);
	result = dhcp_record_write("ue0", &old, 1800000003ULL);
	CHECK(result == 0);

	/* The persistent copy is kept as it is while only the runtime one is replaced. */
	CHECK(rename("db/dhcpc", "db/dhcpc.keep") == 0);
	result = dhcp_record_write("ue0", &fresh, 1800000004ULL);
	CHECK(result == 0);
	CHECK(rename("db/dhcpc", "db/dhcpc.new") == 0);
	CHECK(rename("db/dhcpc.keep", "db/dhcpc") == 0);
	memset(&back, 0, sizeof(back));
	result = dhcp_record_read("ue0", &back, &obtained);
	CHECK(result == 0);
	CHECK(dhcp_lease_same(&fresh, &back));
	CHECK(obtained == 1800000004ULL);
}

/* A damaged runtime copy is reported, not hidden behind the other one. */
static void
test_runtime_damaged_is_not_skipped(void)
{
	struct dhcp_lease lease;
	struct dhcp_lease back;
	uint64_t obtained;
	int descriptor;
	int result;

	new_case();
	make_lease(&lease, 0x0a000060U);
	result = dhcp_record_write("ue0", &lease, 1800000005ULL);
	CHECK(result == 0);
	descriptor = open("run/dhcpc/ue0.dhcp4", O_WRONLY | O_TRUNC);
	CHECK(descriptor >= 0);
	(void)write(descriptor, "garbage\n", 8U);
	(void)close(descriptor);
	result = dhcp_record_read("ue0", &back, &obtained);
	CHECK(result == -1);
	CHECK(errno == EINVAL);
}

/* Forgetting removes both copies. */
static void
test_forget_removes_both(void)
{
	struct dhcp_lease lease;
	struct dhcp_lease back;
	uint64_t obtained;
	int result;

	new_case();
	make_lease(&lease, 0x0a000070U);
	result = dhcp_record_write("ue0", &lease, 1800000006ULL);
	CHECK(result == 0);
	result = dhcp_record_forget("ue0");
	CHECK(result == 0);
	CHECK(!file_exists("run/dhcpc/ue0.dhcp4"));
	CHECK(!file_exists("db/dhcpc/ue0.dhcp4"));
	result = dhcp_record_read("ue0", &back, &obtained);
	CHECK(result == -1);
	CHECK(errno == ENOENT);

	/* Forgetting what is not there is no failure. */
	result = dhcp_record_forget("ue0");
	CHECK(result == 0);
}

/* Forgetting also removes a persistent copy that has no runtime one (after a restart). */
static void
test_forget_persistent_only(void)
{
	struct dhcp_lease lease;
	int result;

	new_case();
	make_lease(&lease, 0x0a000080U);
	result = dhcp_record_write("ue0", &lease, 1800000007ULL);
	CHECK(result == 0);
	CHECK(unlink("run/dhcpc/ue0.dhcp4") == 0);
	CHECK(file_exists("db/dhcpc/ue0.dhcp4"));
	result = dhcp_record_forget("ue0");
	CHECK(result == 0);
	CHECK(!file_exists("db/dhcpc/ue0.dhcp4"));
}

/* A record is there while either copy is. */
static void
test_exists(void)
{
	struct dhcp_lease lease;
	int result;

	new_case();
	make_lease(&lease, 0x0a000090U);
	CHECK(dhcp_record_exists("ue0") == 0);
	result = dhcp_record_write("ue0", &lease, 1800000008ULL);
	CHECK(result == 0);
	CHECK(dhcp_record_exists("ue0") == 1);
	CHECK(unlink("run/dhcpc/ue0.dhcp4") == 0);
	CHECK(dhcp_record_exists("ue0") == 1);
	CHECK(unlink("db/dhcpc/ue0.dhcp4") == 0);
	CHECK(dhcp_record_exists("ue0") == 0);
}

/* A record directory that is a link, or that anyone may write, is left alone. */
static void
test_foreign_directory_refused(void)
{
	struct dhcp_lease lease;
	int result;

	/* A link in the directory's place leads the record nowhere. */
	new_case();
	make_lease(&lease, 0x0a0000a0U);
	CHECK(mkdir("run", 0755) == 0);
	CHECK(mkdir("elsewhere", 0755) == 0);
	CHECK(symlink("../elsewhere", "run/dhcpc") == 0);
	result = dhcp_record_write("ue0", &lease, 1800000009ULL);
	CHECK(result == -1);
	CHECK(errno == EPERM);
	CHECK(!file_exists("elsewhere/ue0.dhcp4"));
	CHECK(file_exists("db/dhcpc/ue0.dhcp4"));

	/* Neither does a directory open to everyone take it. */
	new_case();
	CHECK(mkdir("run", 0755) == 0);
	CHECK(mkdir("run/dhcpc", 0755) == 0);
	CHECK(chmod("run/dhcpc", 01777) == 0);
	result = dhcp_record_write("ue0", &lease, 1800000010ULL);
	CHECK(result == -1);
	CHECK(errno == EPERM);
	CHECK(!file_exists("run/dhcpc/ue0.dhcp4"));

	/* Nor one that its group may write. */
	new_case();
	CHECK(mkdir("run", 0755) == 0);
	CHECK(mkdir("run/dhcpc", 0755) == 0);
	CHECK(chmod("run/dhcpc", 0775) == 0);
	result = dhcp_record_write("ue0", &lease, 1800000011ULL);
	CHECK(result == -1);
	CHECK(errno == EPERM);
	CHECK(!file_exists("run/dhcpc/ue0.dhcp4"));
}

/* A lease's domain search list survives a record write and read, and older records without one still parse. */
static void
test_search_round_trip(void)
{
	struct dhcp_lease lease;
	struct dhcp_lease back;
	uint64_t obtained;
	int descriptor;
	int result;

	new_case();
	make_lease(&lease, 0x0a0000b0U);
	(void)snprintf(lease.search, sizeof(lease.search), "corp.example lab.example");
	result = dhcp_record_write("ue0", &lease, 1800000012ULL);
	CHECK(result == 0);
	memset(&back, 0, sizeof(back));
	obtained = 0;
	result = dhcp_record_read("ue0", &back, &obtained);
	CHECK(result == 0);
	CHECK(strcmp(back.search, "corp.example lab.example") == 0);
	CHECK(dhcp_lease_same(&lease, &back));
	back.search[0] = '\0';
	CHECK(!dhcp_lease_same(&lease, &back));

	/* An older record file without a search line parses with an empty search list. */
	new_case();
	CHECK(mkdir("run", 0755) == 0);
	CHECK(mkdir("run/dhcpc", 0755) == 0);
	descriptor = open("run/dhcpc/ue0.dhcp4", O_WRONLY | O_CREAT | O_TRUNC, 0644);
	CHECK(descriptor >= 0);
	(void)write(descriptor,
		    "address 192.0.2.176\nnetmask 255.255.255.0\nserver 192.0.2.3\nlease 3600\ndns 192.0.2.2\n",
		    84U);
	(void)close(descriptor);
	memset(&back, 0, sizeof(back));
	obtained = 0;
	result = dhcp_record_read("ue0", &back, &obtained);
	CHECK(result == 0);
	CHECK(back.search[0] == '\0');
	CHECK(back.dns_count == 1U);
}
