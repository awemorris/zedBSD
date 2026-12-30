/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the SMB backend of Remote Files (smb.h) on the host: lists, looks,
 * links, opens, reads, space, the refused changes, the life of a connection,
 * stopping and giving up, and several threads at once, against the fake server
 * or against a Samba of our own.
 *
 *   remote-smb-host-test fake SERVER DIRECTORY SHARE
 *   remote-smb-host-test samba PORT PASSWORD_FILE DIRECTORY SHARE
 *
 * SERVER is tests/smb-server-fake.py, DIRECTORY takes the logs and SHARE is
 * the directory the server shares; the test fills it.  SHARE/../outside is
 * what a link leads to when it leaves the share.
 */

#include "tests/smb-client-link.h"
#include "userland/desktop/remotefiles/smb.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <pwd.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define PATH_SIZE	1024
#define MIB		(1024U * 1024U)
#define BIG_SIZE	(64U * MIB)
#define THREADS		4
#define JAPANESE	"\xe3\x83\x95\xe3\x82\xa9\xe3\x83\xab\xe3\x83\x80"
#define JAPANESE_FILE	"\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e.txt"

/* One name a list told. */
struct listed {
	char name[256];
	struct rf_info info;
};

struct listing {
	struct listed *items;
	size_t count;
	size_t room;
};

/* What the sink of a read checks. */
struct sunk {
	uint8_t *seen;
	uint64_t base;
	uint64_t length;
	int bad;
	int stop_at;		/* 0: never; else after that many pieces */
	int pieces;
	int action;		/* 1: stop the connection, 2: give the call up, 3: fail */
	void *server;
	atomic_int *given_up;
};

static const char *share_root;
static const char *fake_script;
static const char *password_text;
static const char *account;
static unsigned samba_port;
static int samba;

static unsigned char
pattern_byte(
	uint64_t at)
{
	return (unsigned char)(at * 31U + (at >> 9));
}

static void
path_in(
	char *out,
	const char *name)
{
	(void)snprintf(out, PATH_SIZE, "%s/%s", share_root, name);
}

static void
make_folder(
	const char *name)
{
	char path[PATH_SIZE];

	path_in(path, name);
	if (mkdir(path, 0755) != 0 && errno != EEXIST) {
		printf("FAIL: cannot make %s\n", path);
		exit(2);
	}
}

static void
make_file(
	const char *name,
	uint64_t size,
	mode_t mode)
{
	static unsigned char buffer[65536];
	char path[PATH_SIZE];
	uint64_t at;
	size_t piece;
	size_t index;
	int made;

	path_in(path, name);
	made = open(path, O_WRONLY | O_CREAT | O_EXCL, 0644);
	if (made < 0) {
		printf("FAIL: cannot make %s\n", path);
		exit(2);
	}
	for (at = 0; at < size; at += piece) {
		piece = sizeof(buffer);
		if (size - at < piece)
			piece = (size_t)(size - at);
		for (index = 0; index < piece; index++)
			buffer[index] = pattern_byte(at + index);
		if (write(made, buffer, piece) != (ssize_t)piece) {
			printf("FAIL: cannot write %s\n", path);
			exit(2);
		}
	}
	(void)fchmod(made, mode);
	(void)close(made);
}

static void
make_link(
	const char *name,
	const char *target)
{
	char path[PATH_SIZE];

	path_in(path, name);
	if (symlink(target, path) != 0) {
		printf("FAIL: cannot link %s\n", path);
		exit(2);
	}
}

/* The files of the matrix. */
static void
make_tree(
	void)
{
	char name[PATH_SIZE];
	char path[PATH_SIZE];
	unsigned index;

	make_folder("empty");
	make_folder("one");
	make_file("one/file", 1, 0644);
	make_folder("many300");
	for (index = 0; index < 300; index++) {
		(void)snprintf(name, sizeof(name), "many300/f%03u", index);
		make_file(name, index % 7, 0644);
	}
	make_folder("many5000");
	for (index = 0; index < 5000; index++) {
		(void)snprintf(name, sizeof(name), "many5000/n%04u", index);
		make_file(name, 0, 0644);
	}
	make_folder(JAPANESE);
	make_file(JAPANESE "/" JAPANESE_FILE, 100, 0644);
	make_file("Mixed Case.TXT", 3, 0644);
	make_folder("deep");
	make_folder("deep/folder");
	make_file("deep/folder/inside", 12, 0644);
	make_folder("data");
	make_file("data/zero", 0, 0644);
	make_file("data/one", 1, 0644);
	make_file("data/less", MIB - 1U, 0644);
	make_file("data/mib", MIB, 0644);
	make_file("data/more", MIB + 1U, 0644);
	make_file("data/big", BIG_SIZE, 0644);
	make_file("data/locked", 5, 0444);
	make_folder("links");
	make_link("links/to-file", "../data/mib");
	make_link("links/to-folder", "../one");
	make_link("links/dead", "nowhere");
	(void)snprintf(path, sizeof(path), "%s/../outside", share_root);
	(void)mkdir(path, 0755);
	make_link("links/out", "../../outside");
}

