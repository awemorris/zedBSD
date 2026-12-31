/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the writing of the SMB backend of Remote Files (smb.h) on the host:
 * making, writing, resizing, flushing, times, folders and closing, what an
 * interrupted change says of itself, and what never leaves the server changed,
 * against the fake server or against a Samba of our own.  The results are read
 * from the share's directory.
 *
 * The contract of every backend (remote-backend-check.h) runs through a relay
 * of this test, which can cut the connection and stop the answers.
 *
 *   remote-smb-write-host-test fake SERVER DIRECTORY SHARE PEER
 *   remote-smb-write-host-test samba PORT PASSWORD_FILE DIRECTORY SHARE PEER SMALL
 *
 * SERVER is tests/smb-server-fake.py, PEER tests/smb-samba-peer.py (another
 * client holding a file), DIRECTORY takes the logs and SHARE is the directory
 * the server shares.  SMALL is 1 when the Samba has the share "small".
 */

#include "tests/remote-backend-check.h"
#include "tests/smb-client-link.h"
#include "userland/desktop/remotefiles/smb.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <pwd.h>
#include <signal.h>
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
#define MIB		(1024U * 1024U)
#define THREADS		4
#define RELAY_PAIRS	8
#define RELAY_BUFFER	65536
#define JAPANESE_FILE	"\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e.txt"

/* A child that holds a file of the server with a share access of its own. */
struct peer {
	pid_t pid;
	FILE *to;
	FILE *from;
};

/* A write made from another thread. */
struct job {
	void *server;
	struct rf_file *file;
	const uint8_t *bytes;
	uint64_t offset;
	size_t size;
	int error;
};

/*
 * The request that fails to be made: the ask_fail_at-th one from now on, none
 * when it is 0.  The test is linked with rf_smb_ask_new wrapped, so that the
 * backend's calls of it come here.
 */
static atomic_uint ask_fail_at;
static atomic_uint ask_failed;

int __real_rf_smb_ask_new(struct rf_smb *smb, size_t size, int (*reply)(struct rf_smb_ask *, const struct smb_client_reply *), struct rf_smb_ask **ask);
int __wrap_rf_smb_ask_new(struct rf_smb *smb, size_t size, int (*reply)(struct rf_smb_ask *, const struct smb_client_reply *), struct rf_smb_ask **ask);

/* What one end of a relayed connection sent and the other has not taken yet. */
struct relay_way {
	uint8_t bytes[RELAY_BUFFER];
	size_t have;
	size_t sent;
};

/* One relayed connection: ends[0] the backend's, ends[1] the server's; ways[n] goes from ends[n]. */
struct relay_pair {
	int used;
	int ends[2];
	struct relay_way ways[2];
};

/*
 * A relay between the backend and the server, on a thread of its own.  An order
 * of the test is counted, and done follows once the thread acts by it.
 */
struct relay {
	pthread_t thread;
	int listener;
	int wake[2];
	unsigned port;
	unsigned server_port;
	atomic_int stalled;
	atomic_int cut;
	atomic_int cut_sent;	/* ends a connection once what the backend sent on it went on */
	atomic_int ending;
	atomic_uint ordered;
	atomic_uint done;
	struct relay_pair pairs[RELAY_PAIRS];
};

/* The configuration of the run; set once by main. */
static const char *share_root;
static const char *peer_script;
static const char *password_path;
static const char *password_text;
static const char *account;
static const char *local_account;
static char fake_password_path[PATH_SIZE];
static unsigned samba_port;
static int samba;
static int small_share;

/* The failures when the running row began. */
static unsigned long row_start;
static const char *row_name;

/* Makes a request, or says there is no memory for the one the row names. */
int
__wrap_rf_smb_ask_new(
	struct rf_smb *smb,
	size_t size,
	int (*reply)(struct rf_smb_ask *, const struct smb_client_reply *),
	struct rf_smb_ask **ask)
{
	unsigned left;

	/* Counts down to the one that fails. */
	left = atomic_load(&ask_fail_at);
	if (left != 0) {
		atomic_store(&ask_fail_at, left - 1U);
		if (left == 1U) {
			atomic_store(&ask_failed, 1U);
			*ask = NULL;
			return ENOMEM;
		}
	}

	/* Succeeded or not: the real one's answer. */
	return __real_rf_smb_ask_new(smb, size, reply, ask);
}

/* What the other side of the run is called. */
static const char *
side(void)
{
	/* The word the report names. */
	if (samba != 0)
		return "samba";
	return "fake";
}

static void
row_begin(
	const char *name)
{
	row_name = name;
	row_start = failures;
	(void)snprintf(context, sizeof(context), "%s %s", side(), name);
}

static void
row_end(void)
{
	if (failures == row_start) {
		printf("remote-smb-write: %s %s: ok\n", side(), row_name);
	} else {
		printf("remote-smb-write: %s %s: FAIL\n", side(), row_name);
	}
}

/* The bytes of one test file: a pattern that depends on the seed. */
static uint8_t *
pattern(
	size_t size,
	unsigned seed)
{
	uint8_t *bytes;
	size_t index;

	bytes = malloc(size + 1U);
	if (bytes == NULL)
		exit(2);
	for (index = 0; index < size; index++)
		bytes[index] = (uint8_t)(index * 31U + (index >> 13) + seed);
	return bytes;
}

static void
path_in(
	char *full,
	const char *name)
{
	(void)snprintf(full, PATH_SIZE, "%s/%s", share_root, name);
}

/* Whether the file of the disk holds exactly these bytes. */
static int
disk_is(
	const char *name,
	const uint8_t *bytes,
	size_t size)
{
	char full[PATH_SIZE];
	struct stat status;
	uint8_t *read_bytes;
	FILE *file;
	size_t got;
	int same;

	path_in(full, name);
	if (stat(full, &status) != 0 || (size_t)status.st_size != size)
		return 0;
	file = fopen(full, "rb");
	if (file == NULL)
		return 0;
	read_bytes = malloc(size + 1U);
	if (read_bytes == NULL)
		exit(2);
	got = fread(read_bytes, 1, size, file);
	(void)fclose(file);
	same = 0;
	if (got == size && memcmp(read_bytes, bytes, size) == 0)
		same = 1;
	free(read_bytes);
	return same;
}

/* How many files of the top of the share hold exactly these bytes, whatever their disk name. */
static int
disk_count(
	const uint8_t *bytes,
	size_t size)
{
	struct dirent *entry;
	DIR *folder;
	int found;

	folder = opendir(share_root);
	if (folder == NULL)
		return -1;
	found = 0;
	for (;;) {
		entry = readdir(folder);
		if (entry == NULL)
			break;
		if (entry->d_type == DT_REG && disk_is(entry->d_name, bytes, size) != 0)
			found++;
	}
	(void)closedir(folder);
	return found;
}

static void
make_disk_file(
	const char *name,
	const uint8_t *bytes,
	size_t size,
	mode_t mode)
{
	char full[PATH_SIZE];
	int made;

	path_in(full, name);
	(void)unlink(full);
	made = open(full, O_WRONLY | O_CREAT | O_EXCL, 0644);
	if (made < 0 || write(made, bytes, size) != (ssize_t)size) {
		printf("FAIL: cannot make %s\n", full);
		exit(2);
	}
	(void)fchmod(made, mode);
	(void)close(made);
}

static void
make_disk_folder(
	const char *name,
	mode_t mode)
{
	char full[PATH_SIZE];

	path_in(full, name);
	if (mkdir(full, 0755) != 0 && errno != EEXIST) {
		printf("FAIL: cannot make %s\n", full);
		exit(2);
	}
	(void)chmod(full, mode);
}

static int
ask_password(
	void *context_of,
	const struct rf_question *question,
	struct rf_answer *answer)
{
	(void)context_of;
	(void)question;
	answer->yes = 1;
	(void)snprintf(answer->secret, sizeof(answer->secret), "%s", password_text);
	return 0;
}

static void
call_new(
	struct rf_call *call)
{
	rf_call_begin(call, NULL, 120000, 0);
}

/* Connects to a folder of a share; a failure ends the run, since nothing can be checked. */
static void *
connect_in(
	unsigned port,
	const char *place,
	const char *folder)
{
	struct rf_target target;
	struct rf_asker asker;
	struct rf_call call;
	void *server;
	int error;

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
	rf_call_begin(&call, NULL, 60000, 0);
	server = NULL;
	error = rf_smb_backend.open(&target, &asker, &call, &server);
	if (error != 0) {
		printf("FAIL: cannot connect: %d %s\n", error, call.detail);
		exit(2);
	}
	return server;
}

static void *
connect_share(
	unsigned port,
	const char *place)
{
	return connect_in(port, place, "");
}

static void *
connect_folder(
	unsigned port,
	const char *folder)
{
	return connect_in(port, "files", folder);
}

/* Opens a file; the call of the try is left in call. */
static int
open_as(
	void *server,
	struct rf_call *call,
	const char *path,
	unsigned flags,
	struct rf_file **file)
{
	struct rf_info info;

	call_new(call);
	*file = NULL;
	return rf_smb_backend.open_file(server, call, path, flags, 0600, &info, file);
}

static struct rf_file *
open_new(
	void *server,
	const char *path)
{
	struct rf_call call;
	struct rf_file *file;
	int error;

	error = open_as(server, &call, path, RF_OPEN_WRITE | RF_OPEN_NEW, &file);
	check(error == 0 && file != NULL, "made");
	if (error != 0)
		printf("  make \"%s\": %d (%s) %s\n", path, error, strerror(error), call.detail);
	return file;
}

static int
write_at(
	void *server,
	struct rf_call *call,
	struct rf_file *file,
	uint64_t offset,
	const uint8_t *bytes,
	size_t size)
{
	int error;

	call_new(call);
	error = rf_smb_backend.write(server, call, file, offset, bytes, size);
	if (error != 0)
		printf("  write %llu+%zu: %d (%s) %s\n", (unsigned long long)offset, size, error, strerror(error), call->detail);
	return error;
}

static int
close_file(
	void *server,
	struct rf_file *file,
	struct rf_info *info)
{
	struct rf_call call;
	struct rf_info told;
	int error;

	if (info == NULL)
		info = &told;
	call_new(&call);
	error = rf_smb_backend.close_file(server, &call, file, info);
	return error;
}

/* Makes a file of these bytes through the backend and checks the disk. */
static void
put_file(
	void *server,
	const char *path,
	uint64_t offset,
	const uint8_t *bytes,
	size_t size)
{
	struct rf_call call;
	struct rf_info info;
	struct rf_file *file;
	uint8_t *whole;
	size_t total;

	file = open_new(server, path);
	if (file == NULL)
		return;
	check(write_at(server, &call, file, offset, bytes, size) == 0, "written");
	check(close_file(server, file, &info) == 0, "closed");
	total = 0;
	if (size != 0)
		total = (size_t)offset + size;
	check(info.kind == RF_KIND_FILE && info.size == total, "the close tells the size");
	whole = calloc(1, total + 1U);
	if (whole == NULL)
		exit(2);
	if (size != 0)
		memcpy(whole + offset, bytes, size);
	check(disk_is(path, whole, total) != 0, "the disk holds the bytes");
	free(whole);
}

static void
start_peer(
	struct peer *peer,
	unsigned port)
{
	int to_peer[2];
	int from_peer[2];
	char number[16];
	pid_t pid;

	(void)snprintf(number, sizeof(number), "%u", port);
	if (pipe(to_peer) != 0 || pipe(from_peer) != 0)
		exit(2);
	pid = fork();
	if (pid < 0)
		exit(2);
	if (pid == 0) {
		(void)dup2(to_peer[0], 0);
		(void)dup2(from_peer[1], 1);
		(void)close(to_peer[0]);
		(void)close(to_peer[1]);
		(void)close(from_peer[0]);
		(void)close(from_peer[1]);
		(void)execl("/usr/bin/python3", "/usr/bin/python3", peer_script, number, password_path, (char *)NULL);
		_exit(127);
	}
	(void)close(to_peer[0]);
	(void)close(from_peer[1]);
	peer->pid = pid;
	peer->to = fdopen(to_peer[1], "w");
	peer->from = fdopen(from_peer[0], "r");
	if (peer->to == NULL || peer->from == NULL)
		exit(2);
}

