/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the SMB client's requests on files: CREATE, CLOSE, READ,
 * WRITE, FLUSH, the change of a file's facts, the transaction of a pipe,
 * CANCEL and abandon, against tests/smb-server-fake.py.
 *
 *   smb-file-host-test SERVER.py DIRECTORY
 *
 * The values it expects come from MS-SMB2 2.2.13 to 2.2.39 and MS-ERREF.
 */

#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "tests/smb-client-link.h"
#include "userland/base/libsmbclient/smb-wire.h"

/* The statuses the checks expect (MS-ERREF). */
#define STATUS_INVALID_PARAMETER	0xc000000dU
#define STATUS_DEVICE_REQUEST		0xc0000010U
#define STATUS_DENIED			0xc0000022U
#define STATUS_NOT_FOUND		0xc0000034U
#define STATUS_COLLISION		0xc0000035U
#define STATUS_IS_FOLDER		0xc00000baU
#define STATUS_NOT_FOLDER		0xc0000103U
#define STATUS_CANCELLED		0xc0000120U

/* The transfer of the matrix: more than 9 MiB in this many requests at once. */
#define TRANSFER_SIZE			(9U * 1048576U + 123U)
#define TRANSFER_REQUESTS		64U

/* A MiB, and 64 KiB, what one credit pays for. */
#define MIB				1048576U
#define UNIT				65536U

/* The room of a full path of a file of the share. */
#define SHARE_ROOM			(3U * PATH_ROOM)

/* 2020-01-02T03:04:05Z and 2021-05-06T07:08:09Z in seconds since 1970. */
#define STAMP_MODIFIED			1577934245
#define STAMP_ACCESSED			1620284889

/* One request of a transfer that is on its way. */
struct piece {
	uint32_t id;
	size_t offset;
	size_t asked;
};

/* A range of a transfer that was answered short and has to be asked again. */
struct range {
	size_t offset;
	size_t size;
};

/* The content of the transfers, what is read back, and the name of a test's file. */
static uint8_t *content;
static uint8_t *back;
static char file_path[PATH_ROOM];

static int session_start(struct server *server, struct link *link, const char *const *server_options,
    const struct smb_client_options *options, uint32_t *tree);
static void session_end(struct server *server, struct link *link);
static const char *scratch_name(const char *name);
static void file_make(const char *name, const uint8_t *bytes, size_t size);
static void file_check(const char *name, const uint8_t *bytes, size_t size, const char *what);
static int create_ask(struct link *link, uint32_t tree, const char *path, unsigned flags, uint32_t attributes, struct smb_client_reply *reply);
static int close_ask(struct link *link, const struct smb_handle *handle, struct smb_client_reply *reply);
static int read_ask(struct link *link, const struct smb_handle *handle, uint64_t offset, size_t size, struct smb_client_reply *reply);
static int write_ask(struct link *link, const struct smb_handle *handle, uint64_t offset, const uint8_t *bytes, size_t size, struct smb_client_reply *reply);
static int set_ask(struct link *link, const struct smb_handle *handle, const struct smb_change *change, struct smb_client_reply *reply);
static int transact_ask(struct link *link, const struct smb_handle *handle, const uint8_t *bytes, size_t size, size_t answer_max,
    struct smb_client_reply *reply);
static int echo_ok(struct link *link);
static void transfer(struct link *link, const struct smb_handle *handle, int writing, size_t total, size_t concurrent, size_t *peak);
static void settle(struct link *link);
static void pump_async(struct link *link, unsigned count);
static void pump_pending(struct link *link, unsigned count);
static void transfer_run(const char *name, const char *const *server_options, const struct smb_client_options *options);
static void test_content(void);
static void test_matrix(void);
static void test_credits(void);
static void test_credit_shortage(void);
static void test_arguments(void);
static void test_create_bytes(void);
static void test_statuses(void);
static void test_lengths(void);
static void test_faults(void);
static void test_pending(void);
static void test_set(void);
static void test_transact(void);
static void test_cancel(void);
static void test_abandon(void);
static void test_closing(void);
static void test_answers(void);

/*
 * Runs every group of checks and reports how they went.
 */
int
main(
	int argc,
	char **argv)
{
	size_t index;
	uint32_t value;
	int written;

	/* Takes the server's script and the directory of the run. */
	if (argc != 3) {
		fprintf(stderr, "usage: smb-file-host-test SERVER.py DIRECTORY\n");
		return 2;
	}

	/* Takes where to run. */
	server_script = argv[1];
	directory = argv[2];

	/* The directory the server shares. */
	written = snprintf(share_option, sizeof(share_option), "data=%s/share", directory);
	if (written < 0 || (size_t)written >= sizeof(share_option))
		return 2;
	(void)mkdir(share_option + 5, 0700);

	/* A server that closed must not end the test with a signal. */
	(void)signal(SIGPIPE, SIG_IGN);
	setvbuf(stdout, NULL, _IONBF, 0);
	srand(1);

	/* The content of the transfers, bytes that do not repeat soon. */
	content = malloc(TRANSFER_SIZE);
	back = malloc(TRANSFER_SIZE);
	if (content == NULL || back == NULL)
		return 2;
	value = 0x1234567U;
	for (index = 0U; index < TRANSFER_SIZE; index++) {
		value = value * 1664525U + 1013904223U;
		content[index] = (uint8_t)(value >> 24);
	}

	/* The groups. */
	test_content();
	test_answers();
	test_matrix();
	test_credits();
	test_credit_shortage();
	test_arguments();
	test_create_bytes();
	test_statuses();
	test_lengths();
	test_faults();
	test_pending();
	test_set();
	test_transact();
	test_cancel();
	test_abandon();
	test_closing();

	/* Tells how it went. */
	printf("smb-file: %lu checks, %lu failures, %u servers\n", checks, failures, servers);
	free(content);
	free(back);
	if (failures != 0U)
		return 1;

	/* Succeeded. */
	return 0;
}

/* Starts a server, logs in and connects the share "data".  Returns 0 when the tree is there. */
static int
session_start(
	struct server *server,
	struct link *link,
	const char *const *server_options,
	const struct smb_client_options *options,
	uint32_t *tree)
{
	struct smb_client_reply reply;
	int error;

	/* The session. */
	server_start(server, server_options);
	error = link_open(link, server, options);
	check(error == 0, "open");
	if (error != 0)
		return error;
	error = link_run(link, 0U, &reply);
	check(error == 0 && reply.type == SMB_REPLY_READY, "ready");
	if (error != 0)
		return error;

	/* The share. */
	error = tree_ask(link, "data", &reply);
	check(error == 0 && reply.status == 0U, "the tree");
	*tree = reply.tree;

	/* Succeeded. */
	return error;
}

/* Ends the client and the server, and checks that no handle was left open. */
static void
session_end(
	struct server *server,
	struct link *link)
{
	/* The client goes first, so that the server logs how many handles it had. */
	link_close(link);
	server_stop(server);
	check(log_has(server, "\nleft 1 0\n"), "no handle left open");
}

/* A name of a file in the share that is free: what an earlier run left is removed. */
static const char *
scratch_name(
	const char *name)
{
	char path[SHARE_ROOM];

	/* One name for each server, so that no two tests share a file. */
	(void)snprintf(file_path, sizeof(file_path), "%s-%u", name, servers + 1U);
	(void)snprintf(path, sizeof(path), "%s/share/%s", directory, file_path);
	(void)chmod(path, 0700);
	(void)unlink(path);
	(void)rmdir(path);

	/* Succeeded. */
	return file_path;
}

/* Writes a file of the share from outside the protocol. */
static void
file_make(
	const char *name,
	const uint8_t *bytes,
	size_t size)
{
	char path[SHARE_ROOM];
	FILE *file;

	/* Replaces what is there. */
	(void)snprintf(path, sizeof(path), "%s/share/%s", directory, name);
	(void)chmod(path, 0700);
	file = fopen(path, "wb");
	check(file != NULL, "a file is made");
	if (file == NULL)
		return;
	if (size != 0U)
		check(fwrite(bytes, 1U, size, file) == size, "a file is written");
	(void)fclose(file);
}

/* Checks the content of a file of the share. */
static void
file_check(
	const char *name,
	const uint8_t *bytes,
	size_t size,
	const char *what)
{
	char path[SHARE_ROOM];
	uint8_t *read_bytes;
	FILE *file;
	size_t got;

	/* Reads it, one byte more than it should have. */
	(void)snprintf(path, sizeof(path), "%s/share/%s", directory, name);
	file = fopen(path, "rb");
	check(file != NULL, what);
	if (file == NULL)
		return;
	read_bytes = malloc(size + 1U);
	if (read_bytes == NULL)
		exit(2);
	got = fread(read_bytes, 1U, size + 1U, file);
	(void)fclose(file);
	check(got == size && (size == 0U || memcmp(read_bytes, bytes, size) == 0), what);
	free(read_bytes);
}

/* Queues a CREATE and takes its answer.  Returns what queuing or running returned. */
static int
create_ask(
	struct link *link,
	uint32_t tree,
	const char *path,
	unsigned flags,
	uint32_t attributes,
	struct smb_client_reply *reply)
{
	uint32_t id;
	int error;

	/* Queues it. */
	error = smb_client_create(link->client, tree, path, flags, attributes, &id);
	if (error != 0)
		return error;

	/* Its answer. */
	error = link_run(link, id, reply);
	if (error == 0)
		check(reply->type == SMB_REPLY_CREATE && reply->error == 0, "a CREATE reply");

	/* Succeeded. */
	return error;
}

/* Queues a CLOSE and takes its answer. */
static int
close_ask(
	struct link *link,
	const struct smb_handle *handle,
	struct smb_client_reply *reply)
{
	uint32_t id;
	int error;

