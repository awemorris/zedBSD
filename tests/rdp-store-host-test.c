/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the Remote Desktop program's files (rdp/store.c): missing
 * files, round trips, the mode, symbolic links, limits, unreadable files,
 * dropped blocks, no password written, and the other lines of the
 * remembered certificates.
 *
 *   rdp-store-host-test WORKDIR
 */

#include "userland/desktop/librdp/rdp-known.h"
#include "userland/desktop/rdp/store.h"

#include <sys/stat.h>

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define TEST_PASSWORD	"Pa55-Secret-Zq9"
#define FP_A	"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
#define FP_B	"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"
#define FP_C	"cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc"

/* The folder of the program under test, and the home of this run that holds it. */
static char folder[RDP_STORE_PATH];
static char home[768];

static void path_of(char *path, size_t size, const char *name);
static void put_file(const char *name, const char *text, size_t size);
static size_t get_file(const char *name, char *text, size_t size);
static void remove_file(const char *name);
static mode_t mode_of(const char *name);
static void test_folder(void);
static void test_hosts(void);
static void test_known(void);
static void test_links(void);
static void test_limits(void);

/*
 * Makes a home of this run's own and runs each group of tests.
 */
int
main(
	int argc,
	char **argv)
{
	int length;

	assert(argc == 2);
	setvbuf(stdout, NULL, _IONBF, 0);
	umask(0);
	length = snprintf(home, sizeof(home), "%s/home-%ld", argv[1], (long)getpid());
	assert(length > 0 && (size_t)length < sizeof(home));
	assert(mkdir(home, 0700) == 0);

	/* The groups, in the order they build on each other. */
	test_folder();
	test_hosts();
	test_known();
	test_links();
	test_limits();
	printf("rdp-store-host-test: all tests passed\n");

	/* Succeeded: every group passed. */
	return 0;
}

/* Gives the path of a file in the test's folder. */
static void
path_of(
	char *path,
	size_t size,
	const char *name)
{
	int length;

	/* The folder and the name must fit. */
	length = snprintf(path, size, "%s/%s", folder, name);
	assert(length > 0 && (size_t)length < size);
}

/* Writes a file of the folder with exactly these bytes. */
static void
put_file(
	const char *name,
	const char *text,
	size_t size)
{
	char path[1200];
	int fd;

	/* A new or emptied file, for its owner only. */
	path_of(path, sizeof(path), name);
	fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	assert(fd >= 0);
	assert(write(fd, text, size) == (ssize_t)size);
	assert(close(fd) == 0);
}

/* Reads a file of the folder as text; returns its length. */
static size_t
get_file(
	const char *name,
	char *text,
	size_t size)
{
	char path[1200];
	ssize_t got;
	int fd;

	/* The whole of it, ended by a NUL. */
	path_of(path, sizeof(path), name);
	fd = open(path, O_RDONLY);
	assert(fd >= 0);
	got = read(fd, text, size - 1U);
	assert(got >= 0);
	text[got] = '\0';
	close(fd);
	return (size_t)got;
}

/* Removes a test file or link of this run, or an empty directory. */
static void
remove_file(
	const char *name)
{
	char path[1200];
	int failed;

	/* A file or link is unlinked; a directory needs rmdir. */
	path_of(path, sizeof(path), name);
	failed = unlink(path);
	if (failed != 0 && errno != ENOENT)
		assert(rmdir(path) == 0);
}

/* Returns the permission bits of a file of the folder. */
static mode_t
mode_of(
	const char *name)
{
	char path[1200];
	struct stat status;

	/* The file must be there. */
	path_of(path, sizeof(path), name);
	assert(stat(path, &status) == 0);
	return status.st_mode & 07777;
}

/* $HOME/.config/keiland, made 0700; none without HOME. */
static void
test_folder(void)
{
	char path[RDP_STORE_PATH];
	struct stat status;

	/* Without HOME there is no folder. */
	unsetenv("HOME");
	assert(rdp_store_folder(path, sizeof(path)) == ENOENT);
	assert(path[0] == '\0');
	assert(setenv("HOME", home, 1) == 0);
	assert(rdp_store_folder(folder, sizeof(folder)) == 0);
	assert(strstr(folder, "/.config/keiland") != NULL);
	assert(stat(folder, &status) == 0 && S_ISDIR(status.st_mode));
	assert((status.st_mode & 07777) == 0700);

	/* The folder that is there is used again. */
	assert(rdp_store_folder(path, sizeof(path)) == 0);
	assert(strcmp(path, folder) == 0);
	assert(rdp_store_folder(path, 8U) == ENAMETOOLONG);
	printf("folder: ok\n");
}

