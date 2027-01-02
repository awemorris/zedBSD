/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The shared part of the tests of the whole cloudsync daemon
 * (cloud-daemon-driver.h).  The daemon is the test's own program run with
 * --daemon: a thread reads the programs' operations from standard input, one
 * a line, tab separated, and answers each with "ok ..." or "err N".
 */

#include "userland/desktop/libonline/control.h"
#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/mediastorage/json.h"
#include "userland/desktop/cloudsync/tree.h"

#include "tests/cloud-daemon-driver.h"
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
#include <sys/statvfs.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

const char *self_path;
const char *fake_acct_path;
const char *homes_path;
const char *ca_path;
unsigned graph_port;
unsigned graph_ctrl;
unsigned google_port;
unsigned google_ctrl;
int failures;
static int case_number;
static int list_fails;		/* "fail-list": a folder cannot be listed, as without memory */
static int disk_full;		/* "full": the store's writes fail with no space left */
static int disk_low;		/* "low": the store sees no free space */
static struct fake_file *held;	/* the file "hold" keeps open, in the daemon */
static struct fake_file *held_other;	/* the same of "hold2" */
static int unlink_ms;		/* "slow-unlink": the store's removals of files take this long */
static pthread_mutex_t hook_lock = PTHREAD_MUTEX_INITIALIZER;
static char stop_tag[64];	/* "stop": the daemon is killed where the store, the mount or local.c says this; with hook_lock */
static char pause_tag[64];	/* "pause": it waits 2 s there, once or as often as said */
static int pause_left;		/* how often still; with hook_lock */

static void *script_thread(void *argument);
static void script_line(char *line);
int __real_cl_tree_each(struct cl_tree *tree, const char *parent, size_t *at, struct cl_seen *seen);	/* the daemon's, by --wrap */
int __wrap_cl_tree_each(struct cl_tree *tree, const char *parent, size_t *at, struct cl_seen *seen);
static int script_write(struct userfs_session *session, const char *path, const char *text);
static int script_read(struct userfs_session *session, const char *path, char *text, size_t room);
static int script_hold(struct userfs_session *session, const char *path, int writing, struct fake_file **slot);
static int script_peek(struct fake_file *file, char *text, size_t room);
static int script_fill(struct userfs_session *session, const char *path, unsigned mib);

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
void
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

/* Milliseconds that only go forward. */
int64_t
mono_ms(void)
{
	struct timespec now;

	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/* Sleeps. */
void
sleep_ms(
	int milliseconds)
{
	struct timespec pause;

	pause.tv_sec = milliseconds / 1000;
	pause.tv_nsec = (long)(milliseconds % 1000) * 1000000L;
	(void)nanosleep(&pause, NULL);
}

/* One request to a fake service's control plane; the answer's body, malloc'd. */
char *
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
void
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
void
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
void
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
void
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
int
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
int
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
int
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
int64_t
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
void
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
	(void)snprintf(place->mount, sizeof(place->mount), "%s/Cloud/%s", place->home, mount_name);
	write_text(place->accounts, accounts);
}

/* Writes a whole small file. */
void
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
pid_t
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
void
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
int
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
void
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
void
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
int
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
int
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
void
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
void
wait_mounted(
	struct child *child,
	const char *mount)
{
	siginfo_t ended;
	int error;
	int status;

	error = command(child, NULL, 0U, "wait\t%s", mount);
	CHECK(error == 0);
	if (error == 0)
		return;

	/* A daemon that ended by itself is told of: every wait after this one runs out. */
	memset(&ended, 0, sizeof(ended));
	status = waitid(P_PID, (id_t)child->pid, &ended, WEXITED | WNOHANG | WNOWAIT);
	if (status == 0 && ended.si_pid == child->pid)
		printf("the daemon ended before the mount, status %d\n", ended.si_status);
}

/* Watches the daemon of a case's home. */
struct ol_watch *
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
int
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
int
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
int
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