	/* Queues it. */
	error = smb_client_close_handle(link->client, handle, &id);
	if (error != 0)
		return error;

	/* Its answer. */
	error = link_run(link, id, reply);
	if (error == 0)
		check(reply->type == SMB_REPLY_CLOSE && reply->error == 0, "a CLOSE reply");

	/* Succeeded. */
	return error;
}

/* Queues one READ and takes its answer; the data stays in the reply until the next call. */
static int
read_ask(
	struct link *link,
	const struct smb_handle *handle,
	uint64_t offset,
	size_t size,
	struct smb_client_reply *reply)
{
	uint32_t id;
	int error;

	/* Queues it. */
	error = smb_client_read(link->client, handle, offset, &size, &id);
	if (error != 0)
		return error;

	/* Its answer. */
	error = link_run(link, id, reply);
	if (error == 0)
		check(reply->type == SMB_REPLY_READ, "a READ reply");

	/* Succeeded. */
	return error;
}

/* Queues one WRITE and takes its answer. */
static int
write_ask(
	struct link *link,
	const struct smb_handle *handle,
	uint64_t offset,
	const uint8_t *bytes,
	size_t size,
	struct smb_client_reply *reply)
{
	uint32_t id;
	int error;

	/* Queues it. */
	error = smb_client_write(link->client, handle, offset, bytes, &size, &id);
	if (error != 0)
		return error;

	/* Its answer. */
	error = link_run(link, id, reply);
	if (error == 0)
		check(reply->type == SMB_REPLY_WRITE, "a WRITE reply");

	/* Succeeded. */
	return error;
}

/* Queues a change of a file and takes its answer. */
static int
set_ask(
	struct link *link,
	const struct smb_handle *handle,
	const struct smb_change *change,
	struct smb_client_reply *reply)
{
	uint32_t id;
	int error;

	/* Queues it. */
	error = smb_client_set(link->client, handle, change, &id);
	if (error != 0)
		return error;

	/* Its answer. */
	error = link_run(link, id, reply);
	if (error == 0)
		check(reply->type == SMB_REPLY_SET && reply->error == 0, "a SET reply");

	/* Succeeded. */
	return error;
}

/* Queues a transaction on a pipe and takes its answer. */
static int
transact_ask(
	struct link *link,
	const struct smb_handle *handle,
	const uint8_t *bytes,
	size_t size,
	size_t answer_max,
	struct smb_client_reply *reply)
{
	uint32_t id;
	int error;

	/* Queues it. */
	error = smb_client_transact(link->client, handle, bytes, size, answer_max, &id);
	if (error != 0)
		return error;

	/* Its answer. */
	error = link_run(link, id, reply);
	if (error == 0)
		check(reply->type == SMB_REPLY_TRANSACT && reply->error == 0, "a TRANSACT reply");

	/* Succeeded. */
	return error;
}

/* Whether the connection still answers an ECHO. */
static int
echo_ok(
	struct link *link)
{
	struct smb_client_reply reply;
	uint32_t id;
	int error;

	/* Queues it and takes its answer; no other answer may come before it. */
	error = smb_client_echo(link->client, &id);
	if (error != 0)
		return 0;
	error = link_run(link, id, &reply);
	if (error != 0 || reply.type != SMB_REPLY_ECHO || reply.status != 0U)
		return 0;

	/* Succeeded. */
	return 1;
}

/*
 * Moves total bytes of content to or from a file with concurrent requests at
 * once; what is read goes to back.  *peak is the most requests on their way.
 */
static void
transfer(
	struct link *link,
	const struct smb_handle *handle,
	int writing,
	size_t total,
	size_t concurrent,
	size_t *peak)
{
	struct piece flying[TRANSFER_REQUESTS];
	struct range again[TRANSFER_REQUESTS * 2U];
	struct smb_client_reply reply;
	size_t piece_size;
	size_t offset;
	size_t wanted;
	size_t asked;
	size_t cursor;
	size_t done;
	size_t count;
	size_t retries;
	size_t index;
	uint32_t id;
	int from_again;
	int error;

	/* The size of each request before the client cuts it. */
	piece_size = (total + TRANSFER_REQUESTS - 1U) / TRANSFER_REQUESTS;

	/* Sends while it can, then takes one answer, until every byte is moved. */
	cursor = 0U;
	done = 0U;
	count = 0U;
	retries = 0U;
	*peak = 0U;
	while (done < total) {
		while (count < concurrent && (retries != 0U || cursor < total)) {
			/* The next range: one answered short first. */
			from_again = 0;
			if (retries != 0U) {
				offset = again[retries - 1U].offset;
				wanted = again[retries - 1U].size;
				from_again = 1;
			} else {
				offset = cursor;
				wanted = total - cursor;
				if (wanted > piece_size)
					wanted = piece_size;
			}

			/* Queues it. */
			asked = wanted;
			if (writing)
				error = smb_client_write(link->client, handle, offset, content + offset, &asked, &id);
			else
				error = smb_client_read(link->client, handle, offset, &asked, &id);
			if (error == EAGAIN)
				break;
			check(error == 0 && asked != 0U && asked <= wanted, "a part of a transfer is queued");
			if (error != 0)
				return;

			/* What it does not carry stays for later. */
			if (!from_again) {
				cursor += asked;
			} else if (asked == wanted) {
				retries--;
			} else {
				again[retries - 1U].offset += asked;
				again[retries - 1U].size -= asked;
			}

			flying[count].id = id;
			flying[count].offset = offset;
			flying[count].asked = asked;
			count++;
			link_flush(link);
		}

		/* The most on their way so far. */
		if (count > *peak)
			*peak = count;

		/* The next answer. */
		check(count != 0U, "a transfer does not stop");
		if (count == 0U)
			return;
		error = link_run(link, ANY_ID, &reply);
		check(error == 0, "a part is answered");
		if (error != 0)
			return;
		for (index = 0U; index < count && flying[index].id != reply.id; index++)
			;
		check(index < count, "the answer of a part that was sent");
		if (index >= count)
			return;
		check(reply.status == 0U && reply.error == 0, "a part succeeds");
		if (reply.status != 0U || reply.error != 0)
			return;

		/* What came of it. */
		if (!writing) {
			check(reply.size != 0U && reply.size <= flying[index].asked, "a READ gives data");
			if (reply.size == 0U || reply.size > flying[index].asked)
				return;
			memcpy(back + flying[index].offset, reply.data, reply.size);
		}
		done += reply.size;
		if (reply.size < flying[index].asked) {
			again[retries].offset = flying[index].offset + reply.size;
			again[retries].size = flying[index].asked - reply.size;
			retries++;
		}

		flying[index] = flying[count - 1U];
		count--;
	}
}

/* Takes what comes until nothing is on its way or waits to be closed; no answer may be given. */
static void
settle(
	struct link *link)
{
	struct smb_client_reply reply;
	time_t deadline;
	size_t size;
	int error;

	/* Until the engine has nothing left to do. */
	deadline = time(NULL) + WAIT_SECONDS;
	for (;;) {
		error = smb_client_next(link->client, &reply);
		if (error == 0) {
			check(0, "no answer is given");
			continue;
		}
		if (error != EAGAIN) {
			check(0, "the connection goes on");
			return;
		}

		/* Sends what was queued, and stops when there is nothing left. */
		link_flush(link);
		(void)smb_client_output(link->client, &size);
		if (link->client->pending_count == 0U && link->client->closing_count == 0U && size == 0U)
			return;
		if (time(NULL) > deadline) {
			check(0, "the engine settles");
			return;
		}
		if (link->have == 0U && link_read(link) != 0) {
			check(0, "the server answers");
			return;
		}
		link_feed(link);
	}
}

/* Takes what comes until count messages have had the interim answer. */
static void
pump_async(
	struct link *link,
	unsigned count)
{
	struct smb_client_reply reply;
	time_t deadline;
	size_t index;
	unsigned late;
	int error;

	/* Until enough messages have an id to cancel with. */
	deadline = time(NULL) + WAIT_SECONDS;
	for (;;) {
		error = smb_client_next(link->client, &reply);
		if (error == 0) {
			check(0, "no answer is given before the interim one");
			return;
		}

		/* The interim answers seen so far. */
		late = 0U;
		for (index = 0U; index < SMB_CLIENT_REQUESTS; index++) {
			if (link->client->pending[index].used && link->client->pending[index].async_id != 0U)
				late++;
		}
		if (late >= count)
			return;

		if (error != EAGAIN || time(NULL) > deadline) {
			check(0, "an interim answer comes");
			return;
		}
		link_flush(link);
		if (link->have == 0U && link_read(link) != 0) {
			check(0, "the server answers");
			return;
		}
		link_feed(link);
	}
}

/* Takes what comes until count messages are on their way; no answer may be given. */
static void
pump_pending(
	struct link *link,
	unsigned count)
{
	struct smb_client_reply reply;
	time_t deadline;
	int error;

	/* Until the others are answered. */
	deadline = time(NULL) + WAIT_SECONDS;
	while (link->client->pending_count > count) {
		error = smb_client_next(link->client, &reply);
		if (error == 0) {
			check(0, "no answer is given");
			return;
		}
		if (error != EAGAIN || time(NULL) > deadline) {
			check(0, "the request is answered");
			return;
		}
		if (link->client->pending_count <= count)
			return;
		link_flush(link);
		if (link->have == 0U && link_read(link) != 0) {
			check(0, "the server answers");
			return;
		}
		link_feed(link);
	}
}

