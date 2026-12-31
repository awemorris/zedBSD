/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A child of the parent (child.h).  Its first message, START, says what it is
 * for: serving one registration (one connection and one mount), testing a
 * connection, or clearing away a removed one.
 *
 * The main thread has the wire to the parent, the mount and the timers.  The
 * server calls ask and changed on its thread, a mount calls gone on its own;
 * each of them changes the child's state under its lock, queues what the
 * parent is to hear and wakes the main thread with a byte on a pipe.  A
 * question waits in ask until the parent answers it or nobody is there to.
 *
 * A password lives only as long as the connection that it is for takes to be
 * made; it is kept by the account's secret store when the user says so, and
 * wiped.
 */

#include "userland/desktop/remotefiles/child.h"

#include "userland/desktop/libonline/json.h"
#include "userland/desktop/remotefiles/backends.h"
#include "userland/desktop/remotefiles/mount.h"
#include "userland/desktop/remotefiles/server.h"
#include "userland/desktop/remotefiles/servers.h"
#include "userland/desktop/remotefiles/wire.h"

#include <keiland/keiland_secret.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <pwd.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

/* Test builds shrink the waits by dividing them. */
#ifndef RF_TIME_DIV
#define RF_TIME_DIV		1LL
#endif

/* How long a child waits for its task. */
#define CHILD_START_MS		10000LL

/* How long, and how often, a serving child waits for the child before it to let go of the registration. */
#define CHILD_LOCK_MS		70000LL
#define CHILD_LOCK_LOOK_MS	500LL

/* How long a question waits for its answer. */
#define CHILD_ASK_MS		300000LL

/* How long the mount stays after the parent went, for a new parent to take over. */
#define CHILD_ORPHAN_MS		60000LL

/* How often the server's space is asked. */
#define CHILD_SPACE_MS		60000LL

/* How long a test of a connection may take, the time of its questions aside. */
#define CHILD_TEST_MS		180000LL

/*
 * The most shared folders a test tells, and the most bytes of their names and
 * notes as they are written in a message, so that the answer stays under one.
 */
#define CHILD_SHARES_MOST	256U
#define CHILD_SHARES_BYTES	32768U

/*
 * What the detail of a missing place says when it is the shared folder: the
 * server's status for a name it does not share, and the start of our own words
 * about a share that holds no files.
 */
#define CHILD_NO_SHARE		"STATUS_BAD_NETWORK_NAME"
#define CHILD_SHARE_WORDS	"share: "

/*
 * How long one try of the mount waits for the mount an earlier child left, and
 * how long until the next try while programs keep files of it open.
 */
#define CHILD_MOUNT_SECONDS	1U
#define CHILD_MOUNT_AGAIN_MS	2000LL

/* How long ending may take before the process is ended anyway, in seconds. */
#define CHILD_WATCHDOG_SECONDS	8U

/* How long what is queued for the parent may take to leave at the end. */
#define CHILD_FLUSH_MS		1000LL

/* The longest sleep of the main thread. */
#define CHILD_SLEEP_MS		60000LL

/* The secrets one connection may be asked for that are kept until it stands. */
#define CHILD_SECRETS		4U

/* How deep a registration's directory is followed when it is removed. */
#define CHILD_REMOVE_DEPTH	32U

/* What the child is for, as START says. */
#define CHILD_USE_SERVE		0
#define CHILD_USE_TEST		1
#define CHILD_USE_FORGET	2

/* The bytes of the mark of this boot: 32 digits and the end. */
#define CHILD_BOOT_SIZE		33U

/* Why the child ends. */
#define CHILD_GOES_ON		0
#define CHILD_END_DISCONNECT	1	/* the parent asked for it: a result is due */
#define CHILD_END_SIGNAL	2
#define CHILD_END_UNMOUNTED	3
#define CHILD_END_ORPHAN	4	/* the parent went and no new one came */

/* What became of a question. */
#define CHILD_NOT_ANSWERED	0
#define CHILD_ANSWERED		1
#define CHILD_CANCELLED		2

/* A secret the user gave, kept until the connection stands. */
struct child_secret {
	char label[KL_SECRET_LABEL_MAX];
	char secret[1025];
	int remember;
	int used;
};

/* A shared folder a test found. */
struct child_share {
	char name[256];
	char note[128];			/* what the server says of it; cut when longer */
};

/* What the parent was last told of the connection. */
struct child_told {
	char phase[12];
	char error[33];
	char detail[256];
	int mounted;
	uint64_t total;
	uint64_t left;
};

/*
 * One child.  It lives from rf_child_main's start to its return.  The fields
 * after lock are guarded by it; the rest belong to the main thread.
 */
struct child_state {
	struct rf_registration entry;
	int use;			/* CHILD_USE_* */
	int forget_folder;
	int forget_secret;
	char home[PATH_MAX];
	char directory[PATH_MAX];	/* ~/.local/share/keiland/remote/<id> */
	char place[PATH_MAX];		/* ~/Servers/<name> while it is mounted */
	char boot[CHILD_BOOT_SIZE];	/* the mark of this start of the machine, of a serving child */
	const struct rf_backend *backend;
	struct rf_target target;
	struct rf_server *server;
	struct rf_mount *mount;
	int lock_descriptor;		/* pid.lock, -1 without one */
	int wake[2];			/* the pipe that wakes the main thread */
	int64_t next_space_ms;
	int64_t mount_again_ms;		/* the mount is not tried before this, while an earlier one is in use */
	pthread_t space_thread;
	int space_running;
	pthread_t test_thread;
	atomic_int given_up;		/* a test's call is given up */

	pthread_mutex_t lock;
	pthread_cond_t answered;	/* a question's answer, or no reason left to wait */
	struct rf_wire *wire;		/* NULL: the parent went */
	int end;			/* CHILD_GOES_ON or CHILD_END_* */
	int64_t orphan_ms;		/* when the parent went; 0: it is there */
	int answers;			/* somebody answers questions */
	int halting;			/* the server stops: no question waits */
	int retry_wanted;		/* try now, or look at a connection that stands */
	int remount_wanted;		/* try again after a mount that could not be made */
	int ask_wanted;			/* disconnect if no file is open */
	int unmounted;			/* the mount was taken away */
	uint32_t next_number;
	uint32_t waiting_number;	/* 0: no question waits */
	int replied;			/* CHILD_NOT_ANSWERED or what came */
	struct rf_answer reply;
	int reply_remember;
	struct child_secret secrets[CHILD_SECRETS];
	enum rf_phase phase;		/* as the server last told it */
	int phase_error;
	char phase_detail[256];
	int mount_failed;
	char mount_word[16];
	char mount_detail[256];
	uint64_t total;
	uint64_t left;
	int space_done;			/* the space thread is over */
	int test_done;
	int test_error;
	char test_detail[256];
	struct child_share *shares;	/* of a test that listed them; the test thread fills these before test_done */
	size_t share_count;
	size_t share_bytes;
	int shares_more;		/* the server has more than are kept */
	int shares_told;		/* the test listed them, also when there are none */
	struct child_told told;
};

/* The write end of the pipe the signal handler writes into, -1 before it is made. */
static volatile sig_atomic_t child_signal_fd = -1;

static int child_prepare(struct child_state *state, int descriptor);
static void child_release(struct child_state *state);
static int child_start(struct child_state *state);
static int child_read_start(struct child_state *state, const char *json, size_t length);
static int child_boot_fine(const char *boot);
static int child_serve(struct child_state *state);
static int child_make_folders(struct child_state *state);
static int child_take_lock(struct child_state *state);
static void child_clear_lists(struct child_state *state);
static void child_open_server(struct child_state *state);
static void child_stop_server(struct child_state *state);
static void child_turn(struct child_state *state, int64_t now_ms, int64_t *wake_ms);
static void child_make_mount(struct child_state *state);
static void child_watch_space(struct child_state *state, int64_t now_ms, int64_t *wake_ms);
static void *child_space_main(void *argument);
static void child_finish(struct child_state *state);
static void *child_watchdog_main(void *argument);
static int child_test(struct child_state *state);
static void *child_test_main(void *argument);
static int child_list_shares(struct child_state *state, void *server, struct rf_call *call);
static int child_share(void *context, const char *name, const char *note);
static int child_share_named(const char *name);
static size_t child_written(const char *text);
static int child_add_shares(const struct child_state *state, struct mj_value *body);
static int child_forget(struct child_state *state);
static int child_remove_folder(struct child_state *state);
static int child_remove_at(int above, const char *name, dev_t device, unsigned depth);
static int child_forget_password(struct child_state *state);
static void child_wait(struct child_state *state, int64_t timeout_ms);
static void child_read_signals(struct child_state *state);
static void child_message(struct child_state *state, unsigned op, const char *json, size_t length);
static void child_take_answer(struct child_state *state, struct mj_value *body);
static void child_lose_parent(struct child_state *state);
static int child_send(struct child_state *state, unsigned op, struct mj_value *body);
static void child_send_result(struct child_state *state, const char *word, const char *detail, unsigned busy);
static void child_send_gone(struct child_state *state, uint32_t number);
static void child_flush(struct child_state *state);
static void child_tell(struct child_state *state);
static int child_ask(void *context, const struct rf_question *question, struct rf_answer *answer);
static int child_send_question(struct child_state *state, const struct rf_question *question, uint32_t number, int waits);
static void child_hold_secret(struct child_state *state, const char *label, const char *secret, int remember);
static void child_keep_secrets(struct child_state *state);
static void child_wipe_secrets(struct child_state *state);
static void child_changed(void *context, enum rf_phase phase, int error, const char *detail);
static void child_gone(void *context);
static const char *child_word(int error, const char *detail, const struct rf_place *place);
static const char *child_word_missing(const char *detail, const struct rf_place *place);
static void child_clean(char *out, size_t size, const char *in);
static size_t child_sequence(const unsigned char *text);
static void child_wake(struct child_state *state);
static void child_on_signal(int number);
static int child_deadline(struct timespec *deadline, int64_t after_ms);
static int64_t child_now_ms(void);