/* Starts the thread that does the programs' part inside the daemon. */
void
daemon_script(void)
{
	const char *busy;
	pthread_t thread;

	busy = getenv("CLOUD_RUN_BUSY");
	if (busy != NULL)
		fake_busy_opens((unsigned)atoi(busy));
	disk_full = getenv("CLOUD_RUN_FULL") != NULL;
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

/* The daemon's walk of a folder, which the test can make fail (--wrap). */
int
__wrap_cl_tree_each(
	struct cl_tree *tree,
	const char *parent,
	size_t *at,
	struct cl_seen *seen)
{
	int failing;

	failing = __atomic_load_n(&list_fails, __ATOMIC_SEQ_CST);
	if (failing != 0)
		return ENOMEM;
	return __real_cl_tree_each(tree, parent, at, seen);
}

/* The store's calls of the system (CL_STORE_TEST_HOOKS): real, or a full disk. */
void
cl_store_test_stop_hook(
	const char *tag)
{
	int stop;
	int pause;

	(void)pthread_mutex_lock(&hook_lock);
	stop = strcmp(tag, stop_tag) == 0;
	pause = strcmp(tag, pause_tag) == 0;
	if (pause != 0) {
		pause_left--;
		if (pause_left <= 0)
			pause_tag[0] = '\0';
	}
	(void)pthread_mutex_unlock(&hook_lock);
	if (stop != 0)
		(void)raise(SIGKILL);
	if (pause != 0)
		sleep_ms(2000);
}

/* The same tags of the mount's (CL_MOUNT_TEST_HOOKS). */
void
cl_mount_test_stop_hook(
	const char *tag)
{
	cl_store_test_stop_hook(tag);
}

int
cl_store_test_fsync(
	int fd)
{
	return fsync(fd);
}

int
cl_store_test_link(
	const char *oldpath,
	const char *newpath)
{
	return link(oldpath, newpath);
}

int
cl_store_test_rename(
	const char *oldpath,
	const char *newpath)
{
	return rename(oldpath, newpath);
}

int
cl_store_test_unlink(
	const char *path)
{
	int milliseconds;

	milliseconds = __atomic_load_n(&unlink_ms, __ATOMIC_SEQ_CST);
	if (milliseconds > 0)
		sleep_ms(milliseconds);
	return unlink(path);
}

int
cl_store_test_statvfs(
	const char *path,
	struct statvfs *buf)
{
	int full;
	int low;
	int result;

	result = statvfs(path, buf);
	full = __atomic_load_n(&disk_full, __ATOMIC_SEQ_CST);
	low = __atomic_load_n(&disk_low, __ATOMIC_SEQ_CST);
	if (result == 0 && (full != 0 || low != 0))
		buf->f_bavail = 0;
	return result;
}

ssize_t
cl_store_test_write(
	int fd,
	const void *buf,
	size_t count)
{
	int full;

	full = __atomic_load_n(&disk_full, __ATOMIC_SEQ_CST);
	if (full != 0) {
		errno = ENOSPC;
		return -1;
	}
	return write(fd, buf, count);
}

/* One operation: its verb, the mount, the path and the text, tab separated. */
static void
script_line(
	char *line)
{
	struct userfs_session *session;
	struct userfs_space space;
	struct userfs_attr attr;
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
	} else if (error == 0 && strcmp(fields[0], "rename") == 0) {
		error = fields[3] != NULL ? fake_rename(session, fields[2], fields[3], 0U, NULL) : EINVAL;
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
	} else if (error == 0 && strcmp(fields[0], "hold2") == 0) {
		error = script_hold(session, fields[2], fields[3] != NULL && strcmp(fields[3], "write") == 0, &held_other);
	} else if (error == 0 && strcmp(fields[0], "peek") == 0) {
		error = script_peek(held, text, sizeof(text));
	} else if (error == 0 && strcmp(fields[0], "peek2") == 0) {
		error = script_peek(held_other, text, sizeof(text));
	} else if (error == 0 && strcmp(fields[0], "drop2") == 0) {
		if (held_other != NULL)
			fake_close(held_other);
		held_other = NULL;
	} else if (error == 0 && strcmp(fields[0], "slow-unlink") == 0) {
		__atomic_store_n(&unlink_ms, fields[2] != NULL ? atoi(fields[2]) : 0, __ATOMIC_SEQ_CST);
	} else if (error == 0 && strcmp(fields[0], "hold") == 0) {
		error = script_hold(session, fields[2], fields[3] != NULL && strcmp(fields[3], "write") == 0, &held);
		if (error == 0 && fields[3] != NULL && strcmp(fields[3], "flush") == 0) {
			/* The byte written and its pages sent to the file, then kept open. */
			error = fake_write(held, 0U, "x", 1U);
			if (error == 0)
				fake_flush(held);
		}
	} else if (error == 0 && strcmp(fields[0], "drop") == 0) {
		if (held != NULL)
			fake_close(held);
		held = NULL;
	} else if (error == 0 && strcmp(fields[0], "fill") == 0) {
		error = script_fill(session, fields[2], fields[3] != NULL ? (unsigned)atoi(fields[3]) : 0U);
	} else if (error == 0 && strcmp(fields[0], "fail-list") == 0) {
		__atomic_store_n(&list_fails, fields[2] != NULL && strcmp(fields[2], "1") == 0, __ATOMIC_SEQ_CST);
	} else if (error == 0 && strcmp(fields[0], "full") == 0) {
		__atomic_store_n(&disk_full, fields[2] != NULL && strcmp(fields[2], "1") == 0, __ATOMIC_SEQ_CST);
	} else if (error == 0 && strcmp(fields[0], "low") == 0) {
		__atomic_store_n(&disk_low, fields[2] != NULL && strcmp(fields[2], "1") == 0, __ATOMIC_SEQ_CST);
	} else if (error == 0 && (strcmp(fields[0], "stop") == 0 || strcmp(fields[0], "pause") == 0)) {
		(void)pthread_mutex_lock(&hook_lock);
		(void)snprintf(fields[0][0] == 's' ? stop_tag : pause_tag, sizeof(stop_tag), "%s", fields[2] != NULL ? fields[2] : "");
		if (fields[0][0] == 'p')
			pause_left = fields[3] != NULL ? atoi(fields[3]) : 1;
		(void)pthread_mutex_unlock(&hook_lock);
	} else if (error == 0 && strcmp(fields[0], "node") == 0) {
		/* The number a program that looked the path up holds. */
		error = fake_stat(session, fields[2] != NULL ? fields[2] : "", &attr);
		if (error == 0)
			(void)snprintf(text, sizeof(text), "%llu", (unsigned long long)attr.node);
	} else if (error == 0 && strcmp(fields[0], "getattr") == 0) {
		/* GETATTR of a number held, with no lookup before it. */
		error = fields[2] != NULL ? fake_getattr(session, strtoull(fields[2], NULL, 10), &attr) : EINVAL;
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

/* A program that opens a file and keeps it, writing a byte when asked. */
static int
script_hold(
	struct userfs_session *session,
	const char *path,
	int writing,
	struct fake_file **slot)
{
	int error;

	error = fake_open(session, path, 0U, slot);
	if (error != 0)
		*slot = NULL;
	if (error == 0 && writing != 0)
		error = fake_write(*slot, 0U, "x", 1U);
	return error;
}

/* The whole of a file kept open, as the program reads it now. */
static int
script_peek(
	struct fake_file *file,
	char *text,
	size_t room)
{
	size_t got;
	int error;

	if (file == NULL)
		return EBADF;
	got = 0U;
	error = fake_read(file, 0U, text, room - 1U, &got);
	text[got] = '\0';
	return error;
}

/* A program that writes a new file of some MiB and closes it. */
static int
script_fill(
	struct userfs_session *session,
	const char *path,
	unsigned mib)
{
	struct fake_file *file;
	char *block;
	unsigned i;
	int error;

	block = malloc(1024U * 1024U);
	if (block == NULL)
		return ENOMEM;
	memset(block, 'z', 1024U * 1024U);
	error = fake_create(session, path, &file);
	for (i = 0U; error == 0 && i < mib; i++)
		error = fake_write(file, (uint64_t)i * 1024U * 1024U, block, 1024U * 1024U);
	if (error == 0)
		fake_close(file);
	free(block);
	return error;
}