/* A small file through every step: made, written, read, flushed, closed, opened again. */
static void
test_content(void)
{
	static const uint8_t hello[5] = { 'h', 'e', 'l', 'l', 'o' };
	struct smb_client_options options;
	struct smb_client_reply reply;
	struct smb_handle handle;
	struct server server;
	struct link link;
	const char *name;
	uint32_t tree;
	uint32_t id;
	int error;

	/* A session on the default dialect. */
	(void)snprintf(context, sizeof(context), "content");
	options_default(&options);
	name = scratch_name("small");
	if (session_start(&server, &link, NULL, &options, &tree) != 0) {
		session_end(&server, &link);
		return;
	}

	/* Makes it and writes into it. */
	error = create_ask(&link, tree, name, SMB_OPEN_READ | SMB_OPEN_WRITE | SMB_OPEN_NEW, 0U, &reply);
	check(error == 0 && reply.status == 0U && reply.has_handle, "create a new file");
	handle = reply.handle;
	check(handle.tree == tree, "the handle is of the tree");
	check((reply.info.have & (SMB_INFO_SIZE | SMB_INFO_TIMES | SMB_INFO_ATTRIBUTES)) ==
	    (SMB_INFO_SIZE | SMB_INFO_TIMES | SMB_INFO_ATTRIBUTES), "what a CREATE tells");
	check(reply.info.size == 0U && reply.info.kind == SMB_KIND_FILE, "an empty file");
	error = write_ask(&link, &handle, 0U, hello, sizeof(hello), &reply);
	check(error == 0 && reply.status == 0U && reply.error == 0 && reply.size == sizeof(hello), "write");
	error = smb_client_flush(link.client, &handle, &id);
	check(error == 0, "flush is queued");
	error = link_run(&link, id, &reply);
	check(error == 0 && reply.type == SMB_REPLY_FLUSH && reply.status == 0U && reply.error == 0, "flush");

	/* Reads it back. */
	error = read_ask(&link, &handle, 0U, 100U, &reply);
	check(error == 0 && reply.status == 0U && reply.error == 0, "read");
	check(reply.size == sizeof(hello) && reply.data != NULL && memcmp(reply.data, hello, sizeof(hello)) == 0, "the content");
	check(reply.end == 0 && reply.more == 0, "a short read is not the end");

	/* Closes it, with its facts. */
	error = close_ask(&link, &handle, &reply);
	check(error == 0 && reply.status == 0U, "close");
	check((reply.info.have & SMB_INFO_SIZE) != 0U && reply.info.size == sizeof(hello), "the size at the close");
	file_check(name, hello, sizeof(hello), "the file on the disk");

	/* Opens it again, without the right to write. */
	error = create_ask(&link, tree, name, SMB_OPEN_READ, 0U, &reply);
	check(error == 0 && reply.status == 0U && reply.has_handle && reply.info.size == sizeof(hello), "open it again");
	handle = reply.handle;
	error = write_ask(&link, &handle, 0U, hello, 1U, &reply);
	check(error == 0 && reply.status == STATUS_DENIED, "no write on a reading handle");
	error = close_ask(&link, &handle, &reply);
	check(error == 0 && reply.status == 0U, "close again");

	/* A folder: the top of the share. */
	error = create_ask(&link, tree, "", SMB_OPEN_READ | SMB_OPEN_FOLDER, 0U, &reply);
	check(error == 0 && reply.status == 0U && reply.info.kind == SMB_KIND_FOLDER, "the top is a folder");
	handle = reply.handle;
	error = close_ask(&link, &handle, &reply);
	check(error == 0 && reply.status == 0U, "close the top");

	/* Done. */
	session_end(&server, &link);
}

/* Writes and reads the big file of the matrix and compares. */
static void
transfer_run(
	const char *name,
	const char *const *server_options,
	const struct smb_client_options *options)
{
	struct smb_client_reply reply;
	struct smb_handle handle;
	struct server server;
	struct link link;
	const char *file;
	uint32_t tree;
	size_t peak;
	int error;

	/* The session. */
	(void)snprintf(context, sizeof(context), "transfer %s", name);
	file = scratch_name("big");
	if (session_start(&server, &link, server_options, options, &tree) != 0) {
		session_end(&server, &link);
		return;
	}

	/* Writes it with many requests at once. */
	error = create_ask(&link, tree, file, SMB_OPEN_READ | SMB_OPEN_WRITE | SMB_OPEN_NEW, 0U, &reply);
	check(error == 0 && reply.status == 0U && reply.has_handle, "create");
	handle = reply.handle;
	transfer(&link, &handle, 1, TRANSFER_SIZE, TRANSFER_REQUESTS, &peak);
	check(peak == TRANSFER_REQUESTS, "the writes are on their way together");
	error = close_ask(&link, &handle, &reply);
	check(error == 0 && reply.status == 0U && reply.info.size == TRANSFER_SIZE, "close after the writes");
	file_check(file, content, TRANSFER_SIZE, "the written content");

	/* Reads it back the same way. */
	error = create_ask(&link, tree, file, SMB_OPEN_READ, 0U, &reply);
	check(error == 0 && reply.status == 0U && reply.info.size == TRANSFER_SIZE, "open to read");
	handle = reply.handle;
	memset(back, 0, TRANSFER_SIZE);
	transfer(&link, &handle, 0, TRANSFER_SIZE, TRANSFER_REQUESTS, &peak);
	check(peak == TRANSFER_REQUESTS, "the reads are on their way together");
	check(memcmp(back, content, TRANSFER_SIZE) == 0, "the content read back");
	error = close_ask(&link, &handle, &reply);
	check(error == 0 && reply.status == 0U, "close after the reads");

	/* Done. */
	session_end(&server, &link);
}

/* The big transfer with every dialect, way to sign and way to encrypt. */
static void
test_matrix(void)
{
	static const char *const signings[2] = { "gmac", "cmac" };
	static const char *const old[4][4] = {
		{ "--dialect", "210", NULL, NULL },
		{ "--dialect", "210", "--no-large-mtu", NULL },
		{ "--dialect", "300", NULL, NULL },
		{ "--dialect", "300", "--encrypt-session", NULL }
	};
	static const char *const old_names[4] = { "210", "210 small", "300", "300 encrypted" };
	static const char *const modes[4] = { "plain", "128-gcm", "256-gcm", "encrypt-share" };
	struct smb_client_options options;
	const char *server_options[8];
	char name[128];
	unsigned signing;
	unsigned mode;
	unsigned index;
	size_t at;

	/* The dialects before 3.1.1. */
	options_default(&options);
	for (index = 0U; index < 4U; index++) {
		at = 0U;
		server_options[at++] = old[index][0];
		server_options[at++] = old[index][1];
		if (old[index][2] != NULL)
			server_options[at++] = old[index][2];
		if (index == 3U) {
			server_options[at++] = "--cipher";
			server_options[at++] = "128-ccm";
		}
		server_options[at] = NULL;
		transfer_run(old_names[index], server_options, &options);
	}

	/* 3.1.1, each way to sign, unencrypted and encrypted. */
	for (signing = 0U; signing < 2U; signing++) {
		for (mode = 0U; mode < 4U; mode++) {
			at = 0U;
			server_options[at++] = "--signing";
			server_options[at++] = signings[signing];
			if (mode == 1U || mode == 2U) {
				server_options[at++] = "--cipher";
				server_options[at++] = modes[mode];
				server_options[at++] = "--encrypt-session";
			} else if (mode == 3U) {
				server_options[at++] = "--encrypt-share";
			}
			server_options[at] = NULL;
			(void)snprintf(name, sizeof(name), "311 %s %s", signings[signing], modes[mode]);
			transfer_run(name, server_options, &options);
		}
	}
}

/* A MiB with few credits, and one request for a MiB with many. */
static void
test_credits(void)
{
	static const char *const counts[3] = { "1", "2", "3" };
	struct smb_client_options options;
	struct smb_client_reply reply;
	struct smb_handle handle;
	struct server server;
	struct link link;
	const char *server_options[4];
	const char *name;
	char line[256];
	time_t started;
	uint32_t tree;
	size_t peak;
	unsigned index;
	int error;

	/* 1 MiB written and read with 1, 2 and 3 credits. */
	options_default(&options);
	for (index = 0U; index < 3U; index++) {
		(void)snprintf(context, sizeof(context), "credits %s", counts[index]);
		server_options[0] = "--credits";
		server_options[1] = counts[index];
		server_options[2] = NULL;
		name = scratch_name("few");
		if (session_start(&server, &link, server_options, &options, &tree) != 0) {
			session_end(&server, &link);
			continue;
		}
		started = time(NULL);
		error = create_ask(&link, tree, name, SMB_OPEN_READ | SMB_OPEN_WRITE | SMB_OPEN_NEW, 0U, &reply);
		check(error == 0 && reply.status == 0U, "create");
		handle = reply.handle;
		transfer(&link, &handle, 1, MIB, TRANSFER_REQUESTS, &peak);
		memset(back, 0, MIB);
		transfer(&link, &handle, 0, MIB, TRANSFER_REQUESTS, &peak);
		check(memcmp(back, content, MIB) == 0, "the content read back");
		error = close_ask(&link, &handle, &reply);
		check(error == 0 && reply.status == 0U, "close");
		check(time(NULL) - started < 30, "in less than 30 seconds");
		session_end(&server, &link);
	}

	/* With 512 credits a MiB goes in one request that costs 16. */
	(void)snprintf(context, sizeof(context), "credits 512");
	server_options[0] = "--credits";
	server_options[1] = "512";
	server_options[2] = NULL;
	name = scratch_name("many");
	if (session_start(&server, &link, server_options, &options, &tree) != 0) {
		session_end(&server, &link);
		return;
	}
	error = create_ask(&link, tree, name, SMB_OPEN_READ | SMB_OPEN_WRITE | SMB_OPEN_NEW, 0U, &reply);
	check(error == 0 && reply.status == 0U, "create");
	handle = reply.handle;
	error = write_ask(&link, &handle, 0U, content, MIB, &reply);
	check(error == 0 && reply.status == 0U && reply.size == MIB, "a MiB written at once");
	error = read_ask(&link, &handle, 0U, MIB, &reply);
	check(error == 0 && reply.status == 0U && reply.size == MIB && memcmp(reply.data, content, MIB) == 0,
	    "a MiB read at once");
	error = close_ask(&link, &handle, &reply);
	check(error == 0 && reply.status == 0U, "close");
	link_close(&link);
	server_stop(&server);
	check(log_count(&server, "request 1 WRITE ") == 1U && log_count(&server, "request 1 READ ") == 1U,
	    "one request each");
	check(log_last(&server, "request 1 WRITE ", line, sizeof(line)) && strstr(line, " charge=16 ") != NULL,
	    "a WRITE of a MiB costs 16");
	check(log_last(&server, "request 1 READ ", line, sizeof(line)) && strstr(line, " charge=16 ") != NULL,
	    "a READ of a MiB costs 16");
}

