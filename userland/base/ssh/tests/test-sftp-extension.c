/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests of the extensions sftp-client.c knows of OpenSSH's sftp-server
 * (posix-rename, statvfs, fsync, limits).
 *
 *   test-sftp-extension unit
 *     feeds bytes to the client: the VERSION pairs that do and do not
 *     count, the bytes of the four requests against bytes written out by
 *     hand, and every kind of reply.
 *
 *   test-sftp-extension live DIR PROGRAM [ARGS...]
 *     runs PROGRAM as the server on two pipes, expects it to tell of all
 *     four, and uses each once on files under DIR; the space is compared
 *     with statvfs(2).
 *
 *   test-sftp-extension none DIR PROGRAM [ARGS...]
 *     the same with a server that tells of none: the requests are refused
 *     and an ordinary one still works.
 *
 * The expected values come from the draft of SFTP version 3 and from the
 * PROTOCOL document OpenSSH publishes, not from the client's output.
 */

#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "sftp-client.h"

/* The names the server tells of, as OpenSSH's PROTOCOL document writes them. */
#define TEST_NAME_RENAME	"posix-rename@openssh.com"
#define TEST_NAME_STATVFS	"statvfs@openssh.com"
#define TEST_NAME_FSYNC		"fsync@openssh.com"
#define TEST_NAME_LIMITS	"limits@openssh.com"

/* All four of the client's flags. */
#define TEST_ALL		(SFTP_CLIENT_POSIX_RENAME | SFTP_CLIENT_STATVFS | SFTP_CLIENT_FSYNC | SFTP_CLIENT_LIMITS)

/* The seconds after which a run that hangs is killed. */
#define TEST_ALARM_SECONDS	60U

/* One name and data pair of an SSH_FXP_VERSION. */
struct test_pair {
	const char *name;
	const char *data;
};

/* A client talking to a server process on two pipes. */
struct test_live {
	struct sftp_client *client;
	pid_t pid;
	int to_server;
	int from_server;
};

/* How many checks ran. */
static unsigned long test_checks;

/* How many of them failed; the program's status is nonzero when any did. */
static unsigned long test_failures;

static void test_expect(int good, const char *what);
static struct sftp_client *test_open(void);
static void test_feed(struct sftp_client *client, const struct ssh_buf *bytes);
static void test_put_version(struct ssh_buf *bytes, const struct test_pair *pairs, size_t count);
static struct sftp_client *test_ready(const struct test_pair *pairs, size_t count);
static struct sftp_client *test_ready_all(void);
static size_t test_output_size(const struct sftp_client *client);
static void test_expect_output(struct sftp_client *client, const uint8_t *want, size_t want_size, const char *what);
static void test_drain(struct sftp_client *client);
static size_t test_begin_reply(struct ssh_buf *bytes, uint8_t type, uint32_t id);
static void test_end_reply(struct ssh_buf *bytes, size_t start);
static int test_take(struct sftp_client *client, const struct ssh_buf *bytes, struct sftp_client_reply *reply);
static void test_version_flags(const char *what, const struct test_pair *pairs, size_t count, unsigned want);
static void test_versions(void);
static void test_before_version(void);
static void test_not_supported(void);
static void test_arguments(void);
static void test_window(void);
static void test_request_bytes(void);
static void test_status_replies(void);
static void test_extended_replies(void);
static void test_short_replies(void);
static void test_wrong_replies(void);
static void test_live_start(struct test_live *live, char **command);
static void test_live_stop(struct test_live *live);
static int test_live_reply(struct test_live *live, struct sftp_client_reply *reply);
static void test_live_status(struct test_live *live, uint32_t id, const char *what);
static void test_write_file(const char *path, const char *text);
static void test_close_to(uint64_t told, uint64_t local, uint64_t total, const char *what);
static void test_live_rename(struct test_live *live, const char *directory);
static void test_live_space(struct test_live *live, const char *directory);
static void test_live_fsync(struct test_live *live, const char *directory);
static void test_live_limits(struct test_live *live);
static void test_run_live(const char *directory, char **command);
static void test_run_none(const char *directory, char **command);

/*
 * Runs the part the first argument names.
 */
int
main(
	int argc,
	char **argv)
{
	/* A server that hangs must not hang the test, and a dead one must not kill it. */
	alarm(TEST_ALARM_SECONDS);
	signal(SIGPIPE, SIG_IGN);

	/* The byte tables need no server. */
	if (argc == 2 && strcmp(argv[1], "unit") == 0) {
		test_versions();
		test_before_version();
		test_not_supported();
		test_arguments();
		test_window();
		test_request_bytes();
		test_status_replies();
		test_extended_replies();
		test_short_replies();
		test_wrong_replies();
	} else if (argc >= 4 && strcmp(argv[1], "live") == 0) {
		test_run_live(argv[2], argv + 3);
	} else if (argc >= 4 && strcmp(argv[1], "none") == 0) {
		test_run_none(argv[2], argv + 3);
	} else {
		fprintf(stderr, "usage: test-sftp-extension unit | live DIR PROGRAM... | none DIR PROGRAM...\n");
		return 2;
	}

	/* Reports the totals. */
	printf("checks: %lu, failures: %lu\n", test_checks, test_failures);
	if (test_failures != 0) {
		printf("test-sftp-extension: FAIL\n");
		return 1;
	}

	/* Succeeded: every check held. */
	printf("test-sftp-extension: PASS\n");
	return 0;
}

