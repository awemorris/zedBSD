/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the SMB client against a Samba of our own
 * (tests/smb-samba-server.sh): what a real server does with each request,
 * checked on the disk of the share.  tests/smb-samba-host-test.sh starts a
 * Samba for each configuration and calls one group of checks:
 *
 *   smb-samba-host-test PORT PASSWORD_FILE RUN GROUP [WORD...]
 *
 * A group prints one "smb-samba: NAME: ok" or "FAIL" line per row and ends
 * with "smb-samba-test: N checks, M failures".  RUN/share is the share
 * "files"; a row works in a folder of its own there.
 */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "tests/smb-client-link.h"

/* What a helper returns when the connection ended or nothing was queued. */
#define DEAD			0xffffffffU

/* The statuses the rows expect (MS-ERREF). */
#define STATUS_DELETE_PENDING		0xc0000056U
#define STATUS_ACCESS_DENIED		0xc0000022U
#define STATUS_OBJECT_NAME_NOT_FOUND	0xc0000034U
#define STATUS_OBJECT_NAME_COLLISION	0xc0000035U
#define STATUS_OBJECT_PATH_NOT_FOUND	0xc000003aU
#define STATUS_SHARING_VIOLATION	0xc0000043U
#define STATUS_DISK_FULL		0xc000007fU
#define STATUS_FILE_IS_A_DIRECTORY	0xc00000baU
#define STATUS_BAD_NETWORK_NAME		0xc00000ccU
#define STATUS_DIRECTORY_NOT_EMPTY	0xc0000101U
#define STATUS_NOT_A_DIRECTORY		0xc0000103U
#define STATUS_CANNOT_DELETE		0xc0000121U
#define STATUS_CANCELLED		0xc0000120U
#define STATUS_LOGON_FAILURE		0xc000006dU

/* The reparse tag of a symbolic link. */
#define TAG_SYMLINK		0xa000000cU

/* The most bytes of a path, and the chunk of the socket loop. */
#define NAME_ROOM		1024U

/* The size of one full write and read. */
#define BLOCK			(1024U * 1024U)

/* One connection with its tree. */
struct conn {
	struct link link;
	uint32_t tree;
	int open;
	int error;
};

/* The entries of a listing. */
struct names {
	char (*name)[256];
	struct smb_info *info;
	size_t count;
	size_t room;
	size_t skipped;
};

/* The port, the password, the run directory and the account. */
static struct server samba;
static char password[64];
static const char *run_directory;
static char user[256];

/* The folder of the group in the share. */
static char folder[64];

/* The row that runs and the failures before it. */
static unsigned long row_failures;

static void row(const char *format, ...) __attribute__((format(printf, 1, 2)));
static void row_end(void);
static void check_status(uint32_t got, uint32_t want, const char *what);
static void info_line(const char *format, ...) __attribute__((format(printf, 1, 2)));

static const char *in_share(const char *name);
static const char *disk(const char *name);
static void disk_mkdir(const char *name);
static void disk_write(const char *name, const void *data, size_t size);
static void disk_symlink(const char *name, const char *target);
static void disk_chmod(const char *name, mode_t mode);
static long long disk_size(const char *name);
static int disk_exists(const char *name);
static uint64_t disk_inode(const char *name);
static int disk_holds(const char *name, const void *data, size_t size);
static int disk_holds_text(const char *name, const char *text);
static unsigned disk_entries(const char *name);
static void group_folder(const char *group);
static void pattern_fill(uint8_t *bytes, size_t size);

static void options_account(struct smb_client_options *options);
static int session_try(struct conn *conn, const struct smb_client_options *options);
static void session_open(struct conn *conn, unsigned flags, const char *share);
static uint32_t tree_open(struct conn *conn, const char *share);
static void session_close(struct conn *conn);
static enum smb_failure_reason reason_of(struct conn *conn, uint32_t *status);
static uint32_t answer(struct conn *conn, int queued, uint32_t id, enum smb_reply_type type, struct smb_client_reply *reply);
static int pump(struct conn *conn, uint32_t id, unsigned milliseconds, struct smb_client_reply *reply);

static uint32_t op_create(struct conn *conn, const char *path, unsigned flags, struct smb_handle *handle, struct smb_info *info);
static uint32_t op_close(struct conn *conn, const struct smb_handle *handle, struct smb_info *info);
static uint32_t op_write(struct conn *conn, const struct smb_handle *handle, uint64_t offset, const uint8_t *data, size_t size, size_t *done);
static uint32_t op_read(struct conn *conn, const struct smb_handle *handle, uint8_t *data, size_t room, size_t *got);
static uint32_t op_flush(struct conn *conn, const struct smb_handle *handle);
static uint32_t op_set(struct conn *conn, const struct smb_handle *handle, const struct smb_change *change);
static uint32_t op_set_path(struct conn *conn, const char *path, const struct smb_change *change);
static uint32_t op_look(struct conn *conn, const char *path, struct smb_info *info);
static uint32_t op_remove(struct conn *conn, const char *path, int is_folder);
static uint32_t op_rename(struct conn *conn, const char *from, const char *to, int replace);
static uint32_t op_space(struct conn *conn, struct smb_space *space);
static uint32_t op_echo(struct conn *conn);
static uint32_t op_list(struct conn *conn, const char *path, struct names *names);
static uint32_t op_put(struct conn *conn, const char *path, const uint8_t *data, size_t size);
static int names_find(const struct names *names, const char *name);
static void names_free(struct names *names);
static int round_trip(struct conn *conn, const char *path, size_t size);

static void time_is(const struct timespec *got, const struct timespec *want, const char *what);
static void change_times(struct smb_change *change, time_t seconds);

static void group_login(const char *which);
static void group_dialect(const char *how, const char *dialect);
static void group_cipher(const char *cipher_name, unsigned cipher, const char *signing_name, unsigned signing);
static void group_required(const char *where);
static void group_noencrypt(void);
static void group_read(void);
static void read_facts(struct conn *conn);
static void read_listings(struct conn *conn);
static void read_names(struct conn *conn);
static void read_odd(struct conn *conn);
static void read_case(struct conn *conn);
static void group_credits(unsigned credits, const char *how);
static void group_write(void);
static void group_remove(void);
static void remove_held(struct conn *conn, struct conn *other);
static void remove_links(struct conn *conn);
static void group_veto(void);
static void group_rename(void);
static void group_atomic(void);
static void atomic_round(unsigned hold);
static void atomic_reader(int stop, int out, unsigned hold);
static void group_share(void);
static void group_oplock(const char *label, unsigned flags);
static void group_cut(const char *script, const char *globals, const char *shares);
static void cut_writes(void);
static void cut_requests(void);
static void cut_silent(void);
static void cut_restart(const char *script, const char *globals, const char *shares);
static void group_full(void);
static void group_strict(void);

/* The peer (tests/smb-samba-peer.py): a child, its two pipes. */
struct peer {
	pid_t pid;
	FILE *input;
	FILE *output;
};

static void peer_start(struct peer *peer);
static void peer_ask(struct peer *peer, const char *command, const char *want);
static void peer_stop(struct peer *peer);

int
main(
	int argc,
	char **argv)
{
	struct passwd *account;
	const char *group;
	FILE *file;
	size_t got;

	/* The port, the password file, the run directory and the group. */
	if (argc < 5) {
		fprintf(stderr, "usage: smb-samba-host-test PORT PASSWORD_FILE RUN GROUP [WORD...]\n");
		return 2;
	}
	(void)signal(SIGPIPE, SIG_IGN);
	(void)setvbuf(stdout, NULL, _IOLBF, 0U);
	samba.port = atoi(argv[1]);
	run_directory = argv[3];
	group = argv[4];

	/* The password, never shown. */
	file = fopen(argv[2], "r");
	if (file == NULL) {
		perror("password");
		return 2;
	}
	got = fread(password, 1U, sizeof(password) - 1U, file);
	password[got] = '\0';
	(void)fclose(file);

	/* The account is the one that runs the test. */
	account = getpwuid(getuid());
	if (account == NULL)
		return 2;
	(void)snprintf(user, sizeof(user), "%s", account->pw_name);

	/* The group. */
	if (strcmp(group, "login") == 0 && argc == 6)
		group_login(argv[5]);
	else if (strcmp(group, "dialect") == 0 && argc == 7)
		group_dialect(argv[5], argv[6]);
	else if (strcmp(group, "cipher") == 0 && argc == 9)
		group_cipher(argv[5], (unsigned)atoi(argv[6]), argv[7], (unsigned)atoi(argv[8]));
	else if (strcmp(group, "required") == 0 && argc == 6)
		group_required(argv[5]);
	else if (strcmp(group, "noencrypt") == 0)
		group_noencrypt();
	else if (strcmp(group, "read") == 0)
		group_read();
	else if (strcmp(group, "credits") == 0 && argc == 7)
		group_credits((unsigned)atoi(argv[5]), argv[6]);
	else if (strcmp(group, "write") == 0)
		group_write();
	else if (strcmp(group, "remove") == 0)
		group_remove();
	else if (strcmp(group, "veto") == 0)
		group_veto();
	else if (strcmp(group, "rename") == 0)
		group_rename();
	else if (strcmp(group, "atomic") == 0)
		group_atomic();
	else if (strcmp(group, "share") == 0)
		group_share();
	else if (strcmp(group, "oplock") == 0 && argc == 7)
		group_oplock(argv[5], (unsigned)atoi(argv[6]));
	else if (strcmp(group, "cut") == 0 && argc == 8)
		group_cut(argv[5], argv[6], argv[7]);
	else if (strcmp(group, "full") == 0)
		group_full();
	else if (strcmp(group, "strict") == 0)
		group_strict();
	else {
		fprintf(stderr, "unknown group %s\n", group);
		return 2;
	}

	/* The count for the script. */
	printf("smb-samba-test: %lu checks, %lu failures\n", checks, failures);

	/* Succeeded when none failed. */
	return failures == 0UL ? 0 : 1;
}

/* Starts a row of the table: its name is the context of its checks. */
static void
row(
	const char *format,
	...)
{
	va_list arguments;

	/* The name. */
	va_start(arguments, format);
	(void)vsnprintf(context, sizeof(context), format, arguments);
	va_end(arguments);
	row_failures = failures;
}

/* Says how the row went. */
static void
row_end(
	void)
{
	/* One line per row. */
	printf("smb-samba: %s: %s\n", context, failures == row_failures ? "ok" : "FAIL");
}

/* Checks a status, and shows both when they differ. */
static void
check_status(
	uint32_t got,
	uint32_t want,
	const char *what)
{
	char text[256];
	const char *name;

	/* Equal statuses pass. */
	if (got == want) {
		check(1, what);
		return;
	}

	/* A different one is shown with its name. */
	name = smb_status_name(got);
	(void)snprintf(text, sizeof(text), "%s: got %08x (%s), want %08x", what, got, name != NULL ? name : "?", want);
	check(0, text);
}

/* A fact observed that the row records. */
static void
info_line(
	const char *format,
	...)
{
	va_list arguments;

	/* Under the name of the row. */
	printf("smb-samba:   [%s] ", context);
	va_start(arguments, format);
	(void)vprintf(format, arguments);
	va_end(arguments);
	printf("\n");
}

/* A path on the wire inside the folder of the group. */
static const char *
in_share(
	const char *name)
{
	static char paths[4][NAME_ROOM];
	static unsigned turn;
	char *path;

	/* A few can be held at once. */
	path = paths[turn++ % 4U];
	(void)snprintf(path, NAME_ROOM, "%s/%s", folder, name);

	/* Succeeded. */
	return path;
}

/* The same path on the disk. */
static const char *
disk(
	const char *name)
{
	static char paths[4][NAME_ROOM];
	static unsigned turn;
	char *path;

	/* A few can be held at once. */
	path = paths[turn++ % 4U];
	(void)snprintf(path, NAME_ROOM, "%s/share/%s/%s", run_directory, folder, name);

	/* Succeeded. */
	return path;
}

/* Makes a folder on the disk. */
static void
disk_mkdir(
	const char *name)
{
	int result;

	/* It may be there. */
	result = mkdir(disk(name), 0755);
	check(result == 0 || errno == EEXIST, "mkdir on the disk");
}

/* Writes a whole file on the disk. */
static void
disk_write(
	const char *name,
	const void *data,
	size_t size)
{
	ssize_t done;
	int fd;

	/* Made or emptied. */
	fd = open(disk(name), O_WRONLY | O_CREAT | O_TRUNC, 0644);
	check(fd >= 0, "open on the disk");
	if (fd < 0)
		return;
	done = write(fd, data, size);
	check(done == (ssize_t)size, "write on the disk");
	(void)close(fd);
}

/* Makes a symbolic link on the disk. */
static void
disk_symlink(
	const char *name,
	const char *target)
{
	int result;

	/* One link. */
	result = symlink(target, disk(name));
	check(result == 0, "symlink on the disk");
}

