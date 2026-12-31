/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * An SFTP server that misbehaves, for the tests of scp and sftp: it
 * speaks on standard input and output and serves a tree it makes up.
 * The first argument names the way it misbehaves; the second is the
 * absolute path a hostile name points at.
 *
 * In the made-up tree a name starting with "f" or "n" is a file, one
 * starting with "d" or "v" a directory, "loop" a symbolic link to a
 * directory, and "dup" a directory.  A file holds "hello\n".
 *
 * Three ways are only slow: "slow-list" never ends a listing and takes its
 * time over each answer, "slow-change" takes its time over each REMOVE and
 * SETSTAT, and "stall" answers the first READ after BAD_STALL_SECONDS.
 */

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "ssh-sftp.h"

/* The handles given out at once. */
#define BAD_HANDLES		64U

/* The names of one READDIR answer of the endless listing. */
#define BAD_ENDLESS_NAMES	1000U

/* How long the slow ways take over one answer, in microseconds, and the stall in seconds. */
#define BAD_SLOW_US		50000U
#define BAD_STALL_SECONDS	4U

/* The names of a directory in the slow-change way. */
#define BAD_CHANGE_NAMES	200U

/* One open file or directory: its path, and whether it has been listed. */
struct bad_handle {
	int used;
	int directory;
	int listed;
	char path[SSH_SFTP_PATH_MAX + 1U];
};

/* The handles, for the life of the program. */
static struct bad_handle bad_handles[BAD_HANDLES];

/* The way of misbehaving, and the path hostile names point at. */
static const char *bad_scenario;
static const char *bad_outside;

/* The next name of the endless listing. */
static unsigned long bad_next_name;

static int bad_is(const char *scenario);
static void bad_answer(const struct ssh_sftp_request *request, struct ssh_buf *out);
static const char *bad_last(const char *path);
static int bad_kind(const char *path, int follow);
static void bad_attrs(const char *path, int follow, struct ssh_sftp_attrs *attrs);
static void bad_put_entry(struct ssh_buf *out, const char *name, size_t size, int kind);
static void bad_list(uint32_t id, struct bad_handle *handle, struct ssh_buf *out);
static void bad_read(const struct ssh_sftp_request *request, struct ssh_buf *out);
static void bad_flush(struct ssh_buf *out);

/*
 * Reads requests and answers them until the input ends.
 */
int
main(
	int argc,
	char **argv)
{
	struct ssh_buf input;
	struct ssh_buf packet;
	struct ssh_buf out;
	struct ssh_sftp_request request;
	uint8_t bytes[65536];
	ssize_t got;
	int error;

	/* Takes the scenario and the outside path. */
	bad_scenario = argc > 1 ? argv[1] : "plain";
	bad_outside = argc > 2 ? argv[2] : "/nonexistent/outside";
	(void)signal(SIGPIPE, SIG_IGN);
	ssh_buf_init(&input, 2U * SSH_SFTP_PACKET_MAX + sizeof(bytes), 0);
	ssh_buf_init(&packet, SSH_SFTP_PACKET_MAX, 0);
	ssh_buf_init(&out, 4U * SSH_SFTP_PACKET_MAX, 0);

	/* Serves one packet after another. */
	for (;;) {
		ssh_buf_reset(&packet);
		error = ssh_sftp_next_packet(&input, &packet);
		if (error == EAGAIN) {
			got = read(STDIN_FILENO, bytes, sizeof(bytes));
			if (got <= 0)
				return 0;
			ssh_buf_put_bytes(&input, bytes, (size_t)got);
			continue;
		}

		/* A broken stream ends the server. */
		if (error != 0)
			return 1;
		memset(&request, 0, sizeof(request));
		(void)ssh_sftp_parse_request(packet.data, packet.size, &request);
		bad_answer(&request, &out);
		bad_flush(&out);
	}
}

/* Reports whether the scenario is this one. */
static int
bad_is(
	const char *scenario)
{
	return strcmp(bad_scenario, scenario) == 0;
}

/* Answers one request. */
static void
bad_answer(
	const struct ssh_sftp_request *request,
	struct ssh_buf *out)
{
	struct ssh_sftp_attrs attrs;
	struct bad_handle *handle;
	const char *name;
	char path[SSH_SFTP_PATH_MAX + 1U];
	uint8_t number[4];
	size_t start;
	unsigned index;

	/* The path or the handle named. */
	path[0] = '\0';
	if (request->path != NULL) {
		memcpy(path, request->path, request->path_size);
		path[request->path_size] = '\0';
	}