/* Saved connections: missing, round trip, 0600, no password, dropped. */
static void
test_hosts(void)
{
	static struct rdp_host_list list;
	static struct rdp_host_list read_back;
	static char text[65536];

	/* No file yet: an empty list. */
	memset(&read_back, 0x5a, sizeof(read_back));
	assert(rdp_store_hosts_load(folder, &read_back) == 0);
	assert(read_back.count == 0U && read_back.dropped == 0U);

	/* Two connections, one with every field set. */
	memset(&list, 0, sizeof(list));
	list.count = 2U;
	snprintf(list.entries[0].name, sizeof(list.entries[0].name), "office");
	snprintf(list.entries[0].host_name, sizeof(list.entries[0].host_name), "::1");
	list.entries[0].port = 3390U;
	snprintf(list.entries[0].user, sizeof(list.entries[0].user), "alice");
	snprintf(list.entries[0].domain, sizeof(list.entries[0].domain), "CORP");
	snprintf(list.entries[0].password, sizeof(list.entries[0].password), "%s", TEST_PASSWORD);
	list.entries[0].width = 1600U;
	list.entries[0].height = 900U;
	snprintf(list.entries[1].name, sizeof(list.entries[1].name), "lab machine");
	snprintf(list.entries[1].host_name, sizeof(list.entries[1].host_name), "lab.example");
	list.entries[1].port = 3389U;
	assert(rdp_store_hosts_save(folder, &list) == 0);
	assert(mode_of("rdp-hosts") == 0600);
	get_file("rdp-hosts", text, sizeof(text));
	assert(strstr(text, TEST_PASSWORD) == NULL);

	assert(rdp_store_hosts_load(folder, &read_back) == 0);
	assert(read_back.count == 2U && read_back.dropped == 0U);
	assert(strcmp(read_back.entries[0].name, "office") == 0);
	assert(strcmp(read_back.entries[0].host_name, "::1") == 0);
	assert(read_back.entries[0].port == 3390U);
	assert(strcmp(read_back.entries[0].user, "alice") == 0);
	assert(strcmp(read_back.entries[0].domain, "CORP") == 0);
	assert(read_back.entries[0].width == 1600U && read_back.entries[0].height == 900U);
	assert(read_back.entries[0].password[0] == '\0');
	assert(strcmp(read_back.entries[1].name, "lab machine") == 0);

	/* A list that dropped blocks is not written over the file. */
	list.count = 1U;
	list.dropped = 1U;
	assert(rdp_store_hosts_save(folder, &list) == E2BIG);
	assert(rdp_store_hosts_load(folder, &read_back) == 0);
	assert(read_back.count == 2U);
	assert(rdp_store_hosts_save("", &list) == E2BIG);
	list.dropped = 0U;
	assert(rdp_store_hosts_save("", &list) == EINVAL);
	assert(rdp_store_hosts_load("", &read_back) == EINVAL);
	printf("saved connections: ok\n");
}

/* Remembered certificates: missing, replace keeps the other lines, 0600. */
static void
test_known(void)
{
	static const char first[] =
		"# my servers\n"
		"a.example:3389 sha256:" FP_A "\n"
		"b.example:3389 sha256:" FP_B " # the lab\n"
		"not a line\n";
	static char text[65536];
	char fingerprint[RDP_KNOWN_FINGERPRINT];

	/* No file yet: no fingerprint, and saving makes one for its owner only. */
	remove_file("rdp-known-hosts");
	assert(rdp_store_known_load(folder, "a.example", 3389U, fingerprint, sizeof(fingerprint)) == 0);
	assert(fingerprint[0] == '\0');
	assert(rdp_store_known_save(folder, "a.example", 3389U, FP_A) == 0);
	assert(mode_of("rdp-known-hosts") == 0600);
	assert(rdp_store_known_load(folder, "a.example", 3389U, fingerprint, sizeof(fingerprint)) == 0);
	assert(strcmp(fingerprint, FP_A) == 0);

	/* A replaced line leaves every other line as it was. */
	put_file("rdp-known-hosts", first, sizeof(first) - 1U);
	assert(rdp_store_known_save(folder, "a.example", 3389U, FP_C) == 0);
	get_file("rdp-known-hosts", text, sizeof(text));
	assert(strstr(text, "# my servers\n") == text);
	assert(strstr(text, "a.example:3389 sha256:" FP_C "\n") != NULL);
	assert(strstr(text, FP_A) == NULL);
	assert(strstr(text, "b.example:3389 sha256:" FP_B " # the lab\n") != NULL);
	assert(strstr(text, "not a line\n") != NULL);
	assert(mode_of("rdp-known-hosts") == 0600);
	assert(rdp_store_known_load(folder, "b.example", 3389U, fingerprint, sizeof(fingerprint)) == 0);
	assert(strcmp(fingerprint, FP_B) == 0);
	assert(rdp_store_known_load(folder, "b.example", 3390U, fingerprint, sizeof(fingerprint)) == 0);
	assert(fingerprint[0] == '\0');
	assert(rdp_store_known_load(folder, "a.example", 3389U, fingerprint, 8U) == EINVAL);
	printf("remembered certificates: ok\n");
}