/* What a length is cut to when credits are short. */
static void
test_credit_shortage(void)
{
	static const char *const three[] = { "--credits", "3", NULL };
	struct smb_client_options options;
	struct smb_client_reply reply;
	struct smb_handle handle;
	struct server server;
	struct link link;
	const char *name;
	uint32_t tree;
	uint32_t first;
	uint32_t second;
	size_t size;
	int error;

	/* A file of a MiB on a server that gives three credits. */
	(void)snprintf(context, sizeof(context), "short of credits");
	options_default(&options);
	name = scratch_name("short");
	if (session_start(&server, &link, three, &options, &tree) != 0) {
		session_end(&server, &link);
		return;
	}
	file_make(name, content, MIB);
	error = create_ask(&link, tree, name, SMB_OPEN_READ, 0U, &reply);
	check(error == 0 && reply.status == 0U, "open");
	handle = reply.handle;

	/* One on its way takes one credit; two are too few for a MiB, which is not cut small. */
	size = 1U;
	error = smb_client_read(link.client, &handle, 0U, &size, &first);
	check(error == 0 && size == 1U, "a small read is queued");
	check(smb_client_room(link.client) == 2U * UNIT, "the room of two credits");
	size = MIB;
	error = smb_client_read(link.client, &handle, 0U, &size, &second);
	check(error == EAGAIN && size == MIB, "a large read waits for credits");
	size = 2U * UNIT;
	error = smb_client_read(link.client, &handle, 0U, &size, &second);
	check(error == 0 && size == 2U * UNIT, "a read the credits pay goes");
	error = link_run(&link, first, &reply);
	check(error == 0 && reply.size == 1U, "the first one");
	error = link_run(&link, second, &reply);
	check(error == 0 && reply.size == 2U * UNIT, "the second one");

	/* With nothing on its way a MiB goes as far as the credits pay. */
	size = MIB;
	error = smb_client_read(link.client, &handle, 0U, &size, &first);
	check(error == 0 && size == 3U * UNIT, "the three credits pay 192 KiB");
	error = link_run(&link, first, &reply);
	check(error == 0 && reply.size == 3U * UNIT, "its answer");

	/* Done. */
	error = close_ask(&link, &handle, &reply);
	check(error == 0, "close");
	session_end(&server, &link);
}

/* Every argument that is refused, and the handle of a tree that is not there. */
static void
test_arguments(void)
{
	static const uint8_t byte = 0U;
	struct smb_client_options options;
	struct smb_client_reply reply;
	struct smb_change change;
	struct smb_handle handle;
	struct smb_handle other;
	struct server server;
	struct link link;
	const char *name;
	uint8_t *large;
	uint32_t tree;
	uint32_t id;
	uint32_t end_id;
	size_t size;
	int error;

	/* A session and a file. */
	(void)snprintf(context, sizeof(context), "arguments");
	options_default(&options);
	name = scratch_name("args");
	if (session_start(&server, &link, NULL, &options, &tree) != 0) {
		session_end(&server, &link);
		return;
	}
	file_make(name, content, 10U);
	error = create_ask(&link, tree, name, SMB_OPEN_READ | SMB_OPEN_WRITE, 0U, &reply);
	check(error == 0 && reply.status == 0U, "open");
	handle = reply.handle;

	/* CREATE: the flags. */
	check(smb_client_create(link.client, tree, "a", 0U, 0U, &id) == EINVAL, "neither READ nor WRITE");
	check(smb_client_create(link.client, tree, "a", SMB_OPEN_NEW, 0U, &id) == EINVAL, "NEW alone");
	check(smb_client_create(link.client, tree, "a", SMB_OPEN_READ | 0x10U, 0U, &id) == EINVAL, "an unknown flag");
	check(smb_client_create(link.client, tree, "a", SMB_OPEN_READ | SMB_OPEN_WRITE | SMB_OPEN_FOLDER, 0U, &id) == EINVAL,
	    "a folder to write");

	/* CREATE: the attributes, the empty path, the arguments. */
	check(smb_client_create(link.client, tree, "a", SMB_OPEN_READ, SMB_ATTRIBUTE_DIRECTORY, &id) == EINVAL,
	    "an attribute that is not to be set");
	check(smb_client_create(link.client, tree, "a", SMB_OPEN_READ, 0x400U, &id) == EINVAL, "another attribute");
	check(smb_client_create(link.client, tree, "", SMB_OPEN_READ, 0U, &id) == EINVAL, "the top as a file");
	check(smb_client_create(link.client, tree, "", SMB_OPEN_READ | SMB_OPEN_FOLDER | SMB_OPEN_NEW, 0U, &id) == EINVAL,
	    "the top made");
	check(smb_client_create(link.client, tree, NULL, SMB_OPEN_READ, 0U, &id) == EINVAL, "no path");
	check(smb_client_create(link.client, tree, "a", SMB_OPEN_READ, 0U, NULL) == EINVAL, "no id");
	check(smb_client_create(link.client, tree, "a//b", SMB_OPEN_READ, 0U, &id) == EINVAL, "a name SMB cannot hold");
	check(smb_client_create(link.client, tree + 99U, "a", SMB_OPEN_READ, 0U, &id) == EINVAL, "no such tree");

	/* A handle of an unknown tree. */
	other = handle;
	other.tree = tree + 99U;
	size = 1U;
	check(smb_client_close_handle(link.client, &other, &id) == EINVAL, "close in no tree");
	check(smb_client_read(link.client, &other, 0U, &size, &id) == EINVAL, "read in no tree");
	check(smb_client_write(link.client, &other, 0U, &byte, &size, &id) == EINVAL, "write in no tree");
	check(smb_client_flush(link.client, &other, &id) == EINVAL, "flush in no tree");

	/* READ and WRITE: the size and the place. */
	size = 0U;
	check(smb_client_read(link.client, &handle, 0U, &size, &id) == EINVAL, "a read of nothing");
	check(smb_client_write(link.client, &handle, 0U, &byte, &size, &id) == EINVAL, "a write of nothing");
	size = 2U;
	check(smb_client_read(link.client, &handle, 0x7fffffffffffffffULL, &size, &id) == EINVAL, "past the last place");
	size = 1U;
	check(smb_client_write(link.client, &handle, 0x8000000000000001ULL, &byte, &size, &id) == EINVAL, "far past it");
	check(smb_client_read(link.client, &handle, 0U, NULL, &id) == EINVAL, "no size");
	check(smb_client_write(link.client, &handle, 0U, NULL, &size, &id) == EINVAL, "no data");
	check(smb_client_read(link.client, NULL, 0U, &size, &id) == EINVAL, "no handle");

	/* SET: what can be changed. */
	memset(&change, 0, sizeof(change));
	check(smb_client_set(link.client, &handle, &change, &id) == EINVAL, "nothing to change");
	change.set = 0x10U;
	check(smb_client_set(link.client, &handle, &change, &id) == EINVAL, "an unknown change");
	change.set = SMB_SET_ATTRIBUTES;
	check(smb_client_set(link.client, &handle, &change, &id) == EINVAL, "no attribute at all");
	change.set = SMB_SET_SIZE;
	change.size = 0x8000000000000000ULL;
	check(smb_client_set(link.client, &handle, &change, &id) == EINVAL, "a size too large");

	/* TRANSACT: both sizes. */
	large = calloc(1U, 65537U);
	if (large == NULL)
		exit(2);
	check(smb_client_transact(link.client, &handle, large, 0U, 10U, &id) == EINVAL, "an empty input");
	check(smb_client_transact(link.client, &handle, large, 65537U, 10U, &id) == EINVAL, "a long input");
	check(smb_client_transact(link.client, &handle, large, 10U, 0U, &id) == EINVAL, "no room for an answer");
	check(smb_client_transact(link.client, &handle, large, 10U, 65537U, &id) == EINVAL, "too much room");
	check(smb_client_transact(link.client, &handle, NULL, 10U, 10U, &id) == EINVAL, "no input");
	free(large);
	check(link.client->pending_count == 0U, "nothing was queued");

	/* A tree being left takes no request, and after it neither. */
	error = smb_client_tree_end(link.client, tree, &end_id);
	check(error == 0, "leave the tree");
	size = 1U;
	check(smb_client_read(link.client, &handle, 0U, &size, &id) == EINVAL, "read in a tree being left");
	check(smb_client_create(link.client, tree, "a", SMB_OPEN_READ, 0U, &id) == EINVAL, "create there");
	error = link_run(&link, end_id, &reply);
	check(error == 0 && reply.status == 0U, "left");
	check(smb_client_close_handle(link.client, &handle, &id) == EINVAL, "close after the tree");

	/* Done. */
	session_end(&server, &link);
}

