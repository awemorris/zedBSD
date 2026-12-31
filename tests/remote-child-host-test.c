/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests of the child of Remote Files (child.h).  The test plays the parent
 * over the wire and also runs the real children (children.h).  The program is
 * also the child: started with --serve, --try or --forget it runs rf_child_main
 * over descriptor 3 with a backend that asks as its host name says, on top of
 * the fake backend, with a secret store kept in files and with a fake kernel.
 *
 * Hosts:  open...    no question.
 *         secret...  asks for a password; "swordfish" is right, three tries.
 *         newkey...  asks whether to take a new key.
 *         err-WORD   fails to open with the errno of that word.
 *
 * The scheme "smb" is the same server listing shared folders, which the host
 * name says: shares-none, shares-one, shares-256, shares-257, shares-long
 * (a long Japanese note), shares-odd (names that cannot be shown), shares-big
 * (long names), shares-quote (quotes), shares-deny (EACCES), shares-cannot
 * (EOPNOTSUPP), shares-unable (the server does not list).
 *
 * Files under $HOME: busy (the number rf_mount_busy gives), mount-busy (how
 * many MOUNTs a serving child finds refused with EBUSY), mount-error (its
 * MOUNT fails with EIO), read-request (a directory the child looks into
 * through the fake kernel; the answer is read-result), secrets/.
 *
 * Run through tests/remote-child-host-test.sh with a directory to work in.
 */

#include "userland/desktop/remotefiles/child.h"
#include "userland/desktop/remotefiles/children.h"
#include "userland/desktop/remotefiles/backends.h"
#include "userland/desktop/remotefiles/mount.h"
#include "userland/desktop/remotefiles/wire.h"

#include "userland/desktop/libonline/json.h"

#include "tests/cloud-kernel-fake.h"
#include "tests/remote-backend-fake.h"

#include <keiland/keiland_secret.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <pwd.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define PASSWORD	"swordfish"

extern char **environ;

/* A child the test talks to, and what it last said. */
struct probe {
	pid_t pid;
	struct rf_wire *wire;		/* NULL: closed */
	int states;
	int failed_states;		/* how many of them said "failed" */
	char phase[16];
	char error[40];
	char path[1024];
	long long total;
	int questions;
	long long number;
	char kind[32];
	int again;
	int answered;
	int gones;
	int results;
	char result_error[40];
	long long busy;
};

static int failures;

/* The mark of the boot a START carries. */
static const char *start_boot = "0123456789abcdef0123456789abcdef";
static char self[PATH_MAX];
static const char *home;

/* Every message every child sent, to look for the password. */
static char *heard;
static size_t heard_length;

static struct rf_backend test_backend;
static struct rf_backend share_backend;

/* The result of the last test a child told, as it came. */
static char last_result[70000];
static size_t last_result_length;
static char test_hosts[64][64];
static int test_host_count;

static void expect(const char *what, int good);
static void expect_number(const char *what, long long got, long long want);
static void expect_text(const char *what, const char *got, const char *want);
static int64_t now_ms(void);
static void pause_ms(int milliseconds);
static void path_of(char *out, const char *below);
static void write_text(const char *below, const char *text);
static int read_text(const char *below, char *text, size_t size);
static void make_folder(const char *below);
static int exists(const char *below);
static void secret_path(const char *label, char *path);
static int test_open(const struct rf_target *target, const struct rf_asker *asker, struct rf_call *call, void **server);
static void steady(struct rf_info *info);
static int test_look(void *server, struct rf_call *call, const char *path, int follow, struct rf_info *info);
static int steady_name(void *context, const char *name, const struct rf_info *info);
static int test_list(void *server, struct rf_call *call, const char *path, int (*each)(void *context, const char *name, const struct rf_info *info), void *context);
static int test_open_file(void *server, struct rf_call *call, const char *path, unsigned flags, unsigned mode, struct rf_info *info, struct rf_file **file);
static void *reader_main(void *argument);
static int child_program(const char *mode);
static void spawn_probe(struct probe *probe, const char *mode, const char *id);
static void send_start(struct probe *probe, const struct rf_registration *entry, const char *use, int answers, int folder, int secret);
static void send_message(struct probe *probe, unsigned op, struct mj_value *body);
static void send_how(struct probe *probe, const char *how);
static void send_on(struct probe *probe, int on);
static void send_answer(struct probe *probe, const char *action, int yes, const char *secret, int remember);
static int pump(struct probe *probe, int milliseconds);
static int wait_phase(struct probe *probe, const char *phase, const char *error, int milliseconds);
static int wait_questions(struct probe *probe, int count, int milliseconds);
static int wait_results(struct probe *probe, int count, int milliseconds);
static int wait_gones(struct probe *probe, int count, int milliseconds);
static int finish(struct probe *probe, int milliseconds);
static void fill(struct rf_registration *entry, const char *id, const char *name, const char *host);
static int holds_password(const char *bytes, size_t length);
static void scan_tree(const char *below);
static void test_connect(void);
static void test_password(void);
static void test_nobody(void);
static void test_lock(void);
static void test_orphan(void);
static void test_occupied(void);
static void test_mount_wait(void);
static void test_words(void);
static void test_shares(void);
static void test_forget(void);
static void test_bad_start(void);
static void test_children(void);
static void test_takeover(void);
static void test_boot(void);
static void reader_open(struct userfs_session *session);

/*
 * Every child is a new process with a fake server of its own, whose change
 * times are the time it was made; they are not told, as a real server's would
 * not move between two children.
 */
static void
steady(
	struct rf_info *info)
{
	info->known &= ~(unsigned)RF_INFO_CHANGED;
}

static int
test_look(
	void *server,
	struct rf_call *call,
	const char *path,
	int follow,
	struct rf_info *info)
{
	int error;

	error = rf_fake_backend.look(server, call, path, follow, info);
	if (error == 0)
		steady(info);
	return error;
}

/* What a list passes a name on with. */
struct names {
	int (*each)(void *context, const char *name, const struct rf_info *info);
	void *context;
};

static int
steady_name(
	void *context,
	const char *name,
	const struct rf_info *info)
{
	struct names *names;
	struct rf_info told;

	names = context;
	told = *info;
	steady(&told);
	return names->each(names->context, name, &told);
}

static int
test_list(
	void *server,
	struct rf_call *call,
	const char *path,
	int (*each)(void *context, const char *name, const struct rf_info *info),
	void *context)
{
	struct names names;

	names.each = each;
	names.context = context;
	return rf_fake_backend.list(server, call, path, steady_name, &names);
}

static int
test_open_file(
	void *server,
	struct rf_call *call,
	const char *path,
	unsigned flags,
	unsigned mode,
	struct rf_info *info,
	struct rf_file **file)
{
	int error;

	error = rf_fake_backend.open_file(server, call, path, flags, mode, info, file);
	if (error == 0 && info != NULL)
		steady(info);
	return error;
}

/* The host the last connection of this child was opened to. */
static char share_host[256];

/* The abilities of the fake SMB server: it lists its shared folders, unless the host is shares-unable. */
static void
share_abilities(
	void *server,
	struct rf_abilities *abilities)
{
	rf_fake_backend.abilities(server, abilities);
	if (strcmp(share_host, "shares-unable") != 0)
		abilities->can |= RF_CAN_BROWSE;
}