/* Changes the mode of a path on the disk. */
static void
disk_chmod(
	const char *name,
	mode_t mode)
{
	int result;

	/* One mode. */
	result = chmod(disk(name), mode);
	check(result == 0, "chmod on the disk");
}

/* The size of a file on the disk, -1 when it is not there. */
static long long
disk_size(
	const char *name)
{
	struct stat facts;

	/* The link itself. */
	if (lstat(disk(name), &facts) != 0)
		return -1;

	/* Succeeded. */
	return (long long)facts.st_size;
}

/* Whether a path is on the disk. */
static int
disk_exists(
	const char *name)
{
	struct stat facts;

	/* The link itself. */
	return lstat(disk(name), &facts) == 0;
}

/* The inode of a path, 0 when it is not there. */
static uint64_t
disk_inode(
	const char *name)
{
	struct stat facts;

	/* The link itself. */
	if (lstat(disk(name), &facts) != 0)
		return 0U;

	/* Succeeded. */
	return (uint64_t)facts.st_ino;
}

/* Whether a file on the disk has exactly these bytes. */
static int
disk_holds(
	const char *name,
	const void *data,
	size_t size)
{
	uint8_t *read_back;
	size_t got;
	FILE *file;
	int same;

	/* Reads one byte more than expected. */
	file = fopen(disk(name), "rb");
	if (file == NULL)
		return 0;
	read_back = malloc(size + 1U);
	if (read_back == NULL)
		exit(2);
	got = fread(read_back, 1U, size + 1U, file);
	(void)fclose(file);
	same = got == size && (size == 0U || memcmp(read_back, data, size) == 0);
	free(read_back);

	/* Succeeded. */
	return same;
}

/* Whether a file on the disk has exactly this text. */
static int
disk_holds_text(
	const char *name,
	const char *text)
{
	/* The bytes of the text. */
	return disk_holds(name, text, strlen(text));
}

/* How many entries a folder on the disk has. */
static unsigned
disk_entries(
	const char *name)
{
	struct dirent *entry;
	unsigned count;
	DIR *directory_stream;

	/* Every name but the two dots. */
	directory_stream = opendir(disk(name));
	if (directory_stream == NULL)
		return 0U;
	count = 0U;
	for (entry = readdir(directory_stream); entry != NULL; entry = readdir(directory_stream))
		if (strcmp(entry->d_name, ".") != 0 && strcmp(entry->d_name, "..") != 0)
			count++;
	(void)closedir(directory_stream);

	/* Succeeded. */
	return count;
}

/* A new folder of this run for a group. */
static void
group_folder(
	const char *group)
{
	char path[NAME_ROOM];
	int result;

	/* The name is new in every run. */
	(void)snprintf(folder, sizeof(folder), "%s-%ld-%ld", group, (long)time(NULL), (long)getpid());
	(void)snprintf(path, sizeof(path), "%s/share/%s", run_directory, folder);
	result = mkdir(path, 0755);
	check(result == 0, "the folder of the group");
}

/* Bytes that show where they are from. */
static void
pattern_fill(
	uint8_t *bytes,
	size_t size)
{
	size_t at;

	/* A byte of the place, mixed. */
	for (at = 0U; at < size; at++)
		bytes[at] = (uint8_t)(at * 7U + (at >> 13));
}

/* The options of the account of the test. */
static void
options_account(
	struct smb_client_options *options)
{
	/* The default of the harness with our server and account. */
	options_default(options);
	options->host = "127.0.0.1";
	options->user = user;
	options->password = password;
}

/* Connects and signs in; 0 or the errno the connection ended with. */
static int
session_try(
	struct conn *conn,
	const struct smb_client_options *options)
{
	struct smb_client_reply reply;
	int error;

	/* The client may refuse its options. */
	memset(conn, 0, sizeof(*conn));
	error = link_open(&conn->link, &samba, options);
	if (error != 0) {
		check(0, "smb_client_open");
		return error;
	}

	/* The sign-in. */
	conn->open = 1;
	conn->link.chunk = 8192U;
	error = link_run(&conn->link, 0U, &reply);
	if (error == 0)
		check(reply.type == SMB_REPLY_READY, "a READY reply");
	conn->error = error;

	/* Succeeded or not. */
	return error;
}

/* Signs in as the account and connects the share. */
static void
session_open(
	struct conn *conn,
	unsigned flags,
	const char *share)
{
	struct smb_client_options options;
	int error;

	/* The sign-in of the account. */
	options_account(&options);
	options.flags = flags;
	error = session_try(conn, &options);
	check(error == 0, "signed in");
	if (error != 0)
		return;

	/* The tree. */
	check_status(tree_open(conn, share), 0U, "tree");
}

/* Connects a share; its status. */
static uint32_t
tree_open(
	struct conn *conn,
	const char *share)
{
	struct smb_client_reply reply;
	int error;

	/* One tree. */
	error = tree_ask(&conn->link, share, &reply);
	if (error != 0) {
		conn->error = error;
		return DEAD;
	}
	conn->tree = reply.tree;

	/* Succeeded or refused. */
	return reply.status;
}

/* Drops the connection. */
static void
session_close(
	struct conn *conn)
{
	/* One that opened. */
	if (conn->open)
		link_close(&conn->link);
	conn->open = 0;
}

/* Why the connection of a failed sign-in ended. */
static enum smb_failure_reason
reason_of(
	struct conn *conn,
	uint32_t *status)
{
	struct smb_client_failure failure;

	/* The client keeps it. */
	smb_client_failure(conn->link.client, &failure);
	if (status != NULL)
		*status = failure.status;

	/* Succeeded. */
	return failure.reason;
}

/* Waits for the answer of a queued request; its status, or DEAD. */
static uint32_t
answer(
	struct conn *conn,
	int queued,
	uint32_t id,
	enum smb_reply_type type,
	struct smb_client_reply *reply)
{
	int error;

	/* Nothing was queued. */
	memset(reply, 0, sizeof(*reply));
	if (queued != 0) {
		conn->error = queued;
		return DEAD;
	}

	/* The answer. */
	error = link_run(&conn->link, id, reply);
	if (error != 0) {
		conn->error = error;
		memset(reply, 0, sizeof(*reply));
		return DEAD;
	}

	/* It is of the kind asked and framed well. */
	check(reply->type == type, "the type of the reply");
	check(reply->error == 0, "a reply framed well");

	/* Succeeded or refused. */
	return reply->status;
}

/* Runs the socket for a while: 1 when the answer of id came, 0 when not, -1 when the connection ended. */
static int
pump(
	struct conn *conn,
	uint32_t id,
	unsigned milliseconds,
	struct smb_client_reply *reply)
{
	struct timespec start;
	struct timespec now;
	struct timeval limit;
	long long spent;
	ssize_t got;
	int error;

	/* Takes what arrives until the time is up. */
	(void)clock_gettime(CLOCK_MONOTONIC, &start);
	for (;;) {
		error = smb_client_next(conn->link.client, reply);
		if (error == 0) {
			if (reply->id == id)
				return 1;
			check(0, "an answer nothing waits for");
			continue;
		}
		if (error != EAGAIN) {
			conn->error = error;
			return -1;
		}
		link_flush(&conn->link);
		(void)clock_gettime(CLOCK_MONOTONIC, &now);
		spent = (long long)(now.tv_sec - start.tv_sec) * 1000 + (now.tv_nsec - start.tv_nsec) / 1000000;
		if (spent >= (long long)milliseconds)
			return 0;
		if (conn->link.have == 0U) {
			limit.tv_sec = 0;
			limit.tv_usec = 20000;
			(void)setsockopt(conn->link.fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit));
			got = read(conn->link.fd, conn->link.buffer, sizeof(conn->link.buffer));
			limit.tv_usec = 0;
			(void)setsockopt(conn->link.fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit));
			if (got == 0) {
				conn->error = EPIPE;
				return -1;
			}
			if (got < 0)
				continue;
			conn->link.have = (size_t)got;
		}
		link_feed(&conn->link);
	}
}

/* Opens or makes a path. */
static uint32_t
op_create(
	struct conn *conn,
	const char *path,
	unsigned flags,
	struct smb_handle *handle,
	struct smb_info *info)
{
	struct smb_client_reply reply;
	uint32_t status;
	uint32_t id;
	int queued;

	/* One CREATE. */
	queued = smb_client_create(conn->link.client, conn->tree, path, flags, 0U, &id);
	status = answer(conn, queued, id, SMB_REPLY_CREATE, &reply);
	if (handle != NULL && reply.has_handle)
		*handle = reply.handle;
	if (info != NULL)
		*info = reply.info;

	/* Succeeded or refused. */
	return status;
}

/* Closes a handle. */
static uint32_t
op_close(
	struct conn *conn,
	const struct smb_handle *handle,
	struct smb_info *info)
{
	struct smb_client_reply reply;
	uint32_t status;
	uint32_t id;
	int queued;

	/* One CLOSE. */
	queued = smb_client_close_handle(conn->link.client, handle, &id);
	status = answer(conn, queued, id, SMB_REPLY_CLOSE, &reply);
	if (info != NULL)
		*info = reply.info;

	/* Succeeded or refused. */
	return status;
}

/* Writes all of the bytes, one request after another. */
static uint32_t
op_write(
	struct conn *conn,
	const struct smb_handle *handle,
	uint64_t offset,
	const uint8_t *data,
	size_t size,
	size_t *done)
{
	struct smb_client_reply reply;
	uint32_t status;
	uint32_t id;
	size_t at;
	size_t part;
	int queued;

	/* The server says how much of each part it took. */
	at = 0U;
	status = 0U;
	while (at < size) {
		part = size - at;
		queued = smb_client_write(conn->link.client, handle, offset + at, data + at, &part, &id);
		status = answer(conn, queued, id, SMB_REPLY_WRITE, &reply);
		if (status != 0U)
			break;
		at += reply.size;
	}
	if (done != NULL)
		*done = at;

	/* Succeeded or refused. */
	return status;
}

/* Reads from the start to the end of the file, at most room bytes. */
static uint32_t
op_read(
	struct conn *conn,
	const struct smb_handle *handle,
	uint8_t *data,
	size_t room,
	size_t *got)
{
	struct smb_client_reply reply;
	uint32_t status;
	uint32_t id;
	size_t at;
	size_t part;
	int queued;

	/* Part after part. */
	at = 0U;
	status = 0U;
	while (at < room) {
		part = room - at;
		queued = smb_client_read(conn->link.client, handle, at, &part, &id);
		status = answer(conn, queued, id, SMB_REPLY_READ, &reply);
		if (status != 0U || reply.size == 0U)
			break;
		if (reply.size <= room - at)
			memcpy(data + at, reply.data, reply.size);
		at += reply.size;
		if (reply.end)
			break;
	}
	*got = at;

	/* Succeeded or refused. */
	return status;
}

/* Asks the server to put a file on its disk. */
static uint32_t
op_flush(
	struct conn *conn,
	const struct smb_handle *handle)
{
	struct smb_client_reply reply;
	uint32_t id;
	int queued;

	/* One FLUSH. */
	queued = smb_client_flush(conn->link.client, handle, &id);

	/* Succeeded or refused. */
	return answer(conn, queued, id, SMB_REPLY_FLUSH, &reply);
}

/* Changes what a handle names. */
static uint32_t
op_set(
	struct conn *conn,
	const struct smb_handle *handle,
	const struct smb_change *change)
{
	struct smb_client_reply reply;
	uint32_t id;
	int queued;

	/* One change. */
	queued = smb_client_set(conn->link.client, handle, change, &id);

	/* Succeeded or refused. */
	return answer(conn, queued, id, SMB_REPLY_SET, &reply);
}

/* Changes what a path names. */
static uint32_t
op_set_path(
	struct conn *conn,
	const char *path,
	const struct smb_change *change)
{
	struct smb_client_reply reply;
	uint32_t id;
	int queued;

	/* One change. */
	queued = smb_client_set_path(conn->link.client, conn->tree, path, change, &id);

	/* Succeeded or refused. */
	return answer(conn, queued, id, SMB_REPLY_SET, &reply);
}

/* The facts of a path. */
static uint32_t
op_look(
	struct conn *conn,
	const char *path,
	struct smb_info *info)
{
	struct smb_client_reply reply;
	uint32_t status;
	uint32_t id;
	int queued;

	/* One look. */
	queued = smb_client_look(conn->link.client, conn->tree, path, &id);
	status = answer(conn, queued, id, SMB_REPLY_LOOK, &reply);
	if (info != NULL)
		*info = reply.info;

	/* Succeeded or refused. */
	return status;
}

/* Removes a file or a folder. */
static uint32_t
op_remove(
	struct conn *conn,
	const char *path,
	int is_folder)
{
	struct smb_client_reply reply;
	uint32_t id;
	int queued;

	/* One removal. */
	queued = smb_client_remove(conn->link.client, conn->tree, path, is_folder, &id);

	/* Succeeded or refused. */
	return answer(conn, queued, id, SMB_REPLY_REMOVE, &reply);
}

