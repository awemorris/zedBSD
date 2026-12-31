/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the SFTP backend (sftp.h) on the host: lists, looks, links, opens,
 * reads and space against the host's sshd on 127.0.0.1, over a relay that
 * delays every byte, against a server that stalls and answers badly, giving
 * calls up at each stage, and after the server is killed; then the changes, the
 * checks of tests/remote-backend-check.c, a full and a read-only file system
 * (where the host lets a user mount one), a write and a close the server does
 * not answer.
 *
 *   remote-sftp-host-test DIRECTORY SCRIPTS
 *
 * DIRECTORY holds the keys and gets the files the servers show; SCRIPTS holds
 * the server programs, their process numbers and the scripted server's log.
 * Both are made by tests/remote-sftp-host-test.sh.  Each server runs in a
 * process group of its own, which is stopped by that group.
 */

#include "userland/desktop/remotefiles/backends.h"
#include "userland/desktop/remotefiles/sftp-connect.h"
#include "userland/desktop/remotefiles/sftp.h"
#include "tests/remote-backend-check.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <pwd.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define PATH_SIZE	1024
#define PIECE_MOST	(1024U * 1024U)
#define BIG_SIZE	(20U * 1024U * 1024U)
#define MANY		20000
#define DELAY_MS	20
#define SERVERS		7

/* One server process the test runs. */
struct sshd {
	const char *name;	/* of its sftp program's wrapper */
	unsigned port;
	pid_t pid;
};

static int failures;
static const char *directory;
static const char *scripts;
static char user_name[128];
static char host_key[512];
static struct sshd servers[SERVERS] = {
	{ "openssh", 0, 0 },
	{ "noext", 0, 0 },
	{ "own", 0, 0 },
	{ "fake", 0, 0 },
	{ "kill", 0, 0 },
	{ "full", 0, 0 },
	{ "rofs", 0, 0 }
};

static void
check(
	int ok,
	const char *what)
{
	if (ok)
		return;
	printf("FAIL: %s\n", what);
	failures++;
}

static void
check_error(
	int error,
	int wanted,
	const char *what)
{
	if (error == wanted)
		return;
	printf("FAIL: %s: %d (%s), wanted %d (%s)\n", what, error, strerror(error), wanted, strerror(wanted));
	failures++;
}