static int
share_browse(
	void *server,
	struct rf_call *call,
	int (*each)(void *context, const char *name, const char *note),
	void *context)
{
	static const char *const odd[] = {
		"a/b", "es\x1b[31m", "tab\tname", "one\ntwo", "c1\xc2\x9b", "bad\xff", "", "Good Name", "写真"
	};
	char name[300];
	char note[600];
	size_t index;
	size_t count;
	int error;

	(void)server;
	(void)call;
	if (strcmp(share_host, "shares-none") == 0)
		return 0;
	if (strcmp(share_host, "shares-one") == 0)
		return each(context, "Photos", "");
	if (strcmp(share_host, "shares-deny") == 0)
		return EACCES;
	if (strcmp(share_host, "shares-cannot") == 0)
		return EOPNOTSUPP;
	if (strcmp(share_host, "shares-long") == 0) {
		note[0] = '\0';
		for (index = 0; index < 100; index++)
			strcat(note, "\xe3\x81\x82");
		return each(context, "\xe5\x86\x99\xe7\x9c\x9f", note);
	}
	if (strcmp(share_host, "shares-odd") == 0) {
		for (index = 0; index < sizeof(odd) / sizeof(odd[0]); index++) {
			error = each(context, odd[index], "note\twith\x1b");
			if (error != 0)
				return error;
		}
		memset(name, 'n', 256);
		name[256] = '\0';
		error = each(context, name, "");
		if (error != 0)
			return error;
		name[255] = '\0';
		return each(context, name, "");
	}
	if (strcmp(share_host, "shares-256") == 0 || strcmp(share_host, "shares-257") == 0) {
		count = strcmp(share_host, "shares-256") == 0 ? 256U : 257U;
		for (index = 0; index < count; index++) {
			snprintf(name, sizeof(name), "s%03zu", index);
			error = each(context, name, "");
			if (error != 0)
				return error;
		}
		return 0;
	}
	if (strcmp(share_host, "shares-big") == 0) {
		for (index = 0; index < 200; index++) {
			memset(name, 'b', 250);
			snprintf(name + 250, sizeof(name) - 250U, "%03zu", index);
			name[253] = '\0';
			error = each(context, name, "");
			if (error != 0)
				return error;
		}
		return 0;
	}
	if (strcmp(share_host, "shares-quote") == 0) {
		for (index = 0; index < 256; index++) {
			memset(name, '"', 120);
			snprintf(name + 120, sizeof(name) - 120U, "%03zu", index);
			memset(note, '\\', 127);
			note[127] = '\0';
			error = each(context, name, note);
			if (error != 0)
				return error;
		}
		return 0;
	}

	return EADDRNOTAVAIL;
}

/* The test's own list of protocols: the fake one behind questions. */
const struct rf_backend *
rf_backend_find(
	const char *scheme)
{
	if (strcmp(scheme, "smb") == 0) {
		share_backend = rf_fake_backend;
		share_backend.scheme = "smb";
		share_backend.open = test_open;
		share_backend.look = test_look;
		share_backend.browse = share_browse;
		share_backend.abilities = share_abilities;
		return &share_backend;
	}
	if (strcmp(scheme, "sftp") != 0)
		return NULL;
	test_backend = rf_fake_backend;
	test_backend.scheme = "sftp";
	test_backend.open = test_open;
	test_backend.look = test_look;
	test_backend.list = test_list;
	test_backend.open_file = test_open_file;
	return &test_backend;
}

/* The mount's count of open files, from $HOME/busy. */
unsigned __wrap_rf_mount_busy(struct rf_mount *mount);

unsigned
__wrap_rf_mount_busy(
	struct rf_mount *mount)
{
	char text[32];

	(void)mount;
	if (read_text("busy", text, sizeof(text)) == 0)
		return 0U;
	return (unsigned)atoi(text);
}

/* The reader is done before the fake kernel is taken away. */
static pthread_t reader;
static int reader_running;

int __real_userfs_session_open(const struct userfs_options *options, const struct userfs_operations *operations, void *context,
			       struct userfs_session **result);
int __wrap_userfs_session_open(const struct userfs_options *options, const struct userfs_operations *operations, void *context,
			       struct userfs_session **result);

/* A MOUNT that fails otherwise than with EBUSY, from $HOME/mount-error. */
int
__wrap_userfs_session_open(
	const struct userfs_options *options,
	const struct userfs_operations *operations,
	void *context,
	struct userfs_session **result)
{
	char text[32];

	if (read_text("mount-error", text, sizeof(text)) != 0)
		return EIO;
	return __real_userfs_session_open(options, operations, context, result);
}

void __real_userfs_session_close(struct userfs_session *session);
void __wrap_userfs_session_close(struct userfs_session *session);

void
__wrap_userfs_session_close(
	struct userfs_session *session)
{
	if (reader_running != 0)
		pthread_join(reader, NULL);
	reader_running = 0;
	__real_userfs_session_close(session);
}

/* The secret store: one file for each label. */
int
kl_secret_save(
	const char *label,
	const void *secret,
	size_t size)
{
	char path[PATH_MAX];
	FILE *file;

	secret_path(label, path);
	file = fopen(path, "w");
	if (file == NULL)
		return EIO;
	fwrite(secret, 1, size, file);
	fclose(file);
	return 0;
}

int
kl_secret_load(
	const char *label,
	void *secret,
	size_t *size)
{
	char path[PATH_MAX];
	FILE *file;
	size_t length;

	secret_path(label, path);
	file = fopen(path, "r");
	if (file == NULL)
		return ENOENT;
	length = fread(secret, 1, *size, file);
	fclose(file);
	if (length == 0)
		return ENOENT;
	*size = length;
	return 0;
}

/* Erased is empty. */
int
kl_secret_erase(
	const char *label)
{
	return kl_secret_save(label, "", 0);
}