/* The bytes of a CREATE, read from the output (MS-SMB2 2.2.13). */
static void
test_create_bytes(void)
{
	static const struct {
		const char *path;
		unsigned flags;
		uint32_t attributes;
		uint32_t access;
		uint32_t wire_attributes;
		uint32_t disposition;
		uint32_t options;
		unsigned name_bytes;
	} cases[] = {
		{ "a", SMB_OPEN_READ, 0U, 0x00120089U, 0U, 1U, 0x40U, 2U },
		{ "a", SMB_OPEN_WRITE, 0U, 0x00100196U, 0U, 1U, 0x40U, 2U },
		{ "ab", SMB_OPEN_READ | SMB_OPEN_WRITE, 0U, 0x0012019fU, 0U, 1U, 0x40U, 4U },
		{ "a", SMB_OPEN_READ, SMB_ATTRIBUTE_HIDDEN, 0x00120089U, 0U, 1U, 0x40U, 2U },
		{ "a", SMB_OPEN_WRITE | SMB_OPEN_NEW, 0U, 0x00100196U, 0x80U, 2U, 0x40U, 2U },
		{ "a", SMB_OPEN_WRITE | SMB_OPEN_NEW, SMB_ATTRIBUTE_READ_ONLY, 0x00100196U, 0x01U, 2U, 0x40U, 2U },
		{ "a", SMB_OPEN_READ | SMB_OPEN_FOLDER, 0U, 0x00120089U, 0U, 1U, 0x01U, 2U },
		{ "a", SMB_OPEN_READ | SMB_OPEN_FOLDER | SMB_OPEN_NEW, 0U, 0x00120089U, 0x10U, 2U, 0x01U, 2U },
		{ "a", SMB_OPEN_READ | SMB_OPEN_FOLDER | SMB_OPEN_NEW, SMB_ATTRIBUTE_HIDDEN, 0x00120089U, 0x12U, 2U, 0x01U, 2U },
		{ "", SMB_OPEN_READ | SMB_OPEN_FOLDER, 0U, 0x00120089U, 0U, 1U, 0x01U, 0U }
	};
	struct smb_client_options options;
	struct smb_client_reply reply;
	struct server server;
	struct link link;
	const uint8_t *bytes;
	const uint8_t *body;
	uint32_t tree;
	uint32_t id;
	size_t size;
	size_t index;
	size_t expected;
	int error;

	/* A session that signs and does not encrypt, so the body can be read. */
	(void)snprintf(context, sizeof(context), "the bytes of CREATE");
	options_default(&options);
	if (session_start(&server, &link, NULL, &options, &tree) != 0) {
		session_end(&server, &link);
		return;
	}

	/* Each case is queued, looked at, then answered and closed when it opened. */
	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		error = smb_client_create(link.client, tree, cases[index].path, cases[index].flags, cases[index].attributes, &id);
		check(error == 0, "queued");
		if (error != 0)
			continue;
		bytes = smb_client_output(link.client, &size);
		expected = 4U + 64U + 56U + (cases[index].name_bytes != 0U ? cases[index].name_bytes : 2U);
		check(bytes != NULL && size == expected, "the length of the message");
		if (bytes != NULL && size == expected) {
			body = bytes + 4U + 64U;
			check(smb_get16(body) == 57U, "StructureSize");
			check(smb_get32(body + 4) == 2U, "Impersonation");
			check(smb_get32(body + 24) == cases[index].access, "DesiredAccess");
			check(smb_get32(body + 28) == cases[index].wire_attributes, "FileAttributes");
			check(smb_get32(body + 32) == 7U, "ShareAccess");
			check(smb_get32(body + 36) == cases[index].disposition, "CreateDisposition");
			check(smb_get32(body + 40) == cases[index].options, "CreateOptions");
			check(smb_get16(body + 44) == 120U && smb_get16(body + 46) == cases[index].name_bytes, "the name");
		}
		error = link_run(&link, id, &reply);
		check(error == 0, "answered");
		if (error == 0 && reply.has_handle) {
			error = close_ask(&link, &reply.handle, &reply);
			check(error == 0, "closed");
		}
	}

	/* Done. */
	session_end(&server, &link);
}

/* The statuses of a CREATE that fails. */
static void
test_statuses(void)
{
	struct smb_client_options options;
	struct smb_client_reply reply;
	struct server server;
	struct link link;
	const char *name;
	char folder[PATH_ROOM];
	char path[SHARE_ROOM];
	uint32_t tree;
	int error;

	/* A session, a file and a folder. */
	(void)snprintf(context, sizeof(context), "statuses");
	options_default(&options);
	name = scratch_name("there");
	(void)snprintf(folder, sizeof(folder), "folder-%u", servers + 1U);
	(void)snprintf(path, sizeof(path), "%s/share/%s", directory, folder);
	(void)mkdir(path, 0700);
	if (session_start(&server, &link, NULL, &options, &tree) != 0) {
		session_end(&server, &link);
		return;
	}
	file_make(name, content, 3U);

	/* A name that is not there, one that is, and the wrong kind. */
	error = create_ask(&link, tree, "nothing-here", SMB_OPEN_READ, 0U, &reply);
	check(error == 0 && reply.status == STATUS_NOT_FOUND && reply.has_handle == 0, "a missing name");
	error = create_ask(&link, tree, name, SMB_OPEN_WRITE | SMB_OPEN_NEW, 0U, &reply);
	check(error == 0 && reply.status == STATUS_COLLISION && reply.has_handle == 0, "a name that is taken");
	error = create_ask(&link, tree, folder, SMB_OPEN_READ, 0U, &reply);
	check(error == 0 && reply.status == STATUS_IS_FOLDER && reply.has_handle == 0, "a folder where a file is asked");
	error = create_ask(&link, tree, name, SMB_OPEN_READ | SMB_OPEN_FOLDER, 0U, &reply);
	check(error == 0 && reply.status == STATUS_NOT_FOLDER && reply.has_handle == 0, "a file where a folder is asked");
	check(echo_ok(&link), "the connection goes on");

	/* Done. */
	session_end(&server, &link);
}

/* The length a read carries, and the end of a file. */
static void
test_lengths(void)
{
	static const struct {
		const char *name;
		const char *option;
		const char *value;
		size_t expected;
	} cases[] = {
		{ "1 MiB at most", NULL, NULL, MIB },
		{ "the server's largest", "--max-io", "131072", 131072U },
		{ "without large MTU", "--no-large-mtu", NULL, UNIT }
	};
	struct smb_client_options options;
	struct smb_client_reply reply;
	struct smb_handle handle;
	struct server server;
	struct link link;
	const char *server_options[5];
	const char *name;
	uint32_t tree;
	uint32_t id;
	size_t size;
	size_t index;
	size_t at;
	int error;

	/* Each server, a want far beyond it. */
	options_default(&options);
	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		(void)snprintf(context, sizeof(context), "lengths: %s", cases[index].name);
		at = 0U;
		if (cases[index].option != NULL)
			server_options[at++] = cases[index].option;
		if (cases[index].value != NULL)
			server_options[at++] = cases[index].value;
		server_options[at] = NULL;
		name = scratch_name("length");
		if (session_start(&server, &link, server_options, &options, &tree) != 0) {
			session_end(&server, &link);
			continue;
		}
		file_make(name, content, 100U);
		error = create_ask(&link, tree, name, SMB_OPEN_READ | SMB_OPEN_WRITE, 0U, &reply);
		check(error == 0 && reply.status == 0U, "open");
		handle = reply.handle;

		size = 4U * MIB;
		error = smb_client_read(link.client, &handle, 0U, &size, &id);
		check(error == 0 && size == cases[index].expected, "what a read asks for");
		error = link_run(&link, id, &reply);
		check(error == 0 && reply.status == 0U && reply.size == 100U && reply.end == 0, "a short read");
		size = 4U * MIB;
		error = smb_client_write(link.client, &handle, 0U, content, &size, &id);
		check(error == 0 && size == cases[index].expected, "what a write carries");
		error = link_run(&link, id, &reply);
		check(error == 0 && reply.status == 0U && reply.size == cases[index].expected, "written");

		/* The end of the file, and the last place a read may name. */
		error = read_ask(&link, &handle, cases[index].expected, 10U, &reply);
		check(error == 0 && reply.status == 0U && reply.error == 0 && reply.size == 0U && reply.end == 1, "the end");
		size = 1U;
		error = smb_client_read(link.client, &handle, 0x7fffffffffffffffULL, &size, &id);
		check(error == 0, "the last place is asked");
		error = link_run(&link, id, &reply);
		check(error == 0, "answered");

		error = close_ask(&link, &handle, &reply);
		check(error == 0 && reply.status == 0U, "close");
		session_end(&server, &link);
	}
}

/* A server that answers a read or a write wrongly. */
static void
test_faults(void)
{
	static const struct {
		const char *fault;
		int writing;
		size_t size;
		int error;
		size_t got;
	} cases[] = {
		{ "short-read", 0, 1000U, 0, 500U },
		{ "long-read", 0, 1000U, EPROTO, 0U },
		{ "long-write", 1, 1000U, EPROTO, 0U }
	};
	struct smb_client_options options;
	struct smb_client_reply reply;
	struct smb_handle handle;
	struct server server;
	struct link link;
	const char *server_options[3];
	const char *name;
	uint32_t tree;
	size_t index;
	int error;

	/* Each fault once, then the connection goes on. */
	options_default(&options);
	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		(void)snprintf(context, sizeof(context), "%s", cases[index].fault);
		server_options[0] = "--fault";
		server_options[1] = cases[index].fault;
		server_options[2] = NULL;
		name = scratch_name("fault");
		if (session_start(&server, &link, server_options, &options, &tree) != 0) {
			session_end(&server, &link);
			continue;
		}
		file_make(name, content, 4000U);
		error = create_ask(&link, tree, name, SMB_OPEN_READ | SMB_OPEN_WRITE, 0U, &reply);
		check(error == 0 && reply.status == 0U, "open");
		handle = reply.handle;
		if (cases[index].writing)
			error = write_ask(&link, &handle, 0U, content, cases[index].size, &reply);
		else
			error = read_ask(&link, &handle, 0U, cases[index].size, &reply);
		check(error == 0 && reply.status == 0U, "answered");
		check(reply.error == cases[index].error, "how the answer is judged");
		if (cases[index].error == 0)
			check(reply.size == cases[index].got && reply.end == 0, "what a short read gives");
		check(echo_ok(&link), "the connection goes on");
		error = close_ask(&link, &handle, &reply);
		check(error == 0 && reply.status == 0U, "close");
		session_end(&server, &link);
	}
}

