/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The cloudsync daemon as a whole, over the kernel that is not there
 * (tests/cloud-kernel-fake.c), accountd-fake and the fake OneDrive and Google
 * Drive: what the daemon shows, what programs write into it and what reaches
 * the services, across restarts, kills, a refused mount, a pause and a
 * removal.
 *
 * The same program is the daemon (--daemon): a thread reads the programs'
 * operations from standard input, one a line, tab separated, and answers each
 * with "ok ..." or "err N".  A script of tests/cloud-run-host-test.sh starts
 * it.
 */

#include "userland/desktop/libonline/control.h"
#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/mediastorage/json.h"

#include "tests/cloud-kernel-fake.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

int cloudsync_main(int argc, char **argv);

#define ID_A		"11111111111111111111111111111111"
#define ID_B		"22222222222222222222222222222222"
#define OP_MOUNTS	(OL_OP_KIND_BASE + 2U)
#define ANSWER_MS	20000
#define LINE_ROOM	8192U
#define KILLS		20
#define FILES_MAX	128

/* One daemon run by the test: its process and the pipes of its operations. */
struct child {
	pid_t pid;
	int to;
	int from;
	char buffer[LINE_ROOM];
	size_t held;
};

/* One case's home and the daemon's account file. */
struct place {
	char home[256];
	char runtime[300];
	char sock[300];
	char accounts[300];
	char mount[300];
};

/* One file a kill test wrote and what it may hold at the service. */
struct written {
	char name[64];
	char content[64];
	char other[64];		/* a rewrite that was not answered */
	int answered;
};

static const char *self_path;
static const char *fake_acct_path;
static const char *homes_path;
static const char *ca_path;
static unsigned graph_port;
static unsigned graph_ctrl;
static unsigned google_port;
static unsigned google_ctrl;
static int failures;
static int case_number;

#define CHECK(condition)	check((condition) != 0, __LINE__, #condition)

static void check(int condition, int line, const char *text);
static int wanted(const char *only, const char *name);
static int64_t mono_ms(void);
static void sleep_ms(int milliseconds);
static char *ctrl_http(unsigned port, const char *method, const char *path, const char *body);
static void ctrl_post(unsigned port, const char *path, const char *body);
static void seed_graph(void);
static void seed_google(void);
static void cut_service(unsigned ctrl, int cut);
static int server_file(unsigned ctrl, int google, const char *name, int64_t *size);
static int wait_server_file(unsigned ctrl, int google, const char *name, int64_t size, int timeout_ms);
static int wait_server_gone(unsigned ctrl, int google, const char *name, int timeout_ms);
static int64_t server_requests(unsigned ctrl);
static void make_place(struct place *place, const char *mount_name, const char *accounts);
static void write_text(const char *path, const char *text);
static pid_t start_accountd(const struct place *place);
static void start_daemon(struct child *child, const struct place *place, const char *busy);
static int stop_daemon(struct child *child);
static void kill_daemon(struct child *child);
static void send_line(struct child *child, const char *format, ...);
static int read_answer(struct child *child, char *answer, size_t room, int timeout_ms);
static int command(struct child *child, char *answer, size_t room, const char *format, ...);
static void expect_cat(struct child *child, const char *mount, const char *name, const char *want);
static void wait_mounted(struct child *child, const char *mount);
static struct ol_watch *open_watch(const struct place *place);
static int wait_phase(struct ol_watch *watch, const char *id, const char *phase, int timeout_ms);
static int control(struct ol_watch *watch, unsigned op, const char *json, char **answer);
static int control_error(const char *json);
static void test_read_write(int google);
static void test_offline_restart(void);
static void test_kills(void);
static void check_no_extras(const struct written *files, int count);
static void test_busy_mount(void);
static void test_pause_and_place(void);
static void test_removal(void);
static void test_two_accounts(void);
static void test_rescue(void);
static void rescue_stray(const struct place *place, struct child *child, const char *file, const char *folder);
static void measure_idle(void);
static void daemon_script(void);
static void *script_thread(void *argument);
static void script_line(char *line);
static int script_write(struct userfs_session *session, const char *path, const char *text);
static int script_read(struct userfs_session *session, const char *path, char *text, size_t room);

