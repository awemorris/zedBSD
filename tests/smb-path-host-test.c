/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the SMB client's requests that name a path and of the
 * listing of a folder: look, set_path, remove, rename, space, list,
 * list_next and smb_list_entry, their compounds, and the credits a compound
 * needs, against tests/smb-server-fake.py.
 *
 *   smb-path-host-test SERVER.py DIRECTORY
 *
 * The values it expects come from MS-SMB2 2.2.33 to 2.2.40, MS-FSCC 2.4 and
 * 2.5, MS-ERREF and what the file system of the server's share says.
 */

#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#include "tests/smb-client-link.h"
#include "userland/base/libsmbclient/smb-wire.h"

/* The statuses the checks expect (MS-ERREF). */
#define STATUS_INVALID_PARAMETER	0xc000000dU
#define STATUS_DENIED			0xc0000022U
#define STATUS_NOT_FOUND		0xc0000034U
#define STATUS_COLLISION		0xc0000035U
#define STATUS_PATH_NOT_FOUND		0xc000003aU
#define STATUS_IS_FOLDER		0xc00000baU
#define STATUS_NOT_EMPTY		0xc0000101U
#define STATUS_NOT_FOLDER		0xc0000103U
#define STATUS_CANNOT_DELETE		0xc0000121U

/* The room of a full path of a file of the share, and of a name of an entry. */
#define SHARE_ROOM			(3U * PATH_ROOM)
#define NAME_ROOM			256U

/* The most entries a listing of a test may give. */
#define ENTRIES_MAX			110000U

/* The fixed part of an entry of a listing, before its name (MS-FSCC 2.4.17). */
#define ENTRY_HEAD			104U

/* The entries of the large virtual folder. */
#define MANY				100000U

/* What a listing gave: the names and facts of its entries, and how it ended. */
struct listing {
	char (*names)[NAME_ROOM];
	struct smb_info *infos;
	size_t count;
	size_t room;
	size_t skipped;
	uint32_t status;
	int had_handle;
	unsigned answers;
};

/* The folder of the share the running test works in, the same as a path of the share, and on the disk. */
static char folder[PATH_ROOM];
static char local_folder[SHARE_ROOM];

/* The number of the next test folder. */
static unsigned folders;

static int session_start(struct server *server, struct link *link, const char *const *server_options, const struct smb_client_options *options, uint32_t *tree);
static void session_end(struct server *server, struct link *link);
static void folder_start(const char *name);
static const char *in_folder(const char *name);
static const char *local_path(const char *name);
static void file_make(const char *name, size_t size, mode_t mode);
static void folder_make(const char *name);
static void link_make(const char *name, const char *target);
static int exists(const char *name);
static int answer_take(struct link *link, uint32_t id, enum smb_reply_type type, struct smb_client_reply *reply);
static int look_ask(struct link *link, uint32_t tree, const char *path, struct smb_client_reply *reply);
static int set_path_ask(struct link *link, uint32_t tree, const char *path, const struct smb_change *change, struct smb_client_reply *reply);
static int remove_ask(struct link *link, uint32_t tree, const char *path, int is_folder, struct smb_client_reply *reply);
static int rename_ask(struct link *link, uint32_t tree, const char *from, const char *to, int replace, struct smb_client_reply *reply);
static int space_ask(struct link *link, uint32_t tree, struct smb_client_reply *reply);
static int list_ask(struct link *link, uint32_t tree, const char *path, struct smb_client_reply *reply);
static int list_next_ask(struct link *link, const struct smb_handle *handle, struct smb_client_reply *reply);
static int close_ask(struct link *link, const struct smb_handle *handle, struct smb_client_reply *reply);
static int list_collect(struct link *link, uint32_t tree, const char *path, struct listing *listing);
static int entries_take(struct listing *listing, const uint8_t *data, size_t size);
static void listing_free(struct listing *listing);
static const struct smb_info *listing_find(const struct listing *listing, const char *name);
static int drain(struct link *link);
static int echo_ok(struct link *link);
static void time_check(const struct timespec *got, const struct timespec *want, const char *what);
static void look_check(const struct smb_info *info, const char *name, const char *what);
static void representatives(struct link *link, uint32_t tree);
static void representative(struct link *link, uint32_t tree, unsigned which);
static void entry_put(uint8_t *entry, uint32_t next, const uint16_t *units, size_t count, uint32_t attributes, uint32_t tag, uint64_t number);
static void entry_name(uint8_t *entry, const char *name);
static void test_look(void);
static void test_look_handle(void);
static void test_set_path(void);
static void test_remove(void);
static void test_rename(void);
static void test_space(void);
static void test_list(void);
static void test_list_many(void);
static void test_reparse(void);
static void test_arguments(void);
static void test_variants(void);
static void test_closing(void);
static void test_credits(void);
static void test_hunger(void);
static void test_abandon(void);
static void test_entries(void);
static void test_entry_boundaries(void);
static void test_entry_random(void);
static void test_answers(void);

/*
 * Runs every group of checks and reports how they went.
 */
