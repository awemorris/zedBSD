/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The stream socket of cloudsync: files of a mount read in memory without a
 * copy, against the whole daemon over the fake kernel and the fake OneDrive
 * and Google Drive (tests/cloud-daemon-driver.c).
 *
 *   sh tests/cloud-stream-host-test.sh OUTDIR
 */

#include "userland/desktop/cloudsync/stream-wire.h"
#include "userland/desktop/libonline/control.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/mediastorage/json.h"

#include "tests/cloud-daemon-driver.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#define OP_FILES	(OL_OP_KIND_BASE + 0U)
#define ACCOUNT_ONE	ID_A "\t1\t4\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n"
#define ACCOUNT_TWO	ID_B "\t3\t4\t0\tbob@example.com\tbob\tTOK_SECRET_2\t3600\n"
#define BIG_SIZE	(5U * 1024U * 1024U + 123U)
#define SMALL_SIZE	(300U * 1024U)
#define KIB		1024U
#define MIB		(1024U * 1024U)
#define SLOW_MS		10000		/* how long a slow download keeps its answer */
#define PROMPT_MS	1000		/* a cancel is answered within this */
#define STALE_MS	8000		/* how late the rounds learn of changes */

/* A daemon, its watch, and where its stream socket is. */
struct stage {
	struct place place;
	struct child child;
	struct ol_watch *watch;
	pid_t accountd;
	char socket[300];
	char google[300];	/* the second mount, with two accounts */
};

struct ol_worker;
struct cl_run_stream;

void __real_cl_run_end(struct ol_worker *worker);	/* the daemon's, by --wrap */
void __wrap_cl_run_end(struct ol_worker *worker);
void __real_cl_run_stream_changed(struct cl_run_stream *use);
void __wrap_cl_run_stream_changed(struct cl_run_stream *use);

static unsigned char payload[BIG_SIZE];		/* what a reading brought */
static unsigned char wanted_bytes[BIG_SIZE];	/* what it should have */

static int wanted(const char *only, const char *name);
static void begin(struct stage *stage, int two);
static void finish(struct stage *stage);
static void pattern(unsigned char *bytes, size_t length, unsigned seed);
static char *base64(const unsigned char *bytes, size_t length);
static void post(unsigned port, const char *path, const char *body);
static void put_bytes(int google, const char *op, const char *id, const char *name, size_t length, unsigned seed);
static void put_big_files(void);
static void wait_entry(struct stage *stage, const char *mount, const char *name);
static void rule_slow(unsigned port, const char *path, int milliseconds);
static void rule_stale(int google);
static void rule_none(unsigned port);
static int stream_connect(const struct stage *stage);
static int send_all(int fd, const void *bytes, size_t length);
static int receive(int fd, void *bytes, size_t length, int timeout_ms);
static int send_request(int fd, uint32_t op, uint64_t offset, uint32_t length, uint32_t serial);
static int send_flagged(int fd, uint32_t op, uint64_t offset, uint32_t length, uint32_t serial, uint32_t flags);
static int send_path(int fd, const char *path, size_t length);
static int take_answer(int fd, struct cl_stream_answer *answer, unsigned char *bytes, int timeout_ms);
static int open_path(const struct stage *stage, const char *path, struct cl_stream_answer *answer);
static int open_file(const struct stage *stage, const char *mount, const char *name, struct cl_stream_answer *answer);
static int open_remote(const struct stage *stage, const char *mount, const char *name, uint64_t size);
static int how_is(const struct stage *stage, const char *mount, const char *name);
static int error_of(const struct stage *stage, const char *mount, const char *name);
static int is_closed(int fd, int timeout_ms);
static int read_range(int fd, uint64_t offset, uint32_t length, uint32_t serial, unsigned seed);
static int read_error(int fd, uint64_t offset, uint32_t length, uint32_t serial);
static int64_t answered_in(int fd, uint32_t serial, int error);
static int timed_error(int fd, uint32_t op, uint32_t flags, uint32_t serial, int64_t *took);
static int dl_at_most_two(unsigned ctrl, int64_t apart_ms);
static int64_t marks(const struct stage *stage);
static void drain(int fds[4]);
static unsigned count_files(const char *directory, int inside);
static char *files_answer(struct stage *stage, const char *section);
static void test_content(void);
static void content_of(struct stage *stage, const char *mount, const char *name, unsigned seed);
static void test_local(void);
static void test_security(void);
static void test_other_user(void);
static void test_home_link(void);
static void test_newer(void);
static void test_changed_tree(void);
static void test_changed_asked(void);
static void test_slow(void);
static void test_removal(void);
static void test_hold(void);
static void test_limits(void);
static void test_offline(void);
static void test_busy(void);
static void test_turns(void);
static void test_look(void);
static void test_race(void);

int
main(
	int argc,
	char **argv)
{
	const char *only;
	int differs;

	differs = argc == 2 ? strcmp(argv[1], "--daemon") : 1;
	if (differs == 0) {
		daemon_script();
		return cloudsync_main(1, argv);
	}
	if (argc != 8) {
		fprintf(stderr, "usage: %s ACCT_FAKE HOMES CA GRAPH_PORT GRAPH_CTRL GOOGLE_PORT GOOGLE_CTRL\n", argv[0]);
		return 2;
	}
	self_path = argv[0];
	fake_acct_path = argv[1];
	homes_path = argv[2];
	ca_path = argv[3];
	graph_port = (unsigned)atoi(argv[4]);
	graph_ctrl = (unsigned)atoi(argv[5]);
	google_port = (unsigned)atoi(argv[6]);
	google_ctrl = (unsigned)atoi(argv[7]);
	(void)signal(SIGPIPE, SIG_IGN);
	(void)setvbuf(stdout, NULL, _IOLBF, 0);

	/* One scenario alone when CLOUD_RUN_ONLY names it. */
	only = getenv("CLOUD_RUN_ONLY");
	if (wanted(only, "content"))
		test_content();
	if (wanted(only, "local"))
		test_local();
	if (wanted(only, "security"))
		test_security();
	if (wanted(only, "other-user"))
		test_other_user();
	if (wanted(only, "home-link"))
		test_home_link();
	if (wanted(only, "newer"))
		test_newer();
	if (wanted(only, "changed-tree"))
		test_changed_tree();
	if (wanted(only, "changed-asked"))
		test_changed_asked();
	if (wanted(only, "slow"))
		test_slow();
	if (wanted(only, "removal"))
		test_removal();
	if (wanted(only, "hold"))
		test_hold();
	if (wanted(only, "limits"))
		test_limits();
	if (wanted(only, "offline"))
		test_offline();
	if (wanted(only, "busy"))
		test_busy();
	if (wanted(only, "turns"))
		test_turns();
	if (wanted(only, "look"))
		test_look();
	if (wanted(only, "race"))
		test_race();

	if (failures != 0) {
		printf("%d checks failed\n", failures);
		return 1;
	}
	return 0;
}

/*
 * The daemon's end of an account (--wrap), made late when
 * CL_STREAM_TEST_END_MS says: its session is stopped already, so the readings
 * it cancels are answered before the account's end marks them.
 */
void
__wrap_cl_run_end(
	struct ol_worker *worker)
{
	const char *late;

	late = getenv("CL_STREAM_TEST_END_MS");
	if (late != NULL)
		sleep_ms(atoi(late));
	__real_cl_run_end(worker);
}

/*
 * A round the stream wakes (--wrap): counted in a file of the home, which the
 * test reads.
 */
void
__wrap_cl_run_stream_changed(
	struct cl_run_stream *use)
{
	char path[700];
	FILE *file;

	(void)snprintf(path, sizeof(path), "%s/stream-changed", getenv("HOME"));
	file = fopen(path, "a");
	if (file != NULL) {
		(void)fputc('.', file);
		(void)fclose(file);
	}
	__real_cl_run_stream_changed(use);
}

/* 1 when a scenario is to run: all of them, or the one named. */
static int
wanted(
	const char *only,
	const char *name)
{
	return only == NULL || only[0] == '\0' || strcmp(only, name) == 0;
}

/* A daemon with a OneDrive account, and with two a Google Drive, each with a large and a small file, none fetched. */
static void
begin(
	struct stage *stage,
	int two)
{
	memset(stage, 0, sizeof(*stage));
	seed_graph();
	seed_google();
	put_big_files();
	make_place(&stage->place, "OneDrive", two != 0 ? ACCOUNT_ONE ACCOUNT_TWO : ACCOUNT_ONE);
	(void)snprintf(stage->socket, sizeof(stage->socket), "%s/.local/share/keiland/cloud/%s", stage->place.home, CL_STREAM_SOCKET);
	(void)snprintf(stage->google, sizeof(stage->google), "%s/Cloud/Google Drive", stage->place.home);
	stage->accountd = start_accountd(&stage->place);
	start_daemon(&stage->child, &stage->place, NULL);
	stage->watch = open_watch(&stage->place);
	wait_mounted(&stage->child, stage->place.mount);
	wait_entry(stage, stage->place.mount, "zq-big.bin");
	wait_entry(stage, stage->place.mount, "zq-small.bin");
	if (two != 0) {
		wait_mounted(&stage->child, stage->google);
		wait_entry(stage, stage->google, "zq-big.bin");
		wait_entry(stage, stage->google, "zq-small.bin");
	}
}