	/* The handle's slot. */
	handle = NULL;
	if (request->handle != NULL && request->handle_size == 4U) {
		index = request->handle[3];
		if (index < BAD_HANDLES && bad_handles[index].used)
			handle = &bad_handles[index];
	}

	/* Answers by the type of the request. */
	switch (request->type) {
	case SSH_FXP_INIT:
		ssh_sftp_put_version(out);
		break;
	case SSH_FXP_LSTAT:
	case SSH_FXP_STAT:
		/* A pattern is not a name here. */
		if (strpbrk(path, "*?[") != NULL) {
			ssh_sftp_put_status(request->id, SSH_FX_NO_SUCH_FILE, "No such file", out);
			break;
		}

		/* The made-up attributes. */
		bad_attrs(path, request->type == SSH_FXP_STAT, &attrs);
		ssh_sftp_put_attrs(request->id, &attrs, out);
		break;
	case SSH_FXP_FSTAT:
		bad_attrs(handle != NULL ? handle->path : "f", 1, &attrs);
		ssh_sftp_put_attrs(request->id, &attrs, out);
		break;
	case SSH_FXP_OPEN:
	case SSH_FXP_OPENDIR:
		if (bad_is("esc-names") && strcmp(bad_last(path), "fbad") == 0) {
			ssh_sftp_put_status(request->id, SSH_FX_FAILURE, "no\033]0;title\007 way\n", out);
			break;
		}

		for (index = 0; index < BAD_HANDLES && bad_handles[index].used; index++)
			continue;
		if (index == BAD_HANDLES) {
			ssh_sftp_put_status(request->id, SSH_FX_FAILURE, "full", out);
			break;
		}

		/* Keeps the path under the slot's number. */
		bad_handles[index].used = 1;
		bad_handles[index].listed = 0;
		bad_handles[index].directory = request->type == SSH_FXP_OPENDIR;
		strcpy(bad_handles[index].path, path);
		number[0] = 0;
		number[1] = 0;
		number[2] = 0;
		number[3] = (uint8_t)index;
		ssh_sftp_put_handle(request->id, number, sizeof(number), out);
		break;
	case SSH_FXP_CLOSE:
		if (handle != NULL)
			handle->used = 0;
		ssh_sftp_put_status(request->id, SSH_FX_OK, "OK", out);
		break;
	case SSH_FXP_READDIR:
		if (handle != NULL)
			bad_list(request->id, handle, out);
		else
			ssh_sftp_put_status(request->id, SSH_FX_FAILURE, "bad handle", out);
		break;
	case SSH_FXP_READ:
		bad_read(request, out);
		break;
	case SSH_FXP_WRITE:
		if (bad_is("write-fail") && request->offset >= 65536U)
			ssh_sftp_put_status(request->id, SSH_FX_FAILURE, "disk\033[2J full", out);
		else
			ssh_sftp_put_status(request->id, SSH_FX_OK, "OK", out);
		break;
	case SSH_FXP_REALPATH:
		name = "/home/vhome";
		if (bad_is("realpath-dots"))
			name = "/home/..";
		if (bad_is("realpath-dash"))
			name = "-home";
		start = out->size;
		ssh_buf_put_u32(out, 0U);
		ssh_buf_put_u8(out, SSH_FXP_NAME);
		ssh_buf_put_u32(out, request->id);
		ssh_buf_put_u32(out, 1U);
		bad_put_entry(out, name, strlen(name), 2);
		(void)ssh_sftp_end_packet(out, start);
		break;
	default:
		if (bad_is("slow-change"))
			(void)usleep(BAD_SLOW_US);
		ssh_sftp_put_status(request->id, SSH_FX_OK, "OK", out);
		break;
	}
}

/* Returns the last name of a path. */
static const char *
bad_last(
	const char *path)
{
	const char *slash;

	slash = strrchr(path, '/');
	return slash == NULL ? path : slash + 1;
}

/* Returns 1 for a file, 2 for a directory, 3 for a link. */
static int
bad_kind(
	const char *path,
	int follow)
{
	const char *name;

	name = bad_last(path);
	if (strcmp(name, "loop") == 0)
		return follow ? 2 : 3;
	if (name[0] == 'd' || name[0] == 'v' || name[0] == '.' || name[0] == '\0')
		return 2;
	return 1;
}

/* Makes up the attributes of a path. */
static void
bad_attrs(
	const char *path,
	int follow,
	struct ssh_sftp_attrs *attrs)
{
	int kind;