int
main(
	int argc,
	char **argv)
{
	int written;

	/* Takes the server's script and the directory of the run. */
	if (argc != 3) {
		fprintf(stderr, "usage: smb-path-host-test SERVER.py DIRECTORY\n");
		return 2;
	}

	/* Takes where to run. */
	server_script = argv[1];
	directory = argv[2];

	/* A share of this run only, so that nothing of an earlier run is in the way. */
	written = snprintf(share_option, sizeof(share_option), "data=%s/share-%ld", directory, (long)getpid());
	if (written < 0 || (size_t)written >= sizeof(share_option))
		return 2;
	(void)mkdir(share_option + 5, 0700);

	/* A server that closed must not end the test with a signal. */
	(void)signal(SIGPIPE, SIG_IGN);
	setvbuf(stdout, NULL, _IONBF, 0);
	srand(1);

	/* The groups that need no server. */
	test_entries();
	test_entry_boundaries();
	test_entry_random();
	test_answers();

	/* The requests against the server. */
	test_look();
	test_look_handle();
	test_set_path();
	test_remove();
	test_rename();
	test_space();
	test_list();
	test_list_many();
	test_reparse();
	test_arguments();
	test_variants();
	test_closing();
	test_credits();
	test_hunger();
	test_abandon();

	/* Tells how it went. */
	printf("smb-path: %lu checks, %lu failures, %u servers\n", checks, failures, servers);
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

/* Makes a new folder of the share for a test, and names it in the context. */
static void
folder_start(
	const char *name)
{
	/* A number keeps two tests of the same name apart. */
	folders++;
	(void)snprintf(context, sizeof(context), "%s", name);
	(void)snprintf(folder, sizeof(folder), "%s-%u", name, folders);
	(void)snprintf(local_folder, sizeof(local_folder), "%s/%s", share_option + 5, folder);
	(void)mkdir(local_folder, 0700);
}

/* A path of the share inside the folder of the test; a ring of buffers, so that two can be passed at once. */
static const char *
in_folder(
	const char *name)
{
	static char paths[4][SHARE_ROOM];
	static unsigned turn;
	char *path;

	/* The next buffer of the ring. */
	turn = (turn + 1U) % 4U;
	path = paths[turn];
	(void)snprintf(path, SHARE_ROOM, "%s/%s", folder, name);

	/* Succeeded. */
	return path;
}

/* The same on the disk of the server. */
static const char *
local_path(
	const char *name)
{
	static char paths[4][SHARE_ROOM + PATH_ROOM];
	static unsigned turn;
	char *path;

	/* The next buffer of the ring. */
	turn = (turn + 1U) % 4U;
	path = paths[turn];
	(void)snprintf(path, sizeof(paths[0]), "%s/%s", local_folder, name);

	/* Succeeded. */
	return path;
}

/* Writes a file of the folder of the test from outside the protocol. */
static void
file_make(
	const char *name,
	size_t size,
	mode_t mode)
{
	FILE *file;
	size_t index;

	/* A new file of bytes. */
	file = fopen(local_path(name), "wb");
	check(file != NULL, "a file is made");
	if (file == NULL)
		return;
	for (index = 0U; index < size; index++)
		(void)fputc((int)(index & 0xffU), file);
	(void)fclose(file);
	(void)chmod(local_path(name), mode);
}

/* Makes a folder of the folder of the test. */
static void
folder_make(
	const char *name)
{
	/* It is new. */
	check(mkdir(local_path(name), 0700) == 0, "a folder is made");
}

/* Makes a symbolic link in the folder of the test. */
static void
link_make(
	const char *name,
	const char *target)
{
	/* It is new. */
	check(symlink(target, local_path(name)) == 0, "a link is made");
}

/* Whether a name of the folder of the test is on the disk, links not followed. */
static int
exists(
	const char *name)
{
	struct stat status;
	int missing;

	/* Looks at the name itself. */
	missing = lstat(local_path(name), &status);
	if (missing != 0)
		return 0;

	/* It is there. */
	return 1;
}

/* Waits for the answer of a queued request and checks its form. */
static int
answer_take(
	struct link *link,
	uint32_t id,
	enum smb_reply_type type,
	struct smb_client_reply *reply)
{
	int error;

	/* Its answer. */
	error = link_run(link, id, reply);
	if (error != 0)
		return error;
	check(reply->type == type && reply->error == 0, "a reply of the request");

	/* Succeeded. */
	return 0;
}

/* Queues a look and takes its answer.  Returns what queuing or running returned. */
static int
look_ask(
	struct link *link,
	uint32_t tree,
	const char *path,
	struct smb_client_reply *reply)
{
	uint32_t id;
	int error;

	/* Queues it. */
	error = smb_client_look(link->client, tree, path, &id);
	if (error != 0)
		return error;

	/* Its answer. */
	error = answer_take(link, id, SMB_REPLY_LOOK, reply);
	return error;
}

/* Queues a change of a path and takes its answer. */
static int
set_path_ask(
	struct link *link,
	uint32_t tree,
	const char *path,
	const struct smb_change *change,
	struct smb_client_reply *reply)
{
	uint32_t id;
	int error;

	/* Queues it. */
	error = smb_client_set_path(link->client, tree, path, change, &id);
	if (error != 0)
		return error;

	/* Its answer. */
	error = answer_take(link, id, SMB_REPLY_SET, reply);
	return error;
}

/* Queues a removal and takes its answer. */
static int
remove_ask(
	struct link *link,
	uint32_t tree,
	const char *path,
	int is_folder,
	struct smb_client_reply *reply)
{
	uint32_t id;
	int error;

	/* Queues it. */
	error = smb_client_remove(link->client, tree, path, is_folder, &id);
	if (error != 0)
		return error;

	/* Its answer. */
	error = answer_take(link, id, SMB_REPLY_REMOVE, reply);
	return error;
}

/* Queues a rename and takes its answer. */
static int
rename_ask(
	struct link *link,
	uint32_t tree,
	const char *from,
	const char *to,
	int replace,
	struct smb_client_reply *reply)
{
	uint32_t id;
	int error;

	/* Queues it. */
	error = smb_client_rename(link->client, tree, from, to, replace, &id);
	if (error != 0)
		return error;

	/* Its answer. */
	error = answer_take(link, id, SMB_REPLY_RENAME, reply);
	return error;
}

/* Queues a question for the room of the share and takes its answer. */
static int
space_ask(
	struct link *link,
	uint32_t tree,
	struct smb_client_reply *reply)
{
	uint32_t id;
	int error;

	/* Queues it. */
	error = smb_client_space(link->client, tree, &id);
	if (error != 0)
		return error;

	/* Its answer. */
	error = answer_take(link, id, SMB_REPLY_SPACE, reply);
	return error;
}

/* Queues the opening of a listing and takes its answer; the data stays until the next call. */
static int
list_ask(
	struct link *link,
	uint32_t tree,
	const char *path,
	struct smb_client_reply *reply)
{
	uint32_t id;
	int error;

	/* Queues it. */
	error = smb_client_list(link->client, tree, path, &id);
	if (error != 0)
		return error;

	/* Its answer. */
	error = answer_take(link, id, SMB_REPLY_LIST, reply);
	return error;
}

/* Queues the next entries of a listing and takes their answer. */
static int
list_next_ask(
	struct link *link,
	const struct smb_handle *handle,
	struct smb_client_reply *reply)
{
	uint32_t id;
	int error;

	/* Queues it. */
	error = smb_client_list_next(link->client, handle, &id);
	if (error != 0)
		return error;

	/* Its answer. */
	error = answer_take(link, id, SMB_REPLY_LIST, reply);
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
	error = answer_take(link, id, SMB_REPLY_CLOSE, reply);
	return error;
}

/*
 * Reads a whole folder and closes it.  Returns 0, the error of a request, or
 * EPROTO for an entry that is not in its form; listing->status is that of the
 * listing.
 */
static int
list_collect(
	struct link *link,
	uint32_t tree,
	const char *path,
	struct listing *listing)
{
	struct smb_client_reply reply;
	struct smb_client_reply closed;
	struct smb_handle handle;
	int error;
	int result;

	/* Opens it. */
	memset(listing, 0, sizeof(*listing));
	memset(&handle, 0, sizeof(handle));
	error = list_ask(link, tree, path, &reply);
	if (error != 0)
		return error;

	/* The handle to close, whatever the status says. */
	listing->had_handle = reply.has_handle;
	if (reply.has_handle)
		handle = reply.handle;

	/* Takes the entries until the end. */
	result = 0;
	for (;;) {
		listing->answers++;
		listing->status = reply.status;
		if (reply.status != 0U)
			break;
		if (reply.end) {
			check(reply.size == 0U && reply.data == NULL, "the end has no data");
			break;
		}

		/* The entries of this answer. */
		result = entries_take(listing, reply.data, reply.size);
		if (result != 0)
			break;

		/* The next ones. */
		error = list_next_ask(link, &handle, &reply);
		if (error != 0)
			return error;
		check(reply.has_handle == 0, "the next entries bring no handle");
	}

	/* Closes what the listing opened. */
	if (listing->had_handle) {
		error = close_ask(link, &handle, &closed);
		check(error == 0 && closed.status == 0U, "the listing is closed");
	}

	/* Succeeded. */
	return result;
}

/* Adds the entries of one answer to the listing.  Returns 0 or EPROTO. */
static int
entries_take(
	struct listing *listing,
	const uint8_t *data,
	size_t size)
{
	struct smb_info info;
	char name[NAME_ROOM];
	size_t offset;
	int error;

	/* One entry after another. */
	offset = 0U;
	for (;;) {
		error = smb_list_entry(data, size, &offset, name, &info, &listing->skipped);
		if (error == EAGAIN)
			return 0;
		if (error != 0)
			return error;

		/* Room for one more. */
		if (listing->count == listing->room) {
			listing->room = 2U * listing->room + 16U;
			if (listing->room > 2U * ENTRIES_MAX)
				exit(2);
			listing->names = realloc(listing->names, listing->room * sizeof(listing->names[0]));
			listing->infos = realloc(listing->infos, listing->room * sizeof(listing->infos[0]));
			if (listing->names == NULL || listing->infos == NULL)
				exit(2);
		}

		/* Keeps the name and the facts. */
		memcpy(listing->names[listing->count], name, strlen(name) + 1U);
		listing->infos[listing->count] = info;
		listing->count++;
	}
}

/* Frees what a listing kept. */
static void
listing_free(
	struct listing *listing)
{
	/* Both lists. */
	free(listing->names);
	free(listing->infos);
}

/* The facts of the entry of that name, or NULL. */
static const struct smb_info *
listing_find(
	const struct listing *listing,
	const char *name)
{
	size_t index;
	int different;

	/* Looks at every entry. */
	for (index = 0U; index < listing->count; index++) {
		different = strcmp(listing->names[index], name);
		if (different == 0)
			return &listing->infos[index];
	}

	/* No such entry. */
	return NULL;
}

/* Takes what comes until nothing is on its way; no answer may be given.  Returns 0 or the error the connection ends with. */
static int
drain(
	struct link *link)
{
	struct smb_client_reply reply;
	time_t deadline;
	time_t now;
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
		if (error != EAGAIN)
			return error;

		/* Sends what was queued, and stops when there is nothing left. */
		link_flush(link);
		(void)smb_client_output(link->client, &size);
		if (link->client->pending_count == 0U && link->client->closing_count == 0U && size == 0U)
			return 0;
		now = time(NULL);
		if (now > deadline) {
			check(0, "the engine settles");
			return ETIMEDOUT;
		}
		if (link->have == 0U) {
			error = link_read(link);
			if (error != 0)
				return error;
		}

		/* The client takes a piece of it. */
		link_feed(link);
	}
}

/* Whether the connection still answers an ECHO. */
static int
echo_ok(
	struct link *link)
{
	struct smb_client_reply reply;
	uint32_t id;
	int error;

	/* Queues it and takes its answer. */
	error = smb_client_echo(link->client, &id);
	if (error != 0)
		return 0;
	error = link_run(link, id, &reply);
	if (error != 0 || reply.type != SMB_REPLY_ECHO || reply.status != 0U)
		return 0;

	/* Succeeded. */
	return 1;
}

/* Checks a time of the server, kept in steps of 100 ns, against the one of the disk. */
static void
time_check(
	const struct timespec *got,
	const struct timespec *want,
	const char *what)
{
	/* The seconds, and the nanoseconds cut to 100. */
	check(got->tv_sec == want->tv_sec && got->tv_nsec == want->tv_nsec / 100L * 100L, what);
}

/* Checks the facts a look or an entry gave for a name of the folder of the test against lstat. */
static void
look_check(
	const struct smb_info *info,
	const char *name,
	const char *what)
{
	struct stat status;
	uint32_t attributes;
	uint64_t size;

	/* What the disk says. */
	check(lstat(local_path(name), &status) == 0, what);

	/* The kind, the attributes and the size. */
	attributes = SMB_ATTRIBUTE_ARCHIVE;
	size = (uint64_t)status.st_size;
	if (S_ISDIR(status.st_mode)) {
		attributes = SMB_ATTRIBUTE_DIRECTORY;
		size = 0U;
	}
	if ((status.st_mode & 0222) == 0)
		attributes |= SMB_ATTRIBUTE_READ_ONLY;
	check(info->attributes == attributes, what);
	check(info->size == size, what);
	check(info->allocation == (uint64_t)status.st_blocks * 512U, what);

	/* The inode is the file's id, and the four times. */
	check((info->have & SMB_INFO_ID) != 0U && info->file_id == (uint64_t)status.st_ino, what);
	time_check(&info->created, &status.st_ctim, what);
	time_check(&info->changed, &status.st_ctim, what);
	time_check(&info->accessed, &status.st_atim, what);
	time_check(&info->modified, &status.st_mtim, what);
}

/* The facts of an open file, which stay told when its name is gone. */
static void
test_look_handle(void)
{
	struct smb_client_options options;
	struct smb_client_reply reply;
	struct smb_client_reply named;
	struct smb_handle handle;
	struct server server;
	struct link link;
	uint32_t tree;
	uint32_t id;
	uint64_t number;
	unsigned before;
	int error;

	/* Opens a file to read, as a caller that asks about it would. */
	folder_start("look-handle");
	file_make("file", 1U, 0600);
	options_default(&options);
	error = session_start(&server, &link, NULL, &options, &tree);
	if (error != 0) {
		session_end(&server, &link);
		return;
	}
	error = smb_client_create(link.client, tree, in_folder("file"), SMB_OPEN_READ, 0U, &id);
	check(error == 0, "open");
	error = link_run(&link, id, &reply);
	check(error == 0 && reply.status == 0U && reply.has_handle == 1, "opened");
	handle = reply.handle;

	/* One QUERY_INFO alone, with the same facts as a look at the name. */
	before = log_count(&server, "request 1 CREATE ");
	error = smb_client_look_handle(link.client, &handle, &id);
	check(error == 0, "asked of the handle");
	error = answer_take(&link, id, SMB_REPLY_LOOK, &reply);
	check(error == 0 && reply.status == 0U && reply.has_handle == 0, "the handle's facts");
	check(reply.info.kind == SMB_KIND_FILE && reply.info.size == 1U, "a file of one byte");
	check(log_count(&server, "request 1 CREATE ") == before, "no name was opened");
	error = look_ask(&link, tree, in_folder("file"), &named);
	check(error == 0 && named.status == 0U, "look at the name");
	check((reply.info.have & SMB_INFO_ID) != 0U && reply.info.file_id == named.info.file_id, "the same file");

	/* The name removed while the handle is open, the handle still tells the file. */
	number = reply.info.file_id;
	error = remove_ask(&link, tree, in_folder("file"), 0, &named);
	check(error == 0 && named.status == 0U, "removed");
	error = smb_client_look_handle(link.client, &handle, &id);
	check(error == 0, "asked of the handle again");
	error = answer_take(&link, id, SMB_REPLY_LOOK, &reply);
	check(error == 0 && reply.status == 0U && reply.info.file_id == number && reply.info.size == 1U, "told when the name is removed");

	/* The arguments it needs. */
	check(smb_client_look_handle(link.client, NULL, &id) == EINVAL, "no handle");
	check(smb_client_look_handle(link.client, &handle, NULL) == EINVAL, "no id");
	error = close_ask(&link, &handle, &reply);
	check(error == 0 && reply.status == 0U, "closed");
	handle.tree = tree + 1000U;
	check(smb_client_look_handle(link.client, &handle, &id) == EINVAL, "no such tree");
	session_end(&server, &link);
}