static int64_t
now_ms(
	void)
{
	struct timespec now;

	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static void
sleep_ms(
	int milliseconds)
{
	(void)poll(NULL, 0, milliseconds);
}

static void
path_in(
	char *out,
	const char *base,
	const char *format,
	...)
{
	va_list arguments;
	int length;

	length = snprintf(out, PATH_SIZE, "%s/", base);
	va_start(arguments, format);
	(void)vsnprintf(out + length, (size_t)(PATH_SIZE - length), format, arguments);
	va_end(arguments);
}

static unsigned char
pattern_byte(
	uint64_t at)
{
	return (unsigned char)(at * 31U + (at >> 9));
}

/* Writes a file of size pattern bytes, from offset on. */
static void
write_pattern(
	const char *path,
	uint64_t offset,
	uint64_t size)
{
	unsigned char buffer[65536];
	uint64_t at;
	size_t piece;
	size_t index;
	int made;

	made = open(path, O_WRONLY | O_CREAT, 0644);
	if (made < 0) {
		printf("FAIL: cannot make %s\n", path);
		exit(1);
	}
	(void)lseek(made, (off_t)offset, SEEK_SET);
	for (at = offset; at < offset + size; at += piece) {
		piece = sizeof(buffer);
		if (offset + size - at < piece)
			piece = (size_t)(offset + size - at);
		for (index = 0; index < piece; index++)
			buffer[index] = pattern_byte(at + index);
		if (write(made, buffer, piece) != (ssize_t)piece) {
			printf("FAIL: cannot write %s\n", path);
			exit(1);
		}
	}
	(void)close(made);
}

static void
files_path(
	char *out,
	const char *name)
{
	path_in(out, directory, "files/%s", name);
}

/* The files the matrix reads; made once. */
static void
make_files(
	void)
{
	char path[PATH_SIZE];
	char name[64];
	static const unsigned sizes[] = { 0, 1, 32768, 32769 };
	unsigned index;
	int made;

	path_in(path, directory, "files");
	(void)mkdir(path, 0700);
	files_path(path, "empty");
	(void)mkdir(path, 0755);
	files_path(path, "folder");
	(void)mkdir(path, 0755);
	files_path(path, "folder/inner");
	write_pattern(path, 0, 10);
	files_path(path, "plain");
	made = open(path, O_WRONLY | O_CREAT, 0640);
	(void)write(made, "hello", 5);
	(void)close(made);
	for (index = 0; index < sizeof(sizes) / sizeof(sizes[0]); index++) {
		(void)snprintf(name, sizeof(name), "z%u", sizes[index]);
		files_path(path, name);
		write_pattern(path, 0, sizes[index]);
	}
	files_path(path, "big");
	write_pattern(path, 0, BIG_SIZE);
	files_path(path, "lf");
	(void)symlink("plain", path);
	files_path(path, "ld");
	(void)symlink("folder", path);
	files_path(path, "dead");
	(void)symlink("nowhere", path);
	files_path(path, "self");
	(void)symlink("self", path);
	files_path(path, "fifo");
	(void)mkfifo(path, 0600);
	files_path(path, "noread");
	(void)mkdir(path, 0000);
	files_path(path, "\xff\xfe-bad");
	write_pattern(path, 0, 7);
	files_path(path, "\xe6\x97\xa5\xe6\x9c\xac.txt");
	write_pattern(path, 0, 8);
	files_path(path, "many");
	(void)mkdir(path, 0700);
	for (index = 0; index < MANY; index++) {
		(void)snprintf(name, sizeof(name), "many/n%05u", index);
		files_path(path, name);
		made = open(path, O_WRONLY | O_CREAT, 0600);
		(void)close(made);
	}
}

static unsigned
free_port(
	void)
{
	struct sockaddr_in address;
	socklen_t length = sizeof(address);
	int made;

	made = socket(AF_INET, SOCK_STREAM, 0);
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(0x7f000001U);
	(void)bind(made, (struct sockaddr *)&address, sizeof(address));
	(void)getsockname(made, (struct sockaddr *)&address, &length);
	(void)close(made);
	return ntohs(address.sin_port);
}

static int
connect_port(
	unsigned port)
{
	struct sockaddr_in address;
	int made;

	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(0x7f000001U);
	address.sin_port = htons((uint16_t)port);
	made = socket(AF_INET, SOCK_STREAM, 0);
	if (connect(made, (struct sockaddr *)&address, sizeof(address)) == 0)
		return made;
	(void)close(made);
	return -1;
}

static void
sshd_start(
	struct sshd *server)
{
	char config[PATH_SIZE];
	char log[PATH_SIZE];
	FILE *file;
	int attempt;
	int made;
	int output;
	pid_t child;

	server->port = free_port();
	path_in(config, directory, "%s.config", server->name);
	path_in(log, directory, "%s.log", server->name);
	file = fopen(config, "w");
	if (file == NULL)
		exit(1);
	(void)fprintf(file,
		      "Port %u\nListenAddress 127.0.0.1\nHostKey %s/hostkey\nAuthorizedKeysFile %s/authorized\nStrictModes no\nPidFile none\n"
		      "UsePAM no\nPasswordAuthentication no\nKbdInteractiveAuthentication no\nPerSourcePenalties no\nPermitUserRC no\nMaxStartups 100\nMaxSessions 100\n"
		      "Subsystem sftp %s/sftp-%s\n",
		      server->port, directory, directory, scripts, server->name);
	(void)fclose(file);
	child = fork();
	if (child == 0) {
		(void)setpgid(0, 0);
		output = open(log, O_WRONLY | O_APPEND | O_CREAT, 0600);
		(void)dup2(output, 1);
		(void)dup2(output, 2);
		(void)execl("/usr/sbin/sshd", "/usr/sbin/sshd", "-D", "-e", "-f", config, (char *)NULL);
		_exit(127);
	}
	(void)setpgid(child, child);
	server->pid = child;
	for (attempt = 0; attempt < 200; attempt++) {
		made = connect_port(server->port);
		if (made >= 0) {
			(void)close(made);
			return;
		}
		sleep_ms(50);
	}
	printf("FAIL: the %s server does not listen\n", server->name);
	failures++;
}

static void
sshd_stop(
	struct sshd *server)
{
	int status;

	if (server->pid <= 0)
		return;
	(void)kill(-server->pid, SIGKILL);
	(void)waitpid(server->pid, &status, 0);
	server->pid = 0;
}

/* The sftp program a stall stopped, so that it is never left stopped. */
static pid_t stalled_pid;

/* Stops every server when the test is interrupted. */
static void
interrupted(
	int number)
{
	int index;

	if (stalled_pid > 0)
		(void)kill(stalled_pid, SIGCONT);
	for (index = 0; index < SERVERS; index++) {
		if (servers[index].pid > 0)
			(void)kill(-servers[index].pid, SIGKILL);
	}
	_exit(128 + number);
}

/* A relay that passes every byte on after DELAY_MS, both ways. */
struct piece {
	struct piece *next;
	int64_t due;
	size_t size;
};

struct way {
	int from;
	int to;
	pthread_mutex_t lock;
	pthread_cond_t ready;
	struct piece *head;
	struct piece *tail;
	int ended;
	struct way *kept;
};

struct relay {
	int listener;
	unsigned port;
	unsigned target;
};

static pthread_mutex_t ways_lock = PTHREAD_MUTEX_INITIALIZER;
static struct way *ways;

static void *
way_read(
	void *argument)
{
	struct way *way = argument;
	struct piece *piece;
	ssize_t got;

	for (;;) {
		piece = malloc(sizeof(*piece) + 65536U);
		got = read(way->from, piece + 1, 65536U);
		(void)pthread_mutex_lock(&way->lock);
		if (got <= 0) {
			free(piece);
			way->ended = 1;
			(void)pthread_cond_signal(&way->ready);
			(void)pthread_mutex_unlock(&way->lock);
			return NULL;
		}
		piece->next = NULL;
		piece->size = (size_t)got;
		piece->due = now_ms() + DELAY_MS;
		if (way->tail != NULL)
			way->tail->next = piece;
		else
			way->head = piece;
		way->tail = piece;
		(void)pthread_cond_signal(&way->ready);
		(void)pthread_mutex_unlock(&way->lock);
	}
}

static void *
way_write(
	void *argument)
{
	struct way *way = argument;
	struct piece *piece;
	int64_t left;
	size_t done;
	ssize_t wrote;

	for (;;) {
		(void)pthread_mutex_lock(&way->lock);
		while (way->head == NULL && way->ended == 0)
			(void)pthread_cond_wait(&way->ready, &way->lock);
		piece = way->head;
		if (piece != NULL) {
			way->head = piece->next;
			if (way->head == NULL)
				way->tail = NULL;
		}
		(void)pthread_mutex_unlock(&way->lock);
		if (piece == NULL) {
			(void)shutdown(way->to, SHUT_WR);
			return NULL;
		}
		left = piece->due - now_ms();
		if (left > 0)
			sleep_ms((int)left);
		for (done = 0; done < piece->size; done += (size_t)wrote) {
			wrote = write(way->to, (unsigned char *)(piece + 1) + done, piece->size - done);
			if (wrote <= 0)
				break;
		}
		free(piece);
	}
}

static void
way_start(
	int from,
	int to)
{
	struct way *way;
	pthread_t reader;
	pthread_t writer;

	way = calloc(1, sizeof(*way));
	way->from = from;
	way->to = to;
	(void)pthread_mutex_init(&way->lock, NULL);
	(void)pthread_cond_init(&way->ready, NULL);
	(void)pthread_mutex_lock(&ways_lock);
	way->kept = ways;
	ways = way;
	(void)pthread_mutex_unlock(&ways_lock);
	(void)pthread_create(&reader, NULL, way_read, way);
	(void)pthread_detach(reader);
	(void)pthread_create(&writer, NULL, way_write, way);
	(void)pthread_detach(writer);
}

static void *
relay_thread(
	void *argument)
{
	struct relay *relay = argument;
	int client;
	int server;
	int one = 1;

	for (;;) {
		client = accept(relay->listener, NULL, NULL);
		if (client < 0)
			return NULL;
		server = connect_port(relay->target);
		if (server < 0) {
			(void)close(client);
			continue;
		}
		(void)setsockopt(client, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
		(void)setsockopt(server, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
		way_start(client, server);
		way_start(server, client);
	}
}

static void
relay_start(
	struct relay *relay,
	unsigned target)
{
	struct sockaddr_in address;
	socklen_t length = sizeof(address);
	pthread_t thread;

	relay->target = target;
	relay->listener = socket(AF_INET, SOCK_STREAM, 0);
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(0x7f000001U);
	(void)bind(relay->listener, (struct sockaddr *)&address, sizeof(address));
	(void)listen(relay->listener, 16);
	(void)getsockname(relay->listener, (struct sockaddr *)&address, &length);
	relay->port = ntohs(address.sin_port);
	(void)pthread_create(&thread, NULL, relay_thread, relay);
	(void)pthread_detach(thread);
}

/* A HOME of the test's own for a port, with the key and the host key. */
static void
home_make(
	unsigned port)
{
	char home[PATH_SIZE];
	char path[PATH_SIZE];
	FILE *file;

	path_in(home, directory, "home-%u", port);
	(void)mkdir(home, 0700);
	path_in(path, directory, "home-%u/.ssh", port);
	(void)mkdir(path, 0700);
	path_in(path, directory, "home-%u/.ssh/config", port);
	file = fopen(path, "w");
	(void)fprintf(file, "IdentityFile %s/userkey\n", directory);
	(void)fclose(file);
	path_in(path, directory, "home-%u/.ssh/known_hosts", port);
	file = fopen(path, "w");
	(void)fprintf(file, "[127.0.0.1]:%u %s\n", port, host_key);
	(void)fclose(file);
	(void)setenv("HOME", home, 1);
}

static void
begin(
	struct rf_call *call,
	int64_t timeout_ms)
{
	rf_call_begin(call, NULL, timeout_ms, 0);
}

/* Connects to a port; the folder becomes the top.  NULL when it failed. */
static struct rf_sftp_place *
connect_to(
	unsigned port,
	const char *folder)
{
	const struct rf_backend *backend;
	struct rf_target target;
	struct rf_call call;
	void *server = NULL;
	int error;

	home_make(port);
	memset(&target, 0, sizeof(target));
	target.host = "127.0.0.1";
	target.port = port;
	target.user = user_name;
	target.domain = "";
	target.place = "";
	target.folder = folder;
	target.key_file = "";
	backend = rf_backend_find("sftp");
	check(backend == &rf_sftp_backend, "the backend is found by its scheme");
	begin(&call, 30000);
	error = backend->open(&target, NULL, &call, &server);
	if (error != 0) {
		printf("FAIL: connect: %d %s\n", error, call.detail);
		failures++;
		return NULL;
	}
	return server;
}

/* The names of one list. */
struct listed {
	char *name;
	struct rf_info info;
};

struct listing {
	struct listed *names;
	size_t count;
	size_t most;
	size_t fail_at;		/* each returns fail_with at this count */
	int fail_with;
};

static int
listing_each(
	void *context,
	const char *name,
	const struct rf_info *info)
{
	struct listing *listing = context;

	if (listing->fail_with != 0 && listing->count == listing->fail_at)
		return listing->fail_with;
	if (listing->count == listing->most) {
		listing->most = listing->most * 2 + 64;
		listing->names = realloc(listing->names, listing->most * sizeof(*listing->names));
	}
	listing->names[listing->count].name = strdup(name);
	listing->names[listing->count].info = *info;
	listing->count++;
	return 0;
}

static void
listing_free(
	struct listing *listing)
{
	size_t index;

	for (index = 0; index < listing->count; index++)
		free(listing->names[index].name);
	free(listing->names);
	memset(listing, 0, sizeof(*listing));
}

static const struct listed *
listing_find(
	const struct listing *listing,
	const char *name)
{
	size_t index;

	for (index = 0; index < listing->count; index++) {
		if (strcmp(listing->names[index].name, name) == 0)
			return &listing->names[index];
	}
	return NULL;
}

static int
list_in(
	struct rf_sftp_place *place,
	const char *path,
	struct listing *listing,
	int64_t timeout_ms)
{
	struct rf_call call;

	begin(&call, timeout_ms);
	return rf_sftp_backend.list(place, &call, path, listing_each, listing);
}

static int
look_in(
	struct rf_sftp_place *place,
	const char *path,
	int follow,
	struct rf_info *info)
{
	struct rf_call call;

	begin(&call, 30000);
	return rf_sftp_backend.look(place, &call, path, follow, info);
}

static int
open_in(
	struct rf_sftp_place *place,
	const char *path,
	struct rf_file **file,
	struct rf_info *info)
{
	struct rf_call call;

	begin(&call, 30000);
	return rf_sftp_backend.open_file(place, &call, path, RF_OPEN_READ, 0, info, file);
}

static int
close_in(
	struct rf_sftp_place *place,
	struct rf_file *file,
	struct rf_info *info)
{
	struct rf_call call;

	begin(&call, 30000);
	return rf_sftp_backend.close_file(place, &call, file, info);
}

/* What a sink takes: the bytes of a range, in order, and what it does meanwhile. */
struct taking {
	uint64_t offset;
	uint64_t length;
	unsigned char *bytes;
	uint64_t received;
	uint64_t next;		/* the offset the next piece must have */
	int broken;
	int answer;		/* what the sink answers */
	void (*first)(void *context);
	void *first_context;
};

static int
taking_sink(
	void *context,
	uint64_t offset,
	const void *bytes,
	size_t size)
{
	struct taking *taking = context;

	if (taking->first != NULL) {
		taking->first(taking->first_context);
		taking->first = NULL;
	}
	if (taking->answer != 0)
		return taking->answer;
	if (size > PIECE_MOST || size == 0 || offset != taking->next || offset - taking->offset + size > taking->length) {
		taking->broken = 1;
		return 0;
	}
	memcpy(taking->bytes + (offset - taking->offset), bytes, size);
	taking->received += size;
	taking->next += size;
	return 0;
}

static int
read_in(
	struct rf_sftp_place *place,
	struct rf_file *file,
	struct taking *taking,
	uint64_t offset,
	uint64_t length,
	uint64_t *end,
	int64_t timeout_ms,
	char *detail)
{
	struct rf_call call;
	int error;

	taking->offset = offset;
	taking->length = length;
	taking->next = offset;
	taking->received = 0;
	taking->broken = 0;
	taking->bytes = calloc(1, (size_t)length + 1U);
	*end = UINT64_MAX;
	begin(&call, timeout_ms);
	error = rf_sftp_backend.read(place, &call, file, offset, length, taking_sink, taking, end);
	if (detail != NULL)
		(void)snprintf(detail, 256, "%s", call.detail);
	return error;
}

static int
pattern_matches(
	const struct taking *taking)
{
	uint64_t at;

	for (at = 0; at < taking->received; at++) {
		if (taking->bytes[at] != pattern_byte(taking->offset + at))
			return 0;
	}
	return 1;
}

/* Reads a range and checks what comes: how many bytes and the end. */
static void
read_check(
	struct rf_sftp_place *place,
	struct rf_file *file,
	uint64_t offset,
	uint64_t length,
	uint64_t wanted,
	uint64_t wanted_end,
	const char *what)
{
	struct taking taking;
	uint64_t end;
	int error;

	memset(&taking, 0, sizeof(taking));
	error = read_in(place, file, &taking, offset, length, &end, 30000, NULL);
	check_error(error, 0, what);
	if (taking.broken != 0 || taking.received != wanted || !pattern_matches(&taking) || end != wanted_end) {
		printf("FAIL: %s: broken %d, %llu bytes (wanted %llu), end %llu (wanted %llu)\n", what, taking.broken,
		       (unsigned long long)taking.received, (unsigned long long)wanted,
		       (unsigned long long)end, (unsigned long long)wanted_end);
		failures++;
	}
	free(taking.bytes);
}

static void
test_lists(
	struct rf_sftp_place *place)
{
	static const char *const names[] = {
		"empty", "folder", "plain", "z0", "z1", "z32768", "z32769", "big", "lf", "ld", "dead", "self",
		"fifo", "noread", "\xff\xfe-bad", "\xe6\x97\xa5\xe6\x9c\xac.txt", "many"
	};
	struct listing listing;
	const struct listed *found;
	size_t index;
	size_t changing = 0;
	int error;

	memset(&listing, 0, sizeof(listing));
	error = list_in(place, "", &listing, 30000);
	check_error(error, 0, "list the top");
	for (index = 0; index < listing.count; index++) {
		/* The files the reads change are made by an earlier matrix. */
		if (strncmp(listing.names[index].name, "shrink-", 7) == 0 || strncmp(listing.names[index].name, "grow-", 5) == 0)
			changing++;
	}
	check(listing.count - changing == sizeof(names) / sizeof(names[0]), "the top has exactly its names");
	for (index = 0; index < sizeof(names) / sizeof(names[0]); index++)
		check(listing_find(&listing, names[index]) != NULL, names[index]);
	check(listing_find(&listing, ".") == NULL && listing_find(&listing, "..") == NULL, "no \".\" or \"..\"");
	found = listing_find(&listing, "plain");
	check(found != NULL && found->info.kind == RF_KIND_FILE && found->info.size == 5 && found->info.mode == 0640 &&
	      (found->info.known & (RF_INFO_MODE | RF_INFO_MODIFIED)) == (RF_INFO_MODE | RF_INFO_MODIFIED), "a listed file tells its size, mode and time");
	found = listing_find(&listing, "folder");
	check(found != NULL && found->info.kind == RF_KIND_FOLDER, "a listed folder");
	found = listing_find(&listing, "lf");
	check(found != NULL && found->info.kind == RF_KIND_LINK, "a listed link");
	found = listing_find(&listing, "fifo");
	check(found != NULL && found->info.kind == RF_KIND_OTHER, "a listed fifo");
	listing_free(&listing);

	error = list_in(place, "empty", &listing, 30000);
	check_error(error, 0, "list an empty folder");
	check(listing.count == 0, "an empty folder has no names");
	listing_free(&listing);

	error = list_in(place, "many", &listing, 30000);
	check_error(error, 0, "list 20000 names");
	check(listing.count == MANY, "all 20000 names are told");
	check(listing_find(&listing, "n00000") != NULL && listing_find(&listing, "n19999") != NULL, "the first and the last name");
	listing_free(&listing);

	check_error(list_in(place, "plain", &listing, 30000), ENOTDIR, "list a file");
	check_error(list_in(place, "fifo", &listing, 30000), ENOTDIR, "list a fifo");
	check_error(list_in(place, "nothing", &listing, 30000), ENOENT, "list what is not there");
	if (getuid() != 0)
		check_error(list_in(place, "noread", &listing, 30000), EACCES, "list a folder nobody may read");

	/* The caller's error ends the list and the connection stays. */
	listing.fail_with = EDQUOT;
	listing.fail_at = 3;
	check_error(list_in(place, "many", &listing, 30000), EDQUOT, "an each that fails ends the list");
	listing_free(&listing);
	check_error(list_in(place, "folder", &listing, 30000), 0, "a list after a failed one");
	check(listing.count == 1, "the folder's one name");
	listing_free(&listing);
}

static void
test_looks(
	struct rf_sftp_place *place)
{
	struct rf_info info;
	struct rf_call call;
	char text[PATH_SIZE];
	int error;

	check_error(look_in(place, "plain", 0, &info), 0, "lstat a file");
	check(info.kind == RF_KIND_FILE && info.size == 5 && info.mode == 0640, "the file's size and mode");
	check((info.known & (RF_INFO_CHANGED | RF_INFO_ID | RF_INFO_CHANGE)) == 0, "no change time, identity or count");
	check_error(look_in(place, "plain", 1, &info), 0, "stat a file");
	check_error(look_in(place, "folder", 1, &info), 0, "stat a folder");
	check(info.kind == RF_KIND_FOLDER, "a folder");
	check_error(look_in(place, "", 0, &info), 0, "look at the top");
	check(info.kind == RF_KIND_FOLDER, "the top is a folder");
	check_error(look_in(place, "lf", 0, &info), 0, "lstat a link");
	check(info.kind == RF_KIND_LINK, "the link itself");
	check_error(look_in(place, "lf", 1, &info), 0, "stat a link to a file");
	check(info.kind == RF_KIND_FILE && info.size == 5, "what the link leads to");
	check_error(look_in(place, "ld", 1, &info), 0, "stat a link to a folder");
	check(info.kind == RF_KIND_FOLDER, "a folder through a link");
	check_error(look_in(place, "dead", 0, &info), 0, "lstat a dangling link");
	check(info.kind == RF_KIND_LINK, "a dangling link");
	check_error(look_in(place, "dead", 1, &info), ENOENT, "stat a dangling link");
	check_error(look_in(place, "self", 0, &info), 0, "lstat a link to itself");
	error = look_in(place, "self", 1, &info);
	check(error == ENOENT || error == ELOOP, "stat a link to itself");
	check_error(look_in(place, "fifo", 1, &info), 0, "stat a fifo");
	check(info.kind == RF_KIND_OTHER, "a fifo is neither");
	check_error(look_in(place, "nothing", 1, &info), ENOENT, "stat what is not there");
	check_error(look_in(place, "nothing", 0, &info), ENOENT, "lstat what is not there");

	begin(&call, 30000);
	error = rf_sftp_backend.read_link(place, &call, "lf", text, sizeof(text));
	check_error(error, 0, "read a link");
	check(strcmp(text, "plain") == 0, "the link's text");
	begin(&call, 30000);
	check_error(rf_sftp_backend.read_link(place, &call, "lf", text, 5), ENAMETOOLONG, "a link into a short buffer");
	begin(&call, 30000);
	check_error(rf_sftp_backend.read_link(place, &call, "lf", text, 6), 0, "a link into a buffer just long enough");
}

static void
test_opens(
	struct rf_sftp_place *place,
	int extensions)
{
	struct rf_file *file = NULL;
	struct rf_info info;
	struct rf_info after;
	struct rf_call call;
	uint64_t total = 0;
	uint64_t left = 0;
	int error;

	check_error(open_in(place, "folder", &file, &info), EISDIR, "open a folder");
	check_error(open_in(place, "ld", &file, &info), EISDIR, "open a link to a folder");
	check_error(open_in(place, "fifo", &file, &info), EOPNOTSUPP, "open a fifo");
	check_error(open_in(place, "nothing", &file, &info), ENOENT, "open what is not there");
	check_error(open_in(place, "dead", &file, &info), ENOENT, "open a dangling link");
	check(file == NULL, "nothing is open after a refusal");

	check_error(open_in(place, "lf", &file, &info), 0, "open through a link");
	if (file != NULL) {
		check(info.kind == RF_KIND_FILE && info.size == 5, "the opened file's size");
		check_error(close_in(place, file, &after), 0, "close");
		check(after.kind == RF_KIND_FILE && after.size == 5, "the size at close");
	}
	check_error(open_in(place, "\xff\xfe-bad", &file, &info), 0, "open a name that is not UTF-8");
	if (file != NULL) {
		read_check(place, file, 0, 100, 7, 7, "its bytes");
		check_error(close_in(place, file, &after), 0, "close it");
	}
	check_error(open_in(place, "\xe6\x97\xa5\xe6\x9c\xac.txt", &file, &info), 0, "open a Japanese name");
	if (file != NULL) {
		read_check(place, file, 0, 8, 8, UINT64_MAX, "its bytes");
		check_error(close_in(place, file, &after), 0, "close it");
	}

	begin(&call, 30000);
	error = rf_sftp_backend.space(place, &call, &total, &left);
	if (extensions != 0) {
		check_error(error, 0, "space");
		check(total > 0 && left <= total, "space tells a size");
	} else {
		check_error(error, EOPNOTSUPP, "space without the extension");
	}
}

/* Changes a file while it is read. */
struct change {
	char path[PATH_SIZE];
	uint64_t size;
	uint64_t grow;
};

static void
change_truncate(
	void *context)
{
	struct change *change = context;

	(void)truncate(change->path, (off_t)change->size);
}

static void
change_grow(
	void *context)
{
	struct change *change = context;

	write_pattern(change->path, change->size, change->grow);
}

static void
test_reads(
	struct rf_sftp_place *place,
	const char *which)
{
	static const unsigned sizes[] = { 0, 1, 32768, 32769, BIG_SIZE };
	static const char *const names[] = { "z0", "z1", "z32768", "z32769", "big" };
	struct rf_file *file = NULL;
	struct rf_info info;
	struct taking taking;
	struct change change;
	char name[64];
	char what[128];
	uint64_t end;
	uint64_t size;
	unsigned index;
	int error;

	for (index = 0; index < sizeof(sizes) / sizeof(sizes[0]); index++) {
		size = sizes[index];
		error = open_in(place, names[index], &file, &info);
		check_error(error, 0, names[index]);
		if (error != 0)
			continue;
		(void)snprintf(what, sizeof(what), "read all of %s and past", names[index]);
		read_check(place, file, 0, size + 100, size, size, what);
		if (size != 0) {
			(void)snprintf(what, sizeof(what), "read exactly %s", names[index]);
			read_check(place, file, 0, size, size, UINT64_MAX, what);
		}
		check_error(close_in(place, file, &info), 0, "close");
		check(info.size == size, "the size at close");
	}

	error = open_in(place, "big", &file, &info);
	check_error(error, 0, "open big");
	if (error == 0) {
		read_check(place, file, 12345, 3000000, 3000000, UINT64_MAX, "a range in the middle");
		read_check(place, file, BIG_SIZE - 100, 100, 100, UINT64_MAX, "up to the end");
		read_check(place, file, BIG_SIZE - 100, 200, 100, BIG_SIZE, "across the end");
		read_check(place, file, BIG_SIZE, 10, 0, BIG_SIZE, "at the end");
		read_check(place, file, BIG_SIZE + 1000, 10, 0, BIG_SIZE, "after the end");
		read_check(place, file, 100, 0, 0, UINT64_MAX, "nothing");

		memset(&taking, 0, sizeof(taking));
		taking.answer = EDQUOT;
		error = read_in(place, file, &taking, 0, 4000000, &end, 30000, NULL);
		check_error(error, EDQUOT, "a sink that fails ends the read");
		free(taking.bytes);
		read_check(place, file, 0, 100, 100, UINT64_MAX, "a read after a failed one");
		check_error(close_in(place, file, &info), 0, "close big");
	}

	/* The file shrinks while it is read. */
	(void)snprintf(name, sizeof(name), "shrink-%s", which);
	files_path(change.path, name);
	write_pattern(change.path, 0, 12U * 1024U * 1024U);
	change.size = 5U * 1024U * 1024U + 123U;
	error = open_in(place, name, &file, &info);
	check_error(error, 0, "open the shrinking file");
	if (error == 0) {
		memset(&taking, 0, sizeof(taking));
		taking.first = change_truncate;
		taking.first_context = &change;
		error = read_in(place, file, &taking, 0, 12U * 1024U * 1024U, &end, 30000, NULL);
		check_error(error, 0, "read a shrinking file");
		check(taking.broken == 0 && taking.received == change.size && end == change.size, "all that is left, and the new end");
		check(pattern_matches(&taking), "the bytes of the shrunk file");
		free(taking.bytes);
		check_error(close_in(place, file, &info), 0, "close it");
		check(info.size == change.size, "the new size at close");
	}

	/* The file grows while it is read. */
	(void)snprintf(name, sizeof(name), "grow-%s", which);
	files_path(change.path, name);
	write_pattern(change.path, 0, 8U * 1024U * 1024U);
	change.size = 8U * 1024U * 1024U;
	change.grow = 1024U * 1024U;
	error = open_in(place, name, &file, &info);
	check_error(error, 0, "open the growing file");
	if (error == 0) {
		memset(&taking, 0, sizeof(taking));
		taking.first = change_grow;
		taking.first_context = &change;
		error = read_in(place, file, &taking, 0, change.size + change.grow, &end, 30000, NULL);
		check_error(error, 0, "read a growing file");
		check(taking.broken == 0 && taking.received == change.size + change.grow && pattern_matches(&taking), "the grown bytes too");
		free(taking.bytes);
		check_error(close_in(place, file, &info), 0, "close it");
	}
}

/* One thread of the mixed reads. */
struct mixer {
	struct rf_sftp_place *place;
	struct rf_file *file;
	unsigned seed;
	int failed;
};

static void *
mixer_thread(
	void *argument)
{
	struct mixer *mixer = argument;
	struct taking taking;
	struct listing listing;
	struct rf_info info;
	struct rf_call call;
	char text[64];
	uint64_t offset;
	uint64_t length;
	uint64_t end;
	int round;
	int error;
	unsigned choice;

	for (round = 0; round < 200; round++) {
		choice = (unsigned)rand_r(&mixer->seed) % 4U;
		if (choice == 0) {
			memset(&taking, 0, sizeof(taking));
			offset = (uint64_t)rand_r(&mixer->seed) % BIG_SIZE;
			length = (uint64_t)rand_r(&mixer->seed) % 200000U + 1U;
			error = read_in(mixer->place, mixer->file, &taking, offset, length, &end, 60000, NULL);
			if (error != 0 || taking.broken != 0 || !pattern_matches(&taking))
				mixer->failed++;
			if (error == 0 && offset + length <= BIG_SIZE && taking.received != length)
				mixer->failed++;
			free(taking.bytes);
		} else if (choice == 1) {
			if (look_in(mixer->place, "plain", 1, &info) != 0 || info.size != 5)
				mixer->failed++;
		} else if (choice == 2) {
			memset(&listing, 0, sizeof(listing));
			if (list_in(mixer->place, "folder", &listing, 60000) != 0 || listing.count != 1)
				mixer->failed++;
			listing_free(&listing);
		} else {
			begin(&call, 60000);
			error = rf_sftp_backend.read_link(mixer->place, &call, "lf", text, sizeof(text));
			if (error != 0 || strcmp(text, "plain") != 0)
				mixer->failed++;
		}
	}
	return NULL;
}

static void
test_threads(
	struct rf_sftp_place *place)
{
	struct mixer mixers[8];
	pthread_t threads[8];
	struct rf_file *file = NULL;
	struct rf_info info;
	int index;
	int failed = 0;

	if (open_in(place, "big", &file, &info) != 0) {
		check(0, "open big for the threads");
		return;
	}
	for (index = 0; index < 8; index++) {
		mixers[index].place = place;
		mixers[index].file = file;
		mixers[index].seed = 100U + (unsigned)index;
		mixers[index].failed = 0;
		(void)pthread_create(&threads[index], NULL, mixer_thread, &mixers[index]);
	}
	for (index = 0; index < 8; index++) {
		(void)pthread_join(threads[index], NULL);
		failed += mixers[index].failed;
	}
	check(failed == 0, "8 threads of mixed calls");
	check_error(close_in(place, file, &info), 0, "close after the threads");
}

static void
test_matrix(
	struct sshd *server,
	int extensions,
	const char *which)
{
	struct rf_sftp_place *place;
	struct rf_abilities abilities;
	char folder[PATH_SIZE];
	int64_t started;

	started = now_ms();
	path_in(folder, directory, "files");
	place = connect_to(server->port, folder);
	if (place == NULL)
		return;
	rf_sftp_backend.abilities(place, &abilities);
	check((abilities.can & RF_CAN_SPACE) != 0 ? extensions != 0 : extensions == 0, "the abilities follow the extensions");
	test_lists(place);
	test_looks(place);
	test_opens(place, extensions);
	test_reads(place, which);
	test_threads(place);
	check(rf_sftp_backend.state(place) == 0, "the connection still works");
	rf_sftp_backend.close(place);
	printf("remote-sftp: the matrix on %s: %lld ms\n", which, (long long)(now_ms() - started));
}

static void
test_relay(
	struct sshd *server)
{
	static struct relay relay;
	struct rf_sftp_place *place;
	struct rf_file *file = NULL;
	struct rf_info info;
	struct listing listing;
	struct taking taking;
	char folder[PATH_SIZE];
	uint64_t end;
	int64_t started;
	int64_t read_ms;
	int64_t list_ms;
	int error;

	relay_start(&relay, server->port);
	path_in(folder, directory, "files");
	place = connect_to(relay.port, folder);
	if (place == NULL)
		return;

	error = open_in(place, "big", &file, &info);
	check_error(error, 0, "open big over the relay");
	if (error == 0) {
		memset(&taking, 0, sizeof(taking));
		started = now_ms();
		error = read_in(place, file, &taking, 0, BIG_SIZE, &end, 60000, NULL);
		read_ms = now_ms() - started;
		check_error(error, 0, "read 20 MiB over the relay");
		check(taking.broken == 0 && taking.received == BIG_SIZE && pattern_matches(&taking), "the 20 MiB over the relay");
		printf("remote-sftp: 20 MiB over %d ms each way: %lld ms\n", DELAY_MS, (long long)read_ms);
		check(read_ms <= 3000, "20 MiB within 3 seconds");
		free(taking.bytes);
		check_error(close_in(place, file, &info), 0, "close over the relay");
	}

	memset(&listing, 0, sizeof(listing));
	started = now_ms();
	error = list_in(place, "many", &listing, 60000);
	list_ms = now_ms() - started;
	check_error(error, 0, "list 20000 over the relay");
	check(listing.count == MANY, "20000 names over the relay");
	printf("remote-sftp: 20000 names over %d ms each way: %lld ms\n", DELAY_MS, (long long)list_ms);
	check(list_ms <= 2000, "20000 names within 2 seconds");
	listing_free(&listing);
	rf_sftp_backend.close(place);
}

/* Raises a flag after a while. */
struct later {
	atomic_int *flag;
	int wait_ms;
};

static void *
later_thread(
	void *argument)
{
	struct later *later = argument;

	sleep_ms(later->wait_ms);
	atomic_store(later->flag, 1);
	return NULL;
}

/* Reads the scripted server's log and counts the handles opened and closed. */
static void
fake_handles(
	int *opened,
	int *closed)
{
	char path[PATH_SIZE];
	char line[128];
	FILE *file;

	*opened = 0;
	*closed = 0;
	path_in(path, scripts, "fake.log");
	file = fopen(path, "r");
	if (file == NULL)
		return;
	while (fgets(line, sizeof(line), file) != NULL) {
		if (strncmp(line, "open ", 5) == 0)
			(*opened)++;
		if (strncmp(line, "close ", 6) == 0)
			(*closed)++;
	}
	(void)fclose(file);
}

/* Waits until every handle the scripted server gave is closed. */
static void
fake_all_closed(
	const char *what)
{
	int opened = 0;
	int closed = 0;
	int attempt;
	char message[200];

	for (attempt = 0; attempt < 100; attempt++) {
		fake_handles(&opened, &closed);
		if (opened == closed)
			return;
		sleep_ms(50);
	}
	(void)snprintf(message, sizeof(message), "%s: %d handles opened, %d closed", what, opened, closed);
	check(0, message);
}

/* One call with a flag raised after 300 ms: ECANCELED within 800 ms, and no handle left. */
enum stage { STAGE_OPENDIR, STAGE_READDIR, STAGE_OPEN, STAGE_READ };

static void
given_up_at(
	struct rf_sftp_place *place,
	enum stage stage,
	const char *what)
{
	struct rf_call call;
	struct rf_file *file = NULL;
	struct rf_info info;
	struct listing listing;
	struct taking taking;
	struct later later;
	atomic_int flag;
	pthread_t thread;
	uint64_t end;
	int64_t started;
	int64_t took;
	int error;
	char message[200];

	memset(&listing, 0, sizeof(listing));
	memset(&taking, 0, sizeof(taking));
	if (stage == STAGE_READ)
		check_error(open_in(place, "stall-read", &file, &info), 0, "open the file whose reads stall");
	atomic_init(&flag, 0);
	later.flag = &flag;
	later.wait_ms = 300;
	rf_call_begin(&call, &flag, 30000, 0);
	started = now_ms();
	(void)pthread_create(&thread, NULL, later_thread, &later);
	if (stage == STAGE_OPENDIR) {
		error = rf_sftp_backend.list(place, &call, "stall-opendir", listing_each, &listing);
	} else if (stage == STAGE_READDIR) {
		error = rf_sftp_backend.list(place, &call, "stall-readdir", listing_each, &listing);
	} else if (stage == STAGE_OPEN) {
		error = rf_sftp_backend.open_file(place, &call, "stall-open", RF_OPEN_READ, 0, &info, &file);
	} else {
		taking.bytes = calloc(1, 100000);
		taking.length = 100000;
		error = rf_sftp_backend.read(place, &call, file, 0, 100000, taking_sink, &taking, &end);
	}
	took = now_ms() - started;
	(void)pthread_join(thread, NULL);
	(void)snprintf(message, sizeof(message), "given up at %s (%d, %lld ms)", what, error, (long long)took);
	check(error == ECANCELED && took < 800, message);
	listing_free(&listing);
	free(taking.bytes);

	/* The server answers late; the connection still works and no handle is left. */
	if (stage == STAGE_READ)
		check_error(close_in(place, file, &info), 0, "close the stalled file");
	check_error(look_in(place, "dir-a", 1, &info), 0, "the connection works after a given up call");
	fake_all_closed(what);
}

static void
test_stalls(
	struct rf_sftp_place *place)
{
	struct rf_call call;
	struct rf_info info;
	int64_t started;
	int64_t took;
	int error;
	char message[200];

	given_up_at(place, STAGE_OPENDIR, "OPENDIR");
	given_up_at(place, STAGE_READDIR, "READDIR");
	given_up_at(place, STAGE_OPEN, "OPEN");
	given_up_at(place, STAGE_READ, "READ");

	/* A deadline: the open never gets its answer in time. */
	begin(&call, 700);
	started = now_ms();
	{
		struct rf_file *file = NULL;

		error = rf_sftp_backend.open_file(place, &call, "stall-open", RF_OPEN_READ, 0, &info, &file);
	}
	took = now_ms() - started;
	(void)snprintf(message, sizeof(message), "a deadline at OPEN (%d, %lld ms)", error, (long long)took);
	check(error == ETIMEDOUT && took >= 690 && took < 1300, message);
	sleep_ms(1500);
	fake_all_closed("a deadline at OPEN");

	/* A call that was given up before it starts sends nothing. */
	{
		atomic_int flag;

		atomic_init(&flag, 1);
		rf_call_begin(&call, &flag, 30000, 0);
		check_error(rf_sftp_backend.look(place, &call, "dir-a", 1, &info), ECANCELED, "a call given up before it starts");
		check(call.unsure == 0, "nothing is unsure after a look");
	}
}

static void
test_broken(
	struct rf_sftp_place *place)
{
	struct listing listing;
	struct rf_file *file = NULL;
	struct rf_info info;
	struct rf_call call;
	struct taking taking;
	char detail[256];
	uint64_t end;
	int error;
	size_t at;

	begin(&call, 30000);
	error = rf_sftp_backend.look(place, &call, "err-utf8", 0, &info);
	check_error(error, EIO, "a failure is EIO");
	check(strcmp(call.detail, "bad ?  \xc3\xa9 end") == 0, "the server's words, made safe");

	check_error(look_in(place, "noperm", 0, &info), 0, "attributes without permissions");
	check(info.kind == RF_KIND_OTHER && (info.known & RF_INFO_MODE) == 0, "no permissions, no kind or mode");
	check_error(look_in(place, "badattr", 0, &info), EIO, "attributes that cannot be read fail the request only");
	check_error(look_in(place, "dir-a", 0, &info), 0, "and the connection stays");
	check_error(look_in(place, "loop", 1, &info), ELOOP, "a failure on a link is ELOOP");
	check_error(look_in(place, "dangling", 1, &info), ENOENT, "no such file on a link stays ENOENT");

	memset(&listing, 0, sizeof(listing));
	check_error(list_in(place, "names", &listing, 30000), 0, "names that are none");
	check(listing.count == 1 && listing_find(&listing, "ok") != NULL, "\".\", \"..\", \"\" and one with \"/\" are left out");
	listing_free(&listing);
	begin(&call, 30000);
	error = rf_sftp_backend.list(place, &call, "dir-fail", listing_each, &listing);
	check_error(error, EACCES, "a READDIR that fails midway");
	check(strcmp(call.detail, "no more for you") == 0, "its words");
	check(listing.count == 1, "the names before the failure were told");
	listing_free(&listing);
	check_error(list_in(place, "notdir", &listing, 30000), ENOTDIR, "OPENDIR's failure on a file");
	fake_all_closed("the lists");

	check_error(open_in(place, "fstatfail", &file, &info), EIO, "FSTAT after OPEN fails");
	check(file == NULL, "nothing is open");
	fake_all_closed("a failed FSTAT");

	check_error(open_in(place, "short", &file, &info), 0, "open the file whose answers are cut");
	if (file != NULL) {
		memset(&taking, 0, sizeof(taking));
		error = read_in(place, file, &taking, 0, 100100, &end, 60000, NULL);
		check_error(error, 0, "read through cut answers");
		check(taking.broken == 0 && taking.received == 100000 && end == 100000, "all the bytes of cut answers");
		for (at = 0; at < taking.received; at++) {
			if (taking.bytes[at] != (unsigned char)(at % 251U))
				break;
		}
		check(at == taking.received, "the cut answers' bytes");
		free(taking.bytes);
		check_error(close_in(place, file, &info), 0, "close it");
	}

	check_error(open_in(place, "empty", &file, &info), 0, "open the file that gives nothing");
	if (file != NULL) {
		memset(&taking, 0, sizeof(taking));
		error = read_in(place, file, &taking, 0, 1000, &end, 5000, NULL);
		check_error(error, EIO, "an empty answer before the end");
		free(taking.bytes);
		check_error(close_in(place, file, &info), 0, "close it");
	}
	check_error(open_in(place, "readfail", &file, &info), 0, "open the file whose reads fail");
	if (file != NULL) {
		memset(&taking, 0, sizeof(taking));
		error = read_in(place, file, &taking, 0, 200000, &end, 30000, detail);
		check_error(error, EIO, "a READ that fails");
		check(strcmp(detail, "the disk is on fire") == 0, "its words");
		free(taking.bytes);
		check_error(close_in(place, file, &info), 0, "close it");
	}
	fake_all_closed("the reads");
}

/* The last tests of the scripted server: they end the connection. */
static void
test_cut(
	unsigned port)
{
	struct rf_sftp_place *place;
	struct rf_file *file = NULL;
	struct rf_info info;
	struct taking taking;
	uint64_t end;
	int error;

	place = connect_to(port, "/fake");
	if (place == NULL)
		return;
	check_error(open_in(place, "cut", &file, &info), 0, "open the file whose server leaves");
	if (file != NULL) {
		memset(&taking, 0, sizeof(taking));
		error = read_in(place, file, &taking, 0, 100000, &end, 30000, NULL);
		check_error(error, ENOTCONN, "the server leaves in the middle of a read");
		check(taking.broken == 0 && taking.received > 0, "the bytes before stand");
		free(taking.bytes);
		check_error(look_in(place, "dir-a", 1, &info), ENOTCONN, "a call after it");
		check(rf_sftp_backend.state(place) != 0, "the state says the connection ended");
		(void)close_in(place, file, &info);
	}
	rf_sftp_backend.close(place);

	place = connect_to(port, "/fake");
	if (place == NULL)
		return;
	check_error(look_in(place, "garbage", 0, &info), ENOTCONN, "a reply that answers nothing ends the connection");
	rf_sftp_backend.close(place);
}

/* The number of descriptors of the last process a wrapper recorded, -1 when unknown. */
static int
server_descriptors(
	const char *name)
{
	char path[PATH_SIZE];
	char line[64];
	FILE *file;
	DIR *folder;
	struct dirent *entry;
	long pid = 0;
	int count = 0;

	path_in(path, scripts, "sftp-pids.%s", name);
	file = fopen(path, "r");
	if (file == NULL)
		return -1;
	while (fgets(line, sizeof(line), file) != NULL)
		pid = atol(line);
	(void)fclose(file);
	(void)snprintf(path, sizeof(path), "/proc/%ld/fd", pid);
	folder = opendir(path);
	if (folder == NULL)
		return -1;
	while ((entry = readdir(folder)) != NULL) {
		if (entry->d_name[0] != '.')
			count++;
	}
	(void)closedir(folder);
	return count;
}

/* A hundred calls given up at random moments leave no handle on the server. */
static void
test_leak(
	struct sshd *server)
{
	static struct relay relay;
	struct rf_sftp_place *place;
	struct rf_call call;
	struct rf_file *file;
	struct rf_info info;
	struct listing listing;
	struct taking taking;
	char folder[PATH_SIZE];
	uint64_t end;
	unsigned seed = 7U;
	int before;
	int after;
	int attempt;
	int round;
	int canceled = 0;
	int error;

	relay_start(&relay, server->port);
	path_in(folder, directory, "files");
	place = connect_to(relay.port, folder);
	if (place == NULL)
		return;
	check_error(look_in(place, "plain", 1, &info), 0, "look before the leak check");
	before = server_descriptors(server->name);
	check(before > 0, "the server's descriptors can be counted");

	for (round = 0; round < 100; round++) {
		memset(&listing, 0, sizeof(listing));
		memset(&taking, 0, sizeof(taking));
		file = NULL;
		begin(&call, (int64_t)(rand_r(&seed) % 200));
		error = 0;
		if (round % 2 == 0) {
			error = rf_sftp_backend.list(place, &call, "many", listing_each, &listing);
		} else {
			error = rf_sftp_backend.open_file(place, &call, "big", RF_OPEN_READ, 0, &info, &file);
			if (error == 0) {
				taking.bytes = calloc(1, BIG_SIZE);
				taking.length = BIG_SIZE;
				error = rf_sftp_backend.read(place, &call, file, 0, BIG_SIZE, taking_sink, &taking, &end);
				(void)rf_sftp_backend.close_file(place, &call, file, &info);
			}
		}
		if (error == ETIMEDOUT)
			canceled++;
		else
			check_error(error, 0, "a call of the leak check");
		listing_free(&listing);
		free(taking.bytes);
	}
	printf("remote-sftp: %d of 100 calls given up\n", canceled);
	check(canceled > 20, "many calls were given up");

	/* The late answers and closes come in; then the descriptors are as before. */
	after = -1;
	for (attempt = 0; attempt < 200; attempt++) {
		after = server_descriptors(server->name);
		if (after == before)
			break;
		sleep_ms(50);
	}
	if (after != before)
		printf("note: %d descriptors before, %d after\n", before, after);
	check(after == before, "no handle is left on the server");
	rf_sftp_backend.close(place);
}

/* A thread that reads until the connection ends. */
struct reader {
	struct rf_sftp_place *place;
	struct rf_file *file;
	int error;
	int rounds;
};

static void *
reader_thread(
	void *argument)
{
	struct reader *reader = argument;
	struct taking taking;
	struct rf_info info;
	uint64_t end;
	int error;

	int64_t started = now_ms();

	/* A connection that never ends would leave the thread here; it gives up after a minute. */
	while (now_ms() - started < 60000) {
		memset(&taking, 0, sizeof(taking));
		if (reader->rounds % 2 == 0) {
			error = read_in(reader->place, reader->file, &taking, 0, 2000000, &end, 30000, NULL);
			free(taking.bytes);
		} else {
			error = look_in(reader->place, "plain", 1, &info);
		}
		reader->rounds++;
		if (error != 0) {
			reader->error = error;
			return NULL;
		}
	}
	return NULL;
}

/* The parent of a process, 0 when it cannot be told; name gets its command. */
static pid_t
parent_of(
	pid_t pid,
	char *name,
	size_t size)
{
	char path[64];
	char line[256];
	FILE *file;
	pid_t parent = 0;

	name[0] = '\0';
	(void)snprintf(path, sizeof(path), "/proc/%ld/status", (long)pid);
	file = fopen(path, "r");
	if (file == NULL)
		return 0;
	while (fgets(line, sizeof(line), file) != NULL) {
		if (strncmp(line, "Name:\t", 6) == 0) {
			line[strcspn(line, "\n")] = '\0';
			(void)snprintf(name, size, "%s", line + 6);
		}
		if (strncmp(line, "PPid:\t", 6) == 0)
			parent = (pid_t)atol(line + 6);
	}
	(void)fclose(file);
	return parent;
}

/*
 * Kills a server and the session it started: the listener's group, then the
 * sshd-session processes above the last sftp program, which have a session of
 * their own.
 */
static void
server_kill_all(
	struct sshd *server)
{
	char path[PATH_SIZE];
	char line[64];
	char name[64];
	FILE *file;
	pid_t pid = 0;
	pid_t above[4];
	pid_t parent;
	int count = 0;
	int index;

	path_in(path, scripts, "sftp-pids.%s", server->name);
	file = fopen(path, "r");
	if (file != NULL) {
		while (fgets(line, sizeof(line), file) != NULL)
			pid = (pid_t)atol(line);
		(void)fclose(file);
	}
	parent = pid > 0 ? parent_of(pid, name, sizeof(name)) : 0;
	while (parent > 1 && count < 4) {
		pid = parent;
		parent = parent_of(pid, name, sizeof(name));
		if (strncmp(name, "sshd-session", 12) != 0)
			break;
		above[count++] = pid;
	}
	check(count > 0, "the server's session is found");
	sshd_stop(server);
	for (index = 0; index < count; index++)
		(void)kill(above[index], SIGKILL);
}

static void
test_kill(
	struct sshd *server)
{
	struct rf_sftp_place *place;
	struct rf_file *file = NULL;
	struct rf_file *left = NULL;
	struct rf_info info;
	struct reader readers[8];
	pthread_t threads[8];
	char folder[PATH_SIZE];
	int64_t started;
	int index;

	path_in(folder, directory, "files");
	place = connect_to(server->port, folder);
	if (place == NULL)
		return;
	if (open_in(place, "big", &file, &info) != 0) {
		check(0, "open big before the kill");
		rf_sftp_backend.close(place);
		return;
	}
	/* This one is never closed: letting go of the dead connection frees it. */
	check_error(open_in(place, "big", &left, &info), 0, "open a file to leave open over the kill");
	for (index = 0; index < 8; index++) {
		readers[index].place = place;
		readers[index].file = file;
		readers[index].error = 0;
		readers[index].rounds = 0;
		(void)pthread_create(&threads[index], NULL, reader_thread, &readers[index]);
	}
	sleep_ms(500);
	started = now_ms();
	server_kill_all(server);
	for (index = 0; index < 8; index++) {
		(void)pthread_join(threads[index], NULL);
		check_error(readers[index].error, ENOTCONN, "a thread after the server is killed");
	}
	printf("remote-sftp: every thread returned %lld ms after the kill\n", (long long)(now_ms() - started));
	check(rf_sftp_backend.state(place) != 0, "the state says the connection ended");
	(void)close_in(place, file, &info);
	rf_sftp_backend.close(place);
}

/*
 * The writing side: the checks of tests/remote-backend-check.c, the failures a
 * plain answer is told apart into, a full and a read-only file system, a
 * connection that ends in the middle of a write, and a close with every place
 * among the requests taken.
 */

/* The process of the sftp program last started by a wrapper, 0 when there is none. */
static pid_t
server_sftp_pid(
	const char *name)
{
	char path[PATH_SIZE];
	char line[64];
	char command[64];
	FILE *file;
	pid_t pid = 0;

	path_in(path, scripts, "sftp-pids.%s", name);
	file = fopen(path, "r");
	if (file == NULL)
		return 0;
	while (fgets(line, sizeof(line), file) != NULL)
		pid = (pid_t)atol(line);
	(void)fclose(file);
	if (pid <= 1)
		return 0;
	(void)parent_of(pid, command, sizeof(command));
	if (strncmp(command, "sftp-server", 11) != 0)
		return 0;
	return pid;
}

struct contract {
	const char *name;
};

static int
contract_cut(
	void *context)
{
	struct contract *contract = context;
	pid_t pid = server_sftp_pid(contract->name);

	if (pid == 0)
		return ENOENT;
	(void)kill(pid, SIGKILL);
	sleep_ms(200);
	return 0;
}

static int
contract_stall(
	void *context,
	int on)
{
	struct contract *contract = context;

	if (on != 0) {
		stalled_pid = server_sftp_pid(contract->name);
		if (stalled_pid == 0)
			return ENOENT;
		(void)kill(stalled_pid, SIGSTOP);
		return 0;
	}
	if (stalled_pid != 0)
		(void)kill(stalled_pid, SIGCONT);
	stalled_pid = 0;
	return 0;
}

static void
test_contract(
	struct sshd *server)
{
	struct contract contract;
	struct rf_check check_made;
	char folder[PATH_SIZE];
	int found;
	int64_t started;

	started = now_ms();
	path_in(folder, directory, "contract-%s", server->name);
	(void)mkdir(folder, 0700);
	home_make(server->port);
	contract.name = server->name;
	memset(&check_made, 0, sizeof(check_made));
	check_made.backend = &rf_sftp_backend;
	check_made.target.host = "127.0.0.1";
	check_made.target.port = server->port;
	check_made.target.user = user_name;
	check_made.target.domain = "";
	check_made.target.place = "";
	check_made.target.folder = folder;
	check_made.target.key_file = "";
	check_made.cut = contract_cut;
	check_made.stall = contract_stall;
	check_made.context = &contract;
	found = rf_backend_check(&check_made);
	printf("remote-sftp: the contract on %s: %d failures, %lld ms\n", server->name, found, (long long)(now_ms() - started));
	failures += found;
}

/* One call of a change, with a call of its own. */
static int
open_to(
	struct rf_sftp_place *place,
	const char *path,
	unsigned flags,
	struct rf_file **file,
	struct rf_info *info)
{
	struct rf_call call;

	begin(&call, 30000);
	*file = NULL;
	return rf_sftp_backend.open_file(place, &call, path, flags, 0644, info, file);
}

static int
make_in(
	struct rf_sftp_place *place,
	const char *path)
{
	struct rf_call call;

	begin(&call, 30000);
	return rf_sftp_backend.make_folder(place, &call, path, 0755);
}

static int
write_in(
	struct rf_sftp_place *place,
	struct rf_file *file,
	uint64_t offset,
	const void *bytes,
	size_t size,
	int *unsure)
{
	struct rf_call call;
	int error;

	begin(&call, 30000);
	error = rf_sftp_backend.write(place, &call, file, offset, bytes, size);
	if (unsure != NULL)
		*unsure = call.unsure;
	return error;
}

static int
rename_in(
	struct rf_sftp_place *place,
	const char *from,
	const char *to,
	unsigned flags)
{
	struct rf_call call;

	begin(&call, 30000);
	return rf_sftp_backend.rename(place, &call, from, to, flags);
}

/* Reads a range of a file just changed and checks how much comes and where it ends. */
static void
size_check(
	struct rf_sftp_place *place,
	struct rf_file *file,
	uint64_t offset,
	uint64_t length,
	uint64_t wanted,
	uint64_t wanted_end,
	const char *what)
{
	struct taking taking;
	uint64_t end;
	int error;

	memset(&taking, 0, sizeof(taking));
	error = read_in(place, file, &taking, offset, length, &end, 30000, NULL);
	check_error(error, 0, what);
	check(taking.broken == 0 && taking.received == wanted && end == wanted_end, what);
	free(taking.bytes);
}

/* Times one at a time, the range of the protocol, and the reads after a write. */
static void
test_changes(
	struct sshd *server,
	int extensions)
{
	struct rf_sftp_place *place;
	struct rf_file *file = NULL;
	struct rf_info info;
	struct rf_info looked;
	struct rf_call call;
	char folder[PATH_SIZE];
	unsigned char bytes[200];
	int error;

	path_in(folder, directory, "changes-%s", server->name);
	(void)mkdir(folder, 0700);
	place = connect_to(server->port, folder);
	if (place == NULL)
		return;
	memset(bytes, 'q', sizeof(bytes));
	check_error(open_to(place, "t", RF_OPEN_WRITE | RF_OPEN_NEW, &file, &info), 0, "make t");
	if (file == NULL) {
		rf_sftp_backend.close(place);
		return;
	}
	check_error(write_in(place, file, 0, bytes, 5, NULL), 0, "write t");
	check_error(close_in(place, file, &info), 0, "close t");

	/* One time given keeps the other. */
	memset(&info, 0, sizeof(info));
	info.accessed.tv_sec = 1111111111;
	info.modified.tv_sec = 1222222222;
	begin(&call, 30000);
	check_error(rf_sftp_backend.set(place, &call, "t", RF_SET_ACCESSED | RF_SET_MODIFIED, &info), 0, "set both times");
	info.modified.tv_sec = 1333333333;
	begin(&call, 30000);
	check_error(rf_sftp_backend.set(place, &call, "t", RF_SET_MODIFIED, &info), 0, "set the modification time alone");
	check_error(look_in(place, "t", 0, &looked), 0, "look at the times");
	check(looked.modified.tv_sec == 1333333333 && looked.accessed.tv_sec == 1111111111, "the other time is kept");

	/* A time the protocol cannot carry. */
	info.modified.tv_sec = -1;
	begin(&call, 30000);
	check_error(rf_sftp_backend.set(place, &call, "t", RF_SET_MODIFIED, &info), EINVAL, "a time before 1970");
	info.modified.tv_sec = (time_t)0x100000000LL;
	begin(&call, 30000);
	check_error(rf_sftp_backend.set(place, &call, "t", RF_SET_MODIFIED, &info), EINVAL, "a time past 32 bits");
	begin(&call, 30000);
	check_error(rf_sftp_backend.set(place, &call, "t", 0, &info), 0, "nothing to set");

	/* An open file's times keep the same range. */
	check_error(open_to(place, "t", RF_OPEN_WRITE, &file, &info), 0, "open t for its times");
	if (file != NULL) {
		info.modified.tv_sec = -1;
		begin(&call, 30000);
		check_error(rf_sftp_backend.set_file(place, &call, file, RF_SET_MODIFIED, &info), EINVAL, "an open file's time before 1970");
		info.modified.tv_sec = (time_t)0x100000000LL;
		begin(&call, 30000);
		check_error(rf_sftp_backend.set_file(place, &call, file, RF_SET_MODIFIED, &info), EINVAL, "an open file's time past 32 bits");
		check_error(close_in(place, file, &info), 0, "close t after its times");
	}

	/* The handle knows the size it wrote and resized. */
	check_error(open_to(place, "t", RF_OPEN_READ | RF_OPEN_WRITE, &file, &info), 0, "open t");
	if (file != NULL) {
		check_error(write_in(place, file, 100, bytes, 100, NULL), 0, "write past the end");
		size_check(place, file, 150, 100, 50, 200, "read past the old size");
		begin(&call, 30000);
		check_error(rf_sftp_backend.resize(place, &call, file, 1000), 0, "grow t");
		size_check(place, file, 900, 200, 100, 1000, "read in what the resize made");
		check_error(close_in(place, file, &info), 0, "close t");
		check(info.size == 1000, "the size at close");
	}

	/* An empty write sends nothing, and a range past the last offset cannot be. */
	check_error(open_to(place, "t", RF_OPEN_WRITE, &file, &info), 0, "open t to write");
	if (file != NULL) {
		check_error(write_in(place, file, 0, bytes, 0, NULL), 0, "an empty write");
		check_error(write_in(place, file, UINT64_MAX - 10U, bytes, 100, NULL), EFBIG, "a write past the last offset");
		check_error(close_in(place, file, &info), 0, "close t");
	}

	/* Replacing needs the extension. */
	check_error(open_to(place, "r", RF_OPEN_WRITE | RF_OPEN_NEW, &file, &info), 0, "make r");
	if (file != NULL)
		check_error(close_in(place, file, &info), 0, "close r");
	error = rename_in(place, "r", "t", RF_RENAME_REPLACE);
	check_error(error, extensions != 0 ? 0 : EOPNOTSUPP, "replace a name");
	check_error(open_to(place, "t", RF_OPEN_WRITE | RF_OPEN_NEW, &file, &info), EEXIST, "a name that is taken");
	check(file == NULL, "nothing is open after EEXIST");
	rf_sftp_backend.close(place);
}

/*
 * One request of a write is a whole number of pieces of 32 KiB, whatever the
 * server says it takes, and 1 MiB written through it arrives whole.
 */
static void
test_write_pieces(
	struct sshd *server)
{
	struct rf_sftp_place *place;
	struct rf_file *file = NULL;
	struct rf_info info;
	char folder[PATH_SIZE];
	char path[PATH_SIZE];
	unsigned char *bytes;
	unsigned char *there;
	FILE *read_back;
	size_t index;
	size_t got;

	path_in(folder, directory, "pieces");
	(void)mkdir(folder, 0700);
	place = connect_to(server->port, folder);
	if (place == NULL)
		return;
	check(place->write_size != 0 && place->write_size % 32768U == 0, "a write request ends at a multiple of 32 KiB");

	bytes = malloc(PIECE_MOST);
	there = malloc(PIECE_MOST + 1U);
	if (bytes == NULL || there == NULL)
		exit(2);
	for (index = 0; index < PIECE_MOST; index++)
		bytes[index] = (unsigned char)(index * 7U + index / 4096U);
	check_error(open_to(place, "p", RF_OPEN_WRITE | RF_OPEN_NEW, &file, &info), 0, "make p");
	if (file != NULL) {
		check_error(write_in(place, file, 0, bytes, PIECE_MOST, NULL), 0, "write 1 MiB");
		check_error(close_in(place, file, &info), 0, "close p");
	}
	path_in(path, folder, "p");
	read_back = fopen(path, "rb");
	got = 0;
	if (read_back != NULL) {
		got = fread(there, 1, PIECE_MOST + 1U, read_back);
		(void)fclose(read_back);
	}
	check(got == PIECE_MOST && memcmp(there, bytes, PIECE_MOST) == 0, "the 1 MiB arrived");
	free(bytes);
	free(there);
	rf_sftp_backend.close(place);
}

/* What a plain answer of the scripted server is told apart into. */
static void
test_write_broken(
	unsigned port)
{
	struct rf_sftp_place *place;
	struct rf_file *file = NULL;
	struct rf_info info;
	struct listing listing;
	unsigned char bytes[100];
	int unsure = 0;

	place = connect_to(port, "/fake");
	if (place == NULL)
		return;
	memset(bytes, 'w', sizeof(bytes));
	check_error(open_to(place, "race-dir", RF_OPEN_WRITE, &file, &info), EISDIR, "a folder that took the file's place");
	check_error(open_to(place, "plain-fail", RF_OPEN_WRITE, &file, &info), EIO, "a failure without statvfs stays EIO");
	check(file == NULL, "nothing is open");
	memset(&listing, 0, sizeof(listing));
	check_error(list_in(place, "dir-short", &listing, 30000), EIO, "a reply with fewer names than it says");
	listing_free(&listing);
	check_error(open_to(place, "w-fail", RF_OPEN_WRITE, &file, &info), 0, "open the file whose writes fail");
	if (file != NULL) {
		check_error(write_in(place, file, 0, bytes, sizeof(bytes), &unsure), EIO, "a WRITE that fails");
		check(unsure == 0, "an answered failure is sure");
		check_error(close_in(place, file, &info), 0, "close it");
	}
	fake_all_closed("the writes");

	/* A close the server says nothing about: a written file is not told as it was, a read one is. */
	check_error(open_to(place, "closefstat", RF_OPEN_WRITE, &file, &info), 0, "open the file not told at its close");
	if (file != NULL) {
		check_error(write_in(place, file, 0, bytes, sizeof(bytes), NULL), 0, "write it");
		check_error(close_in(place, file, &info), 0, "close the written one");
		check(info.kind == RF_KIND_NONE, "a written file the server did not tell is RF_KIND_NONE");
	}
	check_error(open_in(place, "closefstat", &file, &info), 0, "open it to read");
	if (file != NULL) {
		check_error(close_in(place, file, &info), 0, "close the read one");
		check(info.kind == RF_KIND_FILE && info.size == 100000, "a read file keeps what the open told");
	}
	fake_all_closed("the closes without a look");
	check_error(open_to(place, "w-cut", RF_OPEN_WRITE, &file, &info), 0, "open the file whose server leaves");
	if (file != NULL) {
		check_error(write_in(place, file, 0, bytes, sizeof(bytes), &unsure), ENOTCONN, "the server leaves on a write");
		check(unsure != 0, "a write nobody answered is unsure");
		check_error(write_in(place, file, 0, bytes, sizeof(bytes), &unsure), ENOTCONN, "a write after it");
		check(unsure == 0, "a write never sent is sure");
		check_error(close_in(place, file, &info), ENOTCONN, "close after it");
	}
	rf_sftp_backend.close(place);
}

/* A rename that must not replace, and what it left in the call's words and doubt. */
static void
rename_check(
	struct rf_sftp_place *place,
	const char *to,
	int64_t timeout_ms,
	int wanted,
	const char *what)
{
	struct rf_call call;
	int error;

	begin(&call, timeout_ms);
	error = rf_sftp_backend.rename(place, &call, "from", to, 0);
	check_error(error, wanted, what);
	check(call.unsure == 0, "nothing is left in doubt");
	if (wanted == 0)
		check(call.detail[0] == '\0', "no words are left of the look before a rename");
}

/*
 * A server that takes a name that is there over when told to rename: the
 * backend looks first, and only a name that is not there is renamed onto.
 */
static void
test_rename_onto(
	unsigned port)
{
	struct rf_sftp_place *place;
	char path[PATH_SIZE];
	char line[128];
	FILE *file;
	int renames = 0;
	int others = 0;

	place = connect_to(port, "/fake");
	if (place == NULL)
		return;
	rename_check(place, "taken", 30000, EEXIST, "a rename onto a file");
	rename_check(place, "TAKEN", 30000, EEXIST, "a rename onto a name a case-folding server has");
	rename_check(place, "from", 30000, EEXIST, "a rename onto itself");
	rename_check(place, "dir-a", 30000, EEXIST, "a rename onto a folder");
	rename_check(place, "loop", 30000, EEXIST, "a rename onto a link");
	rename_check(place, "dangling", 30000, EEXIST, "a rename onto a broken link");
	rename_check(place, "rename-hidden", 30000, EACCES, "a rename onto a name that may not be looked at");
	rename_check(place, "err-utf8", 30000, EIO, "a rename onto a name whose look fails");
	rename_check(place, "missing", 30000, 0, "a rename onto a name that is not there");
	rename_check(place, "stall-lstat", 300, ETIMEDOUT, "a rename whose look is not answered in time");
	rename_check(place, "lstat-cut", 30000, ENOTCONN, "a rename whose look ends the connection");
	rf_sftp_backend.close(place);

	/* The server was asked to rename once: onto the name that is not there. */
	path_in(path, scripts, "fake.log");
	file = fopen(path, "r");
	check(file != NULL, "the scripted server's log");
	if (file == NULL)
		return;
	while (fgets(line, sizeof(line), file) != NULL) {
		if (strncmp(line, "rename ", 7) != 0)
			continue;
		if (strcmp(line, "rename from missing\n") == 0)
			renames++;
		else
			others++;
	}
	(void)fclose(file);
	check(renames == 1 && others == 0, "no RENAME for a name that is there or cannot be looked at");
}

/* A full or a read-only file system, on a server that runs where a small one is mounted. */
static void
test_full(
	struct sshd *server)
{
	struct rf_sftp_place *place;
	struct rf_file *file = NULL;
	struct rf_info info;
	char folder[PATH_SIZE];
	char name[32];
	unsigned char *bytes;
	int error = 0;
	int index;

	path_in(folder, directory, "%s", server->name);
	place = connect_to(server->port, folder);
	if (place == NULL)
		return;

	/* No file left: folders until the file system has no more. */
	for (index = 0; index < 100; index++) {
		(void)snprintf(name, sizeof(name), "d%d", index);
		error = make_in(place, name);
		if (error != 0)
			break;
	}
	check_error(error, ENOSPC, "a folder where no file is left");
	for (index = index - 1; index >= 0; index--) {
		struct rf_call call;

		(void)snprintf(name, sizeof(name), "d%d", index);
		begin(&call, 30000);
		check_error(rf_sftp_backend.remove_folder(place, &call, name), 0, "remove it again");
	}

	/* No block left. */
	bytes = calloc(1, 1U << 20);
	check_error(open_to(place, "big", RF_OPEN_WRITE | RF_OPEN_NEW, &file, &info), 0, "make big");
	if (file != NULL) {
		check_error(write_in(place, file, 0, bytes, 1U << 20, NULL), ENOSPC, "a write where no block is left");
		(void)close_in(place, file, &info);
	}
	free(bytes);
	rf_sftp_backend.close(place);
}

static void
test_read_only(
	struct sshd *server)
{
	struct rf_sftp_place *place;
	struct rf_file *file = NULL;
	struct rf_info info;
	struct rf_call call;
	char folder[PATH_SIZE];

	path_in(folder, directory, "%s", server->name);
	place = connect_to(server->port, folder);
	if (place == NULL)
		return;
	check_error(open_to(place, "new", RF_OPEN_WRITE | RF_OPEN_NEW, &file, &info), EROFS, "a new file, read only");
	check_error(open_to(place, "f", RF_OPEN_WRITE, &file, &info), EROFS, "a write open, read only");
	check_error(make_in(place, "made"), EROFS, "a folder, read only");
	check_error(rename_in(place, "f", "g", 0), EROFS, "a rename, read only");
	begin(&call, 30000);
	check_error(rf_sftp_backend.remove_file(place, &call, "f"), EIO, "a removal, read only");
	rf_sftp_backend.close(place);
}

/* A write under way when the server ends. */
struct writer {
	struct rf_sftp_place *place;
	struct rf_file *file;
	unsigned char *bytes;
	size_t size;
	int error;
	int unsure;
};

static void *
writer_thread(
	void *argument)
{
	struct writer *writer = argument;

	writer->error = write_in(writer->place, writer->file, 0, writer->bytes, writer->size, &writer->unsure);
	return NULL;
}

static void
test_write_cut(
	struct sshd *server)
{
	static struct relay relay;
	struct rf_sftp_place *place;
	struct rf_info info;
	struct writer writer;
	pthread_t thread;
	char folder[PATH_SIZE];
	pid_t pid;

	relay_start(&relay, server->port);
	path_in(folder, directory, "write-cut");
	(void)mkdir(folder, 0700);
	place = connect_to(relay.port, folder);
	if (place == NULL)
		return;
	memset(&writer, 0, sizeof(writer));
	writer.place = place;
	writer.size = BIG_SIZE;
	writer.bytes = calloc(1, writer.size);
	check_error(open_to(place, "big", RF_OPEN_WRITE | RF_OPEN_NEW, &writer.file, &info), 0, "make the file of the cut");
	if (writer.file != NULL) {
		(void)pthread_create(&thread, NULL, writer_thread, &writer);
		sleep_ms(300);
		pid = server_sftp_pid(server->name);
		check(pid != 0, "the server of the cut is found");
		if (pid != 0)
			(void)kill(pid, SIGKILL);
		(void)pthread_join(thread, NULL);
		check_error(writer.error, ENOTCONN, "a write when the server ends");
		check(writer.unsure != 0, "and it is unsure");
		check_error(close_in(place, writer.file, &info), ENOTCONN, "close after it");
	}
	free(writer.bytes);
	rf_sftp_backend.close(place);
}

/* A thread that only looks, until it is answered. */
struct looker {
	struct rf_sftp_place *place;
	int error;
};

static void *
looker_thread(
	void *argument)
{
	struct looker *looker = argument;
	struct rf_info info;

	looker->error = look_in(looker->place, "t", 0, &info);
	return NULL;
}

/* A written file whose close finds every place among the requests taken. */
static void
test_close_full(
	struct sshd *server)
{
	struct rf_sftp_place *place;
	struct rf_file *file = NULL;
	struct rf_info info;
	struct rf_call call;
	struct looker lookers[72];
	pthread_t threads[72];
	char folder[PATH_SIZE];
	pid_t pid;
	int64_t started;
	int index;
	int error;

	path_in(folder, directory, "close-full");
	(void)mkdir(folder, 0700);
	place = connect_to(server->port, folder);
	if (place == NULL)
		return;
	check_error(open_to(place, "t", RF_OPEN_WRITE | RF_OPEN_NEW, &file, &info), 0, "make the file to close");
	pid = server_sftp_pid(server->name);
	check(pid != 0, "the server is found");
	if (file == NULL || pid == 0) {
		rf_sftp_backend.close(place);
		return;
	}
	stalled_pid = pid;
	(void)kill(pid, SIGSTOP);
	for (index = 0; index < 72; index++) {
		lookers[index].place = place;
		lookers[index].error = -1;
		(void)pthread_create(&threads[index], NULL, looker_thread, &lookers[index]);
	}
	sleep_ms(500);
	rf_call_begin(&call, NULL, 200, 0);
	started = now_ms();
	error = rf_sftp_backend.close_file(place, &call, file, &info);
	printf("remote-sftp: the close with no place left answered in %lld ms\n", (long long)(now_ms() - started));
	check_error(error, ETIMEDOUT, "a close that cannot be sent");
	check(call.unsure != 0, "and the written file is unsure");
	(void)kill(pid, SIGCONT);
	stalled_pid = 0;
	for (index = 0; index < 72; index++) {
		(void)pthread_join(threads[index], NULL);
		check_error(lookers[index].error, 0, "a look after the stall");
	}
	rf_sftp_backend.close(place);
}

/*
 * Files still open when the connection is let go: the backend frees them, and
 * the one already closed is not freed again (the leak check of the address
 * sanitizer is what counts).
 */
static void
test_left_open(
	struct sshd *server)
{
	struct rf_sftp_place *place;
	struct rf_file *written = NULL;
	struct rf_file *first = NULL;
	struct rf_file *second = NULL;
	struct rf_info info;
	char folder[PATH_SIZE];

	path_in(folder, directory, "left-open");
	(void)mkdir(folder, 0700);
	place = connect_to(server->port, folder);
	if (place == NULL)
		return;
	check_error(open_to(place, "w", RF_OPEN_WRITE | RF_OPEN_NEW, &written, &info), 0, "make w and leave it open");
	check_error(open_in(place, "w", &first, &info), 0, "open w to read, to close");
	check_error(open_in(place, "w", &second, &info), 0, "open w to read, and leave it open");
	if (first != NULL)
		check_error(close_in(place, first, &info), 0, "close one of the three");
	rf_sftp_backend.close(place);
}

int
main(
	int argc,
	char **argv)
{
	char path[PATH_SIZE];
	struct passwd *account;
	struct rf_sftp_place *place;
	FILE *file;
	size_t length;
	int small;
	int index;

	if (argc != 3) {
		printf("usage: remote-sftp-host-test DIRECTORY SCRIPTS\n");
		return 2;
	}
	setvbuf(stdout, NULL, _IOLBF, 0);
	(void)signal(SIGPIPE, SIG_IGN);
	(void)signal(SIGTERM, interrupted);
	(void)signal(SIGINT, interrupted);
	directory = argv[1];
	scripts = argv[2];
	account = getpwuid(getuid());
	(void)snprintf(user_name, sizeof(user_name), "%s", account->pw_name);
	path_in(path, directory, "hostkey.pub");
	file = fopen(path, "r");
	if (file == NULL || fgets(host_key, sizeof(host_key), file) == NULL)
		return 2;
	(void)fclose(file);
	length = strlen(host_key);
	while (length > 0 && host_key[length - 1] == '\n')
		host_key[--length] = '\0';

	make_files();
	small = 0;
	path_in(path, scripts, "sftp-full");
	if (access(path, X_OK) == 0)
		small = 1;
	for (index = 0; index < (small != 0 ? SERVERS : SERVERS - 2); index++)
		sshd_start(&servers[index]);

	test_matrix(&servers[0], 1, "openssh");
	test_matrix(&servers[1], 0, "noext");
	test_relay(&servers[0]);
	place = connect_to(servers[3].port, "/fake");
	if (place != NULL) {
		test_stalls(place);
		test_broken(place);
		rf_sftp_backend.close(place);
	}
	test_write_broken(servers[3].port);
	test_rename_onto(servers[3].port);
	test_cut(servers[3].port);
	test_leak(&servers[2]);
	test_changes(&servers[0], 1);
	test_changes(&servers[1], 0);
	test_contract(&servers[0]);
	test_contract(&servers[1]);
	test_contract(&servers[2]);
	test_write_cut(&servers[0]);
	test_close_full(&servers[0]);
	test_left_open(&servers[0]);
	test_write_pieces(&servers[0]);
	if (small != 0) {
		test_full(&servers[5]);
		test_read_only(&servers[6]);
	} else {
		printf("remote-sftp: full and read-only file systems not run (no user namespaces)\n");
	}
	test_kill(&servers[4]);

	for (index = 0; index < SERVERS; index++)
		sshd_stop(&servers[index]);

	if (failures != 0) {
		printf("remote-sftp: %d checks failed\n", failures);
		return 1;
	}
	printf("remote-sftp: all checks passed\n");
	return 0;
}
