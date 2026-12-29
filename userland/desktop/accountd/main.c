/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * accountd, the daemon of the users' online accounts: its start and the
 * process that waits for the two it forks (accountd(8),
 * docs/architecture/online-accounts.md).
 *
 * The starting process chooses the users, prepares /var/db/accountd, and
 * forks the parent of the network workers BEFORE it reads the machine key, so
 * that the key is never in the memory of a process that handles bytes from the
 * network, and no copy of it is inherited by a worker.  Then it reads or makes
 * the key, opens the socket and forks the store.  After that it holds no
 * descriptor but the standard three and the write end of its life pipe, keeps
 * no key, and only waits: when either child ends it ends the other and fails,
 * so that the service manager starts the daemon again.
 *
 * Besides the channel, two pipes are made before the two forks: the store
 * alone keeps the write end of the first and the workers' parent alone its
 * read end, so that the parent and its workers end when the store does, even
 * if the starting process is not there to end them; and the starting process
 * alone keeps the write end of the second while both the store and the
 * workers' parent watch its read end, so that neither remains if the starting
 * process ends unexpectedly.
 */

#include "key.h"
#include "privsep.h"
#include "protocol.h"
#include "provider.h"
#include "store.h"
#include "userland/base/libpasskey/crypto.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

/* Where the daemon keeps its files, and the directory above it, which the system may not have yet. */
#define AC_DIRECTORY		"/var/db/accountd"
#define AC_DIRECTORY_PARENT	"/var/db"

/* The seconds a child told to end may take before it is killed. */
#define AC_END_SECONDS		3

/* The command line: what tests change, and whether the log goes to standard error too. */
struct ac_options {
	int debug;
	const char *socket;
	const char *directory;
	const char *providers;
};

static void standard_descriptors(void);
static int parse_options(int argc, char **argv, struct ac_options *options);
static int prepare_directories(const char *directory, const struct ac_ids *ids, int *base, int *users);
static int open_socket(const char *path);
static pid_t start_net(int *channel, const int *life, const int *parent_life, const struct ac_ids *ids, int debug);
static pid_t start_store(int *descriptors, unsigned char *key, const struct ac_ids *ids, int debug);
static void child_signals(void);
static void wake(int number);
static int supervise(pid_t store, pid_t net);
static void end_children(pid_t store, pid_t net);
static int64_t clock_milliseconds(void);

/*
 * Runs the daemon.
 *
 * Returns 0 when it was told to end, and 1 when it could not start or one of
 * its processes ended.
 */