/* A request answered after an interim answer, plain and encrypted. */
static void
test_pending(void)
{
	static const char *const commands[4] = { "pending@CREATE", "pending@READ", "pending@WRITE", "pending@CLOSE" };
	struct smb_client_options options;
	struct smb_client_reply reply;
	struct smb_handle handle;
	struct server server;
	struct link link;
	const char *server_options[4];
	const char *name;
	uint32_t tree;
	unsigned encrypted;
	unsigned index;
	size_t at;
	int error;

	/* Each command, without and with encryption. */
	options_default(&options);
	for (index = 0U; index < 4U; index++) {
		for (encrypted = 0U; encrypted < 2U; encrypted++) {
			(void)snprintf(context, sizeof(context), "%s %s", commands[index], encrypted != 0U ? "encrypted" : "plain");
			at = 0U;
			server_options[at++] = "--fault";
			server_options[at++] = commands[index];
			if (encrypted != 0U)
				server_options[at++] = "--encrypt-session";
			server_options[at] = NULL;
			name = scratch_name("late");
			if (session_start(&server, &link, server_options, &options, &tree) != 0) {
				session_end(&server, &link);
				continue;
			}
			file_make(name, content, 100U);
			error = create_ask(&link, tree, name, SMB_OPEN_READ | SMB_OPEN_WRITE, 0U, &reply);
			check(error == 0 && reply.status == 0U && reply.has_handle, "open");
			handle = reply.handle;
			check(handle.tree == tree, "the handle keeps its tree");
			error = write_ask(&link, &handle, 0U, content + 200, 50U, &reply);
			check(error == 0 && reply.status == 0U && reply.size == 50U, "write");
			error = read_ask(&link, &handle, 0U, 50U, &reply);
			check(error == 0 && reply.status == 0U && reply.size == 50U && memcmp(reply.data, content + 200, 50U) == 0,
			    "read");
			error = close_ask(&link, &handle, &reply);
			check(error == 0 && reply.status == 0U, "close");
			session_end(&server, &link);
			check(log_has(&server, "status=00000103"), "an interim answer was sent");
		}
	}
}

/* Every change of a file's facts. */
static void
test_set(void)
{
	static const struct {
		const char *name;
		unsigned set;
		unsigned requests;
	} cases[] = {
		{ "size", SMB_SET_SIZE, 1U },
		{ "modified", SMB_SET_MODIFIED, 1U },
		{ "accessed", SMB_SET_ACCESSED, 1U },
		{ "attributes", SMB_SET_ATTRIBUTES, 1U },
		{ "all", SMB_SET_SIZE | SMB_SET_ACCESSED | SMB_SET_MODIFIED | SMB_SET_ATTRIBUTES, 2U }
	};
	struct smb_client_options options;
	struct smb_client_reply reply;
	struct smb_change change;
	struct smb_handle handle;
	struct server server;
	struct link link;
	struct stat before;
	struct stat after;
	const char *name;
	char path[SHARE_ROOM];
	char line[256];
	uint32_t tree;
	size_t index;
	int error;

	/* Each change alone, then all of them at once. */
	options_default(&options);
	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		(void)snprintf(context, sizeof(context), "set %s", cases[index].name);
		name = scratch_name("set");
		if (session_start(&server, &link, NULL, &options, &tree) != 0) {
			session_end(&server, &link);
			continue;
		}
		file_make(name, content, 100U);
		(void)snprintf(path, sizeof(path), "%s/share/%s", directory, name);
		error = create_ask(&link, tree, name, SMB_OPEN_READ | SMB_OPEN_WRITE, 0U, &reply);
		check(error == 0 && reply.status == 0U, "open");
		handle = reply.handle;
		check(stat(path, &before) == 0, "stat before");

		memset(&change, 0, sizeof(change));
		change.set = cases[index].set;
		change.size = 40U;
		change.modified.tv_sec = STAMP_MODIFIED;
		change.accessed.tv_sec = STAMP_ACCESSED;
		change.attributes = SMB_ATTRIBUTE_READ_ONLY;
		error = set_ask(&link, &handle, &change, &reply);
		check(error == 0 && reply.status == 0U, "the change succeeds");
		check(stat(path, &after) == 0, "stat after");

		/* What was asked changed, and the times that were not did not. */
		if ((cases[index].set & SMB_SET_SIZE) != 0U)
			check(after.st_size == 40, "the new size");
		else
			check(after.st_size == 100, "the size is kept");
		if ((cases[index].set & SMB_SET_MODIFIED) != 0U)
			check(after.st_mtime == STAMP_MODIFIED, "the new write time");
		else if ((cases[index].set & SMB_SET_SIZE) == 0U)
			check(after.st_mtime == before.st_mtime, "the write time is kept");
		if ((cases[index].set & SMB_SET_ACCESSED) != 0U)
			check(after.st_atime == STAMP_ACCESSED, "the new access time");
		else
			check(after.st_atime == before.st_atime, "the access time is kept");
		if ((cases[index].set & SMB_SET_ATTRIBUTES) != 0U)
			check((after.st_mode & 0222) == 0, "read only now");
		else
			check((after.st_mode & 0222) != 0, "still writable");

		error = close_ask(&link, &handle, &reply);
		check(error == 0 && reply.status == 0U, "close");
		session_end(&server, &link);
		(void)chmod(path, 0700);

		/* One request for each class, the second one related to the first. */
		check(log_count(&server, "request 1 SET_INFO ") == cases[index].requests, "the number of SET_INFOs");
		if (cases[index].requests == 2U)
			check(log_last(&server, "request 1 SET_INFO ", line, sizeof(line)) && strstr(line, " related=1 ") != NULL,
			    "the second one is related");
	}

	/* A handle that only reads changes nothing, and the connection goes on. */
	(void)snprintf(context, sizeof(context), "set on a reading handle");
	name = scratch_name("readonly");
	if (session_start(&server, &link, NULL, &options, &tree) != 0) {
		session_end(&server, &link);
		return;
	}
	file_make(name, content, 100U);
	error = create_ask(&link, tree, name, SMB_OPEN_READ, 0U, &reply);
	check(error == 0 && reply.status == 0U, "open");
	handle = reply.handle;
	memset(&change, 0, sizeof(change));
	change.set = SMB_SET_SIZE | SMB_SET_ACCESSED | SMB_SET_MODIFIED | SMB_SET_ATTRIBUTES;
	change.size = 40U;
	change.attributes = SMB_ATTRIBUTE_NORMAL;
	error = set_ask(&link, &handle, &change, &reply);
	check(error == 0 && reply.status == STATUS_DENIED, "refused");
	check(echo_ok(&link), "the connection goes on");
	file_check(name, content, 100U, "nothing changed");
	error = close_ask(&link, &handle, &reply);
	check(error == 0 && reply.status == 0U, "close");
	session_end(&server, &link);
}

/* The transaction of a pipe, and a pipe's rest read afterwards. */
static void
test_transact(void)
{
	struct smb_client_options options;
	struct smb_client_reply reply;
	struct smb_handle pipe_handle;
	struct smb_handle handle;
	struct server server;
	struct link link;
	const char *name;
	uint32_t tree;
	uint32_t pipes;
	int error;

	/* A session with the share and IPC$. */
	(void)snprintf(context, sizeof(context), "transact");
	options_default(&options);
	name = scratch_name("plain");
	if (session_start(&server, &link, NULL, &options, &tree) != 0) {
		session_end(&server, &link);
		return;
	}
	file_make(name, content, 10U);
	error = tree_ask(&link, "IPC$", &reply);
	check(error == 0 && reply.status == 0U, "IPC$");
	pipes = reply.tree;
	error = create_ask(&link, pipes, "echo", SMB_OPEN_READ | SMB_OPEN_WRITE, 0U, &reply);
	check(error == 0 && reply.status == 0U && reply.has_handle, "the pipe is opened");
	pipe_handle = reply.handle;

	/* 100 bytes there and back. */
	error = transact_ask(&link, &pipe_handle, content, 100U, 4096U, &reply);
	check(error == 0 && reply.status == 0U && reply.more == 0, "answered");
	check(reply.size == 100U && memcmp(reply.data, content, 100U) == 0, "the same bytes");

	/* A small room gives the head, and the rest is read. */
	error = transact_ask(&link, &pipe_handle, content, 100U, 10U, &reply);
	check(error == 0 && reply.status == 0U && reply.more == 1, "the answer is cut");
	check(reply.size == 10U && memcmp(reply.data, content, 10U) == 0, "its head");
	error = read_ask(&link, &pipe_handle, 0U, 20U, &reply);
	check(error == 0 && reply.status == 0U && reply.more == 1 && reply.end == 0, "a part of the rest");
	check(reply.size == 20U && memcmp(reply.data, content + 10, 20U) == 0, "the next bytes");
	error = read_ask(&link, &pipe_handle, 0U, 4096U, &reply);
	check(error == 0 && reply.status == 0U && reply.more == 0, "the last part");
	check(reply.size == 70U && memcmp(reply.data, content + 30, 70U) == 0, "the last bytes");
	error = read_ask(&link, &pipe_handle, 0U, 10U, &reply);
	check(error == 0 && reply.status == 0U && reply.size == 0U && reply.end == 1, "nothing after it");
	error = close_ask(&link, &pipe_handle, &reply);
	check(error == 0 && reply.status == 0U, "close the pipe");

	/* A handle that is no pipe refuses the transaction. */
	error = create_ask(&link, tree, name, SMB_OPEN_READ | SMB_OPEN_WRITE, 0U, &reply);
	check(error == 0 && reply.status == 0U, "open a file");
	handle = reply.handle;
	error = transact_ask(&link, &handle, content, 10U, 10U, &reply);
	check(error == 0 && reply.status == STATUS_DEVICE_REQUEST, "no transaction on a file");
	error = close_ask(&link, &handle, &reply);
	check(error == 0 && reply.status == 0U, "close");

	/* Done. */
	session_end(&server, &link);
}