/* Renames. */
static uint32_t
op_rename(
	struct conn *conn,
	const char *from,
	const char *to,
	int replace)
{
	struct smb_client_reply reply;
	uint32_t id;
	int queued;

	/* One rename. */
	queued = smb_client_rename(conn->link.client, conn->tree, from, to, replace, &id);

	/* Succeeded or refused. */
	return answer(conn, queued, id, SMB_REPLY_RENAME, &reply);
}

/* The space of the share. */
static uint32_t
op_space(
	struct conn *conn,
	struct smb_space *space)
{
	struct smb_client_reply reply;
	uint32_t status;
	uint32_t id;
	int queued;

	/* One question. */
	queued = smb_client_space(conn->link.client, conn->tree, &id);
	status = answer(conn, queued, id, SMB_REPLY_SPACE, &reply);
	*space = reply.space;

	/* Succeeded or refused. */
	return status;
}

/* One ECHO: whether the connection lives. */
static uint32_t
op_echo(
	struct conn *conn)
{
	struct smb_client_reply reply;
	uint32_t id;
	int queued;

	/* One ECHO. */
	queued = smb_client_echo(conn->link.client, &id);

	/* Succeeded or refused. */
	return answer(conn, queued, id, SMB_REPLY_ECHO, &reply);
}

/* The whole listing of a folder, its handle closed. */
static uint32_t
op_list(
	struct conn *conn,
	const char *path,
	struct names *names)
{
	struct smb_client_reply reply;
	struct smb_handle handle;
	struct smb_info info;
	char name[256];
	uint32_t status;
	uint32_t id;
	size_t offset;
	size_t room;
	int have_handle;
	int queued;
	int error;

	/* The first page. */
	memset(names, 0, sizeof(*names));
	memset(&handle, 0, sizeof(handle));
	have_handle = 0;
	queued = smb_client_list(conn->link.client, conn->tree, path, &id);
	status = answer(conn, queued, id, SMB_REPLY_LIST, &reply);
	for (;;) {
		if (reply.has_handle) {
			handle = reply.handle;
			have_handle = 1;
		}
		if (status != 0U)
			break;

		/* The entries of the page. */
		offset = 0U;
		for (;;) {
			error = smb_list_entry(reply.data, reply.size, &offset, name, &info, &names->skipped);
			if (error != 0)
				break;
			if (names->count == names->room) {
				room = names->room == 0U ? 64U : names->room * 2U;
				names->name = realloc(names->name, room * sizeof(*names->name));
				names->info = realloc(names->info, room * sizeof(*names->info));
				if (names->name == NULL || names->info == NULL)
					exit(2);
				names->room = room;
			}
			(void)snprintf(names->name[names->count], sizeof(names->name[0]), "%s", name);
			names->info[names->count] = info;
			names->count++;
		}
		check(error == EAGAIN, "the entries of a page");
		if (reply.end)
			break;

		/* The next page. */
		queued = smb_client_list_next(conn->link.client, &handle, &id);
		status = answer(conn, queued, id, SMB_REPLY_LIST, &reply);
	}

	/* The handle is ours to close. */
	if (have_handle)
		check_status(op_close(conn, &handle, NULL), 0U, "close of a listing");

	/* Succeeded or refused. */
	return status;
}

/* Makes a new file with these bytes through the server. */
static uint32_t
op_put(
	struct conn *conn,
	const char *path,
	const uint8_t *data,
	size_t size)
{
	struct smb_handle handle;
	uint32_t status;
	uint32_t closed;

	/* Made, written and closed. */
	status = op_create(conn, path, SMB_OPEN_WRITE | SMB_OPEN_NEW, &handle, NULL);
	if (status != 0U)
		return status;
	status = op_write(conn, &handle, 0U, data, size, NULL);
	closed = op_close(conn, &handle, NULL);

	/* The first that failed. */
	return status != 0U ? status : closed;
}

/* Where a name is in a listing; -1 when it is not. */
static int
names_find(
	const struct names *names,
	const char *name)
{
	size_t at;

	/* The first of that name. */
	for (at = 0U; at < names->count; at++)
		if (strcmp(names->name[at], name) == 0)
			return (int)at;

	/* Succeeded: it is not there. */
	return -1;
}

/* Frees a listing. */
static void
names_free(
	struct names *names)
{
	/* Both arrays. */
	free(names->name);
	free(names->info);
	memset(names, 0, sizeof(*names));
}

/* Writes a new file, flushes it, reads it back and finds it on the disk. */
static int
round_trip(
	struct conn *conn,
	const char *path,
	size_t size)
{
	struct smb_handle handle;
	uint8_t *data;
	uint8_t *back;
	size_t got;
	char local[NAME_ROOM];
	int good;

	/* The bytes. */
	data = malloc(size);
	back = malloc(size);
	if (data == NULL || back == NULL)
		exit(2);
	pattern_fill(data, size);

	/* Written and flushed. */
	check_status(op_create(conn, in_share(path), SMB_OPEN_READ | SMB_OPEN_WRITE | SMB_OPEN_NEW, &handle, NULL), 0U, "create");
	check_status(op_write(conn, &handle, 0U, data, size, NULL), 0U, "write");
	check_status(op_flush(conn, &handle), 0U, "flush");

	/* Read back on the same handle. */
	got = 0U;
	check_status(op_read(conn, &handle, back, size, &got), 0U, "read");
	good = got == size && memcmp(data, back, size) == 0;
	check(good, "what was read is what was written");
	check_status(op_close(conn, &handle, NULL), 0U, "close");

	/* On the disk as well, then removed. */
	(void)snprintf(local, sizeof(local), "%s", path);
	check(disk_holds(local, data, size), "the disk holds it");
	check_status(op_remove(conn, in_share(path), 0), 0U, "remove");
	free(data);
	free(back);

	/* Succeeded. */
	return good;
}

/* Checks a time at the 100 ns the wire keeps. */
static void
time_is(
	const struct timespec *got,
	const struct timespec *want,
	const char *what)
{
	char text[256];

	/* The same second and hundred nanoseconds. */
	if (got->tv_sec == want->tv_sec && got->tv_nsec / 100 == want->tv_nsec / 100) {
		check(1, what);
		return;
	}
	(void)snprintf(text, sizeof(text), "%s: got %lld.%09ld, want %lld.%09ld", what,
	    (long long)got->tv_sec, got->tv_nsec, (long long)want->tv_sec, want->tv_nsec);
	check(0, text);
}

/* A change of both times to a second of the past. */
static void
change_times(
	struct smb_change *change,
	time_t seconds)
{
	/* The accessed and modified times. */
	memset(change, 0, sizeof(*change));
	change->set = SMB_SET_ACCESSED | SMB_SET_MODIFIED;
	change->accessed.tv_sec = seconds;
	change->accessed.tv_nsec = 123456700;
	change->modified = change->accessed;
}

/* Sign-ins the server refuses and the ones it takes as a guest. */
static void
group_login(
	const char *which)
{
	struct smb_client_options options;
	struct smb_client_facts facts;
	struct conn conn;
	uint32_t status;
	struct smb_handle handle;
	int error;

	/* Refused accounts (the server maps nobody to a guest). */
	if (strcmp(which, "plain") == 0) {
		row("login 1 (wrong password, unknown name)");
		options_account(&options);
		options.password = "not the password";
		error = session_try(&conn, &options);
		check(error == EPERM, "a wrong password is EPERM");
		check(reason_of(&conn, &status) == SMB_FAILURE_LOGIN, "reason LOGIN");
		check_status(status, STATUS_LOGON_FAILURE, "status of a wrong password");
		session_close(&conn);

		options_account(&options);
		options.user = "nobodyx";
		error = session_try(&conn, &options);
		check(error == EPERM, "an unknown name is EPERM");
		check(reason_of(&conn, &status) == SMB_FAILURE_LOGIN, "reason LOGIN");
		check_status(status, STATUS_LOGON_FAILURE, "status of an unknown name");
		session_close(&conn);

		options_account(&options);
		options.password = "not the password";
		options.flags = SMB_CLIENT_GUEST;
		error = session_try(&conn, &options);
		check(error == EPERM, "a wrong password with the guest flag is EPERM");
		check(reason_of(&conn, NULL) == SMB_FAILURE_LOGIN, "reason LOGIN with the guest flag");
		session_close(&conn);
		row_end();
		return;
	}

	/* The server lets an unknown name in as a guest. */
	group_folder("login");
	disk_chmod("", 0777);
	row("login 2 (guest without and with the flag)");
	options_account(&options);
	options.user = "nobodyx";
	error = session_try(&conn, &options);
	check(error == EPERM, "a guest without the flag is EPERM");
	check(reason_of(&conn, NULL) == SMB_FAILURE_GUEST, "reason GUEST");
	session_close(&conn);

	options_account(&options);
	options.user = "nobodyx";
	options.flags = SMB_CLIENT_GUEST;
	error = session_try(&conn, &options);
	check(error == 0, "a guest with the flag is let in");
	if (error == 0) {
		smb_client_facts(conn.link.client, &facts);
		check(facts.guest == 1, "facts say guest");
		check_status(tree_open(&conn, "files"), 0U, "tree of the guest share");
		check_status(op_put(&conn, in_share("g1"), (const uint8_t *)"guest", 5U), 0U, "a guest writes");
		check(disk_holds_text("g1", "guest"), "the disk holds the guest's file");
		check_status(op_remove(&conn, in_share("g1"), 0), 0U, "a guest removes");
		check(!disk_exists("g1"), "the guest's file is gone");
	}
	row_end();

	row("login 3 (guest on a share without guest, and no share)");
	check_status(tree_open(&conn, "private"), STATUS_ACCESS_DENIED, "a share without guest");
	check_status(tree_open(&conn, "nothere"), STATUS_BAD_NETWORK_NAME, "a share that is not");
	session_close(&conn);
	row_end();

	row("login 4 (anonymous, and a guest with encryption)");
	options_account(&options);
	options.user = NULL;
	options.password = NULL;
	options.flags = SMB_CLIENT_ANONYMOUS;
	error = session_try(&conn, &options);
	check(error == 0, "anonymous is READY");
	if (error == 0) {
		smb_client_facts(conn.link.client, &facts);
		check(facts.anonymous == 1, "facts say anonymous");
		check_status(tree_open(&conn, "files"), 0U, "tree of anonymous");
		check_status(op_create(&conn, in_share("g2"), SMB_OPEN_READ | SMB_OPEN_NEW, &handle, NULL), 0U, "anonymous creates");
		check_status(op_close(&conn, &handle, NULL), 0U, "anonymous closes");
	}
	session_close(&conn);

	options_account(&options);
	options.user = "nobodyx";
	options.flags = SMB_CLIENT_GUEST | SMB_CLIENT_ENCRYPT;
	error = session_try(&conn, &options);
	check(error != 0, "a guest that must encrypt is refused");
	check(reason_of(&conn, NULL) == SMB_FAILURE_ENCRYPTION, "reason ENCRYPTION");
	session_close(&conn);
	row_end();
}

/* Each dialect asked for by the client, or allowed at most by the server. */
static void
group_dialect(
	const char *how,
	const char *dialect)
{
	static const struct {
		uint16_t value;
		const char *name;
	} all[4] = {
		{ SMB_DIALECT_210, "2.1" },
		{ SMB_DIALECT_300, "3.0" },
		{ SMB_DIALECT_302, "3.0.2" },
		{ SMB_DIALECT_311, "3.1.1" },
	};
	struct smb_client_options options;
	struct smb_client_facts facts;
	struct conn conn;
	unsigned at;
	int client;
	int error;

	/* "client" asks for one, "server" expects the one the server allows. */
	group_folder("dialect");
	client = strcmp(how, "client") == 0;
	for (at = 0U; at < 4U; at++) {
		if (!client && strtoul(dialect, NULL, 16) != all[at].value)
			continue;
		row("dialect %s (%s)", client ? "1, the client's range" : "2, the server's maximum", all[at].name);
		options_account(&options);
		if (client) {
			options.dialect_min = all[at].value;
			options.dialect_max = all[at].value;
		}
		error = session_try(&conn, &options);
		check(error == 0, "signed in");
		if (error == 0) {
			char name[32];

			smb_client_facts(conn.link.client, &facts);
			check(facts.dialect == all[at].value, "the dialect of the facts");
			check_status(tree_open(&conn, "files"), 0U, "tree");
			(void)snprintf(name, sizeof(name), "five-%u", at);
			round_trip(&conn, name, 5U * BLOCK);
		}
		session_close(&conn);
		row_end();
	}
}