int
main(
	int argc,
	char **argv)
{
	struct ac_options options;
	struct ac_ids ids;
	struct sigaction action;
	struct rlimit core_limit;
	unsigned char key[AC_KEY_SIZE];
	sigset_t blocked;
	int channel[2];
	int life[2];
	int parent_life[2];
	int kept[5];
	int kept_parent;
	int base;
	int users;
	int listener;
	int status;
	int error;
	pid_t net;
	pid_t store;

	/* No descriptor of the daemon takes the place of a standard one. */
	standard_descriptors();

	/* The command line. */
	error = parse_options(argc, argv, &options);
	if (error != 0) {
		fprintf(stderr, "usage: accountd [-d] [-s socket] [-D directory] [-P providers]\n");
		return 1;
	}
	ac_providers_set_path(options.providers);
	openlog("accountd", LOG_PID | (options.debug ? LOG_PERROR : 0), LOG_DAEMON);

	/* Prevents core dumps from being created by any daemon process. */
	core_limit.rlim_cur = 0;
	core_limit.rlim_max = 0;
	status = setrlimit(RLIMIT_CORE, &core_limit);
	if (status != 0)
		syslog(LOG_WARNING, "could not set core size limit to zero: %m");

	/* A peer that went does not end a process. */
	(void)signal(SIGPIPE, SIG_IGN);

	/* The signals of the end wait until the starting process waits for them. */
	memset(&action, 0, sizeof(action));
	action.sa_handler = wake;
	(void)sigemptyset(&action.sa_mask);
	(void)sigaction(SIGCHLD, &action, NULL);
	(void)sigemptyset(&blocked);
	(void)sigaddset(&blocked, SIGCHLD);
	(void)sigaddset(&blocked, SIGTERM);
	(void)sigaddset(&blocked, SIGINT);
	(void)sigprocmask(SIG_BLOCK, &blocked, NULL);

	/* The users the processes run as. */
	error = ac_ids_choose(&ids);
	if (error != 0)
		return 1;
	if (!ids.drop)
		syslog(LOG_NOTICE, "not started by root: every process runs as this user");

	/* The directories. */
	error = prepare_directories(options.directory, &ids, &base, &users);
	if (error != 0) {
		syslog(LOG_ERR, "%s could not be prepared: %s", options.directory, strerror(error));
		return 1;
	}

	/*
	 * The channel between the store and the workers' parent, the pipe
	 * whose end tells that parent that the store is gone, and the pipe
	 * whose end tells both children that the starting process is gone;
	 * the workers' parent is forked first.
	 */
	status = socketpair(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0, channel);
	if (status != 0) {
		syslog(LOG_ERR, "no channel: %m");
		return 1;
	}
	status = pipe(life);
	if (status != 0) {
		syslog(LOG_ERR, "no pipe for the store's end: %m");
		return 1;
	}
	(void)fcntl(life[0], F_SETFD, FD_CLOEXEC);
	(void)fcntl(life[1], F_SETFD, FD_CLOEXEC);

	/* The pipe whose end tells both children that the starting process is gone. */
	status = pipe(parent_life);
	if (status != 0) {
		syslog(LOG_ERR, "no pipe for the starting process's end: %m");
		return 1;
	}
	(void)fcntl(parent_life[0], F_SETFD, FD_CLOEXEC);
	(void)fcntl(parent_life[1], F_SETFD, FD_CLOEXEC);

	/* The workers' parent is forked before the machine key is read. */
	net = start_net(channel, life, parent_life, &ids, options.debug);
	if (net < 0) {
		syslog(LOG_ERR, "the workers' parent could not start: %m");
		return 1;
	}

	/* The key, read only now, and the socket; both before the store is forked. */
	listener = -1;
	error = ac_key_open(base, key);
	if (error != 0)
		syslog(LOG_ERR, "the key in %s cannot be used: %s", options.directory, strerror(error));
	if (error == 0) {
		listener = open_socket(options.socket);
		if (listener < 0)
			syslog(LOG_ERR, "%s cannot be listened on: %m", options.socket);
	}
	if (listener < 0) {
		pk_crypto_wipe(key, sizeof(key));
		end_children(-1, net);
		return 1;
	}

	/*
	 * The store, with the socket, its end of the channel, the users'
	 * directory, the store life pipe's write end and the starting
	 * process's life pipe read end.
	 */
	kept[0] = listener;
	kept[1] = channel[0];
	kept[2] = users;
	kept[3] = life[1];
	kept[4] = parent_life[0];
	store = start_store(kept, key, &ids, options.debug);
	pk_crypto_wipe(key, sizeof(key));
	if (store < 0) {
		syslog(LOG_ERR, "the store could not start: %m");
		end_children(-1, net);
		return 1;
	}

	/* The starting process keeps only the write end of its life pipe and waits. */
	closelog();
	kept_parent = parent_life[1];
	ac_keep_with_standard(&kept_parent, 1U);
	(void)fcntl(kept_parent, F_SETFD, FD_CLOEXEC);
	openlog("accountd", LOG_PID | (options.debug ? LOG_PERROR : 0), LOG_DAEMON);
	status = supervise(store, net);

	/* Succeeded or not. */
	return status;
}

/* Opens /dev/null until the standard three are all open. */
static void
standard_descriptors(
	void)
{
	int descriptor;

	/* Each open takes the lowest free number. */
	for (;;) {
		descriptor = open("/dev/null", O_RDWR);
		if (descriptor < 0)
			return;
		if (descriptor > 2)
			break;
	}
	(void)close(descriptor);
}

/* Reads the options; 0, or EINVAL for a command line that is not one. */
static int
parse_options(
	int argc,
	char **argv,
	struct ac_options *options)
{
	int letter;

	/* What is used without options. */
	options->debug = 0;
	options->socket = ACP_SOCKET_PATH;
	options->directory = AC_DIRECTORY;
	options->providers = NULL;
	for (;;) {
		letter = getopt(argc, argv, "ds:D:P:");
		if (letter == -1)
			break;

		/* The option of the letter. */
		switch (letter) {
		case 'd':
			options->debug = 1;
			break;
		case 's':
			options->socket = optarg;
			break;
		case 'D':
			options->directory = optarg;
			break;
		case 'P':
			options->providers = optarg;
			break;
		default:
			return EINVAL;
		}
	}
	if (optind != argc)
		return EINVAL;