static int
ask_password(
	void *context,
	const struct rf_question *question,
	struct rf_answer *answer)
{
	(void)context;
	(void)question;
	answer->yes = 1;
	(void)snprintf(answer->secret, sizeof(answer->secret), "%s", password_text);
	return 0;
}

/* Opens the backend; returns the errno. */
static int
connect_backend(
	unsigned port,
	const char *place,
	const char *folder,
	struct rf_call *call,
	void **server)
{
	struct rf_target target;
	struct rf_asker asker;

	memset(&target, 0, sizeof(target));
	target.host = "127.0.0.1";
	target.port = port;
	target.user = account;
	target.domain = "";
	target.place = place;
	target.folder = folder;
	target.key_file = "";
	asker.ask = ask_password;
	asker.context = NULL;
	rf_call_begin(call, NULL, 60000, 0);
	return rf_smb_backend.open(&target, &asker, call, server);
}

static void
call_new(
	struct rf_call *call)
{
	rf_call_begin(call, NULL, 120000, 0);
}

static int
collect(
	void *context,
	const char *name,
	const struct rf_info *info)
{
	struct listing *listing;

	listing = context;
	if (listing->count == listing->room) {
		listing->room = listing->room * 2 + 64;
		listing->items = realloc(listing->items, listing->room * sizeof(*listing->items));
		if (listing->items == NULL)
			return ENOMEM;
	}
	(void)snprintf(listing->items[listing->count].name, sizeof(listing->items[0].name), "%s", name);
	listing->items[listing->count].info = *info;
	listing->count++;
	return 0;
}

static struct listed *
listing_find(
	const struct listing *listing,
	const char *name)
{
	size_t index;

	for (index = 0; index < listing->count; index++) {
		if (strcmp(listing->items[index].name, name) == 0)
			return &listing->items[index];
	}
	return NULL;
}

static int
times_equal(
	const struct timespec *told,
	const struct timespec *disk)
{
	return told->tv_sec == disk->tv_sec && told->tv_nsec == disk->tv_nsec / 100 * 100;
}

/* Checks a file or folder the server told against the one on the disk. */
static void
check_info(
	const struct rf_info *info,
	const struct stat *status,
	int followed,
	const char *what)
{
	enum rf_kind kind;

	kind = S_ISDIR(status->st_mode) ? RF_KIND_FOLDER : RF_KIND_FILE;
	check(info->kind == kind, what);
	if (kind == RF_KIND_FILE) {
		check(info->size == (uint64_t)status->st_size, "the size");
		check(info->mode == ((status->st_mode & 0222) == 0 ? 0444U : 0644U), "the mode of a file");
	} else {
		check(info->mode == 0755U, "the mode of a folder");
	}
	check((info->known & RF_INFO_MODIFIED) != 0 && times_equal(&info->modified, &status->st_mtim), "the time");
	check((info->known & RF_INFO_CHANGED) != 0, "a change time");
	if (followed == 0)
		check((info->known & RF_INFO_ID) != 0 && info->id == (uint64_t)status->st_ino, "the identity");
}

/* Lists a folder and compares every name with the disk; links as the server tells them. */
static void
check_folder(
	void *server,
	const char *path,
	const char *disk)
{
	struct listing listing;
	struct rf_call call;
	struct listed *item;
	struct dirent *entry;
	struct stat status;
	struct stat target;
	DIR *folder;
	char full[PATH_SIZE];
	char child[PATH_SIZE * 2];
	size_t expected;
	int error;

	memset(&listing, 0, sizeof(listing));
	call_new(&call);
	error = rf_smb_backend.list(server, &call, path, collect, &listing);
	check(error == 0, "listed");
	if (error != 0)
		printf("  list \"%s\": %d (%s) %s\n", path, error, strerror(error), call.detail);

	path_in(full, disk);
	folder = opendir(full);
	check(folder != NULL, "the disk's folder");
	expected = 0;
	while (folder != NULL) {
		entry = readdir(folder);
		if (entry == NULL)
			break;
		if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
			continue;
		(void)snprintf(child, sizeof(child), "%s/%s", full, entry->d_name);
		(void)lstat(child, &status);
		item = listing_find(&listing, entry->d_name);
		if (S_ISLNK(status.st_mode)) {
			/* Samba follows what stays in the share; the fake server follows none. */
			if (samba != 0 && stat(child, &target) == 0 && strcmp(entry->d_name, "out") != 0) {
				expected++;
				check(item != NULL, "a followed link is listed");
				if (item != NULL)
					check_info(&item->info, &target, 1, "a followed link's kind");
			} else if (item != NULL) {
				expected++;
				check(item->info.kind == RF_KIND_OTHER, "an unfollowed link is nothing shown");
			}
			continue;
		}
		expected++;
		check(item != NULL, "a name is listed");
		if (item != NULL)
			check_info(&item->info, &status, 0, "the kind");
		else
			printf("  missing \"%s\"\n", entry->d_name);
	}
	if (folder != NULL)
		(void)closedir(folder);
	check(listing.count == expected, "no name more than the disk's");
	free(listing.items);
}