/*
 * Runs a child over its wire.
 */
int
rf_child_main(
	int descriptor)
{
	struct child_state *state;
	struct rlimit limit;
	int status;

	/* What the child makes is the user's alone, it leaves no core, and a closed socket is an error. */
	(void)umask(077);
	limit.rlim_cur = 0;
	limit.rlim_max = 0;
	(void)setrlimit(RLIMIT_CORE, &limit);
	(void)signal(SIGPIPE, SIG_IGN);

	/* The state is large, because it holds the secrets and the paths. */
	state = calloc(1U, sizeof(*state));
	if (state == NULL) {
		(void)close(descriptor);
		return 1;
	}

	/* Makes the lock, the pipe, the signals and the wire. */
	status = child_prepare(state, descriptor);
	if (status != 0) {
		free(state);
		return status;
	}

	/* Takes the task, then does it. */
	status = child_start(state);
	if (status == 0) {
		if (state->use == CHILD_USE_TEST)
			status = child_test(state);
		else if (state->use == CHILD_USE_FORGET)
			status = child_forget(state);
		else
			status = child_serve(state);
	} else if (status < 0) {
		/* Told to end before there was a task. */
		status = 0;
	}

	/* Lets everything go; the secrets are wiped. */
	child_release(state);

	/* The exit status. */
	return status;
}

/* Makes the lock, the pipe, the signals and the wire.  0 or an exit status; the descriptor is closed on failure. */
static int
child_prepare(
	struct child_state *state,
	int descriptor)
{
	pthread_condattr_t attributes;
	struct sigaction action;
	const char *home;
	int written;
	int status;
	int index;
	int error;

	state->lock_descriptor = -1;
	state->wake[0] = -1;
	state->wake[1] = -1;

	/* The home holds the registration's directory and the mounts. */
	home = getenv("HOME");
	if (home == NULL || home[0] != '/') {
		(void)close(descriptor);
		return 78;
	}

	written = snprintf(state->home, sizeof(state->home), "%s", home);
	if (written < 0 || (size_t)written >= sizeof(state->home)) {
		(void)close(descriptor);
		return 78;
	}

	/* The lock, and a condition on the clock that never jumps. */
	error = pthread_mutex_init(&state->lock, NULL);
	if (error == 0)
		error = pthread_condattr_init(&attributes);
	if (error == 0) {
		error = pthread_condattr_setclock(&attributes, CLOCK_MONOTONIC);
		if (error == 0)
			error = pthread_cond_init(&state->answered, &attributes);
		(void)pthread_condattr_destroy(&attributes);
	}

	if (error != 0) {
		(void)close(descriptor);
		return 1;
	}

	/* The pipe the threads and the signals wake the main thread with; neither end waits. */
	status = pipe(state->wake);
	if (status != 0) {
		(void)close(descriptor);
		return 1;
	}

	for (index = 0; index < 2; index++) {
		(void)fcntl(state->wake[index], F_SETFD, FD_CLOEXEC);
		(void)fcntl(state->wake[index], F_SETFL, O_NONBLOCK);
	}

	/* The signals that end the child are read in the loop. */
	child_signal_fd = state->wake[1];
	memset(&action, 0, sizeof(action));
	action.sa_handler = child_on_signal;
	(void)sigemptyset(&action.sa_mask);
	(void)sigaction(SIGTERM, &action, NULL);
	(void)sigaction(SIGINT, &action, NULL);

	/* The wire takes the descriptor. */
	error = rf_wire_open(descriptor, &state->wire);
	if (error != 0) {
		child_signal_fd = -1;
		(void)close(descriptor);
		(void)close(state->wake[0]);
		(void)close(state->wake[1]);
		(void)pthread_cond_destroy(&state->answered);
		(void)pthread_mutex_destroy(&state->lock);
		return 1;
	}

	/* Succeeded. */
	return 0;
}

/* Wipes and frees everything a child holds; state is freed. */
static void
child_release(
	struct child_state *state)
{
	/* No signal writes into the pipe from now on. */
	child_signal_fd = -1;

	/* The wire wipes its buffers. */
	rf_wire_close(state->wire);
	state->wire = NULL;

	/* The secrets and the last answer. */
	child_wipe_secrets(state);
	explicit_bzero(&state->reply, sizeof(state->reply));
	free(state->shares);
	state->shares = NULL;

	/* The lock of the registration goes with the process. */
	if (state->lock_descriptor >= 0)
		(void)close(state->lock_descriptor);
	if (state->wake[0] >= 0)
		(void)close(state->wake[0]);
	if (state->wake[1] >= 0)
		(void)close(state->wake[1]);
	(void)pthread_cond_destroy(&state->answered);
	(void)pthread_mutex_destroy(&state->lock);
	free(state);
}

/* Waits for START.  0: state holds the task; -1: told to end first; else an exit status. */
static int
child_start(
	struct child_state *state)
{
	struct pollfd polled[2];
	unsigned op;
	char *json;
	size_t length;
	int64_t deadline_ms;
	int64_t now_ms;
	int taken;
	int ready;
	int error;
	int status;

	/* The parent sends it at once. */
	deadline_ms = child_now_ms() + CHILD_START_MS;
	for (;;) {
		taken = rf_wire_take(state->wire, &op, &json, &length);
		if (taken != 0)
			break;

		now_ms = child_now_ms();
		if (now_ms >= deadline_ms)
			return 78;

		/* Waits for the wire or a signal. */
		polled[0].fd = rf_wire_descriptor(state->wire);
		polled[0].events = rf_wire_wants(state->wire);
		polled[0].revents = 0;
		polled[1].fd = state->wake[0];
		polled[1].events = POLLIN;
		polled[1].revents = 0;
		ready = poll(polled, 2U, (int)(deadline_ms - now_ms));
		if (ready < 0 && errno != EINTR)
			return 1;

		child_read_signals(state);
		if (state->end != CHILD_GOES_ON)
			return -1;

		error = rf_wire_step(state->wire, polled[0].revents);
		if (error != 0) {
			taken = rf_wire_take(state->wire, &op, &json, &length);
			if (taken != 0)
				break;
			return 78;
		}
	}

	/* Anything but START first is wrong. */
	status = 78;
	if (op == RF_WIRE_START)
		status = child_read_start(state, json, length);
	explicit_bzero(json, length);
	free(json);
	return status;
}

/* Reads START into state.  0 or 78. */
static int
child_read_start(
	struct child_state *state,
	const char *json,
	size_t length)
{
	struct mj_value *body;
	struct mj_value *server;
	const char *use;
	const char *boot;
	int written;
	int different;
	int fine;
	int error;

	/* The body is one object. */
	body = NULL;
	error = ol_json_parse(json, length, &body);
	if (error != 0)
		return 78;

	/* The registration it is for, and what to do with it. */
	server = ol_json_object(body, "server");
	error = rf_registration_from_json(server, &state->entry);
	use = ol_json_text(body, "use");
	if (error != 0 || use == NULL) {
		mj_free(body);
		return 78;
	}

	state->use = CHILD_USE_SERVE;
	different = strcmp(use, "test");
	if (different == 0)
		state->use = CHILD_USE_TEST;
	different = strcmp(use, "forget");
	if (different == 0)
		state->use = CHILD_USE_FORGET;

	/* Whether somebody answers, and what a forgetting clears. */
	(void)ol_json_boolean(body, "answers", &state->answers);
	(void)ol_json_boolean(body, "forget_folder", &state->forget_folder);
	(void)ol_json_boolean(body, "forget_secret", &state->forget_secret);

	/* A serving child keeps copies, which the mark of this boot tells apart from an earlier one's. */
	fine = 1;
	if (state->use == CHILD_USE_SERVE) {
		boot = ol_json_text(body, "boot");
		fine = child_boot_fine(boot);
		if (fine != 0)
			(void)snprintf(state->boot, sizeof(state->boot), "%s", boot);
	}

	mj_free(body);
	if (fine == 0)
		return 78;

	/* A registration's own directory is named by its id, which must be one. */
	if (state->use != CHILD_USE_TEST) {
		fine = rf_servers_id_fine(state->entry.id);
		if (fine == 0)
			return 78;
		written = snprintf(state->directory,
				   sizeof(state->directory),
				   "%s/.local/share/keiland/remote/%s",
				   state->home,
				   state->entry.id);
		if (written < 0 || (size_t)written >= sizeof(state->directory))
			return 78;
	}

	/* Where to go; the texts stay in the entry. */
	rf_place_target(&state->entry.place, state->entry.key_file, &state->target);
	state->target.guest = state->entry.guest;
	state->backend = rf_backend_find(state->entry.place.scheme);

	/* Succeeded. */
	return 0;
}