int
main(
	int argc,
	char **argv)
{
	ssize_t length;

	signal(SIGPIPE, SIG_IGN);
	home = getenv("HOME");
	if (argc >= 2 && strncmp(argv[1], "--", 2) == 0)
		return child_program(argv[1]);
	if (argc != 2) {
		fprintf(stderr, "usage: %s directory\n", argv[0]);
		return 2;
	}

	length = readlink("/proc/self/exe", self, sizeof(self) - 1U);
	if (length <= 0)
		return 2;
	self[length] = '\0';
	setenv("HOME", argv[1], 1);
	home = getenv("HOME");
	make_folder("secrets");

	test_connect();
	test_password();
	test_nobody();
	test_lock();
	test_orphan();
	test_occupied();
	test_mount_wait();
	test_words();
	test_shares();
	test_forget();
	test_bad_start();
	test_children();
	test_takeover();
	test_boot();

	expect("no password in what the children said", holds_password(heard, heard_length) == 0);
	scan_tree(".local");
	scan_tree("child-stderr");
	free(heard);
	if (failures != 0) {
		fprintf(stderr, "%d checks failed in %s\n", failures, home);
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

static void
path_of(
	char *out,
	const char *below)
{
	snprintf(out, PATH_MAX, "%s/%s", home, below);
}

static void
write_text(
	const char *below,
	const char *text)
{
	char path[PATH_MAX];
	FILE *file;

	path_of(path, below);
	file = fopen(path, "w");
	if (file == NULL)
		return;
	fputs(text, file);
	fclose(file);
}

static int
read_text(
	const char *below,
	char *text,
	size_t size)
{
	char path[PATH_MAX];
	FILE *file;
	size_t length;

	path_of(path, below);
	file = fopen(path, "r");
	if (file == NULL)
		return 0;
	length = fread(text, 1, size - 1U, file);
	fclose(file);
	text[length] = '\0';
	return length != 0;
}

static void
make_folder(
	const char *below)
{
	char path[PATH_MAX];

	path_of(path, below);
	mkdir(path, 0700);
}

static int
exists(
	const char *below)
{
	char path[PATH_MAX];
	struct stat status;

	path_of(path, below);
	return lstat(path, &status) == 0;
}

static void
secret_path(
	const char *label,
	char *path)
{
	unsigned long long hash;
	const char *at;

	hash = 1469598103934665603ULL;
	for (at = label; *at != '\0'; at++)
		hash = (hash ^ (unsigned char)*at) * 1099511628211ULL;
	snprintf(path, PATH_MAX, "%s/secrets/%016llx", home, hash);
}

/* The errno of each word of the table, as a server would refuse. */
static int
refusal(
	const char *word,
	struct rf_call *call)
{
	static const struct {
		const char *word;
		int error;
		const char *detail;
	} table[] = {
		{ "name", EADDRNOTAVAIL, "" },
		{ "refused", ECONNREFUSED, "" },
		{ "route", EHOSTUNREACH, "" },
		{ "netdown", ENETDOWN, "" },
		{ "slow", ETIMEDOUT, "" },
		{ "password", EPERM, "password: no" },
		{ "method", EPERM, "method: none" },
		{ "keychanged", EPERM, "key-changed: f line 1" },
		{ "keyrevoked", EPERM, "key-revoked: f line 1" },
		{ "guest", EPERM, "guest: refused" },
		{ "odd", EPERM, "something else \xff\x01" },
		{ "canceled", ECANCELED, "" },
		{ "version", EPROTONOSUPPORT, "" },
		{ "nofiles", EOPNOTSUPP, "" },
		{ "missing", ENOENT, "" },
		{ "notdir", ENOTDIR, "" },
		{ "noshare", ENOENT, "STATUS_BAD_NETWORK_NAME" },
		{ "notdisk", ENOTDIR, "share: not a disk share" },
		{ "nofolder", ENOENT, "STATUS_OBJECT_NAME_NOT_FOUND" },
		{ "nopath", ENOENT, "STATUS_OBJECT_PATH_NOT_FOUND" },
		{ "afile", ENOTDIR, "folder: not a folder" },
		{ "access", EACCES, "" },
		{ "lost", ENOTCONN, "" }
	};
	size_t index;

	for (index = 0; index < sizeof(table) / sizeof(table[0]); index++) {
		if (strcmp(table[index].word, word) != 0)
			continue;
		snprintf(call->detail, sizeof(call->detail), "%s", table[index].detail);
		return table[index].error;
	}

	return EIO;
}

/* Asks as the host name says, then opens the fake server. */
static int
test_open(
	const struct rf_target *target,
	const struct rf_asker *asker,
	struct rf_call *call,
	void **server)
{
	struct rf_question question;
	struct rf_answer answer;
	char subject[512];
	int attempt;
	int index;
	int error;

	if (strncmp(target->host, "err-", 4) == 0)
		return refusal(target->host + 4, call);
	snprintf(share_host, sizeof(share_host), "%s", target->host);

	/* The fake server's files are made at its first connection. */
	for (index = 0; index < test_host_count; index++) {
		if (strcmp(test_hosts[index], target->host) == 0)
			break;
	}
	if (index == test_host_count && test_host_count < 64) {
		snprintf(test_hosts[test_host_count++], 64, "%s", target->host);
		rf_fake_reset(target->host);
		rf_fake_put(target->host, "docs/a.txt", "hello", 5, 0644, 1700000000);
	}

	snprintf(subject, sizeof(subject), "tester@%s", target->host);
	memset(&question, 0, sizeof(question));
	question.subject = subject;
	if (strncmp(target->host, "secret", 6) == 0) {
		question.kind = RF_ASK_PASSWORD;
		question.detail = "Password:";
		for (attempt = 0; attempt < 3; attempt++) {
			memset(&answer, 0, sizeof(answer));
			question.again = attempt > 0;
			error = asker->ask(asker->context, &question, &answer);
			if (error != 0)
				return error;
			if (strcmp(answer.secret, PASSWORD) == 0)
				break;
			explicit_bzero(&answer, sizeof(answer));
		}

		explicit_bzero(&answer, sizeof(answer));
		if (attempt == 3) {
			snprintf(call->detail, sizeof(call->detail), "password: wrong");
			return EPERM;
		}
	} else if (strncmp(target->host, "newkey", 6) == 0) {
		question.kind = RF_ASK_NEW_KEY;
		question.detail = "ED25519 SHA256:abc";
		memset(&answer, 0, sizeof(answer));
		error = asker->ask(asker->context, &question, &answer);
		if (error != 0)
			return error;
		if (answer.yes == 0)
			return ECANCELED;
	}

	return rf_fake_backend.open(target, asker, call, server);
}

/* In a serving child: looks into the mount through the fake kernel when the test asks. */
static void *
reader_main(
	void *argument)
{
	struct userfs_session *session;
	struct userfs_attr attr;
	struct fake_entry *entries;
	char directory[PATH_MAX];
	char result[128];
	size_t count;
	int error;

	(void)argument;
	while (read_text("read-request", directory, sizeof(directory)) == 0)
		pause_ms(20);
	write_text("read-request", "");
	if (strncmp(directory, "open ", 5) == 0) {
		error = fake_session_wait(directory + 5, &session);
		if (error == 0)
			reader_open(session);
		return NULL;
	}

	error = fake_session_wait(directory, &session);
	if (error != 0)
		return NULL;
	entries = NULL;
	count = 0;
	error = fake_list(session, "docs", &entries, &count);
	if (error == 0)
		error = fake_stat(session, "docs/a.txt", &attr);
	snprintf(result, sizeof(result), "%d %zu %llu", error, count, error == 0 ? (unsigned long long)attr.size : 0ULL);
	free(entries);
	write_text("read-result", result);
	return NULL;
}

static int
child_program(
	const char *mode)
{
	char request[64];

	/* The reader only waits when the test asks for a read of this child. */
	if (strcmp(mode, "--serve") == 0 && read_text("reader", request, sizeof(request)) != 0) {
		write_text("reader", "");
		if (pthread_create(&reader, NULL, reader_main, NULL) == 0)
			reader_running = 1;
	}

	/* The MOUNTs of this child that are refused, as when an earlier child's files are open. */
	if (strcmp(mode, "--serve") == 0 && read_text("mount-busy", request, sizeof(request)) != 0)
		fake_busy_opens((unsigned)atoi(request));

	return rf_child_main(3);
}

static void
spawn_probe(
	struct probe *probe,
	const char *mode,
	const char *id)
{
	posix_spawn_file_actions_t actions;
	char errors[PATH_MAX];
	char mode_text[16];
	char id_text[32];
	char name[] = "remotefilesd";
	char *arguments[4];
	int descriptors[2];

	memset(probe, 0, sizeof(*probe));
	if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, descriptors) != 0)
		return;
	if (descriptors[1] == 3) {
		descriptors[1] = fcntl(3, F_DUPFD_CLOEXEC, 4);
		close(3);
	}

	snprintf(mode_text, sizeof(mode_text), "%s", mode);
	snprintf(id_text, sizeof(id_text), "%s", id);
	arguments[0] = name;
	arguments[1] = mode_text;
	arguments[2] = id[0] != '\0' ? id_text : NULL;
	arguments[3] = NULL;
	path_of(errors, "child-stderr");
	posix_spawn_file_actions_init(&actions);
	posix_spawn_file_actions_adddup2(&actions, descriptors[1], 3);
	posix_spawn_file_actions_addopen(&actions, 2, errors, O_WRONLY | O_CREAT | O_APPEND, 0600);
	if (posix_spawn(&probe->pid, self, &actions, NULL, arguments, environ) != 0)
		probe->pid = 0;
	posix_spawn_file_actions_destroy(&actions);
	close(descriptors[1]);
	if (rf_wire_open(descriptors[0], &probe->wire) != 0)
		probe->wire = NULL;
	expect("a child is started", probe->pid != 0 && probe->wire != NULL);
}

static void
send_message(
	struct probe *probe,
	unsigned op,
	struct mj_value *body)
{
	if (probe->wire != NULL) {
		rf_wire_send(probe->wire, op, body, 1);
		rf_wire_step(probe->wire, 0);
	}
	mj_free(body);
}

static void
send_start(
	struct probe *probe,
	const struct rf_registration *entry,
	const char *use,
	int answers,
	int folder,
	int secret)
{
	struct mj_value *body;
	struct mj_value *server;

	body = mj_new(MJ_OBJECT);
	server = mj_new(MJ_OBJECT);
	rf_registration_to_json(entry, server);
	mj_attach(body, "server", server);
	ol_json_set_text(body, "use", use);
	ol_json_set_text(body, "boot", start_boot);
	ol_json_set_boolean(body, "answers", answers);
	ol_json_set_boolean(body, "forget_folder", folder);
	ol_json_set_boolean(body, "forget_secret", secret);
	send_message(probe, RF_WIRE_START, body);
}

static void
send_how(
	struct probe *probe,
	const char *how)
{
	struct mj_value *body;

	body = mj_new(MJ_OBJECT);
	ol_json_set_text(body, "how", how);
	send_message(probe, RF_WIRE_DISCONNECT, body);
}