/* A look takes the facts of a file, a folder, a link and the top; what is not there has its status. */
static void
test_look(void)
{
	struct smb_client_options options;
	struct smb_client_reply reply;
	struct server server;
	struct link link;
	struct stat status;
	uint32_t tree;
	int error;

	/* A file, a folder, a read only one and a link. */
	folder_start("look");
	file_make("file", 5000U, 0600);
	file_make("fixed", 3U, 0400);
	folder_make("sub");
	link_make("link", "file");
	options_default(&options);
	error = session_start(&server, &link, NULL, &options, &tree);
	if (error != 0) {
		session_end(&server, &link);
		return;
	}

	/* The file: every fact, one link. */
	error = look_ask(&link, tree, in_folder("file"), &reply);
	check(error == 0 && reply.status == 0U, "look at a file");
	check(reply.has_handle == 0, "a look keeps no handle");
	check(reply.info.kind == SMB_KIND_FILE, "a file");
	check(reply.info.have == (SMB_INFO_SIZE | SMB_INFO_TIMES | SMB_INFO_ATTRIBUTES | SMB_INFO_LINKS | SMB_INFO_ID),
	    "what a look knows");
	check(lstat(local_path("file"), &status) == 0 && reply.info.links == (uint32_t)status.st_nlink, "the links");
	look_check(&reply.info, "file", "the facts of a file");

	/* The read only one. */
	error = look_ask(&link, tree, in_folder("fixed"), &reply);
	check(error == 0 && reply.status == 0U, "look at a read only file");
	look_check(&reply.info, "fixed", "the facts of a read only file");

	/* A folder. */
	error = look_ask(&link, tree, in_folder("sub"), &reply);
	check(error == 0 && reply.status == 0U && reply.info.kind == SMB_KIND_FOLDER, "look at a folder");
	look_check(&reply.info, "sub", "the facts of a folder");

	/* A link is taken itself: its own attributes and tag, and it is neither a file nor a folder. */
	error = look_ask(&link, tree, in_folder("link"), &reply);
	check(error == 0 && reply.status == 0U, "look at a link");
	check(reply.info.kind == SMB_KIND_OTHER, "a link is something else");
	check((reply.info.have & SMB_INFO_TAG) != 0U && reply.info.reparse_tag == 0xa000000cU, "the tag of a link");
	check((reply.info.attributes & SMB_ATTRIBUTE_REPARSE) != 0U, "the attributes of a link");

	/* The top of the share. */
	error = look_ask(&link, tree, "", &reply);
	check(error == 0 && reply.status == 0U && reply.info.kind == SMB_KIND_FOLDER, "look at the top");

	/* A name that is not there, and a folder on the way that is not. */
	error = look_ask(&link, tree, in_folder("nothing"), &reply);
	check(error == 0 && reply.status == STATUS_NOT_FOUND, "no such name");
	error = look_ask(&link, tree, in_folder("nothing/below"), &reply);
	check(error == 0 && reply.status == STATUS_PATH_NOT_FOUND, "no such path");
	check(echo_ok(&link), "the connection goes on");
	session_end(&server, &link);
	check(log_count(&server, "request 1 QUERY_INFO ") == 14U, "two questions for each look");
}

/* A change of a path: the size, the times and the attributes, each and together. */
static void
test_set_path(void)
{
	struct smb_client_options options;
	struct smb_client_reply reply;
	struct smb_change change;
	struct server server;
	struct link link;
	struct stat after;
	uint32_t tree;
	int error;

	/* A file, a folder and a link to the file. */
	folder_start("set");
	file_make("file", 100U, 0600);
	folder_make("sub");
	link_make("link", "file");
	options_default(&options);
	error = session_start(&server, &link, NULL, &options, &tree);
	if (error != 0) {
		session_end(&server, &link);
		return;
	}

	/* The size alone. */
	memset(&change, 0, sizeof(change));
	change.set = SMB_SET_SIZE;
	change.size = 10U;
	error = set_path_ask(&link, tree, in_folder("file"), &change, &reply);
	check(error == 0 && reply.status == 0U, "the size is set");
	check(lstat(local_path("file"), &after) == 0 && after.st_size == 10, "the file is shorter");
	check(log_count(&server, "request 1 SET_INFO ") == 1U, "one message for the size");

	/* The times alone; the size stays. */
	change.set = SMB_SET_MODIFIED | SMB_SET_ACCESSED;
	change.modified.tv_sec = 1577934245;
	change.accessed.tv_sec = 1620284889;
	error = set_path_ask(&link, tree, in_folder("file"), &change, &reply);
	check(error == 0 && reply.status == 0U, "the times are set");
	check(lstat(local_path("file"), &after) == 0 && after.st_mtime == 1577934245 && after.st_atime == 1620284889,
	    "the times");
	check(after.st_size == 10, "the size stays");
	check(log_count(&server, "request 1 SET_INFO ") == 2U, "one message for the times");

	/* The attributes: read only, then the others again. */
	change.set = SMB_SET_ATTRIBUTES;
	change.attributes = SMB_ATTRIBUTE_READ_ONLY;
	error = set_path_ask(&link, tree, in_folder("file"), &change, &reply);
	check(error == 0 && reply.status == 0U, "read only");
	check(lstat(local_path("file"), &after) == 0 && (after.st_mode & 0222) == 0, "no write bits");
	change.attributes = SMB_ATTRIBUTE_NORMAL;
	error = set_path_ask(&link, tree, in_folder("file"), &change, &reply);
	check(error == 0 && reply.status == 0U, "writable again");
	check(lstat(local_path("file"), &after) == 0 && (after.st_mode & 0200) != 0, "a write bit");

	/* Everything at once: two messages, the size first. */
	change.set = SMB_SET_SIZE | SMB_SET_MODIFIED | SMB_SET_ATTRIBUTES;
	change.size = 4096U;
	change.modified.tv_sec = 1577934245;
	change.attributes = SMB_ATTRIBUTE_ARCHIVE;
	error = set_path_ask(&link, tree, in_folder("file"), &change, &reply);
	check(error == 0 && reply.status == 0U, "everything");
	check(lstat(local_path("file"), &after) == 0 && after.st_size == 4096 && after.st_mtime == 1577934245,
	    "the size and the time");
	check(log_count(&server, "request 1 SET_INFO ") == 6U, "two messages for both");

	/* The times of a folder and of the top. */
	change.set = SMB_SET_MODIFIED;
	error = set_path_ask(&link, tree, in_folder("sub"), &change, &reply);
	check(error == 0 && reply.status == 0U, "a folder's time");
	check(lstat(local_path("sub"), &after) == 0 && after.st_mtime == 1577934245, "the folder's time");
	error = set_path_ask(&link, tree, "", &change, &reply);
	check(error == 0 && reply.status == 0U, "the top's time");

	/* The size of a folder is refused; the size of a link has no file behind it. */
	change.set = SMB_SET_SIZE;
	change.size = 0U;
	error = set_path_ask(&link, tree, in_folder("sub"), &change, &reply);
	check(error == 0 && reply.status == STATUS_IS_FOLDER, "no size of a folder");
	error = set_path_ask(&link, tree, in_folder("link"), &change, &reply);
	check(error == 0 && reply.status == STATUS_INVALID_PARAMETER, "no size of a link");

	/* A name that is not there. */
	error = set_path_ask(&link, tree, in_folder("nothing"), &change, &reply);
	check(error == 0 && reply.status == STATUS_NOT_FOUND, "no such file");
	check(echo_ok(&link), "the connection goes on");
	session_end(&server, &link);
}

/* A removal of files and empty folders, and what is refused. */
static void
test_remove(void)
{
	struct smb_client_options options;
	struct smb_client_reply reply;
	struct server server;
	struct link link;
	uint32_t tree;
	int error;

	/* Things to remove. */
	folder_start("remove");
	file_make("file", 10U, 0600);
	file_make("fixed", 10U, 0400);
	folder_make("empty");
	folder_make("full");
	file_make("full/inside", 1U, 0600);
	link_make("link", "file");
	options_default(&options);
	error = session_start(&server, &link, NULL, &options, &tree);
	if (error != 0) {
		session_end(&server, &link);
		return;
	}

	/* A link (not what it points to), a file and an empty folder. */
	error = remove_ask(&link, tree, in_folder("link"), 0, &reply);
	check(error == 0 && reply.status == 0U && !exists("link") && exists("file"), "a link is removed");
	error = remove_ask(&link, tree, in_folder("file"), 0, &reply);
	check(error == 0 && reply.status == 0U && !exists("file"), "a file is removed");
	error = remove_ask(&link, tree, in_folder("empty"), 1, &reply);
	check(error == 0 && reply.status == 0U && !exists("empty"), "an empty folder is removed");

	/* A folder with something in it stays. */
	error = remove_ask(&link, tree, in_folder("full"), 1, &reply);
	check(error == 0 && reply.status == STATUS_NOT_EMPTY, "not empty");
	check(exists("full/inside"), "the folder stays");

	/* The wrong kind, both ways. */
	error = remove_ask(&link, tree, in_folder("full"), 0, &reply);
	check(error == 0 && reply.status == STATUS_IS_FOLDER, "a folder as a file");
	error = remove_ask(&link, tree, in_folder("full/inside"), 1, &reply);
	check(error == 0 && reply.status == STATUS_NOT_FOLDER, "a file as a folder");

	/* A read only file stays, and a name that is not there. */
	error = remove_ask(&link, tree, in_folder("fixed"), 0, &reply);
	check(error == 0 && reply.status == STATUS_CANNOT_DELETE && exists("fixed"), "read only");
	error = remove_ask(&link, tree, in_folder("nothing"), 0, &reply);
	check(error == 0 && reply.status == STATUS_NOT_FOUND, "no such file");
	check(echo_ok(&link), "the connection goes on");
	session_end(&server, &link);
}