/* Tells whether a text is a mark of a boot: 32 digits of 0-9 and a-f. */
static int
child_boot_fine(
	const char *boot)
{
	size_t index;

	/* A missing one is not. */
	if (boot == NULL)
		return 0;

	/* One digit at a time. */
	for (index = 0; index < CHILD_BOOT_SIZE - 1U; index++) {
		if (boot[index] >= '0' && boot[index] <= '9')
			continue;
		if (boot[index] >= 'a' && boot[index] <= 'f')
			continue;
		return 0;
	}

	/* Nothing may follow the thirty-second. */
	if (boot[index] != '\0')
		return 0;

	/* Succeeded: the mark is fine. */
	return 1;
}

/* Serves one registration until there is a reason to end.  The value is the exit status. */
static int
child_serve(
	struct child_state *state)
{
	int64_t now_ms;
	int64_t wake_ms;
	int end;
	int error;

	/* The directory of the registration, then its lock, which a child before this one may still hold. */
	error = child_make_folders(state);
	if (error != 0)
		return 1;
	error = child_take_lock(state);
	if (error != 0)
		return 1;

	/* Connects, unless it was told to end while it waited. */
	(void)pthread_mutex_lock(&state->lock);
	end = state->end;
	(void)pthread_mutex_unlock(&state->lock);
	if (end == CHILD_GOES_ON) {
		child_clear_lists(state);
		child_open_server(state);
	}

	/* One turn for each thing that happens. */
	for (;;) {
		(void)pthread_mutex_lock(&state->lock);
		end = state->end;
		(void)pthread_mutex_unlock(&state->lock);
		if (end != CHILD_GOES_ON)
			break;

		now_ms = child_now_ms();
		wake_ms = now_ms + CHILD_SLEEP_MS;
		child_turn(state, now_ms, &wake_ms);

		/* The parent hears what changed, then the child waits. */
		(void)pthread_mutex_lock(&state->lock);
		end = state->end;
		child_tell(state);
		(void)pthread_mutex_unlock(&state->lock);
		if (end != CHILD_GOES_ON)
			break;
		now_ms = child_now_ms();
		child_wait(state, wake_ms > now_ms ? wake_ms - now_ms : 0);
	}

	/* The mount and the connection end; a disconnection asked for is answered. */
	child_finish(state);
	if (end == CHILD_END_DISCONNECT) {
		(void)pthread_mutex_lock(&state->lock);
		child_send_result(state, "", "", 0U);
		(void)pthread_mutex_unlock(&state->lock);
		child_flush(state);
	}

	/* Succeeded: it ended as it was to. */
	return 0;
}

/* Makes ~/.local/share/keiland/remote/<id>/ and its parts.  0 or an errno. */
static int
child_make_folders(
	struct child_state *state)
{
	static const char *const parts[] = {
		"/.local", "/.local/share", "/.local/share/keiland", "/.local/share/keiland/remote"
	};
	char path[PATH_MAX];
	size_t index;
	int written;
	int status;

	/* The directories above, each the user's own when it is new. */
	for (index = 0; index < sizeof(parts) / sizeof(parts[0]); index++) {
		written = snprintf(path, sizeof(path), "%s%s", state->home, parts[index]);
		if (written < 0 || (size_t)written >= sizeof(path))
			return ENAMETOOLONG;
		status = mkdir(path, 0700);
		if (status != 0 && errno != EEXIST)
			return errno;
	}

	/* The registration's, with its lists and its cache. */
	status = mkdir(state->directory, 0700);
	if (status != 0 && errno != EEXIST)
		return errno;
	written = snprintf(path, sizeof(path), "%s/lists", state->directory);
	if (written < 0 || (size_t)written >= sizeof(path))
		return ENAMETOOLONG;
	status = mkdir(path, 0700);
	if (status != 0 && errno != EEXIST)
		return errno;
	written = snprintf(path, sizeof(path), "%s/cache", state->directory);
	if (written < 0 || (size_t)written >= sizeof(path))
		return ENAMETOOLONG;
	status = mkdir(path, 0700);
	if (status != 0 && errno != EEXIST)
		return errno;

	/* Succeeded. */
	return 0;
}

/* Waits for the lock of the registration and writes this process into it.  0, or an errno; 0 also when told to end while waiting. */
static int
child_take_lock(
	struct child_state *state)
{
	char path[PATH_MAX];
	char text[32];
	int64_t deadline_ms;
	int64_t now_ms;
	ssize_t wrote;
	int written;
	int status;
	int end;

	/* The lock file is in the registration's directory. */
	written = snprintf(path, sizeof(path), "%s/pid.lock", state->directory);
	if (written < 0 || (size_t)written >= sizeof(path))
		return ENAMETOOLONG;
	state->lock_descriptor = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
	if (state->lock_descriptor < 0)
		return errno;

	/* A child before this one may still be ending. */
	deadline_ms = child_now_ms() + CHILD_LOCK_MS / RF_TIME_DIV;
	for (;;) {
		status = flock(state->lock_descriptor, LOCK_EX | LOCK_NB);
		if (status == 0)
			break;
		if (errno != EWOULDBLOCK && errno != EINTR)
			return errno;
		now_ms = child_now_ms();
		if (now_ms >= deadline_ms)
			return ETIMEDOUT;

		/* The parent hears that it is connecting; the wire is served meanwhile. */
		(void)pthread_mutex_lock(&state->lock);
		if (state->orphan_ms != 0 && now_ms - state->orphan_ms >= CHILD_ORPHAN_MS / RF_TIME_DIV)
			state->end = CHILD_END_ORPHAN;
		end = state->end;
		child_tell(state);
		(void)pthread_mutex_unlock(&state->lock);
		if (end != CHILD_GOES_ON)
			return 0;
		child_wait(state, CHILD_LOCK_LOOK_MS / RF_TIME_DIV + 1);
	}

	/* The number tells a later parent whom to tell to end. */
	written = snprintf(text, sizeof(text), "%d\n", (int)getpid());
	status = ftruncate(state->lock_descriptor, 0);
	if (status != 0 || written < 0)
		return errno != 0 ? errno : EIO;
	wrote = pwrite(state->lock_descriptor, text, (size_t)written, 0);
	if (wrote != (ssize_t)written)
		return EIO;

	/* Succeeded: this child has the registration. */
	return 0;
}

/* Removes the list files an earlier child left. */
static void
child_clear_lists(
	struct child_state *state)
{
	char path[PATH_MAX];
	struct dirent *found;
	struct stat status;
	DIR *folder;
	int written;
	int above;
	int result;
	int dot;
	int dots;

	/* The directory of the list files. */
	written = snprintf(path, sizeof(path), "%s/lists", state->directory);
	if (written < 0 || (size_t)written >= sizeof(path))
		return;
	folder = opendir(path);
	if (folder == NULL)
		return;
	above = dirfd(folder);
	result = fstat(above, &status);

	/* Each of them, whatever it is. */
	for (;;) {
		found = readdir(folder);
		if (found == NULL || result != 0)
			break;
		dot = strcmp(found->d_name, ".");
		dots = strcmp(found->d_name, "..");
		if (dot == 0 || dots == 0)
			continue;
		(void)child_remove_at(above, found->d_name, status.st_dev, 0U);
	}

	(void)closedir(folder);
}

/* Starts connecting.  A protocol this program does not have leaves the phase failed. */
static void
child_open_server(
	struct child_state *state)
{
	struct rf_server_options options;
	struct rf_server *server;
	int error;

	/* A registration of a protocol that is not here cannot be connected. */
	if (state->backend == NULL) {
		(void)pthread_mutex_lock(&state->lock);
		state->mount_failed = 1;
		(void)snprintf(state->mount_word, sizeof(state->mount_word), "lost");
		(void)snprintf(state->mount_detail, sizeof(state->mount_detail), "%s: not supported", state->entry.place.scheme);
		(void)pthread_mutex_unlock(&state->lock);
		return;
	}

	/* The server asks and tells through this child. */
	rf_server_defaults(&options);
	options.backend = state->backend;
	options.target = state->target;
	options.asker.ask = child_ask;
	options.asker.context = state;
	options.changed = child_changed;
	options.context = state;

	(void)pthread_mutex_lock(&state->lock);
	state->phase = RF_PHASE_CONNECTING;
	state->phase_error = 0;
	state->phase_detail[0] = '\0';
	(void)pthread_mutex_unlock(&state->lock);

	server = NULL;
	error = rf_server_open(&options, &server);
	if (error != 0) {
		(void)pthread_mutex_lock(&state->lock);
		state->mount_failed = 1;
		(void)snprintf(state->mount_word, sizeof(state->mount_word), "lost");
		(void)snprintf(state->mount_detail, sizeof(state->mount_detail), "%s", strerror(error));
		(void)pthread_mutex_unlock(&state->lock);
		return;
	}