static void
send_on(
	struct probe *probe,
	int on)
{
	struct mj_value *body;

	body = mj_new(MJ_OBJECT);
	ol_json_set_boolean(body, "on", on);
	send_message(probe, RF_WIRE_ANSWERS, body);
}

static void
send_answer(
	struct probe *probe,
	const char *action,
	int yes,
	const char *secret,
	int remember)
{
	struct mj_value *body;

	body = mj_new(MJ_OBJECT);
	ol_json_set_integer(body, "number", probe->number);
	ol_json_set_text(body, "action", action);
	ol_json_set_boolean(body, "yes", yes);
	ol_json_set_text(body, "user", "");
	ol_json_set_text(body, "secret", secret);
	ol_json_set_boolean(body, "remember", remember);
	send_message(probe, RF_WIRE_ANSWER, body);
}

static void
copy_field(
	struct mj_value *body,
	const char *key,
	char *out,
	size_t size)
{
	const char *text;

	text = ol_json_text(body, key);
	snprintf(out, size, "%s", text != NULL ? text : "");
}

/* Takes one message from the child; 1 taken, 0 nothing in time, -1 the wire closed. */
static int
pump(
	struct probe *probe,
	int milliseconds)
{
	struct mj_value *body;
	struct pollfd fds[1];
	int64_t end;
	char *json;
	char *grown;
	size_t length;
	unsigned op;
	int64_t number;
	int flag;

	if (probe->wire == NULL)
		return -1;
	end = now_ms() + milliseconds;
	for (;;) {
		if (rf_wire_take(probe->wire, &op, &json, &length) != 0)
			break;
		if (now_ms() >= end)
			return 0;
		fds[0].fd = rf_wire_descriptor(probe->wire);
		fds[0].events = rf_wire_wants(probe->wire);
		fds[0].revents = 0;
		poll(fds, 1, 10);
		if (rf_wire_step(probe->wire, fds[0].revents) != 0) {
			if (rf_wire_take(probe->wire, &op, &json, &length) != 0)
				break;
			rf_wire_close(probe->wire);
			probe->wire = NULL;
			return -1;
		}
	}

	if (op == RF_WIRE_RESULT && length < sizeof(last_result)) {
		memcpy(last_result, json, length);
		last_result[length] = '\0';
	}

	grown = realloc(heard, heard_length + length);
	if (grown != NULL) {
		heard = grown;
		memcpy(heard + heard_length, json, length);
		heard_length += length;
	}

	body = NULL;
	expect("a child says JSON", ol_json_parse(json, length, &body) == 0);
	free(json);
	number = 0;
	if (op == RF_WIRE_STATE) {
		probe->states++;
		copy_field(body, "phase", probe->phase, sizeof(probe->phase));
		if (strcmp(probe->phase, "failed") == 0)
			probe->failed_states++;
		copy_field(body, "error", probe->error, sizeof(probe->error));
		copy_field(body, "path", probe->path, sizeof(probe->path));
		ol_json_integer(body, "total", &number);
		probe->total = number;
	} else if (op == RF_WIRE_QUESTION) {
		probe->questions++;
		ol_json_integer(body, "number", &number);
		probe->number = number;
		copy_field(body, "kind", probe->kind, sizeof(probe->kind));
		flag = 0;
		ol_json_boolean(body, "again", &flag);
		probe->again = flag;
		flag = 0;
		ol_json_boolean(body, "answered", &flag);
		probe->answered = flag;
	} else if (op == RF_WIRE_QUESTION_GONE) {
		probe->gones++;
	} else if (op == RF_WIRE_RESULT) {
		probe->results++;
		last_result_length = length;
		copy_field(body, "error", probe->result_error, sizeof(probe->result_error));
		ol_json_integer(body, "busy", &number);
		probe->busy = number;
	}

	mj_free(body);
	return 1;
}

static int
wait_phase(
	struct probe *probe,
	const char *phase,
	const char *error,
	int milliseconds)
{
	int64_t end;

	end = now_ms() + milliseconds;
	for (;;) {
		if (strcmp(probe->phase, phase) == 0 && (error == NULL || strcmp(probe->error, error) == 0))
			return 1;
		if (now_ms() >= end || pump(probe, 50) < 0)
			return strcmp(probe->phase, phase) == 0 && (error == NULL || strcmp(probe->error, error) == 0);
	}
}

static int
wait_questions(
	struct probe *probe,
	int count,
	int milliseconds)
{
	int64_t end;

	end = now_ms() + milliseconds;
	while (probe->questions < count && now_ms() < end) {
		if (pump(probe, 50) < 0)
			break;
	}
	return probe->questions >= count;
}

static int
wait_results(
	struct probe *probe,
	int count,
	int milliseconds)
{
	int64_t end;

	end = now_ms() + milliseconds;
	while (probe->results < count && now_ms() < end) {
		if (pump(probe, 50) < 0)
			break;
	}
	return probe->results >= count;
}

static int
wait_gones(
	struct probe *probe,
	int count,
	int milliseconds)
{
	int64_t end;

	end = now_ms() + milliseconds;
	while (probe->gones < count && now_ms() < end) {
		if (pump(probe, 50) < 0)
			break;
	}
	return probe->gones >= count;
}

/* The exit status of a child, taking what it still says; -1 when it does not end. */
static int
finish(
	struct probe *probe,
	int milliseconds)
{
	int64_t end;
	int status;
	int result;

	end = now_ms() + milliseconds;
	result = -1;
	while (probe->pid != 0) {
		if (waitpid(probe->pid, &status, WNOHANG) == probe->pid) {
			result = WIFEXITED(status) ? WEXITSTATUS(status) : 1000 + WTERMSIG(status);
			probe->pid = 0;
			break;
		}
		if (now_ms() >= end)
			break;
		if (pump(probe, 20) <= 0)
			pause_ms(5);
	}

	while (pump(probe, 100) > 0)
		;
	if (probe->pid != 0) {
		kill(probe->pid, SIGKILL);
		waitpid(probe->pid, &status, 0);
		probe->pid = 0;
	}
	rf_wire_close(probe->wire);
	probe->wire = NULL;
	return result;
}

static void
fill(
	struct rf_registration *entry,
	const char *id,
	const char *name,
	const char *host)
{
	memset(entry, 0, sizeof(*entry));
	snprintf(entry->id, sizeof(entry->id), "%s", id);
	snprintf(entry->name, sizeof(entry->name), "%s", name);
	snprintf(entry->place.scheme, sizeof(entry->place.scheme), "sftp");
	snprintf(entry->place.host, sizeof(entry->place.host), "%s", host);
	entry->automatic = 1;
	entry->remember = 1;
}

static int
holds_password(
	const char *bytes,
	size_t length)
{
	return bytes != NULL && memmem(bytes, length, PASSWORD, strlen(PASSWORD)) != NULL;
}

/* Looks for the password in every file below; the secret store is elsewhere. */
static void
scan_tree(
	const char *below)
{
	char path[PATH_MAX];
	char next[PATH_MAX];
	char bytes[8192];
	struct dirent *found;
	struct stat status;
	DIR *folder;
	FILE *file;
	size_t length;

	path_of(path, below);
	if (lstat(path, &status) != 0)
		return;
	if (S_ISREG(status.st_mode)) {
		file = fopen(path, "r");
		if (file == NULL)
			return;
		length = fread(bytes, 1, sizeof(bytes), file);
		fclose(file);
		expect("no password in a file", holds_password(bytes, length) == 0);
		return;
	}
	if (!S_ISDIR(status.st_mode))
		return;
	folder = opendir(path);
	if (folder == NULL)
		return;
	while ((found = readdir(folder)) != NULL) {
		if (strcmp(found->d_name, ".") == 0 || strcmp(found->d_name, "..") == 0)
			continue;
		snprintf(next, sizeof(next), "%s/%s", below, found->d_name);
		scan_tree(next);
	}
	closedir(folder);
}