/* A request given up with CANCEL, sent before and after the interim answer. */
static void
test_cancel(void)
{
	static const struct {
		const char *name;
		const char *option;
		const char *value;
	} modes[] = {
		{ "plain", NULL, NULL },
		{ "cmac", "--signing", "cmac" },
		{ "gmac", "--signing", "gmac" },
		{ "encrypted", "--encrypt-session", NULL }
	};
	struct smb_client_options options;
	struct smb_client_reply reply;
	struct smb_handle handle;
	struct server server;
	struct link link;
	const char *server_options[6];
	const char *name;
	uint32_t tree;
	uint32_t id;
	size_t size;
	size_t mode;
	size_t at;
	unsigned late;
	int error;

	/* A read the server holds: cancel it at once, or after its interim answer. */
	options_default(&options);
	for (mode = 0U; mode < sizeof(modes) / sizeof(modes[0]); mode++) {
		for (late = 0U; late < 2U; late++) {
			(void)snprintf(context, sizeof(context), "cancel %s %s", modes[mode].name, late != 0U ? "late" : "early");
			at = 0U;
			server_options[at++] = "--fault";
			server_options[at++] = "stall@READ";
			if (modes[mode].option != NULL)
				server_options[at++] = modes[mode].option;
			if (modes[mode].value != NULL)
				server_options[at++] = modes[mode].value;
			server_options[at] = NULL;
			name = scratch_name("stall");
			if (session_start(&server, &link, server_options, &options, &tree) != 0) {
				session_end(&server, &link);
				continue;
			}
			file_make(name, content, 100U);
			error = create_ask(&link, tree, name, SMB_OPEN_READ, 0U, &reply);
			check(error == 0 && reply.status == 0U, "open");
			handle = reply.handle;
			size = 100U;
			error = smb_client_read(link.client, &handle, 0U, &size, &id);
			check(error == 0, "the read is queued");
			if (late != 0U)
				pump_async(&link, 1U);
			smb_client_cancel(link.client, id);
			smb_client_cancel(link.client, id);
			error = link_run(&link, id, &reply);
			check(error == 0 && reply.type == SMB_REPLY_READ && reply.status == STATUS_CANCELLED, "cancelled");
			smb_client_cancel(link.client, id);
			check(echo_ok(&link), "the connection goes on");
			error = close_ask(&link, &handle, &reply);
			check(error == 0 && reply.status == 0U, "close");
			session_end(&server, &link);
			check(log_count(&server, "request 1 CANCEL ") == 1U, "one CANCEL");
		}
	}

	/* A request answered at once is not stopped: the ordinary answer comes. */
	(void)snprintf(context, sizeof(context), "cancel too late");
	name = scratch_name("late");
	if (session_start(&server, &link, NULL, &options, &tree) != 0) {
		session_end(&server, &link);
		return;
	}
	file_make(name, content, 100U);
	error = create_ask(&link, tree, name, SMB_OPEN_READ, 0U, &reply);
	check(error == 0 && reply.status == 0U, "open");
	handle = reply.handle;
	size = 100U;
	error = smb_client_read(link.client, &handle, 0U, &size, &id);
	check(error == 0, "queued");
	smb_client_cancel(link.client, id);
	error = link_run(&link, id, &reply);
	check(error == 0 && reply.status == 0U && reply.size == 100U, "the ordinary answer");
	error = close_ask(&link, &handle, &reply);
	check(error == 0 && reply.status == 0U, "close");
	session_end(&server, &link);
}

/* A request nobody waits for any more; what it opened is closed. */
static void
test_abandon(void)
{
	static const char *const stall[] = { "--fault", "stall@CREATE", NULL };
	static const char *const late[] = { "--fault", "pending@CREATE", NULL };
	static const char *const one[] = { "--credits", "1", NULL };
	struct smb_client_options options;
	struct smb_client_reply reply;
	struct server server;
	struct link link;
	const char *name;
	uint32_t tree;
	uint32_t id;
	uint32_t tree_id;
	size_t size;
	unsigned after;
	int error;

	/* A CREATE the server holds, abandoned before and after its interim answer. */
	options_default(&options);
	for (after = 0U; after < 2U; after++) {
		(void)snprintf(context, sizeof(context), "abandon a held CREATE %s", after != 0U ? "late" : "early");
		name = scratch_name("held");
		if (session_start(&server, &link, stall, &options, &tree) != 0) {
			session_end(&server, &link);
			continue;
		}
		error = smb_client_create(link.client, tree, name, SMB_OPEN_WRITE | SMB_OPEN_NEW, 0U, &id);
		check(error == 0, "queued");
		if (after != 0U)
			pump_async(&link, 1U);
		smb_client_abandon(link.client, id);
		settle(&link);
		check(echo_ok(&link), "the connection goes on");
		session_end(&server, &link);
		check(log_count(&server, "open 1 ") == 0U, "nothing was opened");
	}

	/* A CREATE that succeeds although abandoned: the engine closes its handle. */
	(void)snprintf(context, sizeof(context), "abandon a CREATE that succeeds");
	name = scratch_name("gone");
	if (session_start(&server, &link, late, &options, &tree) == 0) {
		error = smb_client_create(link.client, tree, name, SMB_OPEN_WRITE | SMB_OPEN_NEW, 0U, &id);
		check(error == 0, "queued");
		smb_client_abandon(link.client, id);
		settle(&link);
		check(echo_ok(&link), "the connection goes on");
	}
	session_end(&server, &link);
	check(log_count(&server, "open 1 ") == 1U && log_count(&server, "close 1 ") == 1U, "opened once, closed once");

	/* The same with one credit. */
	(void)snprintf(context, sizeof(context), "abandon a CREATE with one credit");
	name = scratch_name("tight");
	if (session_start(&server, &link, one, &options, &tree) == 0) {
		error = smb_client_create(link.client, tree, name, SMB_OPEN_WRITE | SMB_OPEN_NEW, 0U, &id);
		check(error == 0, "queued");
		smb_client_abandon(link.client, id);
		settle(&link);
		check(echo_ok(&link), "the connection goes on");
	}
	session_end(&server, &link);
	check(log_count(&server, "open 1 ") == 1U && log_count(&server, "close 1 ") == 1U, "opened once, closed once");

	/* A read abandoned, and ids that mean nothing. */
	(void)snprintf(context, sizeof(context), "abandon and cancel nothing");
	name = scratch_name("nothing");
	if (session_start(&server, &link, NULL, &options, &tree) != 0) {
		session_end(&server, &link);
		return;
	}
	file_make(name, content, 100U);
	error = create_ask(&link, tree, name, SMB_OPEN_READ, 0U, &reply);
	check(error == 0 && reply.status == 0U, "open");
	size = 100U;
	error = smb_client_read(link.client, &reply.handle, 0U, &size, &id);
	check(error == 0, "a read is queued");
	smb_client_abandon(link.client, id);
	settle(&link);
	check(echo_ok(&link), "no answer came for it");
	error = close_ask(&link, &reply.handle, &reply);
	check(error == 0 && reply.status == 0U, "close");
	smb_client_cancel(link.client, id);
	smb_client_abandon(link.client, id);
	smb_client_cancel(link.client, 0U);
	smb_client_abandon(link.client, 0U);
	smb_client_cancel(link.client, 0x1234U);
	smb_client_abandon(link.client, 0x1234U);
	check(smb_client_output(link.client, &size) == NULL, "nothing is queued for them");
	check(echo_ok(&link), "the connection goes on");

	/* The id of a tree is not abandoned, and neither is that of a LOGOFF. */
	error = smb_client_tree(link.client, "data", &tree_id);
	check(error == 0, "a second tree");
	smb_client_abandon(link.client, tree_id);
	error = link_run(&link, tree_id, &reply);
	check(error == 0 && reply.type == SMB_REPLY_TREE && reply.status == 0U, "the tree is told");
	error = smb_client_logoff(link.client, &id);
	check(error == 0, "logoff");
	smb_client_abandon(link.client, id);
	error = link_run(&link, id, &reply);
	check(error == 0 && reply.type == SMB_REPLY_LOGOFF, "the logoff is told");
	session_end(&server, &link);
}