/* A rename: in place, into a folder, case only, over a name, and names that need the private characters. */
static void
test_rename(void)
{
	struct smb_client_options options;
	struct smb_client_reply reply;
	struct server server;
	struct link link;
	static char long_path[40000];
	size_t at;
	size_t part;
	uint32_t tree;
	int error;

	/* Things to rename. */
	folder_start("rename");
	file_make("first", 1U, 0600);
	file_make("second", 2U, 0600);
	file_make("Case", 3U, 0600);
	folder_make("sub");
	options_default(&options);
	error = session_start(&server, &link, NULL, &options, &tree);
	if (error != 0) {
		session_end(&server, &link);
		return;
	}

	/* In place, then into a folder. */
	error = rename_ask(&link, tree, in_folder("first"), in_folder("third"), 0, &reply);
	check(error == 0 && reply.status == 0U && exists("third") && !exists("first"), "a new name");
	error = rename_ask(&link, tree, in_folder("third"), in_folder("sub/third"), 0, &reply);
	check(error == 0 && reply.status == 0U && exists("sub/third"), "into a folder");

	/* Only the case changes. */
	error = rename_ask(&link, tree, in_folder("Case"), in_folder("case"), 0, &reply);
	check(error == 0 && reply.status == 0U && exists("case") && !exists("Case"), "case only");

	/* Over a name: refused, then replaced, and a file never over a folder. */
	error = rename_ask(&link, tree, in_folder("second"), in_folder("case"), 0, &reply);
	check(error == 0 && reply.status == STATUS_COLLISION && exists("second"), "the name is taken");
	error = rename_ask(&link, tree, in_folder("second"), in_folder("case"), 1, &reply);
	check(error == 0 && reply.status == 0U && !exists("second") && exists("case"), "the name is replaced");
	error = rename_ask(&link, tree, in_folder("case"), in_folder("sub"), 1, &reply);
	check(error == 0 && reply.status == STATUS_COLLISION && exists("case") && exists("sub/third"), "never over a folder");

	/* Names with characters a server cannot hold, Japanese, and a last space. */
	error = rename_ask(&link, tree, in_folder("case"), in_folder("a:b?."), 0, &reply);
	check(error == 0 && reply.status == 0U && exists("a:b?."), "private characters");
	error = rename_ask(&link, tree, in_folder("a:b?."), in_folder("\xe5\x86\x99\xe7\x9c\x9f"), 0, &reply);
	check(error == 0 && reply.status == 0U && exists("\xe5\x86\x99\xe7\x9c\x9f"), "Japanese");
	error = rename_ask(&link, tree, in_folder("\xe5\x86\x99\xe7\x9c\x9f"), in_folder("end "), 0, &reply);
	check(error == 0 && reply.status == 0U && exists("end "), "a last space");

	/* A source that is not there. */
	error = rename_ask(&link, tree, in_folder("nothing"), in_folder("other"), 0, &reply);
	check(error == 0 && reply.status == STATUS_NOT_FOUND && !exists("other"), "no source");

	/* A target of almost 64 KiB of UTF-16 goes out whole, and the server refuses it. */
	at = 0U;
	for (part = 0U; part < 131U; part++) {
		if (part != 0U)
			long_path[at++] = '/';
		memset(long_path + at, 'a', 249U);
		at += 249U;
	}
	long_path[at] = '\0';
	error = rename_ask(&link, tree, in_folder("end "), long_path, 0, &reply);
	check(error == 0 && reply.status != 0U && exists("end "), "a long target");
	check(echo_ok(&link), "the connection goes on");
	session_end(&server, &link);
}

/* The room of the share is what statvfs says. */
static void
test_space(void)
{
	struct smb_client_options options;
	struct smb_client_reply reply;
	struct server server;
	struct link link;
	struct statvfs before;
	struct statvfs after;
	uint32_t tree;
	uint64_t unit;
	uint64_t low;
	uint64_t high;
	uint64_t slack;
	int error;

	(void)snprintf(context, sizeof(context), "space");
	options_default(&options);
	error = session_start(&server, &link, NULL, &options, &tree);
	if (error != 0) {
		session_end(&server, &link);
		return;
	}

	/* The room, between two looks at the disk; others may write meanwhile. */
	check(statvfs(share_option + 5, &before) == 0, "statvfs");
	error = space_ask(&link, tree, &reply);
	check(error == 0 && reply.status == 0U, "space");
	check(statvfs(share_option + 5, &after) == 0, "statvfs");
	unit = before.f_frsize;
	slack = 256U * 1048576U;
	check(reply.space.block_size == unit, "the block");
	check(reply.space.total == (uint64_t)before.f_blocks * unit, "the total");
	low = (uint64_t)before.f_bavail * unit;
	high = (uint64_t)after.f_bavail * unit;
	check(reply.space.available + slack >= low && reply.space.available <= high + slack, "the available");
	low = (uint64_t)before.f_bfree * unit;
	high = (uint64_t)after.f_bfree * unit;
	check(reply.space.free + slack >= low && reply.space.free <= high + slack, "the free");
	session_end(&server, &link);
}

/* A listing: an empty folder, one entry, a thousand, names of every kind, and what a folder refuses. */
static void
test_list(void)
{
	static const char *const bad[] = { "--fault", "bad-entry", NULL };
	struct smb_client_options options;
	struct smb_client_reply reply;
	struct smb_handle handle;
	struct server server;
	struct link link;
	struct listing listing;
	const struct smb_info *info;
	static unsigned char seen[1000];
	char name[32];
	unsigned index;
	unsigned number;
	uint32_t tree;
	int error;
	int fields;

	/* An empty folder, one entry, a thousand and names of every kind. */
	folder_start("list");
	folder_make("empty");
	folder_make("one");
	file_make("one/only", 7U, 0600);
	folder_make("many");
	for (index = 0U; index < 1000U; index++) {
		(void)snprintf(name, sizeof(name), "many/f%04u", index);
		file_make(name, index % 3U, 0600);
	}
	folder_make("names");
	file_make("names/a:b?.", 1U, 0600);
	file_make("names/\xe5\x86\x99\xe7\x9c\x9f.jpg", 2U, 0600);
	file_make("names/end ", 3U, 0600);
	folder_make("names/sub");
	link_make("names/link", "sub");
	folder_make("closed");
	check(chmod(local_path("closed"), 0) == 0, "no rights");
	options_default(&options);
	error = session_start(&server, &link, NULL, &options, &tree);
	if (error != 0) {
		session_end(&server, &link);
		return;
	}

	/* Empty: "." and ".." are left out; the next answer is the end. */
	error = list_collect(&link, tree, in_folder("empty"), &listing);
	check(error == 0 && listing.status == 0U && listing.count == 0U && listing.skipped == 0U, "an empty folder");
	check(listing.had_handle == 1 && listing.answers == 2U, "an empty folder ends with the second answer");
	listing_free(&listing);

	/* One. */
	error = list_collect(&link, tree, in_folder("one"), &listing);
	check(error == 0 && listing.status == 0U && listing.count == 1U, "one entry");
	info = listing_find(&listing, "only");
	check(info != NULL, "the one entry");
	if (info != NULL) {
		check(info->have == (SMB_INFO_SIZE | SMB_INFO_TIMES | SMB_INFO_ATTRIBUTES | SMB_INFO_ID), "what an entry knows");
		check(info->kind == SMB_KIND_FILE, "an entry that is a file");
		look_check(info, "one/only", "the facts of an entry");
	}
	listing_free(&listing);

	/* A thousand, each once. */
	error = list_collect(&link, tree, in_folder("many"), &listing);
	check(error == 0 && listing.status == 0U && listing.count == 1000U, "a thousand entries");
	memset(seen, 0, sizeof(seen));
	for (index = 0U; index < listing.count; index++) {
		fields = sscanf(listing.names[index], "f%u", &number);
		if (fields != 1 || number >= 1000U)
			check(0, "a name of the folder");
		else
			seen[number]++;
	}
	for (index = 0U; index < 1000U; index++) {
		if (seen[index] != 1U)
			break;
	}
	check(index == 1000U, "each name once");
	listing_free(&listing);

	/* The names come back as they are on the disk, and the kinds. */
	error = list_collect(&link, tree, in_folder("names"), &listing);
	check(error == 0 && listing.status == 0U && listing.count == 5U && listing.skipped == 0U, "five names");
	check(listing_find(&listing, "a:b?.") != NULL, "private characters in a name");
	check(listing_find(&listing, "\xe5\x86\x99\xe7\x9c\x9f.jpg") != NULL, "a Japanese name");
	check(listing_find(&listing, "end ") != NULL, "a name ending in a space");
	info = listing_find(&listing, "sub");
	check(info != NULL && info->kind == SMB_KIND_FOLDER, "a folder");
	info = listing_find(&listing, "link");
	check(info != NULL && info->kind == SMB_KIND_OTHER && info->reparse_tag == 0xa000000cU &&
	    (info->have & SMB_INFO_TAG) != 0U, "a link");
	check(listing_find(&listing, ".") == NULL && listing_find(&listing, "..") == NULL, "no dots");
	listing_free(&listing);

	/* A folder that refuses to be read: the handle is still the caller's to close. */
	error = list_ask(&link, tree, in_folder("closed"), &reply);
	check(error == 0 && reply.status == STATUS_DENIED && reply.has_handle == 1, "a listing refused");
	check(reply.size == 0U && reply.data == NULL, "no entries of it");
	if (reply.has_handle) {
		handle = reply.handle;
		error = close_ask(&link, &handle, &reply);
		check(error == 0 && reply.status == 0U, "closed");
	}

	/* What cannot be opened has no handle. */
	error = list_ask(&link, tree, in_folder("nothing"), &reply);
	check(error == 0 && reply.status == STATUS_NOT_FOUND && reply.has_handle == 0, "no such folder");
	error = list_ask(&link, tree, in_folder("one/only"), &reply);
	check(error == 0 && reply.status == STATUS_NOT_FOLDER && reply.has_handle == 0, "a file is no folder");

	/* After the end the next entries are the end again. */
	error = list_ask(&link, tree, in_folder("one"), &reply);
	check(error == 0 && reply.status == 0U && reply.has_handle == 1, "a listing");
	handle = reply.handle;
	error = list_next_ask(&link, &handle, &reply);
	check(error == 0 && reply.status == 0U && reply.end == 1 && reply.size == 0U && reply.data == NULL, "the end");
	error = list_next_ask(&link, &handle, &reply);
	check(error == 0 && reply.status == 0U && reply.end == 1, "the end again");
	error = close_ask(&link, &handle, &reply);
	check(error == 0 && reply.status == 0U, "closed");

	/* The top of the share. */
	error = list_collect(&link, tree, "", &listing);
	check(error == 0 && listing.status == 0U && listing_find(&listing, folder) != NULL, "the top");
	listing_free(&listing);
	session_end(&server, &link);

	/* An entry whose next one does not fit its form is refused. */
	error = session_start(&server, &link, bad, &options, &tree);
	if (error == 0) {
		error = list_collect(&link, tree, in_folder("one"), &listing);
		check(error == EPROTO, "a bad entry");
		listing_free(&listing);
	}
	session_end(&server, &link);
	(void)chmod(local_path("closed"), 0700);
}