/* One cipher and way to sign the server allows, signed only and encrypted. */
static void
group_cipher(
	const char *cipher_name,
	unsigned cipher,
	const char *signing_name,
	unsigned signing)
{
	struct smb_client_facts facts;
	struct conn conn;
	unsigned encrypt;

	/* 20 MiB both ways. */
	group_folder("cipher");
	for (encrypt = 0U; encrypt < 2U; encrypt++) {
		row("cipher 1: 3.1.1 %s %s %s", cipher_name, signing_name, encrypt != 0U ? "encrypted" : "signed");
		session_open(&conn, encrypt != 0U ? SMB_CLIENT_ENCRYPT : 0U, "files");
		if (conn.error == 0) {
			smb_client_facts(conn.link.client, &facts);
			check(facts.dialect == SMB_DIALECT_311, "3.1.1");
			check(facts.cipher == cipher, "the cipher of the facts");
			check(facts.signing == signing, "the way to sign of the facts");
			check(facts.encrypted == (int)encrypt, "encrypted or not as asked");
			round_trip(&conn, encrypt != 0U ? "big-e" : "big-s", 20U * BLOCK);
		}
		session_close(&conn);
		row_end();
	}
}

/* The server that asks for encryption, for the session or one share. */
static void
group_required(
	const char *where)
{
	struct smb_client_facts facts;
	struct smb_client_reply reply;
	struct conn conn;
	struct smb_client_options options;
	struct smb_info info;
	int error;

	/* The sign-in does not ask for it. */
	row("cipher 2: encryption required by the %s", where);
	options_account(&options);
	error = session_try(&conn, &options);
	check(error == 0, "signed in");
	if (error == 0) {
		smb_client_facts(conn.link.client, &facts);
		if (strcmp(where, "global section") == 0)
			check(facts.encrypted == 1, "the session is encrypted");
		error = tree_ask(&conn.link, "files", &reply);
		check(error == 0 && reply.status == 0U, "tree");
		conn.tree = reply.tree;
		if (strcmp(where, "share") == 0)
			check((reply.tree_flags & SMB_TREE_ENCRYPTED) != 0U, "the tree says encrypted");
		check_status(op_look(&conn, "", &info), 0U, "a look passes");
	}
	session_close(&conn);
	row_end();
}

/* Encryption asked of a server that has no cipher. */
static void
group_noencrypt(
	void)
{
	struct smb_client_options options;
	struct conn conn;
	int error;

	/* A 2.1 server. */
	row("cipher 3: encryption asked of a 2.1 server");
	options_account(&options);
	options.flags = SMB_CLIENT_ENCRYPT;
	error = session_try(&conn, &options);
	check(error != 0, "refused");
	check(reason_of(&conn, NULL) == SMB_FAILURE_ENCRYPTION, "reason ENCRYPTION");
	session_close(&conn);
	row_end();
}

/* Looks, listings and names. */
static void
group_read(
	void)
{
	struct conn conn;

	/* One connection for them all. */
	group_folder("read");
	session_open(&conn, 0U, "files");
	if (conn.error == 0) {
		read_facts(&conn);
		read_listings(&conn);
		read_names(&conn);
		read_odd(&conn);
		read_case(&conn);
	}
	session_close(&conn);
}

/* What a look says is what the disk says. */
static void
read_facts(
	struct conn *conn)
{
	struct smb_info info;
	struct stat facts;
	uint8_t data[1234];
	int result;

	/* A file with two names. */
	row("read 1 (look against lstat)");
	pattern_fill(data, sizeof(data));
	disk_write("f", data, sizeof(data));
	result = link(disk("f"), disk("f2"));
	check(result == 0, "a second name");
	check_status(op_look(conn, in_share("f"), &info), 0U, "look");
	result = lstat(disk("f"), &facts);
	check(result == 0, "lstat");
	check(info.size == (uint64_t)facts.st_size, "size");
	check(info.links == (uint32_t)facts.st_nlink, "links");
	check(info.file_id == (uint64_t)facts.st_ino, "inode");
	time_is(&info.accessed, &facts.st_atim, "accessed");
	time_is(&info.modified, &facts.st_mtim, "modified");
	time_is(&info.changed, &facts.st_ctim, "changed");
	check(info.created.tv_sec != 0, "created is not 0");
	row_end();
}

/* Listings of 0, 1, 1000 and 100000 entries made on the disk. */
static void
read_listings(
	struct conn *conn)
{
	static const unsigned sizes[4] = { 0U, 1U, 1000U, 100000U };
	struct names names;
	struct timespec start;
	struct timespec end;
	char path[NAME_ROOM];
	char local[NAME_ROOM];
	unsigned which;
	unsigned at;
	unsigned long number;
	uint8_t *seen;
	char *tail;
	size_t index;
	int fd;
	int good;

	for (which = 0U; which < 4U; which++) {
		row("read 2 (a folder of %u entries)", sizes[which]);

		/* Made once and kept for the later runs: the marker is made last. */
		(void)snprintf(local, sizeof(local), "%s/share/many%u.done", run_directory, sizes[which]);
		(void)snprintf(path, sizeof(path), "%s/share/many%u", run_directory, sizes[which]);
		if (access(local, F_OK) != 0) {
			(void)mkdir(path, 0755);
			for (at = 0U; at < sizes[which]; at++) {
				char file[NAME_ROOM + 16U];

				(void)snprintf(file, sizeof(file), "%s/f%06u", path, at);
				fd = open(file, O_WRONLY | O_CREAT, 0644);
				if (fd < 0)
					exit(2);
				(void)close(fd);
			}
			fd = open(local, O_WRONLY | O_CREAT, 0644);
			if (fd < 0)
				exit(2);
			(void)close(fd);
		}

		/* Listed once; every name once. */
		(void)snprintf(path, sizeof(path), "many%u", sizes[which]);
		(void)clock_gettime(CLOCK_MONOTONIC, &start);
		check_status(op_list(conn, path, &names), 0U, "list");
		(void)clock_gettime(CLOCK_MONOTONIC, &end);
		check(names.count == sizes[which], "the count");
		check(names.skipped == 0U, "none skipped");
		seen = calloc(sizes[which] + 1U, 1U);
		if (seen == NULL)
			exit(2);
		good = 1;
		for (index = 0U; index < names.count; index++) {
			if (names.name[index][0] != 'f') {
				good = 0;
				break;
			}
			number = strtoul(names.name[index] + 1, &tail, 10);
			if (*tail != '\0' || number >= sizes[which] || seen[number] != 0U) {
				good = 0;
				break;
			}
			seen[number] = 1U;
		}
		check(good, "no name twice or strange");
		check(end.tv_sec - start.tv_sec < 30, "within 30 seconds");
		info_line("%zu entries in %ld s", names.count, (long)(end.tv_sec - start.tv_sec));
		free(seen);
		names_free(&names);
		row_end();
	}
}

/* Names that need another alphabet or the private use characters. */
static void
read_names(
	struct conn *conn)
{
	static const struct {
		const char *name;
		const char *stored;
	} cases[3] = {
		{ "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e\xe3\x81\xae\xe5\x90\x8d\xe5\x89\x8d", "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e\xe3\x81\xae\xe5\x90\x8d\xe5\x89\x8d" },
		{ "new:q?.", "new\xef\x80\xa2q\xef\x80\xa5\xef\x80\xa9" },
		{ "trail ", "trail\xef\x80\xa8" },
	};
	char longest[256];
	char path[NAME_ROOM];
	char local[NAME_ROOM];
	const char *name;
	const char *stored;
	struct names names;
	struct smb_info info;
	unsigned which;

	/* The last is 255 bytes of ASCII. */
	memset(longest, 'n', sizeof(longest) - 1U);
	longest[sizeof(longest) - 1U] = '\0';
	row("read 3 (names made by the client)");
	disk_mkdir("names");
	for (which = 0U; which < 4U; which++) {
		name = which < 3U ? cases[which].name : longest;
		stored = which < 3U ? cases[which].stored : longest;
		(void)snprintf(path, sizeof(path), "%s/names/%s", folder, name);
		(void)snprintf(local, sizeof(local), "names/%s", stored);
		check_status(op_put(conn, path, (const uint8_t *)"n", 1U), 0U, "made");
		check(disk_exists(local), "the disk name");
		check_status(op_look(conn, path, &info), 0U, "look of the same name");
	}
	check_status(op_list(conn, in_share("names"), &names), 0U, "list");
	check(names.count == 4U, "four names");
	for (which = 0U; which < 4U; which++)
		check(names_find(&names, which < 3U ? cases[which].name : longest) >= 0, "the same name listed");
	names_free(&names);
	row_end();
}

/* Names and links made on the disk that a Windows file system could not hold. */
static void
read_odd(
	struct conn *conn)
{
	static const char *const looks[] = { "a:b", "dead", "out", "lnk", "lnkd", "fifo", "lnkd/s" };
	struct names names;
	struct smb_info info;
	char path[NAME_ROOM];
	char outside[NAME_ROOM];
	uint32_t status;
	size_t at;
	int result;
	int found;
	int mangled;

	/* A link to a file, to a folder, to nothing and out of the share, a FIFO, two names no client could make. */
	row("read 4 (names and links made on the disk)");
	disk_mkdir("odd");
	disk_mkdir("odd/d");
	disk_write("odd/d/s", "s", 1U);
	disk_write("odd/t", "target", 6U);
	disk_write("odd/a:b", "colon", 5U);
	disk_write("odd/bad\xff", "x", 1U);
	disk_symlink("odd/lnk", "t");
	disk_symlink("odd/lnkd", "d");
	disk_symlink("odd/dead", "nothing");
	(void)snprintf(outside, sizeof(outside), "%s/smb.conf", run_directory);
	disk_symlink("odd/out", outside);
	result = mkfifo(disk("odd/fifo"), 0644);
	check(result == 0, "a FIFO");

	/* The listing. */
	check_status(op_list(conn, in_share("odd"), &names), 0U, "list");
	for (at = 0U; at < names.count; at++)
		info_line("listed \"%s\" kind %d size %llu id %llx tag %x", names.name[at], (int)names.info[at].kind,
		    (unsigned long long)names.info[at].size, (unsigned long long)names.info[at].file_id, names.info[at].reparse_tag);
	found = names_find(&names, "lnk");
	check(found >= 0, "the link to a file is listed");
	if (found >= 0) {
		check(names.info[found].kind == SMB_KIND_FILE, "as a file");
		check(names.info[found].size == 6U, "with the size of its target");
		check(names.info[found].file_id == disk_inode("odd/t"), "with the id of its target");
	}
	found = names_find(&names, "lnkd");
	check(found >= 0, "the link to a folder is listed");
	if (found >= 0)
		check(names.info[found].kind == SMB_KIND_FOLDER, "as a folder");
	check(names_find(&names, "dead") < 0, "a dead link is not listed");
	check(names_find(&names, "out") < 0, "a link out of the share is not listed");
	check(names_find(&names, "a:b") < 0, "a name with a colon is not listed as it is");
	mangled = 0;
	for (at = 0U; at < names.count; at++)
		if (strchr(names.name[at], '~') != NULL)
			mangled++;
	check(mangled == 1, "a name with a colon is listed mangled");
	info_line("skipped %zu", names.skipped);
	names_free(&names);

	/* A look is of the link itself. */
	check_status(op_look(conn, in_share("odd/lnk"), &info), 0U, "look of the link");
	check(info.kind == SMB_KIND_OTHER && info.reparse_tag == TAG_SYMLINK, "a symbolic link itself");

	/* The others only must not break the connection. */
	for (at = 0U; at < sizeof(looks) / sizeof(looks[0]); at++) {
		(void)snprintf(path, sizeof(path), "%s/odd/%s", folder, looks[at]);
		status = op_look(conn, path, &info);
		info_line("look %s: %08x kind %d tag %x", looks[at], status, (int)info.kind, info.reparse_tag);
		check(status != DEAD, "the connection lives");
	}
	check_status(op_echo(conn), 0U, "echo");
	row_end();
}

/* A name of another case is the same file. */
static void
read_case(
	struct conn *conn)
{
	struct smb_info first;
	struct smb_info second;

	/* Looked at by two spellings. */
	row("read 5 (another case)");
	disk_write("MixedCase", "m", 1U);
	check_status(op_look(conn, in_share("MixedCase"), &first), 0U, "look");
	check_status(op_look(conn, in_share("mixedCASE"), &second), 0U, "look in another case");
	check(first.file_id == second.file_id, "the same id");
	row_end();
}