static void
test_lists(
	void *server)
{
	struct rf_call call;
	struct listing listing;
	struct rf_info info;
	int error;

	(void)snprintf(context, sizeof(context), "%s", "lists");
	check_folder(server, "", "");
	check_folder(server, "empty", "empty");
	check_folder(server, "one", "one");
	check_folder(server, "many300", "many300");
	check_folder(server, "many5000", "many5000");
	check_folder(server, JAPANESE, JAPANESE);
	check_folder(server, "deep/folder", "deep/folder");
	check_folder(server, "data", "data");
	check_folder(server, "links", "links");

	memset(&listing, 0, sizeof(listing));
	call_new(&call);
	error = rf_smb_backend.list(server, &call, "data/one", collect, &listing);
	check(error == ENOTDIR, "a list of a file");
	call_new(&call);
	error = rf_smb_backend.list(server, &call, "nothere", collect, &listing);
	check(error == ENOENT, "a list of a missing folder");
	free(listing.items);

	(void)snprintf(context, sizeof(context), "%s", "looks");
	call_new(&call);
	error = rf_smb_backend.look(server, &call, "", 1, &info);
	check(error == 0 && info.kind == RF_KIND_FOLDER, "the top");
	call_new(&call);
	error = rf_smb_backend.look(server, &call, "data/mib", 0, &info);
	check(error == 0 && info.kind == RF_KIND_FILE && info.size == MIB, "a file");
	call_new(&call);
	error = rf_smb_backend.look(server, &call, JAPANESE "/" JAPANESE_FILE, 0, &info);
	check(error == 0 && info.kind == RF_KIND_FILE && info.size == 100, "a Japanese name");
	call_new(&call);
	error = rf_smb_backend.look(server, &call, "Mixed Case.TXT", 0, &info);
	check(error == 0 && info.size == 3, "a name with capitals");
	call_new(&call);
	error = rf_smb_backend.look(server, &call, "data/locked", 0, &info);
	check(error == 0 && info.mode == 0444U, "a read-only file");
	call_new(&call);
	error = rf_smb_backend.look(server, &call, "nothere", 0, &info);
	check(error == ENOENT, "a missing name");
}

/* The links: what the server lets be opened is told as its target, both ways. */
static void
test_links(
	void *server)
{
	struct rf_call call;
	struct rf_info info;
	struct listing listing;
	struct listed *item;
	int error;

	(void)snprintf(context, sizeof(context), "%s", "links");
	call_new(&call);
	error = rf_smb_backend.look(server, &call, "links/to-file", 1, &info);
	if (samba != 0) {
		check(error == 0 && info.kind == RF_KIND_FILE && info.size == MIB, "a link to a file");
	} else {
		check(error == 0 && info.kind == RF_KIND_OTHER, "a link not opened stays");
	}
	call_new(&call);
	error = rf_smb_backend.look(server, &call, "links/to-folder", 1, &info);
	if (samba != 0)
		check(error == 0 && info.kind == RF_KIND_FOLDER, "a link to a folder");
	else
		check(error == 0 && info.kind == RF_KIND_OTHER, "a folder link not opened stays");

	memset(&listing, 0, sizeof(listing));
	call_new(&call);
	error = rf_smb_backend.list(server, &call, "links", collect, &listing);
	check(error == 0, "listed");
	item = listing_find(&listing, "dead");
	check(item == NULL || item->info.kind == RF_KIND_OTHER, "a dead link is nothing shown");
	item = listing_find(&listing, "out");
	check(item == NULL || item->info.kind == RF_KIND_OTHER, "a link out of the share is nothing shown");
	free(listing.items);

	call_new(&call);
	error = rf_smb_backend.read_link(server, &call, "links/to-file", context, sizeof(context));
	check(error == EINVAL, "no link to read");
}

/* The bytes of one piece: each only once, the right ones, inside the range. */
static int
take(
	void *context_of,
	uint64_t offset,
	const void *bytes,
	size_t size)
{
	struct sunk *sunk;
	const unsigned char *data;
	size_t index;
	uint64_t at;

	sunk = context_of;
	data = bytes;
	if (size > MIB || offset < sunk->base || offset - sunk->base + size > sunk->length) {
		sunk->bad++;
		return EINVAL;
	}
	for (index = 0; index < size; index++) {
		at = offset + index;
		if (data[index] != pattern_byte(at))
			sunk->bad++;
		sunk->seen[at - sunk->base]++;
	}
	sunk->pieces++;
	if (sunk->stop_at != 0 && sunk->pieces == sunk->stop_at) {
		if (sunk->action == 1) {
			rf_smb_backend.stop(sunk->server);
		} else if (sunk->action == 2) {
			atomic_store(sunk->given_up, 1);
		} else {
			return EDQUOT;
		}
	}
	return 0;
}

