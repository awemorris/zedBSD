/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host tests' stand-ins for passkey-tpm's view of the system: the
 * accounts, the owner of a file, the confinement of the helper and the
 * rename of a changed file.  A source under test gets this header with
 * -include, so that its calls go to tests/passkey-tpm-host.c; that file
 * defines TPM_HOST_NO_REPLACE and keeps the calls of the host.  Nothing of
 * the host's own account files is read.
 *
 * The test's directory is TPM_TEST_DIR.  Its file "accounts" holds one
 * account a line, the words separated by single spaces:
 *
 *	name uid shadow-field expire
 *
 * The field "-" stands for an empty one, and expire is -1 or a day number.
 * A line of two words only is an account without a shadow line, and the
 * field "?" is a shadow line that cannot be read.
 *
 * getuid() gives root, and 1000 while the file "not-root" is not empty.
 * stat() and lstat() give root as the owner of a file of the test's own
 * user; while the file "owner-other" is not empty, they give another owner.
 * rename() ends the process (status 9) while the file "die-before-rename" or
 * "die-after-rename" is there.
 */

#ifndef TESTS_PASSKEY_TPM_HOST_H
#define TESTS_PASSKEY_TPM_HOST_H

#include <grp.h>
#include <pwd.h>
#include <shadow.h>
#include <stddef.h>
#include <stdio.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

uid_t tpm_host_getuid(void);
int tpm_host_getpwnam_r(const char *name, struct passwd *account, char *buffer, size_t size, struct passwd **found);
int tpm_host_getspnam_r(const char *name, struct spwd *shadow, char *buffer, size_t size, struct spwd **found);
int tpm_host_stat(const char *path, struct stat *status);
int tpm_host_lstat(const char *path, struct stat *status);
int tpm_host_chroot(const char *path);
int tpm_host_chdir(const char *path);
int tpm_host_setgroups(size_t count, const gid_t *groups);
int tpm_host_setgid(gid_t group);
int tpm_host_setuid(uid_t user);
int tpm_host_mlock(const void *address, size_t size);
int tpm_host_rename(const char *from, const char *to);

#ifndef TPM_HOST_NO_REPLACE
#define getuid()						tpm_host_getuid()
#define getpwnam_r(name, account, buffer, size, found)		tpm_host_getpwnam_r((name), (account), (buffer), (size), (found))
#define getspnam_r(name, shadow, buffer, size, found)		tpm_host_getspnam_r((name), (shadow), (buffer), (size), (found))
#define stat(path, status)					tpm_host_stat((path), (status))
#define lstat(path, status)					tpm_host_lstat((path), (status))
#define chroot(path)						tpm_host_chroot((path))
#define chdir(path)						tpm_host_chdir((path))
#define setgroups(count, groups)				tpm_host_setgroups((count), (groups))
#define setgid(group)						tpm_host_setgid((group))
#define setuid(user)						tpm_host_setuid((user))
#define mlock(address, size)					tpm_host_mlock((address), (size))
#define rename(from, to)					tpm_host_rename((from), (to))
#endif

#endif