/* Has the peer do one thing and tells whether it said ok. */
static int
peer_says(
	struct peer *peer,
	const char *command)
{
	char line[64];

	(void)fprintf(peer->to, "%s\n", command);
	(void)fflush(peer->to);
	if (fgets(line, sizeof(line), peer->from) == NULL)
		return 0;
	return strcmp(line, "ok\n") == 0;
}

static void
stop_peer(
	struct peer *peer)
{
	int status;

	(void)fprintf(peer->to, "quit\n");
	(void)fclose(peer->to);
	(void)fclose(peer->from);
	(void)waitpid(peer->pid, &status, 0);
}

/* Ends both ends of a relayed connection. */
static void
relay_drop(
	struct relay_pair *pair)
{
	(void)close(pair->ends[0]);
	(void)close(pair->ends[1]);
	pair->used = 0;
}

/* Takes a new connection of the backend and makes the one to the server for it. */
static void
relay_accept(
	struct relay *relay)
{
	struct sockaddr_in address;
	struct relay_pair *pair;
	int from;
	int to;
	int index;

	from = accept(relay->listener, NULL, NULL);
	if (from < 0)
		return;
	to = socket(AF_INET, SOCK_STREAM, 0);
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_port = htons((uint16_t)relay->server_port);
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	if (to < 0 || connect(to, (struct sockaddr *)&address, sizeof(address)) != 0) {
		(void)close(from);
		(void)close(to);
		return;
	}
	(void)fcntl(from, F_SETFL, O_NONBLOCK);
	(void)fcntl(to, F_SETFL, O_NONBLOCK);
	for (index = 0; index < RELAY_PAIRS; index++) {
		pair = &relay->pairs[index];
		if (pair->used != 0)
			continue;
		pair->used = 1;
		pair->ends[0] = from;
		pair->ends[1] = to;
		pair->ways[0].have = 0;
		pair->ways[1].have = 0;
		return;
	}
	(void)close(from);
	(void)close(to);
}

/* Moves what one end sent towards the other; the connection ends when an end does. */
static void
relay_move(
	struct relay *relay,
	struct relay_pair *pair,
	int side)
{
	struct relay_way *way;
	ssize_t got;

	way = &pair->ways[side];
	if (way->have == 0) {
		got = recv(pair->ends[side], way->bytes, sizeof(way->bytes), 0);
		if (got == 0 || (got < 0 && errno != EAGAIN && errno != EINTR)) {
			relay_drop(pair);
			return;
		}
		if (got < 0)
			return;
		way->have = (size_t)got;
		way->sent = 0;
	}
	got = send(pair->ends[1 - side], way->bytes + way->sent, way->have - way->sent, MSG_NOSIGNAL);
	if (got < 0 && errno != EAGAIN && errno != EINTR) {
		relay_drop(pair);
		return;
	}
	if (got > 0)
		way->sent += (size_t)got;
	if (way->sent != way->have)
		return;
	way->have = 0;
	if (side == 0 && atomic_exchange(&relay->cut_sent, 0) != 0)
		relay_drop(pair);
}

/* The relay's thread: copies while it is not stalled, and obeys the test's orders. */
static void *
relay_run(
	void *context_of)
{
	struct relay *relay;
	struct relay_pair *pair;
	struct pollfd polled[2 + 2 * RELAY_PAIRS];
	unsigned ordered;
	uint8_t byte[16];
	nfds_t count;
	int stalled;
	int index;
	int side;

	relay = context_of;
	for (;;) {
		/* The orders given until now count from here on. */
		ordered = atomic_load(&relay->ordered);
		if (atomic_exchange(&relay->cut, 0) != 0) {
			for (index = 0; index < RELAY_PAIRS; index++) {
				if (relay->pairs[index].used != 0)
					relay_drop(&relay->pairs[index]);
			}
		}
		stalled = atomic_load(&relay->stalled);
		atomic_store(&relay->done, ordered);
		if (atomic_load(&relay->ending) != 0)
			break;

		/* Waits for something to move, or an order. */
		count = 0;
		polled[count].fd = relay->wake[0];
		polled[count++].events = POLLIN;
		polled[count].fd = relay->listener;
		polled[count++].events = POLLIN;
		for (index = 0; stalled == 0 && index < RELAY_PAIRS; index++) {
			pair = &relay->pairs[index];
			for (side = 0; pair->used != 0 && side < 2; side++) {
				polled[count].fd = pair->ends[side];
				polled[count].events = 0;
				if (pair->ways[side].have == 0)
					polled[count].events |= POLLIN;
				if (pair->ways[1 - side].have != 0)
					polled[count].events |= POLLOUT;
				count++;
			}
		}
		if (poll(polled, count, 100) < 0)
			continue;
		if ((polled[0].revents & POLLIN) != 0)
			(void)!read(relay->wake[0], byte, sizeof(byte));
		if ((polled[1].revents & POLLIN) != 0)
			relay_accept(relay);
		if (stalled != 0 || atomic_load(&relay->ordered) != ordered)
			continue;
		for (index = 0; index < RELAY_PAIRS; index++) {
			pair = &relay->pairs[index];
			for (side = 0; pair->used != 0 && side < 2; side++)
				relay_move(relay, pair, side);
		}
	}
	for (index = 0; index < RELAY_PAIRS; index++) {
		if (relay->pairs[index].used != 0)
			relay_drop(&relay->pairs[index]);
	}
	return NULL;
}

/* Gives an order and waits until the relay acts by it. */
static int
relay_order(
	struct relay *relay)
{
	struct timespec pause;
	unsigned order;
	int tries;

	order = atomic_fetch_add(&relay->ordered, 1U) + 1U;
	(void)!write(relay->wake[1], "o", 1);
	pause.tv_sec = 0;
	pause.tv_nsec = 1000000;
	for (tries = 0; tries < 5000; tries++) {
		if (atomic_load(&relay->done) >= order)
			return 0;
		(void)nanosleep(&pause, NULL);
	}
	return ETIMEDOUT;
}

/* The check's cut: ends every connection through the relay. */
static int
relay_cut(
	void *context_of)
{
	struct relay *relay;

	relay = context_of;
	atomic_store(&relay->cut, 1);
	return relay_order(relay);
}

/* The check's stall: the answers stop, and go on. */
static int
relay_stall(
	void *context_of,
	int on)
{
	struct relay *relay;

	relay = context_of;
	atomic_store(&relay->stalled, on);
	return relay_order(relay);
}

static struct relay *
relay_start(
	unsigned server_port)
{
	struct sockaddr_in address;
	struct relay *relay;
	socklen_t size;

	relay = calloc(1, sizeof(*relay));
	if (relay == NULL || pipe(relay->wake) != 0)
		exit(2);
	relay->server_port = server_port;
	relay->listener = socket(AF_INET, SOCK_STREAM, 0);
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	size = sizeof(address);
	if (relay->listener < 0 || bind(relay->listener, (struct sockaddr *)&address, size) != 0 ||
	    listen(relay->listener, RELAY_PAIRS) != 0 ||
	    getsockname(relay->listener, (struct sockaddr *)&address, &size) != 0)
		exit(2);
	relay->port = ntohs(address.sin_port);
	if (pthread_create(&relay->thread, NULL, relay_run, relay) != 0)
		exit(2);
	return relay;
}

static void
relay_end(
	struct relay *relay)
{
	atomic_store(&relay->ending, 1);
	(void)relay_order(relay);
	(void)pthread_join(relay->thread, NULL);
	(void)close(relay->listener);
	(void)close(relay->wake[0]);
	(void)close(relay->wake[1]);
	free(relay);
}

/* The contract of every backend, in an empty folder of the share. */
static void
row_contract(
	unsigned port)
{
	static unsigned rounds;
	struct rf_check contract;
	struct rf_asker asker;
	struct relay *relay;
	char folder[64];
	int found;

	relay = relay_start(port);
	(void)snprintf(folder, sizeof(folder), "contract-%ld-%u", (long)getpid(), rounds++);
	make_disk_folder(folder, 0755);
	memset(&contract, 0, sizeof(contract));
	contract.backend = &rf_smb_backend;
	contract.target.host = "127.0.0.1";
	contract.target.port = relay->port;
	contract.target.user = account;
	contract.target.domain = "";
	contract.target.place = "files";
	contract.target.folder = folder;
	contract.target.key_file = "";
	asker.ask = ask_password;
	asker.context = NULL;
	contract.asker = &asker;
	contract.cut = relay_cut;
	contract.stall = relay_stall;
	contract.context = relay;
	found = rf_backend_check(&contract);
	printf("remote-smb-write: contract %s: %d failures\n", side(), found);
	checks++;
	failures += (unsigned long)found;
	relay_end(relay);
}

/* Making: the names are made once, and a name that is there is left as it is. */
static void
row_new(
	void *server)
{
	static const char *const names[] = { "new-plain", JAPANESE_FILE, "ends with a space " };
	struct rf_call call;
	struct rf_file *file;
	struct rf_info info;
	uint8_t *bytes;
	unsigned index;
	int error;

	row_begin("new");
	for (index = 0; index < 3; index++) {
		bytes = pattern(100U + index, 7U + index);
		file = open_new(server, names[index]);
		if (file == NULL) {
			free(bytes);
			continue;
		}
		check(write_at(server, &call, file, 0, bytes, 100U + index) == 0, "written");
		check(close_file(server, file, NULL) == 0, "closed");
		check(disk_count(bytes, 100U + index) == 1, "one file holds the bytes");
		call_new(&call);
		check(rf_smb_backend.look(server, &call, names[index], 0, &info) == 0 && info.size == 100U + index, "looked");
		error = open_as(server, &call, names[index], RF_OPEN_WRITE | RF_OPEN_NEW, &file);
		check(error == EEXIST && file == NULL, "a name that is there is EEXIST");
		check(disk_count(bytes, 100U + index) == 1, "and is left as it was");
		free(bytes);
	}
	row_end();
}

/* Writing: every size, a hole and a rewrite in the middle, byte for byte on the disk. */
static void
row_write(
	void *server,
	int big)
{
	static const size_t sizes[] = { 0, 1, MIB - 1U, MIB + 1U, 20U * MIB };
	static unsigned made_names;
	struct rf_call call;
	struct rf_file *file;
	uint8_t *bytes;
	uint8_t *expected;
	char name[64];
	size_t size;
	unsigned index;

	row_begin("write");
	made_names++;
	for (index = 0; index < 5; index++) {
		size = sizes[index];
		if (size > 2U * MIB && big == 0)
			continue;
		(void)snprintf(name, sizeof(name), "size-%u-%zu", made_names, size);
		bytes = pattern(size, 3U + index);
		put_file(server, name, 0, bytes, size);
		free(bytes);
	}

	/* A write past the end leaves a hole of zeros. */
	(void)snprintf(name, sizeof(name), "hole-%u", made_names);
	bytes = pattern(100, 11);
	put_file(server, name, 3U * MIB + 5U, bytes, 100);
	free(bytes);

	/* A rewrite in the middle leaves the rest. */
	(void)snprintf(name, sizeof(name), "middle-%u", made_names);
	expected = pattern(MIB, 1);
	make_disk_file(name, expected, MIB, 0644);
	bytes = pattern(200000, 99);
	check(open_as(server, &call, name, RF_OPEN_WRITE, &file) == 0, "opened to write");
	if (file != NULL) {
		check(write_at(server, &call, file, 300000, bytes, 200000) == 0, "rewritten");
		check(write_at(server, &call, file, 0, bytes, 0) == 0, "an empty write");
		check(close_file(server, file, NULL) == 0, "closed");
		memcpy(expected + 300000, bytes, 200000);
		check(disk_is(name, expected, MIB) != 0, "only the range changed");
	}
	free(bytes);
	free(expected);
	row_end();
}

static void *
write_file_job(
	void *argument)
{
	struct job *job;
	struct rf_call call;

	job = argument;
	call_new(&call);
	job->error = rf_smb_backend.write(job->server, &call, job->file, job->offset, job->bytes, job->size);
	return NULL;
}