	state->server = server;
}

/* Stops and closes the server; a question it waits for is given up first. */
static void
child_stop_server(
	struct child_state *state)
{
	/* A question that waits is given up, or the stop would wait for it. */
	(void)pthread_mutex_lock(&state->lock);
	state->halting = 1;
	(void)pthread_cond_broadcast(&state->answered);
	(void)pthread_mutex_unlock(&state->lock);

	/* The space thread uses the server until its call is given up. */
	if (state->server != NULL)
		rf_server_stop(state->server);
	if (state->space_running != 0) {
		(void)pthread_join(state->space_thread, NULL);
		state->space_running = 0;
	}

	if (state->server != NULL)
		rf_server_close(state->server);
	state->server = NULL;

	(void)pthread_mutex_lock(&state->lock);
	state->halting = 0;
	(void)pthread_mutex_unlock(&state->lock);
}

/* Does what the state asks for: retries, a disconnection, the mount, the space and the end of an orphan. */
static void
child_turn(
	struct child_state *state,
	int64_t now_ms,
	int64_t *wake_ms)
{
	enum rf_phase phase;
	int64_t orphan_ms;
	int64_t due_ms;
	unsigned busy;
	int retry;
	int remount;
	int asked;
	int unmounted;
	int failed;

	/* Takes what was asked for. */
	(void)pthread_mutex_lock(&state->lock);
	retry = state->retry_wanted;
	remount = state->remount_wanted;
	asked = state->ask_wanted;
	unmounted = state->unmounted;
	state->retry_wanted = 0;
	state->remount_wanted = 0;
	state->ask_wanted = 0;
	orphan_ms = state->orphan_ms;
	phase = state->phase;
	failed = state->mount_failed;
	(void)pthread_mutex_unlock(&state->lock);

	/* A mount that was taken away ends the child; so does a parent that went too long ago. */
	due_ms = orphan_ms + CHILD_ORPHAN_MS / RF_TIME_DIV;
	if (unmounted != 0 || (orphan_ms != 0 && now_ms >= due_ms)) {
		(void)pthread_mutex_lock(&state->lock);
		state->end = unmounted != 0 ? CHILD_END_UNMOUNTED : CHILD_END_ORPHAN;
		(void)pthread_mutex_unlock(&state->lock);
		return;
	}

	if (orphan_ms != 0 && due_ms < *wake_ms)
		*wake_ms = due_ms;

	/* A disconnection that is not to break open files is answered with their number. */
	if (asked != 0) {
		busy = 0U;
		if (state->mount != NULL)
			busy = rf_mount_busy(state->mount);
		(void)pthread_mutex_lock(&state->lock);
		if (busy != 0U)
			child_send_result(state, "", "", busy);
		else
			state->end = CHILD_END_DISCONNECT;
		(void)pthread_mutex_unlock(&state->lock);
		if (busy == 0U)
			return;
	}

	/* The user's retry tries the mount at once. */
	if (remount != 0)
		state->mount_again_ms = 0;

	/* The network changed, or the user said so. */
	if (remount != 0 && failed != 0) {
		(void)pthread_mutex_lock(&state->lock);
		state->mount_failed = 0;
		(void)pthread_mutex_unlock(&state->lock);
		if (state->server == NULL)
			child_open_server(state);
		return;
	}

	if (retry != 0 && state->server != NULL)
		rf_server_retry(state->server);

	/* The first connection makes the mount; one an earlier child's open files keep is tried again later. */
	if (state->server != NULL && state->mount == NULL && phase == RF_PHASE_CONNECTED && failed == 0) {
		if (now_ms >= state->mount_again_ms) {
			child_make_mount(state);
			*wake_ms = now_ms;
			return;
		}

		if (state->mount_again_ms < *wake_ms)
			*wake_ms = state->mount_again_ms;
	}

	child_watch_space(state, now_ms, wake_ms);
}

/*
 * Makes ~/Servers/<name> and mounts the server on it.  While an earlier mount
 * there is in use the child stays connecting and tries again; another failure
 * leaves the phase failed until a retry.
 */
static void
child_make_mount(
	struct child_state *state)
{
	struct rf_mount_options options;
	struct rf_mount *mount;
	char lists[PATH_MAX];
	char cache[PATH_MAX];
	const char *word;
	int written;
	int error;

	/* The directory, taking over what an earlier child left. */
	error = rf_mount_place_make(state->home, state->entry.name, 1, state->place, sizeof(state->place));
	if (error == 0) {
		written = snprintf(lists, sizeof(lists), "%s/lists", state->directory);
		if (written < 0 || (size_t)written >= sizeof(lists))
			error = ENAMETOOLONG;
	}

	/* The copies of the files read, beside the lists. */
	if (error == 0) {
		written = snprintf(cache, sizeof(cache), "%s/cache", state->directory);
		if (written < 0 || (size_t)written >= sizeof(cache))
			error = ENAMETOOLONG;
	}

	/* The mount itself. */
	mount = NULL;
	if (error == 0) {
		memset(&options, 0, sizeof(options));
		options.server = state->server;
		options.scheme = state->entry.place.scheme;
		options.host = state->entry.place.host;
		options.directory = state->place;
		options.lists = lists;
		options.cache = cache;
		options.boot = state->boot;
		options.wait_seconds = CHILD_MOUNT_SECONDS;
		options.gone = child_gone;
		options.context = state;
		error = rf_mount_open(&options, &mount);

		/* The earlier mount keeps the directory while its files are open; it is left as it is. */
		if (error == EBUSY) {
			state->mount_again_ms = child_now_ms() + CHILD_MOUNT_AGAIN_MS / RF_TIME_DIV;
			state->place[0] = '\0';
			return;
		}

		if (error != 0)
			(void)rf_mount_place_remove(state->place);
	}

	if (error == 0) {
		state->mount = mount;
		state->mount_again_ms = 0;
		state->next_space_ms = 0;
		return;
	}

	/* Says why, and lets the connection go until a retry. */
	word = "mount";
	if (error == EEXIST)
		word = "occupied";
	if (error == EDQUOT || error == ENOSPC)
		word = "many";
	(void)pthread_mutex_lock(&state->lock);
	state->mount_failed = 1;
	(void)snprintf(state->mount_word, sizeof(state->mount_word), "%s", word);
	child_clean(state->mount_detail, sizeof(state->mount_detail), strerror(error));
	(void)pthread_mutex_unlock(&state->lock);
	state->place[0] = '\0';
	child_stop_server(state);
}

/* Asks the server's space now and then, on a thread of its own. */
static void
child_watch_space(
	struct child_state *state,
	int64_t now_ms,
	int64_t *wake_ms)
{
	struct rf_abilities abilities;
	enum rf_phase phase;
	int done;
	int error;

	/* Takes up a question that was answered. */
	(void)pthread_mutex_lock(&state->lock);
	done = state->space_done;
	state->space_done = 0;
	phase = state->phase;
	(void)pthread_mutex_unlock(&state->lock);
	if (done != 0 && state->space_running != 0) {
		(void)pthread_join(state->space_thread, NULL);
		state->space_running = 0;
	}

	/* Only a mounted server that stands and can tell is asked. */
	if (state->mount == NULL || phase != RF_PHASE_CONNECTED || state->space_running != 0)
		return;
	if (now_ms < state->next_space_ms) {
		if (state->next_space_ms < *wake_ms)
			*wake_ms = state->next_space_ms;
		return;
	}

	state->next_space_ms = now_ms + CHILD_SPACE_MS / RF_TIME_DIV;
	if (state->next_space_ms < *wake_ms)
		*wake_ms = state->next_space_ms;
	error = rf_server_abilities(state->server, &abilities);
	if (error != 0 || (abilities.can & RF_CAN_SPACE) == 0U)
		return;

	/* A thread of its own, as the server may be slow to answer. */
	error = pthread_create(&state->space_thread, NULL, child_space_main, state);
	if (error == 0)
		state->space_running = 1;
}

/* Asks the server's space once. */
static void *
child_space_main(
	void *argument)
{
	struct child_state *state;
	struct rf_turn turn;
	uint64_t total;
	uint64_t left;
	int error;

	state = argument;
	total = 0;
	left = 0;

	/* One call, as long as a look may take. */
	error = rf_server_enter(state->server, &turn, 10000, 0, 0);
	if (error == 0) {
		error = state->backend->space(turn.object, &turn.call, &total, &left);
		rf_server_leave(state->server, &turn, error);
	}

	(void)pthread_mutex_lock(&state->lock);
	if (error == 0) {
		state->total = total;
		state->left = left;
	}
	state->space_done = 1;
	(void)pthread_mutex_unlock(&state->lock);

	child_wake(state);
	return NULL;
}

/* Ends the mount and the connection; a watchdog ends the process if it takes too long. */
static void
child_finish(
	struct child_state *state)
{
	pthread_t watchdog;
	int error;