/* A server that gives few credits. */
static void
group_credits(
	unsigned credits,
	const char *how)
{
	struct smb_client_reply reply;
	struct smb_info info;
	struct conn conn;
	struct timespec start;
	struct timespec now;
	struct names names;
	uint32_t id;
	uint8_t data[16];
	int eagain;
	int error;
	int queued;

	group_folder("credits");
	session_open(&conn, 0U, "files");

	/* Fewer than a compound needs: the client says so and does not hang. */
	if (strcmp(how, "dead") == 0) {
		row("read 6 (max credits %u ends the connection)", credits);
		(void)clock_gettime(CLOCK_MONOTONIC, &start);
		eagain = 0;
		error = 0;
		for (;;) {
			queued = smb_client_look(conn.link.client, conn.tree, "", &id);
			if (queued == 0) {
				error = link_run(&conn.link, id, &reply);
				info_line("the look was queued, answer %d status %08x", error, reply.status);
				break;
			}
			if (queued != EAGAIN) {
				error = queued;
				break;
			}
			eagain = 1;
			error = pump(&conn, 0xfffffffeU, 100U, &reply) < 0 ? conn.error : 0;
			if (error != 0)
				break;
			(void)clock_gettime(CLOCK_MONOTONIC, &now);
			if (now.tv_sec - start.tv_sec >= 5)
				break;
		}
		check(eagain == 1, "EAGAIN first");
		check(error != 0, "the connection ended within 5 seconds");
		check(reason_of(&conn, NULL) == SMB_FAILURE_PROTOCOL, "reason PROTOCOL");
		session_close(&conn);
		row_end();
		return;
	}

	/* Enough: everything works. */
	row("read 7 (max credits %u works)", credits);
	if (conn.error == 0) {
		round_trip(&conn, "r", 3U * BLOCK);
		pattern_fill(data, sizeof(data));
		check_status(op_put(&conn, in_share("a"), data, sizeof(data)), 0U, "made");
		check_status(op_look(&conn, in_share("a"), &info), 0U, "look");
		check_status(op_rename(&conn, in_share("a"), in_share("b"), 0), 0U, "rename");
		check_status(op_list(&conn, folder, &names), 0U, "list");
		check(names_find(&names, "b") >= 0, "the new name listed");
		names_free(&names);
		check_status(op_remove(&conn, in_share("b"), 0), 0U, "remove");
		check(!disk_exists("b"), "removed on the disk");
	}
	session_close(&conn);
	row_end();
}

/* Writes, sizes, times and attributes. */
static void
group_write(
	void)
{
	struct conn conn;
	struct smb_handle handle;
	struct smb_info info;
	struct smb_change change;
	struct stat facts;
	struct timespec pause;
	uint8_t *data;
	uint8_t *grown;
	int result;

	group_folder("write");
	data = malloc(100000U);
	grown = calloc(1U, 100000U);
	if (data == NULL || grown == NULL)
		exit(2);
	pattern_fill(data, 100000U);
	session_open(&conn, 0U, "files");

	row("write 1 (write, flush, close, look, disk)");
	check_status(op_create(&conn, in_share("w"), SMB_OPEN_WRITE | SMB_OPEN_NEW, &handle, NULL), 0U, "create");
	check_status(op_write(&conn, &handle, 0U, data, 100000U, NULL), 0U, "write");
	check_status(op_flush(&conn, &handle), 0U, "flush");
	check_status(op_close(&conn, &handle, &info), 0U, "close");
	check(info.size == 100000U, "the size at close");
	check_status(op_look(&conn, in_share("w"), &info), 0U, "look");
	check(info.size == 100000U, "the size at look");
	check(disk_holds("w", data, 100000U), "the disk holds it");
	row_end();

	row("write 2 (shrink, extend, empty)");
	check_status(op_create(&conn, in_share("w"), SMB_OPEN_WRITE, &handle, NULL), 0U, "open");
	memset(&change, 0, sizeof(change));
	change.set = SMB_SET_SIZE;
	change.size = 10U;
	check_status(op_set(&conn, &handle, &change), 0U, "shrink");
	check(disk_holds("w", data, 10U), "shrunk on the disk");
	change.size = 100000U;
	check_status(op_set(&conn, &handle, &change), 0U, "extend");
	memcpy(grown, data, 10U);
	check(disk_holds("w", grown, 100000U), "zeros between");
	change.size = 0U;
	check_status(op_set(&conn, &handle, &change), 0U, "empty");
	check(disk_size("w") == 0, "empty on the disk");
	check_status(op_close(&conn, &handle, NULL), 0U, "close");
	row_end();

	row("write 3 (times alone, before a write, before a close)");
	change_times(&change, 1000000000);
	check_status(op_set_path(&conn, in_share("w"), &change), 0U, "times alone");
	result = stat(disk("w"), &facts);
	check(result == 0, "stat");
	time_is(&facts.st_mtim, &change.modified, "modified after times alone");
	time_is(&facts.st_atim, &change.accessed, "accessed after times alone");

	check_status(op_create(&conn, in_share("w"), SMB_OPEN_WRITE, &handle, NULL), 0U, "open");
	change_times(&change, 1100000000);
	check_status(op_set(&conn, &handle, &change), 0U, "times on the handle");
	check_status(op_write(&conn, &handle, 0U, data, 100U, NULL), 0U, "a write after");
	check_status(op_close(&conn, &handle, NULL), 0U, "close");
	result = stat(disk("w"), &facts);
	check(result == 0, "stat");
	time_is(&facts.st_mtim, &change.modified, "modified stays after a later write");

	check_status(op_create(&conn, in_share("w"), SMB_OPEN_WRITE, &handle, NULL), 0U, "open");
	check_status(op_write(&conn, &handle, 0U, data, 200U, NULL), 0U, "a write first");
	change_times(&change, 1200000000);
	check_status(op_set(&conn, &handle, &change), 0U, "times after the write");
	check_status(op_close(&conn, &handle, NULL), 0U, "close");
	pause.tv_sec = 3;
	pause.tv_nsec = 0;
	(void)nanosleep(&pause, NULL);
	result = stat(disk("w"), &facts);
	check(result == 0, "stat");
	time_is(&facts.st_mtim, &change.modified, "modified stays 3 seconds after");
	check_status(op_look(&conn, in_share("w"), &info), 0U, "look");
	time_is(&info.modified, &change.modified, "the look says it too");
	row_end();

	row("write 4 (size 2^63-1 with times)");
	disk_write("w4", "12345", 5U);
	check_status(op_create(&conn, in_share("w4"), SMB_OPEN_WRITE, &handle, NULL), 0U, "open");
	change_times(&change, 1000000000);
	change.set |= SMB_SET_SIZE;
	change.size = 0x7fffffffffffffffULL;
	check_status(op_set(&conn, &handle, &change), STATUS_DISK_FULL, "too large");
	check_status(op_close(&conn, &handle, NULL), 0U, "close");
	check(disk_holds_text("w4", "12345"), "the size is as before");
	result = stat(disk("w4"), &facts);
	check(result == 0, "stat");
	time_is(&facts.st_mtim, &change.modified, "the times changed all the same");
	row_end();

	row("write 5 (a read-only file)");
	disk_write("ro", "read only", 9U);
	memset(&change, 0, sizeof(change));
	change.set = SMB_SET_ATTRIBUTES;
	change.attributes = SMB_ATTRIBUTE_READ_ONLY;
	check_status(op_set_path(&conn, in_share("ro"), &change), 0U, "made read-only");
	check_status(op_create(&conn, in_share("ro"), SMB_OPEN_WRITE, &handle, NULL), STATUS_ACCESS_DENIED, "open to write");
	memset(&change, 0, sizeof(change));
	change.set = SMB_SET_SIZE;
	change.size = 1U;
	check_status(op_set_path(&conn, in_share("ro"), &change), STATUS_ACCESS_DENIED, "change the size");
	check(disk_holds_text("ro", "read only"), "unchanged on the disk");
	change_times(&change, 1000000000);
	check_status(op_set_path(&conn, in_share("ro"), &change), 0U, "change the times");
	memset(&change, 0, sizeof(change));
	change.set = SMB_SET_ATTRIBUTES;
	change.attributes = SMB_ATTRIBUTE_NORMAL;
	check_status(op_set_path(&conn, in_share("ro"), &change), 0U, "writable again");
	row_end();

	row("write 6 (attributes)");
	disk_write("at", "a", 1U);
	memset(&change, 0, sizeof(change));
	change.set = SMB_SET_ATTRIBUTES;
	change.attributes = SMB_ATTRIBUTE_HIDDEN | SMB_ATTRIBUTE_SYSTEM | SMB_ATTRIBUTE_ARCHIVE;
	check_status(op_set_path(&conn, in_share("at"), &change), 0U, "set");
	check_status(op_look(&conn, in_share("at"), &info), 0U, "look");
	check(info.attributes == change.attributes, "the attributes set");
	change.attributes = SMB_ATTRIBUTE_NORMAL;
	check_status(op_set_path(&conn, in_share("at"), &change), 0U, "clear");
	check_status(op_look(&conn, in_share("at"), &info), 0U, "look");
	check(info.attributes == SMB_ATTRIBUTE_NORMAL, "the attributes cleared");
	row_end();

	session_close(&conn);
	free(data);
	free(grown);
}

/* What can and cannot be removed. */
static void
group_remove(
	void)
{
	struct conn conn;
	struct conn other;
	struct smb_change change;

	group_folder("remove");
	session_open(&conn, 0U, "files");
	session_open(&other, 0U, "files");

	row("remove 1 (a file, an empty folder)");
	disk_write("f", "f", 1U);
	disk_mkdir("e");
	check_status(op_remove(&conn, in_share("f"), 0), 0U, "the file");
	check_status(op_remove(&conn, in_share("e"), 1), 0U, "the folder");
	check(!disk_exists("f") && !disk_exists("e"), "gone from the disk");
	row_end();

	row("remove 2 (a folder that is not empty)");
	disk_mkdir("full");
	disk_write("full/a", "A", 1U);
	disk_write("full/b", "BB", 2U);
	disk_mkdir("full/c");
	check_status(op_remove(&conn, in_share("full"), 1), STATUS_DIRECTORY_NOT_EMPTY, "refused");
	check(disk_entries("full") == 3U, "nothing inside is gone");
	check(disk_holds_text("full/a", "A") && disk_holds_text("full/b", "BB"), "their bytes");
	row_end();

	row("remove 3 (a file as a folder, a folder as a file)");
	disk_write("f", "f", 1U);
	disk_mkdir("d");
	check_status(op_remove(&conn, in_share("f"), 1), STATUS_NOT_A_DIRECTORY, "the file");
	check_status(op_remove(&conn, in_share("d"), 0), STATUS_FILE_IS_A_DIRECTORY, "the folder");
	check(disk_exists("f") && disk_exists("d"), "both stay");
	row_end();

	row("remove 4 (read-only)");
	disk_write("ro", "r", 1U);
	memset(&change, 0, sizeof(change));
	change.set = SMB_SET_ATTRIBUTES;
	change.attributes = SMB_ATTRIBUTE_READ_ONLY;
	check_status(op_set_path(&conn, in_share("ro"), &change), 0U, "made read-only");
	check_status(op_remove(&conn, in_share("ro"), 0), STATUS_CANNOT_DELETE, "refused");
	check(disk_exists("ro"), "it stays");
	change.attributes = SMB_ATTRIBUTE_NORMAL;
	check_status(op_set_path(&conn, in_share("ro"), &change), 0U, "made writable");
	check_status(op_remove(&conn, in_share("ro"), 0), 0U, "removed");
	check(!disk_exists("ro"), "gone");
	row_end();

	remove_held(&conn, &other);
	remove_links(&conn);

	row("remove 10 (a parent that cannot be written)");
	disk_mkdir("locked");
	disk_write("locked/k", "k", 1U);
	disk_chmod("locked", 0555);
	check_status(op_remove(&conn, in_share("locked/k"), 0), STATUS_ACCESS_DENIED, "refused");
	check(disk_exists("locked/k"), "it stays");
	disk_chmod("locked", 0755);
	row_end();

	session_close(&other);
	session_close(&conn);
}

/* Removing what another connection holds open. */
static void
remove_held(
	struct conn *conn,
	struct conn *other)
{
	struct smb_handle held;
	struct smb_handle folder_handle;
	struct smb_handle made;
	struct names names;
	struct smb_info info;

	row("remove 5 (a file another holds open)");
	disk_write("h", "held", 4U);
	check_status(op_create(other, in_share("h"), SMB_OPEN_READ, &held, NULL), 0U, "the other opens it");
	check_status(op_remove(conn, in_share("h"), 0), 0U, "remove succeeds");
	check(disk_exists("h"), "the name stays");
	check_status(op_look(conn, in_share("h"), &info), STATUS_DELETE_PENDING, "look");
	check_status(op_create(conn, in_share("h"), SMB_OPEN_READ, &made, NULL), STATUS_DELETE_PENDING, "open");
	check_status(op_create(conn, in_share("h"), SMB_OPEN_WRITE | SMB_OPEN_NEW, &made, NULL), STATUS_OBJECT_NAME_COLLISION,
	    "make the same name");
	check_status(op_list(conn, folder, &names), 0U, "list");
	check(names_find(&names, "h") >= 0, "it is still listed");
	names_free(&names);
	check_status(op_close(other, &held, NULL), 0U, "the other closes");
	check(!disk_exists("h"), "now it is gone");
	row_end();

	row("remove 6 (the parent made read-only before the other closes)");
	disk_mkdir("p");
	disk_write("p/h", "held", 4U);
	check_status(op_create(other, in_share("p/h"), SMB_OPEN_READ, &held, NULL), 0U, "the other opens it");
	check_status(op_remove(conn, in_share("p/h"), 0), 0U, "remove succeeds");
	disk_chmod("p", 0555);
	check_status(op_close(other, &held, NULL), STATUS_ACCESS_DENIED, "the other's close");
	check(disk_exists("p/h"), "the file stays");
	check_status(op_look(conn, in_share("p/h"), &info), 0U, "look sees it");
	check_status(op_list(conn, in_share("p"), &names), 0U, "list");
	check(names_find(&names, "h") >= 0, "it is listed");
	names_free(&names);
	disk_chmod("p", 0755);
	row_end();