/* Four threads write a file each at once. */
static void
row_threads(
	void *server)
{
	struct job jobs[THREADS];
	pthread_t threads[THREADS];
	uint8_t *bytes[THREADS];
	char name[64];
	int index;

	row_begin("threads");
	for (index = 0; index < THREADS; index++) {
		bytes[index] = pattern(2U * MIB, 40U + (unsigned)index);
		(void)snprintf(name, sizeof(name), "thread-%d", index);
		jobs[index].server = server;
		jobs[index].file = open_new(server, name);
		jobs[index].bytes = bytes[index];
		jobs[index].offset = 0;
		jobs[index].size = 2U * MIB;
		jobs[index].error = -1;
	}
	for (index = 0; index < THREADS; index++)
		(void)pthread_create(&threads[index], NULL, write_file_job, &jobs[index]);
	for (index = 0; index < THREADS; index++) {
		(void)pthread_join(threads[index], NULL);
		check(jobs[index].error == 0, "written");
		if (jobs[index].file != NULL)
			check(close_file(server, jobs[index].file, NULL) == 0, "closed");
		(void)snprintf(name, sizeof(name), "thread-%d", index);
		check(disk_is(name, bytes[index], 2U * MIB) != 0, "the disk holds the bytes");
		free(bytes[index]);
	}
	row_end();
}

static int
resize_to(
	void *server,
	struct rf_call *call,
	struct rf_file *file,
	uint64_t size)
{
	call_new(call);
	return rf_smb_backend.resize(server, call, file, size);
}

/* The end a read of the whole file tells. */
static int
read_end_sink(
	void *context_of,
	uint64_t offset,
	const void *bytes,
	size_t size)
{
	(void)context_of;
	(void)offset;
	(void)bytes;
	(void)size;
	return 0;
}

static void
row_resize(
	void *server)
{
	struct rf_call call;
	struct rf_file *file;
	uint8_t *bytes;
	uint8_t *grown;
	uint64_t end;
	int error;

	row_begin("resize");
	bytes = pattern(100000, 5);
	make_disk_file("resized", bytes, 100000, 0644);
	check(open_as(server, &call, "resized", RF_OPEN_READ | RF_OPEN_WRITE, &file) == 0, "opened");
	if (file != NULL) {
		check(resize_to(server, &call, file, 10) == 0, "shrunk");
		check(disk_is("resized", bytes, 10) != 0, "the disk is shorter");
		check(resize_to(server, &call, file, 200000) == 0, "grown");
		grown = calloc(1, 200000);
		memcpy(grown, bytes, 10);
		check(disk_is("resized", grown, 200000) != 0, "grown with zeros");
		free(grown);
		check(resize_to(server, &call, file, 50) == 0, "shrunk again");
		end = UINT64_MAX;
		call_new(&call);
		error = rf_smb_backend.read(server, &call, file, 0, 1000, read_end_sink, NULL, &end);
		check(error == 0 && end == 50, "a read after it ends at the new size");
		end = UINT64_MAX;
		call_new(&call);
		error = rf_smb_backend.read(server, &call, file, 1000, 1000, read_end_sink, NULL, &end);
		check(error == 0 && end == 50, "a read past the new size ends at it");
		check(resize_to(server, &call, file, 0) == 0, "emptied");
		check(disk_is("resized", bytes, 0) != 0, "the disk is empty");
		check(resize_to(server, &call, file, (uint64_t)1 << 63) == EFBIG, "a size too large");
		check(close_file(server, file, NULL) == 0, "closed");
	}
	free(bytes);
	row_end();
}

/* A look at a name itself; the modification and change times must hold to the hundred nanoseconds. */
static int
look_name(
	void *server,
	const char *path,
	struct rf_info *info)
{
	struct rf_call call;

	call_new(&call);
	return rf_smb_backend.look(server, &call, path, 0, info);
}

static int
same_time(
	const struct timespec *one,
	const struct timespec *other)
{
	return one->tv_sec == other->tv_sec && one->tv_nsec == other->tv_nsec;
}

/* What a close told against a look. */
static void
check_told(
	void *server,
	const char *path,
	const struct rf_info *told)
{
	struct rf_info looked;

	check(look_name(server, path, &looked) == 0, "looked");
	check(told->kind == RF_KIND_FILE && told->size == looked.size, "the size the close told");
	check(same_time(&told->modified, &looked.modified), "the modification time the close told");
	check(same_time(&told->changed, &looked.changed), "the change time the close told");
}

/* The version of a written file is what the close told, now and three seconds later. */
static void
row_version(
	void *server,
	unsigned port)
{
	static const char *const names[] = { "v-close", "v-flush", "v-size", "v-held" };
	struct rf_call call;
	struct rf_file *file;
	struct rf_info told[4];
	struct peer peer;
	uint8_t *bytes;
	struct timespec pause;
	unsigned index;
	int held;
	int error;

	row_begin("version");
	bytes = pattern(30000, 17);
	held = 0;
	for (index = 0; index < 4; index++) {
		make_disk_file(names[index], bytes, 100, 0644);
		memset(&told[index], 0, sizeof(told[index]));
		if (index == 3) {
			start_peer(&peer, port);
			held = peer_says(&peer, "hold v-held 1 7 0");
			check(held != 0, "another holds the file");
		}
		check(open_as(server, &call, names[index], RF_OPEN_WRITE, &file) == 0, "opened");
		if (file == NULL)
			continue;
		if (index == 2)
			check(resize_to(server, &call, file, 40000) == 0, "resized");
		else
			check(write_at(server, &call, file, 0, bytes, 30000) == 0, "written");
		if (index == 1) {
			call_new(&call);
			error = rf_smb_backend.flush(server, &call, file);
			check(error == 0, "flushed");
		}
		check(close_file(server, file, &told[index]) == 0, "closed");
		check_told(server, names[index], &told[index]);
	}
	pause.tv_sec = 3;
	pause.tv_nsec = 0;
	(void)nanosleep(&pause, NULL);
	for (index = 0; index < 4; index++)
		check_told(server, names[index], &told[index]);
	if (held != 0)
		(void)peer_says(&peer, "close");
	stop_peer(&peer);
	free(bytes);
	row_end();
}

static int
set_times(
	void *server,
	struct rf_call *call,
	const char *path,
	unsigned which,
	const struct rf_info *info)
{
	call_new(call);
	return rf_smb_backend.set(server, call, path, which, info);
}

/* The times are kept to the hundred nanoseconds, the one not given stays, and a link keeps its own. */
static void
row_time(
	void *server,
	const struct server *fake)
{
	struct rf_call call;
	struct rf_info info;
	struct stat before;
	struct stat after;
	struct stat link_before;
	struct stat link_after;
	char full[PATH_SIZE];
	char link_full[PATH_SIZE];
	unsigned requests;
	int error;

	row_begin("time");
	make_disk_file("timed", (const uint8_t *)"abc", 3, 0644);
	path_in(full, "timed");
	(void)stat(full, &before);
	memset(&info, 0, sizeof(info));
	info.modified.tv_sec = 1000000000;
	info.modified.tv_nsec = 123456700;
	error = set_times(server, &call, "timed", RF_SET_MODIFIED, &info);
	check(error == 0, "set the modification time");
	if (error != 0)
		printf("  set: %d (%s) %s\n", error, strerror(error), call.detail);
	(void)stat(full, &after);
	check(after.st_mtim.tv_sec == 1000000000 && after.st_mtim.tv_nsec == 123456700, "the time given");
	check(after.st_atim.tv_sec == before.st_atim.tv_sec && after.st_atim.tv_nsec == before.st_atim.tv_nsec, "the access time stays");

	before = after;
	info.accessed.tv_sec = 1100000000;
	info.accessed.tv_nsec = 7000000;
	check(set_times(server, &call, "timed", RF_SET_ACCESSED, &info) == 0, "set the access time");
	(void)stat(full, &after);
	check(after.st_atim.tv_sec == 1100000000 && after.st_atim.tv_nsec == 7000000, "the access time given");
	check(after.st_mtim.tv_sec == before.st_mtim.tv_sec && after.st_mtim.tv_nsec == before.st_mtim.tv_nsec, "the modification time stays");

	make_disk_folder("timed-folder", 0755);
	info.modified.tv_sec = 1200000000;
	info.modified.tv_nsec = 0;
	check(set_times(server, &call, "timed-folder", RF_SET_MODIFIED, &info) == 0, "set a folder's time");
	path_in(full, "timed-folder");
	(void)stat(full, &after);
	check(after.st_mtim.tv_sec == 1200000000, "the folder's time");

	check(set_times(server, &call, "timed", 0, &info) == 0, "nothing to set");
	info.modified.tv_sec = -14831769600LL;
	check(set_times(server, &call, "timed", RF_SET_MODIFIED, &info) == EINVAL, "a time before the server's first");
	info.modified.tv_sec = 253402300800LL;
	check(set_times(server, &call, "timed", RF_SET_MODIFIED, &info) == EINVAL, "a time after the server's last");

	/* A mode is not kept, and nothing is sent for it. */
	requests = 0;
	if (fake != NULL)
		requests = log_count(fake, "request 1 CREATE");
	info.modified.tv_sec = 1000000000;
	check(set_times(server, &call, "timed", RF_SET_MODE | RF_SET_MODIFIED, &info) == EOPNOTSUPP, "a mode");
	if (fake != NULL)
		check(log_count(fake, "request 1 CREATE") == requests, "and nothing is sent");

	/* A link: neither it nor what it leads to is changed. */
	path_in(link_full, "time-link");
	(void)unlink(link_full);
	check(symlink("timed", link_full) == 0, "a link");
	path_in(full, "timed");
	(void)stat(full, &before);
	(void)lstat(link_full, &link_before);
	info.modified.tv_sec = 1300000000;
	error = set_times(server, &call, "time-link", RF_SET_MODIFIED, &info);
	check(error == EOPNOTSUPP, "a link keeps its times");
	if (error != EOPNOTSUPP)
		printf("  set link: %d (%s) %s\n", error, strerror(error), call.detail);
	(void)stat(full, &after);
	(void)lstat(link_full, &link_after);
	check(after.st_mtim.tv_sec == before.st_mtim.tv_sec && after.st_mtim.tv_nsec == before.st_mtim.tv_nsec, "the target is unchanged");
	check(link_after.st_mtim.tv_sec == link_before.st_mtim.tv_sec && link_after.st_mtim.tv_nsec == link_before.st_mtim.tv_nsec, "the link is unchanged");
	row_end();
}

/* Folders are made once, and the handle of the made one is let go before the answer. */
static void
row_folder(
	void *server,
	const struct server *fake)
{
	struct rf_call call;
	struct rf_info info;
	struct stat status;
	char full[PATH_SIZE];
	unsigned before;
	int error;

	row_begin("folder");
	call_new(&call);
	error = rf_smb_backend.make_folder(server, &call, "made-folder", 0700);
	check(error == 0, "made");
	if (error != 0)
		printf("  make_folder: %d (%s) %s\n", error, strerror(error), call.detail);
	path_in(full, "made-folder");
	check(stat(full, &status) == 0 && S_ISDIR(status.st_mode), "a folder is there");
	call_new(&call);
	check(rf_smb_backend.look(server, &call, "made-folder", 0, &info) == 0 && info.kind == RF_KIND_FOLDER, "looked");
	before = 0;
	if (fake != NULL)
		before = log_count(fake, "request 1 CLOSE");
	call_new(&call);
	check(rf_smb_backend.make_folder(server, &call, "made-folder", 0700) == EEXIST, "a folder that is there");
	call_new(&call);
	check(rf_smb_backend.make_folder(server, &call, "", 0700) == EEXIST, "the top");
	call_new(&call);
	check(rf_smb_backend.make_folder(server, &call, "no-parent/child", 0700) == ENOENT, "no parent");
	call_new(&call);
	check(rf_smb_backend.make_folder(server, &call, "made-folder/child", 0700) == 0, "a folder in it");
	if (fake != NULL)
		check(log_count(fake, "request 1 CLOSE") > before, "the handle is closed");
	row_end();
}