/* Reads a range of an open file of size bytes and checks what came. */
static void
read_range(
	void *server,
	struct rf_file *file,
	uint64_t size,
	uint64_t offset,
	uint64_t length)
{
	struct rf_call call;
	struct sunk sunk;
	uint64_t end;
	uint64_t covered;
	uint64_t at;
	int wrong;
	int error;

	memset(&sunk, 0, sizeof(sunk));
	sunk.base = offset;
	sunk.length = length;
	sunk.seen = calloc((size_t)length + 1U, 1);
	end = UINT64_MAX;
	call_new(&call);
	error = rf_smb_backend.read(server, &call, file, offset, length, take, &sunk, &end);
	check(error == 0, "read");
	if (error != 0)
		printf("  read %llu+%llu: %d (%s) %s\n", (unsigned long long)offset, (unsigned long long)length, error, strerror(error), call.detail);
	covered = 0;
	if (offset < size)
		covered = size - offset;
	if (covered > length)
		covered = length;
	wrong = 0;
	for (at = 0; at < length; at++) {
		if (sunk.seen[at] != (at < covered ? 1 : 0))
			wrong++;
	}
	check(wrong == 0 && sunk.bad == 0, "every byte once and right");
	if (wrong != 0 || sunk.bad != 0) {
		printf("  read %llu+%llu of %llu: %d wrong, %d bad, %d pieces, end %llu\n", (unsigned long long)offset,
			(unsigned long long)length, (unsigned long long)size, wrong, sunk.bad, sunk.pieces, (unsigned long long)end);
	}
	if (offset + length > size) {
		check(end == size, "the end is told");
		if (end != size)
			printf("  end %llu size %llu offset %llu\n", (unsigned long long)end, (unsigned long long)size, (unsigned long long)offset);
	} else {
		check(end == UINT64_MAX || end == size, "no other end");
	}
	free(sunk.seen);
}

static struct rf_file *
open_read(
	void *server,
	const char *path,
	struct rf_info *info)
{
	struct rf_call call;
	struct rf_file *file;
	int error;

	call_new(&call);
	file = NULL;
	error = rf_smb_backend.open_file(server, &call, path, RF_OPEN_READ, 0, info, &file);
	check(error == 0, "opened");
	if (error != 0)
		printf("  open \"%s\": %d (%s) %s\n", path, error, strerror(error), call.detail);
	return file;
}

static void
close_read(
	void *server,
	struct rf_file *file,
	uint64_t size)
{
	struct rf_call call;
	struct rf_info info;
	int error;

	call_new(&call);
	error = rf_smb_backend.close_file(server, &call, file, &info);
	check(error == 0 && info.kind == RF_KIND_FILE && info.size == size, "closed and told");
}

static void
test_reads(
	void *server,
	int big)
{
	static const struct {
		const char *path;
		uint64_t size;
	} files[] = {
		{ "data/zero", 0 }, { "data/one", 1 }, { "data/less", MIB - 1U }, { "data/mib", MIB },
		{ "data/more", MIB + 1U }, { "data/big", BIG_SIZE }
	};
	struct rf_info info;
	struct rf_info listed;
	struct rf_file *file;
	struct rf_call call;
	unsigned index;
	uint64_t size;

	(void)snprintf(context, sizeof(context), "%s", "reads");
	for (index = 0; index < 6; index++) {
		size = files[index].size;
		if (size == BIG_SIZE && big == 0)
			continue;
		file = open_read(server, files[index].path, &info);
		if (file == NULL)
			continue;
		check(info.kind == RF_KIND_FILE && info.size == size, "what the open told");

		/* The open tells the same version as a look, so the cache keeps the file. */
		call_new(&call);
		check(rf_smb_backend.look(server, &call, files[index].path, 1, &listed) == 0, "looked");
		check(listed.size == info.size && listed.modified.tv_sec == info.modified.tv_sec &&
		      listed.modified.tv_nsec == info.modified.tv_nsec, "the same version");

		read_range(server, file, size, 0, size + 1000U);
		if (size != 0) {
			read_range(server, file, size, 0, size);
			read_range(server, file, size, size / 2, size);
			read_range(server, file, size, size - 1U, 1);
		}
		read_range(server, file, size, size, 100);
		read_range(server, file, size, size + 5000U, 100);
		if (size == BIG_SIZE)
			read_range(server, file, size, 3U * MIB + 7U, 10U * MIB);
		close_read(server, file, size);
	}
}