	row("remove 7 (a folder another holds, a file made inside)");
	disk_mkdir("q");
	check_status(op_create(other, in_share("q"), SMB_OPEN_READ | SMB_OPEN_FOLDER, &folder_handle, NULL), 0U,
	    "the other opens it");
	check_status(op_remove(conn, in_share("q"), 1), 0U, "remove succeeds");
	check_status(op_create(other, in_share("q/x"), SMB_OPEN_WRITE | SMB_OPEN_NEW, &made, NULL), 0U, "a file made inside");
	check_status(op_close(other, &made, NULL), 0U, "and closed");
	check_status(op_close(other, &folder_handle, NULL), STATUS_DIRECTORY_NOT_EMPTY, "the folder's close");
	check(disk_exists("q/x"), "both stay");
	row_end();
}

/* Removing links, and folders that only look empty. */
static void
remove_links(
	struct conn *conn)
{
	struct names names;

	row("remove 8 (links to a file, a folder and nothing)");
	disk_write("lt", "target", 6U);
	disk_mkdir("ld");
	disk_write("ld/s", "s", 1U);
	disk_symlink("lf", "lt");
	disk_symlink("ldl", "ld");
	disk_symlink("lx", "nothing");
	check_status(op_remove(conn, in_share("lf"), 0), 0U, "the link to a file");
	check(!disk_exists("lf") && disk_holds_text("lt", "target"), "only the link is gone");
	check_status(op_remove(conn, in_share("ldl"), 1), STATUS_NOT_A_DIRECTORY, "a link to a folder as a folder");
	check(disk_exists("ldl"), "it stays");
	check_status(op_remove(conn, in_share("ldl"), 0), 0U, "as a file");
	check(!disk_exists("ldl") && disk_holds_text("ld/s", "s"), "only the link is gone");
	check_status(op_remove(conn, in_share("lx"), 0), 0U, "a dead link");
	check(!disk_exists("lx"), "gone");
	row_end();

	row("remove 9 (a folder with only a link that is not listed)");
	disk_mkdir("seems");
	disk_symlink("seems/dead", "nothing");
	check_status(op_list(conn, in_share("seems"), &names), 0U, "list");
	check(names.count == 0U, "it looks empty");
	names_free(&names);
	check_status(op_remove(conn, in_share("seems"), 1), STATUS_DIRECTORY_NOT_EMPTY, "refused");
	check(disk_exists("seems/dead"), "it stays");
	row_end();
}

/* A folder whose only entry the server hides. */
static void
group_veto(
	void)
{
	struct conn conn;
	struct names names;

	group_folder("hidden");
	session_open(&conn, 0U, "files");
	row("remove 9 (a folder with only a vetoed file)");
	disk_mkdir("v");
	disk_write("v/veto.x", "v", 1U);
	check_status(op_list(&conn, in_share("v"), &names), 0U, "list");
	check(names.count == 0U, "it looks empty");
	names_free(&names);
	check_status(op_remove(&conn, in_share("v"), 1), STATUS_DIRECTORY_NOT_EMPTY, "refused");
	check(disk_holds_text("v/veto.x", "v"), "it stays");
	row_end();
	session_close(&conn);
}

/* Renames with and without replacing. */
static void
group_rename(
	void)
{
	struct conn conn;
	struct conn other;
	struct smb_handle held;
	struct smb_change change;
	struct names names;
	uint64_t inode;
	uint32_t status;

	group_folder("rename");
	session_open(&conn, 0U, "files");
	session_open(&other, 0U, "files");

	row("rename 1 (a free and a taken target, without replace)");
	disk_write("a", "AAAA", 4U);
	check_status(op_rename(&conn, in_share("a"), in_share("b"), 0), 0U, "to a free name");
	check(!disk_exists("a") && disk_holds_text("b", "AAAA"), "moved");
	disk_write("c", "CCCC", 4U);
	check_status(op_rename(&conn, in_share("b"), in_share("c"), 0), STATUS_OBJECT_NAME_COLLISION, "to a taken name");
	check(disk_holds_text("b", "AAAA") && disk_holds_text("c", "CCCC"), "both unchanged");
	row_end();

	row("rename 2 (replace a file)");
	inode = disk_inode("b");
	check_status(op_rename(&conn, in_share("b"), in_share("c"), 1), 0U, "replace");
	check(disk_inode("c") == inode, "the target is the source file");
	check(disk_holds_text("c", "AAAA") && !disk_exists("b"), "new bytes, the old name gone");
	row_end();

	row("rename 3 (the target held by another or by this connection)");
	disk_write("src", "SSSS", 4U);
	disk_write("dst", "DDDD", 4U);
	check_status(op_create(&other, in_share("dst"), SMB_OPEN_READ, &held, NULL), 0U, "the other opens the target");
	check_status(op_rename(&conn, in_share("src"), in_share("dst"), 1), STATUS_ACCESS_DENIED, "replace");
	check(disk_holds_text("src", "SSSS") && disk_holds_text("dst", "DDDD"), "both unchanged");
	check_status(op_close(&other, &held, NULL), 0U, "closed");
	check_status(op_rename(&conn, in_share("src"), in_share("dst"), 1), 0U, "the same request passes");
	check(disk_holds_text("dst", "SSSS") && !disk_exists("src"), "replaced");
	disk_write("src", "TTTT", 4U);
	check_status(op_create(&conn, in_share("dst"), SMB_OPEN_READ, &held, NULL), 0U, "this connection opens the target");
	check_status(op_rename(&conn, in_share("src"), in_share("dst"), 1), STATUS_ACCESS_DENIED, "replace");
	check(disk_holds_text("src", "TTTT") && disk_holds_text("dst", "SSSS"), "both unchanged");
	check_status(op_close(&conn, &held, NULL), 0U, "closed");
	row_end();

	row("rename 4 (folders and files replacing each other)");
	disk_mkdir("x");
	disk_write("x/in", "x", 1U);
	disk_mkdir("empty");
	check_status(op_rename(&conn, in_share("x"), in_share("empty"), 1), 0U, "a folder over an empty folder");
	check(!disk_exists("x") && disk_holds_text("empty/in", "x"), "replaced");
	disk_mkdir("y");
	disk_write("y/y", "y", 1U);
	check_status(op_rename(&conn, in_share("y"), in_share("empty"), 1), STATUS_DIRECTORY_NOT_EMPTY,
	    "a folder over a folder that is not empty");
	check(disk_holds_text("y/y", "y") && disk_holds_text("empty/in", "x"), "unchanged");
	disk_write("file", "F", 1U);
	check_status(op_rename(&conn, in_share("y"), in_share("file"), 1), STATUS_OBJECT_NAME_COLLISION, "a folder over a file");
	check_status(op_rename(&conn, in_share("file"), in_share("y"), 1), STATUS_OBJECT_NAME_COLLISION, "a file over a folder");
	check(disk_holds_text("file", "F") && disk_holds_text("y/y", "y"), "unchanged");
	row_end();

	row("rename 5 (case only, and onto itself)");
	disk_write("case.txt", "c", 1U);
	check_status(op_rename(&conn, in_share("case.txt"), in_share("CASE.txt"), 0), 0U, "case without replace");
	check_status(op_list(&conn, folder, &names), 0U, "list");
	check(names_find(&names, "CASE.txt") >= 0 && names_find(&names, "case.txt") < 0, "the new case listed");
	names_free(&names);
	check_status(op_rename(&conn, in_share("CASE.txt"), in_share("Case.txt"), 1), 0U, "case with replace");
	check_status(op_list(&conn, folder, &names), 0U, "list");
	check(names_find(&names, "Case.txt") >= 0, "the new case listed");
	names_free(&names);
	check_status(op_rename(&conn, in_share("Case.txt"), in_share("Case.txt"), 0), 0U, "onto itself");
	check_status(op_rename(&conn, in_share("Case.txt"), in_share("Case.txt"), 1), 0U, "onto itself with replace");
	check(disk_holds_text("Case.txt", "c"), "the file is there");
	row_end();

	row("rename 6 (the source held by another)");
	disk_write("s6", "0000", 4U);
	check_status(op_create(&other, in_share("s6"), SMB_OPEN_READ | SMB_OPEN_WRITE, &held, NULL), 0U, "the other opens it");
	check_status(op_rename(&conn, in_share("s6"), in_share("t6"), 0), 0U, "rename");
	check_status(op_write(&other, &held, 0U, (const uint8_t *)"1111", 4U, NULL), 0U, "the other writes");
	check_status(op_close(&other, &held, NULL), 0U, "and closes");
	check(disk_holds_text("t6", "1111") && !disk_exists("s6"), "into the new name");
	row_end();

	row("rename 7 (a folder with an open file, and into itself)");
	disk_mkdir("f7");
	disk_write("f7/o", "o", 1U);
	check_status(op_create(&other, in_share("f7/o"), SMB_OPEN_READ, &held, NULL), 0U, "the other opens a file inside");
	check_status(op_rename(&conn, in_share("f7"), in_share("g7"), 0), STATUS_ACCESS_DENIED, "rename the folder");
	check(disk_holds_text("f7/o", "o") && !disk_exists("g7"), "unchanged");
	check_status(op_close(&other, &held, NULL), 0U, "closed");
	check_status(op_rename(&conn, in_share("f7"), in_share("f7/sub"), 0), STATUS_SHARING_VIOLATION, "into itself");
	check(disk_holds_text("f7/o", "o"), "unchanged");
	row_end();

	row("rename 8 (a target without a parent, a source that is not)");
	disk_write("s8", "8", 1U);
	status = op_rename(&conn, in_share("s8"), in_share("no/such"), 0);
	check(status == STATUS_OBJECT_PATH_NOT_FOUND || status == STATUS_OBJECT_NAME_NOT_FOUND, "no parent of the target");
	info_line("no parent of the target: %08x", status);
	check(disk_holds_text("s8", "8"), "unchanged");
	status = op_rename(&conn, in_share("nothere"), in_share("s8"), 1);
	check(status == STATUS_OBJECT_PATH_NOT_FOUND || status == STATUS_OBJECT_NAME_NOT_FOUND, "no source");
	info_line("no source: %08x", status);
	check(disk_holds_text("s8", "8"), "unchanged");
	row_end();

	row("rename 9 (a read-only target or source)");
	disk_write("n9", "new", 3U);
	disk_write("r9", "old", 3U);
	memset(&change, 0, sizeof(change));
	change.set = SMB_SET_ATTRIBUTES;
	change.attributes = SMB_ATTRIBUTE_READ_ONLY;
	check_status(op_set_path(&conn, in_share("r9"), &change), 0U, "target made read-only");
	check_status(op_rename(&conn, in_share("n9"), in_share("r9"), 1), 0U, "replaces a read-only target");
	check(disk_holds_text("r9", "new"), "replaced");
	disk_write("m9", "m", 1U);
	check_status(op_set_path(&conn, in_share("m9"), &change), 0U, "source made read-only");
	check_status(op_rename(&conn, in_share("m9"), in_share("k9"), 0), 0U, "a read-only source is renamed");
	check(disk_holds_text("k9", "m") && !disk_exists("m9"), "renamed");
	row_end();

	session_close(&other);
	session_close(&conn);
}

/* What one reader of the atomic rows saw. */
struct tally {
	unsigned long opens;
	unsigned long whole;
	unsigned long mixed;
	unsigned long short_reads;
	unsigned long not_found;
	unsigned long twice_not_found;
	unsigned long other;
};

/* Replacements under readers. */
static void
group_atomic(
	void)
{
	static const unsigned holds[3] = { 0U, 500U, 2000U };
	unsigned at;

	group_folder("atomic");
	for (at = 0U; at < 3U; at++) {
		row("atomic (400 replacements, readers pause %u us)", holds[at]);
		atomic_round(holds[at]);
		row_end();
	}
}