/* Counts one check and names it when it failed. */
static void
test_expect(
	int good,
	const char *what)
{
	test_checks++;
	if (good)
		return;

	/* Names the failed check. */
	test_failures++;
	printf("FAIL: %s\n", what);
}

/* Makes a client and drops the SSH_FXP_INIT it queued. */
static struct sftp_client *
test_open(void)
{
	struct sftp_client *client;
	int error;

	/* Without a client nothing can be tested. */
	error = sftp_client_open(&client);
	if (error != 0) {
		printf("test-sftp-extension: no client\n");
		exit(1);
	}
	test_drain(client);

	/* Succeeded: the client waits for VERSION. */
	return client;
}

/* Feeds all of the bytes to the client. */
static void
test_feed(
	struct sftp_client *client,
	const struct ssh_buf *bytes)
{
	size_t taken;
	int error;

	error = sftp_client_input(client, bytes->data, bytes->size, &taken);
	test_expect(error == 0 && taken == bytes->size, "the bytes are taken");
}

/* Builds SSH_FXP_VERSION 3 with the pairs. */
static void
test_put_version(
	struct ssh_buf *bytes,
	const struct test_pair *pairs,
	size_t count)
{
	size_t start;
	size_t i;
	int error;

	start = bytes->size;
	ssh_buf_put_u32(bytes, 0U);
	ssh_buf_put_u8(bytes, SSH_FXP_VERSION);
	ssh_buf_put_u32(bytes, 3U);

	/* Appends each name and its data as two strings. */
	for (i = 0; i < count; i++) {
		ssh_buf_put_cstring(bytes, pairs[i].name);
		ssh_buf_put_cstring(bytes, pairs[i].data);
	}

	/* Fixes the length. */
	error = ssh_sftp_end_packet(bytes, start);
	test_expect(error == 0, "the VERSION packet is built");
}

/* Makes a client that has read a VERSION with the pairs. */
static struct sftp_client *
test_ready(
	const struct test_pair *pairs,
	size_t count)
{
	struct sftp_client *client;
	struct sftp_client_reply reply;
	struct ssh_buf bytes;
	int error;

	client = test_open();
	ssh_buf_init(&bytes, SSH_SFTP_PACKET_MAX, 0);
	test_put_version(&bytes, pairs, count);

	/* Takes the VERSION. */
	error = test_take(client, &bytes, &reply);
	test_expect(error == 0 && reply.type == SSH_FXP_VERSION, "the VERSION is read");

	ssh_buf_free(&bytes);

	/* Succeeded: the client is ready for requests. */
	return client;
}

/* Makes a client whose server told of all four extensions. */
static struct sftp_client *
test_ready_all(void)
{
	static const struct test_pair pairs[] = {
		{ TEST_NAME_RENAME, "1" },
		{ TEST_NAME_STATVFS, "2" },
		{ TEST_NAME_FSYNC, "1" },
		{ TEST_NAME_LIMITS, "1" }
	};
	struct sftp_client *client;

	client = test_ready(pairs, sizeof(pairs) / sizeof(pairs[0]));

	/* Succeeded: all four may be used. */
	return client;
}

/* Returns the number of bytes waiting to be written. */
static size_t
test_output_size(
	const struct sftp_client *client)
{
	size_t size;

	(void)sftp_client_output(client, &size);

	/* Reports the count. */
	return size;
}

/* Compares the queued bytes with the wanted ones and drops them. */
static void
test_expect_output(
	struct sftp_client *client,
	const uint8_t *want,
	size_t want_size,
	const char *what)
{
	const uint8_t *bytes;
	size_t size;
	int same;

	bytes = sftp_client_output(client, &size);
	same = 0;
	if (size == want_size && memcmp(bytes, want, want_size) == 0)
		same = 1;
	test_expect(same, what);
	test_drain(client);
}

/* Drops everything queued for writing. */
static void
test_drain(
	struct sftp_client *client)
{
	size_t size;

	size = test_output_size(client);
	sftp_client_written(client, size);
}

/* Starts a reply packet for id and returns where it starts. */
static size_t
test_begin_reply(
	struct ssh_buf *bytes,
	uint8_t type,
	uint32_t id)
{
	size_t start;

	ssh_buf_reset(bytes);
	start = bytes->size;
	ssh_buf_put_u32(bytes, 0U);
	ssh_buf_put_u8(bytes, type);
	ssh_buf_put_u32(bytes, id);

	/* Succeeded: the fields follow. */
	return start;
}

/* Fixes the length of a reply packet. */
static void
test_end_reply(
	struct ssh_buf *bytes,
	size_t start)
{
	int error;

	error = ssh_sftp_end_packet(bytes, start);
	test_expect(error == 0, "the reply packet is built");
}

/* Feeds one packet and takes the reply. */
static int
test_take(
	struct sftp_client *client,
	const struct ssh_buf *bytes,
	struct sftp_client_reply *reply)
{
	int error;

	test_feed(client, bytes);
	error = sftp_client_next(client, reply);

	/* Reports what the client made of it. */
	return error;
}