/* The names, sizes and times of the whole share, one line each. */
static void
snapshot(
	const char *folder,
	char **text,
	size_t *used)
{
	struct dirent *entry;
	struct stat status;
	DIR *stream;
	char path[PATH_SIZE * 2];
	int length;

	stream = opendir(folder);
	if (stream == NULL)
		return;
	for (;;) {
		entry = readdir(stream);
		if (entry == NULL)
			break;
		if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
			continue;
		(void)snprintf(path, sizeof(path), "%s/%s", folder, entry->d_name);
		(void)lstat(path, &status);
		*text = realloc(*text, *used + sizeof(path) + 128);
		length = snprintf(*text + *used, sizeof(path) + 128, "%s %o %lld %lld.%ld\n", path, (unsigned)status.st_mode,
			(long long)status.st_size, (long long)status.st_mtim.tv_sec, status.st_mtim.tv_nsec);
		*used += (size_t)length;
		if (S_ISDIR(status.st_mode))
			snapshot(path, text, used);
	}
	(void)closedir(stream);
}

static void
test_changes(
	void *server)
{
	struct rf_call call;
	struct rf_info info;
	struct rf_file *file;
	struct rf_file *made;
	char *before;
	char *after;
	size_t before_used;
	size_t after_used;

	(void)snprintf(context, sizeof(context), "%s", "changes");
	before = NULL;
	before_used = 0;
	snapshot(share_root, &before, &before_used);

	file = open_read(server, "data/mib", &info);
	call_new(&call);
	made = NULL;
	check(rf_smb_backend.open_file(server, &call, "data/mib", RF_OPEN_WRITE, 0644, &info, &made) == EROFS && made == NULL, "open to write");
	check(rf_smb_backend.open_file(server, &call, "data/new", RF_OPEN_READ | RF_OPEN_WRITE | RF_OPEN_NEW, 0644, &info, &made) == EROFS, "open to make");
	check(rf_smb_backend.write(server, &call, file, 0, "x", 1) == EROFS, "write");
	check(rf_smb_backend.resize(server, &call, file, 0) == EROFS, "resize");
	check(rf_smb_backend.flush(server, &call, file) == 0, "flush");
	memset(&info, 0, sizeof(info));
	check(rf_smb_backend.set(server, &call, "data/mib", RF_SET_MODE, &info) == EROFS, "set");
	check(rf_smb_backend.make_folder(server, &call, "newfolder", 0755) == EROFS, "make a folder");
	check(rf_smb_backend.remove_file(server, &call, "data/one") == EROFS, "remove a file");
	check(rf_smb_backend.remove_folder(server, &call, "empty") == EROFS, "remove a folder");
	check(rf_smb_backend.rename(server, &call, "data/one", "data/two", RF_RENAME_REPLACE) == EROFS, "rename");
	close_read(server, file, MIB);

	after = NULL;
	after_used = 0;
	snapshot(share_root, &after, &after_used);
	check(before_used == after_used && memcmp(before, after, before_used) == 0, "nothing changed on the server");
	free(before);
	free(after);
}

static void
test_errors(
	void *server,
	const struct server *fake)
{
	struct rf_call call;
	struct rf_info info;
	struct rf_file *file;
	struct listing listing;
	unsigned before;
	unsigned after;
	int error;

	(void)snprintf(context, sizeof(context), "%s", "errors");
	file = NULL;
	call_new(&call);
	error = rf_smb_backend.open_file(server, &call, "empty", RF_OPEN_READ, 0, &info, &file);
	check(error == EISDIR, "open a folder");
	call_new(&call);
	error = rf_smb_backend.open_file(server, &call, "", RF_OPEN_READ, 0, &info, &file);
	check(error == EISDIR, "open the top");

	before = fake != NULL ? log_count(fake, "request 1 CREATE") : 0;
	call_new(&call);
	error = rf_smb_backend.open_file(server, &call, "nothere", RF_OPEN_READ, 0, &info, &file);
	check(error == ENOENT && file == NULL, "open a missing file");
	check(strcmp(call.detail, "STATUS_OBJECT_NAME_NOT_FOUND") == 0, "the status's name");
	if (fake != NULL) {
		after = log_count(fake, "request 1 CREATE");
		check(after - before == 2, "a missing name is asked twice");

		/* A folder with no reparse point is listed without opening anything. */
		before = after;
		memset(&listing, 0, sizeof(listing));
		call_new(&call);
		check(rf_smb_backend.list(server, &call, "many300", collect, &listing) == 0 && listing.count == 300, "listed");
		after = log_count(fake, "request 1 CREATE");
		check(after - before == 1, "one CREATE for the list, none for the names");
		free(listing.items);
	}
}