/* Ends the daemon and accountd of a stage, with the services' rules cleared. */
static void
finish(
	struct stage *stage)
{
	rule_none(graph_ctrl);
	rule_none(google_ctrl);
	ol_watch_close(stage->watch);
	(void)stop_daemon(&stage->child);
	(void)kill(stage->accountd, SIGTERM);
	(void)waitpid(stage->accountd, NULL, 0);
}

/* Fills bytes that differ from place to place and from seed to seed. */
static void
pattern(
	unsigned char *bytes,
	size_t length,
	unsigned seed)
{
	size_t at;

	for (at = 0U; at < length; at++)
		bytes[at] = (unsigned char)(at * 31U + (at >> 8) + (at >> 17) + seed);
}

/* The base64 of some bytes, malloc'd. */
static char *
base64(
	const unsigned char *bytes,
	size_t length)
{
	static const char letters[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	char *text;
	char *out;
	size_t at;
	uint32_t group;

	text = malloc((length + 2U) / 3U * 4U + 1U);
	if (text == NULL)
		return NULL;
	out = text;
	for (at = 0U; at < length; at += 3U) {
		group = (uint32_t)bytes[at] << 16;
		if (at + 1U < length)
			group |= (uint32_t)bytes[at + 1U] << 8;
		if (at + 2U < length)
			group |= bytes[at + 2U];
		*out++ = letters[group >> 18];
		*out++ = letters[(group >> 12) & 63U];
		*out++ = at + 1U < length ? letters[(group >> 6) & 63U] : '=';
		*out++ = at + 2U < length ? letters[group & 63U] : '=';
	}
	*out = '\0';

	return text;
}

/* One control request to a fake service, of any size; its answer must be 200. */
static void
post(
	unsigned port,
	const char *path,
	const char *body)
{
	struct sockaddr_in address;
	char head[512];
	char answer[256];
	size_t got;
	ssize_t part;
	int fd;
	int status;

	fd = socket(AF_INET, SOCK_STREAM, 0);
	CHECK(fd >= 0);
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	address.sin_port = htons((uint16_t)port);
	status = connect(fd, (struct sockaddr *)&address, sizeof(address));
	CHECK(status == 0);
	(void)snprintf(head, sizeof(head),
		       "POST %s HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
		       path, strlen(body));
	CHECK(send_all(fd, head, strlen(head)) == 0);
	CHECK(send_all(fd, body, strlen(body)) == 0);
	got = 0U;
	for (;;) {
		part = read(fd, answer + got, sizeof(answer) - 1U - got);
		if (part <= 0 || got + (size_t)part >= sizeof(answer) - 1U)
			break;
		got += (size_t)part;
	}
	answer[got] = '\0';
	CHECK(strstr(answer, " 200 ") != NULL);
	(void)close(fd);
}

/* Puts or changes a file of patterned bytes at a service, at the top. */
static void
put_bytes(
	int google,
	const char *op,
	const char *id,
	const char *name,
	size_t length,
	unsigned seed)
{
	char *content;
	char *body;
	size_t room;

	pattern(wanted_bytes, length, seed);
	content = base64(wanted_bytes, length);
	CHECK(content != NULL);
	room = strlen(content) + 512U;
	body = malloc(room);
	CHECK(body != NULL);
	(void)snprintf(body, room, "{\"op\":\"%s\",\"id\":\"%s\",\"parent\":\"%s\",\"name\":\"%s\",\"content_b64\":\"%s\"}",
		       op, id, google != 0 ? "0AR" : "R1", name, content);
	post(google != 0 ? google_ctrl : graph_ctrl, "/change", body);
	free(body);
	free(content);
}

/* The large file and the small one, at both services. */
static void
put_big_files(void)
{
	put_bytes(0, "put", "F8", "zq-big.bin", BIG_SIZE, 1U);
	put_bytes(0, "put", "F9", "zq-small.bin", SMALL_SIZE, 2U);
	put_bytes(1, "put_file", "F8", "zq-big.bin", BIG_SIZE, 1U);
	put_bytes(1, "put_file", "F9", "zq-small.bin", SMALL_SIZE, 2U);
}

/* Waits until the tree of a mount has a name, without fetching it. */
static void
wait_entry(
	struct stage *stage,
	const char *mount,
	const char *name)
{
	int64_t deadline;
	int error;

	deadline = mono_ms() + 30000;
	for (;;) {
		error = command(&stage->child, NULL, 0U, "node\t%s\t%s", mount, name);
		if (error == 0 || mono_ms() >= deadline)
			break;
		sleep_ms(100);
	}
	CHECK(error == 0);
}

/* Makes the requests of a path at a service answer late. */
static void
rule_slow(
	unsigned port,
	const char *path,
	int milliseconds)
{
	char body[256];

	(void)snprintf(body, sizeof(body), "{\"rules\":[{\"method\":\"GET\",\"path\":\"%s\",\"count\":null,\"do\":{\"delay_ms\":%d}}]}",
		       path, milliseconds);
	ctrl_post(port, "/plan", body);
}

/*
 * Keeps the tree of an account behind its service: the rounds' question for
 * changes is answered late.  (Failing it instead would make the session wait
 * before its next call, the stream's too.)
 */
static void
rule_stale(
	int google)
{
	if (google != 0)
		rule_slow(google_ctrl, "/changes$", STALE_MS);
	else
		rule_slow(graph_ctrl, "/delta", STALE_MS);
}

/* Lets a service answer as usual. */
static void
rule_none(
	unsigned port)
{
	ctrl_post(port, "/plan", "{\"rules\":[]}");
}

/* Connects to the stream socket, which the daemon makes once an account is up. */
static int
stream_connect(
	const struct stage *stage)
{
	struct sockaddr_un address;
	int64_t deadline;
	size_t length;
	int status;
	int fd;

	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	length = strlen(stage->socket);
	CHECK(length < sizeof(address.sun_path));
	if (length >= sizeof(address.sun_path))
		return -1;
	memcpy(address.sun_path, stage->socket, length + 1U);
	deadline = mono_ms() + 5000;
	for (;;) {
		fd = socket(AF_UNIX, SOCK_STREAM, 0);
		CHECK(fd >= 0);
		status = connect(fd, (const struct sockaddr *)&address, sizeof(address));
		if (status == 0)
			return fd;
		(void)close(fd);
		if (mono_ms() >= deadline)
			break;
		sleep_ms(20);
	}
	CHECK(0);

	return -1;
}

/* Writes all of some bytes; 0 or -1. */
static int
send_all(
	int fd,
	const void *bytes,
	size_t length)
{
	const unsigned char *at;
	size_t sent;
	ssize_t part;

	at = bytes;
	for (sent = 0U; sent < length; sent += (size_t)part) {
		part = send(fd, at + sent, length - sent, MSG_NOSIGNAL);
		if (part <= 0)
			return -1;
	}

	return 0;
}

/* Reads exactly length bytes; 0, 1 at the end of the connection, -1 when they do not come in time. */
static int
receive(
	int fd,
	void *bytes,
	size_t length,
	int timeout_ms)
{
	struct pollfd polled;
	unsigned char *at;
	int64_t deadline;
	int64_t left;
	size_t got;
	ssize_t part;

	at = bytes;
	got = 0U;
	deadline = mono_ms() + timeout_ms;
	while (got < length) {
		left = deadline - mono_ms();
		if (left <= 0)
			return -1;
		polled.fd = fd;
		polled.events = POLLIN;
		polled.revents = 0;
		if (poll(&polled, 1U, (int)left) <= 0)
			continue;
		part = recv(fd, at + got, length - got, 0);
		if (part <= 0)
			return 1;
		got += (size_t)part;
	}

	return 0;
}

/* Sends the head of a request. */
static int
send_request(
	int fd,
	uint32_t op,
	uint64_t offset,
	uint32_t length,
	uint32_t serial)
{
	return send_flagged(fd, op, offset, length, serial, 0U);
}

/* The same with flags. */
static int
send_flagged(
	int fd,
	uint32_t op,
	uint64_t offset,
	uint32_t length,
	uint32_t serial,
	uint32_t flags)
{
	struct cl_stream_request request;

	memset(&request, 0, sizeof(request));
	request.magic = CL_STREAM_MAGIC;
	request.op = op;
	request.offset = offset;
	request.length = length;
	request.serial = serial;
	request.flags = flags;

	return send_all(fd, &request, sizeof(request));
}

/* Sends an OPEN with length bytes of a path. */
static int
send_path(
	int fd,
	const char *path,
	size_t length)
{
	int status;

	status = send_request(fd, CL_STREAM_OPEN, 0U, (uint32_t)length, 0U);
	if (status != 0)
		return status;

	return send_all(fd, path, length);
}

/* Reads one answer and its bytes (at most BIG_SIZE); 0, 1 closed, -1 none in time. */
static int
take_answer(
	int fd,
	struct cl_stream_answer *answer,
	unsigned char *bytes,
	int timeout_ms)
{
	int status;

	memset(answer, 0, sizeof(*answer));
	status = receive(fd, answer, sizeof(*answer), timeout_ms);
	if (status != 0)
		return status;
	CHECK(answer->magic == CL_STREAM_MAGIC);
	CHECK(answer->length <= CL_STREAM_READ_MAX);
	CHECK(answer->error == 0 || answer->length == 0U);
	if (answer->length != 0U && answer->length <= CL_STREAM_READ_MAX)
		status = receive(fd, bytes, answer->length, timeout_ms);

	return status;
}

/* Connects and opens a path; the connection, whatever it answered. */
static int
open_path(
	const struct stage *stage,
	const char *path,
	struct cl_stream_answer *answer)
{
	int fd;
	int status;

	fd = stream_connect(stage);
	CHECK(send_path(fd, path, strlen(path)) == 0);
	status = take_answer(fd, answer, payload, 20000);
	CHECK(status == 0);
	CHECK(answer->serial == 0U);

	return fd;
}

/* The same for a name of a mount. */
static int
open_file(
	const struct stage *stage,
	const char *mount,
	const char *name,
	struct cl_stream_answer *answer)
{
	char path[700];

	(void)snprintf(path, sizeof(path), "%s/%s", mount, name);

	return open_path(stage, path, answer);
}

/* Opens a file that is to be read from the service; its size must be size. */
static int
open_remote(
	const struct stage *stage,
	const char *mount,
	const char *name,
	uint64_t size)
{
	struct cl_stream_answer answer;
	int fd;

	fd = open_file(stage, mount, name, &answer);
	if (answer.error != 0 || answer.how != CL_STREAM_REMOTE || answer.size != size)
		printf("open: error %d, how %u, size %llu\n", answer.error, answer.how, (unsigned long long)answer.size);
	CHECK(answer.error == 0 && answer.how == CL_STREAM_REMOTE);
	CHECK(answer.size == size);
	CHECK(answer.version != 0U);

	return fd;
}

/* What an OPEN of a name answers as how; the connection must then be closed. */
static int
how_is(
	const struct stage *stage,
	const char *mount,
	const char *name)
{
	struct cl_stream_answer answer;
	int fd;

	fd = open_file(stage, mount, name, &answer);
	CHECK(answer.error == 0);
	if (answer.how == CL_STREAM_LOCAL)
		CHECK(is_closed(fd, 2000));
	(void)close(fd);

	return (int)answer.how;
}

/* What error an OPEN of a name answers; the connection must then be closed. */
static int
error_of(
	const struct stage *stage,
	const char *mount,
	const char *name)
{
	struct cl_stream_answer answer;
	int fd;

	fd = open_file(stage, mount, name, &answer);
	if (answer.error != 0)
		CHECK(is_closed(fd, 2000));
	(void)close(fd);

	return answer.error;
}

/* 1 when the daemon closes a connection, having sent nothing more. */
static int
is_closed(
	int fd,
	int timeout_ms)
{
	unsigned char byte;

	return receive(fd, &byte, 1U, timeout_ms) == 1;
}

/* Reads a range of a patterned file and compares; 1 when it is right. */
static int
read_range(
	int fd,
	uint64_t offset,
	uint32_t length,
	uint32_t serial,
	unsigned seed)
{
	struct cl_stream_answer answer;
	int status;
	int differs;

	CHECK(send_request(fd, CL_STREAM_READ, offset, length, serial) == 0);
	status = take_answer(fd, &answer, payload, 20000);
	if (status != 0 || answer.error != 0 || answer.serial != serial || answer.length != length) {
		printf("read: status %d, error %d, length %u\n", status, answer.error, answer.length);
		return 0;
	}
	pattern(wanted_bytes, (size_t)offset + length, seed);
	differs = memcmp(payload, wanted_bytes + offset, length);

	return differs == 0;
}

/* Reads a range and reports the error answered, -1 without an answer. */
static int
read_error(
	int fd,
	uint64_t offset,
	uint32_t length,
	uint32_t serial)
{
	struct cl_stream_answer answer;
	int status;

	CHECK(send_request(fd, CL_STREAM_READ, offset, length, serial) == 0);
	status = take_answer(fd, &answer, payload, 20000);
	if (status != 0)
		return -1;
	CHECK(answer.serial == serial);

	return answer.error;
}

/* Waits for the answer of a serial with an error and reports how long it took; a long time when another came. */
static int64_t
answered_in(
	int fd,
	uint32_t serial,
	int error)
{
	struct cl_stream_answer answer;
	int64_t start;
	int status;

	start = mono_ms();
	status = take_answer(fd, &answer, payload, 20000);
	if (status != 0 || answer.serial != serial || answer.error != error) {
		printf("answer: status %d, serial %u, error %d\n", status, answer.serial, answer.error);
		return 1000000;
	}

	return mono_ms() - start;
}

/* Counts the files of the directories named cache, edit and payload under a directory. */
static unsigned
count_files(
	const char *directory,
	int inside)
{
	char path[700];
	struct dirent *entry;
	struct stat status;
	unsigned count;
	int counted;
	DIR *stream;

	stream = opendir(directory);
	if (stream == NULL)
		return 0U;
	count = 0U;
	for (entry = readdir(stream); entry != NULL; entry = readdir(stream)) {
		if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
			continue;
		(void)snprintf(path, sizeof(path), "%s/%s", directory, entry->d_name);
		if (lstat(path, &status) != 0)
			continue;
		if (S_ISDIR(status.st_mode)) {
			counted = inside != 0 || strcmp(entry->d_name, "cache") == 0 ||
				  strcmp(entry->d_name, "edit") == 0 || strcmp(entry->d_name, "payload") == 0;
			count += count_files(path, counted);
		} else if (inside != 0) {
			count++;
		}
	}
	(void)closedir(stream);

	return count;
}

/* The answer of FILES for a section, malloc'd. */
static char *
files_answer(
	struct stage *stage,
	const char *section)
{
	char request[64];
	char *answer;

	(void)snprintf(request, sizeof(request), "{\"section\":\"%s\",\"after\":\"\"}", section);
	answer = NULL;
	CHECK(control(stage->watch, OP_FILES, request, &answer) == 0);

	return answer;
}

/* The bytes of both services come back as they are, and nothing is kept on this computer. */
static void
test_content(void)
{
	static const char *const sections[3] = { "failed", "moving", "recent" };
	struct stage stage;
	char *before[3];
	char *after;
	char store[600];
	unsigned files;
	int at;

	printf("== test_content\n");
	begin(&stage, 1);
	(void)snprintf(store, sizeof(store), "%s/.local/share/keiland/cloud", stage.place.home);
	sleep_ms(1000);
	files = count_files(store, 0);
	for (at = 0; at < 3; at++)
		before[at] = files_answer(&stage, sections[at]);

	content_of(&stage, stage.place.mount, "zq-big.bin", 1U);
	content_of(&stage, stage.google, "zq-big.bin", 1U);

	/* Another user of the same file, through the mount, at the same time. */
	CHECK(command(&stage.child, NULL, 0U, "node\t%s\tzq-small.bin", stage.place.mount) == 0);
	CHECK(count_files(store, 0) == files);
	for (at = 0; at < 3; at++) {
		after = files_answer(&stage, sections[at]);
		CHECK(before[at] != NULL && after != NULL && strcmp(before[at], after) == 0);
		free(before[at]);
		free(after);
	}

	/* Through the file system and through the stream at once, both right. */
	{
		int fd;

		fd = open_remote(&stage, stage.place.mount, "zq-small.bin", SMALL_SIZE);
		CHECK(send_request(fd, CL_STREAM_READ, 0U, SMALL_SIZE, 1U) == 0);
		expect_cat(&stage.child, stage.place.mount, "zq-b.txt", "beta");
		CHECK(answered_in(fd, 1U, 0) < 20000);
		pattern(wanted_bytes, SMALL_SIZE, 2U);
		CHECK(memcmp(payload, wanted_bytes, SMALL_SIZE) == 0);
		(void)close(fd);
	}
	finish(&stage);
}

/* The ranges of a large file: the start, the middle, the tail and the whole. */
static void
content_of(
	struct stage *stage,
	const char *mount,
	const char *name,
	unsigned seed)
{
	uint64_t at;
	uint32_t piece;
	uint32_t serial;
	int fd;

	fd = open_remote(stage, mount, name, BIG_SIZE);
	CHECK(read_range(fd, 0U, 256U * KIB, 1U, seed));
	CHECK(read_range(fd, MIB, 4U * MIB, 2U, seed));
	CHECK(read_range(fd, BIG_SIZE - 100U, 100U, 3U, seed));
	CHECK(read_range(fd, 12345U, 1U, 4U, seed));
	serial = 5U;
	for (at = 0U; at < BIG_SIZE; at += piece) {
		piece = BIG_SIZE - at > MIB ? MIB : (uint32_t)(BIG_SIZE - at);
		CHECK(read_range(fd, at, piece, serial, seed));
		serial++;
	}
	(void)close(fd);
}

/* What has its bytes here, or none to bring, is read through the file system. */
static void
test_local(void)
{
	struct stage stage;

	printf("== test_local\n");
	begin(&stage, 1);

	/* Nothing to fetch: empty, and a document of Google Drive. */
	post(graph_ctrl, "/change", "{\"op\":\"put\",\"id\":\"E1\",\"parent\":\"R1\",\"name\":\"zq-empty.txt\",\"content\":\"\"}");
	post(google_ctrl, "/change", "{\"op\":\"doc\",\"id\":\"E2\",\"parent\":\"0AR\",\"name\":\"zq-doc\"}");
	post(graph_ctrl, "/change", "{\"op\":\"put\",\"id\":\"E3\",\"parent\":\"R1\",\"name\":\"zq-nover.bin\",\"content\":\"abc\"}");
	wait_entry(&stage, stage.place.mount, "zq-empty.txt");
	wait_entry(&stage, stage.google, "zq-doc.url");
	wait_entry(&stage, stage.place.mount, "zq-nover.bin");
	CHECK(how_is(&stage, stage.place.mount, "zq-empty.txt") == CL_STREAM_LOCAL);
	CHECK(how_is(&stage, stage.google, "zq-doc.url") == CL_STREAM_LOCAL);

	/* The service has no version to check by: the tree still has the one before. */
	rule_stale(0);
	sleep_ms(600);
	post(graph_ctrl, "/change",
	     "{\"op\":\"put\",\"id\":\"E3\",\"parent\":\"R1\",\"name\":\"zq-nover.bin\",\"content\":\"abd\",\"omit_hash\":true,\"etag\":\"\"}");
	CHECK(how_is(&stage, stage.place.mount, "zq-nover.bin") == CL_STREAM_LOCAL);
	rule_none(graph_ctrl);

	/* A whole copy here, also without the network. */
	expect_cat(&stage.child, stage.place.mount, "zq-sub/zq-c.txt", "charlie");
	sleep_ms(500);
	CHECK(how_is(&stage, stage.place.mount, "zq-sub/zq-c.txt") == CL_STREAM_LOCAL);
	cut_service(graph_ctrl, 1);
	CHECK(how_is(&stage, stage.place.mount, "zq-sub/zq-c.txt") == CL_STREAM_LOCAL);

	/* Unsent: a new file, and one the user wrote that the service has not yet. */
	CHECK(command(&stage.child, NULL, 0U, "write\t%s\tzq-unsent.txt\thello", stage.place.mount) == 0);
	CHECK(how_is(&stage, stage.place.mount, "zq-unsent.txt") == CL_STREAM_LOCAL);
	CHECK(command(&stage.child, NULL, 0U, "write\t%s\tzq-small.bin\tmine", stage.place.mount) == 0);
	CHECK(how_is(&stage, stage.place.mount, "zq-small.bin") == CL_STREAM_LOCAL);
	rule_none(graph_ctrl);

	/* Being written. */
	expect_cat(&stage.child, stage.place.mount, "zq-b.txt", "beta");
	post(graph_ctrl, "/plan", "{\"rules\":[{\"method\":\"PUT\",\"path\":\".*\",\"count\":null,\"do\":{\"delay_ms\":5000}}]}");
	CHECK(command(&stage.child, NULL, 0U, "hold\t%s\tzq-a.txt\twrite", stage.place.mount) == 0);
	CHECK(how_is(&stage, stage.place.mount, "zq-a.txt") == CL_STREAM_LOCAL);
	CHECK(command(&stage.child, NULL, 0U, "drop\t%s", stage.place.mount) == 0);
	finish(&stage);
}

/* Only the user, only files of the mounts, only requests in their order. */
static void
test_security(void)
{
	struct stage stage;
	struct cl_stream_answer answer;
	struct cl_stream_request request;
	struct stat status;
	char path[700];
	char directory[600];
	size_t length;
	int fd;
	int at;

	printf("== test_security\n");
	begin(&stage, 1);
	post(google_ctrl, "/change", "{\"op\":\"put_file\",\"id\":\"G1\",\"parent\":\"0AR\",\"name\":\"zq-gonly.txt\",\"content\":\"theirs\"}");
	wait_entry(&stage, stage.google, "zq-gonly.txt");

	fd = stream_connect(&stage);
	(void)close(fd);
	CHECK(stat(stage.socket, &status) == 0 && S_ISSOCK(status.st_mode) && (status.st_mode & 0777) == 0600);
	(void)snprintf(directory, sizeof(directory), "%s/.local/share/keiland/cloud", stage.place.home);
	CHECK(stat(directory, &status) == 0 && (status.st_mode & 0777) == 0700);

	/* Paths outside, not there, of another account, of folders. */
	fd = open_path(&stage, "/etc/passwd", &answer);
	CHECK(answer.error == ENOENT && is_closed(fd, 2000));
	(void)close(fd);
	CHECK(error_of(&stage, stage.place.mount, "zq-sub/../zq-a.txt") == ENOENT);
	CHECK(error_of(&stage, stage.place.mount, "../OneDrive/zq-a.txt") == ENOENT);
	CHECK(error_of(&stage, stage.place.mount, "zq-none.txt") == ENOENT);
	CHECK(error_of(&stage, stage.place.mount, "zq-a.txt/zq-none") == ENOENT);
	CHECK(error_of(&stage, stage.place.mount, "zq-gonly.txt") == ENOENT);
	CHECK(error_of(&stage, stage.place.mount, "zq-sub") == EISDIR);
	fd = open_path(&stage, stage.place.mount, &answer);
	CHECK(answer.error == EISDIR);
	(void)close(fd);

	/* Requests that make no sense close the connection without an answer. */
	fd = stream_connect(&stage);
	CHECK(send_path(fd, "zq-a.txt", 8U) == 0);
	CHECK(is_closed(fd, 2000));
	(void)close(fd);
	(void)snprintf(path, sizeof(path), "%s/zq-a.txt", stage.place.mount);
	length = strlen(path);
	path[length - 3U] = '\0';
	fd = stream_connect(&stage);
	CHECK(send_path(fd, path, length) == 0);
	CHECK(is_closed(fd, 2000));
	(void)close(fd);
	for (at = 0; at < 6; at++) {
		memset(&request, 0, sizeof(request));
		request.magic = CL_STREAM_MAGIC;
		request.op = CL_STREAM_OPEN;
		request.length = 10U;
		if (at == 0)
			request.magic = 1U;
		else if (at == 1)
			request.op = CL_STREAM_LOOK;
		else if (at == 2)
			request.op = 99U;
		else if (at == 3)
			request.length = CL_STREAM_PATH_MAX + 1U;
		else if (at == 4)
			request.length = 0U;
		else
			request.op = CL_STREAM_READ;
		request.serial = 1U;
		fd = stream_connect(&stage);
		CHECK(send_all(fd, &request, sizeof(request)) == 0);
		CHECK(is_closed(fd, 2000));
		(void)close(fd);
	}
	fd = open_remote(&stage, stage.place.mount, "zq-big.bin", BIG_SIZE);
	(void)snprintf(path, sizeof(path), "%s/zq-a.txt", stage.place.mount);
	CHECK(send_path(fd, path, strlen(path)) == 0);
	CHECK(is_closed(fd, 2000));
	(void)close(fd);

	/* Ranges outside the file, and the connection goes on. */
	fd = open_remote(&stage, stage.place.mount, "zq-big.bin", BIG_SIZE);
	CHECK(send_request(fd, CL_STREAM_CANCEL, 0U, 0U, 77U) == 0);
	CHECK(read_error(fd, UINT64_MAX - 10U, 100U, 1U) == EINVAL);
	CHECK(read_error(fd, UINT64_MAX, 1U, 2U) == EINVAL);
	CHECK(read_error(fd, BIG_SIZE, 1U, 3U) == EINVAL);
	CHECK(read_error(fd, BIG_SIZE - 1U, 2U, 4U) == EINVAL);
	CHECK(read_error(fd, 0U, 0U, 5U) == EINVAL);
	CHECK(read_error(fd, 0U, CL_STREAM_READ_MAX + 1U, 6U) == EINVAL);
	CHECK(read_error(fd, 0U, 10U, 0U) == EINVAL);
	CHECK(read_range(fd, 100U, 10U, 7U, 1U));
	(void)close(fd);
	finish(&stage);
}

/* A peer said to be another user is closed, without a byte of it read. */
static void
test_other_user(void)
{
	struct stage stage;
	char path[700];
	int64_t start;
	int fd;

	printf("== test_other_user\n");
	(void)setenv("CL_STREAM_TEST_UID", "1", 1);
	begin(&stage, 0);
	(void)unsetenv("CL_STREAM_TEST_UID");

	/* Closed though nothing was sent, long before the time for a request. */
	start = mono_ms();
	fd = stream_connect(&stage);
	CHECK(is_closed(fd, 3000));
	CHECK(mono_ms() - start < 3000);
	(void)close(fd);

	/* Nothing is answered to an OPEN. */
	(void)snprintf(path, sizeof(path), "%s/zq-a.txt", stage.place.mount);
	fd = stream_connect(&stage);
	(void)send_path(fd, path, strlen(path));
	CHECK(is_closed(fd, 3000));
	(void)close(fd);
	finish(&stage);
}

/* A home behind a link: a program's path without links is the same file. */
static void
test_home_link(void)
{
	struct stage stage;
	struct cl_stream_answer answer;
	char real[256];
	char link_path[256];
	char path[700];
	char *whole;
	int fd;

	printf("== test_home_link\n");
	memset(&stage, 0, sizeof(stage));
	seed_graph();
	make_place(&stage.place, "OneDrive", ACCOUNT_ONE);
	(void)snprintf(real, sizeof(real), "%s", stage.place.home);
	(void)snprintf(link_path, sizeof(link_path), "%.250sl", real);
	CHECK(symlink(real, link_path) == 0);
	(void)snprintf(stage.place.home, sizeof(stage.place.home), "%s", link_path);
	(void)snprintf(stage.place.mount, sizeof(stage.place.mount), "%s/Cloud/OneDrive", link_path);
	(void)snprintf(stage.socket, sizeof(stage.socket), "%s/.local/share/keiland/cloud/%s", real, CL_STREAM_SOCKET);
	stage.accountd = start_accountd(&stage.place);
	start_daemon(&stage.child, &stage.place, NULL);
	stage.watch = open_watch(&stage.place);
	wait_mounted(&stage.child, stage.place.mount);
	wait_entry(&stage, stage.place.mount, "zq-a.txt");

	/* The homes are named through a link of their own. */
	whole = realpath(real, NULL);
	CHECK(whole != NULL);
	(void)snprintf(path, sizeof(path), "%s/Cloud/OneDrive/zq-a.txt", whole != NULL ? whole : "");
	free(whole);
	fd = open_path(&stage, path, &answer);
	CHECK(answer.error == 0 && answer.how == CL_STREAM_REMOTE && answer.size == 5U);
	(void)close(fd);
	(void)snprintf(path, sizeof(path), "%s/Cloud/OneDrive/zq-a.txt", link_path);
	fd = open_path(&stage, path, &answer);
	CHECK(answer.error == 0 && answer.how == CL_STREAM_REMOTE && answer.size == 5U);
	(void)close(fd);
	finish(&stage);
}

/* The service has a newer file than the tree: OPEN takes the service's; also while paused. */
static void
test_newer(void)
{
	struct stage stage;
	int fd;
	int google;

	printf("== test_newer\n");
	begin(&stage, 1);
	rule_stale(0);
	rule_stale(1);
	sleep_ms(600);
	put_bytes(0, "update", "F9", "zq-small.bin", SMALL_SIZE + 1000U, 7U);
	put_bytes(1, "update_file", "F9", "zq-small.bin", SMALL_SIZE + 1000U, 7U);
	for (google = 0; google < 2; google++) {
		fd = open_remote(&stage, google != 0 ? stage.google : stage.place.mount, "zq-small.bin", SMALL_SIZE + 1000U);
		CHECK(read_range(fd, SMALL_SIZE - 10U, 1010U, 1U, 7U));
		(void)close(fd);
	}
	rule_none(graph_ctrl);
	rule_none(google_ctrl);

	/* Paused: no round brings the change, and it is read all the same. */
	CHECK(control(stage.watch, OL_OP_PAUSE, "{}", NULL) == 0);
	CHECK(wait_phase(stage.watch, ID_A, "paused", 5000) == 1);
	sleep_ms(500);
	put_bytes(0, "update", "F8", "zq-big.bin", 2U * MIB, 9U);
	fd = open_remote(&stage, stage.place.mount, "zq-big.bin", 2U * MIB);
	CHECK(read_range(fd, MIB, MIB, 1U, 9U));
	(void)close(fd);
	finish(&stage);
}

/* The tree takes a change after the OPEN: the reading stops, and stays stopped; a new OPEN reads the new file. */
static void
test_changed_tree(void)
{
	struct stage stage;
	const char *mount;
	int64_t deadline;
	uint32_t serial;
	int error;
	int google;
	int fd;

	printf("== test_changed_tree\n");
	begin(&stage, 1);
	for (google = 0; google < 2; google++) {
		mount = google != 0 ? stage.google : stage.place.mount;
		fd = open_remote(&stage, mount, "zq-small.bin", SMALL_SIZE);
		CHECK(read_range(fd, 0U, 100U, 1U, 2U));
		put_bytes(google, google != 0 ? "update_file" : "update", "F9", "zq-small.bin", SMALL_SIZE, 5U);
		CHECK(control(stage.watch, OL_OP_SYNC, "{}", NULL) == 0);

		/* Until the round has it, the service's new bytes may come; then no more. */
		deadline = mono_ms() + 20000;
		serial = 2U;
		for (;;) {
			error = read_error(fd, 0U, 100U, serial);
			serial++;
			if (error != 0 || mono_ms() >= deadline)
				break;
			sleep_ms(100);
		}
		CHECK(error == ESTALE);
		CHECK(read_error(fd, 100U, 100U, serial) == ESTALE);
		CHECK(read_error(fd, 100U, 100U, serial + 1U) == ESTALE);
		(void)close(fd);
		fd = open_remote(&stage, mount, "zq-small.bin", SMALL_SIZE);
		CHECK(read_range(fd, 0U, SMALL_SIZE, 1U, 5U));
		(void)close(fd);
	}
	finish(&stage);
}

/* With the tree behind, the service is asked again after a while; a rename alone goes on. */
static void
test_changed_asked(void)
{
	struct stage stage;
	const char *mount;
	int google;
	int fd;

	printf("== test_changed_asked\n");
	(void)setenv("CL_STREAM_TEST_CHECK_MS", "500", 1);
	begin(&stage, 1);
	(void)unsetenv("CL_STREAM_TEST_CHECK_MS");
	for (google = 0; google < 2; google++) {
		mount = google != 0 ? stage.google : stage.place.mount;
		fd = open_remote(&stage, mount, "zq-small.bin", SMALL_SIZE);
		CHECK(read_range(fd, 0U, 100U, 1U, 2U));
		rule_stale(google);
		sleep_ms(600);
		put_bytes(google, google != 0 ? "update_file" : "update", "F9", "zq-small.bin", SMALL_SIZE, 5U);
		sleep_ms(700);
		CHECK(read_error(fd, 0U, 100U, 2U) == ESTALE);

		/* The old bytes again at the service: the connection stays stopped. */
		put_bytes(google, google != 0 ? "update_file" : "update", "F9", "zq-small.bin", SMALL_SIZE, 2U);
		sleep_ms(700);
		CHECK(read_error(fd, 0U, 100U, 3U) == ESTALE);
		(void)close(fd);
		rule_none(google != 0 ? google_ctrl : graph_ctrl);
		fd = open_remote(&stage, mount, "zq-small.bin", SMALL_SIZE);
		CHECK(read_range(fd, 0U, 100U, 1U, 2U));

		/* Renamed at the service: the same bytes, and the reading goes on. */
		post(google != 0 ? google_ctrl : graph_ctrl, "/change", "{\"op\":\"move\",\"id\":\"F9\",\"name\":\"zq-renamed.bin\"}");
		CHECK(control(stage.watch, OL_OP_SYNC, "{}", NULL) == 0);
		wait_entry(&stage, mount, "zq-renamed.bin");
		sleep_ms(700);
		CHECK(read_range(fd, 100U, 100U, 2U, 2U));
		(void)close(fd);
	}
	finish(&stage);
}

/* A slow download is ended at once by CANCEL, by a new READ and by the end of the connection. */
static void
test_slow(void)
{
	struct stage stage;
	struct cl_stream_answer answer;
	char path[700];
	int64_t start;
	uint32_t serial;
	uint32_t last;
	int fds[8];
	int status;
	int fd;
	int at;
	int right;

	printf("== test_slow\n");
	begin(&stage, 0);

	/* The first READ of a connection, by CANCEL. */
	fd = open_remote(&stage, stage.place.mount, "zq-big.bin", BIG_SIZE);
	rule_slow(graph_ctrl, "^/dl/", SLOW_MS);
	CHECK(send_request(fd, CL_STREAM_READ, 0U, 1000U, 1U) == 0);
	sleep_ms(300);
	CHECK(send_request(fd, CL_STREAM_CANCEL, 0U, 0U, 1U) == 0);
	CHECK(answered_in(fd, 1U, ECANCELED) < PROMPT_MS);

	/* A new READ ends the one before; so does a CANCEL of it after. */
	CHECK(send_request(fd, CL_STREAM_READ, 0U, 1000U, 2U) == 0);
	sleep_ms(300);
	CHECK(send_request(fd, CL_STREAM_READ, 1000U, 1000U, 3U) == 0);
	CHECK(answered_in(fd, 2U, ECANCELED) < PROMPT_MS);
	sleep_ms(300);
	CHECK(send_request(fd, CL_STREAM_CANCEL, 0U, 0U, 3U) == 0);
	CHECK(answered_in(fd, 3U, ECANCELED) < PROMPT_MS);
	rule_none(graph_ctrl);
	CHECK(read_range(fd, 5000U, 1000U, 4U, 1U));

	/* Many at once: each answered once, in order, the last with its bytes. */
	for (serial = 100U; serial < 200U; serial++)
		CHECK(send_request(fd, CL_STREAM_READ, serial, 10U, serial) == 0);
	last = 99U;
	right = 1;
	while (last < 199U) {
		status = take_answer(fd, &answer, payload, 20000);
		if (status != 0 || answer.serial != last + 1U || (answer.error != 0 && answer.error != ECANCELED)) {
			printf("stacked: status %d, serial %u after %u, error %d\n", status, answer.serial, last, answer.error);
			right = 0;
			break;
		}
		pattern(wanted_bytes, 300U, 1U);
		if (answer.error == 0 && memcmp(payload, wanted_bytes + answer.serial, 10U) != 0)
			right = 0;
		last = answer.serial;
	}
	CHECK(right != 0);
	CHECK(answer.error == 0);
	(void)close(fd);

	/* Eight at once, and a ninth told there is no place. */
	for (at = 0; at < 8; at++)
		fds[at] = open_remote(&stage, stage.place.mount, "zq-big.bin", BIG_SIZE);
	(void)snprintf(path, sizeof(path), "%s/zq-a.txt", stage.place.mount);
	fd = stream_connect(&stage);
	CHECK(take_answer(fd, &answer, payload, 5000) == 0);
	CHECK(answer.error == EMFILE && answer.serial == 0U);
	CHECK(is_closed(fd, 2000));
	(void)close(fd);

	/* The first READ of a connection that goes away: its place is free at once. */
	rule_slow(graph_ctrl, "^/dl/", SLOW_MS);
	for (at = 0; at < 8; at++)
		CHECK(send_request(fds[at], CL_STREAM_READ, 0U, 1000U, 1U) == 0);
	sleep_ms(500);
	(void)close(fds[0]);
	start = mono_ms();
	for (;;) {
		/* The mount itself, refused without a turn at the service. */
		fd = stream_connect(&stage);
		(void)send_path(fd, stage.place.mount, strlen(stage.place.mount));
		status = take_answer(fd, &answer, payload, 5000);
		(void)close(fd);
		if (status == 0 && answer.error != EMFILE)
			break;
		if (mono_ms() - start >= PROMPT_MS)
			break;
		sleep_ms(50);
	}
	CHECK(status == 0 && answer.error == EISDIR);
	CHECK(mono_ms() - start < PROMPT_MS);
	for (at = 1; at < 8; at++)
		(void)close(fds[at]);
	finish(&stage);
}

/* The account is taken away while eight connections wait for bytes. */
static void
test_removal(void)
{
	struct stage stage;
	struct cl_stream_answer answer;
	char path[700];
	int64_t start;
	int fds[8];
	int fd;
	int at;
	int round;

	printf("== test_removal\n");
	for (round = 0; round < 3; round++) {
		/* The account's end comes late in the first two rounds, as soon as it can in the last. */
		if (round < 2)
			(void)setenv("CL_STREAM_TEST_END_MS", "500", 1);
		begin(&stage, 0);
		(void)unsetenv("CL_STREAM_TEST_END_MS");
		for (at = 0; at < 8; at++)
			fds[at] = open_remote(&stage, stage.place.mount, "zq-big.bin", BIG_SIZE);
		rule_slow(graph_ctrl, "^/dl/", SLOW_MS);
		for (at = 0; at < 8; at++)
			CHECK(send_request(fds[at], CL_STREAM_READ, 0U, 1000U, 1U) == 0);
		sleep_ms(500);
		write_text(stage.place.accounts, "");
		(void)kill(stage.accountd, SIGHUP);
		start = mono_ms();
		for (at = 0; at < 8; at++)
			CHECK(answered_in(fds[at], 1U, ENETDOWN) < 20000);

		/* The account's thread ends (the account is then "missing") without waiting for the slow downloads. */
		CHECK(wait_phase(stage.watch, ID_A, "missing", 5000) == 1);
		CHECK(mono_ms() - start < 2000);

		/* Later readings the same, and the file is no longer there to open. */
		rule_none(graph_ctrl);
		CHECK(read_error(fds[0], 0U, 10U, 2U) == ENETDOWN);
		(void)snprintf(path, sizeof(path), "%s/zq-big.bin", stage.place.mount);
		fd = stream_connect(&stage);
		CHECK(send_path(fd, path, strlen(path)) == 0);
		CHECK(take_answer(fd, &answer, payload, 5000) == 1 || answer.error == ENOENT || answer.error == EMFILE);
		(void)close(fd);
		for (at = 0; at < 8; at++)
			(void)close(fds[at]);
		finish(&stage);
	}
}

/* A removal begun and given up: no reading while it is on, and the same connection goes on after. */
static void
test_hold(void)
{
	struct stage stage;
	int64_t start;
	int fd;

	printf("== test_hold\n");
	begin(&stage, 0);
	fd = open_remote(&stage, stage.place.mount, "zq-big.bin", BIG_SIZE);
	rule_slow(graph_ctrl, "^/dl/", SLOW_MS);
	CHECK(send_request(fd, CL_STREAM_READ, 0U, 1000U, 1U) == 0);
	sleep_ms(300);
	start = mono_ms();
	CHECK(control(stage.watch, OL_OP_HOLD, "{\"account\":\"" ID_A "\",\"use\":0}", NULL) == 0);
	CHECK(mono_ms() - start < 2000);
	CHECK(answered_in(fd, 1U, ENETDOWN) < 2000);
	CHECK(read_error(fd, 0U, 10U, 2U) == ENETDOWN);
	rule_none(graph_ctrl);
	CHECK(control(stage.watch, OL_OP_RELEASE, "{\"account\":\"" ID_A "\"}", NULL) == 0);
	CHECK(read_range(fd, 0U, 10U, 3U, 1U));
	(void)close(fd);
	finish(&stage);
}

/* A connection that says nothing, half a request, or nothing more is closed; a slow answer is not cut. */
static void
test_limits(void)
{
	struct stage stage;
	struct cl_stream_request request;
	int64_t start;
	int fd;

	printf("== test_limits\n");
	(void)setenv("CL_STREAM_TEST_REQUEST_MS", "500", 1);
	(void)setenv("CL_STREAM_TEST_IDLE_MS", "1500", 1);
	begin(&stage, 0);
	(void)unsetenv("CL_STREAM_TEST_REQUEST_MS");
	(void)unsetenv("CL_STREAM_TEST_IDLE_MS");

	start = mono_ms();
	fd = stream_connect(&stage);
	CHECK(is_closed(fd, 3000));
	CHECK(mono_ms() - start >= 400);
	(void)close(fd);

	memset(&request, 0, sizeof(request));
	request.magic = CL_STREAM_MAGIC;
	fd = stream_connect(&stage);
	CHECK(send_all(fd, &request, sizeof(request) / 2U) == 0);
	CHECK(is_closed(fd, 3000));
	(void)close(fd);

	/* A download longer than the idle time is answered; after it the idle time counts. */
	fd = open_remote(&stage, stage.place.mount, "zq-big.bin", BIG_SIZE);
	rule_slow(graph_ctrl, "^/dl/", 2500);
	CHECK(read_range(fd, 0U, 10U, 1U, 1U));
	rule_none(graph_ctrl);
	start = mono_ms();
	CHECK(is_closed(fd, 5000));
	CHECK(mono_ms() - start >= 1000);
	(void)close(fd);

	/* A connection that takes none of a large answer does not hold the end of the daemon. */
	fd = open_remote(&stage, stage.place.mount, "zq-big.bin", BIG_SIZE);
	CHECK(send_request(fd, CL_STREAM_READ, 0U, CL_STREAM_READ_MAX, 1U) == 0);
	sleep_ms(1000);
	finish(&stage);
	(void)close(fd);
}

/* Sends a request for the first bytes and reports the error answered (-1 without an answer) and how long it took. */
static int
timed_error(
	int fd,
	uint32_t op,
	uint32_t flags,
	uint32_t serial,
	int64_t *took)
{
	struct cl_stream_answer answer;
	int64_t start;
	int status;

	start = mono_ms();
	CHECK(send_flagged(fd, op, 0U, 10U, serial, flags) == 0);
	status = take_answer(fd, &answer, payload, 20000);
	*took = mono_ms() - start;
	if (status != 0)
		return -1;
	CHECK(answer.serial == serial);

	return answer.error;
}

/*
 * 1 when the service saw at most two downloads at once: each download came at
 * least apart_ms after the second one before it.
 */
static int
dl_at_most_two(
	unsigned ctrl,
	int64_t apart_ms)
{
	struct mj_value *root;
	struct mj_value *items;
	struct mj_value *item;
	const char *path;
	char *text;
	int64_t before[2];
	int64_t at;
	int differs;
	int seen;
	int right;

	text = ctrl_http(ctrl, "GET", "/stats", NULL);
	CHECK(text != NULL);
	if (text == NULL)
		return 0;
	root = NULL;
	CHECK(ol_json_parse(text, strlen(text), &root) == 0);
	free(text);
	items = ol_json_array(root, "timestamps_ms");
	seen = 0;
	right = 1;
	before[0] = 0;
	before[1] = 0;
	for (item = items != NULL ? items->child : NULL; item != NULL; item = item->next) {
		path = ol_json_text(item, "path");
		if (path == NULL)
			continue;
		differs = strncmp(path, "/dl/", 4U);
		if (differs != 0)
			continue;
		at = 0;
		CHECK(ol_json_integer(item, "t_ms", &at) == 0);
		if (seen >= 2 && at - before[seen % 2] < apart_ms)
			right = 0;
		before[seen % 2] = at;
		seen++;
	}
	mj_free(root);
	CHECK(seen >= 4);

	return right;
}

/* How many rounds the stream has woken. */
static int64_t
marks(
	const struct stage *stage)
{
	char path[700];
	struct stat status;

	(void)snprintf(path, sizeof(path), "%s/stream-changed", stage->place.home);
	if (stat(path, &status) != 0)
		return 0;

	return (int64_t)status.st_size;
}

/* Reads and throws away what has come on the connections; a closed one is given up. */
static void
drain(
	int fds[4])
{
	static unsigned char bytes[65536];
	struct pollfd polled;
	ssize_t got;
	int at;

	for (at = 0; at < 4; at++) {
		while (fds[at] >= 0) {
			polled.fd = fds[at];
			polled.events = POLLIN;
			polled.revents = 0;
			if (poll(&polled, 1U, 0) <= 0)
				break;
			got = recv(fds[at], bytes, sizeof(bytes), 0);
			if (got <= 0) {
				(void)close(fds[at]);
				fds[at] = -1;
			}
		}
	}
}

/* The service cannot be reached: a request ends at its limit; the user asking again ends the wait for the network. */
static void
test_offline(void)
{
	struct stage stage;
	int64_t took;
	int64_t start;
	uint32_t serial;
	int error;
	int fd;

	printf("== test_offline\n");
	(void)setenv("CL_STREAM_TEST_LIMIT_MS", "3000", 1);
	begin(&stage, 0);
	(void)unsetenv("CL_STREAM_TEST_LIMIT_MS");
	fd = open_remote(&stage, stage.place.mount, "zq-big.bin", BIG_SIZE);
	cut_service(graph_ctrl, 1);
	for (serial = 1U; serial <= 2U; serial++) {
		error = timed_error(fd, CL_STREAM_READ, 0U, serial, &took);
		CHECK(error == ETIMEDOUT || error == ENETUNREACH);
		CHECK(took >= 2000 && took <= 4000);
	}

	/* An OPEN meets the same wait and the same limit. */
	start = mono_ms();
	error = error_of(&stage, stage.place.mount, "zq-small.bin");
	CHECK(error == ETIMEDOUT || error == ENETUNREACH);
	CHECK(mono_ms() - start <= 5000);

	/* The service is back: without the user's word the wait goes on to the limit. */
	rule_none(graph_ctrl);
	error = timed_error(fd, CL_STREAM_READ, 0U, 3U, &took);
	CHECK(error == ETIMEDOUT);
	CHECK(took >= 2000);
	error = timed_error(fd, CL_STREAM_READ, CL_STREAM_AGAIN, 4U, &took);
	CHECK(error == 0);
	CHECK(took < 2000);
	pattern(wanted_bytes, 10U, 1U);
	CHECK(memcmp(payload, wanted_bytes, 10U) == 0);

	/* Again within five seconds of that is as without it. */
	cut_service(graph_ctrl, 1);
	CHECK(timed_error(fd, CL_STREAM_READ, 0U, 5U, &took) != 0);
	rule_none(graph_ctrl);
	CHECK(timed_error(fd, CL_STREAM_READ, CL_STREAM_AGAIN, 6U, &took) == ETIMEDOUT);
	CHECK(timed_error(fd, CL_STREAM_READ, CL_STREAM_AGAIN, 7U, &took) == 0);
	CHECK(took < 2000);
	(void)close(fd);
	finish(&stage);
}

/* The service says to wait: until then every request is EBUSY at once, without asking it. */
static void
test_busy(void)
{
	static const uint32_t ops[4] = { CL_STREAM_READ, CL_STREAM_READ, CL_STREAM_LOOK, CL_STREAM_LOOK };
	static const uint32_t flags[4] = { 0U, CL_STREAM_AGAIN, 0U, CL_STREAM_AGAIN };
	struct stage stage;
	int64_t requests;
	int64_t took;
	uint32_t at;
	int fd;

	printf("== test_busy\n");
	begin(&stage, 0);
	fd = open_remote(&stage, stage.place.mount, "zq-big.bin", BIG_SIZE);
	ctrl_post(graph_ctrl, "/plan",
		  "{\"rules\":[{\"method\":\"GET\",\"path\":\"^/dl/\",\"count\":null,"
		  "\"do\":{\"status\":429,\"retry_after\":120,\"reason\":\"activityLimitReached\"}}]}");
	CHECK(timed_error(fd, CL_STREAM_READ, 0U, 1U, &took) == EBUSY);
	sleep_ms(500);
	requests = server_requests(graph_ctrl);
	for (at = 0U; at < 4U; at++) {
		CHECK(timed_error(fd, ops[at], flags[at], 2U + at, &took) == EBUSY);
		CHECK(took < 200);
	}
	CHECK(server_requests(graph_ctrl) == requests);
	(void)close(fd);
	finish(&stage);
}

/* Two connections use the service at once; the rest wait in order, and can be cancelled while they do. */
static void
test_turns(void)
{
	struct stage stage;
	struct cl_stream_answer answer;
	int64_t start;
	int64_t took;
	int fds[8];
	int status;
	int fd;
	int at;

	printf("== test_turns\n");
	begin(&stage, 0);
	for (at = 0; at < 8; at++)
		fds[at] = open_remote(&stage, stage.place.mount, "zq-big.bin", BIG_SIZE);

	/* Four downloads of 1.5 s each, two at a time. */
	rule_slow(graph_ctrl, "^/dl/", 1500);
	ctrl_post(graph_ctrl, "/reset", "{}");
	start = mono_ms();
	for (at = 0; at < 4; at++)
		CHECK(send_request(fds[at], CL_STREAM_READ, (uint64_t)at * 1000U, 1000U, 1U) == 0);
	pattern(wanted_bytes, 4000U, 1U);
	for (at = 0; at < 4; at++) {
		CHECK(answered_in(fds[at], 1U, 0) < 20000);
		CHECK(memcmp(payload, wanted_bytes + at * 1000, 1000U) == 0);
	}
	took = mono_ms() - start;
	printf("four downloads took %lld ms\n", (long long)took);
	CHECK(took >= 2900 && took < 6000);
	CHECK(dl_at_most_two(graph_ctrl, 1400));

	/* Two hold the turns with slow downloads, two wait for one. */
	rule_slow(graph_ctrl, "^/dl/", SLOW_MS);
	CHECK(send_request(fds[0], CL_STREAM_READ, 0U, 1000U, 2U) == 0);
	CHECK(send_request(fds[1], CL_STREAM_READ, 0U, 1000U, 2U) == 0);
	sleep_ms(300);
	CHECK(send_request(fds[2], CL_STREAM_READ, 0U, 1000U, 2U) == 0);
	CHECK(send_request(fds[3], CL_STREAM_READ, 0U, 1000U, 2U) == 0);
	sleep_ms(300);

	/* A CANCEL and a new READ end the waiting one at once. */
	CHECK(send_request(fds[2], CL_STREAM_CANCEL, 0U, 0U, 2U) == 0);
	CHECK(answered_in(fds[2], 2U, ECANCELED) < PROMPT_MS);
	CHECK(send_request(fds[3], CL_STREAM_READ, 1000U, 1000U, 3U) == 0);
	CHECK(answered_in(fds[3], 2U, ECANCELED) < PROMPT_MS);

	/* A send of the user's goes on while both turns are taken. */
	CHECK(command(&stage.child, NULL, 0U, "write\t%s\tzq-sent.txt\thello", stage.place.mount) == 0);
	CHECK(wait_server_file(graph_ctrl, 0, "zq-sent.txt", 5, 5000));

	/* A waiting connection that goes away frees its place at once. */
	(void)close(fds[3]);
	start = mono_ms();
	for (;;) {
		fd = stream_connect(&stage);
		(void)send_path(fd, stage.place.mount, strlen(stage.place.mount));
		status = take_answer(fd, &answer, payload, 5000);
		(void)close(fd);
		if (status == 0 && answer.error != EMFILE)
			break;
		if (mono_ms() - start >= PROMPT_MS)
			break;
		sleep_ms(50);
	}
	CHECK(status == 0 && answer.error == EISDIR);
	CHECK(mono_ms() - start < PROMPT_MS);
	rule_none(graph_ctrl);
	for (at = 0; at < 8; at++) {
		if (at != 3)
			(void)close(fds[at]);
	}

	/* A program that takes none of its bytes does not keep a turn. */
	sleep_ms(500);
	for (at = 0; at < 3; at++)
		fds[at] = open_remote(&stage, stage.place.mount, "zq-big.bin", BIG_SIZE);
	CHECK(send_request(fds[0], CL_STREAM_READ, 0U, CL_STREAM_READ_MAX, 1U) == 0);
	CHECK(send_request(fds[1], CL_STREAM_READ, 0U, CL_STREAM_READ_MAX, 1U) == 0);
	sleep_ms(1000);
	start = mono_ms();
	CHECK(read_range(fds[2], 0U, 10U, 1U, 1U));
	CHECK(mono_ms() - start < 3000);
	for (at = 0; at < 3; at++)
		(void)close(fds[at]);
	finish(&stage);
}

/* LOOK asks the service at once whether the file is still the one opened; it is cancelled like a READ. */
static void
test_look(void)
{
	struct stage stage;
	struct cl_stream_answer answer;
	const char *mount;
	int64_t requests;
	int64_t woken;
	int64_t took;
	int google;
	int fd;

	printf("== test_look\n");
	(void)setenv("CL_STREAM_TEST_CHECK_MS", "1500", 1);
	begin(&stage, 1);
	(void)unsetenv("CL_STREAM_TEST_CHECK_MS");
	for (google = 0; google < 2; google++) {
		mount = google != 0 ? stage.google : stage.place.mount;
		fd = open_remote(&stage, mount, "zq-small.bin", SMALL_SIZE);
		CHECK(send_request(fd, CL_STREAM_LOOK, 0U, 0U, 1U) == 0);
		CHECK(take_answer(fd, &answer, payload, 20000) == 0);
		CHECK(answer.serial == 1U && answer.error == 0 && answer.length == 0U);
		CHECK(send_request(fd, CL_STREAM_LOOK, 0U, 0U, 0U) == 0);
		CHECK(take_answer(fd, &answer, payload, 20000) == 0);
		CHECK(answer.serial == 0U && answer.error == EINVAL);

		/* The service alone changes: the tree stays behind, LOOK sees it and wakes a round. */
		rule_stale(google);
		sleep_ms(600);
		put_bytes(google, google != 0 ? "update_file" : "update", "F9", "zq-small.bin", SMALL_SIZE, 5U);
		woken = marks(&stage);
		CHECK(timed_error(fd, CL_STREAM_LOOK, 0U, 2U, &took) == ESTALE);
		CHECK(marks(&stage) > woken);
		CHECK(read_error(fd, 0U, 10U, 3U) == ESTALE);
		CHECK(timed_error(fd, CL_STREAM_LOOK, 0U, 4U, &took) == ESTALE);
		(void)close(fd);
		rule_none(google != 0 ? google_ctrl : graph_ctrl);
	}

	/* A new LOOK cancels the READ before it, and a CANCEL the LOOK. */
	sleep_ms(STALE_MS);
	fd = open_remote(&stage, stage.place.mount, "zq-big.bin", BIG_SIZE);
	rule_slow(graph_ctrl, "^/dl/", SLOW_MS);
	CHECK(send_request(fd, CL_STREAM_READ, 0U, 1000U, 1U) == 0);
	sleep_ms(300);
	CHECK(send_request(fd, CL_STREAM_LOOK, 0U, 0U, 2U) == 0);
	CHECK(answered_in(fd, 1U, ECANCELED) < PROMPT_MS);
	CHECK(answered_in(fd, 2U, 0) < PROMPT_MS);
	rule_slow(graph_ctrl, "/drive/items/", SLOW_MS);
	CHECK(send_request(fd, CL_STREAM_LOOK, 0U, 0U, 3U) == 0);
	sleep_ms(300);
	CHECK(send_request(fd, CL_STREAM_CANCEL, 0U, 0U, 3U) == 0);
	CHECK(answered_in(fd, 3U, ECANCELED) < PROMPT_MS);
	rule_none(graph_ctrl);

	/* Paused, so that the service is asked by the connection alone: a LOOK counts as the look of a minute. */
	CHECK(control(stage.watch, OL_OP_PAUSE, "{}", NULL) == 0);
	CHECK(wait_phase(stage.watch, ID_A, "paused", 5000) == 1);
	sleep_ms(1600);
	requests = server_requests(graph_ctrl);
	CHECK(timed_error(fd, CL_STREAM_LOOK, 0U, 4U, &took) == 0);
	CHECK(server_requests(graph_ctrl) == requests + 1);
	CHECK(read_range(fd, 0U, 10U, 5U, 1U));
	CHECK(server_requests(graph_ctrl) == requests + 2);
	(void)close(fd);
	finish(&stage);
}

/*
 * Limits, closed connections, cancels and the account's end falling together:
 * no turn is lost, and two connections still read at once at the end.
 */
static void
test_race(void)
{
	struct stage stage;
	char path[700];
	unsigned seed;
	uint32_t serial;
	int64_t start;
	int fds[4];
	int round;
	int at;
	int what;

	printf("== test_race\n");
	(void)setenv("CL_STREAM_TEST_LIMIT_MS", "1000", 1);
	begin(&stage, 0);
	(void)unsetenv("CL_STREAM_TEST_LIMIT_MS");
	(void)snprintf(path, sizeof(path), "%s/zq-big.bin", stage.place.mount);
	seed = (unsigned)mono_ms();
	printf("race seed %u\n", seed);
	srand(seed);
	for (at = 0; at < 4; at++)
		fds[at] = -1;
	serial = 1U;
	for (round = 0; round < 200; round++) {
		/* Slow for fifty rounds, then quick for fifty. */
		if (round % 100 == 0)
			rule_slow(graph_ctrl, "^/dl/", 1500);
		else if (round % 100 == 50)
			rule_none(graph_ctrl);
		at = rand() % 4;
		if (fds[at] < 0) {
			fds[at] = stream_connect(&stage);
			(void)send_path(fds[at], path, strlen(path));
		}
		what = rand() % 10;
		if (what == 0) {
			(void)send_request(fds[at], CL_STREAM_CANCEL, 0U, 0U, serial - 1U);
		} else if (what == 1) {
			(void)close(fds[at]);
			fds[at] = -1;
		} else if (what == 2) {
			CHECK(control(stage.watch, OL_OP_HOLD, "{\"account\":\"" ID_A "\",\"use\":0}", NULL) == 0);
			sleep_ms(rand() % 20);
			CHECK(control(stage.watch, OL_OP_RELEASE, "{\"account\":\"" ID_A "\"}", NULL) == 0);
		} else if (what == 3) {
			(void)send_request(fds[at], CL_STREAM_LOOK, 0U, 0U, serial++);
		} else {
			(void)send_request(fds[at], CL_STREAM_READ, 0U, 10U, serial++);
		}
		sleep_ms(rand() % 60);
		drain(fds);
	}
	for (at = 0; at < 4; at++) {
		if (fds[at] >= 0)
			(void)close(fds[at]);
	}
	rule_none(graph_ctrl);
	sleep_ms(1500);

	/* Both turns are free: two downloads of half a second go at once. */
	fds[0] = open_remote(&stage, stage.place.mount, "zq-big.bin", BIG_SIZE);
	fds[1] = open_remote(&stage, stage.place.mount, "zq-big.bin", BIG_SIZE);
	rule_slow(graph_ctrl, "^/dl/", 500);
	start = mono_ms();
	CHECK(send_request(fds[0], CL_STREAM_READ, 0U, 10U, 1U) == 0);
	CHECK(send_request(fds[1], CL_STREAM_READ, 0U, 10U, 1U) == 0);
	CHECK(answered_in(fds[0], 1U, 0) < 20000);
	CHECK(answered_in(fds[1], 1U, 0) < 20000);
	CHECK(mono_ms() - start < 900);
	(void)close(fds[0]);
	(void)close(fds[1]);
	finish(&stage);
}