	memset(attrs, 0, sizeof(*attrs));
	attrs->flags = SSH_FILEXFER_ATTR_SIZE | SSH_FILEXFER_ATTR_PERMISSIONS | SSH_FILEXFER_ATTR_ACMODTIME;
	attrs->atime = 1000000000U;
	attrs->mtime = 1000000000U;
	kind = bad_kind(path, follow);
	if (kind == 2) {
		attrs->permissions = 040755U;
		if (bad_is("setuid"))
			attrs->permissions = 043755U;
	} else if (kind == 3) {
		attrs->permissions = 0120777U;
	} else {
		attrs->permissions = 0100644U;
		attrs->size = 6U;
		if (bad_is("setuid"))
			attrs->permissions = 0106755U;
		if (bad_is("huge"))
			attrs->size = (uint64_t)1 << 63;
		if (bad_is("mid-die") || bad_is("hang"))
			attrs->size = 1048576U;
		if (bad_is("stall"))
			attrs->size = 8388608U;
		if (bad_is("short-data"))
			attrs->size = 5000U;
	}
}

/* Appends one name of size bytes and its attributes to a NAME packet. */
static void
bad_put_entry(
	struct ssh_buf *out,
	const char *name,
	size_t size,
	int kind)
{
	struct ssh_sftp_attrs attrs;

	bad_attrs(kind == 2 ? "d" : (kind == 3 ? "loop" : "f"), 0, &attrs);
	ssh_buf_put_string(out, (const uint8_t *)name, size);
	ssh_buf_put_string(out, (const uint8_t *)name, size);
	ssh_buf_put_u32(out, attrs.flags);
	ssh_buf_put_u64(out, attrs.size);
	ssh_buf_put_u32(out, attrs.permissions);
	ssh_buf_put_u32(out, attrs.atime);
	ssh_buf_put_u32(out, attrs.mtime);
}

/* Answers one READDIR. */
static void
bad_list(
	uint32_t id,
	struct bad_handle *handle,
	struct ssh_buf *out)
{
	static const char esc_name[] = "f\033[31m\n\302\233x";
	char name[512];
	size_t start;
	unsigned long count;
	unsigned long index;
	size_t outside_size;

	/* The endless listing never says EOF. */
	if (handle->listed && !bad_is("endless") && !bad_is("slow-list")) {
		ssh_sftp_put_status(id, SSH_FX_EOF, "EOF", out);
		return;
	}

	handle->listed = 1;
	start = out->size;
	ssh_buf_put_u32(out, 0U);
	ssh_buf_put_u8(out, SSH_FXP_NAME);
	ssh_buf_put_u32(out, id);
	outside_size = strlen(bad_outside);
	if (bad_is("endless")) {
		ssh_buf_put_u32(out, BAD_ENDLESS_NAMES);
		for (index = 0; index < BAD_ENDLESS_NAMES; index++) {
			count = (unsigned long)sprintf(name, "n%07lu", bad_next_name++);
			bad_put_entry(out, name, count, 1);
		}
	} else if (bad_is("slow-list")) {
		(void)usleep(BAD_SLOW_US);
		ssh_buf_put_u32(out, 1U);
		count = (unsigned long)sprintf(name, "n%07lu", bad_next_name++);
		bad_put_entry(out, name, count, 1);
	} else if (bad_is("slow-change")) {
		ssh_buf_put_u32(out, BAD_CHANGE_NAMES);
		for (index = 0; index < BAD_CHANGE_NAMES; index++) {
			count = (unsigned long)sprintf(name, "f%03lu", index);
			bad_put_entry(out, name, count, 1);
		}
	} else if (bad_is("dotdot")) {
		ssh_buf_put_u32(out, 4U);
		bad_put_entry(out, ".", 1U, 2);
		bad_put_entry(out, "..", 2U, 2);
		bad_put_entry(out, "../escape", 9U, 1);
		bad_put_entry(out, "fgood", 5U, 1);
	} else if (bad_is("absolute")) {
		ssh_buf_put_u32(out, 2U);
		bad_put_entry(out, bad_outside, outside_size, 1);
		bad_put_entry(out, "fgood", 5U, 1);
	} else if (bad_is("slash")) {
		ssh_buf_put_u32(out, 2U);
		bad_put_entry(out, "a/b", 3U, 1);
		bad_put_entry(out, "fgood", 5U, 1);
	} else if (bad_is("empty")) {
		ssh_buf_put_u32(out, 2U);
		bad_put_entry(out, "", 0U, 1);
		bad_put_entry(out, "fgood", 5U, 1);
	} else if (bad_is("nul")) {
		ssh_buf_put_u32(out, 1U);
		bad_put_entry(out, "f\0../x", 6U, 1);
	} else if (bad_is("thrice")) {
		if (strcmp(bad_last(handle->path), "dup") == 0) {
			ssh_buf_put_u32(out, 1U);
			bad_put_entry(out, "finner", 6U, 1);
		} else {
			ssh_buf_put_u32(out, 3U);
			bad_put_entry(out, "dup", 3U, 1);
			bad_put_entry(out, "dup", 3U, 2);
			bad_put_entry(out, "dup", 3U, 3);
		}
	} else if (bad_is("loop")) {
		ssh_buf_put_u32(out, 2U);
		bad_put_entry(out, "f1", 2U, 1);
		bad_put_entry(out, "loop", 4U, 3);
	} else if (bad_is("deep")) {
		ssh_buf_put_u32(out, 1U);
		bad_put_entry(out, "d", 1U, 2);
	} else if (bad_is("esc-names")) {
		ssh_buf_put_u32(out, 2U);
		bad_put_entry(out, esc_name, strlen(esc_name), 1);
		bad_put_entry(out, "fbad", 4U, 0);
	} else if (bad_is("setuid")) {
		if (strcmp(bad_last(handle->path), "dsgid") == 0) {
			ssh_buf_put_u32(out, 0U);
		} else {
			ssh_buf_put_u32(out, 2U);
			bad_put_entry(out, "fsuid", 5U, 1);
			bad_put_entry(out, "dsgid", 5U, 2);
		}
	} else if (bad_is("unasked")) {
		ssh_buf_put_u32(out, 3U);
		bad_put_entry(out, "zzz", 3U, 1);
		bad_put_entry(out, "../fx", 5U, 1);
		bad_put_entry(out, "fa", 2U, 1);
	} else {
		ssh_buf_put_u32(out, 1U);
		bad_put_entry(out, "f1", 2U, 1);
	}