static void
test_space(
	void *server)
{
	struct rf_call call;
	struct rf_abilities abilities;
	uint64_t total;
	uint64_t left;
	int error;

	(void)snprintf(context, sizeof(context), "%s", "abilities");
	memset(&abilities, 0, sizeof(abilities));
	rf_smb_backend.abilities(server, &abilities);
	check(abilities.can == (RF_CAN_FOLD | RF_CAN_SPACE | RF_CAN_BROWSE), "what it can");
	check(abilities.read_only == 1 && abilities.time_grain_ns == 100 && abilities.name_max == 255, "the limits");
	check(abilities.read_best != 0 && abilities.read_best <= MIB && abilities.write_best != 0, "the sizes");

	(void)snprintf(context, sizeof(context), "%s", "space");
	total = 0;
	left = 0;
	call_new(&call);
	error = rf_smb_backend.space(server, &call, &total, &left);
	check(error == 0 && total > 0 && left <= total, "the space");
}

/* The closes: files left open go with the server; files closed leave none. */
static void
test_lifecycle(
	unsigned port)
{
	struct rf_call call;
	struct rf_info info;
	struct rf_file *files[3];
	void *server;
	int index;

	(void)snprintf(context, sizeof(context), "%s", "close with files open");
	check(connect_backend(port, "files", "", &call, &server) == 0, "connected");
	for (index = 0; index < 3; index++)
		files[index] = open_read(server, "data/mib", &info);
	read_range(server, files[1], MIB, 0, 1000);
	rf_smb_backend.close(server);

	(void)snprintf(context, sizeof(context), "%s", "close after the files");
	check(connect_backend(port, "files", "", &call, &server) == 0, "connected");
	for (index = 0; index < 3; index++)
		files[index] = open_read(server, "data/one", &info);
	close_read(server, files[1], 1);
	close_read(server, files[0], 1);
	close_read(server, files[2], 1);
	rf_smb_backend.close(server);
}

static void
test_folder_target(
	unsigned port)
{
	struct rf_call call;
	struct rf_info info;
	struct listing listing;
	void *server;

	(void)snprintf(context, sizeof(context), "%s", "folder");
	check(connect_backend(port, "files", "/deep/folder/", &call, &server) == 0, "connected");
	memset(&listing, 0, sizeof(listing));
	call_new(&call);
	check(rf_smb_backend.list(server, &call, "", collect, &listing) == 0 && listing.count == 1 &&
	      listing_find(&listing, "inside") != NULL, "the folder is the top");
	free(listing.items);
	call_new(&call);
	check(rf_smb_backend.look(server, &call, "inside", 0, &info) == 0 && info.size == 12, "a name in it");
	call_new(&call);
	check(rf_smb_backend.look(server, &call, "", 1, &info) == 0 && info.kind == RF_KIND_FOLDER, "the top is a folder");
	rf_smb_backend.close(server);
}

/* Counts the share the tests use among those the server tells. */
static int
find_files_share(
	void *context,
	const char *name,
	const char *note)
{
	int *found;

	(void)note;
	found = context;
	if (strcmp(name, "files") == 0)
		(*found)++;
	return 0;
}

static void
test_no_share(
	unsigned port)
{
	struct rf_call call;
	struct rf_info info;
	struct rf_file *file;
	struct listing listing;
	void *server;
	uint64_t total;
	uint64_t left;
	int found;
	int error;

	(void)snprintf(context, sizeof(context), "%s", "no share");
	check(connect_backend(port, "", "", &call, &server) == 0, "signed in without a share");
	memset(&listing, 0, sizeof(listing));
	call_new(&call);
	error = rf_smb_backend.list(server, &call, "", collect, &listing);
	check(error == ENOENT && strcmp(call.detail, "share: none") == 0, "list");
	call_new(&call);
	check(rf_smb_backend.look(server, &call, "", 1, &info) == ENOENT, "look");
	call_new(&call);
	file = NULL;
	check(rf_smb_backend.open_file(server, &call, "x", RF_OPEN_READ, 0, &info, &file) == ENOENT, "open");
	call_new(&call);
	check(rf_smb_backend.space(server, &call, &total, &left) == ENOENT, "space");
	check(rf_smb_backend.make_folder(server, &call, "x", 0755) == EROFS, "changes");

	/* The list of the host's shares is what such a registration is for. */
	found = 0;
	call_new(&call);
	error = rf_smb_backend.browse(server, &call, find_files_share, &found);
	check(error == 0 && found == 1, "the shares of the host");
	rf_smb_backend.close(server);
}