/* What the server refuses: the files are left as they were. */
static void
row_refused(
	void *server,
	unsigned port)
{
	struct rf_call call;
	struct rf_file *file;
	struct peer peer;
	const uint8_t *bytes;
	int error;

	row_begin("refused");
	bytes = (const uint8_t *)"keep me";
	make_disk_file("locked", bytes, 7, 0444);
	make_disk_file("held", bytes, 7, 0644);
	make_disk_folder("sealed", 0555);
	make_disk_folder("a-folder", 0755);

	error = open_as(server, &call, "locked", RF_OPEN_WRITE, &file);
	check(error == EACCES && file == NULL, "a read-only file");
	if (error != EACCES)
		printf("  locked: %d (%s) %s\n", error, strerror(error), call.detail);
	error = open_as(server, &call, "sealed/new", RF_OPEN_WRITE | RF_OPEN_NEW, &file);
	check(error == EACCES && file == NULL, "a folder that may not be written");
	if (error != EACCES)
		printf("  sealed: %d (%s) %s\n", error, strerror(error), call.detail);
	check(open_as(server, &call, "a-folder", RF_OPEN_WRITE, &file) == EISDIR, "a folder to write");
	check(open_as(server, &call, "no-parent/new", RF_OPEN_WRITE | RF_OPEN_NEW, &file) == ENOENT, "no parent");
	check(open_as(server, &call, "no-such-file", RF_OPEN_WRITE, &file) == ENOENT, "a missing file");

	start_peer(&peer, port);
	check(peer_says(&peer, "hold held 1 1 0") != 0, "another holds it without sharing writes");
	error = open_as(server, &call, "held", RF_OPEN_WRITE, &file);
	check(error == EBUSY && file == NULL, "held by another");
	if (error != EBUSY)
		printf("  held: %d (%s) %s\n", error, strerror(error), call.detail);
	(void)peer_says(&peer, "close");
	stop_peer(&peer);

	check(disk_is("locked", bytes, 7) != 0 && disk_is("held", bytes, 7) != 0, "nothing changed");
	make_disk_folder("sealed", 0755);
	row_end();
}

/* Two threads writing ranges of one file, and a server closed with a written file open. */
static void
row_close(
	unsigned port)
{
	struct job jobs[2];
	pthread_t threads[2];
	struct rf_call call;
	struct rf_file *file;
	struct rf_file *left;
	uint8_t *bytes;
	void *server;
	struct timespec pause;
	struct job stopped;
	pthread_t stopper;
	int index;

	row_begin("close");
	server = connect_share(port, "files");
	bytes = pattern(20U * MIB, 61);
	file = open_new(server, "two-writers");
	for (index = 0; index < 2; index++) {
		jobs[index].server = server;
		jobs[index].file = file;
		jobs[index].offset = (uint64_t)index * 2U * MIB;
		jobs[index].bytes = bytes + jobs[index].offset;
		jobs[index].size = 2U * MIB;
		jobs[index].error = -1;
		(void)pthread_create(&threads[index], NULL, write_file_job, &jobs[index]);
	}
	for (index = 0; index < 2; index++) {
		(void)pthread_join(threads[index], NULL);
		check(jobs[index].error == 0, "written");
	}
	check(close_file(server, file, NULL) == 0, "closed");
	check(disk_is("two-writers", bytes, 4U * MIB) != 0, "both ranges");

	/* A written file left open goes with the connection. */
	left = open_new(server, "left-open");
	check(write_at(server, &call, left, 0, bytes, 1000) == 0, "written");
	rf_smb_backend.close(server);
	check(disk_is("left-open", bytes, 1000) != 0, "what was written is there");

	/* A stop in the middle of a write returns. */
	server = connect_share(port, "files");
	file = open_new(server, "stopped-write");
	stopped.server = server;
	stopped.file = file;
	stopped.offset = 0;
	stopped.bytes = bytes;
	stopped.size = 20U * MIB;
	stopped.error = -1;
	(void)pthread_create(&stopper, NULL, write_file_job, &stopped);
	pause.tv_sec = 0;
	pause.tv_nsec = 5000000;
	(void)nanosleep(&pause, NULL);
	rf_smb_backend.stop(server);
	(void)pthread_join(stopper, NULL);
	check(stopped.error == 0 || stopped.error == ENOTCONN, "the write returned");
	rf_smb_backend.close(server);
	free(bytes);
	row_end();
}

/* Whether a call ended with the words the row asks: ENOTCONN and nothing unsure. */
static void
check_dead(
	int error,
	const struct rf_call *call,
	const char *what)
{
	check(error == ENOTCONN && call->unsure == 0, what);
	if (error != ENOTCONN || call->unsure != 0)
		printf("  dead %s: %d (%s) unsure %d\n", what, error, strerror(error), call->unsure);
}

/* After the connection is stopped nothing is sent and every change is ENOTCONN. */
static void
row_dead(
	unsigned port,
	const struct server *fake)
{
	struct rf_call call;
	struct rf_file *file;
	struct rf_file *other;
	struct rf_info info;
	struct timespec pause;
	void *server;
	unsigned before;
	uint8_t byte;
	int error;

	row_begin("dead");
	server = connect_share(port, "files");
	file = open_new(server, "dead-file");
	byte = 1;
	rf_smb_backend.stop(server);
	pause.tv_sec = 0;
	pause.tv_nsec = 300000000;
	(void)nanosleep(&pause, NULL);
	before = 0;
	if (fake != NULL)
		before = log_count(fake, "request 1 ");
	call_new(&call);
	error = rf_smb_backend.write(server, &call, file, 0, &byte, 1);
	check_dead(error, &call, "write");
	call_new(&call);
	check_dead(rf_smb_backend.resize(server, &call, file, 0), &call, "resize");
	call_new(&call);
	check_dead(rf_smb_backend.flush(server, &call, file), &call, "flush");
	memset(&info, 0, sizeof(info));
	call_new(&call);
	check_dead(rf_smb_backend.set(server, &call, "dead-file", 0, &info), &call, "set nothing");
	call_new(&call);
	check_dead(rf_smb_backend.set(server, &call, "dead-file", RF_SET_MODIFIED, &info), &call, "set");
	call_new(&call);
	check_dead(rf_smb_backend.make_folder(server, &call, "dead-folder", 0755), &call, "make a folder");
	error = open_as(server, &call, "dead-file", RF_OPEN_READ, &other);
	check_dead(error, &call, "open to read");
	error = open_as(server, &call, "dead-new", RF_OPEN_WRITE | RF_OPEN_NEW, &other);
	check_dead(error, &call, "make a file");
	call_new(&call);
	error = rf_smb_backend.look(server, &call, "dead-file", 0, &info);
	check_dead(error, &call, "look");
	call_new(&call);
	check_dead(rf_smb_backend.look_file(server, &call, file, &info), &call, "look at an open file");
	call_new(&call);
	check_dead(rf_smb_backend.set_file(server, &call, file, RF_SET_MODIFIED, &info), &call, "set an open file");
	call_new(&call);
	error = rf_smb_backend.close_file(server, &call, file, &info);
	check_dead(error, &call, "close a written file");
	check(info.kind == RF_KIND_NONE, "and its facts are not told");
	(void)nanosleep(&pause, NULL);
	if (fake != NULL)
		check(log_count(fake, "request 1 ") == before, "nothing was sent");
	rf_smb_backend.close(server);
	row_end();
}

/* A server with no room. */
static void
row_full_samba(
	unsigned port)
{
	struct rf_call call;
	struct rf_file *file;
	struct rf_info before;
	struct rf_info after;
	uint8_t *bytes;
	void *server;
	int error;

	row_begin("full");
	if (small_share == 0) {
		printf("remote-smb-write: samba full: skipped (no small share)\n");
		return;
	}
	server = connect_share(port, "small");
	bytes = pattern(8U * MIB, 71);
	file = open_new(server, "too-big");
	if (file != NULL) {
		error = write_at(server, &call, file, 0, bytes, 8U * MIB);
		check(error == ENOSPC && call.unsure == 0, "the disk is full");
		check(resize_to(server, &call, file, 0) == 0, "emptied");
		call_new(&call);
		check(rf_smb_backend.flush(server, &call, file) == 0, "flushed");
		check(close_file(server, file, NULL) == 0, "closed");
	}

	/* A size the disk has no room for changes neither the size nor the time. */
	file = open_new(server, "grow");
	if (file != NULL) {
		check(write_at(server, &call, file, 0, bytes, 1000) == 0, "written");
		call_new(&call);
		check(rf_smb_backend.flush(server, &call, file) == 0, "flushed");
		check(look_name(server, "grow", &before) == 0, "looked");
		error = resize_to(server, &call, file, 16U * MIB);
		check(error == ENOSPC, "no room to grow");
		if (error != ENOSPC)
			printf("  grow: %d (%s) %s\n", error, strerror(error), call.detail);
		check(look_name(server, "grow", &after) == 0, "looked");
		check(before.size == after.size && same_time(&before.modified, &after.modified), "neither size nor time changed");
		check(close_file(server, file, NULL) == 0, "closed");
	}
	rf_smb_backend.close(server);
	free(bytes);
	row_end();
}

/* One server started with the arguments and connected. */
static void *
fake_connect(
	struct server *fake,
	const char *const *arguments)
{
	server_start(fake, arguments);
	return connect_share((unsigned)fake->port, "files");
}

static void
fake_end(
	struct server *fake,
	void *server)
{
	rf_smb_backend.close(server);
	server_stop(fake);
}

/* A WRITE the server takes only half of is followed by the rest. */
static void
row_rest(void)
{
	static const char *const first[] = { "--signing", "hmac", "--max-io", "65536", "--fault", "short-write:1", NULL };
	static const char *const third[] = { "--signing", "hmac", "--max-io", "65536", "--fault", "short-write:3", NULL };
	static const char *const *const starts[] = { first, third };
	struct server fake;
	struct rf_call call;
	struct rf_file *file;
	uint8_t *bytes;
	void *server;
	unsigned index;

	row_begin("rest");
	bytes = pattern(4U * MIB, 81);
	for (index = 0; index < 2; index++) {
		server = fake_connect(&fake, starts[index]);
		file = open_new(server, index == 0 ? "rest-1" : "rest-3");
		if (file != NULL) {
			check(write_at(server, &call, file, 0, bytes, 4U * MIB) == 0, "written whole");
			check(close_file(server, file, NULL) == 0, "closed");
		}
		check(disk_is(index == 0 ? "rest-1" : "rest-3", bytes, 4U * MIB) != 0, "the disk holds the bytes");
		check(log_count(&fake, "request 1 WRITE") == 65, "one more WRITE for the rest");
		fake_end(&fake, server);
	}
	free(bytes);
	row_end();
}

/*
 * A WRITE the server takes only in part, with no memory for one of the
 * requests of the write, each of them in turn: a write that answers 0 has
 * every byte on the disk, and any other says why.  The longer range still has
 * pieces to send when the rest is asked for.
 */
static void
row_rest_memory(void)
{
	static const char *const arguments[] = { "--signing", "hmac", "--max-io", "65536", "--fault", "short-write:1", NULL };
	static const size_t sizes[] = { MIB, MIB + 4U * 65536U };
	struct server fake;
	struct rf_call call;
	struct rf_file *file;
	uint8_t *bytes;
	void *server;
	char name[32];
	unsigned which;
	unsigned at;
	unsigned reached;
	int error;

	row_begin("rest-memory");
	bytes = pattern(MIB + 4U * 65536U, 83);
	for (which = 0; which < 2; which++) {
		reached = 1;
		for (at = 1; reached != 0 && at < 64U; at++) {
			(void)snprintf(name, sizeof(name), "rest-memory-%u-%u", which, at);
			server = fake_connect(&fake, arguments);
			file = open_new(server, name);
			if (file != NULL) {
				atomic_store(&ask_failed, 0U);
				atomic_store(&ask_fail_at, at);
				error = write_at(server, &call, file, 0, bytes, sizes[which]);
				atomic_store(&ask_fail_at, 0U);
				reached = atomic_load(&ask_failed);
				if (error == 0) {
					check(disk_is(name, bytes, sizes[which]) != 0, "0 with every byte on the disk");
					if (disk_is(name, bytes, sizes[which]) == 0)
						printf("  %s: request %u failed, the write said 0\n", name, at);
				} else {
					check(error == ENOMEM && reached != 0, "no memory is told");
				}
				check(close_file(server, file, NULL) == 0, "closed");
			}
			fake_end(&fake, server);
		}

		/* The requests of the pieces and of the rest were all tried. */
		check(at > 18U, "the request of the rest was reached");
	}
	free(bytes);
	row_end();
}