/* A handle whose CLOSE has to wait for a credit, and one whose tree is being left. */
static void
test_closing(void)
{
	static const char *const faults[] = { "--fault", "stall@READ", "--fault", "pending@CREATE:2", NULL };
	static const char *const late[] = { "--fault", "pending@CREATE", NULL };
	struct smb_client_options options;
	struct smb_client_reply reply;
	struct smb_handle handle;
	struct server server;
	struct link link;
	const char *name;
	char second[PATH_ROOM];
	uint32_t tree;
	uint32_t read_id;
	uint32_t create_id;
	uint32_t end_id;
	uint32_t credits;
	size_t size;
	int error;

	/* A read the server holds keeps the connection alive while the CREATE is answered with no credit left. */
	(void)snprintf(context, sizeof(context), "a CLOSE that waits");
	options_default(&options);
	(void)snprintf(second, sizeof(second), "%s", scratch_name("waiting-second"));
	name = scratch_name("waiting");
	if (session_start(&server, &link, faults, &options, &tree) != 0) {
		session_end(&server, &link);
		return;
	}
	file_make(name, content, 10U);
	error = create_ask(&link, tree, name, SMB_OPEN_READ, 0U, &reply);
	check(error == 0 && reply.status == 0U, "open");
	handle = reply.handle;
	size = 10U;
	error = smb_client_read(link.client, &handle, 0U, &size, &read_id);
	check(error == 0, "a read that is held");
	pump_async(&link, 1U);
	error = smb_client_create(link.client, tree, second, SMB_OPEN_WRITE | SMB_OPEN_NEW, 0U, &create_id);
	check(error == 0, "queued");
	smb_client_abandon(link.client, create_id);
	pump_async(&link, 2U);
	credits = link.client->credits;
	link.client->credits = 0U;
	pump_pending(&link, 1U);
	check(link.client->closing_count == 1U, "the CLOSE waits for a credit");
	link.client->credits = credits;
	check(echo_ok(&link), "another request");
	smb_client_cancel(link.client, read_id);
	error = link_run(&link, read_id, &reply);
	check(error == 0 && reply.status == STATUS_CANCELLED, "the read is cancelled");
	settle(&link);
	check(link.client->closing_count == 0U, "the list is empty");
	error = close_ask(&link, &handle, &reply);
	check(error == 0 && reply.status == 0U, "close");
	session_end(&server, &link);
	check(log_count(&server, "close 1 ") == 2U, "both handles were closed");

	/* A handle whose tree is being left is forgotten: the server closes it with the tree. */
	(void)snprintf(context, sizeof(context), "the tree goes first");
	name = scratch_name("leaving");
	if (session_start(&server, &link, late, &options, &tree) == 0) {
		error = smb_client_create(link.client, tree, name, SMB_OPEN_WRITE | SMB_OPEN_NEW, 0U, &create_id);
		check(error == 0, "queued");
		smb_client_abandon(link.client, create_id);
		error = smb_client_tree_end(link.client, tree, &end_id);
		check(error == 0, "leave the tree");
		error = link_run(&link, end_id, &reply);
		check(error == 0 && reply.status == 0U, "left");
		settle(&link);
		check(link.client->closing_count == 0U, "nothing waits");
	}
	session_end(&server, &link);
	check(log_count(&server, "close 1 ") == 0U, "no CLOSE was sent for a tree being left");
}

/* The judgement of answers a server does not give here, built by hand (MS-SMB2 2.2.14 to 2.2.40). */
static void
test_answers(void)
{
	struct smb_group group;
	struct smb_pending pending;
	uint8_t message[256];
	uint8_t data[40];
	struct smb_change change;
	uint32_t status;
	int error;

	(void)snprintf(context, sizeof(context), "answers");

	/* A WRITE: the count 0 and one beyond what was sent are refused, a smaller one is the number written. */
	memset(&group, 0, sizeof(group));
	memset(&pending, 0, sizeof(pending));
	pending.command = SMB_COMMAND_WRITE;
	pending.want = 100U;
	memset(message, 0, sizeof(message));
	smb_put16(message + 64, 17U);
	status = 0U;
	error = smb_file_answer(NULL, &group, &pending, message, 80U, &status);
	check(error == EPROTO, "a count of 0");
	smb_put32(message + 68, 101U);
	error = smb_file_answer(NULL, &group, &pending, message, 80U, &status);
	check(error == EPROTO, "a count beyond");
	smb_put32(message + 68, 40U);
	error = smb_file_answer(NULL, &group, &pending, message, 80U, &status);
	check(error == 0 && group.reply.size == 40U, "a smaller count");

	/* A READ: nothing is the end, a place outside the message is refused. */
	memset(&group, 0, sizeof(group));
	pending.command = SMB_COMMAND_READ;
	memset(message, 0, sizeof(message));
	smb_put16(message + 64, 17U);
	message[66] = 80U;
	status = 0U;
	error = smb_file_answer(NULL, &group, &pending, message, 81U, &status);
	check(error == 0 && group.reply.size == 0U && group.reply.end == 1, "no bytes is the end");
	smb_put32(message + 68, 10U);
	message[66] = 250U;
	error = smb_file_answer(NULL, &group, &pending, message, 90U, &status);
	check(error == EPROTO, "data outside the message");
	status = SMB_STATUS_END_OF_FILE;
	memset(&group, 0, sizeof(group));
	error = smb_file_answer(NULL, &group, &pending, message, 90U, &status);
	check(error == 0 && status == 0U && group.reply.end == 1, "END_OF_FILE is a success");

	/* A CREATE: a short body opens nothing; a good one gives the handle and the facts. */
	memset(&group, 0, sizeof(group));
	group.tree = 7U;
	pending.command = SMB_COMMAND_CREATE;
	memset(message, 0, sizeof(message));
	smb_put16(message + 64, 89U);
	status = 0U;
	error = smb_file_answer(NULL, &group, &pending, message, 100U, &status);
	check(error == EPROTO && group.opened == 0, "a short CREATE answer");
	smb_put64(message + 64 + 48, 4096U);
	smb_put32(message + 64 + 56, SMB_ATTRIBUTE_DIRECTORY);
	memset(message + 64 + 64, 0x5a, 16U);
	error = smb_file_answer(NULL, &group, &pending, message, 64U + 88U, &status);
	check(error == 0 && group.opened == 1 && group.handle.tree == 7U && group.handle.id[0] == 0x5a, "the handle");
	check(group.reply.info.size == 4096U && group.reply.info.kind == SMB_KIND_FOLDER, "the facts");

	/* A CLOSE: the facts only when its flag says they are there. */
	group.reply.type = SMB_REPLY_CLOSE;
	group.reply.info.have = 0U;
	pending.command = SMB_COMMAND_CLOSE;
	memset(message, 0, sizeof(message));
	smb_put16(message + 64, 60U);
	smb_put64(message + 64 + 48, 9U);
	error = smb_file_answer(NULL, &group, &pending, message, 64U + 60U, &status);
	check(error == 0 && group.opened == 0 && group.reply.info.have == 0U, "a CLOSE without facts");
	smb_put16(message + 66, 1U);
	error = smb_file_answer(NULL, &group, &pending, message, 64U + 60U, &status);
	check(error == 0 && group.reply.info.have != 0U && group.reply.info.size == 9U, "a CLOSE with facts");

	/* A FLUSH and a SET_INFO of the wrong form. */
	memset(message, 0, sizeof(message));
	smb_put16(message + 64, 3U);
	pending.command = SMB_COMMAND_FLUSH;
	check(smb_file_answer(NULL, &group, &pending, message, 68U, &status) == EPROTO, "a wrong FLUSH");
	pending.command = SMB_COMMAND_SET_INFO;
	check(smb_file_answer(NULL, &group, &pending, message, 68U, &status) == EPROTO, "a wrong SET_INFO");
	smb_put16(message + 64, 2U);
	check(smb_file_answer(NULL, &group, &pending, message, 66U, &status) == 0, "a SET_INFO");

	/* An IOCTL of another control. */
	pending.command = SMB_COMMAND_IOCTL;
	pending.want = 10U;
	memset(message, 0, sizeof(message));
	smb_put16(message + 64, 49U);
	smb_put32(message + 68, 0x00140204U);
	check(smb_file_answer(NULL, &group, &pending, message, 64U + 48U, &status) == EPROTO, "another control");

	/* The kind of a name, with and without the reparse tag. */
	check(smb_file_kind(SMB_ATTRIBUTE_ARCHIVE, 1, 0U) == SMB_KIND_FILE, "a file");
	check(smb_file_kind(SMB_ATTRIBUTE_DIRECTORY, 0, 0U) == SMB_KIND_FOLDER, "a folder");
	check(smb_file_kind(SMB_ATTRIBUTE_REPARSE, 1, 0xa000000cU) == SMB_KIND_OTHER, "a symbolic link");
	check(smb_file_kind(SMB_ATTRIBUTE_REPARSE, 1, 0x80000014U) == SMB_KIND_OTHER, "an NFS special file");
	check(smb_file_kind(SMB_ATTRIBUTE_REPARSE, 1, 0x80000013U) == SMB_KIND_FILE, "a deduplicated file");
	check(smb_file_kind(SMB_ATTRIBUTE_REPARSE, 0, 0xa000000cU) == SMB_KIND_FILE, "without the tag");
	check(smb_file_kind(SMB_ATTRIBUTE_REPARSE | SMB_ATTRIBUTE_DIRECTORY, 1, 0x9000001aU) == SMB_KIND_FOLDER,
	    "a folder a cloud keeps");

	/* FileBasicInformation: what is not set is 0, and only the known attributes go. */
	memset(&change, 0, sizeof(change));
	change.set = SMB_SET_ATTRIBUTES;
	change.attributes = SMB_ATTRIBUTE_HIDDEN | SMB_ATTRIBUTE_REPARSE;
	change.modified.tv_sec = 1;
	memset(data, 0xff, sizeof(data));
	smb_file_basic(data, &change);
	check(smb_get64(data) == 0U && smb_get64(data + 8) == 0U && smb_get64(data + 16) == 0U && smb_get64(data + 24) == 0U,
	    "no time is set");
	check(smb_get32(data + 32) == SMB_ATTRIBUTE_HIDDEN && smb_get32(data + 36) == 0U, "the attributes");
	change.set = SMB_SET_MODIFIED;
	smb_file_basic(data, &change);
	check(smb_get64(data + 16) == 116444736010000000ULL && smb_get32(data + 32) == 0U, "the write time");
}