/* Stops, give ups and a sink's error in the middle of a read. */
static void
test_interrupted(
	unsigned port)
{
	struct rf_call call;
	struct rf_info info;
	struct rf_file *file;
	struct sunk sunk;
	atomic_int given_up;
	void *server;
	uint64_t end;
	int action;
	int error;

	for (action = 1; action <= 3; action++) {
		(void)snprintf(context, sizeof(context), "interrupted read %d", action);
		check(connect_backend(port, "files", "", &call, &server) == 0, "connected");
		file = open_read(server, "data/big", &info);
		memset(&sunk, 0, sizeof(sunk));
		sunk.length = BIG_SIZE;
		sunk.seen = calloc(BIG_SIZE, 1);
		sunk.stop_at = 2;
		sunk.action = action;
		sunk.server = server;
		atomic_init(&given_up, 0);
		sunk.given_up = &given_up;
		end = UINT64_MAX;
		rf_call_begin(&call, &given_up, 60000, 0);
		error = rf_smb_backend.read(server, &call, file, 0, BIG_SIZE, take, &sunk, &end);
		if (action == 1)
			check(error == ENOTCONN && rf_smb_backend.state(server) != 0, "stopped");
		if (action == 2)
			check(error == ECANCELED && rf_smb_backend.state(server) == 0, "given up");
		if (action == 3)
			check(error == EDQUOT, "the sink's error");
		free(sunk.seen);
		if (action != 1) {
			/* The connection is usable after it. */
			read_range(server, file, BIG_SIZE, 1000, 3U * MIB);
			close_read(server, file, BIG_SIZE);
		} else {
			call_new(&call);
			check(rf_smb_backend.close_file(server, &call, file, &info) == 0, "closed after a stop");
		}
		rf_smb_backend.close(server);
	}
}

static void *
read_and_list(
	void *argument)
{
	struct rf_call call;
	struct rf_info info;
	struct rf_file *file;
	struct listing listing;
	struct sunk sunk;
	void *server;
	uint64_t end;
	int round;
	int error;
	int wrong;

	server = argument;
	wrong = 0;
	for (round = 0; round < 3; round++) {
		call_new(&call);
		file = NULL;
		if (rf_smb_backend.open_file(server, &call, "data/more", RF_OPEN_READ, 0, &info, &file) != 0)
			return server;
		memset(&sunk, 0, sizeof(sunk));
		sunk.length = MIB + 1U;
		sunk.seen = calloc(MIB + 1U, 1);
		end = UINT64_MAX;
		error = rf_smb_backend.read(server, &call, file, 0, MIB + 1U, take, &sunk, &end);
		if (error != 0 || sunk.bad != 0)
			wrong = 1;
		free(sunk.seen);
		memset(&listing, 0, sizeof(listing));
		if (rf_smb_backend.list(server, &call, "many300", collect, &listing) != 0 || listing.count != 300)
			wrong = 1;
		free(listing.items);
		if (rf_smb_backend.look(server, &call, "data/one", 0, &info) != 0)
			wrong = 1;
		if (rf_smb_backend.close_file(server, &call, file, &info) != 0)
			wrong = 1;
	}
	return wrong != 0 ? server : NULL;
}

static void
test_threads(
	unsigned port)
{
	struct rf_call call;
	pthread_t threads[THREADS];
	void *server;
	void *answer;
	int index;

	(void)snprintf(context, sizeof(context), "%s", "threads");
	check(connect_backend(port, "files", "", &call, &server) == 0, "connected");
	for (index = 0; index < THREADS; index++)
		(void)pthread_create(&threads[index], NULL, read_and_list, server);
	for (index = 0; index < THREADS; index++) {
		(void)pthread_join(threads[index], &answer);
		check(answer == NULL, "a thread's calls");
	}
	rf_smb_backend.close(server);
}

/* The read and list checks under one configuration of the server. */
static void
run_configuration(
	const char *name,
	const char *const *arguments,
	int big,
	int everything)
{
	struct server server;
	struct rf_call call;
	void *made;
	int error;

	printf("-- %s\n", name);
	(void)snprintf(context, sizeof(context), "%s", name);
	server_start(&server, arguments);
	error = connect_backend((unsigned)server.port, "files", "", &call, &made);
	check(error == 0, "connected");
	if (error != 0) {
		printf("  %d (%s) %s\n", error, strerror(error), call.detail);
		server_stop(&server);
		return;
	}
	test_reads(made, big);
	test_lists(made);
	test_space(made);
	if (everything != 0) {
		test_links(made);
		test_changes(made);
		test_errors(made, &server);
	}
	rf_smb_backend.close(made);
	if (everything != 0) {
		test_lifecycle((unsigned)server.port);
		test_folder_target((unsigned)server.port);
		test_no_share((unsigned)server.port);
		test_interrupted((unsigned)server.port);
		test_threads((unsigned)server.port);
	}
	(void)snprintf(context, sizeof(context), "%s", name);
	server_stop(&server);
}

/* A READ answered with fewer bytes than asked is asked again for the rest. */
static void
run_short_answer(
	void)
{
	static const char *const arguments[] = { "--signing", "hmac", "--fault", "short-read:1", NULL };
	struct server server;
	struct rf_call call;
	struct rf_info info;
	struct rf_file *file;
	void *made;
	unsigned before;

	printf("-- a short answer\n");
	(void)snprintf(context, sizeof(context), "%s", "a short answer");
	server_start(&server, arguments);
	check(connect_backend((unsigned)server.port, "files", "", &call, &made) == 0, "connected");
	file = open_read(made, "data/mib", &info);
	if (file != NULL) {
		before = log_count(&server, "fault 1 short-read");
		read_range(made, file, MIB, 0, MIB);
		check(log_count(&server, "fault 1 short-read") == before + 1U, "the answer was cut");
		close_read(made, file, MIB);
	}
	rf_smb_backend.close(made);
	server_stop(&server);
}