/* A hundred thousand names, each once, in time. */
static void
test_list_many(void)
{
	static const char *const many[] = { "--many", "big=100000", NULL };
	struct smb_client_options options;
	struct server server;
	struct link link;
	struct listing listing;
	unsigned char *seen;
	char *end;
	unsigned long number;
	size_t index;
	size_t missing;
	time_t started;
	uint32_t tree;
	int error;

	(void)snprintf(context, sizeof(context), "a hundred thousand names");
	options_default(&options);
	error = session_start(&server, &link, many, &options, &tree);
	if (error != 0) {
		session_end(&server, &link);
		return;
	}

	/* The whole folder, within half a minute. */
	started = time(NULL);
	error = list_collect(&link, tree, "big", &listing);
	check(time(NULL) - started <= 30, "in time");
	check(error == 0 && listing.status == 0U && listing.count == MANY && listing.skipped == 0U, "every entry");

	/* Each once. */
	seen = calloc(MANY, 1U);
	if (seen == NULL)
		exit(2);
	for (index = 0U; index < listing.count; index++) {
		number = strtoul(listing.names[index] + 1, &end, 10);
		if (listing.names[index][0] != 'f' || *end != '\0' || number >= MANY)
			check(0, "a name of the folder");
		else
			seen[number]++;
	}
	missing = 0U;
	for (index = 0U; index < MANY; index++) {
		if (seen[index] != 1U)
			missing++;
	}
	check(missing == 0U, "none twice and none left out");
	free(seen);
	listing_free(&listing);
	session_end(&server, &link);
}

/* Reparse points: a link, a junction and a special file are something else; a deduplicated file is a file, by look and by listing. */
static void
test_reparse(void)
{
	static const uint32_t tags[4] = { 0xa000000cU, 0xa0000003U, 0x80000014U, 0x80000013U };
	static const char *const names[4] = { "symlink", "junction", "nfs", "dedup" };
	static const enum smb_kind kinds[4] = { SMB_KIND_OTHER, SMB_KIND_OTHER, SMB_KIND_OTHER, SMB_KIND_FILE };
	struct smb_client_options options;
	struct smb_client_reply reply;
	struct server server;
	struct link link;
	struct listing listing;
	const struct smb_info *info;
	const char *arguments[9];
	static char marks[4][PATH_ROOM + 32U];
	unsigned index;
	uint32_t tree;
	int error;

	/* Four names, each shown as a reparse point. */
	folder_start("reparse");
	file_make("symlink", 1U, 0600);
	folder_make("junction");
	file_make("nfs", 1U, 0600);
	file_make("dedup", 9U, 0600);
	for (index = 0U; index < 4U; index++) {
		(void)snprintf(marks[index], sizeof(marks[index]), "%s/%s=%08x", folder, names[index], tags[index]);
		arguments[2U * index] = "--reparse";
		arguments[2U * index + 1U] = marks[index];
	}
	arguments[8] = NULL;
	options_default(&options);
	error = session_start(&server, &link, arguments, &options, &tree);
	if (error != 0) {
		session_end(&server, &link);
		return;
	}

	/* By look. */
	for (index = 0U; index < 4U; index++) {
		error = look_ask(&link, tree, in_folder(names[index]), &reply);
		check(error == 0 && reply.status == 0U, "look");
		check(reply.info.kind == kinds[index], "the kind by look");
		check((reply.info.have & SMB_INFO_TAG) != 0U && reply.info.reparse_tag == tags[index], "the tag by look");
	}

	/* By listing. */
	error = list_collect(&link, tree, folder, &listing);
	check(error == 0 && listing.count == 4U, "the listing");
	for (index = 0U; index < 4U; index++) {
		info = listing_find(&listing, names[index]);
		check(info != NULL && info->kind == kinds[index], "the kind by listing");
		check(info != NULL && (info->have & SMB_INFO_TAG) != 0U && info->reparse_tag == tags[index], "the tag by listing");
	}
	listing_free(&listing);
	session_end(&server, &link);
}

/* What is refused before anything is sent. */
static void
test_arguments(void)
{
	struct smb_client_options options;
	struct smb_client_reply reply;
	struct smb_change change;
	struct smb_handle handle;
	struct server server;
	struct link link;
	uint32_t tree;
	uint32_t id;
	unsigned before;
	int error;

	(void)snprintf(context, sizeof(context), "arguments");
	options_default(&options);
	error = session_start(&server, &link, NULL, &options, &tree);
	if (error != 0) {
		session_end(&server, &link);
		return;
	}

	/* The top cannot be removed or renamed, nor renamed to. */
	before = log_count(&server, "request 1 CREATE ");
	check(smb_client_remove(link.client, tree, "", 1, &id) == EINVAL, "remove the top");
	check(smb_client_rename(link.client, tree, "", "a", 0, &id) == EINVAL, "rename the top");
	check(smb_client_rename(link.client, tree, "a", "", 0, &id) == EINVAL, "rename to the top");

	/* Paths that cannot be sent, and missing arguments. */
	check(smb_client_look(link.client, tree, "a//b", &id) == EINVAL, "an empty part");
	check(smb_client_look(link.client, tree, "..", &id) == EINVAL, "dots");
	check(smb_client_rename(link.client, tree, "a", "/b", 0, &id) == EINVAL, "a leading slash");
	check(smb_client_list(link.client, tree, "a/", &id) == EINVAL, "a trailing slash");
	check(smb_client_look(link.client, tree, NULL, &id) == EINVAL, "no path");
	check(smb_client_look(link.client, tree, "a", NULL) == EINVAL, "no id");
	check(smb_client_list_next(link.client, NULL, &id) == EINVAL, "no handle");
	memset(&change, 0, sizeof(change));
	check(smb_client_set_path(link.client, tree, "a", &change, &id) == EINVAL, "nothing to set");

	/* A tree that is not connected. */
	check(smb_client_look(link.client, tree + 1000U, "a", &id) == EINVAL, "no such tree");
	check(smb_client_space(link.client, tree + 1000U, &id) == EINVAL, "no such tree");
	memset(&handle, 0, sizeof(handle));
	handle.tree = tree + 1000U;
	check(smb_client_list_next(link.client, &handle, &id) == EINVAL, "no such tree of a handle");

	/* Nothing was sent for any of them. */
	check(echo_ok(&link), "the connection goes on");
	check(log_count(&server, "request 1 CREATE ") == before, "nothing was sent");
	(void)tree_end_ask(&link, tree, &reply);
	check(smb_client_look(link.client, tree, "a", &id) == EINVAL, "a tree left");
	session_end(&server, &link);
}

/* One of the six requests on paths, each with its own things in the folder of the test. */
static void
representative(
	struct link *link,
	uint32_t tree,
	unsigned which)
{
	struct smb_client_reply reply;
	struct smb_change change;
	struct listing listing;
	int error;

	/* The things of this one, then the request. */
	switch (which) {
	case 0U:
		file_make("looked", 20U, 0600);
		error = look_ask(link, tree, in_folder("looked"), &reply);
		check(error == 0 && reply.status == 0U && reply.info.size == 20U, "look");
		break;
	case 1U:
		file_make("changed", 20U, 0600);
		memset(&change, 0, sizeof(change));
		change.set = SMB_SET_SIZE | SMB_SET_MODIFIED;
		change.size = 5U;
		change.modified.tv_sec = 1577934245;
		error = set_path_ask(link, tree, in_folder("changed"), &change, &reply);
		check(error == 0 && reply.status == 0U, "set_path");
		break;
	case 2U:
		file_make("removed", 1U, 0600);
		error = remove_ask(link, tree, in_folder("removed"), 0, &reply);
		check(error == 0 && reply.status == 0U && !exists("removed"), "remove");
		break;
	case 3U:
		file_make("moved", 1U, 0600);
		error = rename_ask(link, tree, in_folder("moved"), in_folder("there"), 0, &reply);
		check(error == 0 && reply.status == 0U && exists("there") && !exists("moved"), "rename");
		break;
	case 4U:
		error = space_ask(link, tree, &reply);
		check(error == 0 && reply.status == 0U && reply.space.total != 0U, "space");
		break;
	default:
		folder_make("listed");
		file_make("listed/x", 1U, 0600);
		error = list_collect(link, tree, in_folder("listed"), &listing);
		check(error == 0 && listing.status == 0U && listing.count == 1U, "list");
		listing_free(&listing);
		break;
	}
}

/* All six, one after another. */
static void
representatives(
	struct link *link,
	uint32_t tree)
{
	unsigned which;

	/* Each of them. */
	for (which = 0U; which < 6U; which++)
		representative(link, tree, which);
}