/* One connects, mounts and is looked into; busy files keep it; then it leaves. */
static void
test_connect(
	void)
{
	struct rf_registration entry;
	struct probe probe;
	char want[PATH_MAX];
	char text[128];
	int64_t end;

	fill(&entry, "00000000000000a1", "alpha", "open-a");
	write_text("reader", "1");
	spawn_probe(&probe, "--serve", entry.id);
	send_start(&probe, &entry, "serve", 0, 0, 0);
	expect("connected", wait_phase(&probe, "connected", "", 10000));
	path_of(want, "Servers/alpha");
	expect_text("its path", probe.path, want);
	end = now_ms() + 5000;
	while (probe.total == 0 && now_ms() < end)
		pump(&probe, 50);
	expect("its space", probe.total > 0);

	write_text("read-request", probe.path);
	end = now_ms() + 5000;
	while (read_text("read-result", text, sizeof(text)) == 0 && now_ms() < end)
		pump(&probe, 50);
	expect_text("looked into", text, "0 1 5");

	expect("its lock", read_text(".local/share/keiland/remote/00000000000000a1/pid.lock", text, sizeof(text)) != 0);
	expect_number("its pid in the lock", atol(text), (long)probe.pid);

	write_text("busy", "2");
	send_how(&probe, "ask");
	expect("a result", wait_results(&probe, 1, 5000));
	expect_number("two files are open", probe.busy, 2);
	expect("still running", waitpid(probe.pid, NULL, WNOHANG) == 0 && exists("Servers/alpha"));
	write_text("busy", "0");
	send_how(&probe, "ask");
	expect("a second result", wait_results(&probe, 2, 5000));
	expect_number("none open", probe.busy, 0);
	expect_number("exit", finish(&probe, 10000), 0);
	expect("the directory is gone", exists("Servers/alpha") == 0);
}

static void
test_password(
	void)
{
	struct rf_registration entry;
	struct probe probe;
	char label[KL_SECRET_LABEL_MAX];
	char path[PATH_MAX];
	char text[64];
	FILE *file;

	fill(&entry, "00000000000000b1", "beta", "secret-b");
	expect("a label", rf_registration_label(&entry, RF_ASK_PASSWORD, "tester@secret-b", label, sizeof(label)) == 0);
	secret_path(label, path);

	/* A wrong one, then the right one, which is kept. */
	spawn_probe(&probe, "--serve", entry.id);
	send_start(&probe, &entry, "serve", 1, 0, 0);
	expect("asked", wait_questions(&probe, 1, 10000));
	expect_text("a password", probe.kind, "password");
	expect_number("first time", probe.again, 0);
	expect_number("somebody answers", probe.answered, 1);
	expect("the phase is question", wait_phase(&probe, "question", "", 5000));
	send_answer(&probe, "answer", 1, "nope", 1);
	expect("asked again", wait_questions(&probe, 2, 5000));
	expect_number("again", probe.again, 1);
	send_answer(&probe, "answer", 1, PASSWORD, 1);
	expect("connected with it", wait_phase(&probe, "connected", "", 10000));
	send_how(&probe, "now");
	expect_number("exit", finish(&probe, 10000), 0);
	text[0] = '\0';
	file = fopen(path, "r");
	if (file != NULL) {
		if (fgets(text, sizeof(text), file) == NULL)
			text[0] = '\0';
		fclose(file);
	}
	expect_text("kept", text, PASSWORD);

	/* The kept one works with nobody there. */
	spawn_probe(&probe, "--serve", entry.id);
	send_start(&probe, &entry, "serve", 0, 0, 0);
	expect("connected with the kept one", wait_phase(&probe, "connected", "", 10000));
	expect_number("nothing asked", probe.questions, 0);
	send_how(&probe, "now");
	finish(&probe, 10000);

	/* A kept one that is wrong: nobody there, then somebody. */
	kl_secret_save(label, "old", 3);
	spawn_probe(&probe, "--serve", entry.id);
	send_start(&probe, &entry, "serve", 0, 0, 0);
	expect("asked with nobody", wait_questions(&probe, 1, 10000));
	expect_number("nobody waits", probe.answered, 0);
	expect_number("after the kept one", probe.again, 1);
	expect("question phase", wait_phase(&probe, "question", "", 5000));
	send_on(&probe, 1);
	expect("asked somebody", wait_questions(&probe, 2, 10000));
	expect_number("somebody waits", probe.answered, 1);
	send_answer(&probe, "answer", 1, PASSWORD, 1);
	expect("connected", wait_phase(&probe, "connected", "", 10000));
	send_how(&probe, "now");
	finish(&probe, 10000);
	expect("replaced", kl_secret_load(label, text, &(size_t){ sizeof(text) }) == 0 && strncmp(text, PASSWORD, 9) == 0);
}

static void
test_nobody(
	void)
{
	struct rf_registration entry;
	struct probe probe;
	int64_t start;

	fill(&entry, "00000000000000c1", "gamma", "secret-c");
	entry.remember = 0;
	spawn_probe(&probe, "--serve", entry.id);
	send_start(&probe, &entry, "serve", 0, 0, 0);
	expect("asked with nobody", wait_questions(&probe, 1, 10000));
	expect_number("nobody waits", probe.answered, 0);
	expect("question phase", wait_phase(&probe, "question", "", 5000));

	/* Somebody, who does not answer in time. */
	send_on(&probe, 1);
	expect("asked again", wait_questions(&probe, 2, 10000));
	expect_number("somebody", probe.answered, 1);
	expect("the question goes", wait_gones(&probe, 1, 9000));
	expect("still a question", wait_phase(&probe, "question", "", 5000));

	/* A retry asks again; giving up fails. */
	send_message(&probe, RF_WIRE_RETRY, mj_new(MJ_OBJECT));
	expect("asked after the retry", wait_questions(&probe, 3, 10000));
	send_answer(&probe, "cancel", 0, "", 0);
	expect("failed", wait_phase(&probe, "failed", "canceled", 5000));

	/* SIGTERM while a question waits ends it at once. */
	send_message(&probe, RF_WIRE_RETRY, mj_new(MJ_OBJECT));
	expect("asked once more", wait_questions(&probe, 4, 10000));
	start = now_ms();
	kill(probe.pid, SIGTERM);
	expect_number("exit", finish(&probe, 5000), 0);
	expect("within a second", now_ms() - start < 1500);
	expect("never mounted", exists("Servers/gamma") == 0);
}

static void
test_lock(
	void)
{
	struct rf_registration entry;
	struct probe probe;
	char path[PATH_MAX];
	int held;

	fill(&entry, "00000000000000d1", "delta", "open-d");
	make_folder(".local/share/keiland/remote/00000000000000d1");
	path_of(path, ".local/share/keiland/remote/00000000000000d1/pid.lock");
	held = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
	expect("the test holds the lock", held >= 0 && flock(held, LOCK_EX | LOCK_NB) == 0);
	spawn_probe(&probe, "--serve", entry.id);
	send_start(&probe, &entry, "serve", 0, 0, 0);
	expect("connecting", wait_phase(&probe, "connecting", "", 10000));
	while (pump(&probe, 300) > 0)
		;
	expect_text("it waits", probe.phase, "connecting");
	close(held);
	expect("then connects", wait_phase(&probe, "connected", "", 10000));
	send_how(&probe, "now");
	finish(&probe, 10000);
}

/* The parent goes: the mount stays a while, then the child ends. */
static void
test_orphan(
	void)
{
	struct rf_registration entry;
	struct probe probe;
	int64_t start;
	pid_t pid;
	int status;

	fill(&entry, "00000000000000e1", "epsilon", "open-e");
	spawn_probe(&probe, "--serve", entry.id);
	send_start(&probe, &entry, "serve", 1, 0, 0);
	expect("connected", wait_phase(&probe, "connected", "", 10000));
	pid = probe.pid;
	start = now_ms();
	rf_wire_close(probe.wire);
	probe.wire = NULL;
	pause_ms(400);
	expect("the mount stays", exists("Servers/epsilon") && waitpid(pid, &status, WNOHANG) == 0);
	while (waitpid(pid, &status, WNOHANG) == 0 && now_ms() - start < 10000)
		pause_ms(20);
	expect("it ends by itself", WIFEXITED(status) && WEXITSTATUS(status) == 0);
	expect("after its time", now_ms() - start >= 1100);
	expect("its directory is gone", exists("Servers/epsilon") == 0);
}