/* One writer and two readers, each with a connection of its own. */
static void
atomic_round(
	unsigned hold)
{
	struct conn conn;
	struct smb_handle handle;
	struct tally tally;
	struct tally total;
	uint8_t *block;
	int stop[2];
	int report[2][2];
	pid_t readers[2];
	uint32_t status;
	unsigned replaced;
	unsigned denied;
	unsigned other;
	unsigned at;
	unsigned reader;
	unsigned tries;
	int state;
	ssize_t got;

	/* The name the readers open exists from the start. */
	block = malloc(65536U);
	if (block == NULL)
		exit(2);
	memset(block, 'a', 65536U);
	disk_write("race", block, 65536U);

	/* The readers stop when the pipe of the writer closes. */
	if (pipe(stop) != 0)
		exit(2);
	for (reader = 0U; reader < 2U; reader++) {
		if (pipe(report[reader]) != 0)
			exit(2);
		(void)fflush(stdout);
		readers[reader] = fork();
		if (readers[reader] == 0) {
			(void)close(stop[1]);
			atomic_reader(stop[0], report[reader][1], hold);
			_exit(failures == 0UL ? 0 : 1);
		}
		(void)close(report[reader][1]);
	}
	(void)close(stop[0]);

	/* The writer replaces the name 400 times. */
	session_open(&conn, 0U, "files");
	replaced = 0U;
	denied = 0U;
	other = 0U;
	for (at = 0U; at < 400U && conn.error == 0; at++) {
		memset(block, 'a' + at % 26U, 65536U);
		status = op_create(&conn, in_share("race.tmp"), SMB_OPEN_WRITE | SMB_OPEN_NEW, &handle, NULL);
		if (status != 0U) {
			check_status(status, 0U, "the temporary file");
			break;
		}
		check_status(op_write(&conn, &handle, 0U, block, 65536U, NULL), 0U, "written");
		check_status(op_close(&conn, &handle, NULL), 0U, "closed");
		for (tries = 0U; tries < 100000U; tries++) {
			status = op_rename(&conn, in_share("race.tmp"), in_share("race"), 1);
			if (status == 0U) {
				replaced++;
				break;
			}
			if (status == STATUS_ACCESS_DENIED) {
				denied++;
				continue;
			}
			other++;
			check_status(status, 0U, "a replacement");
			break;
		}
	}
	session_close(&conn);
	(void)close(stop[1]);

	/* What the readers saw. */
	memset(&total, 0, sizeof(total));
	for (reader = 0U; reader < 2U; reader++) {
		got = read(report[reader][0], &tally, sizeof(tally));
		check(got == (ssize_t)sizeof(tally), "a reader reported");
		(void)close(report[reader][0]);
		(void)waitpid(readers[reader], &state, 0);
		check(WIFEXITED(state) && WEXITSTATUS(state) == 0, "a reader ended well");
		if (got != (ssize_t)sizeof(tally))
			continue;
		total.opens += tally.opens;
		total.whole += tally.whole;
		total.mixed += tally.mixed;
		total.short_reads += tally.short_reads;
		total.not_found += tally.not_found;
		total.twice_not_found += tally.twice_not_found;
		total.other += tally.other;
	}

	/* The counts of the round. */
	info_line("writer: replaced %u, denied %u, other %u", replaced, denied, other);
	info_line("readers: opens %lu, whole %lu, mixed %lu, short %lu, not found %lu (twice %lu), other %lu",
	    total.opens, total.whole, total.mixed, total.short_reads, total.not_found, total.twice_not_found, total.other);
	check(replaced == 400U && other == 0U, "every replacement passed");
	check(total.mixed == 0UL && total.short_reads == 0UL, "no mixed or short content");
	check(total.twice_not_found == 0UL && total.other == 0UL, "a failed open passes at once");
	check(total.whole > 0UL, "the readers read");
	free(block);
}

/* One reader: opens, reads all and closes until told to stop. */
static void
atomic_reader(
	int stop,
	int out,
	unsigned hold)
{
	struct conn conn;
	struct smb_handle handle;
	struct tally tally;
	struct timespec pause;
	uint8_t *block;
	uint32_t status;
	size_t got;
	size_t at;
	char byte;
	ssize_t count;
	ssize_t written;

	/* Its own connection. */
	memset(&tally, 0, sizeof(tally));
	block = malloc(65536U + 1U);
	if (block == NULL)
		_exit(2);
	(void)fcntl(stop, F_SETFL, O_NONBLOCK);
	session_open(&conn, 0U, "files");
	pause.tv_sec = 0;
	pause.tv_nsec = (long)hold * 1000L;

	/* Until the writer closes its end. */
	while (conn.error == 0) {
		count = read(stop, &byte, 1U);
		if (count == 0)
			break;
		tally.opens++;
		status = op_create(&conn, in_share("race"), SMB_OPEN_READ, &handle, NULL);
		if (status == STATUS_OBJECT_NAME_NOT_FOUND) {
			tally.not_found++;
			status = op_create(&conn, in_share("race"), SMB_OPEN_READ, &handle, NULL);
			if (status == STATUS_OBJECT_NAME_NOT_FOUND)
				tally.twice_not_found++;
		}
		if (status != 0U) {
			if (status != STATUS_OBJECT_NAME_NOT_FOUND)
				tally.other++;
			continue;
		}
		if (hold != 0U)
			(void)nanosleep(&pause, NULL);
		got = 0U;
		status = op_read(&conn, &handle, block, 65536U, &got);
		if (status != 0U) {
			tally.other++;
		} else if (got != 65536U) {
			tally.short_reads++;
		} else {
			for (at = 1U; at < 65536U && block[at] == block[0]; at++) {
			}
			if (at == 65536U)
				tally.whole++;
			else
				tally.mixed++;
		}
		status = op_close(&conn, &handle, NULL);
		if (status != 0U)
			tally.other++;
	}
	session_close(&conn);
	written = write(out, &tally, sizeof(tally));
	if (written != (ssize_t)sizeof(tally))
		_exit(2);
	free(block);
}

/* Starts the peer with its pipes. */
static void
peer_start(
	struct peer *peer)
{
	char port[16];
	char secret[NAME_ROOM];
	int to_peer[2];
	int from_peer[2];

	/* Its arguments. */
	(void)snprintf(port, sizeof(port), "%d", samba.port);
	(void)snprintf(secret, sizeof(secret), "%s/private/password", run_directory);
	if (pipe(to_peer) != 0 || pipe(from_peer) != 0)
		exit(2);
	(void)fflush(stdout);
	peer->pid = fork();
	if (peer->pid < 0)
		exit(2);
	if (peer->pid == 0) {
		(void)dup2(to_peer[0], 0);
		(void)dup2(from_peer[1], 1);
		(void)close(to_peer[0]);
		(void)close(to_peer[1]);
		(void)close(from_peer[0]);
		(void)close(from_peer[1]);
		(void)execl("/usr/bin/timeout", "timeout", "60", "/usr/bin/python3", "tests/smb-samba-peer.py",
		    port, secret, (char *)NULL);
		_exit(127);
	}
	(void)close(to_peer[0]);
	(void)close(from_peer[1]);
	peer->input = fdopen(to_peer[1], "w");
	peer->output = fdopen(from_peer[0], "r");
	if (peer->input == NULL || peer->output == NULL)
		exit(2);
}

/* One command of the peer and the line it answers. */
static void
peer_ask(
	struct peer *peer,
	const char *command,
	const char *want)
{
	char line[128];
	char text[NAME_ROOM];
	char *got;

	/* Sent and answered. */
	(void)fprintf(peer->input, "%s\n", command);
	(void)fflush(peer->input);
	got = fgets(line, (int)sizeof(line), peer->output);
	if (got == NULL)
		line[0] = '\0';
	line[strcspn(line, "\n")] = '\0';
	(void)snprintf(text, sizeof(text), "peer %s: %s", command, line);
	check(strcmp(line, want) == 0, text);
}

/* Ends the peer. */
static void
peer_stop(
	struct peer *peer)
{
	int state;

	/* Its input ends, so it stops. */
	(void)fclose(peer->input);
	(void)fclose(peer->output);
	(void)waitpid(peer->pid, &state, 0);
	check(WIFEXITED(state) && WEXITSTATUS(state) == 0, "the peer ended well");
}

/* What the share mode of another refuses. */
static void
group_share(
	void)
{
	struct conn conn;
	struct peer peer;
	struct smb_handle handle;
	struct smb_change change;
	struct smb_info info;
	char command[NAME_ROOM];

	group_folder("share");
	session_open(&conn, 0U, "files");

	row("share 1 (another lets others only read)");
	disk_write("s1", "shared", 6U);
	disk_write("other", "o", 1U);
	peer_start(&peer);
	(void)snprintf(command, sizeof(command), "hold %s\\s1 12019f 1 0", folder);
	peer_ask(&peer, command, "ok");
	check_status(op_create(&conn, in_share("s1"), SMB_OPEN_READ, &handle, NULL), 0U, "open to read");
	check_status(op_close(&conn, &handle, NULL), 0U, "close");
	check_status(op_create(&conn, in_share("s1"), SMB_OPEN_WRITE, &handle, NULL), STATUS_SHARING_VIOLATION, "open to write");
	memset(&change, 0, sizeof(change));
	change.set = SMB_SET_SIZE;
	change.size = 1U;
	check_status(op_set_path(&conn, in_share("s1"), &change), STATUS_SHARING_VIOLATION, "change the size");
	check_status(op_remove(&conn, in_share("s1"), 0), STATUS_SHARING_VIOLATION, "remove");
	check_status(op_rename(&conn, in_share("s1"), in_share("s1b"), 0), STATUS_SHARING_VIOLATION, "rename");
	check_status(op_rename(&conn, in_share("other"), in_share("s1"), 1), STATUS_ACCESS_DENIED, "as a replaced target");
	check(disk_holds_text("s1", "shared") && disk_holds_text("other", "o"), "the disk is as before");
	change_times(&change, 1000000000);
	check_status(op_set_path(&conn, in_share("s1"), &change), 0U, "times alone");
	peer_ask(&peer, "close", "ok");
	peer_stop(&peer);
	row_end();

	row("share 2 (another shares nothing)");
	peer_start(&peer);
	(void)snprintf(command, sizeof(command), "hold %s\\s1 12019f 0 0", folder);
	peer_ask(&peer, command, "ok");
	check_status(op_create(&conn, in_share("s1"), SMB_OPEN_READ, &handle, NULL), STATUS_SHARING_VIOLATION, "open to read");
	check_status(op_look(&conn, in_share("s1"), &info), 0U, "look");
	peer_ask(&peer, "close", "ok");
	peer_stop(&peer);
	row_end();

	session_close(&conn);
}

/* A CREATE that waits for the oplock of another, given up both ways. */
static void
group_oplock(
	const char *label,
	unsigned flags)
{
	struct smb_client_facts facts;
	struct smb_client_reply reply;
	struct conn conn;
	struct peer peer;
	struct smb_handle handle;
	char command[NAME_ROOM];
	uint32_t id;
	int queued;
	int result;

	group_folder("oplock");
	session_open(&conn, flags, "files");
	smb_client_facts(conn.link.client, &facts);

	row("share 3 (cancel of a waiting open, %s)", label);
	info_line("signing %u, encrypted %d", facts.signing, facts.encrypted);
	disk_write("o", "oplock", 6U);
	peer_start(&peer);
	(void)snprintf(command, sizeof(command), "hold %s\\o 12019f 7 9", folder);
	peer_ask(&peer, command, "ok");
	queued = smb_client_create(conn.link.client, conn.tree, in_share("o"), SMB_OPEN_READ, 0U, &id);
	check(queued == 0, "queued");
	result = pump(&conn, id, 1000U, &reply);
	check(result == 0, "it waits");
	smb_client_cancel(conn.link.client, id);
	result = pump(&conn, id, 5000U, &reply);
	check(result == 1, "an answer after the CANCEL");
	if (result == 1)
		check_status(reply.status, STATUS_CANCELLED, "cancelled");
	check_status(op_echo(&conn), 0U, "the connection lives");
	peer_ask(&peer, "close", "ok");
	peer_stop(&peer);
	row_end();

	row("share 4 (a waiting open abandoned, %s)", label);
	disk_write("o2", "oplock", 6U);
	disk_write("x", "x", 1U);
	peer_start(&peer);
	(void)snprintf(command, sizeof(command), "hold %s\\o2 12019f 7 9", folder);
	peer_ask(&peer, command, "ok");
	queued = smb_client_create(conn.link.client, conn.tree, in_share("o2"), SMB_OPEN_READ, 0U, &id);
	check(queued == 0, "queued");
	result = pump(&conn, id, 1000U, &reply);
	check(result == 0, "it waits");
	smb_client_abandon(conn.link.client, id);
	result = pump(&conn, id, 2000U, &reply);
	check(result == 0, "no reply is given");
	peer_ask(&peer, "close", "ok");
	peer_stop(&peer);
	result = pump(&conn, id, 1000U, &reply);
	check(result == 0, "no reply is given after");
	check_status(op_create(&conn, in_share("o2"), SMB_OPEN_READ, &handle, NULL), 0U, "it opens now");
	check_status(op_close(&conn, &handle, NULL), 0U, "closed");
	check_status(op_rename(&conn, in_share("x"), in_share("o2"), 1), 0U, "no handle of the abandoned open is left");
	check(disk_holds_text("o2", "x"), "replaced");
	row_end();

	session_close(&conn);
}

/* Connections cut in the middle of requests. */
static void
group_cut(
	const char *script,
	const char *globals,
	const char *shares)
{
	/* Each row has its own connections. */
	group_folder("cut");
	cut_writes();
	cut_requests();
	cut_silent();
	cut_restart(script, globals, shares);
}

