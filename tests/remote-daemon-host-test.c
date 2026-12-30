/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests of the children of Remote Files (children.h) and of the parent
 * (daemon.h).  The program is also the child: started with --serve, --try or
 * --forget it speaks the wire as a child would and does what the name of its
 * registration says, writing what happens into the file RF_FAKE_LOG names.
 *
 *   busy...      a file is open: "ask" answers busy 2 and stays.
 *   fall...      exits with 1 shortly after it connected.
 *   ask...       asks for a password after it connected.
 *   stubborn...  ignores SIGTERM.
 *   slow...      a test of it does not end by itself.
 *   deaf...      ignores DISCONNECT.
 *   cannot...    a forgetting of it fails.
 *
 * Run through tests/remote-daemon-host-test.sh with a directory to work in.
 */

#include "userland/desktop/remotefiles/children.h"
#include "userland/desktop/remotefiles/daemon.h"
#include "userland/desktop/remotefiles/wire.h"

#include "userland/desktop/libonline/control.h"
#include "userland/desktop/libonline/json.h"

#include <keiland/keiland_system.h>
#include <wayland-client.h>

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* The failures so far; the exit status of the program. */
static int failures;

/* What the callbacks of the children saw, in the unit tests. */
static int seen_changed;
static int seen_questions;
static int seen_gone_all;
static uint64_t seen_token;
static int seen_results;
static char seen_result_error[64];
static int64_t seen_result_busy;
static char seen_question_id[64];

/* The first results, to tell which token got which. */
static uint64_t result_tokens[8];
static char result_errors[8][32];

/* Set by SIGTERM in a child. */
static volatile sig_atomic_t told_to_end;

/* The path of this program, which the children run. */
static char self[PATH_MAX];

static void expect(const char *what, int good);
static void expect_number(const char *what, long long got, long long want);
static void expect_text(const char *what, const char *got, const char *want);
static int64_t now_ms(void);
static void pause_ms(int milliseconds);
static void log_line(const char *format, ...);
static int count_log(const char *log, const char *needle);
static int wait_log(const char *log, const char *needle, int count, int milliseconds);
static pid_t log_pid(const char *log, const char *needle, int which);
static int fake_child(const char *mode);
static int child_end(struct rf_wire *wire, int status);
static void start_times(const char *log, const char *needle, int64_t *at, int count);
static void unit_tests(const char *directory);
static void daemon_tests(const char *directory);
static void make_left(const char *directory, const char *id, const char *part);

/* No compositor: the parent never opens one here, and these are not called. */
struct wl_display *wl_display_connect(const char *name) { (void)name; return NULL; }
void wl_display_disconnect(struct wl_display *display) { (void)display; }
int wl_display_get_fd(struct wl_display *display) { (void)display; return -1; }
int wl_display_flush(struct wl_display *display) { (void)display; return 0; }
int wl_display_dispatch_pending(struct wl_display *display) { (void)display; return 0; }
int wl_display_dispatch(struct wl_display *display) { (void)display; return 0; }
struct kl_system *kl_system_open(struct wl_display *display) { (void)display; return NULL; }
void kl_system_close(struct kl_system *system) { (void)system; }
int kl_system_dispatch(struct kl_system *system, unsigned *changed) { (void)system; (void)changed; return 0; }
void kl_system_network_get_state(const struct kl_system *system, struct kl_network_state *state) { (void)system; memset(state, 0, sizeof(*state)); }

int
main(
	int argc,
	char **argv)
{
	char log[PATH_MAX];
	ssize_t length;

	signal(SIGPIPE, SIG_IGN);
	if (argc >= 2 && strncmp(argv[1], "--", 2) == 0)
		return fake_child(argv[1]);
	if (argc != 2) {
		fprintf(stderr, "usage: %s directory\n", argv[0]);
		return 2;
	}

	length = readlink("/proc/self/exe", self, sizeof(self) - 1U);
	if (length <= 0)
		return 2;
	self[length] = '\0';
	snprintf(log, sizeof(log), "%s/log", argv[1]);
	setenv("RF_FAKE_LOG", log, 1);
	setenv("HOME", argv[1], 1);
	setenv("XDG_RUNTIME_DIR", argv[1], 1);
	unsetenv("WAYLAND_DISPLAY");
	unsetenv("WAYLAND_SOCKET");

	unit_tests(argv[1]);
	daemon_tests(argv[1]);
	if (failures != 0) {
		fprintf(stderr, "%d checks failed; the log is %s\n", failures, log);
		return 1;
	}

	return 0;
}

static void
expect(
	const char *what,
	int good)
{
	if (good != 0)
		return;
	fprintf(stderr, "FAIL: %s\n", what);
	failures++;
}

static void
expect_number(
	const char *what,
	long long got,
	long long want)
{
	if (got == want)
		return;
	fprintf(stderr, "FAIL: %s: %lld, not %lld\n", what, got, want);
	failures++;
}

static void
expect_text(
	const char *what,
	const char *got,
	const char *want)
{
	if (strcmp(got, want) == 0)
		return;
	fprintf(stderr, "FAIL: %s: \"%s\", not \"%s\"\n", what, got, want);
	failures++;
}