static void
test_occupied(
	void)
{
	struct rf_registration entry;
	struct probe probe;
	char from[PATH_MAX];
	char to[PATH_MAX];

	fill(&entry, "00000000000000f1", "occ", "open-f");
	make_folder("Servers");
	make_folder("Servers/occ");
	write_text("Servers/occ/mine", "x");
	spawn_probe(&probe, "--serve", entry.id);
	send_start(&probe, &entry, "serve", 0, 0, 0);
	expect("occupied", wait_phase(&probe, "failed", "occupied", 10000));
	path_of(from, "Servers/occ/mine");
	path_of(to, "moved");
	expect("the user's file is there", rename(from, to) == 0);
	send_message(&probe, RF_WIRE_RETRY, mj_new(MJ_OBJECT));
	expect("connected after it left", wait_phase(&probe, "connected", "", 10000));
	send_how(&probe, "now");
	finish(&probe, 10000);
}

/*
 * While an earlier mount is in use the child stays connecting and mounts when
 * it is free; a SIGTERM ends it meanwhile; another error of the mount fails it.
 */
static void
test_mount_wait(
	void)
{
	struct rf_registration entry;
	struct probe probe;
	int64_t start;

	/* Refused a while, then free. */
	fill(&entry, "00000000000000a7", "waits", "open-m1");
	write_text("mount-busy", "25");
	spawn_probe(&probe, "--serve", entry.id);
	send_start(&probe, &entry, "serve", 0, 0, 0);
	expect("connecting while busy", wait_phase(&probe, "connecting", "", 10000));
	while (pump(&probe, 200) > 0)
		;
	expect("connected once free", wait_phase(&probe, "connected", "", 10000));
	expect_number("never failed", probe.failed_states, 0);
	send_how(&probe, "now");
	expect_number("exit", finish(&probe, 10000), 0);

	/* Ended while it waits. */
	fill(&entry, "00000000000000a8", "waits-end", "open-m2");
	write_text("mount-busy", "1000000");
	spawn_probe(&probe, "--serve", entry.id);
	send_start(&probe, &entry, "serve", 0, 0, 0);
	expect("connecting while busy", wait_phase(&probe, "connecting", "", 10000));
	while (pump(&probe, 300) > 0)
		;
	expect_text("still connecting", probe.phase, "connecting");
	start = now_ms();
	kill(probe.pid, SIGTERM);
	expect_number("exit", finish(&probe, 5000), 0);
	expect("within three seconds", now_ms() - start < 3000);
	write_text("mount-busy", "");

	/* Not a matter of waiting. */
	fill(&entry, "00000000000000a9", "waits-not", "open-m3");
	write_text("mount-error", "1");
	spawn_probe(&probe, "--serve", entry.id);
	send_start(&probe, &entry, "serve", 0, 0, 0);
	expect("failed", wait_phase(&probe, "failed", "mount", 10000));
	send_how(&probe, "now");
	expect_number("exit", finish(&probe, 10000), 0);
	write_text("mount-error", "");
}

/* One test of a connection; the word of its result. */
static void
try_one(
	const char *host,
	const char *place,
	const char *folder,
	const char *want)
{
	struct rf_registration entry;
	struct probe probe;

	fill(&entry, "", "try", host);
	snprintf(entry.place.place, sizeof(entry.place.place), "%s", place);
	snprintf(entry.place.folder, sizeof(entry.place.folder), "%s", folder);
	spawn_probe(&probe, "--try", "");
	send_start(&probe, &entry, "test", 1, 0, 0);
	expect(host, wait_results(&probe, 1, 10000));
	expect_text(host, probe.result_error, want);
	expect_number(host, finish(&probe, 10000), 0);
}

static void
test_words(
	void)
{
	static const char *const table[][2] = {
		{ "open-w", "" },
		{ "err-name", "name" },
		{ "err-refused", "refused" },
		{ "err-route", "route" },
		{ "err-netdown", "route" },
		{ "err-slow", "slow" },
		{ "err-password", "password" },
		{ "err-method", "method" },
		{ "err-keychanged", "key-changed" },
		{ "err-keyrevoked", "key-changed" },
		{ "err-guest", "guest" },
		{ "err-odd", "lost" },
		{ "err-canceled", "canceled" },
		{ "err-version", "version" },
		{ "err-nofiles", "no-files" },
		{ "err-missing", "folder" },
		{ "err-notdir", "folder" },
		{ "err-access", "access" },
		{ "err-lost", "lost" }
	};
	struct rf_registration entry;
	struct probe probe;
	size_t index;

	for (index = 0; index < sizeof(table) / sizeof(table[0]); index++)
		try_one(table[index][0], "", "", table[index][1]);
	try_one("err-missing", "share", "", "share");

	/* A folder in a share: what is missing is told apart. */
	try_one("err-noshare", "share", "dir", "share");
	try_one("err-notdisk", "share", "dir", "share");
	try_one("err-nofolder", "share", "dir", "folder");
	try_one("err-nopath", "share", "dir/inner", "folder");
	try_one("err-afile", "share", "file.txt", "folder");

	/* A test asks and is answered; a new key taken or not. */
	fill(&entry, "", "try", "secret-w");
	spawn_probe(&probe, "--try", "");
	send_start(&probe, &entry, "test", 1, 0, 0);
	expect("asked", wait_questions(&probe, 1, 10000));
	send_answer(&probe, "answer", 1, PASSWORD, 1);
	expect("a result", wait_results(&probe, 1, 10000));
	expect_text("success", probe.result_error, "");
	finish(&probe, 10000);

	fill(&entry, "", "try", "newkey-w");
	spawn_probe(&probe, "--try", "");
	send_start(&probe, &entry, "test", 1, 0, 0);
	expect("asked about the key", wait_questions(&probe, 1, 10000));
	expect_text("a new key", probe.kind, "new-key");
	send_answer(&probe, "answer", 0, "", 0);
	expect("a result", wait_results(&probe, 1, 10000));
	expect_text("not taken", probe.result_error, "canceled");
	finish(&probe, 10000);

	/* Nobody to answer, and given up. */
	fill(&entry, "", "try", "secret-n");
	spawn_probe(&probe, "--try", "");
	send_start(&probe, &entry, "test", 0, 0, 0);
	expect("a result", wait_results(&probe, 1, 10000));
	expect_text("nobody", probe.result_error, "canceled");
	finish(&probe, 10000);

	fill(&entry, "", "try", "secret-d");
	spawn_probe(&probe, "--try", "");
	send_start(&probe, &entry, "test", 1, 0, 0);
	expect("asked", wait_questions(&probe, 1, 10000));
	send_how(&probe, "now");
	expect("a result", wait_results(&probe, 1, 10000));
	expect_text("given up", probe.result_error, "canceled");
	expect_number("exit", finish(&probe, 10000), 0);
}

/* One test of a smb connection; the result is left in last_result. */
static struct mj_value *
list_one(
	const char *host,
	const char *place,
	const char *want)
{
	struct rf_registration entry;
	struct probe probe;
	struct mj_value *body;

	fill(&entry, "", "try", host);
	snprintf(entry.place.scheme, sizeof(entry.place.scheme), "smb");
	snprintf(entry.place.place, sizeof(entry.place.place), "%s", place);
	spawn_probe(&probe, "--try", "");
	send_start(&probe, &entry, "test", 1, 0, 0);
	expect(host, wait_results(&probe, 1, 10000));
	expect_text(host, probe.result_error, want);
	expect_number(host, finish(&probe, 10000), 0);
	expect("the answer is under one message", last_result_length <= RF_WIRE_PAYLOAD_MOST);
	body = NULL;
	expect("the answer is JSON", ol_json_parse(last_result, strlen(last_result), &body) == 0);
	return body;
}

/* How many shared folders the answer tells, -1 without the item. */
static long long
share_number(
	struct mj_value *body)
{
	struct mj_value *array;
	struct mj_value *item;
	long long count;

