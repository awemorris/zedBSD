/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the SFTP sign-in of Remote Files (sftp-connect.h) on the host
 * against servers on 127.0.0.1: the host's /usr/sbin/sshd with its
 * internal-sftp for keys, and an sshd built from zedBSD's sources
 * (tests/remote-sshd-login.c) for passwords and for servers that misbehave.
 *
 *   remote-sftp-connect-host-test DIRECTORY
 *
 * DIRECTORY is prepared by tests/remote-sftp-connect-host-test.sh: the keys,
 * the sshd and sftp-server programs and the stalling sftp server.  Each case
 * has a HOME of its own inside it; the user's ~/.ssh is never read or
 * written.  Each server is in a process group of its own, which is stopped by
 * that group.
 */

#include "userland/desktop/remotefiles/sftp-connect.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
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

/* The secrets the test answers with; neither may show in any log. */
#define PASSWORD	"rf-test-password-7Qx"
#define PASSPHRASE	"rf-test-passphrase-9Lm"

#define PATH_SIZE	1024
#define STEPS		8

/* One server process the test runs. */
struct sshd {
	const char *name;
	const char *program;
	unsigned port;
	pid_t pid;
};

/* One answer the test gives, and what happens before it. */
struct step {
	int result;
	int yes;
	const char *secret;
	void (*during)(void);
};

/* The answers of one connect and what was asked. */
struct script {
	struct step steps[STEPS];
	int count;
	int asked;
	enum rf_ask_kind kind[STEPS];
	char subject[STEPS][PATH_SIZE];
	char detail[STEPS][128];
	int again[STEPS];
	int echo[STEPS];
	atomic_int *given_up;
};

static int failures;
static const char *directory;
static char user_name[128];
static char fingerprint[128];
static char host_key_line[512];
static char other_key_line[512];
static struct sshd keys_server = { "keys", NULL, 0, 0 };
static struct sshd password_server = { "password", NULL, 0, 0 };
static struct sshd nosub_server = { "nosub", NULL, 0, 0 };
static struct sshd badsub_server = { "badsub", NULL, 0, 0 };
static struct sshd stall_server = { "stall", NULL, 0, 0 };
static struct sshd cipher_server = { "cipher", NULL, 0, 0 };

/* The server the script's "during" steps cut. */
static struct sshd *cut_server;

int __real_getaddrinfo(const char *host, const char *service, const struct addrinfo *hints, struct addrinfo **found);
int __wrap_getaddrinfo(const char *host, const char *service, const struct addrinfo *hints, struct addrinfo **found);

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

/* "slow.test" answers after two seconds; everything else is the system's. */
int
__wrap_getaddrinfo(
	const char *host,
	const char *service,
	const struct addrinfo *hints,
	struct addrinfo **found)
{
	if (strcmp(host, "slow.test") == 0) {
		if (hints != NULL && (hints->ai_flags & AI_NUMERICHOST) != 0)
			return EAI_NONAME;
		sleep_ms(2000);
		return __real_getaddrinfo("127.0.0.1", service, hints, found);
	}
	return __real_getaddrinfo(host, service, hints, found);
}

static void
path_of(
	char *out,
	const char *format,
	...)
{
	va_list arguments;
	int length;

	length = snprintf(out, PATH_SIZE, "%s/", directory);
	va_start(arguments, format);
	(void)vsnprintf(out + length, (size_t)(PATH_SIZE - length), format, arguments);
	va_end(arguments);
}

static void
write_file(
	const char *path,
	const char *text)
{
	FILE *file;

	file = fopen(path, "w");
	if (file == NULL) {
		printf("FAIL: cannot write %s\n", path);
		exit(1);
	}
	(void)fputs(text, file);
	(void)fclose(file);
}