static int64_t
now_ms(
	void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static void
pause_ms(
	int milliseconds)
{
	struct timespec wait;

	wait.tv_sec = milliseconds / 1000;
	wait.tv_nsec = (long)(milliseconds % 1000) * 1000000L;
	nanosleep(&wait, NULL);
}

/* Appends one line with the time to the log. */
static void
log_line(
	const char *format,
	...)
{
	char line[1024];
	va_list arguments;
	const char *path;
	int used;
	int descriptor;

	path = getenv("RF_FAKE_LOG");
	if (path == NULL)
		return;
	used = snprintf(line, sizeof(line), "%lld ", (long long)now_ms());
	va_start(arguments, format);
	used += vsnprintf(line + used, sizeof(line) - (size_t)used - 1U, format, arguments);
	va_end(arguments);
	line[used] = '\n';
	descriptor = open(path, O_WRONLY | O_APPEND | O_CREAT, 0600);
	if (descriptor < 0)
		return;
	if (write(descriptor, line, (size_t)used + 1U) < 0)
		perror("log");
	close(descriptor);
}

/* How many lines of the log hold needle. */
static int
count_log(
	const char *log,
	const char *needle)
{
	char line[1024];
	FILE *file;
	int count;

	file = fopen(log, "r");
	if (file == NULL)
		return 0;
	count = 0;
	while (fgets(line, sizeof(line), file) != NULL) {
		if (strstr(line, needle) != NULL)
			count++;
	}
	fclose(file);
	return count;
}

/* Waits until count lines hold needle. */
static int
wait_log(
	const char *log,
	const char *needle,
	int count,
	int milliseconds)
{
	int64_t end;

	end = now_ms() + milliseconds;
	while (count_log(log, needle) < count) {
		if (now_ms() >= end)
			return 0;
		pause_ms(10);
	}

	return 1;
}

/* The pid at the end of the which-th (from 0) line that holds needle; 0 when there is none. */
static pid_t
log_pid(
	const char *log,
	const char *needle,
	int which)
{
	char line[1024];
	FILE *file;
	char *at;
	int count;
	pid_t pid;

	file = fopen(log, "r");
	if (file == NULL)
		return 0;
	count = 0;
	pid = 0;
	while (fgets(line, sizeof(line), file) != NULL) {
		if (strstr(line, needle) == NULL)
			continue;
		if (count++ == which) {
			at = strstr(line, "pid=");
			if (at != NULL)
				pid = (pid_t)atol(at + 4);
			break;
		}
	}

	fclose(file);
	return pid;
}

static void
on_term(
	int number)
{
	(void)number;
	told_to_end = 1;
}

/* Sends a message of one text field or nothing. */
static void
child_send(
	struct rf_wire *wire,
	unsigned op,
	struct mj_value *body)
{
	rf_wire_send(wire, op, body, 0);
	rf_wire_step(wire, 0);
	mj_free(body);
}

static void
child_state(
	struct rf_wire *wire,
	const char *name,
	int left)
{
	struct mj_value *body;
	char path[512];

	snprintf(path, sizeof(path), "/servers/%s", name);
	body = mj_new(MJ_OBJECT);
	ol_json_set_text(body, "phase", "connected");
	ol_json_set_text(body, "error", "");
	ol_json_set_text(body, "detail", "ok");
	ol_json_set_text(body, "path", path);
	ol_json_set_boolean(body, "mounted", 1);
	ol_json_set_integer(body, "total", 1000);
	ol_json_set_integer(body, "left", left);
	child_send(wire, RF_WIRE_STATE, body);
}

static void
child_result(
	struct rf_wire *wire,
	const char *error,
	int busy)
{
	struct mj_value *body;

	body = mj_new(MJ_OBJECT);
	ol_json_set_text(body, "error", error);
	ol_json_set_text(body, "detail", "");
	ol_json_set_integer(body, "busy", busy);
	ol_json_set_integer(body, "pending", 0);
	child_send(wire, RF_WIRE_RESULT, body);
}

/* Holds <home>/.local/share/keiland/remote/<id>/pid.lock as a real child does. */
static void
child_lock(
	const char *id)
{
	char path[PATH_MAX];
	char text[32];
	int descriptor;
	int length;

	snprintf(path, sizeof(path), "%s/.local/share/keiland/remote/%s", getenv("HOME"), id);
	mkdir(path, 0700);
	snprintf(path, sizeof(path), "%s/.local/share/keiland/remote/%s/pid.lock", getenv("HOME"), id);
	descriptor = open(path, O_RDWR | O_CREAT, 0600);
	if (descriptor < 0)
		return;
	while (flock(descriptor, LOCK_EX | LOCK_NB) != 0)
		pause_ms(20);
	ftruncate(descriptor, 0);
	length = snprintf(text, sizeof(text), "%d\n", (int)getpid());
	if (write(descriptor, text, (size_t)length) < 0)
		perror("pid.lock");
}

/* Ends the child's side; the sanitizer counts what is left open. */
static int
child_end(
	struct rf_wire *wire,
	int status)
{
	rf_wire_close(wire);
	return status;
}

/* The child's side of the wire. */
static int
fake_child(
	const char *mode)
{
	struct rf_wire *wire;
	struct pollfd fds[1];
	struct mj_value *body;
	struct mj_value *server;
	const char *name;
	const char *use;
	const char *how;
	const char *id;
	char name_copy[256];
	char id_copy[64];
	char *json;
	size_t length;
	unsigned op;
	int64_t connected;
	int64_t parent_gone;
	int64_t last_state;
	int answers;
	int folder;
	int secret;
	int left;
	int taken;
	int error;

	signal(SIGTERM, on_term);
	if (rf_wire_open(3, &wire) != 0)
		return 78;

	/* START comes first. */
	for (;;) {
		taken = rf_wire_take(wire, &op, &json, &length);
		if (taken != 0)
			break;
		fds[0].fd = rf_wire_descriptor(wire);
		fds[0].events = rf_wire_wants(wire);
		if (poll(fds, 1, 5000) <= 0)
			return child_end(wire, 78);
		if (rf_wire_step(wire, fds[0].revents) != 0)
			return child_end(wire, 78);
	}
	if (op != RF_WIRE_START)
		return child_end(wire, 78);
	body = NULL;
	if (ol_json_parse(json, length, &body) != 0)
		return child_end(wire, 78);
	free(json);
	server = ol_json_object(body, "server");
	name = ol_json_text(server, "name");
	id = ol_json_text(server, "id");
	use = ol_json_text(body, "use");
	answers = 0;
	folder = 0;
	secret = 0;
	ol_json_boolean(body, "answers", &answers);
	ol_json_boolean(body, "forget_folder", &folder);
	ol_json_boolean(body, "forget_secret", &secret);
	snprintf(name_copy, sizeof(name_copy), "%s", name);
	snprintf(id_copy, sizeof(id_copy), "%s", id);
	if (strcmp(mode, "--forget") != 0)
		log_line("start mode=%s use=%s name=%s answers=%d boot=%zu pid=%d", mode, use, name_copy, answers, strlen(ol_json_text(body, "boot")), (int)getpid());
	mj_free(body);

	if (strcmp(mode, "--forget") == 0) {
		log_line("forget name=%s folder=%d secret=%d id=%s", name_copy, folder, secret, id_copy);
		if (strncmp(name_copy, "cannot", 6) == 0)
			return child_end(wire, 1);
		return child_end(wire, 0);
	}

	if (strcmp(mode, "--try") == 0) {
		if (strncmp(name_copy, "slow", 4) != 0) {
			child_result(wire, "", 0);
			return child_end(wire, 0);
		}
	} else {
		child_lock(id_copy);
		child_state(wire, name_copy, 500);
		log_line("connected name=%s pid=%d", name_copy, (int)getpid());
		if (strncmp(name_copy, "ask", 3) == 0) {
			body = mj_new(MJ_OBJECT);
			ol_json_set_integer(body, "number", 1);
			ol_json_set_text(body, "kind", "password");
			child_send(wire, RF_WIRE_QUESTION, body);
		}
	}

	connected = now_ms();
	parent_gone = 0;
	last_state = connected;
	left = 500;
	for (;;) {
		if (told_to_end != 0 && strncmp(name_copy, "stubborn", 8) != 0) {
			log_line("term name=%s pid=%d", name_copy, (int)getpid());
			return child_end(wire, 0);
		}

		if (strncmp(name_copy, "fall", 4) == 0 && now_ms() - connected >= 50)
			return child_end(wire, 1);
		if (parent_gone != 0 && now_ms() - parent_gone >= 8000)
			return child_end(wire, 0);

		/* A serving child keeps telling its space, and notices when nobody hears. */
		if (strcmp(mode, "--serve") == 0 && parent_gone == 0 && now_ms() - last_state >= 50) {
			last_state = now_ms();
			left--;
			child_state(wire, name_copy, left);
		}

		fds[0].fd = rf_wire_descriptor(wire);
		fds[0].events = rf_wire_wants(wire);
		fds[0].revents = 0;
		if (parent_gone == 0)
			poll(fds, 1, 20);
		else
			pause_ms(20);
		if (parent_gone == 0) {
			error = rf_wire_step(wire, fds[0].revents);
			if (error != 0) {
				parent_gone = now_ms();
				log_line("eof name=%s pid=%d", name_copy, (int)getpid());
			}
		}

		while (rf_wire_take(wire, &op, &json, &length) != 0) {
			body = NULL;
			ol_json_parse(json, length, &body);
			free(json);
			log_line("got op=%u name=%s pid=%d", op, name_copy, (int)getpid());
			if (op == RF_WIRE_DISCONNECT && strncmp(name_copy, "deaf", 4) != 0) {
				how = ol_json_text(body, "how");
				if (how != NULL && strcmp(how, "ask") == 0 && strncmp(name_copy, "busy", 4) == 0) {
					child_result(wire, "", 2);
				} else {
					child_result(wire, "", 0);
					log_line("disconnected name=%s pid=%d", name_copy, (int)getpid());
					mj_free(body);
					return child_end(wire, 0);
				}
			}

			mj_free(body);
		}
	}
}

/* The callbacks of the unit tests keep what they saw. */
static void
on_changed(
	void *context,
	const char *id)
{
	(void)context;
	(void)id;
	seen_changed++;
}

static void
on_question(
	void *context,
	const char *id,
	struct mj_value *body)
{
	(void)context;
	(void)body;
	seen_questions++;
	snprintf(seen_question_id, sizeof(seen_question_id), "%s", id);
}

static void
on_question_gone(
	void *context,
	const char *id,
	uint32_t number)
{
	(void)context;
	(void)id;
	if (number == 0)
		seen_gone_all++;
}

static void
on_result(
	void *context,
	const char *id,
	uint64_t token,
	struct mj_value *body)
{
	const char *error;

	(void)context;
	(void)id;
	if (seen_results < 8) {
		result_tokens[seen_results] = token;
		error = ol_json_text(body, "error");
		snprintf(result_errors[seen_results], sizeof(result_errors[0]), "%s", error != NULL ? error : "?");
	}
	seen_results++;
	seen_token = token;
	error = ol_json_text(body, "error");
	snprintf(seen_result_error, sizeof(seen_result_error), "%s", error != NULL ? error : "?");
	seen_result_busy = -1;
	ol_json_integer(body, "busy", &seen_result_busy);
}

/* Steps the children for a while, or until done says so. */
static int
pump(
	struct rf_children *children,
	int milliseconds,
	int (*done)(struct rf_children *children, const void *wanted),
	const void *wanted)
{
	struct pollfd fds[100];
	size_t count;
	int64_t end;
	int64_t now;
	int64_t wake;
	int timeout;

	end = now_ms() + milliseconds;
	count = 0;
	for (;;) {
		now = now_ms();
		wake = now + 20;
		rf_children_step(children, fds, count, now, &wake);
		if (done != NULL && done(children, wanted) != 0)
			return 1;
		if (now >= end)
			return 0;
		count = rf_children_fill_poll(children, fds, 100);
		timeout = wake > now ? (int)(wake - now) : 0;
		if (poll(fds, (nfds_t)count, timeout) < 0)
			count = 0;
	}
}

/* A view in a phase. */
struct wanted_view {
	const char *id;
	const char *phase;
};

static int
view_is(
	struct rf_children *children,
	const void *wanted)
{
	const struct wanted_view *want;
	struct rf_child_view view;

	want = wanted;
	rf_children_view(children, want->id, &view);
	return strcmp(view.phase, want->phase) == 0;
}

static int
results_are(
	struct rf_children *children,
	const void *wanted)
{
	(void)children;
	return seen_results >= *(const int *)wanted;
}

static int
log_has(
	struct rf_children *children,
	const void *wanted)
{
	(void)children;
	return count_log(getenv("RF_FAKE_LOG"), wanted) > 0;
}

static int
idle_now(
	struct rf_children *children,
	const void *wanted)
{
	(void)wanted;
	return rf_children_idle(children);
}

static void
fill(
	struct rf_registration *entry,
	const char *id,
	const char *name)
{
	memset(entry, 0, sizeof(*entry));
	snprintf(entry->id, sizeof(entry->id), "%s", id);
	snprintf(entry->name, sizeof(entry->name), "%s", name);
	snprintf(entry->place.scheme, sizeof(entry->place.scheme), "sftp");
	snprintf(entry->place.host, sizeof(entry->place.host), "host");
	entry->automatic = 1;
	entry->remember = 1;
}

/* The wanted view of an id. */
static int
reach(
	struct rf_children *children,
	const char *id,
	const char *phase,
	int milliseconds)
{
	struct wanted_view want;

	want.id = id;
	want.phase = phase;
	return pump(children, milliseconds, view_is, &want);
}

/* The times of the first count starts whose line holds needle; 0 for one that did not happen. */
static void
start_times(
	const char *log,
	const char *needle,
	int64_t *at,
	int count)
{
	char line[1024];
	FILE *file;
	int seen;

	memset(at, 0, (size_t)count * sizeof(*at));
	file = fopen(log, "r");
	if (file == NULL)
		return;
	seen = 0;
	while (seen < count && fgets(line, sizeof(line), file) != NULL) {
		if (strstr(line, needle) != NULL && strstr(line, "start mode=") != NULL)
			at[seen++] = atoll(line);
	}

	fclose(file);
}

static void
unit_tests(
	const char *directory)
{
	struct rf_children *children;
	struct rf_children_calls calls;
	struct rf_registration entry;
	struct rf_registration other;
	struct rf_child_view view;
	const char *log;
	char lock_dir[PATH_MAX];
	char path[PATH_MAX];
	int64_t at[3];
	int64_t first;
	int64_t second;
	int64_t third;
	pid_t old;
	uint64_t before;
	int wanted;
	int error;
	int index;

	log = getenv("RF_FAKE_LOG");
	snprintf(lock_dir, sizeof(lock_dir), "%s/.local/share/keiland/remote", directory);
	snprintf(path, sizeof(path), "%s/.local", directory);
	mkdir(path, 0700);
	snprintf(path, sizeof(path), "%s/.local/share", directory);
	mkdir(path, 0700);
	snprintf(path, sizeof(path), "%s/.local/share/keiland", directory);
	mkdir(path, 0700);
	mkdir(lock_dir, 0700);
	memset(&calls, 0, sizeof(calls));
	calls.changed = on_changed;
	calls.question = on_question;
	calls.question_gone = on_question_gone;
	calls.result = on_result;
	error = rf_children_open(self, lock_dir, "0123456789abcdef0123456789abcdef", &calls, &children);
	expect_number("open", error, 0);
	if (error != 0)
		return;

	/* One connects; its view holds what it told. */
	fill(&entry, "000000000000000a", "nas");
	rf_children_view(children, entry.id, &view);
	expect_text("off before", view.phase, "off");
	error = rf_children_start(children, &entry, 0);
	expect_number("start", error, 0);
	rf_children_view(children, entry.id, &view);
	expect_text("connecting at once", view.phase, "connecting");
	expect("connected", reach(children, entry.id, "connected", 5000));
	rf_children_view(children, entry.id, &view);
	expect_text("path", view.path, "/servers/nas");
	expect_number("total", (long long)view.total, 1000);
	expect_text("detail", view.detail, "ok");
	expect("changed was told", seen_changed > 0);
	expect("the boot mark went", count_log(log, "boot=32") == 1);

	/* A second start makes it try; answers are told. */
	error = rf_children_start(children, &entry, 1);
	expect_number("start again", error, 0);
	error = rf_children_send(children, NULL, RF_WIRE_NETWORK, NULL, 0);
	expect_number("network", error, 0);
	pump(children, 300, NULL, NULL);
	expect_number("retry, answers and network", count_log(log, "got op="), 3);
	expect_number("no second process", count_log(log, "start mode=--serve"), 1);
	expect_number("an unknown id", rf_children_send(children, "000000000000ffff", RF_WIRE_RETRY, NULL, 0), ENOTCONN);

	/* A busy one says so and stays; "now" ends it. */
	fill(&other, "000000000000000b", "busy");
	rf_children_start(children, &other, 0);
	expect("busy connected", reach(children, other.id, "connected", 5000));
	seen_results = 0;
	error = rf_children_disconnect(children, other.id, "ask", 7);
	expect_number("ask", error, 0);
	wanted = 1;
	expect("answered", pump(children, 5000, results_are, &wanted));
	expect_number("the token", (long long)seen_token, 7);
	expect_number("busy 2", seen_result_busy, 2);
	rf_children_view(children, other.id, &view);
	expect_text("still there", view.phase, "connected");
	seen_results = 0;
	seen_gone_all = 0;
	error = rf_children_disconnect(children, other.id, "now", 8);
	expect_number("now", error, 0);
	expect("off", reach(children, other.id, "off", 5000));
	expect_number("one result", seen_results, 1);
	expect_text("no error", seen_result_error, "");
	expect("its questions went", seen_gone_all > 0);
	expect_number("again", rf_children_disconnect(children, other.id, "now", 9), ENOTCONN);

	/* Questions come from a child that asks. */
	fill(&other, "000000000000000c", "ask");
	seen_questions = 0;
	rf_children_start(children, &other, 1);
	pump(children, 2000, log_has, "name=ask");
	pump(children, 300, NULL, NULL);
	expect_number("a question", seen_questions, 1);
	expect_text("its id", seen_question_id, other.id);
	rf_children_disconnect(children, other.id, "now", 0);
	reach(children, other.id, "off", 5000);

	/* One that falls is started again after 200 and 500 ms (a tenth of 2 s and 5 s). */
	fill(&other, "000000000000000d", "fall");
	rf_children_view(children, entry.id, &view);
	before = view.left;
	rf_children_start(children, &other, 0);
	expect("third run", pump(children, 5000, NULL, NULL) == 0);
	rf_children_view(children, entry.id, &view);
	expect("the other one keeps telling its state", view.left + 20U < before && strcmp(view.phase, "connected") == 0);
	rf_children_view(children, other.id, &view);
	expect("lost or connecting", strcmp(view.phase, "connecting") == 0 || strcmp(view.phase, "connected") == 0);
	expect("started again", count_log(log, "start mode=--serve use=serve name=fall") >= 3);
	start_times(log, "name=fall", at, 3);
	first = at[0];
	second = at[1];
	third = at[2];
	expect("the first wait", second - first >= 250 && second - first < 700);
	expect("the second wait is longer", third - second >= 550 && third - second < 1100);
	expect_number("the fall kept its error", strcmp(view.phase, "connected") == 0 || strcmp(view.error, "lost") == 0, 1);
	rf_children_disconnect(children, other.id, "now", 0);
	expect("the fall is off", reach(children, other.id, "off", 3000));

	/* Tests: a result each, four at once. */
	fill(&other, "000000000000000e", "nas");
	seen_results = 0;
	error = rf_children_try(children, &other, 100);
	expect_number("try", error, 0);
	wanted = 1;
	expect("its result", pump(children, 5000, results_are, &wanted));
	expect_number("its token", (long long)seen_token, 100);
	expect_text("success", seen_result_error, "");
	pump(children, 200, NULL, NULL);
	fill(&other, "000000000000000f", "slow");
	for (index = 0; index < 4; index++) {
		error = rf_children_try(children, &other, (uint64_t)(200 + index));
		expect_number("slow try", error, 0);
	}
	error = rf_children_try(children, &other, 300);
	expect_number("a fifth", error, EAGAIN);
	seen_results = 0;
	error = rf_children_disconnect(children, "t0000000000000c8", "now", 0);
	expect_number("end a test", error, 0);
	wanted = 1;
	expect("an ended test gets a result", pump(children, 5000, results_are, &wanted));
	expect_number("of the first", (long long)seen_token, 200);
	for (index = 1; index < 4; index++) {
		char name[32];

		snprintf(name, sizeof(name), "t%015llx", (unsigned long long)(200 + index));
		rf_children_disconnect(children, name, "now", 0);
	}
	wanted = 4;
	pump(children, 5000, results_are, &wanted);
	pump(children, 300, NULL, NULL);

	/* Forgetting: the connected one ends first, then the forgetting child runs. */
	rf_children_disconnect(children, entry.id, "now", 0);
	reach(children, entry.id, "off", 5000);
	rf_children_start(children, &entry, 0);
	reach(children, entry.id, "connected", 5000);
	error = rf_children_forget(children, &entry, 1, 0);
	expect_number("forget", error, 0);
	expect("off while forgotten", reach(children, entry.id, "off", 5000));
	expect("forgot", pump(children, 5000, log_has, "forget name=nas folder=1 secret=0"));
	expect("idle", pump(children, 5000, idle_now, NULL));
	error = rf_children_forget(children, &entry, 0, 1);
	expect_number("forget one that is off", error, 0);
	expect("forgot again", pump(children, 5000, log_has, "forget name=nas folder=0 secret=1"));
	expect("idle again", pump(children, 5000, idle_now, NULL));

	/* A child of an earlier parent that holds the lock is told to end. */
	fill(&other, "0000000000000010", "old");
	old = fork();
	if (old == 0) {
		signal(SIGTERM, on_term);
		child_lock(other.id);
		log_line("old holds pid=%d", (int)getpid());
		while (told_to_end == 0)
			pause_ms(10);
		log_line("old ended pid=%d", (int)getpid());
		_exit(0);
	}
	expect("old holds", wait_log(log, "old holds", 1, 3000));
	rf_children_start(children, &other, 0);
	expect("the new one connects", reach(children, other.id, "connected", 8000));
	expect_number("old was told", count_log(log, "old ended"), 1);
	waitpid(old, NULL, 0);

	/* A second "ask" is refused; "now" takes its place; one that does not end is killed. */
	fill(&other, "0000000000000012", "deaf");
	rf_children_start(children, &other, 0);
	expect("deaf connects", reach(children, other.id, "connected", 5000));
	seen_results = 0;
	expect_number("ask", rf_children_disconnect(children, other.id, "ask", 11), 0);
	expect_number("a second ask", rf_children_disconnect(children, other.id, "ask", 13), EALREADY);
	expect_number("now", rf_children_disconnect(children, other.id, "now", 12), 0);
	expect_number("the ask is answered", seen_results, 1);
	expect_number("its token", (long long)result_tokens[0], 11);
	expect_text("canceled", result_errors[0], "canceled");
	expect_number("a second now", rf_children_disconnect(children, other.id, "now", 14), EALREADY);
	first = now_ms();
	expect("killed at last", reach(children, other.id, "off", 5000));
	expect("after its time", now_ms() - first >= 900);
	expect_number("two results", seen_results, 2);
	expect_number("the now's token", (long long)result_tokens[1], 12);
	expect_text("lost", result_errors[1], "lost");

	/* An "ask" that a busy child answers after "now" took its place is not the answer to "now". */
	fill(&other, "0000000000000013", "busy-two");
	rf_children_start(children, &other, 0);
	expect("busy connects", reach(children, other.id, "connected", 5000));
	seen_results = 0;
	rf_children_disconnect(children, other.id, "ask", 21);
	rf_children_disconnect(children, other.id, "now", 22);
	expect("off", reach(children, other.id, "off", 5000));
	pump(children, 300, NULL, NULL);
	expect_number("two results", seen_results, 2);
	expect_number("first the ask's", (long long)result_tokens[0], 21);
	expect_number("then the now's", (long long)result_tokens[1], 22);
	expect_text("success", result_errors[1], "");

	/* A forgetting that fails is told with its own token. */
	fill(&other, "0000000000000014", "cannot");
	seen_results = 0;
	expect_number("forget", rf_children_forget(children, &other, 1, 0), 0);
	wanted = 1;
	expect("told", pump(children, 5000, results_are, &wanted));
	expect("its own token", result_tokens[0] == RF_CHILDREN_FORGET_TOKEN);
	expect_text("forget", result_errors[0], "forget");

	/* Ending: a child that ignores SIGTERM stays until it is killed. */
	fill(&other, "0000000000000011", "stubborn");
	rf_children_start(children, &other, 0);
	reach(children, other.id, "connected", 5000);
	old = log_pid(log, "connected name=stubborn", 0);
	expect("its pid", old > 0);
	expect("not all gone", rf_children_end(children) == 0);
	pump(children, 800, NULL, NULL);
	expect("stubborn is left", rf_children_end(children) == 0);
	expect_number("nothing starts while ending", rf_children_start(children, &entry, 0), ECANCELED);
	rf_children_close(children);
	expect("killed", kill(old, 0) != 0 && errno == ESRCH);

	/* A forgetting that the ending keeps from starting is told. */
	error = rf_children_open(self, lock_dir, "0123456789abcdef0123456789abcdef", &calls, &children);
	expect_number("open again", error, 0);
	fill(&other, "0000000000000015", "nas");
	rf_children_start(children, &other, 0);
	expect("connected", reach(children, other.id, "connected", 5000));
	seen_results = 0;
	expect_number("forget", rf_children_forget(children, &other, 1, 1), 0);
	rf_children_end(children);
	wanted = 1;
	expect("told while ending", pump(children, 5000, results_are, &wanted));
	expect("with the forgetting's token", result_tokens[0] == RF_CHILDREN_FORGET_TOKEN);
	rf_children_close(children);
}

/* Writes the list of servers of the home. */
static void
write_list(
	const char *directory,
	const char *names[],
	const int automatic[],
	int count)
{
	char path[PATH_MAX];
	FILE *file;
	int index;

	snprintf(path, sizeof(path), "%s/.config", directory);
	mkdir(path, 0700);
	snprintf(path, sizeof(path), "%s/.config/keiland", directory);
	mkdir(path, 0700);
	snprintf(path, sizeof(path), "%s/.config/keiland/remote-servers.json", directory);
	file = fopen(path, "w");
	if (file == NULL)
		return;
	fprintf(file, "{\"version\":1,\"servers\":[");
	for (index = 0; index < count; index++) {
		fprintf(file, "%s{\"id\":\"000000000000002%d\",\"name\":\"%s\",\"scheme\":\"sftp\",\"host\":\"h\",\"automatic\":%s}",
			index == 0 ? "" : ",", index, names[index], automatic[index] != 0 ? "true" : "false");
	}
	fprintf(file, "]}");
	fclose(file);
}

static pid_t
start_parent(
	void)
{
	pid_t pid;

	pid = fork();
	if (pid == 0)
		exit(rf_daemon_main(self));
	return pid;
}

/* The exit status of a parent within a time; -1 when it still runs. */
static int
await_parent(
	pid_t pid,
	int milliseconds)
{
	int64_t end;
	int status;

	end = now_ms() + milliseconds;
	for (;;) {
		if (waitpid(pid, &status, WNOHANG) == pid)
			return WIFEXITED(status) ? WEXITSTATUS(status) : 1000 + WTERMSIG(status);
		if (now_ms() >= end)
			return -1;
		pause_ms(10);
	}
}

static int
wait_file(
	const char *path,
	int there,
	int milliseconds)
{
	struct stat status;
	int64_t end;

	end = now_ms() + milliseconds;
	while ((stat(path, &status) == 0) != there) {
		if (now_ms() >= end)
			return 0;
		pause_ms(5);
	}

	return 1;
}

static void
touch(
	const char *path)
{
	int descriptor;

	descriptor = open(path, O_WRONLY | O_CREAT, 0600);
	if (descriptor >= 0)
		close(descriptor);
}

/* Checks the arguments and the environment of a child: no password anywhere. */
static void
check_arguments(
	pid_t pid)
{
	char path[64];
	char bytes[65536];
	size_t length;
	FILE *file;

	snprintf(path, sizeof(path), "/proc/%d/cmdline", (int)pid);
	file = fopen(path, "rb");
	length = file != NULL ? fread(bytes, 1, sizeof(bytes) - 1U, file) : 0;
	if (file != NULL)
		fclose(file);
	expect("cmdline", length > 0);
	expect_number("argv of serve", memcmp(bytes, "remotefilesd\0--serve\0", 21) == 0, 1);
	expect_number("three arguments", (long long)length, 13 + 8 + 17);
	snprintf(path, sizeof(path), "/proc/%d/environ", (int)pid);
	file = fopen(path, "rb");
	length = file != NULL ? fread(bytes, 1, sizeof(bytes) - 1U, file) : 0;
	if (file != NULL)
		fclose(file);
	expect("environ", length > 0);
	expect("no password in environ", memmem(bytes, length, "PASSWORD", 8) == NULL);
}

/* A folder of a registration that is gone, with one file in a part of it. */
static void
make_left(
	const char *directory,
	const char *id,
	const char *part)
{
	char path[PATH_MAX];

	snprintf(path, sizeof(path), "%s/.local/share/keiland/remote/%s", directory, id);
	mkdir(path, 0700);
	snprintf(path, sizeof(path), "%s/.local/share/keiland/remote/%s/%s", directory, id, part);
	mkdir(path, 0700);
	snprintf(path, sizeof(path), "%s/.local/share/keiland/remote/%s/%s/1", directory, id, part);
	touch(path);
}

static void
daemon_tests(
	const char *directory)
{
	const char *names[4] = { "one", "two", "stubborn", "manual" };
	int automatic[4] = { 1, 1, 1, 0 };
	const char *log;
	char held[PATH_MAX];
	char socket_path[PATH_MAX];
	struct sockaddr_un address;
	struct stat status;
	pid_t parent;
	pid_t second;
	pid_t child;
	pid_t two;
	int descriptor;
	int code;

	log = getenv("RF_FAKE_LOG");
	truncate(log, 0);

	/* Folders of registrations that are gone: one with a cache, one with unsent changes. */
	make_left(directory, "aaaaaaaaaaaaaaaa", "cache");
	make_left(directory, "bbbbbbbbbbbbbbbb", "edit");
	snprintf(held, sizeof(held), "%s/.local/share/keiland/remote/held", directory);
	snprintf(socket_path, sizeof(socket_path), "%s/.local/share/keiland/remote/control.sock", directory);
	write_list(directory, names, automatic, 4);

	/* Three connect at login, the manual one does not. */
	parent = start_parent();
	expect("three connect", wait_log(log, "connected name=", 3, 8000));
	pause_ms(300);
	expect_number("not the manual one", count_log(log, "name=manual"), 0);
	expect_number("nobody answers yet", count_log(log, "answers=0"), 3);
	expect("held", stat(held, &status) == 0);
	snprintf(socket_path, sizeof(socket_path), "%s/keiland-remote-boot", directory);
	expect("boot mark", stat(socket_path, &status) == 0 && status.st_size == 32 && (status.st_mode & 0777) == 0600);
	snprintf(socket_path, sizeof(socket_path), "%s/.local/share/keiland/remote/control.sock", directory);
	check_arguments(log_pid(log, "connected name=one", 0));

	/* What a removal left is cleared; unsent changes are kept. */
	expect("the left folder is cleared", wait_log(log, "forget name= folder=1 secret=0 id=aaaaaaaaaaaaaaaa", 1, 5000));
	expect_number("the unsent one is kept", count_log(log, "id=bbbbbbbbbbbbbbbb"), 0);

	/* A second parent finds the first one. */
	second = start_parent();
	expect_number("a second parent", await_parent(second, 5000), 75);

	/* One child falls; only it is started again. */
	child = log_pid(log, "connected name=one", 0);
	two = log_pid(log, "connected name=two", 0);
	expect("pids", child > 0 && two > 0);
	kill(child, SIGKILL);
	expect("one is back", wait_log(log, "connected name=one", 2, 8000));
	expect_number("two was not restarted", count_log(log, "connected name=two"), 1);
	expect("two runs", kill(two, 0) == 0);
	expect_number("two was never cut off", count_log(log, "eof"), 0);

	/* The parent is killed: the children stay, and the new parent ends them and starts them again. */
	kill(parent, SIGKILL);
	waitpid(parent, NULL, 0);
	expect("they saw the end", wait_log(log, "eof name=two", 1, 5000));
	expect("two still runs", kill(two, 0) == 0);
	parent = start_parent();
	expect("two is told to end", wait_log(log, "term name=two", 1, 8000));
	expect("new ones connect", wait_log(log, "connected name=two", 2, 8000));
	expect("one again", wait_log(log, "connected name=one", 3, 8000));

	/* The new stubborn one connects when the old one has given up the lock. */
	expect("stubborn again", wait_log(log, "connected name=stubborn", 2, 15000));

	/* SIGTERM: all gone in time, the stubborn one killed, held kept. */
	child = log_pid(log, "connected name=stubborn", 1);
	two = log_pid(log, "connected name=two", 1);
	kill(parent, SIGTERM);
	code = await_parent(parent, 5000);
	expect_number("ends with 0", code, 0);
	expect("two gone", kill(two, 0) != 0);
	expect("stubborn gone", child > 0 && kill(child, 0) != 0);
	expect("held is kept", stat(held, &status) == 0);
	expect("no socket", stat(socket_path, &status) != 0);

	/* Nothing registered: held goes, then the parent. */
	write_list(directory, names, automatic, 0);
	parent = start_parent();
	expect("held goes", wait_file(held, 0, 8000));
	expect_number("and it ends", await_parent(parent, 5000), 0);

	/* A marker that comes back in the grace takes the ending back. */
	touch(held);
	parent = start_parent();
	expect("held goes again", wait_file(held, 0, 8000));
	touch(held);
	expect_number("it stays", await_parent(parent, 1000), -1);
	expect("held stays", stat(held, &status) == 0);

	/* A client keeps it. */
	descriptor = socket(AF_UNIX, SOCK_STREAM, 0);
	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	memcpy(address.sun_path, socket_path, strnlen(socket_path, sizeof(address.sun_path) - 1U));
	expect("connect", connect(descriptor, (struct sockaddr *)&address, sizeof(address)) == 0);
	expect_number("a client keeps it", await_parent(parent, 6000), -1);
	close(descriptor);
	expect("held goes with the client", wait_file(held, 0, 8000));
	expect_number("and the parent", await_parent(parent, 5000), 0);

	/* A broken list connects nothing and the file stays. */
	snprintf(socket_path, sizeof(socket_path), "%s/.config/keiland/remote-servers.json", directory);
	{
		FILE *file;

		file = fopen(socket_path, "w");
		if (file != NULL) {
			fputs("not json", file);
			fclose(file);
		}
	}
	truncate(log, 0);
	parent = start_parent();
	expect_number("a broken list ends it idle", await_parent(parent, 8000), 0);
	expect_number("nothing was started", count_log(log, "start "), 0);
	expect_number("nothing was cleared", count_log(log, "forget name="), 0);
	expect("the file is left", stat(socket_path, &status) == 0 && status.st_size == 8);
}