/* The representatives under answers that come apart, errors that go on, encryption and 2.1 without large requests. */
static void
test_variants(void)
{
	static const char *const split[] = { "--fault", "split-compound", NULL };
	static const char *const chain_close[] = { "--fault", "chain-error@CLOSE", NULL };
	static const char *const chain_set[] = { "--fault", "chain-error@SET_INFO", NULL };
	static const char *const sealed[] = { "--encrypt-session", NULL };
	static const char *const old[] = { "--dialect", "210", "--no-large-mtu", NULL };
	struct smb_client_options options;
	struct smb_client_reply reply;
	struct smb_change change;
	struct server server;
	struct link link;
	unsigned which;
	uint32_t tree;
	int error;

	/* Each compound apart into its messages, one server each so that the first chain is its own. */
	for (which = 0U; which < 6U; which++) {
		folder_start("split");
		options_default(&options);
		error = session_start(&server, &link, split, &options, &tree);
		if (error == 0)
			representative(&link, tree, which);
		session_end(&server, &link);
		check(log_has(&server, "fault 1 split-compound"), "the compound was split");
	}

	/* A removal refused and split: the CLOSE after it is answered apart. */
	folder_start("split-refused");
	folder_make("full");
	file_make("full/inside", 1U, 0600);
	options_default(&options);
	error = session_start(&server, &link, split, &options, &tree);
	if (error == 0) {
		error = remove_ask(&link, tree, in_folder("full"), 1, &reply);
		check(error == 0 && reply.status == STATUS_NOT_EMPTY && exists("full/inside"), "not empty, apart");
	}
	session_end(&server, &link);

	/* A failure that goes on to the CLOSE leaves the handle for the engine to close. */
	folder_start("chain-close");
	folder_make("full");
	file_make("full/inside", 1U, 0600);
	options_default(&options);
	error = session_start(&server, &link, chain_close, &options, &tree);
	if (error == 0) {
		error = remove_ask(&link, tree, in_folder("full"), 1, &reply);
		check(error == 0 && reply.status == STATUS_NOT_EMPTY && exists("full/inside"), "the first failure");
		check(drain(&link) == 0, "the engine closes");
		check(log_count(&server, "request 1 CLOSE ") == 2U, "one more CLOSE");
		check(log_count(&server, "close 1 ") == 1U, "the handle is closed");
		representatives(&link, tree);
	}
	session_end(&server, &link);

	/* A failure that goes on to the second SET_INFO: the status is the first one. */
	folder_start("chain-set");
	file_make("file", 1U, 0600);
	link_make("link", "file");
	options_default(&options);
	error = session_start(&server, &link, chain_set, &options, &tree);
	if (error == 0) {
		memset(&change, 0, sizeof(change));
		change.set = SMB_SET_SIZE | SMB_SET_MODIFIED;
		change.modified.tv_sec = 1577934245;
		error = set_path_ask(&link, tree, in_folder("link"), &change, &reply);
		check(error == 0 && reply.status == STATUS_INVALID_PARAMETER, "the failure of the size");
		check(drain(&link) == 0, "nothing is left");
		representatives(&link, tree);
	}
	session_end(&server, &link);

	/* A CREATE that fails takes the whole compound with it, its status first. */
	folder_start("create-fails");
	options_default(&options);
	error = session_start(&server, &link, NULL, &options, &tree);
	if (error == 0) {
		error = look_ask(&link, tree, in_folder("nothing"), &reply);
		check(error == 0 && reply.status == STATUS_NOT_FOUND, "the status of the CREATE");
		error = remove_ask(&link, tree, in_folder("nothing"), 0, &reply);
		check(error == 0 && reply.status == STATUS_NOT_FOUND, "the same for a removal");
	}
	session_end(&server, &link);

	/* Everything encrypted. */
	folder_start("sealed");
	options_default(&options);
	error = session_start(&server, &link, sealed, &options, &tree);
	if (error == 0)
		representatives(&link, tree);
	session_end(&server, &link);

	/* 2.1 without requests of several credits. */
	folder_start("old");
	options_default(&options);
	error = session_start(&server, &link, old, &options, &tree);
	if (error == 0)
		representatives(&link, tree);
	session_end(&server, &link);
}

/*
 * A CLOSE at the end of a compound: the server's refusal of it alone does not
 * undo what was done; a connection cut before its answer gives no answer at
 * all, so the outcome stays unknown.
 */
static void
test_closing(void)
{
	static const char *const cut[] = { "--fault", "cut-before@CLOSE", NULL };
	struct smb_client_options options;
	struct smb_client_reply reply;
	struct smb_group group;
	struct smb_pending pending;
	uint8_t message[SMB_HEADER_SIZE + 8U];
	struct server server;
	struct link link;
	uint32_t status;
	uint32_t tree;
	uint32_t id;
	int error;

	(void)snprintf(context, sizeof(context), "a CLOSE alone refused");

	/* The CLOSE of a compound fails after what came before succeeded. */
	memset(&group, 0, sizeof(group));
	group.parts = 3U;
	group.opened = 1;
	group.reply.type = SMB_REPLY_REMOVE;
	memset(&pending, 0, sizeof(pending));
	pending.command = SMB_COMMAND_CLOSE;
	pending.part = 2U;
	memset(message, 0, sizeof(message));
	status = 0xc0000008U;
	error = smb_path_answer(NULL, &group, &pending, message, sizeof(message), &status);
	check(error == 0 && status == 0U, "the change stands");
	check(group.opened == 1, "the handle is still to be closed");

	/* The connection is cut where the CLOSE would be answered: no reply at all. */
	folder_start("cut-close");
	file_make("file", 1U, 0600);
	options_default(&options);
	error = session_start(&server, &link, cut, &options, &tree);
	if (error == 0) {
		error = smb_client_remove(link.client, tree, in_folder("file"), 0, &id);
		check(error == 0, "queued");
		error = link_run(&link, id, &reply);
		check(error != 0, "no answer of the removal");
	}
	link_close(&link);
	server_stop(&server);
}

/* Compounds on few credits: enough with four, the connection ends with fewer, and a set of two messages too. */
static void
test_credits(void)
{
	static const char *const four[] = { "--credits", "4", NULL };
	static const char *const three[] = { "--credits", "3", NULL };
	static const char *const one[] = { "--credits", "1", NULL };
	struct smb_client_options options;
	struct smb_client_reply reply;
	struct smb_client_failure failure;
	struct smb_change change;
	struct smb_handle handle;
	struct server server;
	struct link link;
	time_t started;
	uint32_t tree;
	uint32_t id;
	int error;

	/* Four are enough for every request. */
	folder_start("four");
	options_default(&options);
	error = session_start(&server, &link, four, &options, &tree);
	if (error == 0)
		representatives(&link, tree);
	session_end(&server, &link);

	/* Three are not enough for a look: the engine asks once, then gives up with a reason. */
	folder_start("three");
	file_make("file", 1U, 0600);
	options_default(&options);
	error = session_start(&server, &link, three, &options, &tree);
	if (error == 0) {
		started = time(NULL);
		error = smb_client_look(link.client, tree, in_folder("file"), &id);
		check(error == EAGAIN, "not yet");
		error = drain(&link);
		check(error == EPROTO, "the connection ends");
		smb_client_failure(link.client, &failure);
		check(failure.reason == SMB_FAILURE_PROTOCOL, "for the protocol");
		check(time(NULL) - started <= 10, "in time");
		check(log_count(&server, "request 1 ECHO ") == 1U, "one ECHO was asked");
	}
	link_close(&link);
	server_stop(&server);

	/* One credit: the two messages of a change of a handle cannot go, and it does not wait forever. */
	folder_start("one");
	file_make("file", 1U, 0600);
	options_default(&options);
	error = session_start(&server, &link, one, &options, &tree);
	if (error == 0) {
		error = smb_client_create(link.client, tree, in_folder("file"), SMB_OPEN_WRITE, 0U, &id);
		check(error == 0, "open");
		error = link_run(&link, id, &reply);
		check(error == 0 && reply.status == 0U, "opened");
		handle = reply.handle;
		memset(&change, 0, sizeof(change));
		change.set = SMB_SET_SIZE | SMB_SET_MODIFIED;
		change.modified.tv_sec = 1577934245;
		error = smb_client_set(link.client, &handle, &change, &id);
		check(error == EAGAIN, "not yet");
		error = drain(&link);
		check(error == EPROTO, "the connection ends");
		check(log_count(&server, "request 1 SET_INFO ") == 0U, "nothing was changed");
	}
	link_close(&link);
	server_stop(&server);
}

/* An ECHO that brings the credits lets the compound go; while it is on its way no other is asked. */
static void
test_hunger(void)
{
	struct smb_client_options options;
	struct smb_client_reply reply;
	struct server server;
	struct link link;
	uint32_t held;
	uint32_t tree;
	uint32_t id;
	int error;

	folder_start("hunger");
	file_make("file", 1U, 0600);
	options_default(&options);
	error = session_start(&server, &link, NULL, &options, &tree);
	if (error != 0) {
		session_end(&server, &link);
		return;
	}

	/* The client sets most of its credits aside, as if the server had given few. */
	held = link.client->credits - 3U;
	link.client->credits = 3U;
	error = smb_client_look(link.client, tree, in_folder("file"), &id);
	check(error == EAGAIN && link.client->hungry == 1, "an ECHO asks for more");
	error = smb_client_look(link.client, tree, in_folder("file"), &id);
	check(error == EAGAIN && link.client->pending_count == 1U, "only one is asked");
	link.client->credits += held;
	check(drain(&link) == 0, "the ECHO is answered");
	check(link.client->hungry == 0, "not hungry any more");
	error = look_ask(&link, tree, in_folder("file"), &reply);
	check(error == 0 && reply.status == 0U, "the look goes");
	check(log_count(&server, "request 1 ECHO ") == 1U, "one ECHO");
	session_end(&server, &link);
}

/* A listing given up, at once and in the middle: no answer, and no handle stays open. */
static void
test_abandon(void)
{
	static const char *const stall[] = { "--fault", "stall@QUERY_DIRECTORY", NULL };
	struct smb_client_options options;
	struct smb_client_reply reply;
	struct smb_handle handle;
	struct server server;
	struct link link;
	uint32_t tree;
	uint32_t id;
	int error;

	folder_start("abandon");
	file_make("file", 1U, 0600);

	/* A next one that the server holds: it is cancelled and nobody hears of it; the handle stays the caller's. */
	options_default(&options);
	error = session_start(&server, &link, stall, &options, &tree);
	if (error == 0) {
		error = list_ask(&link, tree, folder, &reply);
		check(error == 0 && reply.status == 0U && reply.has_handle == 1, "a listing");
		handle = reply.handle;
		error = smb_client_list_next(link.client, &handle, &id);
		check(error == 0, "the next ones");
		link_flush(&link);
		smb_client_abandon(link.client, id);
		check(drain(&link) == 0, "no answer is given");
		error = close_ask(&link, &handle, &reply);
		check(error == 0 && reply.status == 0U, "closed by the caller");
	}
	session_end(&server, &link);

	/* One given up as soon as it is sent: the engine closes what it opens. */
	options_default(&options);
	error = session_start(&server, &link, NULL, &options, &tree);
	if (error == 0) {
		error = smb_client_list(link.client, tree, folder, &id);
		check(error == 0, "a listing");
		smb_client_abandon(link.client, id);
		check(drain(&link) == 0, "no answer is given");
		check(log_count(&server, "close 1 ") == 1U, "the engine closed it");
		error = smb_client_look(link.client, tree, in_folder("file"), &id);
		check(error == 0, "a look");
		smb_client_abandon(link.client, id);
		error = smb_client_remove(link.client, tree, in_folder("file"), 0, &id);
		check(error == 0, "a removal");
		smb_client_cancel(link.client, id);
		error = link_run(&link, id, &reply);
		check(error == 0 && reply.type == SMB_REPLY_REMOVE, "a cancelled request is still answered");
		check(drain(&link) == 0, "nothing is left");
	}
	session_end(&server, &link);
}