/* The disk is full after a part was written; what follows still works. */
static void
row_full_fake(void)
{
	static const char *const arguments[] = { "--fault", "partial-write", NULL };
	struct server fake;
	struct rf_call call;
	struct rf_file *file;
	uint8_t *bytes;
	void *server;
	int error;

	row_begin("full");
	bytes = pattern(MIB, 91);
	server = fake_connect(&fake, arguments);
	file = open_new(server, "full-file");
	if (file != NULL) {
		error = write_at(server, &call, file, 0, bytes, MIB);
		check(error == ENOSPC && call.unsure == 0, "the disk is full");
		check(resize_to(server, &call, file, 0) == 0, "emptied");
		call_new(&call);
		check(rf_smb_backend.flush(server, &call, file) == 0, "flushed");
		check(close_file(server, file, NULL) == 0, "closed");
		check(disk_is("full-file", bytes, 0) != 0, "empty");
	}
	fake_end(&fake, server);
	free(bytes);
	row_end();
}

/* One interrupted change: the errno, and that the call says it may have happened. */
static void
unsure_case(
	const char *fault,
	int step)
{
	const char *arguments[3];
	struct server fake;
	struct rf_call call;
	struct rf_file *file;
	struct rf_info info;
	void *server;
	uint8_t bytes[100];
	char file_name[64];
	char made_name[64];
	static unsigned cases;
	int error;

	/* Each case has names of its own: the share is one for every server. */
	cases++;
	(void)snprintf(file_name, sizeof(file_name), "unsure-file-%u", cases);
	(void)snprintf(made_name, sizeof(made_name), "unsure-made-%u", cases);
	(void)snprintf(context, sizeof(context), "fake unsure %s", fault);
	arguments[0] = "--fault";
	arguments[1] = fault;
	arguments[2] = NULL;
	memset(bytes, 3, sizeof(bytes));
	server = fake_connect(&fake, arguments);
	file = NULL;
	if (step != 0) {
		file = open_new(server, file_name);
		if (file == NULL) {
			fake_end(&fake, server);
			return;
		}
	}

	error = 0;
	if (step == 0)
		error = open_as(server, &call, made_name, RF_OPEN_WRITE | RF_OPEN_NEW, &file);
	if (step == 1)
		error = write_at(server, &call, file, 0, bytes, sizeof(bytes));
	if (step == 2)
		error = resize_to(server, &call, file, 1000);
	if (step == 3) {
		check(write_at(server, &call, file, 0, bytes, sizeof(bytes)) == 0, "written");
		call_new(&call);
		error = rf_smb_backend.close_file(server, &call, file, &info);
		file = NULL;
		check(info.kind == RF_KIND_NONE, "the facts are not told");
	}
	check(error == ENOTCONN && call.unsure == 1, "ENOTCONN and unsure");
	if (error != ENOTCONN || call.unsure != 1)
		printf("  %s: %d (%s) unsure %d\n", fault, error, strerror(error), call.unsure);
	if (step == 0)
		file = NULL;
	if (file != NULL)
		(void)close_file(server, file, NULL);
	fake_end(&fake, server);
}

/* Gives a call up after a while. */
static void *
give_up_job(
	void *argument)
{
	atomic_int *given_up;
	struct timespec pause;

	given_up = argument;
	pause.tv_sec = 0;
	pause.tv_nsec = 200000000;
	(void)nanosleep(&pause, NULL);
	atomic_store(given_up, 1);
	return NULL;
}