	array = ol_json_array(body, "shares");
	if (array == NULL)
		return -1;
	count = 0;
	for (item = array->child; item != NULL; item = item->next)
		count++;
	return count;
}

static const char *
share_text(
	struct mj_value *body,
	long long index,
	const char *key)
{
	struct mj_value *array;
	struct mj_value *item;
	const char *text;

	array = ol_json_array(body, "shares");
	item = array != NULL ? array->child : NULL;
	while (item != NULL && index > 0) {
		item = item->next;
		index--;
	}
	if (item == NULL)
		return "(none)";
	text = ol_json_text(item, key);
	return text != NULL ? text : "(none)";
}

static int
share_more(
	struct mj_value *body)
{
	int more;

	more = 0;
	(void)ol_json_boolean(body, "more", &more);
	return more;
}

/* The shared folders a test lists, and how they are cut. */
static void
test_shares(
	void)
{
	struct mj_value *body;
	char expected[256];
	char longest[256];
	size_t index;

	body = list_one("shares-none", "", "");
	expect_number("no shared folders is an empty list", share_number(body), 0);
	expect_number("nothing more", share_more(body), 0);
	mj_free(body);

	body = list_one("shares-one", "", "");
	expect_number("one", share_number(body), 1);
	expect_text("its name", share_text(body, 0, "name"), "Photos");
	expect_text("its note", share_text(body, 0, "note"), "");
	mj_free(body);

	body = list_one("shares-256", "", "");
	expect_number("256", share_number(body), 256);
	expect_number("all of them", share_more(body), 0);
	expect_text("the last", share_text(body, 255, "name"), "s255");
	mj_free(body);

	body = list_one("shares-257", "", "");
	expect_number("257 are cut to 256", share_number(body), 256);
	expect_number("more", share_more(body), 1);
	mj_free(body);

	/* 42 characters of 3 bytes fit 127 bytes; the 43rd would be cut. */
	body = list_one("shares-long", "", "");
	expected[0] = '\0';
	for (index = 0; index < 42; index++)
		strcat(expected, "\xe3\x81\x82");
	expect_number("one", share_number(body), 1);
	expect_text("a Japanese name", share_text(body, 0, "name"), "\xe5\x86\x99\xe7\x9c\x9f");
	expect_text("the note is cut between characters", share_text(body, 0, "note"), expected);
	mj_free(body);

	body = list_one("shares-odd", "", "");
	memset(longest, 'n', 255);
	longest[255] = '\0';
	expect_number("only the names that can be shown", share_number(body), 3);
	expect_text("a name with a space", share_text(body, 0, "name"), "Good Name");
	expect_text("Japanese", share_text(body, 1, "name"), "\xe5\x86\x99\xe7\x9c\x9f");
	expect_text("255 bytes", share_text(body, 2, "name"), longest);
	expect_text("a note loses its controls", share_text(body, 0, "note"), "note with ");
	mj_free(body);

	/* 32768 bytes hold 129 names of 253 bytes. */
	body = list_one("shares-big", "", "");
	expect_number("cut by the bytes", share_number(body), 129);
	expect_number("more", share_more(body), 1);
	mj_free(body);

	/* Quotes and backslashes are written in two bytes each: 243 + 254 bytes a folder. */
	body = list_one("shares-quote", "", "");
	expect_number("cut by the written bytes", share_number(body), 32768 / (243 + 254));
	expect_number("more", share_more(body), 1);
	mj_free(body);

	body = list_one("shares-deny", "", "access");
	expect_number("a refused list tells none", share_number(body), -1);
	mj_free(body);

	body = list_one("shares-cannot", "", "no-files");
	expect_number("none", share_number(body), -1);
	mj_free(body);

	/* A share in the URL, and a server that cannot list, are looked at instead. */
	body = list_one("shares-one", "Photos", "");
	expect_number("no list for a share", share_number(body), -1);
	mj_free(body);

	body = list_one("shares-unable", "", "");
	expect_number("no list without the ability", share_number(body), -1);
	mj_free(body);
}

static void
test_forget(
	void)
{
	struct rf_registration entry;
	struct probe probe;
	struct passwd *account;
	char label[KL_SECRET_LABEL_MAX];
	char subject[512];
	char from[PATH_MAX];
	char to[PATH_MAX];
	char text[64];
	size_t size;

	make_folder("canary");
	write_text("canary/keep", "kept");
	make_folder(".local/share/keiland/remote/1111111111111111");
	make_folder(".local/share/keiland/remote/1111111111111111/cache");
	make_folder(".local/share/keiland/remote/1111111111111111/cache/deep");
	write_text(".local/share/keiland/remote/1111111111111111/cache/deep/x", "x");
	write_text(".local/share/keiland/remote/1111111111111111/pid.lock", "1\n");
	make_folder(".local/share/keiland/remote/2222222222222222");
	write_text(".local/share/keiland/remote/2222222222222222/file", "other");
	path_of(from, "canary");
	path_of(to, ".local/share/keiland/remote/1111111111111111/cache/out");
	expect("a link to a folder", symlink(from, to) == 0);
	path_of(from, "canary/keep");
	path_of(to, ".local/share/keiland/remote/1111111111111111/cache/file");
	expect("a link to a file", symlink(from, to) == 0);

	fill(&entry, "1111111111111111", "eta", "open-g");
	account = getpwuid(getuid());
	snprintf(subject, sizeof(subject), "%s@open-g", account != NULL ? account->pw_name : "");
	expect("a label", rf_registration_label(&entry, RF_ASK_PASSWORD, subject, label, sizeof(label)) == 0);
	kl_secret_save(label, "pw", 2);

	spawn_probe(&probe, "--forget", "");
	send_start(&probe, &entry, "forget", 0, 1, 1);
	expect_number("exit", finish(&probe, 10000), 0);
	expect("the folder is gone", exists(".local/share/keiland/remote/1111111111111111") == 0);
	expect("the link's target stays", exists("canary/keep"));
	expect("another's folder stays", exists(".local/share/keiland/remote/2222222222222222/file"));
	size = sizeof(text);
	expect_number("the password is gone", kl_secret_load(label, text, &size), ENOENT);

	/* A registration's folder that is a link: the link goes, not what it leads to. */
	path_of(from, "canary");
	path_of(to, ".local/share/keiland/remote/3333333333333333");
	expect("a link for a folder", symlink(from, to) == 0);
	fill(&entry, "3333333333333333", "theta", "open-g");
	spawn_probe(&probe, "--forget", "");
	send_start(&probe, &entry, "forget", 0, 1, 0);
	expect_number("exit", finish(&probe, 10000), 0);
	expect("the link is gone", exists(".local/share/keiland/remote/3333333333333333") == 0);
	expect("its target stays", exists("canary/keep"));
}

static void
test_bad_start(
	void)
{
	static const char *const ids[] = { "../../../canary", "..", "", "111111111111111", "AAAAAAAAAAAAAAAA" };
	struct rf_registration entry;
	struct probe probe;
	size_t index;

	for (index = 0; index < sizeof(ids) / sizeof(ids[0]); index++) {
		fill(&entry, "", "bad", "open-h");
		snprintf(entry.id, sizeof(entry.id), "%s", ids[index]);
		spawn_probe(&probe, "--forget", "");
		send_start(&probe, &entry, "forget", 0, 1, 0);
		expect_number("a bad id forgets nothing", finish(&probe, 10000), 78);
		expect("canary stays", exists("canary/keep"));
		spawn_probe(&probe, "--serve", "x");
		send_start(&probe, &entry, "serve", 0, 0, 0);
		expect_number("a bad id serves nothing", finish(&probe, 10000), 78);
	}

	spawn_probe(&probe, "--serve", "x");
	send_message(&probe, RF_WIRE_RETRY, mj_new(MJ_OBJECT));
	expect_number("the first message is START", finish(&probe, 10000), 78);
}

/* What the children told, in the test with children.c. */
static struct rf_children *keeper;
static int keeper_results;
static char keeper_error[40];

