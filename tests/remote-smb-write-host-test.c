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

/* Connects to a share; a failure ends the run, since nothing can be checked. */
static void *
connect_share(
	unsigned port,
	const char *place)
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
	target.folder = "";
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
	if (way->sent == way->have)
		way->have = 0;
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
				relay_move(pair, side);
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
	row_folder(server, &fake);
	row_refused(server, (unsigned)fake.port);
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
	row_folder(server, NULL);
	row_refused(server, samba_port);
	rf_smb_backend.close(server);
	row_dead(samba_port, NULL);
	row_close(samba_port);
	row_full_samba(samba_port);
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