/* Eight writes of 1 MiB sent, their answers never read. */
static void
cut_writes(
	void)
{
	struct conn conn;
	struct conn again;
	struct smb_handle handle;
	uint8_t *data;
	uint8_t *back;
	struct timespec pause;
	size_t part;
	size_t block;
	size_t at;
	size_t newest;
	size_t got;
	uint32_t id;
	FILE *file;
	unsigned whole_new;
	unsigned whole_old;
	unsigned partial;
	int queued;

	row("cut 1 (a connection cut while writing)");
	data = malloc(8U * BLOCK);
	back = malloc(8U * BLOCK + 1U);
	if (data == NULL || back == NULL)
		exit(2);
	memset(data, 'o', 8U * BLOCK);
	disk_write("c1", data, 8U * BLOCK);
	memset(data, 'n', 8U * BLOCK);
	session_open(&conn, 0U, "files");
	check_status(op_create(&conn, in_share("c1"), SMB_OPEN_WRITE, &handle, NULL), 0U, "open");
	for (block = 0U; block < 8U; block++) {
		part = BLOCK;
		queued = smb_client_write(conn.link.client, &handle, block * BLOCK, data, &part, &id);
		check(queued == 0 && part == BLOCK, "a write of 1 MiB queued");
		link_flush(&conn.link);
	}
	session_close(&conn);
	pause.tv_sec = 1;
	pause.tv_nsec = 0;
	(void)nanosleep(&pause, NULL);

	/* Another connection finds the file whole in its size. */
	session_open(&again, 0U, "files");
	file = fopen(disk("c1"), "rb");
	check(file != NULL, "the file is there");
	got = 0U;
	if (file != NULL) {
		got = fread(back, 1U, 8U * BLOCK + 1U, file);
		(void)fclose(file);
	}
	check(got == 8U * BLOCK, "its size");
	whole_new = 0U;
	whole_old = 0U;
	partial = 0U;
	for (block = 0U; block < 8U && got == 8U * BLOCK; block++) {
		const uint8_t *start = back + block * BLOCK;

		for (newest = 0U; newest < BLOCK && start[newest] == 'n'; newest++) {
		}
		for (at = newest; at < BLOCK && start[at] == 'o'; at++) {
		}
		check(at == BLOCK, "new then old, nothing else");
		if (newest == BLOCK)
			whole_new++;
		else if (newest == 0U)
			whole_old++;
		else
			partial++;
	}
	info_line("blocks: new %u, old %u, partly %u", whole_new, whole_old, partial);
	check_status(op_remove(&again, in_share("c1"), 0), 0U, "removed");
	session_close(&again);
	free(data);
	free(back);
	row_end();
}

/* The connection closed at once after a removal or a replacement. */
static void
cut_requests(
	void)
{
	struct conn conn;
	struct timespec pause;
	char name[64];
	char target[64];
	unsigned at;
	unsigned removed;
	unsigned kept;
	unsigned done;
	unsigned not_done;
	uint32_t id;
	int queued;
	int good;

	row("cut 2 (removals and replacements cut at once, 200 each)");
	removed = 0U;
	kept = 0U;
	done = 0U;
	not_done = 0U;
	pause.tv_sec = 0;
	pause.tv_nsec = 20000000;
	for (at = 0U; at < 200U; at++) {
		(void)snprintf(name, sizeof(name), "r%u", at);
		disk_write(name, "AAAA", 4U);
		session_open(&conn, 0U, "files");
		queued = smb_client_remove(conn.link.client, conn.tree, in_share(name), 0, &id);
		check(queued == 0, "a removal queued");
		link_flush(&conn.link);
		session_close(&conn);
		(void)nanosleep(&pause, NULL);
		if (!disk_exists(name)) {
			removed++;
		} else if (disk_holds_text(name, "AAAA")) {
			kept++;
		} else {
			check(0, "a removal left something else (STOP)");
		}

		(void)snprintf(name, sizeof(name), "s%u", at);
		(void)snprintf(target, sizeof(target), "t%u", at);
		disk_write(name, "SSSS", 4U);
		disk_write(target, "TTTT", 4U);
		session_open(&conn, 0U, "files");
		queued = smb_client_rename(conn.link.client, conn.tree, in_share(name), in_share(target), 1, &id);
		check(queued == 0, "a replacement queued");
		link_flush(&conn.link);
		session_close(&conn);
		(void)nanosleep(&pause, NULL);
		if (!disk_exists(name) && disk_holds_text(target, "SSSS")) {
			done++;
		} else if (disk_holds_text(name, "SSSS") && disk_holds_text(target, "TTTT")) {
			not_done++;
		} else {
			check(0, "a replacement left something else (STOP)");
		}
	}

	/* Nothing changes into a third state later. */
	pause.tv_sec = 1;
	pause.tv_nsec = 0;
	(void)nanosleep(&pause, NULL);
	good = 1;
	for (at = 0U; at < 200U; at++) {
		(void)snprintf(name, sizeof(name), "r%u", at);
		if (disk_exists(name) && !disk_holds_text(name, "AAAA"))
			good = 0;
		(void)snprintf(name, sizeof(name), "s%u", at);
		(void)snprintf(target, sizeof(target), "t%u", at);
		if (!((!disk_exists(name) && disk_holds_text(target, "SSSS")) ||
		    (disk_holds_text(name, "SSSS") && disk_holds_text(target, "TTTT"))))
			good = 0;
	}
	check(good, "every state is before or after (STOP)");
	info_line("removals: done %u, not done %u; replacements: done %u, not done %u", removed, kept, done, not_done);
	row_end();
}

/* A connection that goes silent with a handle open, and the one that takes its place. */
static void
cut_silent(
	void)
{
	struct smb_client_options options;
	struct smb_client_facts facts;
	struct conn silent;
	struct conn second;
	struct conn third;
	struct smb_handle handle;
	uint32_t status;
	int error;

	row("cut 3 (a silent connection and previous_session)");
	session_open(&silent, 0U, "files");
	check_status(op_put(&silent, in_share("lost"), (const uint8_t *)"old", 3U), 0U, "made");
	check_status(op_create(&silent, in_share("lost"), SMB_OPEN_WRITE, &handle, NULL), 0U, "held open");
	smb_client_facts(silent.link.client, &facts);
	session_open(&second, 0U, "files");
	check_status(op_put(&second, in_share("lost.tmp"), (const uint8_t *)"new", 3U), 0U, "the new content");
	check_status(op_rename(&second, in_share("lost.tmp"), in_share("lost"), 1), STATUS_ACCESS_DENIED, "replace while held");
	options_account(&options);
	options.previous_session = facts.session;
	error = session_try(&third, &options);
	check(error == 0, "signed in with previous_session");
	if (error == 0) {
		check_status(tree_open(&third, "files"), 0U, "tree");
		check_status(op_rename(&third, in_share("lost.tmp"), in_share("lost"), 1), 0U, "the replacement passes at once");
		check(disk_holds_text("lost", "new"), "replaced");
	}

	/* The silent one finds its session gone. */
	status = op_echo(&silent);
	check(status == DEAD, "its next request ends the connection");
	info_line("the old connection ended with errno %d, reason %d", silent.error, (int)reason_of(&silent, NULL));
	session_close(&third);
	session_close(&second);
	session_close(&silent);
	row_end();
}

/* Samba stopped and started while a file is held. */
static void
cut_restart(
	const char *script,
	const char *globals,
	const char *shares)
{
	struct conn conn;
	struct conn again;
	struct smb_handle handle;
	char command[NAME_ROOM * 4U];
	uint8_t *data;
	uint8_t *back;
	size_t got;
	uint32_t status;
	int result;

	row("cut 4 (Samba stopped and started again)");
	data = malloc(BLOCK);
	back = malloc(BLOCK + 1U);
	if (data == NULL || back == NULL)
		exit(2);
	pattern_fill(data, BLOCK);
	session_open(&conn, 0U, "files");
	check_status(op_create(&conn, in_share("c4"), SMB_OPEN_WRITE | SMB_OPEN_NEW, &handle, NULL), 0U, "made");
	check_status(op_write(&conn, &handle, 0U, data, BLOCK, NULL), 0U, "written");
	check_status(op_flush(&conn, &handle), 0U, "flushed");

	/* Stopped and started on the same port. */
	(void)snprintf(command, sizeof(command), "timeout 30 sh '%s' stop '%s' && timeout 30 sh '%s' start '%s' %d '%s' '%s'",
	    script, run_directory, script, run_directory, samba.port, globals, shares);
	result = system(command);
	check(result == 0, "Samba stopped and started");

	/* The old connection ends; a new one finds the file whole. */
	status = op_echo(&conn);
	check(status == DEAD, "the old connection has ended");
	info_line("the old connection ended with errno %d, reason %d", conn.error, (int)reason_of(&conn, NULL));
	check(conn.error == ENOTCONN || conn.error == EPROTO || conn.error == EPIPE, "by an end of the connection");
	session_close(&conn);
	session_open(&again, 0U, "files");
	check_status(op_create(&again, in_share("c4"), SMB_OPEN_READ, &handle, NULL), 0U, "opened");
	got = 0U;
	check_status(op_read(&again, &handle, back, BLOCK + 1U, &got), 0U, "read");
	check(got == BLOCK && memcmp(back, data, BLOCK) == 0, "the content is whole");
	check_status(op_close(&again, &handle, NULL), 0U, "closed");
	session_close(&again);
	free(data);
	free(back);
	row_end();
}

/* A small share filled up (4 MiB, the share "small"). */
static void
group_full(
	void)
{
	struct conn conn;
	struct smb_handle handle;
	struct smb_handle other;
	struct smb_change change;
	struct smb_info info;
	struct smb_space space;
	uint8_t *data;
	size_t done;
	size_t acked;
	unsigned at;
	uint32_t status;

	data = malloc(3000000U);
	if (data == NULL)
		exit(2);
	pattern_fill(data, 3000000U);
	session_open(&conn, 0U, "small");

	row("full 1 (the second file fills the disk)");
	check_status(op_put(&conn, "a", data, 3000000U), 0U, "3 MB");
	check_status(op_create(&conn, "b", SMB_OPEN_WRITE | SMB_OPEN_NEW, &handle, NULL), 0U, "the second");
	acked = 0U;
	status = 0U;
	for (at = 0U; at < 8U && status == 0U; at++) {
		done = 0U;
		status = op_write(&conn, &handle, acked, data, BLOCK, &done);
		acked += done;
	}
	check_status(status, STATUS_DISK_FULL, "full");
	check_status(op_flush(&conn, &handle), 0U, "flush");
	check_status(op_close(&conn, &handle, NULL), 0U, "close");
	check_status(op_look(&conn, "b", &info), 0U, "look");
	check(info.size >= acked, "what was acknowledged is there");
	info_line("acknowledged %zu, size on the disk %llu", acked, (unsigned long long)info.size);
	row_end();

	row("full 2 (on the full disk)");
	check_status(op_space(&conn, &space), 0U, "space");
	info_line("free %llu of %llu", (unsigned long long)space.free, (unsigned long long)space.total);
	check(space.free == 0U, "no room left");
	check_status(op_create(&conn, "a", SMB_OPEN_WRITE, &other, NULL), 0U, "open the first");
	check_status(op_write(&conn, &other, 0U, (const uint8_t *)"over", 4U, NULL), 0U, "overwrite inside");
	check_status(op_put(&conn, "e", NULL, 0U), 0U, "an empty file");
	check_status(op_rename(&conn, "e", "b", 1), 0U, "a replacement");
	memset(&change, 0, sizeof(change));
	change.set = SMB_SET_SIZE;
	change.size = 0U;
	check_status(op_set(&conn, &other, &change), 0U, "truncate to 0");
	check_status(op_close(&conn, &other, NULL), 0U, "close");
	check_status(op_space(&conn, &space), 0U, "space");
	info_line("free %llu after", (unsigned long long)space.free);
	check(space.free > 0U, "room again");
	check_status(op_remove(&conn, "a", 0), 0U, "remove");
	check_status(op_remove(&conn, "b", 0), 0U, "remove");
	row_end();
	session_close(&conn);
	free(data);
}

/* Strict allocation makes a large size fail at once. */
static void
group_strict(
	void)
{
	struct conn conn;
	struct smb_handle handle;
	struct smb_change change;
	struct smb_info info;

	session_open(&conn, 0U, "small");
	row("full 3 (strict allocate and a size larger than the disk)");
	check_status(op_put(&conn, "s", (const uint8_t *)"0123456789", 10U), 0U, "made");
	check_status(op_create(&conn, "s", SMB_OPEN_WRITE, &handle, NULL), 0U, "open");
	memset(&change, 0, sizeof(change));
	change.set = SMB_SET_SIZE;
	change.size = 64U * BLOCK;
	check_status(op_set(&conn, &handle, &change), STATUS_DISK_FULL, "too large");
	check_status(op_close(&conn, &handle, NULL), 0U, "close");
	check_status(op_look(&conn, "s", &info), 0U, "look");
	check(info.size == 10U, "the size is as before");
	check_status(op_remove(&conn, "s", 0), 0U, "remove");
	row_end();
	session_close(&conn);
}