static int
read_text(
	const char *path,
	char *out,
	size_t size)
{
	FILE *file;
	size_t got;

	out[0] = '\0';
	file = fopen(path, "r");
	if (file == NULL)
		return -1;
	got = fread(out, 1, size - 1, file);
	out[got] = '\0';
	(void)fclose(file);
	return (int)got;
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

/* Starts a server in a process group of its own and waits until its port answers. */
static void
sshd_start(
	struct sshd *server)
{
	char config[PATH_SIZE];
	char log[PATH_SIZE];
	struct sockaddr_in address;
	int made;
	int attempt;
	pid_t child;
	int output;

	path_of(config, "%s.config", server->name);
	path_of(log, "%s.log", server->name);
	child = fork();
	if (child == 0) {
		(void)setpgid(0, 0);
		output = open(log, O_WRONLY | O_APPEND | O_CREAT, 0600);
		(void)dup2(output, 1);
		(void)dup2(output, 2);
		(void)execl(server->program, server->program, "-D", "-e", "-f", config, (char *)NULL);
		_exit(127);
	}
	(void)setpgid(child, child);
	server->pid = child;
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(0x7f000001U);
	address.sin_port = htons((uint16_t)server->port);
	for (attempt = 0; attempt < 200; attempt++) {
		made = socket(AF_INET, SOCK_STREAM, 0);
		if (connect(made, (struct sockaddr *)&address, sizeof(address)) == 0) {
			(void)close(made);
			return;
		}
		(void)close(made);
		sleep_ms(50);
	}
	printf("FAIL: the %s server does not listen\n", server->name);
	failures++;
}

/* Stops a server and every process of its group. */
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

/* The server leaves while the user thinks, and comes back. */
static void
cut_and_restart(
	void)
{
	sshd_stop(cut_server);
	sleep_ms(300);
	sshd_start(cut_server);
	sleep_ms(100);
}

/* The user gives the call up while thinking. */
static atomic_int raised;

static void
give_up(
	void)
{
	atomic_store(&raised, 1);
}

static int
script_ask(
	void *context,
	const struct rf_question *question,
	struct rf_answer *answer)
{
	struct script *script = context;
	const struct step *step;
	int number;

	number = script->asked;
	script->asked++;
	if (number >= script->count || number >= STEPS)
		return ECANCELED;
	step = &script->steps[number];
	script->kind[number] = question->kind;
	(void)snprintf(script->subject[number], PATH_SIZE, "%s", question->subject);
	(void)snprintf(script->detail[number], sizeof(script->detail[number]), "%s", question->detail);
	script->again[number] = question->again;
	script->echo[number] = question->echo;
	if (step->during != NULL)
		step->during();
	if (step->result != 0)
		return step->result;
	answer->yes = step->yes;
	if (step->secret != NULL)
		(void)snprintf(answer->secret, sizeof(answer->secret), "%s", step->secret);
	return 0;
}

/* The answers of a script, in order. */
static void
script_add(
	struct script *script,
	int result,
	int yes,
	const char *secret,
	void (*during)(void))
{
	struct step *step;

	step = &script->steps[script->count];
	step->result = result;
	step->yes = yes;
	step->secret = secret;
	step->during = during;
	script->count++;
}

/* Makes a case's HOME with an ~/.ssh/config, a known_hosts unless NULL. */
static void
home_make(
	const char *name,
	const char *config,
	const char *known)
{
	char home[PATH_SIZE];
	char path[PATH_SIZE];

	path_of(home, "home-%s", name);
	(void)mkdir(home, 0700);
	if (config != NULL || known != NULL) {
		path_of(path, "home-%s/.ssh", name);
		(void)mkdir(path, 0700);
	}
	if (config != NULL) {
		path_of(path, "home-%s/.ssh/config", name);
		write_file(path, config);
	}
	if (known != NULL) {
		path_of(path, "home-%s/.ssh/known_hosts", name);
		write_file(path, known);
	}
	(void)setenv("HOME", home, 1);
}

/* The known_hosts line of the test's host key for a port. */
static void
known_line(
	char *out,
	size_t size,
	unsigned port,
	const char *key)
{
	(void)snprintf(out, size, "[127.0.0.1]:%u %s\n", port, key);
}

/* The configuration naming a key file (relative to the test directory). */
static void
key_config(
	char *out,
	size_t size,
	const char *key)
{
	(void)snprintf(out, size, "IdentityFile %s/%s\n", directory, key);
}

/* Connects with a script's answers; returns the errno, the place on 0. */
static int
connect_to(
	unsigned port,
	const char *host,
	const char *folder,
	const char *key_file,
	struct script *script,
	int64_t timeout_ms,
	atomic_int *given_up,
	struct rf_call *call,
	struct rf_sftp_place **place)
{
	struct rf_target target;
	struct rf_asker asker;

	memset(&target, 0, sizeof(target));
	target.host = host;
	target.port = port;
	target.user = user_name;
	target.domain = "";
	target.place = "";
	target.folder = folder;
	target.key_file = key_file;
	asker.ask = script_ask;
	asker.context = script;
	rf_call_begin(call, given_up, timeout_ms, 0);
	return rf_sftp_connect(&target, script == NULL ? NULL : &asker, call, place);
}

/* Connects and disconnects; returns the errno. */
static int
just_connect(
	unsigned port,
	const char *host,
	const char *folder,
	struct script *script,
	struct rf_call *call)
{
	struct rf_sftp_place *place = NULL;
	int error;

	error = connect_to(port, host, folder, "", script, 30000, NULL, call, &place);
	rf_sftp_disconnect(place);
	return error;
}

/* The number of lines of a case's known_hosts, -1 when there is none. */
static int
known_lines(
	const char *name,
	char *text,
	size_t size)
{
	char path[PATH_SIZE];
	int got;
	int count = 0;
	int index;

	path_of(path, "home-%s/.ssh/known_hosts", name);
	got = read_text(path, text, size);
	if (got < 0)
		return -1;
	for (index = 0; index < got; index++) {
		if (text[index] == '\n')
			count++;
	}
	return count;
}

static void
test_keys(
	void)
{
	char config[PATH_SIZE * 2];
	char known[1024];
	char top_folder[PATH_SIZE];
	char folder[PATH_SIZE + 2];
	char files[PATH_SIZE];
	struct script script;
	struct rf_call call;
	struct rf_sftp_place *place = NULL;
	int error;

	key_config(config, sizeof(config), "userkey");
	known_line(known, sizeof(known), keys_server.port, host_key_line);
	home_make("key", config, known);
	path_of(top_folder, "files");
	(void)mkdir(top_folder, 0700);
	path_of(files, "files/plain");
	write_file(files, "x");

	/* The key passes: nothing is asked. */
	memset(&script, 0, sizeof(script));
	error = connect_to(keys_server.port, "127.0.0.1", top_folder, "", &script, 30000, NULL, &call, &place);
	check(error == 0 && script.asked == 0, "a key that passes asks nothing");
	if (error == 0) {
		check(strcmp(place->top, top_folder) == 0, "an absolute folder is the top");
		check((place->abilities.can & (RF_CAN_MODE | RF_CAN_TIME | RF_CAN_FOLLOW_LINK)) == (RF_CAN_MODE | RF_CAN_TIME | RF_CAN_FOLLOW_LINK), "the abilities of SFTP");
		check((place->abilities.can & (RF_CAN_REPLACE | RF_CAN_SPACE | RF_CAN_FLUSH)) == (RF_CAN_REPLACE | RF_CAN_SPACE | RF_CAN_FLUSH), "the abilities of the extensions");
		check(place->read_size == 65536U && place->write_size == 65536U, "the sizes come from limits");
		check(place->abilities.name_max == 255 && place->abilities.time_grain_ns == 1000000000UL && place->abilities.read_best == 2U * 1024U * 1024U, "the other abilities");
		check(rf_sftp_state(place->sftp) == 0, "the connection works");
	} else {
		printf("note: %d %s\n", error, call.detail);
	}
	rf_sftp_disconnect(place);
	place = NULL;

	/* A trailing "/" is dropped, "/" is "", a relative folder goes on the sign-in's folder. */
	(void)snprintf(folder, sizeof(folder), "%s/", top_folder);
	error = connect_to(keys_server.port, "127.0.0.1", folder, "", &script, 30000, NULL, &call, &place);
	check(error == 0 && strcmp(place->top, top_folder) == 0, "a trailing slash is dropped");
	rf_sftp_disconnect(place);
	place = NULL;
	error = connect_to(keys_server.port, "127.0.0.1", "/", "", &script, 30000, NULL, &call, &place);
	check(error == 0 && strcmp(place->top, "") == 0, "the root is the empty top");
	rf_sftp_disconnect(place);
	place = NULL;
	error = connect_to(keys_server.port, "127.0.0.1", "", "", &script, 30000, NULL, &call, &place);
	check(error == 0 && place->top[0] == '/', "no folder is the sign-in's folder");
	if (error == 0)
		(void)snprintf(folder, sizeof(folder), "%s", place->top);
	rf_sftp_disconnect(place);
	place = NULL;

	/* A relative folder under the sign-in's folder that does not exist. */
	error = just_connect(keys_server.port, "127.0.0.1", "rf-no-such-folder-here", &script, &call);
	check(error == ENOENT, "a relative folder that is not there is ENOENT");
	error = just_connect(keys_server.port, "127.0.0.1", "/nonexistent/rf/here", &script, &call);
	check(error == ENOENT, "a folder that is not there is ENOENT");
	error = just_connect(keys_server.port, "127.0.0.1", files, &script, &call);
	check(error == ENOTDIR, "a folder that is a file is ENOTDIR");

	/* A key file of the registration is used alone. */
	path_of(folder, "userkey");
	home_make("keyfile", "Port 1\n", known);
	error = connect_to(keys_server.port, "127.0.0.1", top_folder, folder, &script, 30000, NULL, &call, &place);
	check(error == 0 && script.asked == 0, "the registration's key file is used");
	rf_sftp_disconnect(place);
	place = NULL;
	path_of(folder, "no-such-key");
	error = connect_to(keys_server.port, "127.0.0.1", top_folder, folder, &script, 30000, NULL, &call, &place);
	check(error == EPERM && strncmp(call.detail, "method: ", 8) == 0, "an unreadable key file of the registration is refused");

	/* A key the server does not take: nothing is left. */
	key_config(config, sizeof(config), "strangerkey");
	home_make("stranger", config, known);
	error = just_connect(keys_server.port, "127.0.0.1", top_folder, &script, &call);
	check(error == EPERM && strncmp(call.detail, "method: ", 8) == 0, "a key not taken is EPERM method:");
}

static void
test_passphrase(
	void)
{
	char config[PATH_SIZE * 2];
	char known[1024];
	char key[PATH_SIZE];
	struct script script;
	struct rf_call call;
	int error;

	key_config(config, sizeof(config), "passkey");
	known_line(known, sizeof(known), keys_server.port, host_key_line);
	home_make("passphrase", config, known);
	path_of(key, "passkey");

	memset(&script, 0, sizeof(script));
	script_add(&script, 0, 0, "wrong-phrase", NULL);
	script_add(&script, 0, 0, PASSPHRASE, NULL);
	error = just_connect(keys_server.port, "127.0.0.1", "", &script, &call);
	check(error == 0 && script.asked == 2, "a wrong passphrase is asked again, the right one passes");
	check(script.kind[0] == RF_ASK_PASSPHRASE && strcmp(script.subject[0], key) == 0, "the passphrase names the key file");
	check(script.again[0] == 0 && script.again[1] == 1 && script.echo[0] == 0, "again says the last one was wrong");

	memset(&script, 0, sizeof(script));
	script_add(&script, 0, 0, "wrong-one", NULL);
	script_add(&script, 0, 0, "wrong-two", NULL);
	script_add(&script, 0, 0, "wrong-three", NULL);
	error = just_connect(keys_server.port, "127.0.0.1", "", &script, &call);
	check(error == EPERM && script.asked == 3 && strncmp(call.detail, "method: ", 8) == 0, "three wrong passphrases are EPERM");

	error = just_connect(keys_server.port, "127.0.0.1", "", NULL, &call);
	check(error == EAGAIN, "a passphrase with no asker is EAGAIN");
	memset(&script, 0, sizeof(script));
	script_add(&script, ECANCELED, 0, NULL, NULL);
	error = just_connect(keys_server.port, "127.0.0.1", "", &script, &call);
	check(error == ECANCELED && script.asked == 1, "a passphrase the user does not give is ECANCELED");
}

static void
test_host_keys(
	void)
{
	char config[PATH_SIZE * 2];
	char known[PATH_SIZE * 4];
	char line[1024];
	char other[1024];
	char path[PATH_SIZE];
	char expected[PATH_SIZE * 2];
	char text[4096];
	struct script script;
	struct rf_call call;
	struct stat status;
	int error;
	unsigned port = keys_server.port;

	key_config(config, sizeof(config), "userkey");
	known_line(line, sizeof(line), port, host_key_line);
	known_line(other, sizeof(other), port, other_key_line);

	/* New: asked, "no" refuses and writes nothing. */
	home_make("new", config, NULL);
	path_of(path, "home-new/.ssh");
	memset(&script, 0, sizeof(script));
	script_add(&script, 0, 0, NULL, NULL);
	error = just_connect(port, "127.0.0.1", "", &script, &call);
	check(error == ECANCELED && script.asked == 1, "a new key refused is ECANCELED");
	check(script.kind[0] == RF_ASK_NEW_KEY && strcmp(script.subject[0], "127.0.0.1") == 0, "the question names the host");
	(void)snprintf(expected, sizeof(expected), "ED25519 %s", fingerprint);
	check(strcmp(script.detail[0], expected) == 0, "the question shows the fingerprint");
	check(known_lines("new", text, sizeof(text)) == -1, "a refused key is not written");

	/* "yes" adds one line, makes ~/.ssh, and is not asked again. */
	memset(&script, 0, sizeof(script));
	script_add(&script, 0, 1, NULL, NULL);
	error = just_connect(port, "127.0.0.1", "", &script, &call);
	check(error == 0 && script.asked == 1, "a new key accepted connects");
	check(known_lines("new", text, sizeof(text)) == 1 && strcmp(text, line) == 0, "one known_hosts line is added");
	check(stat(path, &status) == 0 && (status.st_mode & 07777) == 0700, "~/.ssh is made 0700");
	path_of(path, "home-new/.ssh/known_hosts");
	check(stat(path, &status) == 0 && (status.st_mode & 07777) == 0644, "known_hosts is made 0644");
	memset(&script, 0, sizeof(script));
	error = just_connect(port, "127.0.0.1", "", &script, &call);
	check(error == 0 && script.asked == 0, "the added key is known");

	/* A file that does not end with a newline gets one before the line. */
	home_make("unended", config, "# no newline at the end");
	memset(&script, 0, sizeof(script));
	script_add(&script, 0, 1, NULL, NULL);
	error = just_connect(port, "127.0.0.1", "", &script, &call);
	(void)snprintf(expected, sizeof(expected), "# no newline at the end\n%s", line);
	(void)known_lines("unended", text, sizeof(text));
	check(error == 0 && strcmp(text, expected) == 0, "the line goes on a line of its own");

	/* Changed: refused without asking, with the line's number. */
	(void)snprintf(known, sizeof(known), "# the old one\n%s", other);
	home_make("changed", config, known);
	memset(&script, 0, sizeof(script));
	error = just_connect(port, "127.0.0.1", "", &script, &call);
	path_of(path, "home-changed/.ssh/known_hosts");
	(void)snprintf(expected, sizeof(expected), "key-changed: %s line 2", path);
	check(error == EPERM && script.asked == 0 && strcmp(call.detail, expected) == 0, "a changed key names its line");

	/* Revoked. */
	(void)snprintf(known, sizeof(known), "%s# x\n@revoked * %s\n", line, host_key_line);
	home_make("revoked", config, known);
	memset(&script, 0, sizeof(script));
	error = just_connect(port, "127.0.0.1", "", &script, &call);
	path_of(path, "home-revoked/.ssh/known_hosts");
	(void)snprintf(expected, sizeof(expected), "key-revoked: %s line 3", path);
	check(error == EPERM && script.asked == 0 && strcmp(call.detail, expected) == 0, "a revoked key names its line");

	/* StrictHostKeyChecking yes: unknown is refused. */
	(void)snprintf(known, sizeof(known), "%sStrictHostKeyChecking yes\n", config);
	home_make("strict", known, NULL);
	memset(&script, 0, sizeof(script));
	error = just_connect(port, "127.0.0.1", "", &script, &call);
	check(error == EPERM && script.asked == 0 && strncmp(call.detail, "key-unknown: ", 13) == 0, "strict refuses an unknown host");

	/* accept-new adds without asking; /dev/null keeps nothing. */
	(void)snprintf(known, sizeof(known), "%sStrictHostKeyChecking accept-new\n", config);
	home_make("accept", known, NULL);
	memset(&script, 0, sizeof(script));
	error = just_connect(port, "127.0.0.1", "", &script, &call);
	check(error == 0 && script.asked == 0 && known_lines("accept", text, sizeof(text)) == 1, "accept-new adds the key");
	(void)snprintf(known, sizeof(known), "%sUserKnownHostsFile /dev/null\n", config);
	home_make("devnull", known, NULL);
	memset(&script, 0, sizeof(script));
	script_add(&script, 0, 1, NULL, NULL);
	error = just_connect(port, "127.0.0.1", "", &script, &call);
	check(error == 0 && script.asked == 1 && known_lines("devnull", text, sizeof(text)) == -1, "/dev/null keeps nothing");

	/* Nobody to answer, or the user gives up. */
	home_make("nobody", config, NULL);
	error = just_connect(port, "127.0.0.1", "", NULL, &call);
	check(error == EAGAIN, "no asker is EAGAIN");
	memset(&script, 0, sizeof(script));
	script_add(&script, EAGAIN, 0, NULL, NULL);
	error = just_connect(port, "127.0.0.1", "", &script, &call);
	check(error == EAGAIN, "an asker that cannot ask is EAGAIN");
	memset(&script, 0, sizeof(script));
	script_add(&script, ECANCELED, 0, NULL, NULL);
	error = just_connect(port, "127.0.0.1", "", &script, &call);
	check(error == ECANCELED, "a user who gives up is ECANCELED");
}

static void
test_config(
	void)
{
	char config[PATH_SIZE * 3];
	char known[1024];
	char path[PATH_SIZE];
	char expected[PATH_SIZE * 2];
	struct script script;
	struct rf_call call;
	int error;
	unsigned port = keys_server.port;

	/* A Host block gives the name, the port, the user, the key and known_hosts. */
	(void)snprintf(config, sizeof(config),
		       "Host nas\n\tHostName 127.0.0.1\n\tPort %u\n\tUser %s\n\tIdentityFile %s/userkey\n\tUserKnownHostsFile %s/nas-known\n",
		       port, user_name, directory, directory);
	known_line(known, sizeof(known), port, host_key_line);
	path_of(path, "nas-known");
	write_file(path, known);
	home_make("alias", config, NULL);
	{
		struct rf_target target;
		struct rf_sftp_place *place = NULL;

		memset(&script, 0, sizeof(script));
		memset(&target, 0, sizeof(target));
		target.host = "nas";
		target.user = "";
		target.domain = "";
		target.place = "";
		target.folder = "";
		target.key_file = "";
		rf_call_begin(&call, NULL, 30000, 0);
		error = rf_sftp_connect(&target, NULL, &call, &place);
		check(error == 0, "a Host block is followed");
		if (error != 0)
			printf("note: %d %s\n", error, call.detail);
		rf_sftp_disconnect(place);
	}

	/* What the target says wins over the file. */
	(void)snprintf(config, sizeof(config), "Port 1\nUser nobody-at-all\nIdentityFile %s/userkey\n", directory);
	home_make("wins", config, known);
	memset(&script, 0, sizeof(script));
	error = just_connect(port, "127.0.0.1", "", &script, &call);
	check(error == 0, "the target's port and user win");

	/* A line that cannot be read, with its place. */
	home_make("bad", "# fine\nNoSuchSetting yes\n", NULL);
	error = just_connect(port, "127.0.0.1", "", &script, &call);
	path_of(path, "home-bad/.ssh/config");
	(void)snprintf(expected, sizeof(expected), "%s: line 2: ", path);
	check(error == EINVAL && strncmp(call.detail, expected, strlen(expected)) == 0, "a config error names the line");

	/* ProxyCommand is not supported; "none" is no proxy. */
	home_make("proxy", "ProxyCommand nc %h %p\n", NULL);
	error = just_connect(port, "127.0.0.1", "", &script, &call);
	check(error == EOPNOTSUPP && strcmp(call.detail, "ProxyCommand is not supported") == 0, "ProxyCommand is EOPNOTSUPP");
	(void)snprintf(config, sizeof(config), "ProxyCommand none\nIdentityFile %s/userkey\n", directory);
	home_make("noproxy", config, known);
	error = just_connect(port, "127.0.0.1", "", &script, &call);
	check(error == 0, "ProxyCommand none is no proxy");

	/* Names and ports that lead nowhere. */
	home_make("nowhere", NULL, NULL);
	error = just_connect(port, "nobody.invalid", "", &script, &call);
	check(error == EADDRNOTAVAIL && call.detail[0] != '\0', "a name with no address");
	error = just_connect(free_port(), "127.0.0.1", "", &script, &call);
	check(error == ECONNREFUSED, "a port nobody listens on");
}

static void
test_password(
	void)
{
	char known[1024];
	char subject[256];
	struct script script;
	struct rf_call call;
	int error;
	unsigned port = password_server.port;

	known_line(known, sizeof(known), port, host_key_line);
	home_make("password", NULL, known);

	/* Wrong, then right. */
	memset(&script, 0, sizeof(script));
	script_add(&script, 0, 0, "not-the-password", NULL);
	script_add(&script, 0, 0, PASSWORD, NULL);
	error = just_connect(port, "127.0.0.1", "", &script, &call);
	check(error == 0 && script.asked == 2, "a wrong password is asked again, the right one passes");
	(void)snprintf(subject, sizeof(subject), "%s@127.0.0.1", user_name);
	check(script.kind[0] == RF_ASK_PASSWORD && strcmp(script.subject[0], subject) == 0, "the password names user@host");
	check(script.again[0] == 0 && script.again[1] == 1 && script.echo[0] == 0, "again after a refused password");

	/* Three wrong ones. */
	memset(&script, 0, sizeof(script));
	script_add(&script, 0, 0, "no-1", NULL);
	script_add(&script, 0, 0, "no-2", NULL);
	script_add(&script, 0, 0, "no-3", NULL);
	error = just_connect(port, "127.0.0.1", "", &script, &call);
	check(error == EPERM && script.asked == 3 && strncmp(call.detail, "password: ", 10) == 0, "three wrong passwords are EPERM password:");
	check(strstr(call.detail, "no-3") == NULL, "no secret in the detail");

	/* Nobody to answer, or the user gives up. */
	error = just_connect(port, "127.0.0.1", "", NULL, &call);
	check(error == EAGAIN, "a password with no asker is EAGAIN");
	memset(&script, 0, sizeof(script));
	script_add(&script, ECANCELED, 0, NULL, NULL);
	error = just_connect(port, "127.0.0.1", "", &script, &call);
	check(error == ECANCELED && script.asked == 1, "a password the user does not give is ECANCELED");
}

/* The sign-in's folder of this server is inside the test's directory: a relative folder goes on it. */
static void
test_relative_folder(
	void)
{
	char known[1024];
	char path[PATH_SIZE];
	char home[PATH_SIZE];
	char top[PATH_SIZE + 8];
	struct script script;
	struct rf_call call;
	struct rf_sftp_place *place = NULL;
	int error;
	unsigned port = password_server.port;

	known_line(known, sizeof(known), port, host_key_line);
	home_make("relative", NULL, known);
	path_of(path, "../sshd-home/inner");
	(void)mkdir(path, 0700);
	(void)snprintf(home, sizeof(home), "%.*s/sshd-home", (int)(strrchr(directory, '/') - directory), directory);
	(void)snprintf(top, sizeof(top), "%s/inner", home);

	memset(&script, 0, sizeof(script));
	script_add(&script, 0, 0, PASSWORD, NULL);
	error = connect_to(port, "127.0.0.1", "inner/", "", &script, 30000, NULL, &call, &place);
	check(error == 0 && strcmp(place->top, top) == 0, "a relative folder goes on the sign-in's folder");
	rf_sftp_disconnect(place);
	place = NULL;
	memset(&script, 0, sizeof(script));
	script_add(&script, 0, 0, PASSWORD, NULL);
	error = connect_to(port, "127.0.0.1", "", "", &script, 30000, NULL, &call, &place);
	check(error == 0 && strcmp(place->top, home) == 0, "no folder is the sign-in's folder itself");
	rf_sftp_disconnect(place);
}

/* A server with nothing the client speaks. */
static void
test_protocol(
	void)
{
	struct script script;
	struct rf_call call;
	int error;

	home_make("cipher", NULL, NULL);
	memset(&script, 0, sizeof(script));
	error = just_connect(cipher_server.port, "127.0.0.1", "", &script, &call);
	check(error == EPROTONOSUPPORT && script.asked == 0, "no common algorithm is EPROTONOSUPPORT");
	printf("remote-sftp-connect: no common algorithm: %d %s\n", error, call.detail);
}

static void
test_cut_during_question(
	void)
{
	char known[1024];
	char text[4096];
	struct script script;
	struct rf_call call;
	int error;
	unsigned port = password_server.port;

	/* The server leaves while the password is typed: it is kept and used on the new connection. */
	cut_server = &password_server;
	known_line(known, sizeof(known), port, host_key_line);
	home_make("cutpass", NULL, known);
	memset(&script, 0, sizeof(script));
	script_add(&script, 0, 0, PASSWORD, cut_and_restart);
	error = just_connect(port, "127.0.0.1", "", &script, &call);
	check(error == 0 && script.asked == 1, "a password survives the server leaving");
	if (error != 0)
		printf("note: %d %s\n", error, call.detail);

	/* The same for the new key, then twice: the second time gives the connection's errno. */
	home_make("cutkey", NULL, NULL);
	memset(&script, 0, sizeof(script));
	script_add(&script, 0, 1, NULL, cut_and_restart);
	script_add(&script, 0, 0, PASSWORD, NULL);
	error = just_connect(port, "127.0.0.1", "", &script, &call);
	check(error == 0 && script.asked == 2 && known_lines("cutkey", text, sizeof(text)) == 1, "a yes to a new key survives the server leaving");
	home_make("cuttwice", NULL, NULL);
	memset(&script, 0, sizeof(script));
	script_add(&script, 0, 1, NULL, cut_and_restart);
	script_add(&script, 0, 0, PASSWORD, cut_and_restart);
	error = just_connect(port, "127.0.0.1", "", &script, &call);
	check(error == ENOTCONN && script.asked == 2, "a second time gives ENOTCONN");
}

static void
test_no_subsystem(
	void)
{
	char config[PATH_SIZE * 2];
	char known[1024];
	struct script script;
	struct rf_call call;
	int error;

	key_config(config, sizeof(config), "userkey");
	known_line(known, sizeof(known), nosub_server.port, host_key_line);
	home_make("nosub", config, known);
	memset(&script, 0, sizeof(script));
	error = just_connect(nosub_server.port, "127.0.0.1", "", &script, &call);
	check(error == EOPNOTSUPP && call.detail[0] != '\0', "a server without sftp is EOPNOTSUPP");
	printf("remote-sftp-connect: no subsystem: %s\n", call.detail);

	known_line(known, sizeof(known), badsub_server.port, host_key_line);
	home_make("badsub", config, known);
	error = just_connect(badsub_server.port, "127.0.0.1", "", &script, &call);
	check(error == EOPNOTSUPP && call.detail[0] != '\0', "a missing sftp program is EOPNOTSUPP");
	printf("remote-sftp-connect: missing program: %s\n", call.detail);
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

/* Connects with a flag raised after 300 ms and says how long it took and how it ended. */
static void
given_up_at(
	const char *what,
	const char *host,
	unsigned port,
	const char *folder,
	struct script *script)
{
	struct rf_call call;
	struct rf_sftp_place *place = NULL;
	struct later later;
	atomic_int flag;
	pthread_t thread;
	int64_t started;
	int64_t took;
	int error;
	char message[200];

	atomic_init(&flag, 0);
	later.flag = &flag;
	later.wait_ms = 300;
	started = now_ms();
	(void)pthread_create(&thread, NULL, later_thread, &later);
	error = connect_to(port, host, folder, "", script, 30000, &flag, &call, &place);
	took = now_ms() - started;
	(void)pthread_join(thread, NULL);
	(void)snprintf(message, sizeof(message), "given up at %s (%d, %lld ms)", what, error, (long long)took);
	check(error == ECANCELED && took < 900, message);
	rf_sftp_disconnect(place);
}

/* The same with a deadline. */
static void
deadline_at(
	const char *what,
	unsigned port,
	const char *folder)
{
	struct rf_call call;
	struct rf_sftp_place *place = NULL;
	int64_t started;
	int64_t took;
	int error;
	char message[200];

	started = now_ms();
	error = connect_to(port, "127.0.0.1", folder, "", NULL, 700, NULL, &call, &place);
	took = now_ms() - started;
	(void)snprintf(message, sizeof(message), "deadline at %s (%d, %lld ms)", what, error, (long long)took);
	check(error == ETIMEDOUT && took >= 690 && took < 1300, message);
	rf_sftp_disconnect(place);
}

static void
test_cancel(
	void)
{
	char config[PATH_SIZE * 2];
	char known[1024];
	struct sockaddr_in address;
	socklen_t length = sizeof(address);
	int silent;
	int blocker;
	int clients[8];
	int index;
	unsigned port;
	struct script script;
	struct rf_call call;
	struct rf_sftp_place *place = NULL;
	int error;

	key_config(config, sizeof(config), "userkey");
	known_line(known, sizeof(known), stall_server.port, host_key_line);
	home_make("cancel", config, known);
	memset(&script, 0, sizeof(script));

	/* The name. */
	given_up_at("the name", "slow.test", 22, "", &script);
	sleep_ms(2300);

	/* The connect: an address whose listener's backlog is full. */
	blocker = socket(AF_INET, SOCK_STREAM, 0);
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	(void)inet_pton(AF_INET, "127.0.0.2", &address.sin_addr);
	(void)bind(blocker, (struct sockaddr *)&address, sizeof(address));
	(void)listen(blocker, 0);
	(void)getsockname(blocker, (struct sockaddr *)&address, &length);
	port = ntohs(address.sin_port);
	for (index = 0; index < 8; index++) {
		clients[index] = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
		(void)connect(clients[index], (struct sockaddr *)&address, sizeof(address));
	}
	sleep_ms(100);
	given_up_at("the connect", "127.0.0.2", port, "", &script);
	for (index = 0; index < 8; index++)
		(void)close(clients[index]);
	(void)close(blocker);

	/* The key exchange: a listener that says nothing. */
	silent = socket(AF_INET, SOCK_STREAM, 0);
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(0x7f000001U);
	(void)bind(silent, (struct sockaddr *)&address, sizeof(address));
	(void)listen(silent, 4);
	(void)getsockname(silent, (struct sockaddr *)&address, &length);
	port = ntohs(address.sin_port);
	given_up_at("the key exchange", "127.0.0.1", port, "", &script);
	deadline_at("the key exchange", port, "");
	(void)close(silent);

	/* After a question: the user gives the call up while answering. */
	home_make("cancelask", config, NULL);
	atomic_store(&raised, 0);
	memset(&script, 0, sizeof(script));
	script_add(&script, 0, 1, NULL, give_up);
	error = connect_to(keys_server.port, "127.0.0.1", "", "", &script, 30000, &raised, &call, &place);
	check(error == ECANCELED && script.asked == 1, "given up while answering");
	rf_sftp_disconnect(place);

	/* The answer about the folder never comes. */
	home_make("cancelpath", config, known);
	memset(&script, 0, sizeof(script));
	given_up_at("REALPATH", "127.0.0.1", stall_server.port, "", &script);
	deadline_at("REALPATH", stall_server.port, "");
}

/* A STAT of the test's own, to fill the request table. */
struct stat_ask {
	struct rf_sftp_ask ask;
	int type;
};

static int
stat_reply(
	struct rf_sftp_ask *ask,
	const struct sftp_client_reply *reply)
{
	struct stat_ask *mine = (struct stat_ask *)ask;

	mine->type = reply->type;
	return reply->type == SSH_FXP_ATTRS ? 0 : EIO;
}

struct stat_thread {
	struct rf_sftp *sftp;
	const char *path;
	int count;
	int hurried;
	int failed;
};

static void *
stat_thread(
	void *argument)
{
	struct stat_thread *work = argument;
	struct rf_link *link;
	struct rf_sftp_ask *base;
	struct rf_call call;
	int round;
	int error;

	link = rf_sftp_link(work->sftp);
	for (round = 0; round < work->count; round++) {
		rf_call_begin(&call, NULL, work->hurried ? 0 : 30000, 0);
		rf_link_lock(link);
		if (work->hurried) {
			rf_call_begin(&call, NULL, 30000, 0);
			error = rf_sftp_room(work->sftp, &call);
			call.deadline_ms = 0;
		} else {
			error = rf_sftp_room(work->sftp, &call);
		}
		if (error == 0)
			error = rf_sftp_ask_new(work->sftp, sizeof(struct stat_ask), stat_reply, &base);
		if (error == 0) {
			error = sftp_client_stat(rf_sftp_client(work->sftp), (const uint8_t *)work->path, strlen(work->path), &base->id);
			if (error == 0) {
				rf_sftp_ask_queued(base);
				error = rf_sftp_ask_wait(base, &call);
			}
			rf_sftp_ask_leave(base);
		}
		rf_link_unlock(link);
		if (work->hurried) {
			if (error != 0 && error != ETIMEDOUT)
				work->failed++;
		} else if (error != 0) {
			work->failed++;
		}
	}
	return NULL;
}

/* Many requests at once: the table of 64 fills, and requests left behind are freed. */
static void
test_requests(
	void)
{
	char config[PATH_SIZE * 2];
	char known[1024];
	char folder[PATH_SIZE];
	struct script script;
	struct rf_call call;
	struct rf_sftp_place *place = NULL;
	struct stat_thread work[8];
	pthread_t threads[8];
	int index;
	int error;

	key_config(config, sizeof(config), "userkey");
	known_line(known, sizeof(known), keys_server.port, host_key_line);
	home_make("requests", config, known);
	path_of(folder, "files");
	memset(&script, 0, sizeof(script));
	error = connect_to(keys_server.port, "127.0.0.1", folder, "", &script, 30000, NULL, &call, &place);
	check(error == 0, "connects for the requests");
	if (error != 0)
		return;
	for (index = 0; index < 8; index++) {
		work[index].sftp = place->sftp;
		work[index].path = place->top;
		work[index].count = 100;
		work[index].hurried = index >= 6;
		work[index].failed = 0;
		(void)pthread_create(&threads[index], NULL, stat_thread, &work[index]);
	}
	for (index = 0; index < 8; index++) {
		(void)pthread_join(threads[index], NULL);
		check(work[index].failed == 0, "requests answered or given up cleanly");
	}

	/* Stopping wakes everybody with ENOTCONN. */
	rf_sftp_stop(place->sftp);
	check(rf_sftp_state(place->sftp) == ENOTCONN, "a stopped session says ENOTCONN");
	work[0].count = 1;
	work[0].hurried = 0;
	work[0].failed = 0;
	(void)stat_thread(&work[0]);
	check(work[0].failed == 1, "a request after the stop fails");
	rf_sftp_disconnect(place);
}

/* Reads the lines the script made: the fingerprint and the public keys. */
static void
prepare(
	void)
{
	char path[PATH_SIZE];
	char text[1024];
	struct passwd *account;
	size_t length;

	account = getpwuid(getuid());
	(void)snprintf(user_name, sizeof(user_name), "%s", account->pw_name);
	path_of(path, "fingerprint");
	(void)read_text(path, fingerprint, sizeof(fingerprint));
	fingerprint[strcspn(fingerprint, "\n")] = '\0';
	path_of(path, "hostkey.pub");
	(void)read_text(path, text, sizeof(text));
	length = strcspn(text, "\n");
	text[length] = '\0';
	/* "ssh-ed25519 AAAA... comment": the comment is dropped. */
	(void)snprintf(host_key_line, sizeof(host_key_line), "%.*s", (int)(strrchr(text, ' ') - text), text);
	path_of(path, "otherkey.pub");
	(void)read_text(path, text, sizeof(text));
	text[strcspn(text, "\n")] = '\0';
	(void)snprintf(other_key_line, sizeof(other_key_line), "%.*s", (int)(strrchr(text, ' ') - text), text);
}

/* Writes one server's configuration and picks its port. */
static void
sshd_config_write(
	struct sshd *server,
	const char *extra)
{
	char path[PATH_SIZE];
	char text[PATH_SIZE * 4];

	server->port = free_port();
	(void)snprintf(text, sizeof(text),
		       "Port %u\nListenAddress 127.0.0.1\nHostKey %s/hostkey\nAuthorizedKeysFile %s/authorized\nStrictModes no\n%s",
		       server->port, directory, directory, extra);
	path_of(path, "%s.config", server->name);
	write_file(path, text);
}

int
main(
	int argc,
	char **argv)
{
	static char own_sshd[PATH_SIZE];
	char extra[PATH_SIZE * 2];

	if (argc != 2) {
		printf("usage: remote-sftp-connect-host-test DIRECTORY\n");
		return 2;
	}
	setvbuf(stdout, NULL, _IOLBF, 0);
	(void)signal(SIGPIPE, SIG_IGN);
	directory = argv[1];
	prepare();

	/* The servers. */
	path_of(own_sshd, "sshd");
	keys_server.program = "/usr/sbin/sshd";
	sshd_config_write(&keys_server, "PidFile none\nUsePAM no\nPasswordAuthentication no\nKbdInteractiveAuthentication no\nPerSourcePenalties no\nPermitUserRC no\nSubsystem sftp internal-sftp\n");
	password_server.program = own_sshd;
	(void)snprintf(extra, sizeof(extra), "PasswordAuthentication yes\nSubsystem sftp %s/sftp-server\n", directory);
	sshd_config_write(&password_server, extra);
	nosub_server.program = own_sshd;
	sshd_config_write(&nosub_server, "");
	badsub_server.program = own_sshd;
	sshd_config_write(&badsub_server, "Subsystem sftp /nonexistent/sftp-server\n");
	cipher_server.program = "/usr/sbin/sshd";
	sshd_config_write(&cipher_server, "PidFile none\nUsePAM no\nPerSourcePenalties no\nCiphers aes256-cbc\nKexAlgorithms diffie-hellman-group14-sha1\n");
	stall_server.program = own_sshd;
	(void)snprintf(extra, sizeof(extra), "Subsystem sftp %s/stall-sftp\n", directory);
	sshd_config_write(&stall_server, extra);
	sshd_start(&keys_server);
	sshd_start(&password_server);
	sshd_start(&nosub_server);
	sshd_start(&badsub_server);
	sshd_start(&stall_server);
	sshd_start(&cipher_server);

	test_keys();
	test_passphrase();
	test_host_keys();
	test_config();
	test_password();
	test_relative_folder();
	test_cut_during_question();
	test_no_subsystem();
	test_protocol();
	test_cancel();
	test_requests();

	sshd_stop(&keys_server);
	sshd_stop(&password_server);
	sshd_stop(&nosub_server);
	sshd_stop(&badsub_server);
	sshd_stop(&stall_server);
	sshd_stop(&cipher_server);

	if (failures != 0) {
		printf("remote-sftp-connect: %d checks failed\n", failures);
		return 1;
	}
	printf("remote-sftp-connect: all checks passed\n");
	return 0;
}