	/* No question waits from now on. */
	(void)pthread_mutex_lock(&state->lock);
	state->halting = 1;
	(void)pthread_cond_broadcast(&state->answered);
	(void)pthread_mutex_unlock(&state->lock);

	error = pthread_create(&watchdog, NULL, child_watchdog_main, NULL);
	if (error == 0)
		(void)pthread_detach(watchdog);

	/* Closing the mount stops the server too. */
	if (state->mount != NULL) {
		rf_mount_close(state->mount);
		state->mount = NULL;
	}

	child_stop_server(state);

	/* The empty directory goes; one that is used or holds something stays. */
	if (state->place[0] != '\0')
		(void)rf_mount_place_remove(state->place);
	state->place[0] = '\0';
	child_wipe_secrets(state);
}

/* Ends a process that did not end in time. */
static void *
child_watchdog_main(
	void *argument)
{
	(void)argument;

	/* Far longer than any ending takes. */
	(void)sleep(CHILD_WATCHDOG_SECONDS);
	_exit(76);
}

/* Tries one connection and tells what came of it.  The value is the exit status. */
static int
child_test(
	struct child_state *state)
{
	pthread_t watchdog;
	const char *word;
	int done;
	int end;
	int error;

	/* A protocol this program does not have cannot be tried. */
	if (state->backend == NULL) {
		(void)pthread_mutex_lock(&state->lock);
		child_send_result(state, "lost", "the protocol is not supported", 0U);
		(void)pthread_mutex_unlock(&state->lock);
		child_flush(state);
		return 0;
	}

	/* The connection is made on a thread, so that its questions can be answered. */
	atomic_init(&state->given_up, 0);
	error = pthread_create(&state->test_thread, NULL, child_test_main, state);
	if (error != 0)
		return 1;

	/* Serves the wire until it is over or told to end. */
	for (;;) {
		(void)pthread_mutex_lock(&state->lock);
		done = state->test_done;
		if (state->orphan_ms != 0)
			state->end = CHILD_END_ORPHAN;
		end = state->end;
		if (end != CHILD_GOES_ON) {
			/* The call and its question are given up. */
			state->halting = 1;
			atomic_store(&state->given_up, 1);
			(void)pthread_cond_broadcast(&state->answered);
		}
		(void)pthread_mutex_unlock(&state->lock);
		if (done != 0 || end != CHILD_GOES_ON)
			break;
		child_wait(state, CHILD_SLEEP_MS);
	}

	/* A call that does not come back in time ends the process. */
	if (done == 0) {
		error = pthread_create(&watchdog, NULL, child_watchdog_main, NULL);
		if (error == 0)
			(void)pthread_detach(watchdog);
	}

	(void)pthread_join(state->test_thread, NULL);

	/* The word of what happened; a disconnection says the user gave it up. */
	(void)pthread_mutex_lock(&state->lock);
	word = "canceled";
	if (done != 0) {
		word = child_word(state->test_error, state->test_detail, &state->entry.place);
		if (state->test_error == EAGAIN)
			word = "canceled";
	}

	if (end == CHILD_GOES_ON || end == CHILD_END_DISCONNECT)
		child_send_result(state, word, done != 0 ? state->test_detail : "", 0U);
	(void)pthread_mutex_unlock(&state->lock);
	child_flush(state);
	child_wipe_secrets(state);

	/* Succeeded: the result is told. */
	return 0;
}

/* Signs in, looks at the top or lists the shared folders, and leaves. */
static void *
child_test_main(
	void *argument)
{
	struct child_state *state;
	struct rf_asker asker;
	struct rf_abilities abilities;
	struct rf_call call;
	struct rf_info info;
	void *server;
	int listing;
	int error;

	state = argument;
	asker.ask = child_ask;
	asker.context = state;
	server = NULL;
	rf_call_begin(&call, &state->given_up, CHILD_TEST_MS / RF_TIME_DIV, 0);

	/*
	 * Without a place to go to, a server that can list its shared folders
	 * tells them; else the top must be a folder that can be looked at.
	 */
	error = state->backend->open(&state->target, &asker, &call, &server);
	if (error == 0) {
		memset(&abilities, 0, sizeof(abilities));
		state->backend->abilities(server, &abilities);
		listing = state->target.place[0] == '\0' && (abilities.can & RF_CAN_BROWSE) != 0U && state->backend->browse != NULL;
		if (listing != 0) {
			error = child_list_shares(state, server, &call);
		} else {
			memset(&info, 0, sizeof(info));
			error = state->backend->look(server, &call, "", 1, &info);
			if (error == 0 && info.kind != RF_KIND_FOLDER)
				error = ENOTDIR;
		}

		state->backend->close(server);
	}

	(void)pthread_mutex_lock(&state->lock);
	state->test_error = error;
	child_clean(state->test_detail, sizeof(state->test_detail), call.detail);
	state->test_done = 1;
	(void)pthread_mutex_unlock(&state->lock);

	child_wake(state);
	return NULL;
}

/* Collects the server's shared folders into state.  0 or an errno. */
static int
child_list_shares(
	struct child_state *state,
	void *server,
	struct rf_call *call)
{
	int error;

	state->shares = calloc(CHILD_SHARES_MOST, sizeof(state->shares[0]));
	if (state->shares == NULL)
		return ENOMEM;
	error = state->backend->browse(server, call, child_share, state);
	if (error != 0)
		return error;

	/* Succeeded: the list is told, also when it is empty. */
	state->shares_told = 1;
	return 0;
}

/* Keeps one shared folder of the server's list; one that cannot be named is left out. */
static int
child_share(
	void *context,
	const char *name,
	const char *note)
{
	struct child_state *state;
	struct child_share *share;
	char clean[sizeof(share->note)];
	size_t cost;
	int named;

	state = context;
	named = child_share_named(name);
	if (named == 0)
		return 0;
	child_clean(clean, sizeof(clean), note);

	/* Once one does not fit, the list stops there. */
	cost = child_written(name) + child_written(clean);
	if (state->shares_more != 0 || state->share_count >= CHILD_SHARES_MOST || state->share_bytes + cost > CHILD_SHARES_BYTES) {
		state->shares_more = 1;
		return 0;
	}

	share = &state->shares[state->share_count];
	(void)snprintf(share->name, sizeof(share->name), "%s", name);
	(void)snprintf(share->note, sizeof(share->note), "%s", clean);
	state->share_count++;
	state->share_bytes += cost;

	/* The list goes on. */
	return 0;
}

/* Tells whether a shared folder's name can be shown and used: UTF-8 with no control character and no "/". */
static int
child_share_named(
	const char *name)
{
	const unsigned char *at;
	size_t length;

	length = strlen(name);
	if (length == 0U || length >= sizeof(((struct child_share *)NULL)->name))
		return 0;
	at = (const unsigned char *)name;
	while (at[0] != '\0') {
		length = child_sequence(at);
		if (length == 0U)
			return 0;
		if (length == 1U && (at[0] < 0x20U || at[0] == 0x7fU || at[0] == '/'))
			return 0;

		/* The controls above ASCII, U+0080 to U+009F. */
		if (length == 2U && at[0] == 0xc2U && at[1] < 0xa0U)
			return 0;
		at += length;
	}

	return 1;
}

/* The bytes text takes in a message, where a quote and a backslash take two. */
static size_t
child_written(
	const char *text)
{
	size_t written;

	written = 0U;
	for (; *text != '\0'; text++) {
		written++;
		if (*text == '"' || *text == '\\')
			written++;
	}

	return written;
}

/* Adds the shared folders a test listed to its result.  0 or an errno. */
static int
child_add_shares(
	const struct child_state *state,
	struct mj_value *body)
{
	struct mj_value *array;
	struct mj_value *item;
	size_t index;
	int error;

	array = mj_new(MJ_ARRAY);
	if (array == NULL)
		return ENOMEM;
	error = mj_attach(body, "shares", array);
	if (error != 0) {
		mj_free(array);
		return ENOMEM;
	}

	for (index = 0; index < state->share_count; index++) {
		item = mj_new(MJ_OBJECT);
		if (item == NULL)
			return ENOMEM;
		mj_append(array, item);
		error = ol_json_set_text(item, "name", state->shares[index].name);
		if (error == 0)
			error = ol_json_set_text(item, "note", state->shares[index].note);
		if (error != 0)
			return error;
	}

	if (state->shares_more != 0)
		return ol_json_set_boolean(body, "more", 1);

	/* Succeeded. */
	return 0;
}

/* Clears away what a removed registration left.  The value is the exit status: 1 when something is left. */
static int
child_forget(
	struct child_state *state)
{
	int folder_error;
	int secret_error;

	/* The directory of the registration, and its saved password. */
	folder_error = 0;
	secret_error = 0;
	if (state->forget_folder != 0)
		folder_error = child_remove_folder(state);
	if (state->forget_secret != 0)
		secret_error = child_forget_password(state);
	if (folder_error != 0 || secret_error != 0)
		return 1;

	/* Succeeded: nothing is left. */
	return 0;
}

/* Removes ~/.local/share/keiland/remote/<id>/ and all in it, following no link.  0 or an errno. */
static int
child_remove_folder(
	struct child_state *state)
{
	char path[PATH_MAX];
	struct stat status;
	int above;
	int written;
	int result;
	int error;

