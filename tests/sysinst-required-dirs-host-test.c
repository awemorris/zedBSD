/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the directories sysinst's upgrade must have whatever their
 * class (BUG-790: /var/tmp was missing from an installed system, and a path
 * under var is the upgrade's "preserve" class, so it was never made).  The
 * test checks su_required_directory_mode() and that the class rule still
 * preserves var as a whole.
 *
 *   mkdir -p build/tmp/sysinst-include
 *   ln -sfn $PWD/include/libc/compat build/tmp/sysinst-include/compat
 *   cc -std=gnu99 -Wall -Wextra -Werror -D_GNU_SOURCE -I. \
 *      -Ibuild/tmp/sysinst-include -Iuserland/base/sysinst \
 *      tests/sysinst-required-dirs-host-test.c -o build/tmp/sysinst-required-dirs-host-test
 *   build/tmp/sysinst-required-dirs-host-test
 *
 * It prints "sysinst-required-dirs-host-test: PASS" at the end.
 */

#include "../userland/base/sysinst/classify.c"

#include <stdio.h>

int
su_records_sha256_file(int dir_fd, const char *rel_path, uint8_t out[32])
{
	(void)dir_fd;
	(void)rel_path;
	(void)out;
	return -1;
}

static int failures;

static void
expect_mode(const char *path, uint32_t want)
{
	uint32_t got;

	got = su_required_directory_mode(path);
	if (got != want) {
		printf("FAIL %s: mode %o, want %o\n", path == NULL ? "(null)" : path, got, want);
		failures++;
	}
}

int
main(void)
{
	expect_mode("var/tmp", 01777U);
	expect_mode("/var/tmp", 01777U);
	expect_mode("var", 0U);
	expect_mode("var/tmpx", 0U);
	expect_mode("var/tmp/x", 0U);
	expect_mode("var/mail", 01777U);
	expect_mode("/var/mail", 01777U);
	expect_mode("var/mail/x", 0U);
	expect_mode("var/mailx", 0U);
	expect_mode("shm", 01777U);
	expect_mode("/shm", 01777U);
	expect_mode("shm/x", 0U);
	expect_mode("shmx", 0U);
	expect_mode("tmp", 0U);
	expect_mode("", 0U);
	expect_mode(NULL, 0U);
	if (su_classify_path("var/tmp") != SU_CLASS_PRESERVE) {
		printf("FAIL var/tmp is no longer preserved\n");
		failures++;
	}
	if (su_classify_path("var/mail") != SU_CLASS_PRESERVE) {
		printf("FAIL var/mail is no longer preserved\n");
		failures++;
	}
	if (failures != 0) {
		printf("sysinst-required-dirs-host-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("sysinst-required-dirs-host-test: PASS\n");
	return 0;
}
