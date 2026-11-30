/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the host test of crontab and at (cron-command-host-test.c) puts in
 * place of the calls that touch user IDs and files.
 *
 * The commands are set-user-ID root on the system.  The test plays that on
 * an ordinary account: the account the test runs as stands for root, the
 * program's own user, and a made-up user ID for the caller.  The calls that
 * change or read user IDs only keep the made-up state, and each call that
 * opens, makes, renames or removes a file is recorded with whether the
 * program's rights were in effect, so that the test can tell which work
 * was done with root's rights.  A change of owner is recorded and not made.
 */

#ifndef TESTS_CRON_COMMAND_HOST_TEST_H
#define TESTS_CRON_COMMAND_HOST_TEST_H

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

/* How many calls one run of a command may record. */
#define TEST_CALL_MAX 256

/* One recorded call: what it was, the path it named, and whether root's rights were in effect. */
struct test_call {
	char operation[16];
	char path[512];
	int raised;
	uid_t owner;
	gid_t group;
};

/* The made-up user IDs, and the effective one the command has set. */
extern uid_t test_program_uid;
extern uid_t test_caller_uid;
extern gid_t test_caller_gid;
extern uid_t test_effective_uid;

/* The calls the command made since the test last forgot them. */
extern struct test_call test_calls[TEST_CALL_MAX];
extern int test_call_count;

/* The spools and the lists the commands are pointed at. */
extern char test_cron_spool[512];
extern char test_at_spool[512];
extern char test_cron_allow[512];
extern char test_cron_deny[512];
extern char test_at_allow[512];
extern char test_at_deny[512];

uid_t test_getuid(void);
uid_t test_geteuid(void);
gid_t test_getgid(void);
int test_seteuid(uid_t uid);
struct passwd *test_getpwuid(uid_t uid);
int test_open(const char *path, int flags, ...);
int test_openat(int directory, const char *path, int flags, ...);
FILE *test_fopen(const char *path, const char *mode);
int test_mkdir(const char *path, mode_t mode);
int test_renameat(int from_directory, const char *from, int to_directory, const char *to);
int test_unlinkat(int directory, const char *path, int flags);
int test_fchown(int descriptor, uid_t owner, gid_t group);

int crontab_main(int argc, char **argv);
int at_main(int argc, char **argv);

/* Points the commands' calls at the test's stand-ins. */
#ifndef TEST_NO_REDIRECT
#define getuid test_getuid
#define geteuid test_geteuid
#define getgid test_getgid
#define seteuid test_seteuid
#define getpwuid test_getpwuid
#define open test_open
#define openat test_openat
#define fopen test_fopen
#define mkdir test_mkdir
#define renameat test_renameat
#define unlinkat test_unlinkat
#define fchown test_fchown
#endif

#endif