/* Reads a VERSION with the pairs and compares the flags. */
static void
test_version_flags(
	const char *what,
	const struct test_pair *pairs,
	size_t count,
	unsigned want)
{
	struct sftp_client *client;
	unsigned told;

	client = test_ready(pairs, count);
	told = sftp_client_extensions(client);
	test_expect(told == want, what);
	sftp_client_close(client);
}

/* The rows of the VERSION table. */
static void
test_versions(void)
{
	static const struct test_pair all[] = {
		{ TEST_NAME_RENAME, "1" },
		{ TEST_NAME_STATVFS, "2" },
		{ TEST_NAME_FSYNC, "1" },
		{ TEST_NAME_LIMITS, "1" }
	};
	static const struct test_pair others[] = {
		{ TEST_NAME_RENAME, "2" },
		{ TEST_NAME_STATVFS, "1" },
		{ TEST_NAME_FSYNC, "2" },
		{ TEST_NAME_LIMITS, "2" }
	};
	static const struct test_pair shapes[] = {
		{ TEST_NAME_RENAME, "" },
		{ TEST_NAME_STATVFS, "20" },
		{ "fsync@openssh.co", "1" },
		{ "limits@openssh.comx", "1" },
		{ "hardlink@openssh.com", "1" }
	};
	static const struct test_pair twice[] = {
		{ TEST_NAME_FSYNC, "2" },
		{ TEST_NAME_FSYNC, "1" },
		{ TEST_NAME_LIMITS, "1" },
		{ TEST_NAME_LIMITS, "2" }
	};

	test_version_flags("all four at their versions", all, sizeof(all) / sizeof(all[0]), TEST_ALL);
	test_version_flags("other versions set no flag", others, sizeof(others) / sizeof(others[0]), 0U);
	test_version_flags("other names and lengths set no flag", shapes, sizeof(shapes) / sizeof(shapes[0]), 0U);
	test_version_flags("a name twice counts when one matches", twice, sizeof(twice) / sizeof(twice[0]), SFTP_CLIENT_FSYNC | SFTP_CLIENT_LIMITS);
	test_version_flags("no extension", all, 0U, 0U);
}

/* Before VERSION nothing is told and every request is refused as any other. */
static void
test_before_version(void)
{
	struct sftp_client *client;
	uint32_t id;
	unsigned told;
	int error;

	client = test_open();
	told = sftp_client_extensions(client);
	test_expect(told == 0U, "no flags before VERSION");

	/* Each request is refused before anything about it is looked at. */
	error = sftp_client_posix_rename(client, (const uint8_t *)"a", 1U, (const uint8_t *)"b", 1U, &id);
	test_expect(error == EINVAL, "posix-rename before VERSION");
	error = sftp_client_statvfs(client, (const uint8_t *)"a", 1U, &id);
	test_expect(error == EINVAL, "statvfs before VERSION");
	error = sftp_client_fsync(client, (const uint8_t *)"h", 1U, &id);
	test_expect(error == EINVAL, "fsync before VERSION");
	error = sftp_client_limits(client, &id);
	test_expect(error == EINVAL, "limits before VERSION");
	test_expect(test_output_size(client) == 0U, "nothing is queued before VERSION");

	sftp_client_close(client);
}

/* A server that told of nothing, or of one, gets no request it did not tell of. */
static void
test_not_supported(void)
{
	static const struct test_pair only[] = {
		{ TEST_NAME_STATVFS, "2" }
	};
	struct sftp_client *client;
	uint32_t id;
	int error;

	client = test_ready(NULL, 0U);
	error = sftp_client_posix_rename(client, (const uint8_t *)"a", 1U, (const uint8_t *)"b", 1U, &id);
	test_expect(error == ENOTSUP, "posix-rename not told of");
	error = sftp_client_statvfs(client, (const uint8_t *)"a", 1U, &id);
	test_expect(error == ENOTSUP, "statvfs not told of");
	error = sftp_client_fsync(client, (const uint8_t *)"h", 1U, &id);
	test_expect(error == ENOTSUP, "fsync not told of");
	error = sftp_client_limits(client, &id);
	test_expect(error == ENOTSUP, "limits not told of");
	test_expect(test_output_size(client) == 0U, "nothing is queued for what was not told of");
	test_expect(sftp_client_room(client) == SFTP_CLIENT_REQUESTS, "no slot is taken");
	sftp_client_close(client);

	/* One told of does not open the others. */
	client = test_ready(only, 1U);
	error = sftp_client_fsync(client, (const uint8_t *)"h", 1U, &id);
	test_expect(error == ENOTSUP, "fsync with only statvfs told of");
	error = sftp_client_statvfs(client, (const uint8_t *)"a", 1U, &id);
	test_expect(error == 0, "statvfs with only statvfs told of");
	sftp_client_close(client);
}