/* One entry with its name in UTF-16 units. */
static void
entry_put(
	uint8_t *entry,
	uint32_t next,
	const uint16_t *units,
	size_t count,
	uint32_t attributes,
	uint32_t tag,
	uint64_t number)
{
	size_t index;

	/* The fixed part: the times 1 to 4 seconds after 1970, the sizes 100 and 200. */
	memset(entry, 0, ENTRY_HEAD);
	smb_put32(entry, next);
	smb_put64(entry + 8, 116444736010000000ULL);
	smb_put64(entry + 16, 116444736020000000ULL);
	smb_put64(entry + 24, 116444736030000000ULL);
	smb_put64(entry + 32, 116444736040000000ULL);
	smb_put64(entry + 40, 100U);
	smb_put64(entry + 48, 200U);
	smb_put32(entry + 56, attributes);
	smb_put32(entry + 60, (uint32_t)(count * 2U));
	smb_put32(entry + 64, tag);
	smb_put64(entry + 96, number);

	/* The name after it. */
	for (index = 0U; index < count; index++)
		smb_put16(entry + ENTRY_HEAD + 2U * index, units[index]);
}

/* A last entry with an ASCII name. */
static void
entry_name(
	uint8_t *entry,
	const char *name)
{
	uint16_t units[32];
	size_t count;

	/* The units of the name. */
	for (count = 0U; name[count] != '\0'; count++)
		units[count] = (uint16_t)(unsigned char)name[count];
	entry_put(entry, 0U, units, count, SMB_ATTRIBUTE_ARCHIVE, 0U, 1U);
}

/* Entries built by hand: the facts, the names that are left out and those that cannot be. */
static void
test_entries(void)
{
	static const uint16_t dot[1] = { 0xf029U };
	static const uint16_t dots[2] = { '.', 0xf029U };
	static const uint16_t slash[3] = { 'a', '/', 'b' };
	static const uint16_t zero[2] = { 'a', 0U };
	uint8_t data[1024];
	uint16_t units[300];
	struct smb_info info;
	char name[NAME_ROOM];
	size_t offset;
	size_t skipped;
	size_t index;
	size_t at;
	size_t length;
	int error;

	(void)snprintf(context, sizeof(context), "entries");

	/* The facts of one entry, with a tag. */
	units[0] = 'x';
	memset(data, 0, sizeof(data));
	entry_put(data, 0U, units, 1U, SMB_ATTRIBUTE_REPARSE, 0xa000000cU, 77U);
	offset = 0U;
	skipped = 0U;
	error = smb_list_entry(data, ENTRY_HEAD + 2U, &offset, name, &info, &skipped);
	check(error == 0 && strcmp(name, "x") == 0 && offset == ENTRY_HEAD + 2U && skipped == 0U, "one entry");
	check(info.size == 100U && info.allocation == 200U, "the sizes");
	check(info.created.tv_sec == 1 && info.accessed.tv_sec == 2 && info.modified.tv_sec == 3 && info.changed.tv_sec == 4,
	    "the times");
	check(info.file_id == 77U && info.kind == SMB_KIND_OTHER && info.reparse_tag == 0xa000000cU, "id, kind and tag");
	check(info.have == (SMB_INFO_SIZE | SMB_INFO_TIMES | SMB_INFO_ATTRIBUTES | SMB_INFO_ID | SMB_INFO_TAG), "what it knows");
	error = smb_list_entry(data, ENTRY_HEAD + 2U, &offset, name, &info, &skipped);
	check(error == EAGAIN, "the end");

	/* Without the reparse attribute the field of the tag is not read; an id of 0 or all ones is none. */
	entry_put(data, 0U, units, 1U, SMB_ATTRIBUTE_DIRECTORY, 0x1234U, 0U);
	offset = 0U;
	error = smb_list_entry(data, ENTRY_HEAD + 2U, &offset, name, &info, NULL);
	check(error == 0 && info.kind == SMB_KIND_FOLDER && info.reparse_tag == 0U, "a folder");
	check((info.have & (SMB_INFO_ID | SMB_INFO_TAG)) == 0U, "no id and no tag");
	entry_put(data, 0U, units, 1U, SMB_ATTRIBUTE_ARCHIVE, 0U, ~(uint64_t)0);
	offset = 0U;
	error = smb_list_entry(data, ENTRY_HEAD + 2U, &offset, name, &info, NULL);
	check(error == 0 && (info.have & SMB_INFO_ID) == 0U, "no id of all ones");

	/* "." and ".." are left out, also written with the private characters; nothing is counted. */
	entry_name(data, ".");
	offset = 0U;
	skipped = 0U;
	error = smb_list_entry(data, ENTRY_HEAD + 2U, &offset, name, &info, &skipped);
	check(error == EAGAIN && skipped == 0U && offset == ENTRY_HEAD + 2U, "a dot");
	entry_put(data, 0U, dot, 1U, SMB_ATTRIBUTE_ARCHIVE, 0U, 1U);
	offset = 0U;
	error = smb_list_entry(data, ENTRY_HEAD + 2U, &offset, name, &info, &skipped);
	check(error == EAGAIN && skipped == 0U, "a private dot");
	entry_put(data, 0U, dots, 2U, SMB_ATTRIBUTE_ARCHIVE, 0U, 1U);
	offset = 0U;
	error = smb_list_entry(data, ENTRY_HEAD + 4U, &offset, name, &info, &skipped);
	check(error == EAGAIN && skipped == 0U, "two dots with a private one");

	/* A "/", a NUL, an odd length, no name and more than 255 bytes are skipped and counted. */
	entry_put(data, 0U, slash, 3U, SMB_ATTRIBUTE_ARCHIVE, 0U, 1U);
	offset = 0U;
	skipped = 0U;
	error = smb_list_entry(data, ENTRY_HEAD + 6U, &offset, name, &info, &skipped);
	check(error == EAGAIN && skipped == 1U, "a slash");
	entry_put(data, 0U, zero, 2U, SMB_ATTRIBUTE_ARCHIVE, 0U, 1U);
	offset = 0U;
	error = smb_list_entry(data, ENTRY_HEAD + 4U, &offset, name, &info, &skipped);
	check(error == EAGAIN && skipped == 2U, "a NUL");
	entry_put(data, 0U, units, 1U, SMB_ATTRIBUTE_ARCHIVE, 0U, 1U);
	smb_put32(data + 60, 3U);
	offset = 0U;
	error = smb_list_entry(data, ENTRY_HEAD + 4U, &offset, name, &info, &skipped);
	check(error == EAGAIN && skipped == 3U, "an odd length");
	smb_put32(data + 60, 0U);
	offset = 0U;
	error = smb_list_entry(data, ENTRY_HEAD + 4U, &offset, name, &info, &skipped);
	check(error == EAGAIN && skipped == 4U, "no name");
	for (index = 0U; index < 256U; index++)
		units[index] = 'a';
	entry_put(data, 0U, units, 256U, SMB_ATTRIBUTE_ARCHIVE, 0U, 1U);
	offset = 0U;
	error = smb_list_entry(data, ENTRY_HEAD + 512U, &offset, name, &info, &skipped);
	check(error == EAGAIN && skipped == 5U, "256 bytes");
	entry_put(data, 0U, units, 255U, SMB_ATTRIBUTE_ARCHIVE, 0U, 1U);
	offset = 0U;
	error = smb_list_entry(data, ENTRY_HEAD + 510U, &offset, name, &info, &skipped);
	check(error == 0 && strlen(name) == 255U && skipped == 5U, "255 bytes");

	/* Three in a row: a dot, a skipped one and a name; each is passed once. */
	memset(data, 0, sizeof(data));
	length = ENTRY_HEAD + 8U;
	units[0] = '.';
	entry_put(data, (uint32_t)length, units, 1U, SMB_ATTRIBUTE_DIRECTORY, 0U, 1U);
	entry_put(data + length, (uint32_t)length, slash, 3U, SMB_ATTRIBUTE_ARCHIVE, 0U, 2U);
	units[0] = 'z';
	entry_put(data + 2U * length, 0U, units, 1U, SMB_ATTRIBUTE_ARCHIVE, 0U, 3U);
	at = 2U * length + ENTRY_HEAD + 2U;
	offset = 0U;
	skipped = 0U;
	error = smb_list_entry(data, at, &offset, name, &info, &skipped);
	check(error == 0 && strcmp(name, "z") == 0 && info.file_id == 3U && skipped == 1U && offset == at, "the third");
	error = smb_list_entry(data, at, &offset, name, &info, &skipped);
	check(error == EAGAIN && skipped == 1U, "no more");
}