static int64_t
milliseconds(void)
{
	struct timespec now;

	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/* A WRITE the server never answers: given up, or past its time. */
static void
unsure_stalled(
	int given)
{
	static const char *const arguments[] = { "--fault", "stall@WRITE", NULL };
	struct server fake;
	struct rf_call call;
	struct rf_file *file;
	struct rf_info info;
	atomic_int given_up;
	pthread_t thread;
	uint8_t bytes[100];
	void *server;
	int64_t began;
	char name[64];
	int error;

	(void)snprintf(name, sizeof(name), "stall-file-%d", given);
	(void)snprintf(context, sizeof(context), "fake unsure stall %d", given);
	memset(bytes, 4, sizeof(bytes));
	server = fake_connect(&fake, arguments);
	file = open_new(server, name);
	if (file == NULL) {
		fake_end(&fake, server);
		return;
	}
	atomic_init(&given_up, 0);
	began = milliseconds();
	if (given != 0) {
		rf_call_begin(&call, &given_up, 60000, 0);
		(void)pthread_create(&thread, NULL, give_up_job, &given_up);
	} else {
		rf_call_begin(&call, NULL, 1000, 0);
	}
	error = rf_smb_backend.write(server, &call, file, 0, bytes, sizeof(bytes));
	if (given != 0) {
		(void)pthread_join(thread, NULL);
		check(error == ECANCELED && call.unsure == 1, "given up");
		check(milliseconds() - began < 200 + 500, "within half a second of it");
	} else {
		check(error == ETIMEDOUT && call.unsure == 1, "timed out");
	}
	if ((given != 0 && error != ECANCELED) || (given == 0 && error != ETIMEDOUT))
		printf("  stall: %d (%s) unsure %d\n", error, strerror(error), call.unsure);
	call_new(&call);
	check(rf_smb_backend.look(server, &call, name, 0, &info) == 0, "the connection still works");
	(void)close_file(server, file, NULL);
	fake_end(&fake, server);
}

static void
row_unsure(void)
{
	row_begin("unsure");
	unsure_case("cut-before@CREATE", 0);
	unsure_case("cut-after@CREATE", 0);
	unsure_case("cut-before@WRITE", 1);
	unsure_case("cut-after@WRITE", 1);
	unsure_case("cut-before@SET_INFO", 2);
	unsure_case("cut-after@SET_INFO", 2);
	unsure_case("cut-before@CLOSE", 3);
	unsure_case("cut-after@CLOSE", 3);
	unsure_stalled(1);
	unsure_stalled(0);
	(void)snprintf(context, sizeof(context), "fake unsure");
	row_end();
}

/* A name the server once says is not there is asked for once more, except when it is made. */
static void
row_lost(void)
{
	static const char *const arguments[] = { "--fault", "lost-name:1", NULL };
	struct server fake;
	struct rf_call call;
	struct rf_file *file;
	struct rf_info info;
	void *server;
	unsigned before;

	row_begin("lost");
	make_disk_file("lost", (const uint8_t *)"abc", 3, 0644);
	server = fake_connect(&fake, arguments);
	check(open_as(server, &call, "lost", RF_OPEN_WRITE, &file) == 0, "opened on the second try");
	if (file != NULL)
		check(close_file(server, file, NULL) == 0, "closed");
	check(log_has(&fake, "fault 1 lost-name"), "the fault happened");
	fake_end(&fake, server);

	server = fake_connect(&fake, arguments);
	call_new(&call);
	check(rf_smb_backend.look(server, &call, "lost", 0, &info) == 0 && info.size == 3, "looked on the second try");
	check(log_has(&fake, "fault 1 lost-name"), "the fault happened");
	before = log_count(&fake, "request 1 CREATE");
	check(open_as(server, &call, "no-such-folder/new", RF_OPEN_WRITE | RF_OPEN_NEW, &file) == ENOENT, "no parent");
	check(log_count(&fake, "request 1 CREATE") == before + 1U, "making asks once");
	fake_end(&fake, server);
	row_end();
}

/* The rows of one server under one of its configurations. */
static void
fake_configuration(
	const char *name,
	const char *const *arguments,
	int big)
{
	struct server fake;
	void *server;

	(void)snprintf(context, sizeof(context), "%s", name);
	printf("-- %s\n", name);
	server = fake_connect(&fake, arguments);
	row_write(server, big);
	fake_end(&fake, server);
}

/* Removes a name with a call of its own. */
static int
remove_at(
	void *server,
	struct rf_call *call,
	const char *path,
	int folder)
{
	call_new(call);
	if (folder != 0)
		return rf_smb_backend.remove_folder(server, call, path);
	return rf_smb_backend.remove_file(server, call, path);
}

static int
rename_at(
	void *server,
	struct rf_call *call,
	const char *from,
	const char *to,
	unsigned flags)
{
	call_new(call);
	return rf_smb_backend.rename(server, call, from, to, flags);
}

/* Checks the errno and that nothing is said to be unsure. */
static void
check_answer(
	int error,
	const struct rf_call *call,
	int want,
	const char *what)
{
	check(error == want && call->unsure == 0, what);
	if (error != want || call->unsure != 0)
		printf("  %s: %d (%s) %s unsure %d\n", what, error, strerror(error), call->detail, call->unsure);
}

static int
disk_missing(
	const char *name)
{
	char full[PATH_SIZE];
	struct stat status;

	path_in(full, name);
	return lstat(full, &status) != 0 && errno == ENOENT;
}

static int
disk_kind(
	const char *name,
	mode_t kind)
{
	char full[PATH_SIZE];
	struct stat status;

	path_in(full, name);
	return lstat(full, &status) == 0 && (status.st_mode & S_IFMT) == kind;
}

static void
make_text(
	const char *name,
	const char *text)
{
	make_disk_file(name, (const uint8_t *)text, strlen(text), 0644);
}

static int
is_text(
	const char *name,
	const char *text)
{
	return disk_is(name, (const uint8_t *)text, strlen(text));
}

static void
make_disk_link(
	const char *target,
	const char *name)
{
	char full[PATH_SIZE];

	path_in(full, name);
	(void)unlink(full);
	if (symlink(target, full) != 0) {
		printf("FAIL: cannot make %s\n", full);
		exit(2);
	}
}

/* The names of one folder, as a list of the backend gives them. */
struct names {
	char name[8][256];
	enum rf_kind kind[8];
	unsigned count;
};

static int
collect_name(
	void *context_of,
	const char *name,
	const struct rf_info *info)
{
	struct names *names;

	names = context_of;
	if (names->count < 8) {
		(void)snprintf(names->name[names->count], sizeof(names->name[0]), "%s", name);
		names->kind[names->count] = info->kind;
		names->count++;
	}
	return 0;
}

/* Lists a folder; whether name is in it. */
static int
listed(
	void *server,
	const char *folder,
	const char *name)
{
	struct names names;
	struct rf_call call;
	unsigned index;

	memset(&names, 0, sizeof(names));
	call_new(&call);
	if (rf_smb_backend.list(server, &call, folder, collect_name, &names) != 0)
		return 0;
	for (index = 0; index < names.count; index++) {
		if (strcmp(names.name[index], name) == 0)
			return 1;
	}
	return 0;
}

/* Empties a folder the way "rm -r" does: by the kinds of the list, then the folder. */
static void
remove_tree(
	void *server,
	const char *path,
	unsigned depth)
{
	struct names names;
	struct rf_call call;
	char below[PATH_SIZE];
	unsigned index;

	memset(&names, 0, sizeof(names));
	call_new(&call);
	if (depth > 4 || rf_smb_backend.list(server, &call, path, collect_name, &names) != 0)
		return;
	for (index = 0; index < names.count; index++) {
		(void)snprintf(below, sizeof(below), "%s/%s", path, names.name[index]);
		if (names.kind[index] == RF_KIND_FOLDER) {
			remove_tree(server, below, depth + 1U);
			(void)remove_at(server, &call, below, 1);
		} else {
			(void)remove_at(server, &call, below, 0);
		}
	}
}

/* The facts and the times of an open file, asked through its handle. */
static int
look_handle(
	void *server,
	struct rf_file *file,
	struct rf_info *info)
{
	struct rf_call call;

	call_new(&call);
	return rf_smb_backend.look_file(server, &call, file, info);
}

static int
set_handle(
	void *server,
	struct rf_file *file,
	unsigned which,
	const struct rf_info *info)
{
	struct rf_call call;

	call_new(&call);
	return rf_smb_backend.set_file(server, &call, file, which, info);
}

/* Whether the handle and the name tell the same file of the same version. */
static void
check_handle_name(
	void *server,
	struct rf_file *file,
	const char *path)
{
	struct rf_info handled;
	struct rf_info named;

	check(look_handle(server, file, &handled) == 0, "looked at the handle");
	check(look_name(server, path, &named) == 0, "looked at the name");
	check(handled.kind == RF_KIND_FILE && handled.size == named.size, "the size of the handle");
	check(same_time(&handled.modified, &named.modified), "the modification time of the handle");
	check(same_time(&handled.changed, &named.changed), "the change time of the handle");
	check((handled.known & named.known & RF_INFO_ID) != 0 && handled.id == named.id, "the same file");
}

/* An open file tells its facts through its handle, also once its name is gone. */
static void
row_look_file(
	void *server)
{
	struct rf_call call;
	struct rf_file *file;
	struct rf_info handled;
	struct rf_info gone;
	int error;

	row_begin("look-file");
	make_text("lf", "one");
	check(open_as(server, &call, "lf", RF_OPEN_READ | RF_OPEN_WRITE, &file) == 0, "opened");
	if (file != NULL) {
		check(write_at(server, &call, file, 3, (const uint8_t *)"two", 3) == 0, "written");
		call_new(&call);
		check(rf_smb_backend.flush(server, &call, file) == 0, "flushed");
		check_handle_name(server, file, "lf");
		check(look_handle(server, file, &handled) == 0 && handled.size == 6, "the written size");
		check(remove_at(server, &call, "lf", 0) == 0, "removed while open");
		error = look_handle(server, file, &gone);
		check(error == 0, "told when the name is gone");
		check(error == 0 && gone.size == 6 && gone.id == handled.id, "still the same file");
		check(close_file(server, file, NULL) == 0, "closed");
		check(disk_missing("lf") != 0, "the name is gone");
	}

	make_text("lf-read", "read");
	check(open_as(server, &call, "lf-read", RF_OPEN_READ, &file) == 0, "opened to read");
	if (file != NULL) {
		check_handle_name(server, file, "lf-read");
		check(close_file(server, file, NULL) == 0, "closed");
	}
	row_end();
}

/* A time set through the handle is the one the close and the name tell, at once and later. */
static void
row_set_file(
	void *server,
	const struct server *fake)
{
	struct rf_call call;
	struct rf_file *file;
	struct rf_info info;
	struct rf_info told;
	struct rf_info looked;
	struct stat target;
	struct stat link_before;
	struct stat link_after;
	struct timespec pause;
	char full[PATH_SIZE];
	unsigned requests;

	row_begin("set-file");
	make_text("sf", "abc");
	check(open_as(server, &call, "sf", RF_OPEN_WRITE, &file) == 0, "opened");
	if (file != NULL) {
		check(write_at(server, &call, file, 3, (const uint8_t *)"x", 1) == 0, "written");

		/* Nothing to set, a mode and a time no server can say send nothing. */
		requests = 0;
		if (fake != NULL)
			requests = log_count(fake, "request 1 SET_INFO");
		memset(&info, 0, sizeof(info));
		info.modified.tv_sec = 1000000000;
		info.modified.tv_nsec = 123456700;
		check(set_handle(server, file, 0, &info) == 0, "nothing to set");
		check(set_handle(server, file, RF_SET_MODE | RF_SET_MODIFIED, &info) == EOPNOTSUPP, "a mode");
		info.modified.tv_sec = 253402300800LL;
		check(set_handle(server, file, RF_SET_MODIFIED, &info) == EINVAL, "a time after the server's last");
		if (fake != NULL)
			check(log_count(fake, "request 1 SET_INFO") == requests, "and nothing is sent");

		info.modified.tv_sec = 1000000000;
		check(set_handle(server, file, RF_SET_MODIFIED, &info) == 0, "set through the handle");
		memset(&told, 0, sizeof(told));
		check(close_file(server, file, &told) == 0, "closed");
		check(same_time(&told.modified, &info.modified), "the time the close told");
		check_told(server, "sf", &told);
		pause.tv_sec = 3;
		pause.tv_nsec = 0;
		(void)nanosleep(&pause, NULL);
		check_told(server, "sf", &told);
	}

	/* Through a link followed by the open, the file takes the time and the link keeps its own. */
	if (fake == NULL) {
		make_text("sf-target", "t");
		make_disk_link("sf-target", "sf-link");
		path_in(full, "sf-link");
		(void)lstat(full, &link_before);
		check(open_as(server, &call, "sf-link", RF_OPEN_WRITE, &file) == 0, "opened through a link");
		if (file != NULL) {
			info.modified.tv_sec = 1400000000;
			info.modified.tv_nsec = 0;
			check(set_handle(server, file, RF_SET_MODIFIED, &info) == 0, "set through a followed link");
			check(close_file(server, file, NULL) == 0, "closed");
		}
		(void)lstat(full, &link_after);
		check(link_after.st_mtim.tv_sec == link_before.st_mtim.tv_sec && link_after.st_mtim.tv_nsec == link_before.st_mtim.tv_nsec, "the link keeps its time");
		path_in(full, "sf-target");
		check(stat(full, &target) == 0 && target.st_mtim.tv_sec == 1400000000, "the target took it");
		check(look_name(server, "sf-target", &looked) == 0 && looked.modified.tv_sec == 1400000000, "and tells it");
	}
	row_end();
}

/* A share that gives no right to write says it is read only, and another does not. */
static void
row_read_only_share(
	unsigned port)
{
	struct rf_abilities abilities;
	struct rf_call call;
	struct rf_file *file;
	void *server;
	int error;

	row_begin("read-only-share");
	make_text("read-only-kept", "r");
	server = connect_share(port, "ro");
	rf_smb_backend.abilities(server, &abilities);
	check(abilities.read_only == 1, "the read only share");
	error = open_as(server, &call, "read-only-kept", RF_OPEN_WRITE, &file);
	check(error == EACCES && file == NULL, "nothing opens to write");
	check_answer(remove_at(server, &call, "read-only-kept", 0), &call, EACCES, "nothing goes");
	rf_smb_backend.close(server);
	server = connect_share(port, "files");
	rf_smb_backend.abilities(server, &abilities);
	check(abilities.read_only == 0, "a share that may be written");
	rf_smb_backend.close(server);
	check(is_text("read-only-kept", "r") != 0, "the file stays");
	row_end();
}

/* Files and folders go, and only the ones asked for. */
static void
row_remove(
	void *server)
{
	struct rf_call call;

	row_begin("remove");
	make_disk_folder("rm", 0755);
	make_text("rm/file", "f");
	make_disk_folder("rm/empty", 0755);
	make_disk_folder("rm/full", 0755);
	make_text("rm/full/inside", "in");
	make_text("rm/keep", "k");
	check_answer(remove_at(server, &call, "rm/file", 0), &call, 0, "a file");
	check(disk_missing("rm/file") != 0, "the file is gone");
	check_answer(remove_at(server, &call, "rm/empty", 1), &call, 0, "an empty folder");
	check(disk_missing("rm/empty") != 0, "the folder is gone");
	check_answer(remove_at(server, &call, "rm/full", 1), &call, ENOTEMPTY, "a folder with a file");
	check_answer(remove_at(server, &call, "rm/none", 0), &call, ENOENT, "a missing file");
	check_answer(remove_at(server, &call, "rm/none", 1), &call, ENOENT, "a missing folder");
	check_answer(remove_at(server, &call, "rm/full", 0), &call, EISDIR, "a folder as a file");
	check_answer(remove_at(server, &call, "rm/keep", 1), &call, ENOTDIR, "a file as a folder");
	check_answer(remove_at(server, &call, "", 0), &call, EINVAL, "the top as a file");
	check_answer(remove_at(server, &call, "", 1), &call, EINVAL, "the top as a folder");
	check(is_text("rm/full/inside", "in") != 0 && is_text("rm/keep", "k") != 0, "nothing else went");
	row_end();
}

/* A read-only file is not removed. */
static void
row_remove_attribute(
	void *server)
{
	struct rf_call call;

	row_begin("remove-attribute");
	make_disk_file("read-only-file", (const uint8_t *)"r", 1, 0444);
	check_answer(remove_at(server, &call, "read-only-file", 0), &call, EACCES, "a read-only file");
	check(is_text("read-only-file", "r") != 0, "it stays");
	row_end();
}

/* A link is removed itself, and what it leads to stays. */
static void
row_remove_link(
	void *server)
{
	struct rf_call call;

	row_begin("remove-link");
	make_disk_folder("rl", 0755);
	make_text("rl/target", "t");
	make_disk_folder("rl/dir", 0755);
	make_text("rl/dir/inside", "i");
	make_disk_link("target", "rl/link");
	make_disk_link("nowhere", "rl/broken");
	make_disk_link("dir", "rl/dirlink");
	check_answer(remove_at(server, &call, "rl/link", 0), &call, 0, "a link to a file");
	check(disk_missing("rl/link") != 0 && is_text("rl/target", "t") != 0, "only the link went");
	check_answer(remove_at(server, &call, "rl/broken", 0), &call, 0, "a link that leads nowhere");
	check(disk_missing("rl/broken") != 0, "that link went");
	check_answer(remove_at(server, &call, "rl/dirlink", 1), &call, ENOTDIR, "a link to a folder");
	check(disk_kind("rl/dirlink", S_IFLNK) != 0 && is_text("rl/dir/inside", "i") != 0, "the link and its folder stay");
	check_answer(remove_at(server, &call, "rl/dirlink", 0), &call, 0, "a link to a folder removed as a file");
	check(disk_missing("rl/dirlink") != 0 && is_text("rl/dir/inside", "i") != 0, "only the link went, what it leads to stays");
	row_end();
}

/*
 * Nothing is removed through a link: not by name, and not by emptying the tree
 * the way "rm -r" does, which goes into what the list calls a folder.
 */
static void
row_remove_through(
	void *server,
	unsigned port,
	const char *inside)
{
	struct rf_call call;
	char path[PATH_SIZE];
	void *below;

	row_begin("remove-through");
	(void)snprintf(path, sizeof(path), "%s/file", inside);
	make_text(path, "x");
	(void)snprintf(path, sizeof(path), "%s/sub", inside);
	make_disk_folder(path, 0755);
	(void)snprintf(path, sizeof(path), "%s/sub/deep", inside);
	make_text(path, "d");
	make_text("rt-top/own", "o");

	check_answer(remove_at(server, &call, "rt-top/ld/file", 0), &call, EACCES, "a file behind a link");
	check(strstr(call.detail, "link") != NULL, "the words name the link");
	check_answer(remove_at(server, &call, "rt-top/ld/sub", 1), &call, EACCES, "a folder behind a link");
	check_answer(remove_at(server, &call, "rt-top/ld/sub/deep", 0), &call, EACCES, "a file deeper behind a link");
	remove_tree(server, "rt-top", 0);
	check_answer(remove_at(server, &call, "rt-top", 1), &call, ENOTEMPTY, "the folder with the link");
	(void)snprintf(path, sizeof(path), "%s/file", inside);
	check(is_text(path, "x") != 0, "the file behind stays");
	(void)snprintf(path, sizeof(path), "%s/sub/deep", inside);
	check(is_text(path, "d") != 0, "the deeper file stays");
	check(disk_missing("rt-top/own") != 0, "the folder's own file went");

	/* The folder of the registration may itself be a link. */
	if (port != 0) {
		make_disk_link("rt-target", "rt-registered");
		make_text("rt-target/mine", "m");
		below = connect_folder(port, "rt-registered");
		check_answer(remove_at(below, &call, "mine", 0), &call, 0, "in a registered link");
		check(disk_missing("rt-target/mine") != 0, "removed in the registered folder");
		rf_smb_backend.close(below);
	}
	row_end();
}

/* A file another holds is marked and goes when the other lets go. */
static void
row_remove_open(
	void *server,
	unsigned port)
{
	struct rf_call call;
	struct rf_info info;
	struct peer peer;

	row_begin("remove-open");
	make_text("held-removed", "h");
	start_peer(&peer, port);
	check(peer_says(&peer, "hold held-removed 1 7 0") != 0, "another holds it");
	check_answer(remove_at(server, &call, "held-removed", 0), &call, 0, "removed while held");
	check(listed(server, "", "held-removed") != 0, "the name is still listed");
	check(look_name(server, "held-removed", &info) == EBUSY, "a look says busy");
	check(peer_says(&peer, "close") != 0, "the other lets go");
	stop_peer(&peer);
	check(disk_missing("held-removed") != 0, "it went then");
	check(look_name(server, "held-removed", &info) == ENOENT, "a look says it is gone");
	row_end();
}

/* A removal the server takes and then cannot do leaves the name, and a look shows it. */
static void
row_remove_kept(
	void *server,
	unsigned port,
	int permissions)
{
	struct rf_call call;
	struct rf_info info;
	struct peer peer;

	row_begin("remove-kept");
	make_disk_folder("kept", 0755);
	make_text("kept/held", "k");
	if (permissions != 0) {
		start_peer(&peer, port);
		check(peer_says(&peer, "hold kept\\held 1 7 0") != 0, "another holds it");
		check_answer(remove_at(server, &call, "kept/held", 0), &call, 0, "removed while held");
		make_disk_folder("kept", 0555);
		/* The other's close may be told the removal failed. */
		(void)peer_says(&peer, "close");
		stop_peer(&peer);
		make_disk_folder("kept", 0755);
	} else {
		check_answer(remove_at(server, &call, "kept/held", 0), &call, 0, "the server takes it");
	}
	check(is_text("kept/held", "k") != 0, "the file is still there");
	check(look_name(server, "kept/held", &info) == 0 && listed(server, "kept", "held") != 0, "a look and a list show it");
	row_end();
}

static void
row_remove_busy(
	void *server,
	unsigned port)
{
	struct rf_call call;
	struct peer peer;

	row_begin("remove-busy");
	make_text("busy-file", "b");
	start_peer(&peer, port);
	check(peer_says(&peer, "hold busy-file 1 3 0") != 0, "another holds it without sharing removal");
	check_answer(remove_at(server, &call, "busy-file", 0), &call, EBUSY, "a busy file");
	(void)peer_says(&peer, "close");
	stop_peer(&peer);
	check(is_text("busy-file", "b") != 0, "it stays");
	row_end();
}

/* Renames that replace nothing: a taken name is refused and both stay. */
static void
row_rename(
	void *server,
	const struct server *fake)
{
	struct rf_call call;
	unsigned sent;

	row_begin("rename");
	make_disk_folder("mv", 0755);
	make_text("mv/a", "aaa");
	make_text("mv/b", "bbb");
	make_disk_folder("mv/d", 0755);
	check_answer(rename_at(server, &call, "mv/a", "mv/c", 0), &call, 0, "to a new name");
	check(disk_missing("mv/a") != 0 && is_text("mv/c", "aaa") != 0, "moved");
	check_answer(rename_at(server, &call, "mv/c", "mv/b", 0), &call, EEXIST, "to a taken name");
	check(is_text("mv/c", "aaa") != 0 && is_text("mv/b", "bbb") != 0, "both stay");
	check_answer(rename_at(server, &call, "mv/c", "mv/C", 0), &call, 0, "a change of case");
	check(listed(server, "mv", "C") != 0 && is_text("mv/C", "aaa") != 0, "listed under the new case");
	check_answer(rename_at(server, &call, "mv/none", "mv/x", 0), &call, ENOENT, "a missing source");
	check_answer(rename_at(server, &call, "mv/b", "mv/nowhere/x", 0), &call, ENOENT, "a missing parent");
	sent = 0;
	if (fake != NULL)
		sent = log_count(fake, "request 1 SET_INFO");
	check_answer(rename_at(server, &call, "mv/d", "mv/d/in", 0), &call, EINVAL, "into itself");
	check_answer(rename_at(server, &call, "", "mv/x", 0), &call, EINVAL, "the top");
	check_answer(rename_at(server, &call, "mv/b", "", RF_RENAME_REPLACE), &call, EINVAL, "onto the top");
	if (fake != NULL)
		check(log_count(fake, "request 1 SET_INFO") == sent, "nothing was sent for them");
	check(is_text("mv/b", "bbb") != 0 && disk_kind("mv/d", S_IFDIR) != 0, "unchanged");
	row_end();
}

/* A replacement moves the source over the target, or changes nothing. */
static void
row_replace(
	void *server)
{
	struct rf_call call;

	row_begin("replace");
	make_disk_folder("rp", 0755);
	make_text("rp/src", "new");
	make_text("rp/dst", "old");
	check_answer(rename_at(server, &call, "rp/src", "rp/dst", RF_RENAME_REPLACE), &call, 0, "a file over a file");
	check(disk_missing("rp/src") != 0 && is_text("rp/dst", "new") != 0, "replaced");
	make_disk_folder("rp/fs", 0755);
	make_text("rp/fs/inside", "i");
	make_disk_folder("rp/fe", 0755);
	check_answer(rename_at(server, &call, "rp/fs", "rp/fe", RF_RENAME_REPLACE), &call, 0, "a folder over an empty folder");
	check(is_text("rp/fe/inside", "i") != 0 && disk_missing("rp/fs") != 0, "the folder replaced");
	make_disk_folder("rp/fs2", 0755);
	make_disk_folder("rp/fn", 0755);
	make_text("rp/fn/kept", "k");
	check_answer(rename_at(server, &call, "rp/fs2", "rp/fn", RF_RENAME_REPLACE), &call, ENOTEMPTY, "over a folder with a file");
	check(is_text("rp/fn/kept", "k") != 0 && disk_kind("rp/fs2", S_IFDIR) != 0, "both stay");
	make_text("rp/f", "f");
	make_disk_folder("rp/fo", 0755);
	check_answer(rename_at(server, &call, "rp/f", "rp/fo", RF_RENAME_REPLACE), &call, EISDIR, "a file over a folder");
	check(is_text("rp/f", "f") != 0 && disk_kind("rp/fo", S_IFDIR) != 0, "file and folder stay");
	make_text("rp/g", "g");
	check_answer(rename_at(server, &call, "rp/fo", "rp/g", RF_RENAME_REPLACE), &call, ENOTDIR, "a folder over a file");
	check(is_text("rp/g", "g") != 0 && disk_kind("rp/fo", S_IFDIR) != 0, "folder and file stay");
	row_end();
}

/* Lets go of the other's hold after a moment. */
static void *
close_later(
	void *context_of)
{
	struct timespec pause;

	pause.tv_sec = 0;
	pause.tv_nsec = 300000000;
	(void)nanosleep(&pause, NULL);
	(void)peer_says(context_of, "close");
	return NULL;
}

/* A replacement of an open target waits, then says busy and changes nothing. */
static void
row_replace_open(
	void *server,
	unsigned port)
{
	struct rf_call call;
	struct rf_file *own;
	struct peer peer;
	pthread_t closer;
	long long began;
	long long took;
	int error;

	row_begin("replace-open");
	make_text("ro-src", "source");
	make_text("ro-dst", "target");
	start_peer(&peer, port);
	check(peer_says(&peer, "hold ro-dst 1 7 0") != 0, "another holds the target");
	began = milliseconds();
	error = rename_at(server, &call, "ro-src", "ro-dst", RF_RENAME_REPLACE);
	took = milliseconds() - began;
	check_answer(error, &call, EBUSY, "an open target");
	printf("  replace-open: busy after %lld ms\n", took);
	check(took >= 1000 && took < 2000, "after a second of trying");
	check(is_text("ro-src", "source") != 0 && is_text("ro-dst", "target") != 0, "both stay");
	(void)peer_says(&peer, "close");
	check(open_as(server, &call, "ro-dst", RF_OPEN_READ, &own) == 0, "our own open of the target");
	check_answer(rename_at(server, &call, "ro-src", "ro-dst", RF_RENAME_REPLACE), &call, EBUSY, "our own handle");
	check(is_text("ro-src", "source") != 0 && is_text("ro-dst", "target") != 0, "both still stay");
	if (own != NULL)
		check(close_file(server, own, NULL) == 0, "closed");
	check(peer_says(&peer, "hold ro-dst 1 7 0") != 0, "held again");
	(void)pthread_create(&closer, NULL, close_later, &peer);
	check_answer(rename_at(server, &call, "ro-src", "ro-dst", RF_RENAME_REPLACE), &call, 0, "once the other lets go");
	(void)pthread_join(closer, NULL);
	stop_peer(&peer);
	check(disk_missing("ro-src") != 0 && is_text("ro-dst", "source") != 0, "replaced");
	row_end();
}

/* A folder nothing may be changed in. */
static void
row_replace_denied(
	void *server)
{
	struct rf_call call;

	row_begin("replace-denied");
	make_disk_folder("rd", 0755);
	make_text("rd/src", "s");
	make_text("rd/dst", "d");
	make_disk_folder("rd", 0555);
	check_answer(rename_at(server, &call, "rd/src", "rd/dst", RF_RENAME_REPLACE), &call, EBUSY, "onto a name there");
	check_answer(rename_at(server, &call, "rd/src", "rd/none", RF_RENAME_REPLACE), &call, EACCES, "onto no name");
	make_disk_folder("rd", 0755);
	check(is_text("rd/src", "s") != 0 && is_text("rd/dst", "d") != 0 && disk_missing("rd/none") != 0, "nothing changed");
	row_end();
}

/* A target that is a link keeps the link and takes the bytes; a source that is a link moves itself. */
static void
row_replace_link(
	void *server)
{
	struct rf_call call;

	row_begin("replace-link");
	make_text("lk-file", "old");
	make_disk_link("lk-file", "lk-link");
	make_text("lk-src", "new");
	check_answer(rename_at(server, &call, "lk-src", "lk-link", RF_RENAME_REPLACE), &call, 0, "over a link");
	check(disk_kind("lk-link", S_IFLNK) != 0 && is_text("lk-file", "new") != 0 && disk_missing("lk-src") != 0,
	      "the link stays and its file is new");
	make_text("lk2-file", "t");
	make_disk_link("lk2-file", "lk2-link");
	make_text("lk2-dst", "d");
	check_answer(rename_at(server, &call, "lk2-link", "lk2-dst", RF_RENAME_REPLACE), &call, 0, "of a link");
	check(disk_kind("lk2-dst", S_IFLNK) != 0 && disk_missing("lk2-link") != 0 && is_text("lk2-file", "t") != 0,
	      "the link moved and its file stays");
	row_end();
}

/* A folder with an open file inside does not move. */
static void
row_rename_inside(
	void *server)
{
	struct rf_call call;
	struct rf_file *file;

	row_begin("rename-inside");
	make_disk_folder("ri", 0755);
	make_text("ri/in", "in");
	check(open_as(server, &call, "ri/in", RF_OPEN_READ, &file) == 0, "opened inside");
	check_answer(rename_at(server, &call, "ri", "ri2", 0), &call, EACCES, "a folder with an open file");
	check(is_text("ri/in", "in") != 0 && disk_missing("ri2") != 0, "nothing moved");
	if (file != NULL)
		check(close_file(server, file, NULL) == 0, "closed");
	row_end();
}

/* What the two threads of the race count. */
struct race {
	void *server;
	atomic_int done;
	unsigned busy;
	unsigned failed;
};

#define RACE_SIZE	65536U
#define RACE_ROUNDS	200U

/* Replaces the file RACE_ROUNDS times, each time with one letter. */
static void *
race_writer(
	void *context_of)
{
	struct race *race;
	struct rf_call call;
	struct rf_file *file;
	static uint8_t bytes[RACE_SIZE];
	unsigned round;
	int error;

	race = context_of;
	for (round = 0; round < RACE_ROUNDS; round++) {
		memset(bytes, 'a' + (int)(round % 26U), sizeof(bytes));
		error = open_as(race->server, &call, "race.new", RF_OPEN_WRITE | RF_OPEN_NEW, &file);
		if (error == 0) {
			error = write_at(race->server, &call, file, 0, bytes, sizeof(bytes));
			if (close_file(race->server, file, NULL) != 0)
				error = EIO;
		}
		if (error == 0)
			error = rename_at(race->server, &call, "race.new", "race", RF_RENAME_REPLACE);
		if (error == EBUSY) {
			race->busy++;
			(void)remove_at(race->server, &call, "race.new", 0);
		} else if (error != 0) {
			race->failed++;
			printf("  replace-race: writer %d (%s) %s\n", error, strerror(error), call.detail);
		}
	}
	atomic_store(&race->done, 1);
	return NULL;
}

/* The bytes of one read of the raced file. */
struct race_bytes {
	uint8_t bytes[RACE_SIZE];
	size_t size;
};

static int
race_sink(
	void *context_of,
	uint64_t offset,
	const void *bytes,
	size_t size)
{
	struct race_bytes *read_bytes;

	read_bytes = context_of;
	if (offset + size <= sizeof(read_bytes->bytes))
		memcpy(read_bytes->bytes + offset, bytes, size);
	read_bytes->size += size;
	return 0;
}

/* A reader of a file that is replaced over and over sees each time one whole file. */
static void
row_replace_race(
	void *server)
{
	static struct race_bytes read_bytes;
	struct race race;
	struct rf_call call;
	struct rf_file *file;
	pthread_t writer;
	uint8_t *first;
	struct timespec pause;
	uint64_t end;
	unsigned reads;
	unsigned missing;
	unsigned mixed;
	unsigned failed;
	size_t index;
	int error;

	row_begin("replace-race");
	first = malloc(RACE_SIZE);
	if (first == NULL)
		exit(2);
	memset(first, 'z', RACE_SIZE);
	make_disk_file("race", first, RACE_SIZE, 0644);
	free(first);
	memset(&race, 0, sizeof(race));
	race.server = server;
	(void)pthread_create(&writer, NULL, race_writer, &race);
	reads = 0;
	missing = 0;
	mixed = 0;
	failed = 0;
	pause.tv_sec = 0;
	pause.tv_nsec = 5000000;
	while (atomic_load(&race.done) == 0) {
		/* A reader that never lets go for a moment would leave the writer no turn. */
		(void)nanosleep(&pause, NULL);
		error = open_as(server, &call, "race", RF_OPEN_READ, &file);
		if (error == ENOENT) {
			missing++;
			continue;
		}
		if (error != 0) {
			failed++;
			printf("  replace-race: reader %d (%s) %s\n", error, strerror(error), call.detail);
			continue;
		}
		read_bytes.size = 0;
		end = UINT64_MAX;
		call_new(&call);
		error = rf_smb_backend.read(server, &call, file, 0, RACE_SIZE + 1U, race_sink, &read_bytes, &end);
		if (error != 0) {
			failed++;
		} else if (read_bytes.size != RACE_SIZE) {
			mixed++;
		} else {
			for (index = 1; index < RACE_SIZE; index++) {
				if (read_bytes.bytes[index] != read_bytes.bytes[0]) {
					mixed++;
					break;
				}
			}
		}
		reads++;
		(void)close_file(server, file, NULL);
	}
	(void)pthread_join(writer, NULL);
	printf("  replace-race: %u replacements, %u busy, %u reads, %u missing, %u mixed or short, %u failed\n",
	       RACE_ROUNDS, race.busy, reads, missing, mixed, failed + race.failed);
	check(missing == 0, "the name was never missing to the reader");
	check(mixed == 0, "no mixed or short file was read");
	check(failed == 0 && race.failed == 0, "nothing else failed");
	row_end();
}

/*
 * A removal or a replacement that was sent and whose answer never came: the
 * disk holds what was before or what is after, never neither.
 */
static void
row_unsure_names_fake(void)
{
	static const char *const faults[] = { "cut-before@SET_INFO", "cut-after@SET_INFO" };
	const char *arguments[5];
	struct server fake;
	struct rf_call call;
	void *server;
	unsigned which;
	unsigned replace;
	int before;
	int after;
	int error;

	row_begin("unsure-names");
	for (which = 0; which < 2; which++) {
		for (replace = 0; replace < 2; replace++) {
			arguments[0] = "--signing";
			arguments[1] = "hmac";
			arguments[2] = "--fault";
			arguments[3] = faults[which];
			arguments[4] = NULL;
			make_text("un-src", "source");
			make_text("un-dst", "target");
			server = fake_connect(&fake, arguments);
			if (replace != 0)
				error = rename_at(server, &call, "un-src", "un-dst", RF_RENAME_REPLACE);
			else
				error = remove_at(server, &call, "un-src", 0);
			check(error == ENOTCONN && call.unsure == 1, "sent and not answered");
			check(log_count(&fake, "request 1 SET_INFO") == 1, "asked once");
			fake_end(&fake, server);
			before = is_text("un-src", "source") != 0 && is_text("un-dst", "target") != 0;
			if (replace != 0)
				after = disk_missing("un-src") != 0 && is_text("un-dst", "source") != 0;
			else
				after = disk_missing("un-src") != 0 && is_text("un-dst", "target") != 0;
			check(before != 0 || after != 0, "before or after");
			printf("  unsure-names: %s %s: %s\n", faults[which], replace != 0 ? "replace" : "remove",
			       before != 0 ? "before" : (after != 0 ? "after" : "neither"));
		}
	}
	row_end();
}

/* The same against Samba, through the relay, which drops the connection once the request went. */
static void
row_unsure_names_samba(
	unsigned port)
{
	struct relay *relay;
	struct rf_call call;
	struct timespec pause;
	void *server;
	unsigned round;
	unsigned replace;
	unsigned befores[2];
	unsigned afters[2];
	unsigned neither;
	int before;
	int after;
	int error;

	row_begin("unsure-names");
	relay = relay_start(port);
	memset(befores, 0, sizeof(befores));
	memset(afters, 0, sizeof(afters));
	neither = 0;
	pause.tv_sec = 0;
	pause.tv_nsec = 100000000;
	for (round = 0; round < 100; round++) {
		replace = round % 2U;
		make_text("un-src", "source");
		make_text("un-dst", "target");
		server = connect_share(relay->port, "files");
		atomic_store(&relay->cut_sent, 1);
		if (replace != 0)
			error = rename_at(server, &call, "un-src", "un-dst", RF_RENAME_REPLACE);
		else
			error = remove_at(server, &call, "un-src", 0);
		atomic_store(&relay->cut_sent, 0);
		check(error == ENOTCONN && call.unsure == 1, "sent and not answered");
		rf_smb_backend.close(server);
		(void)nanosleep(&pause, NULL);
		before = is_text("un-src", "source") != 0 && is_text("un-dst", "target") != 0;
		if (replace != 0)
			after = disk_missing("un-src") != 0 && is_text("un-dst", "source") != 0;
		else
			after = disk_missing("un-src") != 0 && is_text("un-dst", "target") != 0;
		if (before != 0)
			befores[replace]++;
		else if (after != 0)
			afters[replace]++;
		else
			neither++;
	}
	relay_end(relay);
	printf("  unsure-names: remove %u before %u after, replace %u before %u after, %u neither\n",
	       befores[0], afters[0], befores[1], afters[1], neither);
	check(neither == 0, "never neither");
	row_end();
}

/* The rows of names that need a fake server of their own. */
static void
row_names_fake(void)
{
	static const char *const reparse[] = { "--signing", "hmac", "--reparse", "rt-top/ld=a000000c", NULL };
	static const char *const kept[] = { "--signing", "hmac", "--fault", "close-refused@REMOVE", NULL };
	struct server fake;
	void *server;

	make_disk_folder("rt-top", 0755);
	make_disk_folder("rt-top/ld", 0755);
	server = fake_connect(&fake, reparse);
	row_remove_through(server, 0, "rt-top/ld");
	fake_end(&fake, server);
	server = fake_connect(&fake, kept);
	row_remove_kept(server, 0, 0);
	fake_end(&fake, server);
}

static void
run_fake(void)
{
	static const char *const plain[] = { "--signing", "hmac", NULL };
	static const char *const smb21[] = { "--dialect", "210", NULL };
	static const char *const smb311[] = { "--require-signing", NULL };
	static const char *const sealed[] = { "--encrypt-share", NULL };
	static const char *const small[] = { "--signing", "hmac", "--max-io", "65536", NULL };
	static const char *const one[] = { "--signing", "hmac", "--credits", "1", NULL };
	static const char *const three[] = { "--signing", "hmac", "--credits", "3", NULL };
	const char *peered[4];
	char peer_user[PATH_SIZE];
	struct server fake;
	void *server;

	/* The peer signs in as the local account. */
	(void)snprintf(peer_user, sizeof(peer_user), "%s:%s", local_account, PASSWORD);
	peered[0] = "--user";
	peered[1] = peer_user;
	peered[2] = NULL;

	server = fake_connect(&fake, peered);
	row_new(server);
	row_write(server, 1);
	row_threads(server);
	row_resize(server);
	row_version(server, (unsigned)fake.port);
	row_time(server, &fake);
	row_look_file(server);
	row_set_file(server, &fake);
	row_folder(server, &fake);
	row_refused(server, (unsigned)fake.port);
	row_remove(server);
	row_remove_attribute(server);
	row_remove_open(server, (unsigned)fake.port);
	row_remove_busy(server, (unsigned)fake.port);
	row_rename(server, &fake);
	row_replace(server);
	row_replace_open(server, (unsigned)fake.port);
	row_rename_inside(server);
	row_replace_race(server);
	row_dead((unsigned)fake.port, &fake);
	fake_end(&fake, server);

	server_start(&fake, plain);
	row_close((unsigned)fake.port);
	server_stop(&fake);

	fake_configuration("2.1", smb21, 0);
	fake_configuration("3.1.1", smb311, 0);
	fake_configuration("encrypted share", sealed, 0);
	fake_configuration("small writes", small, 0);
	fake_configuration("one credit", one, 0);
	fake_configuration("three credits", three, 0);
	server_start(&fake, plain);
	row_contract((unsigned)fake.port);
	server_stop(&fake);
	row_rest();
	row_rest_memory();
	row_full_fake();
	row_unsure();
	row_lost();
	row_names_fake();
	row_unsure_names_fake();
}

static void
run_samba(void)
{
	void *server;

	server = connect_share(samba_port, "files");
	row_new(server);
	row_write(server, 1);
	row_threads(server);
	row_resize(server);
	row_version(server, samba_port);
	row_time(server, NULL);
	row_look_file(server);
	row_set_file(server, NULL);
	row_folder(server, NULL);
	row_refused(server, samba_port);
	row_remove(server);
	row_remove_link(server);
	make_disk_folder("rt-top", 0755);
	make_disk_folder("rt-target", 0755);
	make_disk_link("../rt-target", "rt-top/ld");
	row_remove_through(server, samba_port, "rt-target");
	row_remove_open(server, samba_port);
	row_remove_kept(server, samba_port, 1);
	row_remove_busy(server, samba_port);
	row_rename(server, NULL);
	row_replace(server);
	row_replace_open(server, samba_port);
	row_replace_denied(server);
	row_replace_link(server);
	row_rename_inside(server);
	row_replace_race(server);
	rf_smb_backend.close(server);
	row_dead(samba_port, NULL);
	row_close(samba_port);
	row_full_samba(samba_port);
	row_unsure_names_samba(samba_port);
	row_read_only_share(samba_port);
	row_contract(samba_port);
}

int
main(
	int argc,
	char **argv)
{
	static char secret[128];
	struct passwd *entry;
	FILE *file;

	/* A crash must not lose what was said, and a peer that went away must not end the run. */
	(void)setvbuf(stdout, NULL, _IOLBF, 0);
	(void)signal(SIGPIPE, SIG_IGN);
	entry = getpwuid(getuid());
	if (entry == NULL)
		return 2;
	local_account = strdup(entry->pw_name);
	account = local_account;
	if (argc == 6 && strcmp(argv[1], "fake") == 0) {
		server_script = argv[2];
		directory = argv[3];
		share_root = argv[4];
		peer_script = argv[5];
		(void)snprintf(share_option, sizeof(share_option), "files=%s", share_root);
		account = "kei";
		password_text = PASSWORD;

		/* The peer reads the password from a file of its own. */
		(void)snprintf(fake_password_path, sizeof(fake_password_path), "%s/peer-password", directory);
		file = fopen(fake_password_path, "w");
		if (file == NULL)
			return 2;
		(void)fputs(PASSWORD, file);
		(void)fclose(file);
		password_path = fake_password_path;
		run_fake();
	} else if (argc == 8 && strcmp(argv[1], "samba") == 0) {
		samba = 1;
		samba_port = (unsigned)strtoul(argv[2], NULL, 10);
		password_path = argv[3];
		directory = argv[4];
		share_root = argv[5];
		peer_script = argv[6];
		small_share = atoi(argv[7]);
		file = fopen(password_path, "r");
		if (file == NULL || fscanf(file, "%127s", secret) != 1)
			return 2;
		(void)fclose(file);
		password_text = secret;
		run_samba();
	} else {
		return 2;
	}

	printf("%lu checks, %lu failures\n", checks, failures);
	return failures == 0 ? 0 : 1;
}