/* Bad paths and handles. */
static void
test_arguments(void)
{
	static uint8_t long_handle[257];
	static uint8_t long_path[SSH_SFTP_PATH_MAX + 1U];
	struct sftp_client *client;
	uint32_t id;
	int error;

	memset(long_handle, 'h', sizeof(long_handle));
	memset(long_path, 'p', sizeof(long_path));
	client = test_ready_all();

	/* Handles of 0 and 257 bytes. */
	error = sftp_client_fsync(client, long_handle, 0U, &id);
	test_expect(error == EINVAL, "an empty handle");
	error = sftp_client_fsync(client, long_handle, 257U, &id);
	test_expect(error == EINVAL, "a handle of 257 bytes");
	error = sftp_client_fsync(client, NULL, 2U, &id);
	test_expect(error == EINVAL, "no handle");

	/* A NUL in a path, and a path past the longest. */
	error = sftp_client_statvfs(client, (const uint8_t *)"a\0b", 3U, &id);
	test_expect(error == EINVAL, "a NUL in the path of statvfs");
	error = sftp_client_posix_rename(client, (const uint8_t *)"a\0b", 3U, (const uint8_t *)"c", 1U, &id);
	test_expect(error == EINVAL, "a NUL in the old path");
	error = sftp_client_posix_rename(client, (const uint8_t *)"c", 1U, (const uint8_t *)"a\0b", 3U, &id);
	test_expect(error == EINVAL, "a NUL in the new path");
	error = sftp_client_statvfs(client, long_path, sizeof(long_path), &id);
	test_expect(error == EINVAL, "a path of 4097 bytes");
	error = sftp_client_statvfs(client, NULL, 1U, &id);
	test_expect(error == EINVAL, "no path");
	test_expect(test_output_size(client) == 0U, "nothing is queued for bad arguments");

	/* The longest handle is taken. */
	error = sftp_client_fsync(client, long_handle, 256U, &id);
	test_expect(error == 0, "a handle of 256 bytes");

	sftp_client_close(client);
}

/* With 64 in flight nothing more is queued. */
static void
test_window(void)
{
	struct sftp_client *client;
	uint32_t id;
	unsigned i;
	int error;

	client = test_ready_all();
	error = 0;

	/* Fills every slot. */
	for (i = 0; i < SFTP_CLIENT_REQUESTS; i++) {
		if (error == 0)
			error = sftp_client_limits(client, &id);
	}
	test_expect(error == 0, "64 requests are queued");
	test_drain(client);

	/* Every further one waits. */
	error = sftp_client_posix_rename(client, (const uint8_t *)"a", 1U, (const uint8_t *)"b", 1U, &id);
	test_expect(error == EAGAIN, "posix-rename with 64 in flight");
	error = sftp_client_statvfs(client, (const uint8_t *)"a", 1U, &id);
	test_expect(error == EAGAIN, "statvfs with 64 in flight");
	error = sftp_client_fsync(client, (const uint8_t *)"h", 1U, &id);
	test_expect(error == EAGAIN, "fsync with 64 in flight");
	error = sftp_client_limits(client, &id);
	test_expect(error == EAGAIN, "limits with 64 in flight");
	test_expect(test_output_size(client) == 0U, "nothing is queued with 64 in flight");

	sftp_client_close(client);
}

/* The bytes of the four requests, ids 1 to 4, written out by hand. */
static void
test_request_bytes(void)
{
	static const uint8_t rename_bytes[] =
		"\x00\x00\x00\x2b" "\xc8" "\x00\x00\x00\x01"
		"\x00\x00\x00\x18" "posix-rename@openssh.com"
		"\x00\x00\x00\x01" "a"
		"\x00\x00\x00\x01" "b";
	static const uint8_t statvfs_bytes[] =
		"\x00\x00\x00\x22" "\xc8" "\x00\x00\x00\x02"
		"\x00\x00\x00\x13" "statvfs@openssh.com"
		"\x00\x00\x00\x02" "/d";
	static const uint8_t fsync_bytes[] =
		"\x00\x00\x00\x20" "\xc8" "\x00\x00\x00\x03"
		"\x00\x00\x00\x11" "fsync@openssh.com"
		"\x00\x00\x00\x02" "h0";
	static const uint8_t limits_bytes[] =
		"\x00\x00\x00\x1b" "\xc8" "\x00\x00\x00\x04"
		"\x00\x00\x00\x12" "limits@openssh.com";
	struct sftp_client *client;
	uint32_t id;
	int error;

	client = test_ready_all();

	/* Each request's bytes, the last without its string's NUL. */
	error = sftp_client_posix_rename(client, (const uint8_t *)"a", 1U, (const uint8_t *)"b", 1U, &id);
	test_expect(error == 0 && id == 1U, "posix-rename is queued as 1");
	test_expect_output(client, rename_bytes, sizeof(rename_bytes) - 1U, "the bytes of posix-rename");
	error = sftp_client_statvfs(client, (const uint8_t *)"/d", 2U, &id);
	test_expect(error == 0 && id == 2U, "statvfs is queued as 2");
	test_expect_output(client, statvfs_bytes, sizeof(statvfs_bytes) - 1U, "the bytes of statvfs");
	error = sftp_client_fsync(client, (const uint8_t *)"h0", 2U, &id);
	test_expect(error == 0 && id == 3U, "fsync is queued as 3");
	test_expect_output(client, fsync_bytes, sizeof(fsync_bytes) - 1U, "the bytes of fsync");
	error = sftp_client_limits(client, &id);
	test_expect(error == 0 && id == 4U, "limits is queued as 4");
	test_expect_output(client, limits_bytes, sizeof(limits_bytes) - 1U, "the bytes of limits");

	sftp_client_close(client);
}