/* The next entry's place and the name's length at their edges, and every cut of a listing. */
static void
test_entry_boundaries(void)
{
	uint8_t data[1024];
	uint8_t *copy;
	uint16_t units[2];
	struct smb_info info;
	char name[NAME_ROOM];
	size_t offset;
	size_t size;
	size_t length;
	size_t cut;
	unsigned given;
	int error;

	(void)snprintf(context, sizeof(context), "entry boundaries");
	units[0] = 'a';
	units[1] = 'b';
	memset(data, 0, sizeof(data));
	entry_put(data, 0U, units, 2U, SMB_ATTRIBUTE_ARCHIVE, 0U, 1U);
	size = ENTRY_HEAD + 4U;

	/* Nothing, an offset at or past the end, and an entry without its fixed part. */
	offset = 0U;
	check(smb_list_entry(NULL, 0U, &offset, name, &info, NULL) == EAGAIN, "nothing");
	offset = size;
	check(smb_list_entry(data, size, &offset, name, &info, NULL) == EAGAIN, "at the end");
	offset = size + 8U;
	check(smb_list_entry(data, size, &offset, name, &info, NULL) == EAGAIN, "past the end");
	offset = 0U;
	check(smb_list_entry(data, ENTRY_HEAD - 1U, &offset, name, &info, NULL) == EPROTO && offset == 0U, "too short");

	/* The next one before 104, past what is left, and exactly what is left. */
	smb_put32(data, ENTRY_HEAD - 1U);
	check(smb_list_entry(data, size, &offset, name, &info, NULL) == EPROTO && offset == 0U, "next too near");
	smb_put32(data, (uint32_t)size + 1U);
	check(smb_list_entry(data, size, &offset, name, &info, NULL) == EPROTO && offset == 0U, "next too far");
	smb_put32(data, (uint32_t)size);
	check(smb_list_entry(data, size, &offset, name, &info, NULL) == 0 && offset == size, "next at the end");
	check(smb_list_entry(data, size, &offset, name, &info, NULL) == EAGAIN, "then nothing");

	/* The name to the last byte of the entry, and one past it. */
	smb_put32(data, 0U);
	smb_put32(data + 60, 4U);
	offset = 0U;
	check(smb_list_entry(data, size, &offset, name, &info, NULL) == 0 && strcmp(name, "ab") == 0, "the whole name");
	smb_put32(data + 60, 5U);
	offset = 0U;
	check(smb_list_entry(data, size, &offset, name, &info, NULL) == EPROTO && offset == 0U, "past the entry");
	smb_put32(data + 60, 0xffffffffU);
	check(smb_list_entry(data, size, &offset, name, &info, NULL) == EPROTO, "far past the entry");
	smb_put32(data + 60, 4U);
	smb_put32(data, ENTRY_HEAD);
	offset = 0U;
	check(smb_list_entry(data, size, &offset, name, &info, NULL) == EPROTO, "past the next one");

	/* Three entries, cut at every length, into a buffer of exactly that size. */
	memset(data, 0, sizeof(data));
	length = ENTRY_HEAD + 8U;
	entry_put(data, (uint32_t)length, units, 2U, SMB_ATTRIBUTE_ARCHIVE, 0U, 1U);
	entry_put(data + length, (uint32_t)length, units, 2U, SMB_ATTRIBUTE_ARCHIVE, 0U, 2U);
	entry_put(data + 2U * length, 0U, units, 2U, SMB_ATTRIBUTE_ARCHIVE, 0U, 3U);
	size = 2U * length + ENTRY_HEAD + 4U;
	for (cut = 0U; cut <= size; cut++) {
		copy = malloc(cut + 1U);
		if (copy == NULL)
			exit(2);
		memcpy(copy, data, cut);
		offset = 0U;
		given = 0U;
		for (;;) {
			error = smb_list_entry(copy, cut, &offset, name, &info, NULL);
			if (error != 0)
				break;
			given++;
		}
		check(error == EAGAIN || error == EPROTO, "a cut ends");
		check(given <= 3U && (cut != size || given == 3U), "the entries of a cut");
		free(copy);
	}
}

/* Random bytes, and random bytes with plausible places, always end. */
static void
test_entry_random(void)
{
	uint8_t *data;
	struct smb_info info;
	char name[NAME_ROOM];
	size_t offset;
	size_t size;
	size_t index;
	size_t at;
	size_t steps;
	size_t skipped;
	unsigned round;
	int error;

	(void)snprintf(context, sizeof(context), "random entries");
	for (round = 0U; round < 20000U; round++) {
		/* A buffer of exactly its size, so that a read past it is seen. */
		size = (size_t)rand() % 600U;
		data = malloc(size + (size == 0U));
		if (data == NULL)
			exit(2);
		for (index = 0U; index < size; index++)
			data[index] = (uint8_t)rand();

		/* Every other one has places near the right ones. */
		if (round % 2U != 0U) {
			for (at = 0U; at + ENTRY_HEAD <= size; at += 112U) {
				smb_put32(data + at, (uint32_t)(96 + rand() % 40));
				smb_put32(data + at + 60, (uint32_t)(rand() % 12));
			}
		}

		/* Takes entries until it ends; each step passes an entry. */
		offset = 0U;
		steps = 0U;
		skipped = 0U;
		for (;;) {
			error = smb_list_entry(data, size, &offset, name, &info, &skipped);
			if (error != 0)
				break;
			steps++;
			if (steps > size)
				break;
		}
		check((error == EAGAIN || error == EPROTO) && steps <= size, "it ends");
		free(data);
	}
}

/* The judgement of answers a server does not give here, built by hand (MS-SMB2 2.2.34 and 2.2.38). */
static void
test_answers(void)
{
	struct smb_group group;
	struct smb_pending pending;
	uint8_t message[512];
	uint8_t *body;
	uint8_t *data;
	uint32_t status;
	int error;

	(void)snprintf(context, sizeof(context), "answers");
	body = message + SMB_HEADER_SIZE;
	data = message + SMB_HEADER_SIZE + 8U;

	/* A FileAllInformation: too short, then cut to 100 bytes with no id and a reparse point. */
	memset(&group, 0, sizeof(group));
	memset(&pending, 0, sizeof(pending));
	group.reply.type = SMB_REPLY_LOOK;
	pending.command = SMB_COMMAND_QUERY_INFO;
	pending.part = 1U;
	pending.want = 4096U;
	memset(message, 0, sizeof(message));
	smb_put16(body, 9U);
	smb_put16(body + 2, 72U);
	smb_put32(body + 4, 99U);
	status = 0U;
	error = smb_path_answer(NULL, &group, &pending, message, 72U + 99U, &status);
	check(error == EPROTO, "too short");
	smb_put32(body + 4, 100U);
	smb_put32(data + 32, SMB_ATTRIBUTE_REPARSE);
	smb_put64(data + 48, 5U);
	smb_put32(data + 56, 3U);
	status = SMB_STATUS_BUFFER_OVERFLOW;
	error = smb_path_answer(NULL, &group, &pending, message, 72U + 100U, &status);
	check(error == 0 && status == 0U, "cut to 100 bytes is enough");
	check(group.reply.info.size == 5U && group.reply.info.links == 3U, "the facts");
	check(group.reply.info.kind == SMB_KIND_OTHER, "a reparse point of an unknown tag");
	check((group.reply.info.have & (SMB_INFO_ID | SMB_INFO_TAG)) == 0U, "no id and no tag");
	smb_put64(data + 64, ~(uint64_t)0);
	status = 0U;
	error = smb_path_answer(NULL, &group, &pending, message, 72U + 100U, &status);
	check(error == 0 && (group.reply.info.have & SMB_INFO_ID) == 0U, "an id of all ones");

	/* More than was asked, a place before the data, a failure with nothing to read. */
	pending.want = 99U;
	status = 0U;
	check(smb_path_answer(NULL, &group, &pending, message, 72U + 100U, &status) == EPROTO, "more than asked");
	pending.want = 4096U;
	smb_put16(body + 2, 70U);
	check(smb_path_answer(NULL, &group, &pending, message, 72U + 100U, &status) == EPROTO, "a place before the data");
	smb_put16(body + 2, 72U);
	status = STATUS_DENIED;
	check(smb_path_answer(NULL, &group, &pending, message, 72U, &status) == 0 && status == STATUS_DENIED, "a failure");

	/* The tag: a failure or a short answer leaves all as it was and counts as none. */
	pending.part = 2U;
	group.reply.info.kind = SMB_KIND_OTHER;
	status = STATUS_DENIED;
	error = smb_path_answer(NULL, &group, &pending, message, 72U, &status);
	check(error == 0 && status == 0U && group.reply.info.kind == SMB_KIND_OTHER, "no tag");
	smb_put32(body + 4, 4U);
	status = 0U;
	error = smb_path_answer(NULL, &group, &pending, message, 72U + 4U, &status);
	check(error == 0 && (group.reply.info.have & SMB_INFO_TAG) == 0U, "a short tag");
	smb_put32(body + 4, 8U);
	smb_put32(data + 4, 0x80000013U);
	error = smb_path_answer(NULL, &group, &pending, message, 72U + 8U, &status);
	check(error == 0 && group.reply.info.kind == SMB_KIND_FILE && group.reply.info.reparse_tag == 0x80000013U,
	    "a deduplicated file");

	/* The room: no block, a block too large, and counts that overflow. */
	memset(&group, 0, sizeof(group));
	group.reply.type = SMB_REPLY_SPACE;
	pending.part = 1U;
	pending.want = 32U;
	memset(data, 0, 32U);
	smb_put32(body + 4, 32U);
	status = 0U;
	check(smb_path_answer(NULL, &group, &pending, message, 72U + 32U, &status) == EPROTO, "no block");
	smb_put32(data + 24, 0x10000U);
	smb_put32(data + 28, 0x10000U);
	check(smb_path_answer(NULL, &group, &pending, message, 72U + 32U, &status) == EPROTO, "a block too large");
	smb_put32(data + 24, 8U);
	smb_put32(data + 28, 512U);
	smb_put64(data, ~(uint64_t)0 / 2U);
	smb_put64(data + 8, 10U);
	smb_put64(data + 16, 20U);
	error = smb_path_answer(NULL, &group, &pending, message, 72U + 32U, &status);
	check(error == 0 && group.reply.space.total == ~(uint64_t)0, "the total stops at the most");
	check(group.reply.space.available == 40960U && group.reply.space.free == 81920U, "the others");
	check(group.reply.space.block_size == 4096U, "the block");
	smb_put32(body + 4, 31U);
	check(smb_path_answer(NULL, &group, &pending, message, 72U + 31U, &status) == EPROTO, "a short room");

	/* A listing: its end, a success without bytes, and a place outside the message. */
	memset(&group, 0, sizeof(group));
	group.reply.type = SMB_REPLY_LIST;
	pending.command = SMB_COMMAND_QUERY_DIRECTORY;
	pending.want = 65536U;
	status = SMB_STATUS_NO_MORE_FILES;
	error = smb_path_answer(NULL, &group, &pending, message, 72U, &status);
	check(error == 0 && status == 0U && group.reply.end == 1 && group.reply.data == NULL, "no more files");
	group.reply.end = 0;
	status = SMB_STATUS_NO_SUCH_FILE;
	error = smb_path_answer(NULL, &group, &pending, message, 72U, &status);
	check(error == 0 && status == 0U && group.reply.end == 1, "no such file");
	group.reply.end = 0;
	smb_put32(body + 4, 0U);
	status = 0U;
	error = smb_path_answer(NULL, &group, &pending, message, 72U, &status);
	check(error == 0 && group.reply.end == 1 && group.reply.data == NULL && group.reply.size == 0U, "no bytes");
	smb_put32(body + 4, 200U);
	check(smb_path_answer(NULL, &group, &pending, message, 72U + 100U, &status) == EPROTO, "outside the message");
	smb_put16(body, 8U);
	check(smb_path_answer(NULL, &group, &pending, message, 72U + 200U, &status) == EPROTO, "a wrong size of the body");

	/* A request on paths sends no other command. */
	pending.command = SMB_COMMAND_ECHO;
	status = 0U;
	check(smb_path_answer(NULL, &group, &pending, message, 68U, &status) == EPROTO, "another command");
}