static void
on_question(
	void *context,
	const char *id,
	struct mj_value *body)
{
	struct mj_value *answer;
	int64_t number;
	int flag;

	(void)context;
	number = 0;
	flag = 0;
	ol_json_integer(body, "number", &number);
	ol_json_boolean(body, "answered", &flag);
	if (flag == 0)
		return;
	answer = mj_new(MJ_OBJECT);
	ol_json_set_integer(answer, "number", number);
	ol_json_set_text(answer, "action", "answer");
	ol_json_set_boolean(answer, "yes", 1);
	ol_json_set_text(answer, "secret", PASSWORD);
	ol_json_set_boolean(answer, "remember", 0);
	rf_children_send(keeper, id, RF_WIRE_ANSWER, answer, 1);
	mj_free(answer);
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
	(void)token;
	keeper_results++;
	error = ol_json_text(body, "error");
	snprintf(keeper_error, sizeof(keeper_error), "%s", error != NULL ? error : "?");
}

static int
open_keeper(
	void)
{
	struct rf_children_calls calls;
	char directory[PATH_MAX];

	memset(&calls, 0, sizeof(calls));
	calls.question = on_question;
	calls.result = on_result;
	path_of(directory, ".local/share/keiland/remote");
	return rf_children_open(self, directory, "0123456789abcdef0123456789abcdef", &calls, &keeper);
}

/* Steps the children until the registration reads phase. */
static int
keeper_reach(
	const char *id,
	const char *phase,
	int milliseconds)
{
	struct rf_child_view view;
	struct pollfd fds[16];
	size_t count;
	int64_t end;
	int64_t now;
	int64_t wake;

	count = 0;
	end = now_ms() + milliseconds;
	for (;;) {
		now = now_ms();
		wake = now + 20;
		rf_children_step(keeper, fds, count, now, &wake);
		rf_children_view(keeper, id, &view);
		if (strcmp(view.phase, phase) == 0)
			return 1;
		if (now >= end)
			return 0;
		count = rf_children_fill_poll(keeper, fds, 16);
		if (poll(fds, (nfds_t)count, 20) < 0)
			count = 0;
	}
}

static void
close_keeper(
	void)
{
	int64_t end;
	struct pollfd fds[16];
	size_t count;
	int64_t wake;

	end = now_ms() + 5000;
	count = 0;
	while (rf_children_end(keeper) == 0 && now_ms() < end) {
		wake = now_ms() + 20;
		rf_children_step(keeper, fds, count, now_ms(), &wake);
		count = rf_children_fill_poll(keeper, fds, 16);
		if (poll(fds, (nfds_t)count, 20) < 0)
			count = 0;
	}
	rf_children_close(keeper);
	keeper = NULL;
}

/* The real parent's children: a question answered, connected, disconnected. */
static void
test_children(
	void)
{
	struct rf_registration entry;
	struct rf_child_view view;
	int64_t end;

	fill(&entry, "00000000000000aa", "iota", "secret-i");
	expect("children", open_keeper() == 0);
	expect_number("start", rf_children_start(keeper, &entry, 1), 0);
	expect("connected through the parent", keeper_reach(entry.id, "connected", 10000));
	rf_children_view(keeper, entry.id, &view);
	expect("mounted", view.path[0] != '\0');
	expect_number("disconnect", rf_children_disconnect(keeper, entry.id, "now", 5), 0);
	expect("off", keeper_reach(entry.id, "off", 10000));
	/* The parent says "off" as soon as the child says it is done; the process ends a moment later. */
	end = now_ms() + 3000;
	while ((keeper_results == 0 || rf_children_idle(keeper) == 0) && now_ms() < end)
		keeper_reach(entry.id, "none", 50);
	expect_number("one result", keeper_results, 1);
	expect_text("success", keeper_error, "");
	expect("idle", rf_children_idle(keeper));
	expect("its directory is gone", exists("Servers/iota") == 0);
	close_keeper();
}

/* A parent is killed; a new one ends its child and starts its own. */
static void
test_takeover(
	void)
{
	struct rf_registration entry;
	char lock[] = ".local/share/keiland/remote/00000000000000bb/pid.lock";
	char text[64];
	pid_t parent;
	pid_t first;
	int64_t end;

	fill(&entry, "00000000000000bb", "kappa", "open-k");
	parent = fork();
	if (parent == 0) {
		if (open_keeper() != 0)
			_exit(1);
		rf_children_start(keeper, &entry, 0);
		for (;;)
			keeper_reach(entry.id, "never", 1000);
	}

	end = now_ms() + 10000;
	first = 0;
	while (now_ms() < end) {
		if (read_text(lock, text, sizeof(text)) != 0 && exists("Servers/kappa")) {
			first = (pid_t)atol(text);
			break;
		}
		pause_ms(20);
	}
	expect("the first parent's child", first > 0);
	pause_ms(300);
	kill(parent, SIGKILL);
	waitpid(parent, NULL, 0);
	pause_ms(200);
	expect("its child stays", first > 0 && kill(first, 0) == 0);

	expect("a new parent", open_keeper() == 0);
	expect_number("start", rf_children_start(keeper, &entry, 0), 0);
	expect("the new child connects", keeper_reach(entry.id, "connected", 10000));
	end = now_ms() + 5000;
	while (kill(first, 0) == 0 && now_ms() < end)
		pause_ms(20);
	expect("the old one ended", kill(first, 0) != 0);
	expect("the lock is the new one's", read_text(lock, text, sizeof(text)) != 0 && atol(text) != (long)first);
	close_keeper();
}

/* Opens docs/a.txt in the child's mount and tells whether every byte was there, and the bytes. */
static void
reader_open(
	struct userfs_session *session)
{
	struct fake_file *file;
	char bytes[32];
	char result[128];
	size_t got;
	int present;
	int error;

	file = NULL;
	present = 0;
	got = 0;
	error = fake_open(session, "docs/a.txt", 0U, &file);
	if (error == 0) {
		present = fake_present(file);
		error = fake_read(file, 0, bytes, sizeof(bytes) - 1U, &got);
		fake_close(file);
	}

	bytes[got] = '\0';
	snprintf(result, sizeof(result), "%d %d %s", error, present, bytes);
	write_text("read-result", result);
}

/*
 * A child started again with the mark of the same boot uses the copy it had;
 * after a restart of the machine it does not.  A mark that is not one ends a
 * serving child.
 */
static void
test_boot(
	void)
{
	static const struct {
		const char *boot;
		const char *result;
	} rounds[] = {
		{ "0123456789abcdef0123456789abcdef", "0 0 hello" },
		{ "0123456789abcdef0123456789abcdef", "0 1 hello" },
		{ "fedcba9876543210fedcba9876543210", "0 0 hello" }
	};
	struct rf_registration entry;
	struct probe probe;
	char request[PATH_MAX + 8];
	char text[128];
	int64_t end;
	unsigned round;

	fill(&entry, "00000000000000e7", "copies", "open-e7");
	for (round = 0; round < sizeof(rounds) / sizeof(rounds[0]); round++) {
		start_boot = rounds[round].boot;
		write_text("reader", "1");
		write_text("read-result", "");
		spawn_probe(&probe, "--serve", entry.id);
		send_start(&probe, &entry, "serve", 0, 0, 0);
		end = now_ms() + 10000;
		while (probe.path[0] == '\0' && now_ms() < end)
			pump(&probe, 50);
		snprintf(request, sizeof(request), "open %s", probe.path);
		write_text("read-request", request);
		end = now_ms() + 5000;
		while (read_text("read-result", text, sizeof(text)) == 0 && now_ms() < end)
			pump(&probe, 50);
		expect_text("a copy of this boot", read_text("read-result", text, sizeof(text)) != 0 ? text : "", rounds[round].result);
		send_how(&probe, "now");
		expect_number("exit", finish(&probe, 10000), 0);
	}

	start_boot = "0123";
	spawn_probe(&probe, "--serve", entry.id);
	send_start(&probe, &entry, "serve", 0, 0, 0);
	expect_number("a mark that is not one", finish(&probe, 10000), 78);
	start_boot = "0123456789abcdef0123456789abcdef";
}