/* SSH_FXP_STATUS answers each as it answers any request. */
static void
test_status_replies(void)
{
	struct sftp_client *client;
	struct sftp_client_reply reply;
	struct ssh_buf bytes;
	uint32_t id;
	size_t start;
	int error;

	client = test_ready_all();
	ssh_buf_init(&bytes, SSH_SFTP_PACKET_MAX, 0);

	/* OK for a rename. */
	error = sftp_client_posix_rename(client, (const uint8_t *)"a", 1U, (const uint8_t *)"b", 1U, &id);
	test_expect(error == 0, "posix-rename is queued");
	start = test_begin_reply(&bytes, SSH_FXP_STATUS, id);
	ssh_buf_put_u32(&bytes, SSH_FX_OK);
	ssh_buf_put_cstring(&bytes, "Success");
	ssh_buf_put_cstring(&bytes, "");
	test_end_reply(&bytes, start);
	error = test_take(client, &bytes, &reply);
	test_expect(error == 0 && reply.type == SSH_FXP_STATUS && reply.id == id && reply.error == 0 && reply.code == SSH_FX_OK, "STATUS OK for posix-rename");

	/* The unsupported code is handed on. */
	error = sftp_client_statvfs(client, (const uint8_t *)"a", 1U, &id);
	test_expect(error == 0, "statvfs is queued");
	start = test_begin_reply(&bytes, SSH_FXP_STATUS, id);
	ssh_buf_put_u32(&bytes, SSH_FX_OP_UNSUPPORTED);
	ssh_buf_put_cstring(&bytes, "no");
	ssh_buf_put_cstring(&bytes, "");
	test_end_reply(&bytes, start);
	error = test_take(client, &bytes, &reply);
	test_expect(error == 0 && reply.error == 0 && reply.code == SSH_FX_OP_UNSUPPORTED && reply.message_size == 2U && memcmp(reply.message, "no", 2U) == 0, "STATUS unsupported for statvfs");

	ssh_buf_free(&bytes);
	sftp_client_close(client);
}

/* The values of statvfs and limits, with further bytes after them. */
static void
test_extended_replies(void)
{
	struct sftp_client *client;
	struct sftp_client_reply reply;
	struct ssh_buf bytes;
	uint64_t high;
	uint32_t id;
	size_t start;
	unsigned extra;
	unsigned i;
	int error;

	client = test_ready_all();
	ssh_buf_init(&bytes, SSH_SFTP_PACKET_MAX, 0);
	high = (uint64_t)1U << 40;

	/* The eleven counts of statvfs, once bare and once with more after them. */
	for (extra = 0; extra < 2U; extra++) {
		error = sftp_client_statvfs(client, (const uint8_t *)"a", 1U, &id);
		test_expect(error == 0, "statvfs is queued");
		start = test_begin_reply(&bytes, SSH_FXP_EXTENDED_REPLY, id);
		for (i = 1; i <= 11U; i++)
			ssh_buf_put_u64(&bytes, high + i);
		for (i = 0; i < extra * 5U; i++)
			ssh_buf_put_u8(&bytes, 0xffU);
		test_end_reply(&bytes, start);
		error = test_take(client, &bytes, &reply);
		test_expect(error == 0 && reply.type == SSH_FXP_EXTENDED_REPLY && reply.id == id && reply.error == 0, "the statvfs reply is taken");
		test_expect(reply.space.block_size == high + 1U, "f_bsize");
		test_expect(reply.space.fragment_size == high + 2U, "f_frsize");
		test_expect(reply.space.blocks == high + 3U, "f_blocks");
		test_expect(reply.space.blocks_free == high + 4U, "f_bfree");
		test_expect(reply.space.blocks_available == high + 5U, "f_bavail");
		test_expect(reply.space.files == high + 6U, "f_files");
		test_expect(reply.space.files_free == high + 7U, "f_ffree");
		test_expect(reply.space.files_available == high + 8U, "f_favail");
		test_expect(reply.space.id == high + 9U, "f_fsid");
		test_expect(reply.space.flags == high + 10U, "f_flag");
		test_expect(reply.space.name_max == high + 11U, "f_namemax");
	}

	/* The four counts of limits. */
	for (extra = 0; extra < 2U; extra++) {
		error = sftp_client_limits(client, &id);
		test_expect(error == 0, "limits is queued");
		start = test_begin_reply(&bytes, SSH_FXP_EXTENDED_REPLY, id);
		for (i = 1; i <= 4U; i++)
			ssh_buf_put_u64(&bytes, high + i);
		for (i = 0; i < extra * 3U; i++)
			ssh_buf_put_u8(&bytes, 0xffU);
		test_end_reply(&bytes, start);
		error = test_take(client, &bytes, &reply);
		test_expect(error == 0 && reply.error == 0, "the limits reply is taken");
		test_expect(reply.limits.packet_max == high + 1U, "max-packet-length");
		test_expect(reply.limits.read_max == high + 2U, "max-read-length");
		test_expect(reply.limits.write_max == high + 3U, "max-write-length");
		test_expect(reply.limits.handles_max == high + 4U, "max-open-handles");
	}

	ssh_buf_free(&bytes);
	sftp_client_close(client);
}