	(void)ssh_sftp_end_packet(out, start);
}

/* Answers one READ. */
static void
bad_read(
	const struct ssh_sftp_request *request,
	struct ssh_buf *out)
{
	static uint8_t data[SSH_SFTP_READ_MAX + 16U];
	static unsigned reads;
	size_t length;
	size_t size;
	size_t index;
	uint8_t byte;

	reads++;
	if (bad_is("hang"))
		return;
	if (bad_is("stall") && reads == 1U)
		(void)sleep(BAD_STALL_SECONDS);
	if (bad_is("zero-data")) {
		ssh_sftp_put_data(request->id, data, 0U, out);
		return;
	}

	/* One byte more than asked for. */
	if (bad_is("long-data")) {
		ssh_sftp_put_data(request->id, data, (size_t)request->length + 1U, out);
		return;
	}

	/* Half a packet, then the end. */
	if (bad_is("truncated")) {
		ssh_buf_put_u32(out, 1000U);
		ssh_buf_put_u8(out, SSH_FXP_DATA);
		bad_flush(out);
		exit(0);
	}

	/* A first piece, then the server is gone. */
	if (bad_is("mid-die")) {
		if (reads > 1U)
			exit(0);
		memset(data, 'm', sizeof(data));
		ssh_sftp_put_data(request->id, data, request->length, out);
		return;
	}

	/* At most 1000 bytes of 5000 at a time. */
	if (bad_is("short-data")) {
		if (request->offset >= 5000U) {
			ssh_sftp_put_status(request->id, SSH_FX_EOF, "EOF", out);
			return;
		}

		length = 5000U - (size_t)request->offset;
		if (length > 1000U)
			length = 1000U;
		if (length > request->length)
			length = request->length;
		for (index = 0; index < length; index++) {
			byte = (uint8_t)((request->offset + index) % 251U);
			data[index] = byte;
		}

		ssh_sftp_put_data(request->id, data, length, out);
		return;
	}

	/* "hello\n". */
	if (request->offset >= 6U) {
		ssh_sftp_put_status(request->id, SSH_FX_EOF, "EOF", out);
		return;
	}

	size = 6U - (size_t)request->offset;
	if (size > request->length)
		size = request->length;
	ssh_sftp_put_data(request->id, (const uint8_t *)"hello\n" + request->offset, size, out);
}

/* Writes everything queued. */
static void
bad_flush(
	struct ssh_buf *out)
{
	size_t done;
	ssize_t sent;

	done = 0;
	while (done < out->size) {
		sent = write(STDOUT_FILENO, out->data + done, out->size - done);
		if (sent <= 0)
			exit(0);
		done += (size_t)sent;
	}

	ssh_buf_reset(out);
}