/* The reparse points the fake server lets be opened are told as their targets. */
static void
run_reparse(
	void)
{
	static const char *const arguments[] = { "--reparse", "data/mib=a000000c", "--reparse", "one=a0000003",
						 "--reparse", "data/one=80000014", NULL };
	struct server server;
	struct rf_call call;
	struct rf_info info;
	struct listing listing;
	struct listed *item;
	void *made;

	(void)snprintf(context, sizeof(context), "%s", "reparse points");
	server_start(&server, arguments);
	check(connect_backend((unsigned)server.port, "files", "", &call, &made) == 0, "connected");
	memset(&listing, 0, sizeof(listing));
	call_new(&call);
	check(rf_smb_backend.list(made, &call, "data", collect, &listing) == 0, "listed");
	item = listing_find(&listing, "mib");
	check(item != NULL && item->info.kind == RF_KIND_FILE && item->info.size == MIB, "a followed file in the list");
	item = listing_find(&listing, "one");
	check(item != NULL && item->info.kind == RF_KIND_OTHER, "another tag stays");
	free(listing.items);
	memset(&listing, 0, sizeof(listing));
	call_new(&call);
	check(rf_smb_backend.list(made, &call, "", collect, &listing) == 0, "listed the top");
	item = listing_find(&listing, "one");
	check(item != NULL && item->info.kind == RF_KIND_FOLDER, "a followed junction in the list");
	free(listing.items);
	call_new(&call);
	check(rf_smb_backend.look(made, &call, "data/mib", 0, &info) == 0 && info.kind == RF_KIND_FILE, "look follows the file");
	call_new(&call);
	check(rf_smb_backend.look(made, &call, "one", 0, &info) == 0 && info.kind == RF_KIND_FOLDER, "look follows the junction");
	call_new(&call);
	check(rf_smb_backend.look(made, &call, "data/one", 0, &info) == 0 && info.kind == RF_KIND_OTHER, "look keeps the other tag");
	rf_smb_backend.close(made);
	server_stop(&server);
}

static void
run_fake(
	void)
{
	static const char *const plain[] = { "--signing", "hmac", NULL };
	static const char *const smb21[] = { "--dialect", "210", NULL };
	static const char *const smb311[] = { "--require-signing", NULL };
	static const char *const sealed[] = { "--encrypt-share", NULL };
	static const char *const small[] = { "--signing", "hmac", "--max-io", "65536", NULL };
	static const char *const narrow[] = { "--signing", "hmac", "--credits", "8", NULL };
	
	run_configuration("plain", plain, 1, 1);
	run_configuration("signing required", smb311, 0, 0);
	run_configuration("2.1", smb21, 0, 0);
	run_configuration("encrypted share", sealed, 0, 0);
	run_configuration("small reads", small, 0, 0);
	run_configuration("few credits", narrow, 1, 0);
	run_short_answer();
	run_reparse();
}

static void
run_samba(
	void)
{
	struct rf_call call;
	void *made;

	(void)snprintf(context, sizeof(context), "%s", "samba");
	check(connect_backend(samba_port, "files", "", &call, &made) == 0, "connected");
	test_reads(made, 1);
	test_lists(made);
	test_space(made);
	test_links(made);
	test_changes(made);
	test_errors(made, NULL);
	rf_smb_backend.close(made);
	test_lifecycle(samba_port);
	test_folder_target(samba_port);
	test_interrupted(samba_port);
	test_threads(samba_port);
}

int
main(
	int argc,
	char **argv)
{
	static char secret[128];
	struct passwd *entry;
	FILE *file;

	/* A crash must not lose what was said. */
	(void)setvbuf(stdout, NULL, _IOLBF, 0);
	if (argc == 5 && strcmp(argv[1], "fake") == 0) {
		fake_script = argv[2];
		server_script = fake_script;
		directory = argv[3];
		share_root = argv[4];
		(void)snprintf(share_option, sizeof(share_option), "files=%s", share_root);
		account = "kei";
		password_text = PASSWORD;
		make_tree();
		run_fake();
	} else if (argc == 6 && strcmp(argv[1], "samba") == 0) {
		samba = 1;
		samba_port = (unsigned)strtoul(argv[2], NULL, 10);
		directory = argv[4];
		share_root = argv[5];
		file = fopen(argv[3], "r");
		if (file == NULL || fscanf(file, "%127s", secret) != 1)
			return 2;
		(void)fclose(file);
		entry = getpwuid(getuid());
		if (entry == NULL)
			return 2;
		account = strdup(entry->pw_name);
		password_text = secret;
		make_tree();
		run_samba();
	} else {
		return 2;
	}

	printf("%lu checks, %lu failures\n", checks, failures);
	return failures == 0 ? 0 : 1;
}