/* A reply with too little fails its request alone. */
static void
test_short_replies(void)
{
	struct sftp_client *client;
	struct sftp_client_reply reply;
	struct ssh_buf bytes;
	uint32_t id;
	size_t start;
	unsigned i;
	int error;

	client = test_ready_all();
	ssh_buf_init(&bytes, SSH_SFTP_PACKET_MAX, 0);

	/* Ten counts of the eleven. */
	error = sftp_client_statvfs(client, (const uint8_t *)"a", 1U, &id);
	test_expect(error == 0, "statvfs is queued");
	start = test_begin_reply(&bytes, SSH_FXP_EXTENDED_REPLY, id);
	for (i = 0; i < 10U; i++)
		ssh_buf_put_u64(&bytes, 7U);
	test_end_reply(&bytes, start);
	error = test_take(client, &bytes, &reply);
	test_expect(error == 0 && reply.error == EPROTO, "a short statvfs reply fails the request");
	test_expect(reply.space.block_size == 0U && reply.space.flags == 0U, "a short statvfs reply leaves nothing");

	/* Three counts of the four and half of the last. */
	error = sftp_client_limits(client, &id);
	test_expect(error == 0, "limits is queued after a short reply");
	start = test_begin_reply(&bytes, SSH_FXP_EXTENDED_REPLY, id);
	for (i = 0; i < 3U; i++)
		ssh_buf_put_u64(&bytes, 7U);
	ssh_buf_put_u32(&bytes, 7U);
	test_end_reply(&bytes, start);
	error = test_take(client, &bytes, &reply);
	test_expect(error == 0 && reply.error == EPROTO, "a short limits reply fails the request");
	test_expect(reply.limits.packet_max == 0U && reply.limits.write_max == 0U, "a short limits reply leaves nothing");

	/* No fields at all, and the channel still goes on. */
	error = sftp_client_limits(client, &id);
	test_expect(error == 0, "limits is queued again");
	start = test_begin_reply(&bytes, SSH_FXP_EXTENDED_REPLY, id);
	test_end_reply(&bytes, start);
	error = test_take(client, &bytes, &reply);
	test_expect(error == 0 && reply.error == EPROTO, "an empty limits reply fails the request");
	test_expect(sftp_client_room(client) == SFTP_CLIENT_REQUESTS, "every slot is free again");

	ssh_buf_free(&bytes);
	sftp_client_close(client);
}

/* Replies that cannot answer the request break the stream. */
static void
test_wrong_replies(void)
{
	struct sftp_client *client;
	struct sftp_client_reply reply;
	struct ssh_buf bytes;
	uint32_t id;
	size_t start;
	unsigned kind;
	int error;

	ssh_buf_init(&bytes, SSH_SFTP_PACKET_MAX, 0);

	/*
	 * An extended reply to posix-rename, to fsync, to a plain request,
	 * and to a plain request that took the slot statvfs had; then a
	 * handle to limits.
	 */
	for (kind = 0; kind < 5U; kind++) {
		client = test_ready_all();
		if (kind == 0) {
			error = sftp_client_posix_rename(client, (const uint8_t *)"a", 1U, (const uint8_t *)"b", 1U, &id);
		} else if (kind == 1U) {
			error = sftp_client_fsync(client, (const uint8_t *)"h", 1U, &id);
		} else if (kind == 2U) {
			error = sftp_client_stat(client, (const uint8_t *)"a", 1U, &id);
		} else if (kind == 3U) {
			error = sftp_client_statvfs(client, (const uint8_t *)"a", 1U, &id);
			start = test_begin_reply(&bytes, SSH_FXP_STATUS, id);
			ssh_buf_put_u32(&bytes, SSH_FX_OK);
			ssh_buf_put_cstring(&bytes, "");
			ssh_buf_put_cstring(&bytes, "");
			test_end_reply(&bytes, start);
			if (error == 0)
				error = test_take(client, &bytes, &reply);
			if (error == 0)
				error = sftp_client_posix_rename(client, (const uint8_t *)"a", 1U, (const uint8_t *)"b", 1U, &id);
		} else {
			error = sftp_client_limits(client, &id);
		}
		test_expect(error == 0, "the request is queued");

		/* The handle for limits, the extended reply for the rest. */
		if (kind == 4U) {
			start = test_begin_reply(&bytes, SSH_FXP_HANDLE, id);
			ssh_buf_put_cstring(&bytes, "h");
		} else {
			start = test_begin_reply(&bytes, SSH_FXP_EXTENDED_REPLY, id);
			ssh_buf_put_u64(&bytes, 1U);
		}
		test_end_reply(&bytes, start);
		error = test_take(client, &bytes, &reply);
		test_expect(error == EPROTO, "a reply that cannot answer breaks the stream");
		sftp_client_close(client);
	}

	ssh_buf_free(&bytes);
}

/* Starts the server program on two pipes and a client that has read its VERSION. */
static void
test_live_start(
	struct test_live *live,
	char **command)
{
	struct sftp_client_reply reply;
	int down[2];
	int up[2];
	int error;

	/* One pipe each way. */
	error = pipe(down);
	if (error != 0)
		exit(1);
	error = pipe(up);
	if (error != 0)
		exit(1);

	/* The child is the server, on its standard input and output. */
	live->pid = fork();
	if (live->pid < 0)
		exit(1);
	if (live->pid == 0) {
		(void)dup2(down[0], 0);
		(void)dup2(up[1], 1);
		close(down[0]);
		close(down[1]);
		close(up[0]);
		close(up[1]);
		execv(command[0], command);
		_exit(127);
	}
	close(down[0]);
	close(up[1]);
	live->to_server = down[1];
	live->from_server = up[0];

	/* The handshake. */
	error = sftp_client_open(&live->client);
	if (error != 0)
		exit(1);
	error = test_live_reply(live, &reply);
	test_expect(error == 0 && reply.type == SSH_FXP_VERSION, "the server answers VERSION");
}