	/* The parent's directory, which holds every registration's. */
	written = snprintf(path, sizeof(path), "%s/.local/share/keiland/remote", state->home);
	if (written < 0 || (size_t)written >= sizeof(path))
		return ENAMETOOLONG;
	above = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (above < 0)
		return errno == ENOENT ? 0 : errno;

	/* Only what is on the same file system as it goes. */
	result = fstat(above, &status);
	if (result != 0)
		error = errno;
	else
		error = child_remove_at(above, state->entry.id, status.st_dev, 0U);
	(void)close(above);

	/* What stopped it, or 0. */
	return error;
}

/* Removes name in the directory above, and all below it; a link goes itself.  0 or an errno. */
static int
child_remove_at(
	int above,
	const char *name,
	dev_t device,
	unsigned depth)
{
	struct stat status;
	struct dirent *found;
	DIR *folder;
	int descriptor;
	int result;
	int dot;
	int dots;
	int error;

	/* What is there, never followed. */
	result = fstatat(above, name, &status, AT_SYMLINK_NOFOLLOW);
	if (result != 0)
		return errno == ENOENT ? 0 : errno;
	if (!S_ISDIR(status.st_mode)) {
		result = unlinkat(above, name, 0);
		return result != 0 ? errno : 0;
	}

	/* A mount in it, or a tree deeper than any this program makes, is left alone. */
	if (status.st_dev != device)
		return EXDEV;
	if (depth >= CHILD_REMOVE_DEPTH)
		return ELOOP;

	/* Empties the directory. */
	descriptor = openat(above, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (descriptor < 0)
		return errno;
	folder = fdopendir(descriptor);
	if (folder == NULL) {
		error = errno;
		(void)close(descriptor);
		return error;
	}

	for (;;) {
		found = readdir(folder);
		if (found == NULL)
			break;
		dot = strcmp(found->d_name, ".");
		dots = strcmp(found->d_name, "..");
		if (dot == 0 || dots == 0)
			continue;
		(void)child_remove_at(dirfd(folder), found->d_name, device, depth + 1U);
	}

	(void)closedir(folder);

	/* Then the directory itself. */
	result = unlinkat(above, name, AT_REMOVEDIR);
	return result != 0 ? errno : 0;
}

/* Erases the saved password of the registration.  0, also without one or without a store, or an errno. */
static int
child_forget_password(
	struct child_state *state)
{
	char label[KL_SECRET_LABEL_MAX];
	char subject[512];
	struct passwd *account;
	const char *user;
	int error;

	/* Without a user in the registration, the sign-in used the local account. */
	user = "";
	account = getpwuid(getuid());
	if (account != NULL)
		user = account->pw_name;
	(void)snprintf(subject, sizeof(subject), "%s@%s", user, state->entry.place.host);

	/* A label that cannot be made was never saved under. */
	error = rf_registration_label(&state->entry, RF_ASK_PASSWORD, subject, label, sizeof(label));
	if (error != 0)
		return 0;
	error = kl_secret_erase(label);
	if (error == ENOENT || error == ENOTSUP)
		return 0;

	/* What the store answered. */
	return error;
}

/* Waits for the wire, a signal or a wake-up, at most timeout_ms, and takes what came. */
static void
child_wait(
	struct child_state *state,
	int64_t timeout_ms)
{
	struct pollfd polled[2];
	unsigned op;
	char *json;
	size_t length;
	int taken;
	int ready;
	int error;

	/* The wire, when the parent is there, and the pipe. */
	(void)pthread_mutex_lock(&state->lock);
	polled[0].fd = -1;
	polled[0].events = 0;
	polled[0].revents = 0;
	if (state->wire != NULL) {
		polled[0].fd = rf_wire_descriptor(state->wire);
		polled[0].events = rf_wire_wants(state->wire);
	}
	(void)pthread_mutex_unlock(&state->lock);

	polled[1].fd = state->wake[0];
	polled[1].events = POLLIN;
	polled[1].revents = 0;
	ready = poll(polled, 2U, (int)timeout_ms);
	if (ready < 0) {
		polled[0].revents = 0;
		polled[1].revents = 0;
	}

	child_read_signals(state);

	/* Writes what waits and takes what arrived. */
	(void)pthread_mutex_lock(&state->lock);
	if (state->wire != NULL) {
		error = rf_wire_step(state->wire, polled[0].revents);
		for (;;) {
			json = NULL;
			taken = rf_wire_take(state->wire, &op, &json, &length);
			if (taken == 0)
				break;
			child_message(state, op, json, length);
			explicit_bzero(json, length);
			free(json);
		}

		if (error != 0)
			child_lose_parent(state);
	}
	(void)pthread_mutex_unlock(&state->lock);
}

/* Empties the pipe; a signal's byte ends the child. */
static void
child_read_signals(
	struct child_state *state)
{
	char bytes[64];
	ssize_t count;
	ssize_t index;

	/* Every byte that waits. */
	for (;;) {
		count = read(state->wake[0], bytes, sizeof(bytes));
		if (count <= 0)
			break;
		for (index = 0; index < count; index++) {
			if (bytes[index] != 't')
				continue;
			(void)pthread_mutex_lock(&state->lock);
			if (state->end == CHILD_GOES_ON)
				state->end = CHILD_END_SIGNAL;
			(void)pthread_mutex_unlock(&state->lock);
		}
	}
}

/* Does what one message of the parent says; the lock is held. */
static void
child_message(
	struct child_state *state,
	unsigned op,
	const char *json,
	size_t length)
{
	struct mj_value *body;
	const char *how;
	int different;
	int on;
	int error;

	/* A message that is not JSON says nothing. */
	body = NULL;
	error = ol_json_parse(json, length, &body);
	if (error != 0)
		return;

	switch (op) {
	case RF_WIRE_ANSWER:
		child_take_answer(state, body);
		break;
	case RF_WIRE_DISCONNECT:
		how = ol_json_text(body, "how");
		different = how != NULL ? strcmp(how, "ask") : 1;
		if (different == 0 && state->use == CHILD_USE_SERVE)
			state->ask_wanted = 1;
		else if (state->end == CHILD_GOES_ON)
			state->end = CHILD_END_DISCONNECT;
		break;
	case RF_WIRE_RETRY:
		state->retry_wanted = 1;
		state->remount_wanted = 1;
		break;
	case RF_WIRE_NETWORK:
		state->retry_wanted = 1;
		break;
	case RF_WIRE_ANSWERS:
		on = 0;
		(void)ol_json_boolean(body, "on", &on);

		/* Somebody who answers now is asked again. */
		if (on != 0 && state->answers == 0 && state->phase == RF_PHASE_QUESTION)
			state->retry_wanted = 1;
		state->answers = on;
		(void)pthread_cond_broadcast(&state->answered);
		break;
	default:
		break;
	}

	mj_free(body);
}

/* Takes the answer of the question that waits; the lock is held. */
static void
child_take_answer(
	struct child_state *state,
	struct mj_value *body)
{
	const char *action;
	const char *user;
	const char *secret;
	int64_t number;
	size_t length;
	int different;
	int yes;
	int remember;
	int error;

	/* Only the question that waits now. */
	number = 0;
	error = ol_json_integer(body, "number", &number);
	action = ol_json_text(body, "action");
	secret = ol_json_text(body, "secret");
	if (error != 0 || action == NULL || state->waiting_number == 0U || number != (int64_t)state->waiting_number) {
		if (secret != NULL)
			explicit_bzero((char *)secret, strlen(secret));
		return;
	}

	explicit_bzero(&state->reply, sizeof(state->reply));
	state->replied = CHILD_CANCELLED;
	different = strcmp(action, "answer");
	if (different == 0) {
		yes = 0;
		remember = 0;
		(void)ol_json_boolean(body, "yes", &yes);
		(void)ol_json_boolean(body, "remember", &remember);
		state->reply.yes = yes;
		state->reply_remember = remember;
		state->replied = CHILD_ANSWERED;
		user = ol_json_text(body, "user");
		if (user != NULL)
			(void)snprintf(state->reply.user, sizeof(state->reply.user), "%s", user);

		/* A secret too long to be a password is not cut short and tried. */
		if (secret != NULL) {
			length = strlen(secret);
			if (length >= sizeof(state->reply.secret))
				state->replied = CHILD_CANCELLED;
			else
				memcpy(state->reply.secret, secret, length + 1U);
		}
	}

	/* The message's own copy of the secret goes. */
	if (secret != NULL)
		explicit_bzero((char *)secret, strlen(secret));
	(void)pthread_cond_broadcast(&state->answered);
}

/* The parent went: nobody answers, and a new parent has a time to take over; the lock is held. */
static void
child_lose_parent(
	struct child_state *state)
{
	rf_wire_close(state->wire);
	state->wire = NULL;
	state->answers = 0;
	state->orphan_ms = child_now_ms();
	(void)pthread_cond_broadcast(&state->answered);
}

/* Queues one message for the parent; the lock is held.  body is freed. */
static int
child_send(
	struct child_state *state,
	unsigned op,
	struct mj_value *body)
{
	int error;

	/* Without a parent there is nobody to tell. */
	error = ENOTCONN;
	if (state->wire != NULL)
		error = rf_wire_send(state->wire, op, body, 0);
	mj_free(body);
	return error;
}

/* Tells the parent what a disconnection or a test came to; the lock is held. */
static void
child_send_result(
	struct child_state *state,
	const char *word,
	const char *detail,
	unsigned busy)
{
	struct mj_value *body;
	char clean[256];
	int error;

	body = mj_new(MJ_OBJECT);
	if (body == NULL)
		return;
	child_clean(clean, sizeof(clean), detail);
	error = ol_json_set_text(body, "error", word);
	if (error == 0)
		error = ol_json_set_text(body, "detail", clean);
	if (error == 0)
		error = ol_json_set_integer(body, "busy", (int64_t)busy);
	if (error == 0)
		error = ol_json_set_integer(body, "pending", 0);

	/* A test that listed the shared folders tells them. */
	if (error == 0 && state->use == CHILD_USE_TEST && state->shares_told != 0 && word[0] == '\0')
		error = child_add_shares(state, body);
	if (error != 0) {
		mj_free(body);
		return;
	}

	(void)child_send(state, RF_WIRE_RESULT, body);
}

/* Tells the parent that a question is over without its answer; the lock is held. */
static void
child_send_gone(
	struct child_state *state,
	uint32_t number)
{
	struct mj_value *body;
	int error;

	body = mj_new(MJ_OBJECT);
	if (body == NULL)
		return;
	error = ol_json_set_integer(body, "number", (int64_t)number);
	if (error != 0) {
		mj_free(body);
		return;
	}

	(void)child_send(state, RF_WIRE_QUESTION_GONE, body);
}

/* Writes what is queued for the parent, for a short while. */
static void
child_flush(
	struct child_state *state)
{
	struct pollfd polled;
	int64_t deadline_ms;
	int error;
	short wants;

	deadline_ms = child_now_ms() + CHILD_FLUSH_MS;
	(void)pthread_mutex_lock(&state->lock);
	while (state->wire != NULL) {
		error = rf_wire_step(state->wire, POLLOUT);
		if (error != 0)
			break;
		wants = rf_wire_wants(state->wire);
		if ((wants & POLLOUT) == 0 || child_now_ms() >= deadline_ms)
			break;
		polled.fd = rf_wire_descriptor(state->wire);
		polled.events = POLLOUT;
		polled.revents = 0;
		(void)poll(&polled, 1U, 100);
	}
	(void)pthread_mutex_unlock(&state->lock);
}

/* Queues STATE when the connection is not as the parent was last told; the lock is held. */
static void
child_tell(
	struct child_state *state)
{
	struct child_told now;
	struct mj_value *body;
	const char *phase;
	const char *word;
	int same;
	int error;

	/* Only a serving child tells its connection. */
	if (state->use != CHILD_USE_SERVE)
		return;

	/* The phase: a failed mount, a waiting question, else the server's, which is not connected before the mount. */
	memset(&now, 0, sizeof(now));
	phase = "connecting";
	word = "";
	if (state->mount_failed != 0) {
		phase = "failed";
		word = state->mount_word;
		(void)snprintf(now.detail, sizeof(now.detail), "%s", state->mount_detail);
	} else if (state->waiting_number != 0U) {
		phase = "question";
	} else {
		if (state->phase == RF_PHASE_CONNECTED && state->place[0] != '\0')
			phase = "connected";
		if (state->phase == RF_PHASE_OFFLINE)
			phase = "offline";
		if (state->phase == RF_PHASE_QUESTION)
			phase = "question";
		if (state->phase == RF_PHASE_FAILED)
			phase = "failed";
		if (state->phase != RF_PHASE_CONNECTED) {
			word = child_word(state->phase_error, state->phase_detail, &state->entry.place);
			(void)snprintf(now.detail, sizeof(now.detail), "%s", state->phase_detail);
		}
	}

	(void)snprintf(now.phase, sizeof(now.phase), "%s", phase);
	(void)snprintf(now.error, sizeof(now.error), "%s", word);
	now.mounted = state->place[0] != '\0' && state->mount != NULL;
	now.total = state->total;
	now.left = state->left;

	/* Only a change is told. */
	same = memcmp(&now, &state->told, sizeof(now));
	if (same == 0 || state->wire == NULL)
		return;

	body = mj_new(MJ_OBJECT);
	if (body == NULL)
		return;
	error = ol_json_set_text(body, "phase", now.phase);
	if (error == 0)
		error = ol_json_set_text(body, "error", now.error);
	if (error == 0)
		error = ol_json_set_text(body, "detail", now.detail);
	if (error == 0)
		error = ol_json_set_text(body, "path", now.mounted != 0 ? state->place : "");
	if (error == 0)
		error = ol_json_set_boolean(body, "mounted", now.mounted);
	if (error == 0)
		error = ol_json_set_integer(body, "total", (int64_t)now.total);
	if (error == 0)
		error = ol_json_set_integer(body, "left", (int64_t)now.left);
	if (error == 0)
		error = ol_json_set_integer(body, "pending", 0);
	if (error == 0)
		error = ol_json_set_integer(body, "blocked", 0);
	if (error != 0) {
		mj_free(body);
		return;
	}

	error = child_send(state, RF_WIRE_STATE, body);
	if (error == 0)
		memcpy(&state->told, &now, sizeof(now));
}

/* Asks the user for the server, on the thread that connects. */
static int
child_ask(
	void *context,
	const struct rf_question *question,
	struct rf_answer *answer)
{
	struct child_state *state;
	struct timespec deadline;
	char label[KL_SECRET_LABEL_MAX];
	uint32_t number;
	size_t size;
	int labelled;
	int stored;
	int waits;
	int result;
	int error;

	state = context;

	/* What the answer is kept under, when it is a secret. */
	labelled = 0;
	error = rf_registration_label(&state->entry, question->kind, question->subject, label, sizeof(label));
	if (error == 0)
		labelled = 1;

	/* The secret the user let be kept is used first, once for each try. */
	(void)pthread_mutex_lock(&state->lock);
	if (state->halting != 0) {
		(void)pthread_mutex_unlock(&state->lock);
		return ECANCELED;
	}
	(void)pthread_mutex_unlock(&state->lock);
	if (labelled != 0 && question->again == 0) {
		size = sizeof(answer->secret) - 1U;
		stored = kl_secret_load(label, answer->secret, &size);
		if (stored == 0) {
			answer->secret[size] = '\0';
			answer->yes = 1;
			answer->user[0] = '\0';
			return 0;
		}

		explicit_bzero(answer->secret, sizeof(answer->secret));
	}

	/* Tells the parent; without somebody to answer, the try ends here. */
	(void)pthread_mutex_lock(&state->lock);
	state->next_number++;
	number = state->next_number;
	waits = state->answers != 0 && state->wire != NULL && state->halting == 0;
	error = child_send_question(state, question, number, waits);
	if (error != 0 || waits == 0) {
		result = state->halting != 0 ? ECANCELED : EAGAIN;
		(void)pthread_mutex_unlock(&state->lock);
		child_wake(state);
		return result;
	}

	/* Waits for the answer. */
	state->waiting_number = number;
	state->replied = CHILD_NOT_ANSWERED;
	child_wake(state);
	(void)child_deadline(&deadline, CHILD_ASK_MS / RF_TIME_DIV);
	while (state->replied == CHILD_NOT_ANSWERED && state->halting == 0 && state->answers != 0) {
		error = pthread_cond_timedwait(&state->answered, &state->lock, &deadline);
		if (error == ETIMEDOUT)
			break;
	}

	/* What came of it. */
	state->waiting_number = 0U;
	if (state->halting != 0) {
		child_send_gone(state, number);
		result = ECANCELED;
	} else if (state->replied == CHILD_ANSWERED) {
		*answer = state->reply;
		if (labelled != 0 && answer->secret[0] != '\0')
			child_hold_secret(state, label, answer->secret, state->reply_remember);
		result = 0;
	} else if (state->replied == CHILD_CANCELLED) {
		result = ECANCELED;
	} else {
		child_send_gone(state, number);
		result = EAGAIN;
	}

	state->replied = CHILD_NOT_ANSWERED;
	explicit_bzero(&state->reply, sizeof(state->reply));
	(void)pthread_mutex_unlock(&state->lock);
	child_wake(state);
	return result;
}

/* Queues QUESTION; the lock is held. */
static int
child_send_question(
	struct child_state *state,
	const struct rf_question *question,
	uint32_t number,
	int waits)
{
	static const char *const kinds[] = { "password", "passphrase", "new-key", "certificate" };
	struct mj_value *body;
	char subject[512];
	char detail[256];
	const char *kind;
	int error;

	kind = "password";
	if ((size_t)question->kind < sizeof(kinds) / sizeof(kinds[0]))
		kind = kinds[question->kind];
	child_clean(subject, sizeof(subject), question->subject);
	child_clean(detail, sizeof(detail), question->detail);

	body = mj_new(MJ_OBJECT);
	if (body == NULL)
		return ENOMEM;
	error = ol_json_set_integer(body, "number", (int64_t)number);
	if (error == 0)
		error = ol_json_set_text(body, "kind", kind);
	if (error == 0)
		error = ol_json_set_text(body, "subject", subject);
	if (error == 0)
		error = ol_json_set_text(body, "detail", detail);
	if (error == 0)
		error = ol_json_set_boolean(body, "again", question->again);
	if (error == 0)
		error = ol_json_set_boolean(body, "echo", question->echo);
	if (error == 0)
		error = ol_json_set_boolean(body, "remember", state->entry.remember);
	if (error == 0)
		error = ol_json_set_boolean(body, "answered", waits);
	if (error != 0) {
		mj_free(body);
		return error;
	}

	return child_send(state, RF_WIRE_QUESTION, body);
}

/* Keeps a secret until the connection stands; the lock is held. */
static void
child_hold_secret(
	struct child_state *state,
	const char *label,
	const char *secret,
	int remember)
{
	struct child_secret *slot;
	struct child_secret *free_slot;
	size_t index;
	int same;

	/* The same label takes its place again; else a free one. */
	slot = NULL;
	free_slot = &state->secrets[0];
	for (index = 0; index < CHILD_SECRETS; index++) {
		if (state->secrets[index].used == 0) {
			free_slot = &state->secrets[index];
			continue;
		}

		same = strcmp(state->secrets[index].label, label);
		if (same == 0)
			slot = &state->secrets[index];
	}

	if (slot == NULL)
		slot = free_slot;
	(void)snprintf(slot->label, sizeof(slot->label), "%s", label);
	(void)snprintf(slot->secret, sizeof(slot->secret), "%s", secret);
	slot->remember = remember;
	slot->used = 1;
}

/* Saves the secrets the user let be kept, now that the connection stands. */
static void
child_keep_secrets(
	struct child_state *state)
{
	struct child_secret held;
	size_t index;

	/* One at a time; the store may wait, so not under the lock. */
	for (index = 0; index < CHILD_SECRETS; index++) {
		(void)pthread_mutex_lock(&state->lock);
		held = state->secrets[index];
		explicit_bzero(&state->secrets[index], sizeof(state->secrets[index]));
		(void)pthread_mutex_unlock(&state->lock);

		/* A store that cannot keep it leaves the user to be asked again. */
		if (held.used != 0 && held.remember != 0)
			(void)kl_secret_save(held.label, held.secret, strlen(held.secret));
		explicit_bzero(&held, sizeof(held));
	}
}

/* Wipes the secrets that are held. */
static void
child_wipe_secrets(
	struct child_state *state)
{
	explicit_bzero(state->secrets, sizeof(state->secrets));
}

/* The server's phase changed, on its thread. */
static void
child_changed(
	void *context,
	enum rf_phase phase,
	int error,
	const char *detail)
{
	struct child_state *state;

	state = context;
	(void)pthread_mutex_lock(&state->lock);
	state->phase = phase;
	state->phase_error = error;
	child_clean(state->phase_detail, sizeof(state->phase_detail), detail);
	if (phase == RF_PHASE_FAILED)
		child_wipe_secrets(state);
	(void)pthread_mutex_unlock(&state->lock);

	/* A connection that stands keeps what it was made with. */
	if (phase == RF_PHASE_CONNECTED)
		child_keep_secrets(state);
	child_wake(state);
}

/* The mount was taken away, on the mount's thread. */
static void
child_gone(
	void *context)
{
	struct child_state *state;

	state = context;
	(void)pthread_mutex_lock(&state->lock);
	state->unmounted = 1;
	(void)pthread_mutex_unlock(&state->lock);
	child_wake(state);
}

/* The word of an error of the connection to a place. */
static const char *
child_word(
	int error,
	const char *detail,
	const struct rf_place *place)
{
	static const struct {
		const char *start;
		const char *word;
	} refusals[] = {
		{ "password: ", "password" },
		{ "method: ", "method" },
		{ "key-changed: ", "key-changed" },
		{ "key-revoked: ", "key-changed" },
		{ "guest: ", "guest" }
	};
	const char *missing;
	size_t index;
	size_t length;
	int same;

	switch (error) {
	case 0:
	case EAGAIN:
		return "";
	case EADDRNOTAVAIL:
		return "name";
	case ECONNREFUSED:
		return "refused";
	case EHOSTUNREACH:
	case ENETUNREACH:
	case ENETDOWN:
		return "route";
	case ETIMEDOUT:
		return "slow";
	case ECANCELED:
		return "canceled";
	case EPROTONOSUPPORT:
		return "version";
	case EOPNOTSUPP:
		return "no-files";
	case ENOENT:
	case ENOTDIR:
		missing = child_word_missing(detail, place);
		return missing;
	case EACCES:
		return "access";
	case EPERM:
		/* A refusal says at its start which it is. */
		for (index = 0; index < sizeof(refusals) / sizeof(refusals[0]); index++) {
			length = strlen(refusals[index].start);
			same = strncmp(detail, refusals[index].start, length);
			if (same == 0)
				return refusals[index].word;
		}

		return "lost";
	default:
		return "lost";
	}
}

/* The word of a place that is not there: "share" when the shared folder itself is missing, "folder" when only the folder in it is. */
static const char *
child_word_missing(
	const char *detail,
	const struct rf_place *place)
{
	int same;

	/* Without a share only a folder can be missing, and without a folder in it only the share. */
	if (place->place[0] == '\0')
		return "folder";
	if (place->folder[0] == '\0')
		return "share";

	/* With both, the server's own words tell a share it does not have, or one that holds no files. */
	same = strcmp(detail, CHILD_NO_SHARE);
	if (same == 0)
		return "share";
	same = strncmp(detail, CHILD_SHARE_WORDS, sizeof(CHILD_SHARE_WORDS) - 1U);
	if (same == 0)
		return "share";

	/* The share was found. */
	return "folder";
}

/* Copies a server's words for the parent: UTF-8 only, no control characters, cut between characters. */
static void
child_clean(
	char *out,
	size_t size,
	const char *in)
{
	const unsigned char *at;
	size_t used;
	size_t length;

	used = 0U;
	at = (const unsigned char *)(in != NULL ? in : "");
	while (at[0] != '\0') {
		length = child_sequence(at);
		if (length == 0U) {
			if (used + 1U >= size)
				break;
			out[used++] = '?';
			at++;
			continue;
		}

		if (used + length >= size)
			break;
		if (length == 1U && (at[0] < 0x20U || at[0] == 0x7fU)) {
			out[used++] = ' ';
		} else {
			memcpy(out + used, at, length);
			used += length;
		}

		at += length;
	}

	out[used] = '\0';
}

/* The bytes of the UTF-8 character at text, 0 when there is none. */
static size_t
child_sequence(
	const unsigned char *text)
{
	uint32_t value;
	uint32_t least;
	size_t length;
	size_t index;

	if (text[0] < 0x80U)
		return 1U;
	if ((text[0] & 0xe0U) == 0xc0U) {
		length = 2U;
		value = text[0] & 0x1fU;
		least = 0x80U;
	} else if ((text[0] & 0xf0U) == 0xe0U) {
		length = 3U;
		value = text[0] & 0x0fU;
		least = 0x800U;
	} else if ((text[0] & 0xf8U) == 0xf0U) {
		length = 4U;
		value = text[0] & 0x07U;
		least = 0x10000U;
	} else {
		return 0U;
	}

	/* The bytes that follow; a NUL ends the loop with nothing. */
	for (index = 1U; index < length; index++) {
		if ((text[index] & 0xc0U) != 0x80U)
			return 0U;
		value = (value << 6) | (text[index] & 0x3fU);
	}

	/* Too long a form, a surrogate or past the last character. */
	if (value < least || value > 0x10ffffU || (value >= 0xd800U && value <= 0xdfffU))
		return 0U;

	return length;
}

/* Wakes the main thread. */
static void
child_wake(
	struct child_state *state)
{
	ssize_t written;

	/* A full pipe wakes it already. */
	written = write(state->wake[1], "w", 1U);
	(void)written;
}

/* Writes into the pipe that the child is to end. */
static void
child_on_signal(
	int number)
{
	ssize_t written;
	int saved;

	(void)number;
	saved = errno;
	if (child_signal_fd >= 0) {
		written = write((int)child_signal_fd, "t", 1U);
		(void)written;
	}

	errno = saved;
}

/* Gives the time after_ms from now on the clock that never jumps. */
static int
child_deadline(
	struct timespec *deadline,
	int64_t after_ms)
{
	int status;

	status = clock_gettime(CLOCK_MONOTONIC, deadline);
	if (status != 0)
		return errno;
	deadline->tv_sec += (time_t)(after_ms / 1000);
	deadline->tv_nsec += (long)(after_ms % 1000) * 1000000L;
	if (deadline->tv_nsec >= 1000000000L) {
		deadline->tv_sec++;
		deadline->tv_nsec -= 1000000000L;
	}

	return 0;
}

/* Gives CLOCK_MONOTONIC in milliseconds. */
static int64_t
child_now_ms(
	void)
{
	struct timespec now;

	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}