/* A symbolic link is never followed, for reading or writing. */
static void
test_links(void)
{
	static const char outside[] = "b.example:3389 sha256:" FP_B "\n";
	static char text[4096];
	char fingerprint[RDP_KNOWN_FINGERPRINT];
	char target[1200];
	char link_path[1200];
	int fd;
	int length;

	/* A file outside the folder, for the links to point at. */
	length = snprintf(target, sizeof(target), "%s/outside", home);
	assert(length > 0 && (size_t)length < sizeof(target));
	fd = open(target, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	assert(fd >= 0);
	assert(write(fd, outside, sizeof(outside) - 1U) == (ssize_t)(sizeof(outside) - 1U));
	close(fd);

	/* The file itself a link: an error, never a new server. */
	remove_file("rdp-known-hosts");
	path_of(link_path, sizeof(link_path), "rdp-known-hosts");
	assert(symlink(target, link_path) == 0);
	assert(rdp_store_known_load(folder, "b.example", 3389U, fingerprint, sizeof(fingerprint)) == ELOOP);
	assert(rdp_store_known_save(folder, "a.example", 3389U, FP_A) == ELOOP);
	remove_file("rdp-known-hosts");

	/* A link waiting under the new file's name: nothing written through it. */
	path_of(link_path, sizeof(link_path), "rdp-known-hosts.new");
	assert(symlink(target, link_path) == 0);
	assert(rdp_store_known_save(folder, "a.example", 3389U, FP_A) != 0);
	remove_file("rdp-known-hosts.new");
	fd = open(target, O_RDONLY);
	assert(fd >= 0);
	length = (int)read(fd, text, sizeof(text) - 1U);
	assert(length == (int)(sizeof(outside) - 1U));
	text[length] = '\0';
	close(fd);
	assert(strcmp(text, outside) == 0);
	printf("symbolic links: ok\n");
}

/* Too large, unreadable and not regular files, and a write that fails. */
static void
test_limits(void)
{
	static struct rdp_host_list list;
	static char large[RDP_KNOWN_FILE_MAX + 16U];
	static char text[4096];
	static const char line[] = "a.example:3389 sha256:" FP_A "\n";
	char fingerprint[RDP_KNOWN_FINGERPRINT];
	char path[1200];
	uid_t user;

	/* Files larger than the program reads are refused. */
	memset(large, '#', sizeof(large));
	put_file("rdp-known-hosts", large, RDP_KNOWN_FILE_MAX + 1U);
	assert(rdp_store_known_load(folder, "a.example", 3389U, fingerprint, sizeof(fingerprint)) == EFBIG);
	assert(rdp_store_known_save(folder, "a.example", 3389U, FP_A) == EFBIG);
	put_file("rdp-hosts", large, 256U * 1024U + 1U);
	assert(rdp_store_hosts_load(folder, &list) == EFBIG);

	/* A directory in the file's place. */
	remove_file("rdp-hosts");
	path_of(path, sizeof(path), "rdp-hosts");
	assert(mkdir(path, 0700) == 0);
	assert(rdp_store_hosts_load(folder, &list) == EINVAL);
	remove_file("rdp-hosts");

	/* A file that cannot be read is an error, not a new server. */
	put_file("rdp-known-hosts", line, sizeof(line) - 1U);
	path_of(path, sizeof(path), "rdp-known-hosts");
	assert(chmod(path, 0) == 0);

	/* Root reads any file, so the check runs only for another user. */
	user = geteuid();
	if (user != 0) {
		assert(rdp_store_known_load(folder, "a.example", 3389U, fingerprint, sizeof(fingerprint)) == EACCES);
		assert(rdp_store_known_save(folder, "a.example", 3389U, FP_C) == EACCES);
		printf("unreadable file: ok\n");
	} else {
		printf("unreadable file: skipped as root\n");
	}

	/* The mode goes back for the later steps. */
	assert(chmod(path, 0600) == 0);

	/* A write that cannot make its new file leaves the old one as it was. */
	path_of(path, sizeof(path), "rdp-known-hosts.new");
	assert(mkdir(path, 0700) == 0);
	assert(rdp_store_known_save(folder, "a.example", 3389U, FP_C) != 0);
	get_file("rdp-known-hosts", text, sizeof(text));
	assert(strcmp(text, line) == 0);
	remove_file("rdp-known-hosts.new");
	printf("limits and failures: ok\n");
}