/* Ends the server by closing its input. */
static void
test_live_stop(
	struct test_live *live)
{
	int status;

	sftp_client_close(live->client);
	close(live->to_server);
	close(live->from_server);
	(void)waitpid(live->pid, &status, 0);
}

/* Writes what is queued and reads until one reply is whole. */
static int
test_live_reply(
	struct test_live *live,
	struct sftp_client_reply *reply)
{
	static uint8_t buffer[65536];
	const uint8_t *bytes;
	size_t size;
	size_t taken;
	ssize_t got;
	int error;

	/* Sends everything queued. */
	for (;;) {
		bytes = sftp_client_output(live->client, &size);
		if (size == 0)
			break;
		got = write(live->to_server, bytes, size);
		if (got <= 0)
			return EIO;
		sftp_client_written(live->client, (size_t)got);
	}

	/* Reads until the client has a whole packet. */
	for (;;) {
		error = sftp_client_next(live->client, reply);
		if (error != EAGAIN)
			return error;
		got = read(live->from_server, buffer, sizeof(buffer));
		if (got <= 0)
			return EIO;
		error = sftp_client_input(live->client, buffer, (size_t)got, &taken);
		if (error != 0 || taken != (size_t)got)
			return EIO;
	}
}

/* Expects SSH_FX_OK for id. */
static void
test_live_status(
	struct test_live *live,
	uint32_t id,
	const char *what)
{
	struct sftp_client_reply reply;
	int error;

	error = test_live_reply(live, &reply);
	test_expect(error == 0 && reply.id == id && reply.type == SSH_FXP_STATUS && reply.error == 0 && reply.code == SSH_FX_OK, what);
}

/* Makes a file holding text. */
static void
test_write_file(
	const char *path,
	const char *text)
{
	FILE *stream;

	stream = fopen(path, "w");
	test_expect(stream != NULL, "a test file is made");
	if (stream == NULL)
		return;
	(void)fputs(text, stream);
	(void)fclose(stream);
}

/* Expects a count that moves while other programs run to be within a hundredth of total. */
static void
test_close_to(
	uint64_t told,
	uint64_t local,
	uint64_t total,
	const char *what)
{
	uint64_t apart;
	uint64_t allowed;
	int close_enough;

	if (told > local)
		apart = told - local;
	else
		apart = local - told;
	allowed = total / 100U + 1000U;
	close_enough = 0;
	if (apart <= allowed)
		close_enough = 1;
	test_expect(close_enough, what);
}

/* posix-rename replaces the file that is there. */
static void
test_live_rename(
	struct test_live *live,
	const char *directory)
{
	char old_path[1024];
	char new_path[1024];
	char content[64];
	FILE *stream;
	size_t got;
	struct stat status;
	uint32_t id;
	int error;

	sprintf(old_path, "%.900s/a", directory);
	sprintf(new_path, "%.900s/b", directory);
	test_write_file(old_path, "new content");
	test_write_file(new_path, "old content");

	/* Renames a over b. */
	error = sftp_client_posix_rename(live->client, (const uint8_t *)old_path, strlen(old_path), (const uint8_t *)new_path, strlen(new_path), &id);
	test_expect(error == 0, "posix-rename is queued");
	test_live_status(live, id, "posix-rename onto an existing file is OK");

	/* b now holds what a held, and a is gone. */
	memset(content, 0, sizeof(content));
	got = 0;
	stream = fopen(new_path, "r");
	if (stream != NULL) {
		got = fread(content, 1U, sizeof(content) - 1U, stream);
		(void)fclose(stream);
	}
	test_expect(got == 11U && strcmp(content, "new content") == 0, "b holds what a held");
	error = stat(old_path, &status);
	test_expect(error != 0 && errno == ENOENT, "a is gone");
}

/* statvfs agrees with statvfs(2) on the same directory. */
static void
test_live_space(
	struct test_live *live,
	const char *directory)
{
	struct sftp_client_reply reply;
	struct statvfs local;
	uint64_t flags;
	uint32_t id;
	int error;

	error = sftp_client_statvfs(live->client, (const uint8_t *)directory, strlen(directory), &id);
	test_expect(error == 0, "statvfs is queued");
	error = test_live_reply(live, &reply);
	test_expect(error == 0 && reply.id == id && reply.type == SSH_FXP_EXTENDED_REPLY && reply.error == 0, "statvfs answers");
	error = statvfs(directory, &local);
	test_expect(error == 0, "statvfs(2) answers");

	/* The fixed values, then the counts that move. */
	flags = 0;
	if ((local.f_flag & ST_RDONLY) != 0)
		flags |= 1U;
	if ((local.f_flag & ST_NOSUID) != 0)
		flags |= 2U;
	test_expect(reply.space.block_size == (uint64_t)local.f_bsize, "block_size is f_bsize");
	test_expect(reply.space.fragment_size == (uint64_t)local.f_frsize, "fragment_size is f_frsize");
	test_expect(reply.space.blocks == (uint64_t)local.f_blocks, "blocks is f_blocks");
	test_expect(reply.space.files == (uint64_t)local.f_files, "files is f_files");
	test_expect(reply.space.id == (uint64_t)local.f_fsid, "id is f_fsid");
	test_expect(reply.space.flags == flags, "flags tell of read only and no set-user-id");
	test_expect(reply.space.name_max == (uint64_t)local.f_namemax, "name_max is f_namemax");
	test_close_to(reply.space.blocks_free, (uint64_t)local.f_bfree, (uint64_t)local.f_blocks, "blocks_free is f_bfree");
	test_close_to(reply.space.blocks_available, (uint64_t)local.f_bavail, (uint64_t)local.f_blocks, "blocks_available is f_bavail");
	test_close_to(reply.space.files_free, (uint64_t)local.f_ffree, (uint64_t)local.f_files, "files_free is f_ffree");
	test_close_to(reply.space.files_available, (uint64_t)local.f_favail, (uint64_t)local.f_files, "files_available is f_favail");
	printf("statvfs: %lu blocks of %lu, %lu available\n", (unsigned long)reply.space.blocks, (unsigned long)reply.space.fragment_size, (unsigned long)reply.space.blocks_available);
}