	/* Succeeded. */
	return 0;
}

/*
 * Makes the directory and its users directory where missing, sets their owner
 * and mode, and gives both held open.  Returns 0 or an errno value.
 */
static int
prepare_directories(
	const char *directory,
	const struct ac_ids *ids,
	int *base,
	int *users)
{
	int descriptor;
	int inner;
	int status;
	int differs;

	/* The system's own directory above the default one. */
	differs = strcmp(directory, AC_DIRECTORY);
	if (differs == 0) {
		status = mkdir(AC_DIRECTORY_PARENT, 0755);
		if (status != 0 && errno != EEXIST)
			return errno;
	}

	/* The daemon's directory, root's, which others may only pass through. */
	status = mkdir(directory, 0711);
	if (status != 0 && errno != EEXIST)
		return errno;
	descriptor = open(directory, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (descriptor < 0)
		return errno;
	if (ids->drop) {
		status = fchown(descriptor, 0, 0);
		if (status != 0)
			return errno;
	}
	status = fchmod(descriptor, 0711);
	if (status != 0)
		return errno;

	/* The users' files, the store's alone. */
	status = mkdirat(descriptor, "users", 0700);
	if (status != 0 && errno != EEXIST)
		return errno;
	inner = openat(descriptor, "users", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (inner < 0)
		return errno;
	if (ids->drop) {
		status = fchown(inner, ids->store_uid, ids->store_gid);
		if (status != 0)
			return errno;
	}
	status = fchmod(inner, 0700);
	if (status != 0)
		return errno;

	/* Succeeded: both are ready. */
	*base = descriptor;
	*users = inner;
	return 0;
}

/*
 * Opens the clients' socket, which every user may connect to; the store
 * decides whom it serves.  Returns the socket, or -1 with errno.
 */
static int
open_socket(
	const char *path)
{
	struct sockaddr_un address;
	mode_t before;
	size_t length;
	int descriptor;
	int status;

	/* The address of the path, which has little room. */
	length = strlen(path);
	if (length >= sizeof(address.sun_path)) {
		errno = ENAMETOOLONG;
		return -1;
	}
	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	memcpy(address.sun_path, path, length + 1U);
	descriptor = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (descriptor < 0)
		return -1;

	/* A socket an earlier run left is in the way. */
	status = unlink(path);
	if (status != 0 && errno != ENOENT) {
		(void)close(descriptor);
		return -1;
	}

	/* Made for the owner alone, then opened to all, then listening. */
	before = umask(0177);
	status = bind(descriptor, (const struct sockaddr *)&address, sizeof(address));
	(void)umask(before);
	if (status == 0)
		status = chmod(path, 0666);
	if (status == 0)
		status = listen(descriptor, 64);
	if (status != 0) {
		(void)close(descriptor);
		return -1;
	}

	/* Succeeded: the socket listens. */
	return descriptor;
}

/* Forks the parent of the workers; the parent process gets its ID, or -1. */
static pid_t
start_net(
	int *channel,
	const int *life,
	const int *parent_life,
	const struct ac_ids *ids,
	int debug)
{
	int kept[3];
	pid_t child;

	child = fork();
	if (child != 0)
		return child;

	/*
	 * The workers' parent: its end of the channel, the store's life pipe
	 * read end and the starting process's life pipe read end, and nothing
	 * else; neither write end is kept, or the pipes would never end.
	 */
	closelog();
	kept[0] = channel[1];
	kept[1] = life[0];
	kept[2] = parent_life[0];
	if (debug)
		ac_keep_with_standard(kept, 3U);
	else
		ac_keep_only(kept, 3U);
	if (ids->drop)
		ac_drop(ids->net_uid, ids->net_gid);
	openlog("accountd", LOG_PID | (debug ? LOG_PERROR : 0), LOG_DAEMON);
	ac_net_run_with_store(kept[0], kept[1], kept[2]);
	_exit(0);
}

/*
 * Forks the store with its five descriptors (the socket, the channel, the
 * users' directory, the store life pipe's write end and the starting process's
 * life pipe read end); the parent process gets its ID, or -1.
 */
static pid_t
start_store(
	int *descriptors,
	unsigned char *key,
	const struct ac_ids *ids,
	int debug)
{
	pid_t child;

	child = fork();
	if (child != 0)
		return child;

	/* The store: its five descriptors and nothing else; the starting process's write end is not kept. */
	closelog();
	if (debug)
		ac_keep_with_standard(descriptors, 5U);
	else
		ac_keep_only(descriptors, 5U);
	(void)fcntl(descriptors[3], F_SETFD, FD_CLOEXEC);
	if (ids->drop)
		ac_drop(ids->store_uid, ids->store_gid);
	openlog("accountd", LOG_PID | (debug ? LOG_PERROR : 0), LOG_DAEMON);
	child_signals();
	ac_store_run(descriptors[0], descriptors[1], descriptors[2], descriptors[4], key);
	pk_crypto_wipe(key, AC_KEY_SIZE);
	_exit(1);
}

/* Gives a child the ordinary signals back. */
static void
child_signals(
	void)
{
	sigset_t none;

	(void)signal(SIGCHLD, SIG_DFL);
	(void)signal(SIGTERM, SIG_DFL);
	(void)signal(SIGINT, SIG_DFL);
	(void)sigemptyset(&none);
	(void)sigprocmask(SIG_SETMASK, &none, NULL);
}

/* The handler of SIGCHLD: the signal only has to stay pending. */
static void
wake(
	int number)
{
	(void)number;
}

/*
 * Waits until one child ends or the daemon is told to end, then ends what is
 * left.  Returns 0 when it was told to, else 1.
 */
static int
supervise(
	pid_t store,
	pid_t net)
{
	struct timespec second;
	sigset_t watched;
	pid_t ended;
	int number;
	int status;
	int requested;

	(void)sigemptyset(&watched);
	(void)sigaddset(&watched, SIGCHLD);
	(void)sigaddset(&watched, SIGTERM);
	(void)sigaddset(&watched, SIGINT);
	second.tv_sec = 1;
	second.tv_nsec = 0;
	requested = 0;
	for (;;) {
		ended = waitpid(-1, &status, WNOHANG);
		if (ended == store) {
			syslog(LOG_ERR, "the store ended: ending");
			store = -1;
			break;
		}
		if (ended == net) {
			syslog(LOG_ERR, "the workers' parent ended: ending");
			net = -1;
			break;
		}
		if (ended < 0 && errno == ECHILD)
			break;

		/* A signal, or a second, so that a lost one only delays. */
		number = sigtimedwait(&watched, NULL, &second);
		if (number == SIGTERM || number == SIGINT) {
			requested = 1;
			break;
		}
	}
	end_children(store, net);
	closelog();
	if (!requested)
		return 1;

	/* Succeeded: the daemon ended as told. */
	return 0;
}

/* Tells the children left (-1: none) to end, and kills one that does not within AC_END_SECONDS. */
static void
end_children(
	pid_t store,
	pid_t net)
{
	struct timespec pause;
	pid_t children[2];
	pid_t ended;
	int64_t deadline;
	int64_t now;
	sigset_t watched;
	int status;
	int left;
	unsigned i;

	/* Both told at once. */
	children[0] = store;
	children[1] = net;
	for (i = 0; i < 2U; i++) {
		if (children[i] > 0)
			(void)kill(children[i], SIGTERM);
	}

	/* Then each end, looked at ten times a second. */
	(void)sigemptyset(&watched);
	(void)sigaddset(&watched, SIGCHLD);
	pause.tv_sec = 0;
	pause.tv_nsec = 100000000L;
	deadline = clock_milliseconds() + AC_END_SECONDS * 1000;
	for (;;) {
		left = 0;
		for (i = 0; i < 2U; i++) {
			if (children[i] <= 0)
				continue;
			ended = waitpid(children[i], &status, WNOHANG);
			if (ended == children[i] || (ended < 0 && errno == ECHILD))
				children[i] = -1;
			else
				left = 1;
		}
		now = clock_milliseconds();
		if (!left || now >= deadline)
			break;
		(void)sigtimedwait(&watched, NULL, &pause);
	}

	/* One that did not end is killed. */
	for (i = 0; i < 2U; i++) {
		if (children[i] <= 0)
			continue;
		(void)kill(children[i], SIGKILL);
		do {
			ended = waitpid(children[i], &status, 0);
		} while (ended < 0 && errno == EINTR);
	}
}

/* The monotonic clock in milliseconds. */
static int64_t
clock_milliseconds(
	void)
{
	struct timespec now;
	int status;

	/* A clock that fails gives the start of time, so that limits run out. */
	status = clock_gettime(CLOCK_MONOTONIC, &now);
	if (status != 0)
		return 0;

	/* Succeeded: the time. */
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}