/* Runs the daemon when told so, else the whole test. */
int
main(
	int argc,
	char **argv)
{
	const char *only;

	if (argc == 2 && strcmp(argv[1], "--daemon") == 0) {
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

	only = getenv("CLOUD_RUN_ONLY");
	if (only != NULL && strcmp(only, "measure") == 0) {
		measure_idle();
		return 0;
	}
	/* One scenario alone when CLOUD_RUN_ONLY names it. */
	if (wanted(only, "onedrive"))
		test_read_write(0);
	if (wanted(only, "google"))
		test_read_write(1);
	if (wanted(only, "offline"))
		test_offline_restart();
	if (wanted(only, "kills"))
		test_kills();
	if (wanted(only, "busy"))
		test_busy_mount();
	if (wanted(only, "pause"))
		test_pause_and_place();
	if (wanted(only, "removal"))
		test_removal();
	if (wanted(only, "two"))
		test_two_accounts();
	if (wanted(only, "rescue"))
		test_rescue();

	if (failures != 0) {
		printf("cloud-run-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("cloud-run-test: PASS\n");
	return 0;
}

/*
 * The daemon's messages, on standard error so that the test can look in them
 * for names, addresses and tokens.
 */
void
syslog(
	int priority,
	const char *format,
	...)
{
	va_list arguments;

	(void)priority;
	va_start(arguments, format);
	(void)vfprintf(stderr, format, arguments);
	va_end(arguments);
	(void)fputc('\n', stderr);
}

/* Counts a failed condition. */
static void
check(
	int condition,
	int line,
	const char *text)
{
	if (condition == 0) {
		printf("FAIL line %d: %s\n", line, text);
		failures++;
	}
}

/* 1 when a scenario is to run: all of them, or the one named. */
static int
wanted(
	const char *only,
	const char *name)
{
	return only == NULL || only[0] == '\0' || strcmp(only, name) == 0;
}

/* Milliseconds that only go forward. */
static int64_t
mono_ms(void)
{
	struct timespec now;

	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/* Sleeps. */
static void
sleep_ms(
	int milliseconds)
{
	struct timespec pause;

	pause.tv_sec = milliseconds / 1000;
	pause.tv_nsec = (long)(milliseconds % 1000) * 1000000L;
	(void)nanosleep(&pause, NULL);
}

/* One request to a fake service's control plane; the answer's body, malloc'd. */
static char *
ctrl_http(
	unsigned port,
	const char *method,
	const char *path,
	const char *body)
{
	struct sockaddr_in address;
	char request[8192];
	char *answer;
	char *grown;
	char *start;
	size_t length;
	size_t room;
	ssize_t got;
	int descriptor;

	descriptor = socket(AF_INET, SOCK_STREAM, 0);
	if (descriptor < 0)
		return NULL;
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	address.sin_port = htons((uint16_t)port);
	if (connect(descriptor, (struct sockaddr *)&address, sizeof(address)) != 0) {
		(void)close(descriptor);
		return NULL;
	}
	(void)snprintf(request, sizeof(request),
		       "%s %s HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n%s",
		       method, path, body != NULL ? strlen(body) : 0U, body != NULL ? body : "");
	(void)write(descriptor, request, strlen(request));
	room = 65536U;
	length = 0U;
	answer = malloc(room);
	while (answer != NULL) {
		if (room - length < 4096U) {
			grown = realloc(answer, room * 2U);
			if (grown == NULL)
				break;
			answer = grown;
			room *= 2U;
		}
		got = read(descriptor, answer + length, room - length - 1U);
		if (got <= 0)
			break;
		length += (size_t)got;
	}
	(void)close(descriptor);
	if (answer == NULL)
		return NULL;
	answer[length] = '\0';
	start = strstr(answer, "\r\n\r\n");
	grown = strdup(start != NULL ? start + 4 : "");
	free(answer);
	return grown;
}

/* A control request whose answer does not matter. */
static void
ctrl_post(
	unsigned port,
	const char *path,
	const char *body)
{
	char *answer;

	answer = ctrl_http(port, "POST", path, body);
	CHECK(answer != NULL);
	free(answer);
}

/* A OneDrive with two files and a folder with one. */
static void
seed_graph(void)
{
	/* The download and upload addresses carry their own proof. */
	ctrl_post(graph_ctrl, "/tokens", "{\"plain_paths\":[\"^/dl/\",\"^/up/\"]}");
	ctrl_post(graph_ctrl, "/plan", "{\"rules\":[]}");
	ctrl_post(graph_ctrl, "/change",
		  "{\"op\":\"reset\",\"items\":["
		  "{\"id\":\"F1\",\"parent\":\"R1\",\"name\":\"zq-a.txt\",\"content\":\"alpha\"},"
		  "{\"id\":\"F2\",\"parent\":\"R1\",\"name\":\"zq-b.txt\",\"content\":\"beta\"},"
		  "{\"id\":\"D1\",\"parent\":\"R1\",\"name\":\"zq-sub\",\"kind\":\"folder\"},"
		  "{\"id\":\"F3\",\"parent\":\"D1\",\"name\":\"zq-c.txt\",\"content\":\"charlie\"}]}");
	ctrl_post(graph_ctrl, "/reset", "{}");
}

/* The same in a Google Drive. */
static void
seed_google(void)
{
	/* An upload's session address carries its own proof. */
	ctrl_post(google_ctrl, "/tokens", "{\"plain_paths\":[\"^/upload/drive/v3/files\"]}");
	ctrl_post(google_ctrl, "/plan", "{\"rules\":[]}");
	ctrl_post(google_ctrl, "/change", "{\"op\":\"reset\"}");
	ctrl_post(google_ctrl, "/change", "{\"op\":\"put_file\",\"id\":\"F1\",\"parent\":\"0AR\",\"name\":\"zq-a.txt\",\"content\":\"alpha\"}");
	ctrl_post(google_ctrl, "/change", "{\"op\":\"put_file\",\"id\":\"F2\",\"parent\":\"0AR\",\"name\":\"zq-b.txt\",\"content\":\"beta\"}");
	ctrl_post(google_ctrl, "/change", "{\"op\":\"mkdir\",\"id\":\"D1\",\"parent\":\"0AR\",\"name\":\"zq-sub\"}");
	ctrl_post(google_ctrl, "/change", "{\"op\":\"put_file\",\"id\":\"F3\",\"parent\":\"D1\",\"name\":\"zq-c.txt\",\"content\":\"charlie\"}");
	ctrl_post(google_ctrl, "/reset", "{}");
}

/* Makes a service unreachable, or reachable again. */
static void
cut_service(
	unsigned port,
	int cut)
{
	if (cut != 0)
		ctrl_post(port, "/plan", "{\"rules\":[{\"method\":\".*\",\"path\":\".*\",\"count\":null,\"do\":{\"cut_before\":true}}]}");
	else
		ctrl_post(port, "/plan", "{\"rules\":[]}");
}

/*
 * How many live files of a name the service holds; size is one's size.  -1
 * when the service did not answer.
 */
static int
server_file(
	unsigned ctrl,
	int google,
	const char *name,
	int64_t *size)
{
	struct mj_value *root;
	struct mj_value *items;
	struct mj_value *item;
	const char *found;
	char *text;
	int64_t length;
	int gone;
	int trashed;
	int count;

	text = ctrl_http(ctrl, "GET", "/data", NULL);
	if (text == NULL)
		return -1;
	root = NULL;
	if (ol_json_parse(text, strlen(text), &root) != 0) {
		free(text);
		return -1;
	}
	free(text);
	items = ol_json_object(root, "items");
	count = 0;
	for (item = items != NULL ? items->child : NULL; item != NULL; item = item->next) {
		found = ol_json_text(item, "name");
		if (found == NULL || strcmp(found, name) != 0)
			continue;
		gone = 0;
		trashed = 0;
		length = -1;
		if (google != 0) {
			(void)ol_json_boolean(item, "removed", &gone);
			(void)ol_json_boolean(item, "effective_trashed", &trashed);
			(void)ol_json_integer(item, "content_length", &length);
		} else {
			(void)ol_json_boolean(item, "deleted", &gone);
			(void)ol_json_integer(item, "size", &length);
		}
		if (gone != 0 || trashed != 0)
			continue;
		if (size != NULL)
			*size = length;
		count++;
	}
	mj_free(root);
	return count;
}

/* Waits until the service holds one live file of the name and size. */
static int
wait_server_file(
	unsigned ctrl,
	int google,
	const char *name,
	int64_t size,
	int timeout_ms)
{
	int64_t deadline;
	int64_t found;
	int count;

	deadline = mono_ms() + timeout_ms;
	for (;;) {
		found = -1;
		count = server_file(ctrl, google, name, &found);
		if (count == 1 && found == size)
			return 1;
		if (mono_ms() >= deadline)
			return 0;
		sleep_ms(50);
	}
}

/* Waits until the service holds no live file of the name. */
static int
wait_server_gone(
	unsigned ctrl,
	int google,
	const char *name,
	int timeout_ms)
{
	int64_t deadline;
	int count;

	deadline = mono_ms() + timeout_ms;
	for (;;) {
		count = server_file(ctrl, google, name, NULL);
		if (count == 0)
			return 1;
		if (mono_ms() >= deadline)
			return 0;
		sleep_ms(50);
	}
}

/* How many requests a service has had since its last reset. */
static int64_t
server_requests(
	unsigned ctrl)
{
	struct mj_value *root;
	char *text;
	int64_t total;

	text = ctrl_http(ctrl, "GET", "/stats", NULL);
	if (text == NULL)
		return -1;
	root = NULL;
	total = -1;
	if (ol_json_parse(text, strlen(text), &root) == 0) {
		(void)ol_json_integer(root, "total_requests", &total);
		mj_free(root);
	}
	free(text);
	return total;
}

/* Makes the home of a case with its accounts file. */
static void
make_place(
	struct place *place,
	const char *mount_name,
	const char *accounts)
{
	case_number++;
	(void)snprintf(place->home, sizeof(place->home), "%s/%d", homes_path, case_number);
	CHECK(mkdir(place->home, 0700) == 0);
	(void)snprintf(place->runtime, sizeof(place->runtime), "%s/rt", place->home);
	CHECK(mkdir(place->runtime, 0700) == 0);
	(void)snprintf(place->sock, sizeof(place->sock), "%s/acct.sock", place->home);
	(void)snprintf(place->accounts, sizeof(place->accounts), "%s/accts.txt", place->home);
	(void)snprintf(place->mount, sizeof(place->mount), "%s/%s", place->home, mount_name);
	write_text(place->accounts, accounts);
}

/* Writes a whole small file. */
static void
write_text(
	const char *path,
	const char *text)
{
	FILE *file;

	file = fopen(path, "w");
	CHECK(file != NULL);
	if (file == NULL)
		return;
	(void)fputs(text, file);
	(void)fclose(file);
}

/* Starts accountd-fake for a case; it stops with stop_accountd's signal. */
static pid_t
start_accountd(
	const struct place *place)
{
	struct stat status;
	pid_t pid;
	int tries;

	pid = fork();
	if (pid == 0) {
		execl(fake_acct_path, fake_acct_path, "-s", place->sock, "-f", place->accounts, (char *)NULL);
		_exit(127);
	}
	CHECK(pid > 0);
	for (tries = 0; tries < 200; tries++) {
		if (stat(place->sock, &status) == 0)
			break;
		sleep_ms(10);
	}
	return pid;
}

/* Starts the daemon of a case with its pipes; busy: how many mounts to refuse. */
static void
start_daemon(
	struct child *child,
	const struct place *place,
	const char *busy)
{
	int to[2];
	int from[2];
	char base[128];

	memset(child, 0, sizeof(*child));
	CHECK(pipe(to) == 0 && pipe(from) == 0);
	child->pid = fork();
	if (child->pid == 0) {
		(void)dup2(to[0], 0);
		(void)dup2(from[1], 1);
		(void)close(to[0]);
		(void)close(to[1]);
		(void)close(from[0]);
		(void)close(from[1]);
		(void)setenv("HOME", place->home, 1);
		(void)setenv("XDG_RUNTIME_DIR", place->runtime, 1);
		(void)setenv("KL_ACCOUNTD_SOCKET", place->sock, 1);
		(void)setenv("CLOUDSYNC_CA", ca_path, 1);
		(void)snprintf(base, sizeof(base), "https://127.0.0.1:%u/v1.0", graph_port);
		(void)setenv("CLOUDSYNC_GRAPH_BASE", base, 1);
		(void)snprintf(base, sizeof(base), "https://127.0.0.1:%u", google_port);
		(void)setenv("CLOUDSYNC_GOOGLE_BASE", base, 1);
		if (busy != NULL)
			(void)setenv("CLOUD_RUN_BUSY", busy, 1);
		(void)unsetenv("WAYLAND_DISPLAY");
		(void)unsetenv("WAYLAND_SOCKET");
		execl(self_path, self_path, "--daemon", (char *)NULL);
		_exit(127);
	}
	CHECK(child->pid > 0);
	(void)close(to[0]);
	(void)close(from[1]);
	(void)fcntl(to[1], F_SETFD, FD_CLOEXEC);
	(void)fcntl(from[0], F_SETFD, FD_CLOEXEC);
	child->to = to[1];
	child->from = from[0];
}

/*
 * Ends a daemon with SIGTERM: it must be gone within 3 s with a status of its
 * own (0, 75 or 76).  Returns that status.
 */
static int
stop_daemon(
	struct child *child)
{
	int64_t start;
	int status;
	pid_t ended;

	start = mono_ms();
	(void)kill(child->pid, SIGTERM);
	ended = 0;
	status = 0;
	while (ended == 0 && mono_ms() - start < 10000) {
		ended = waitpid(child->pid, &status, WNOHANG);
		if (ended == 0)
			sleep_ms(20);
	}
	CHECK(ended == child->pid);
	CHECK(mono_ms() - start < 3000);
	if (ended != child->pid) {
		(void)kill(child->pid, SIGKILL);
		(void)waitpid(child->pid, &status, 0);
	}
	CHECK(WIFEXITED(status) && (WEXITSTATUS(status) == 0 || WEXITSTATUS(status) == 75 || WEXITSTATUS(status) == 76));
	(void)close(child->to);
	(void)close(child->from);
	child->pid = 0;
	return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

/* Kills a daemon where it is; its answers already sent can still be read. */
static void
kill_daemon(
	struct child *child)
{
	int status;

	(void)kill(child->pid, SIGKILL);
	(void)waitpid(child->pid, &status, 0);
	(void)close(child->to);
	child->pid = 0;
}

/* Sends one operation line. */
static void
send_line(
	struct child *child,
	const char *format,
	...)
{
	va_list arguments;
	char line[LINE_ROOM];
	int length;

	va_start(arguments, format);
	length = vsnprintf(line, sizeof(line) - 1U, format, arguments);
	va_end(arguments);
	line[length] = '\n';
	(void)write(child->to, line, (size_t)length + 1U);
}

/* Reads one answer line: 0 ok, N "err N", -1 none in time or the daemon gone. */
static int
read_answer(
	struct child *child,
	char *answer,
	size_t room,
	int timeout_ms)
{
	struct pollfd polled;
	int64_t deadline;
	char *end;
	ssize_t got;
	size_t length;

	deadline = mono_ms() + timeout_ms;
	for (;;) {
		end = memchr(child->buffer, '\n', child->held);
		if (end != NULL)
			break;
		polled.fd = child->from;
		polled.events = POLLIN;
		polled.revents = 0;
		if (mono_ms() >= deadline)
			return -1;
		if (poll(&polled, 1U, 100) <= 0)
			continue;
		got = read(child->from, child->buffer + child->held, sizeof(child->buffer) - child->held);
		if (got <= 0)
			return -1;
		child->held += (size_t)got;
	}
	*end = '\0';
	length = (size_t)(end - child->buffer) + 1U;
	if (strncmp(child->buffer, "ok", 2) == 0) {
		(void)snprintf(answer, room, "%s", child->buffer[2] == ' ' ? child->buffer + 3 : "");
		memmove(child->buffer, child->buffer + length, child->held - length);
		child->held -= length;
		return 0;
	}
	got = atoi(child->buffer + 4);
	memmove(child->buffer, child->buffer + length, child->held - length);
	child->held -= length;
	if (answer != NULL && room > 0U)
		answer[0] = '\0';
	return got > 0 ? (int)got : -1;
}

/* One operation and its answer. */
static int
command(
	struct child *child,
	char *answer,
	size_t room,
	const char *format,
	...)
{
	va_list arguments;
	char line[LINE_ROOM];
	char ignored[LINE_ROOM];

	va_start(arguments, format);
	(void)vsnprintf(line, sizeof(line), format, arguments);
	va_end(arguments);
	send_line(child, "%s", line);
	if (answer == NULL) {
		answer = ignored;
		room = sizeof(ignored);
	}
	return read_answer(child, answer, room, ANSWER_MS);
}

/* Reads a file through the mount and compares it. */
static void
expect_cat(
	struct child *child,
	const char *mount,
	const char *name,
	const char *want)
{
	char answer[LINE_ROOM];
	int64_t deadline;
	int error;

	/* A file the service just told of may not be in the tree yet. */
	deadline = mono_ms() + 10000;
	for (;;) {
		error = command(child, answer, sizeof(answer), "cat\t%s\t%s", mount, name);
		if ((error == 0 && strcmp(answer, want) == 0) || mono_ms() >= deadline)
			break;
		sleep_ms(50);
	}
	if (error != 0 || strcmp(answer, want) != 0)
		printf("cat: error %d, got %zu bytes, want %zu\n", error, strlen(answer), strlen(want));
	CHECK(error == 0 && strcmp(answer, want) == 0);
}

/* Waits until the daemon has mounted a directory. */
static void
wait_mounted(
	struct child *child,
	const char *mount)
{
	CHECK(command(child, NULL, 0U, "wait\t%s", mount) == 0);
}

/* Watches the daemon of a case's home. */
static struct ol_watch *
open_watch(
	const struct place *place)
{
	const char *kinds[1] = { "cloud" };
	struct ol_watch *watch;

	(void)setenv("HOME", place->home, 1);
	watch = NULL;
	CHECK(ol_watch_open(kinds, 1U, "test", NULL, NULL, &watch) == 0);
	return watch;
}

/* Waits until an account is in a phase. */
static int
wait_phase(
	struct ol_watch *watch,
	const char *id,
	const char *phase,
	int timeout_ms)
{
	struct ol_status status;
	int64_t deadline;
	size_t at;

	deadline = mono_ms() + timeout_ms;
	for (;;) {
		(void)ol_watch_get(watch, 0U, &status);
		for (at = 0; status.running != 0 && at < status.count; at++) {
			if (strcmp(status.accounts[at].id, id) == 0 && strcmp(status.accounts[at].phase, phase) == 0)
				return 1;
		}
		if (mono_ms() >= deadline)
			return 0;
		sleep_ms(10);
	}
}

/* One control request; its answer's error, or -1 with no answer. */
static int
control(
	struct ol_watch *watch,
	unsigned op,
	const char *json,
	char **answer)
{
	uint32_t request;
	uint32_t taken;
	int64_t deadline;
	size_t kind;
	char *text;
	int error;

	request = 0U;
	deadline = mono_ms() + 10000;
	while (ol_watch_send(watch, 0U, op, json, &request) != 0) {
		if (mono_ms() >= deadline)
			return -1;
		sleep_ms(20);
	}
	for (;;) {
		while (ol_watch_answer(watch, &kind, &taken, &text) != 0) {
			if (taken == request) {
				error = control_error(text);
				if (answer != NULL)
					*answer = text;
				else
					free(text);
				return error;
			}
			free(text);
		}
		if (mono_ms() >= deadline)
			return -1;
		sleep_ms(10);
	}
}

/* The "error" of an answer; 0 when it has none. */
static int
control_error(
	const char *json)
{
	struct mj_value *root;
	int64_t error;

	if (json == NULL)
		return -1;
	root = NULL;
	if (ol_json_parse(json, strlen(json), &root) != 0)
		return -1;
	error = 0;
	(void)ol_json_integer(root, "error", &error);
	mj_free(root);
	return (int)error;
}

/* The mounts answer must name the mount with its service. */
static void
expect_mount(
	struct ol_watch *watch,
	const char *id,
	const char *service,
	const char *mount)
{
	struct mj_value *root;
	struct mj_value *array;
	struct mj_value *entry;
	const char *found_id;
	const char *found_service;
	const char *found_path;
	char *answer;
	int64_t deadline;
	int found;

	deadline = mono_ms() + 10000;
	found = 0;
	while (found == 0 && mono_ms() < deadline) {
		answer = NULL;
		if (control(watch, OP_MOUNTS, "{}", &answer) == 0 && answer != NULL) {
			root = NULL;
			if (ol_json_parse(answer, strlen(answer), &root) == 0) {
				array = ol_json_array(root, "mounts");
				for (entry = array != NULL ? array->child : NULL; entry != NULL; entry = entry->next) {
					found_id = ol_json_text(entry, "account");
					found_service = ol_json_text(entry, "service");
					found_path = ol_json_text(entry, "path");
					if (found_id != NULL && found_service != NULL && found_path != NULL &&
					    strcmp(found_id, id) == 0 && strcmp(found_service, service) == 0 &&
					    strcmp(found_path, mount) == 0)
						found = 1;
				}
				mj_free(root);
			}
		}
		free(answer);
		if (found == 0)
			sleep_ms(20);
	}
	CHECK(found == 1);
}

/* Reads, writes and removals through the mount reach the service and back. */
static void
test_read_write(
	int google)
{
	struct place place;
	struct child child;
	struct child second;
	struct place fresh;
	struct ol_watch *watch;
	const char *service;
	char accounts[256];
	char answer[LINE_ROOM];
	pid_t accountd;
	pid_t other;
	unsigned ctrl;
	int64_t start;

	printf("== test_read_write %s\n", google != 0 ? "google" : "onedrive");
	service = google != 0 ? "Google Drive" : "OneDrive";
	ctrl = google != 0 ? google_ctrl : graph_ctrl;
	if (google != 0)
		seed_google();
	else
		seed_graph();
	(void)snprintf(accounts, sizeof(accounts), ID_A "\t%d\t4\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n", google != 0 ? 3 : 1);
	make_place(&place, service, accounts);
	accountd = start_accountd(&place);
	start = mono_ms();
	start_daemon(&child, &place, NULL);
	watch = open_watch(&place);
	expect_mount(watch, ID_A, service, place.mount);
	printf("mounted after %lld ms\n", (long long)(mono_ms() - start));
	wait_mounted(&child, place.mount);

	/* What is at the service. */
	CHECK(command(&child, answer, sizeof(answer), "list\t%s\t", place.mount) == 0);
	CHECK(strcmp(answer, "zq-a.txt,zq-b.txt,zq-sub") == 0);
	expect_cat(&child, place.mount, "zq-a.txt", "alpha");
	expect_cat(&child, place.mount, "zq-sub/zq-c.txt", "charlie");
	CHECK(command(&child, answer, sizeof(answer), "space\t%s", place.mount) == 0);
	CHECK(strcmp(answer, "0") != 0);

	/* Made, rewritten and removed. */
	CHECK(command(&child, NULL, 0U, "write\t%s\tzq-new.txt\tnew text", place.mount) == 0);
	CHECK(command(&child, NULL, 0U, "write\t%s\tzq-a.txt\tchanged", place.mount) == 0);
	CHECK(command(&child, NULL, 0U, "rm\t%s\tzq-b.txt", place.mount) == 0);
	CHECK(command(&child, NULL, 0U, "mkdir\t%s\tzq-dir", place.mount) == 0);
	CHECK(command(&child, NULL, 0U, "write\t%s\tzq-dir/zq-in.txt\tinside", place.mount) == 0);
	CHECK(wait_server_file(ctrl, google, "zq-new.txt", 8, 20000) == 1);
	CHECK(wait_server_file(ctrl, google, "zq-a.txt", 7, 20000) == 1);
	CHECK(wait_server_gone(ctrl, google, "zq-b.txt", 20000) == 1);
	CHECK(wait_server_file(ctrl, google, "zq-in.txt", 6, 20000) == 1);
	CHECK(wait_phase(watch, ID_A, "idle", 10000) == 1);
	ol_watch_close(watch);
	stop_daemon(&child);
	(void)kill(accountd, SIGTERM);
	(void)waitpid(accountd, NULL, 0);

	/* A home that saw none of it reads the same from the service. */
	make_place(&fresh, service, accounts);
	other = start_accountd(&fresh);
	start_daemon(&second, &fresh, NULL);
	wait_mounted(&second, fresh.mount);
	expect_cat(&second, fresh.mount, "zq-new.txt", "new text");
	expect_cat(&second, fresh.mount, "zq-a.txt", "changed");
	expect_cat(&second, fresh.mount, "zq-dir/zq-in.txt", "inside");
	stop_daemon(&second);
	(void)kill(other, SIGTERM);
	(void)waitpid(other, NULL, 0);
}

/* Written while the service is away, read after a restart, then sent once. */
static void
test_offline_restart(void)
{
	struct place place;
	struct child child;
	char name[64];
	char content[64];
	pid_t accountd;
	int i;

	printf("== test_offline_restart\n");
	seed_graph();
	make_place(&place, "OneDrive", ID_A "\t1\t4\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	accountd = start_accountd(&place);
	start_daemon(&child, &place, NULL);
	wait_mounted(&child, place.mount);
	expect_cat(&child, place.mount, "zq-a.txt", "alpha");

	cut_service(graph_ctrl, 1);
	for (i = 0; i < 5; i++) {
		(void)snprintf(name, sizeof(name), "zq-off%d.txt", i);
		(void)snprintf(content, sizeof(content), "offline %d", i);
		CHECK(command(&child, NULL, 0U, "write\t%s\t%s\t%s", place.mount, name, content) == 0);
	}
	stop_daemon(&child);

	/* The list is there at once, and what was written is read. */
	start_daemon(&child, &place, NULL);
	wait_mounted(&child, place.mount);
	expect_cat(&child, place.mount, "zq-off3.txt", "offline 3");
	expect_cat(&child, place.mount, "zq-a.txt", "alpha");

	cut_service(graph_ctrl, 0);
	for (i = 0; i < 5; i++) {
		(void)snprintf(name, sizeof(name), "zq-off%d.txt", i);
		CHECK(wait_server_file(graph_ctrl, 0, name, 9, 30000) == 1);
	}
	sleep_ms(300);
	for (i = 0; i < 5; i++) {
		(void)snprintf(name, sizeof(name), "zq-off%d.txt", i);
		CHECK(server_file(graph_ctrl, 0, name, NULL) == 1);
	}
	stop_daemon(&child);
	(void)kill(accountd, SIGTERM);
	(void)waitpid(accountd, NULL, 0);
}

/*
 * Twenty kills while files are written, sent and just closed: every write the
 * daemon answered arrives with its bytes.
 */
static void
test_kills(void)
{
	static struct written files[FILES_MAX];
	struct place place;
	struct place fresh;
	struct child child;
	struct child second;
	struct ol_watch *watch;
	char answer[LINE_ROOM];
	pid_t accountd;
	pid_t other;
	int count;
	int sent_first;
	int rewritten;
	int round;
	int i;
	int error;

	printf("== test_kills\n");
	seed_graph();
	make_place(&place, "OneDrive", ID_A "\t1\t4\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	accountd = start_accountd(&place);
	count = 0;
	srand(12345);
	for (round = 0; round < KILLS; round++) {
		start_daemon(&child, &place, NULL);
		wait_mounted(&child, place.mount);

		/* One file answered, then one more and sometimes a rewrite, then the kill. */
		sent_first = count;
		(void)snprintf(files[count].name, sizeof(files[count].name), "zq-k%02d-0.txt", round);
		(void)snprintf(files[count].content, sizeof(files[count].content), "first %d", round);
		error = command(&child, NULL, 0U, "write\t%s\t%s\t%s", place.mount, files[count].name, files[count].content);
		CHECK(error == 0);
		files[count].answered = error == 0;
		count++;
		rewritten = -1;
		if (round % 4 == 3 && sent_first >= 2) {
			rewritten = rand() % sent_first;
			(void)snprintf(files[rewritten].other, sizeof(files[rewritten].other), "rewritten %d", round);
		}
		(void)snprintf(files[count].name, sizeof(files[count].name), "zq-k%02d-1.txt", round);
		(void)snprintf(files[count].content, sizeof(files[count].content), "second %d", round);
		files[count].answered = 0;
		sleep_ms(rand() % 300);
		send_line(&child, "write\t%s\t%s\t%s", place.mount, files[count].name, files[count].content);
		if (rewritten >= 0)
			send_line(&child, "write\t%s\t%s\t%s", place.mount, files[rewritten].name, files[rewritten].other);
		sleep_ms(rand() % 40);
		kill_daemon(&child);
		error = read_answer(&child, answer, sizeof(answer), 2000);
		if (error == 0) {
			files[count].answered = 1;
			if (rewritten >= 0 && read_answer(&child, answer, sizeof(answer), 2000) == 0) {
				memcpy(files[rewritten].content, files[rewritten].other, sizeof(files[rewritten].content));
				files[rewritten].other[0] = '\0';
			}
		}
		(void)close(child.from);
		count++;
	}

	/* A last run delivers what is left. */
	start_daemon(&child, &place, NULL);
	wait_mounted(&child, place.mount);
	for (i = 0; i < count; i++) {
		if (files[i].answered == 0 || files[i].other[0] != '\0')
			continue;
		if (wait_server_file(graph_ctrl, 0, files[i].name, (int64_t)strlen(files[i].content), 60000) != 1)
			printf("kill file %d did not arrive\n", i);
		CHECK(wait_server_file(graph_ctrl, 0, files[i].name, (int64_t)strlen(files[i].content), 1000) == 1);
	}
	watch = open_watch(&place);
	CHECK(wait_phase(watch, ID_A, "idle", 60000) == 1);
	ol_watch_close(watch);
	check_no_extras(files, count);
	stop_daemon(&child);
	(void)kill(accountd, SIGTERM);
	(void)waitpid(accountd, NULL, 0);

	/* The bytes, from a home that saw none of it. */
	make_place(&fresh, "OneDrive", ID_A "\t1\t4\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	other = start_accountd(&fresh);
	start_daemon(&second, &fresh, NULL);
	wait_mounted(&second, fresh.mount);
	for (i = 0; i < count; i++) {
		if (files[i].answered == 0)
			continue;
		if (files[i].other[0] == '\0') {
			expect_cat(&second, fresh.mount, files[i].name, files[i].content);
			continue;
		}

		/* A rewrite that was not answered may or may not have been kept. */
		sleep_ms(100);
		error = command(&second, answer, sizeof(answer), "cat\t%s\t%s", fresh.mount, files[i].name);
		CHECK(error == 0 && (strcmp(answer, files[i].content) == 0 || strcmp(answer, files[i].other) == 0));
	}
	stop_daemon(&second);
	(void)kill(other, SIGTERM);
	(void)waitpid(other, NULL, 0);
}

/*
 * After the kills the service holds no file twice, and none but those written
 * and the copies the daemon names for a conflict or a recovery.
 */
static void
check_no_extras(
	const struct written *files,
	int count)
{
	struct mj_value *root;
	struct mj_value *items;
	struct mj_value *item;
	const char *found;
	char *text;
	int gone;
	int matches;
	int copies;
	int i;

	text = ctrl_http(graph_ctrl, "GET", "/data", NULL);
	CHECK(text != NULL);
	if (text == NULL)
		return;
	root = NULL;
	CHECK(ol_json_parse(text, strlen(text), &root) == 0);
	free(text);
	if (root == NULL)
		return;
	items = ol_json_object(root, "items");
	copies = 0;
	for (item = items != NULL ? items->child : NULL; item != NULL; item = item->next) {
		found = ol_json_text(item, "name");
		gone = 0;
		(void)ol_json_boolean(item, "deleted", &gone);
		if (found == NULL || gone != 0 || strncmp(found, "zq-k", 4) != 0)
			continue;
		if (strstr(found, "\xe7\xab\xb6\xe5\x90\x88") != NULL || strstr(found, "\xe5\xbe\xa9\xe5\x85\x83") != NULL) {
			copies++;
			continue;
		}
		matches = 0;
		for (i = 0; i < count; i++) {
			if (strcmp(files[i].name, found) == 0)
				matches++;
		}
		CHECK(matches == 1);
		CHECK(server_file(graph_ctrl, 0, found, NULL) == 1);
	}
	mj_free(root);
	printf("conflict or recovery copies after the kills: %d\n", copies);
}

/* A digest of the table's keys of one prefix, and of the files of a folder. */
static unsigned long long
digest_bytes(
	unsigned long long digest,
	const void *bytes,
	size_t length)
{
	const unsigned char *at;
	size_t i;

	at = bytes;
	for (i = 0; i < length; i++)
		digest = (digest ^ at[i]) * 1099511628211ULL;
	return digest;
}

/* What a refused mount must leave as it was: k/ of the table, edit/ and cache/. */
static unsigned long long
account_digest(
	const struct place *place,
	int *files)
{
	struct ol_db *db;
	struct dirent *entry;
	DIR *directory;
	FILE *file;
	char account[400];
	char path[800];
	char key[OL_DB_KEY_MAX + 1U];
	char cursor[OL_DB_KEY_MAX + 1U];
	char bytes[4096];
	const char *folders[2] = { "edit", "cache" };
	void *value;
	size_t length;
	size_t got;
	unsigned long long digest;
	int has_cursor;
	int i;

	digest = 1469598103934665603ULL;
	*files = 0;
	(void)snprintf(account, sizeof(account), "%s/.local/share/keiland/cloud/" ID_A, place->home);
	(void)snprintf(path, sizeof(path), "%s/data.db", account);
	db = NULL;
	CHECK(ol_db_open(path, 0U, &db, NULL) == 0);
	has_cursor = 0;
	while (db != NULL && ol_db_next(db, "k/", has_cursor != 0 ? cursor : NULL, key, sizeof(key)) == 0) {
		digest = digest_bytes(digest, key, strlen(key));
		value = NULL;
		length = 0U;
		if (ol_db_get(db, key, &value, &length) == 0)
			digest = digest_bytes(digest, value, length);
		free(value);
		(void)snprintf(cursor, sizeof(cursor), "%s", key);
		has_cursor = 1;
	}
	ol_db_close(db);
	for (i = 0; i < 2; i++) {
		(void)snprintf(path, sizeof(path), "%s/%s", account, folders[i]);
		directory = opendir(path);
		if (directory == NULL)
			continue;
		while ((entry = readdir(directory)) != NULL) {
			if (entry->d_name[0] == '.')
				continue;
			(*files)++;
			digest = digest_bytes(digest, entry->d_name, strlen(entry->d_name));
			(void)snprintf(path, sizeof(path), "%s/%s/%s", account, folders[i], entry->d_name);
			file = fopen(path, "r");
			if (file == NULL)
				continue;
			while ((got = fread(bytes, 1U, sizeof(bytes), file)) > 0U)
				digest = digest_bytes(digest, bytes, got);
			(void)fclose(file);
		}
		(void)closedir(directory);
	}
	return digest;
}

/* A mount refused twice leaves the store and the table as they were. */
static void
test_busy_mount(void)
{
	struct place place;
	struct child child;
	struct ol_watch *watch;
	unsigned long long before;
	unsigned long long after;
	int files;
	int files_after;
	pid_t accountd;

	printf("== test_busy_mount\n");
	seed_graph();
	make_place(&place, "OneDrive", ID_A "\t1\t4\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	accountd = start_accountd(&place);
	start_daemon(&child, &place, NULL);
	wait_mounted(&child, place.mount);
	expect_cat(&child, place.mount, "zq-a.txt", "alpha");
	cut_service(graph_ctrl, 1);
	CHECK(command(&child, NULL, 0U, "write\t%s\tzq-keep.txt\tkept bytes", place.mount) == 0);
	sleep_ms(300);
	stop_daemon(&child);
	before = account_digest(&place, &files);
	CHECK(files > 0);

	/* The first begin of the next daemon and its first retry are refused. */
	start_daemon(&child, &place, "2");
	watch = open_watch(&place);
	CHECK(wait_phase(watch, ID_A, "broken", 10000) == 1);
	after = account_digest(&place, &files_after);
	CHECK(before == after && files == files_after);

	/* Then it mounts, and the file arrives. */
	wait_mounted(&child, place.mount);
	expect_cat(&child, place.mount, "zq-keep.txt", "kept bytes");
	cut_service(graph_ctrl, 0);
	CHECK(wait_server_file(graph_ctrl, 0, "zq-keep.txt", 10, 30000) == 1);
	ol_watch_close(watch);
	stop_daemon(&child);
	(void)kill(accountd, SIGTERM);
	(void)waitpid(accountd, NULL, 0);
}

/* A pause holds the writes, not the reading; a file at the mount's name stays. */
static void
test_pause_and_place(void)
{
	struct place place;
	struct child child;
	struct ol_watch *watch;
	struct stat status;
	char path[600];
	char second[600];
	char text[32];
	FILE *file;
	pid_t accountd;

	printf("== test_pause_and_place\n");
	seed_graph();
	make_place(&place, "OneDrive 2", ID_A "\t1\t4\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	(void)snprintf(path, sizeof(path), "%s/OneDrive", place.home);
	write_text(path, "mine");
	accountd = start_accountd(&place);
	start_daemon(&child, &place, NULL);
	watch = open_watch(&place);
	expect_mount(watch, ID_A, "OneDrive", place.mount);
	wait_mounted(&child, place.mount);
	CHECK(stat(path, &status) == 0 && S_ISREG(status.st_mode));
	memset(text, 0, sizeof(text));
	file = fopen(path, "r");
	CHECK(file != NULL);
	if (file != NULL) {
		(void)fread(text, 1U, sizeof(text) - 1U, file);
		(void)fclose(file);
	}
	CHECK(strcmp(text, "mine") == 0);

	CHECK(control(watch, OL_OP_PAUSE, "{}", NULL) == 0);
	CHECK(wait_phase(watch, ID_A, "paused", 5000) == 1);
	CHECK(command(&child, NULL, 0U, "write\t%s\tzq-p.txt\tpaused", place.mount) == 0);
	expect_cat(&child, place.mount, "zq-b.txt", "beta");
	sleep_ms(1500);
	CHECK(server_file(graph_ctrl, 0, "zq-p.txt", NULL) == 0);
	CHECK(control(watch, OL_OP_RESUME, "{}", NULL) == 0);
	CHECK(wait_server_file(graph_ctrl, 0, "zq-p.txt", 6, 30000) == 1);
	(void)snprintf(second, sizeof(second), "%s/.local/share/keiland/cloud/" ID_A "/data.db", place.home);
	CHECK(stat(second, &status) == 0);
	ol_watch_close(watch);
	stop_daemon(&child);
	(void)kill(accountd, SIGTERM);
	(void)waitpid(accountd, NULL, 0);
}

/* An account with unsent changes is not forgotten; one without is. */
static void
test_removal(void)
{
	struct place place;
	struct child child;
	struct ol_watch *watch;
	struct stat status;
	struct mj_value *root;
	char account[600];
	char request[256];
	char *answer;
	int64_t through;
	int64_t deadline;
	pid_t accountd;
	int error;

	printf("== test_removal\n");
	seed_graph();
	make_place(&place, "OneDrive", ID_A "\t1\t4\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	accountd = start_accountd(&place);
	start_daemon(&child, &place, NULL);
	watch = open_watch(&place);
	wait_mounted(&child, place.mount);
	expect_cat(&child, place.mount, "zq-a.txt", "alpha");
	(void)snprintf(account, sizeof(account), "%s/.local/share/keiland/cloud/" ID_A, place.home);

	cut_service(graph_ctrl, 1);
	CHECK(command(&child, NULL, 0U, "write\t%s\tzq-u.txt\tunsent", place.mount) == 0);
	sleep_ms(300);
	CHECK(control(watch, OL_OP_HOLD, "{\"account\":\"" ID_A "\",\"use\":0}", NULL) == 0);
	answer = NULL;
	CHECK(control(watch, OL_OP_UNSENT, "{\"account\":\"" ID_A "\"}", &answer) == 0);
	through = -1;
	root = NULL;
	if (answer != NULL && ol_json_parse(answer, strlen(answer), &root) == 0) {
		(void)ol_json_integer(root, "through", &through);
		mj_free(root);
	}
	free(answer);
	(void)snprintf(request, sizeof(request), "{\"account\":\"" ID_A "\",\"through\":%lld,\"stay\":\"\"}", (long long)through);
	CHECK(control(watch, OL_OP_FORGET, request, NULL) == EBUSY);
	CHECK(stat(account, &status) == 0);
	CHECK(control(watch, OL_OP_RELEASE, "{\"account\":\"" ID_A "\"}", NULL) == 0);

	/* Sent, then nothing is only here and the account may go. */
	cut_service(graph_ctrl, 0);
	CHECK(wait_server_file(graph_ctrl, 0, "zq-u.txt", 6, 30000) == 1);
	deadline = mono_ms() + 20000;
	for (;;) {
		CHECK(control(watch, OL_OP_HOLD, "{\"account\":\"" ID_A "\",\"use\":0}", NULL) == 0);
		answer = NULL;
		CHECK(control(watch, OL_OP_UNSENT, "{\"account\":\"" ID_A "\"}", &answer) == 0);
		through = -1;
		root = NULL;
		if (answer != NULL && ol_json_parse(answer, strlen(answer), &root) == 0) {
			(void)ol_json_integer(root, "through", &through);
			mj_free(root);
		}
		free(answer);
		(void)snprintf(request, sizeof(request), "{\"account\":\"" ID_A "\",\"through\":%lld,\"stay\":\"\"}", (long long)through);
		error = control(watch, OL_OP_FORGET, request, NULL);
		if (error == 0 || mono_ms() >= deadline)
			break;
		CHECK(control(watch, OL_OP_RELEASE, "{\"account\":\"" ID_A "\"}", NULL) == 0);
		sleep_ms(300);
	}
	CHECK(error == 0);
	write_text(place.accounts, "");
	(void)kill(accountd, SIGHUP);
	deadline = mono_ms() + 10000;
	while (stat(account, &status) == 0 && mono_ms() < deadline)
		sleep_ms(50);
	CHECK(stat(account, &status) != 0);
	CHECK(stat(place.mount, &status) != 0);
	ol_watch_close(watch);
	stop_daemon(&child);
	(void)kill(accountd, SIGTERM);
	(void)waitpid(accountd, NULL, 0);
}

/* Two accounts are two mounts. */
static void
test_two_accounts(void)
{
	struct place place;
	struct child child;
	struct ol_watch *watch;
	char google[600];
	pid_t accountd;

	printf("== test_two_accounts\n");
	seed_graph();
	seed_google();
	make_place(&place, "OneDrive",
		   ID_A "\t1\t4\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n"
		   ID_B "\t3\t4\t0\tbob@example.com\tbob\tTOK_SECRET_2\t3600\n");
	(void)snprintf(google, sizeof(google), "%s/Google Drive", place.home);
	accountd = start_accountd(&place);
	start_daemon(&child, &place, NULL);
	watch = open_watch(&place);
	expect_mount(watch, ID_A, "OneDrive", place.mount);
	expect_mount(watch, ID_B, "Google Drive", google);
	wait_mounted(&child, place.mount);
	wait_mounted(&child, google);
	expect_cat(&child, place.mount, "zq-a.txt", "alpha");
	expect_cat(&child, google, "zq-a.txt", "alpha");
	ol_watch_close(watch);
	stop_daemon(&child);
	(void)kill(accountd, SIGTERM);
	(void)waitpid(accountd, NULL, 0);
}

/*
 * A file a daemon before left without a record goes into ~/Documents, in a
 * folder named in the screen's language that is kept when the language
 * changes; with nothing to restore, ~/Documents is not made.
 */
static void
test_rescue(void)
{
	struct place place;
	struct child child;
	struct stat status;
	char documents[600];
	char english[700];
	pid_t accountd;

	printf("== test_rescue\n");
	seed_graph();

	/* English when no language is chosen. */
	make_place(&place, "OneDrive", ID_A "\t1\t4\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	accountd = start_accountd(&place);
	start_daemon(&child, &place, NULL);
	wait_mounted(&child, place.mount);
	stop_daemon(&child);
	(void)snprintf(documents, sizeof(documents), "%s/Documents", place.home);
	CHECK(stat(documents, &status) != 0);
	rescue_stray(&place, &child, "00000000000000f1", "OneDrive Recovered Files");
	(void)kill(accountd, SIGTERM);
	(void)waitpid(accountd, NULL, 0);

	/* Japanese, and the same folder when the language goes back to English. */
	make_place(&place, "OneDrive", ID_A "\t1\t4\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	accountd = start_accountd(&place);
	start_daemon(&child, &place, NULL);
	wait_mounted(&child, place.mount);
	stop_daemon(&child);
	(void)setenv("CLOUD_RUN_LANG", "1", 1);
	rescue_stray(&place, &child, "00000000000000f2", "OneDrive \xe3\x81\x8b\xe3\x82\x89\xe6\x88\xbb\xe3\x81\x97\xe3\x81\x9f\xe3\x83\x95\xe3\x82\xa1\xe3\x82\xa4\xe3\x83\xab");
	(void)unsetenv("CLOUD_RUN_LANG");
	rescue_stray(&place, &child, "00000000000000f3", "OneDrive \xe3\x81\x8b\xe3\x82\x89\xe6\x88\xbb\xe3\x81\x97\xe3\x81\x9f\xe3\x83\x95\xe3\x82\xa1\xe3\x82\xa4\xe3\x83\xab");
	(void)snprintf(english, sizeof(english), "%s/Documents/OneDrive Recovered Files", place.home);
	CHECK(stat(english, &status) != 0);
	(void)kill(accountd, SIGTERM);
	(void)waitpid(accountd, NULL, 0);
}

/* Leaves a file in edit/, runs the daemon and waits for it in the folder. */
static void
rescue_stray(
	const struct place *place,
	struct child *child,
	const char *file,
	const char *folder)
{
	struct stat status;
	char stray[700];
	char restored[700];
	int64_t deadline;

	(void)snprintf(stray, sizeof(stray), "%s/.local/share/keiland/cloud/" ID_A "/edit/%s", place->home, file);
	write_text(stray, "left behind");
	(void)snprintf(restored, sizeof(restored), "%s/Documents/%s/%s", place->home, folder, file);
	start_daemon(child, place, NULL);
	wait_mounted(child, place->mount);
	deadline = mono_ms() + 10000;
	while (stat(restored, &status) != 0 && mono_ms() < deadline)
		sleep_ms(50);
	CHECK(stat(restored, &status) == 0 && status.st_size == 11);
	stop_daemon(child);
	CHECK(stat(stray, &status) != 0);
}

/* Time to MOUNTS and the requests of two idle minutes; built without TIME_DIV. */
static void
measure_idle(void)
{
	struct place place;
	struct child child;
	struct ol_watch *watch;
	int64_t start;
	int64_t first;
	pid_t accountd;

	seed_graph();
	make_place(&place, "OneDrive", ID_A "\t1\t4\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	accountd = start_accountd(&place);
	start = mono_ms();
	start_daemon(&child, &place, NULL);
	watch = open_watch(&place);
	expect_mount(watch, ID_A, "OneDrive", place.mount);
	printf("mounted after %lld ms\n", (long long)(mono_ms() - start));
	sleep_ms(5000);
	first = server_requests(graph_ctrl);
	printf("requests in the first 5 s: %lld\n", (long long)first);
	sleep_ms(120000);
	printf("requests in the next 2 idle minutes: %lld\n", (long long)(server_requests(graph_ctrl) - first));
	ol_watch_close(watch);
	stop_daemon(&child);
	(void)kill(accountd, SIGTERM);
	(void)waitpid(accountd, NULL, 0);
}

/* Starts the thread that does the programs' part inside the daemon. */
static void
daemon_script(void)
{
	const char *busy;
	pthread_t thread;

	busy = getenv("CLOUD_RUN_BUSY");
	if (busy != NULL)
		fake_busy_opens((unsigned)atoi(busy));
	(void)pthread_create(&thread, NULL, script_thread, NULL);
	(void)pthread_detach(thread);
}

/* Reads operation lines until the test closes its end. */
static void *
script_thread(
	void *argument)
{
	char buffer[LINE_ROOM];
	size_t held;
	ssize_t got;
	char *end;
	size_t length;

	(void)argument;
	held = 0U;
	for (;;) {
		end = memchr(buffer, '\n', held);
		if (end != NULL) {
			*end = '\0';
			length = (size_t)(end - buffer) + 1U;
			script_line(buffer);
			memmove(buffer, buffer + length, held - length);
			held -= length;
			continue;
		}
		got = read(0, buffer + held, sizeof(buffer) - held);
		if (got <= 0)
			return NULL;
		held += (size_t)got;
	}
}

/* One operation: its verb, the mount, the path and the text, tab separated. */
static void
script_line(
	char *line)
{
	struct userfs_session *session;
	struct userfs_space space;
	struct fake_entry *entries;
	char *fields[4];
	char text[LINE_ROOM];
	char answer[LINE_ROOM];
	size_t count;
	size_t at;
	size_t used;
	size_t i;
	int error;

	fields[0] = line;
	for (at = 1; at < 4U; at++) {
		fields[at] = fields[at - 1] != NULL ? strchr(fields[at - 1], '\t') : NULL;
		if (fields[at] != NULL)
			*fields[at]++ = '\0';
	}
	session = NULL;
	error = fields[1] != NULL ? fake_session_wait(fields[1], &session) : EINVAL;
	text[0] = '\0';
	if (error == 0 && strcmp(fields[0], "write") == 0) {
		error = script_write(session, fields[2], fields[3] != NULL ? fields[3] : "");
	} else if (error == 0 && strcmp(fields[0], "cat") == 0) {
		error = script_read(session, fields[2], text, sizeof(text));
	} else if (error == 0 && strcmp(fields[0], "rm") == 0) {
		error = fake_unlink(session, fields[2]);
	} else if (error == 0 && strcmp(fields[0], "mkdir") == 0) {
		error = fake_mkdir(session, fields[2]);
	} else if (error == 0 && strcmp(fields[0], "list") == 0) {
		entries = NULL;
		count = 0U;
		error = fake_list(session, fields[2] != NULL ? fields[2] : "", &entries, &count);
		used = 0U;
		for (i = 0; error == 0 && i < count; i++) {
			if (strcmp(entries[i].name, ".") == 0 || strcmp(entries[i].name, "..") == 0)
				continue;
			used += (size_t)snprintf(text + used, sizeof(text) - used, "%s%s", used != 0U ? "," : "", entries[i].name);
		}
		free(entries);
	} else if (error == 0 && strcmp(fields[0], "space") == 0) {
		fake_space(session, &space);
		(void)snprintf(text, sizeof(text), "%llu", (unsigned long long)space.blocks);
	}
	if (error == 0)
		(void)snprintf(answer, sizeof(answer), "ok %.8000s\n", text);
	else
		(void)snprintf(answer, sizeof(answer), "err %d\n", error);
	(void)write(1, answer, strlen(answer));
}

/* A program that makes or rewrites a file and closes it. */
static int
script_write(
	struct userfs_session *session,
	const char *path,
	const char *text)
{
	struct fake_file *file;
	int error;

	error = fake_open(session, path, USERFS_OPEN_TRUNCATE, &file);
	if (error == ENOENT)
		error = fake_create(session, path, &file);
	if (error != 0)
		return error;
	error = fake_write(file, 0U, text, strlen(text));
	fake_close(file);
	return error;
}

/* A program that reads a file and closes it. */
static int
script_read(
	struct userfs_session *session,
	const char *path,
	char *text,
	size_t room)
{
	struct fake_file *file;
	size_t got;
	int error;

	error = fake_open(session, path, 0U, &file);
	if (error != 0)
		return error;
	got = 0U;
	error = fake_read(file, 0U, text, room - 1U, &got);
	text[got] = '\0';
	fake_close(file);
	return error;
}