/* fsync of an open file that was written. */
static void
test_live_fsync(
	struct test_live *live,
	const char *directory)
{
	struct sftp_client_reply reply;
	char path[1024];
	uint8_t handle[256];
	size_t handle_size;
	uint32_t id;
	int error;

	/* Opens and writes a file. */
	sprintf(path, "%.900s/f", directory);
	error = sftp_client_open_file(live->client, (const uint8_t *)path, strlen(path), SSH_FXF_WRITE | SSH_FXF_CREAT | SSH_FXF_TRUNC, NULL, &id);
	test_expect(error == 0, "open is queued");
	error = test_live_reply(live, &reply);
	test_expect(error == 0 && reply.type == SSH_FXP_HANDLE && reply.error == 0, "the file is opened");
	if (error != 0 || reply.type != SSH_FXP_HANDLE)
		return;
	handle_size = reply.handle_size;
	memcpy(handle, reply.handle, handle_size);
	error = sftp_client_write(live->client, handle, handle_size, 0U, (const uint8_t *)"data", 4U, &id);
	test_expect(error == 0, "write is queued");
	test_live_status(live, id, "the write is OK");

	/* Flushes and closes it. */
	error = sftp_client_fsync(live->client, handle, handle_size, &id);
	test_expect(error == 0, "fsync is queued");
	test_live_status(live, id, "fsync is OK");
	error = sftp_client_close_handle(live->client, handle, handle_size, &id);
	test_expect(error == 0, "close is queued");
	test_live_status(live, id, "close is OK");
}

/* limits tells a read length. */
static void
test_live_limits(
	struct test_live *live)
{
	struct sftp_client_reply reply;
	uint32_t id;
	int error;

	error = sftp_client_limits(live->client, &id);
	test_expect(error == 0, "limits is queued");
	error = test_live_reply(live, &reply);
	test_expect(error == 0 && reply.id == id && reply.type == SSH_FXP_EXTENDED_REPLY && reply.error == 0, "limits answers");
	test_expect(reply.limits.read_max != 0U, "read_max is told");
	printf("limits: packet %lu, read %lu, write %lu, handles %lu\n", (unsigned long)reply.limits.packet_max, (unsigned long)reply.limits.read_max,
	    (unsigned long)reply.limits.write_max, (unsigned long)reply.limits.handles_max);
}

/* A server with all four. */
static void
test_run_live(
	const char *directory,
	char **command)
{
	struct test_live live;
	unsigned told;

	test_live_start(&live, command);
	told = sftp_client_extensions(live.client);
	test_expect(told == TEST_ALL, "the server tells of all four");

	/* Each once. */
	test_live_rename(&live, directory);
	test_live_space(&live, directory);
	test_live_fsync(&live, directory);
	test_live_limits(&live);
	test_live_stop(&live);
}

/* A server with none of them. */
static void
test_run_none(
	const char *directory,
	char **command)
{
	struct test_live live;
	struct sftp_client_reply reply;
	uint32_t id;
	unsigned told;
	size_t size;
	int error;

	test_live_start(&live, command);
	told = sftp_client_extensions(live.client);
	test_expect(told == 0U, "the server tells of none");

	/* Each is refused and nothing is queued. */
	error = sftp_client_posix_rename(live.client, (const uint8_t *)"a", 1U, (const uint8_t *)"b", 1U, &id);
	test_expect(error == ENOTSUP, "posix-rename is refused");
	error = sftp_client_statvfs(live.client, (const uint8_t *)directory, strlen(directory), &id);
	test_expect(error == ENOTSUP, "statvfs is refused");
	error = sftp_client_fsync(live.client, (const uint8_t *)"h", 1U, &id);
	test_expect(error == ENOTSUP, "fsync is refused");
	error = sftp_client_limits(live.client, &id);
	test_expect(error == ENOTSUP, "limits is refused");
	size = test_output_size(live.client);
	test_expect(size == 0U, "nothing is queued");

	/* The channel goes on. */
	error = sftp_client_stat(live.client, (const uint8_t *)directory, strlen(directory), &id);
	test_expect(error == 0, "stat is queued");
	error = test_live_reply(&live, &reply);
	test_expect(error == 0 && reply.id == id && reply.type == SSH_FXP_ATTRS && reply.error == 0, "stat still answers");
	test_live_stop(&live);
}
