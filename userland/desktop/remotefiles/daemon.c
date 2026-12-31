/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The parent of Remote Files (daemon.h).  One per user, held by a lock in
 * ~/.local/share/keiland/remote/.  It connects the registrations that connect
 * at login, keeps their children, and listens on the control socket.  It never
 * talks to a server or mounts anything itself.  It stays while a registration
 * is there, and ends 30 seconds after there is none, nobody is connected to it
 * and no child runs.  Its notifications are in the language the screen shows,
 * and a click on one opens Remote Files' window.
 */

#include "userland/desktop/remotefiles/daemon.h"

#include "userland/desktop/libonline/control.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/remotefiles/children.h"
#include "userland/desktop/remotefiles/requests.h"
#include "userland/desktop/remotefiles/servers.h"
#include "userland/desktop/remotefiles/wire.h"

#include <keiland/keiland_settings.h>
#include <keiland/keiland_system.h>
#include <keiland/keiland_tr.h>
#include <wayland-client.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* Test builds shrink the waits by dividing them. */
#ifndef RF_TIME_DIV
#define RF_TIME_DIV		1LL
#endif

/* The catalogs of the notifications, and the program a click on one opens. */
#define DAEMON_CATALOG		"remotefiles"
#define DAEMON_WINDOW		"/usr/bin/remotefiles"

/* How long with nothing to do before the parent ends, and how long it still answers. */
#define DAEMON_IDLE_MS		30000LL
#define DAEMON_GRACE_MS		2000LL

/* How long the children get to end when the parent is told to. */
#define DAEMON_END_MS		9000LL

/* How often the grace looks for a held marker that came back. */
#define DAEMON_GRACE_LOOK_MS	100LL

/* The longest sleep, so that a clock that jumped is seen. */
#define DAEMON_SLEEP_MS		60000LL

/* How much further the wall clock runs than the steady one after the machine slept. */
#define DAEMON_JUMP_MS		5000LL

/* The descriptors of one poll: the signals, the display, the control socket with its clients and every child. */
#define DAEMON_FDS_MOST		(2U + 1U + OL_CONTROL_CLIENTS_MAX + 80U)

/* Why the parent ends. */
#define DAEMON_RUNNING		0
#define DAEMON_ENDING		1

/*
 * The one parent of this process.  It lives from rf_daemon_main's start to its
 * return, on one thread.
 */
struct daemon_state {
	struct ol_control_server *control;
	struct rf_children *children;
	struct rf_requests *requests;
	struct rf_servers servers;
	struct wl_display *display;	/* NULL: no notifications and no news of the network */
	struct kl_system *system;
	char directory[PATH_MAX];	/* ~/.local/share/keiland/remote */
	char held[PATH_MAX];		/* the marker that has the compositor keep the parent */
	char config[PATH_MAX];		/* the file of the list */
	int lock;			/* held while the parent runs */
	int connected;			/* the network, as last told */
	int ending;			/* DAEMON_* */
	int64_t end_deadline_ms;
	int64_t idle_since_ms;		/* 0: there is something to do */
	int64_t grace_until_ms;		/* 0: no ending is under way */
	int64_t wall_ms;		/* both clocks as last looked at */
	int64_t mono_ms;
};

/* The write end of the pipe the signal handler writes into, -1 before it is made. */
static volatile sig_atomic_t daemon_signal_fd = -1;

static int daemon_start(struct daemon_state *state, const char *program, int signal_pipe[2]);
static int daemon_take_lock(struct daemon_state *state);
static int daemon_pipe(int descriptors[2]);
static void daemon_on_signal(int number);
static int daemon_boot_mark(char mark[33]);
static void daemon_random_mark(char mark[33]);
static void daemon_connect_display(struct daemon_state *state);
static void daemon_drop_display(struct daemon_state *state);
static void daemon_start_automatic(struct daemon_state *state);
static void daemon_forget_left(struct daemon_state *state);
static int daemon_left_busy(struct daemon_state *state, const char *id);
static void daemon_hold(struct daemon_state *state);
static void daemon_release(struct daemon_state *state);
static int daemon_loop(struct daemon_state *state, int signal_read);
static void daemon_watch_clock(struct daemon_state *state);
static void daemon_watch_network(struct daemon_state *state);
static void daemon_tell_network(struct daemon_state *state);
static int daemon_idle(struct daemon_state *state, int64_t now_ms, int64_t *wake_ms);
static void daemon_read_signals(struct daemon_state *state, int signal_read, int64_t now_ms);
static void daemon_child_changed(void *context, const char *id);
static void daemon_child_question(void *context, const char *id, struct mj_value *body);
static void daemon_child_question_gone(void *context, const char *id, uint32_t number);
static void daemon_child_result(void *context, const char *id, uint64_t token, struct mj_value *body);
static void daemon_notify(void *context, const char *title, const char *body);
static const char *daemon_words(void *context, const char *english);
static void daemon_language(void);
static void daemon_take_notifications(struct daemon_state *state);
static void daemon_open_window(void);
static void daemon_requests_hold(void *context);
static int64_t daemon_clock_ms(clockid_t clock);

/*
 * Runs the parent.
 */
int
rf_daemon_main(
	const char *program)
{
	struct daemon_state *state;
	struct rlimit limit;
	int signal_pipe[2];
	int status;

	/* What the parent makes is the user's alone, it leaves no core, and a closed socket is an error. */
	(void)umask(077);
	limit.rlim_cur = 0;
	limit.rlim_max = 0;
	(void)setrlimit(RLIMIT_CORE, &limit);
	(void)signal(SIGPIPE, SIG_IGN);

	/* The state is large, because it holds the list. */
	state = calloc(1U, sizeof(*state));
	if (state == NULL)
		return 78;
	state->lock = -1;
	signal_pipe[0] = -1;
	signal_pipe[1] = -1;

	/* Sets up, then runs until there is a reason to end. */
	status = daemon_start(state, program, signal_pipe);
	if (status == 0)
		status = daemon_loop(state, signal_pipe[0]);

	/* What is left of the children is killed, then everything is let go of. */
	daemon_signal_fd = -1;
	rf_children_close(state->children);
	rf_requests_close(state->requests);
	ol_control_server_close(state->control);
	daemon_drop_display(state);
	if (signal_pipe[0] >= 0)
		(void)close(signal_pipe[0]);
	if (signal_pipe[1] >= 0)
		(void)close(signal_pipe[1]);
	if (state->lock >= 0)
		(void)close(state->lock);
	free(state);

	/* The exit status. */
	return status;
}

/* Sets the parent up: the lock, the socket, the signals, the list and the children.  0 or an exit status. */
static int
daemon_start(
	struct daemon_state *state,
	const char *program,
	int signal_pipe[2])
{
	struct rf_children_calls calls;
	struct rf_requests_calls request_calls;
	struct rf_requests_sources sources;
	struct sockaddr_un address;
	struct sigaction action;
	char socket_path[PATH_MAX];
	char boot[33];
	const char *home;
	int written;
	int error;

	/* The home holds the list and the parent's own directory. */
	home = getenv("HOME");
	if (home == NULL || home[0] != '/')
		return 78;
	error = ol_kind_directory("remote", state->directory, sizeof(state->directory));
	if (error != 0)
		return 78;
	written = snprintf(state->held, sizeof(state->held), "%s/held", state->directory);
	if (written < 0 || (size_t)written >= sizeof(state->held))
		return 78;

	/* One parent for each user. */
	error = daemon_take_lock(state);
	if (error != 0)
		return error;

	/* The control socket, whose name has to fit its address. */
	written = snprintf(socket_path, sizeof(socket_path), "%s/control.sock", state->directory);
	if (written < 0 || (size_t)written >= sizeof(address.sun_path))
		return 78;
	error = ol_control_server_open(socket_path, "remote", &state->control);
	if (error != 0)
		return 78;

	/* The signals are read in the loop. */
	error = daemon_pipe(signal_pipe);
	if (error != 0)
		return 78;
	daemon_signal_fd = signal_pipe[1];
	memset(&action, 0, sizeof(action));
	action.sa_handler = daemon_on_signal;
	(void)sigemptyset(&action.sa_mask);
	(void)sigaction(SIGTERM, &action, NULL);
	(void)sigaction(SIGINT, &action, NULL);
	(void)sigaction(SIGCHLD, &action, NULL);

	/* The mark of this boot, which tells a copy of an earlier one apart. */
	error = daemon_boot_mark(boot);
	if (error != 0)
		return 78;

	/* The list of servers; a broken one connects nothing. */
	written = snprintf(state->config, sizeof(state->config), "%s/.config/keiland/remote-servers.json", home);
	if (written < 0 || (size_t)written >= sizeof(state->config))
		return 78;
	(void)rf_servers_load(state->config, &state->servers);

	/* The keeper of the children. */
	memset(&calls, 0, sizeof(calls));
	calls.changed = daemon_child_changed;
	calls.question = daemon_child_question;
	calls.question_gone = daemon_child_question_gone;
	calls.result = daemon_child_result;
	calls.context = state;
	error = rf_children_open(program, state->directory, boot, &calls, &state->children);
	if (error != 0)
		return 78;

	/* The requests of the control socket, which build the status the watchers get first. */
	memset(&sources, 0, sizeof(sources));
	sources.control = state->control;
	sources.children = state->children;
	sources.servers = &state->servers;
	sources.config = state->config;
	sources.directory = state->directory;
	memset(&request_calls, 0, sizeof(request_calls));
	request_calls.notify = daemon_notify;
	request_calls.words = daemon_words;
	request_calls.hold = daemon_requests_hold;
	request_calls.context = state;
	error = rf_requests_open(&sources, &request_calls, &state->requests);
	if (error != 0)
		return 78;

	/* Notifications and the news of the network, when a compositor is there. */
	daemon_connect_display(state);

	/* Connects what connects at login, and stays while anything is registered. */
	state->wall_ms = daemon_clock_ms(CLOCK_REALTIME);
	state->mono_ms = daemon_clock_ms(CLOCK_MONOTONIC);
	daemon_start_automatic(state);
	daemon_forget_left(state);
	if (state->servers.count != 0U)
		daemon_hold(state);

	/* Succeeded: the loop can run. */
	return 0;
}

/* Takes the lock of the parent; 75 when another holds it. */
static int
daemon_take_lock(
	struct daemon_state *state)
{
	char path[PATH_MAX];
	int written;
	int status;

	/* The lock file is in the parent's directory. */
	written = snprintf(path, sizeof(path), "%s/lock", state->directory);
	if (written < 0 || (size_t)written >= sizeof(path))
		return 78;
	state->lock = open(path, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
	if (state->lock < 0)
		return 78;

	/* Another parent of this user keeps it. */
	status = flock(state->lock, LOCK_EX | LOCK_NB);
	if (status != 0)
		return 75;

	/* Succeeded. */
	return 0;
}

/* Makes a pipe that no child inherits and whose ends do not wait. */
static int
daemon_pipe(
	int descriptors[2])
{
	int index;
	int status;

	/* The pipe. */
	status = pipe(descriptors);
	if (status != 0)
		return errno;

	/* Both ends. */
	for (index = 0; index < 2; index++) {
		status = fcntl(descriptors[index], F_SETFD, FD_CLOEXEC);
		if (status != 0)
			return errno;
		status = fcntl(descriptors[index], F_SETFL, O_NONBLOCK);
		if (status != 0)
			return errno;
	}

	/* Succeeded. */
	return 0;
}

/* Writes into the pipe which signal came. */
static void
daemon_on_signal(
	int number)
{
	char byte;
	int saved;
	ssize_t written;

	/* "c" for a child that ended, "t" for an end asked for. */
	saved = errno;
	byte = 't';
	if (number == SIGCHLD)
		byte = 'c';
	if (daemon_signal_fd >= 0) {
		written = write((int)daemon_signal_fd, &byte, 1U);
		(void)written;
	}

	errno = saved;
}

/*
 * Gives the 32 digits of this boot: /run, and so $XDG_RUNTIME_DIR, is empty
 * after each start of the machine, so the first parent of a boot makes them.
 */
static int
daemon_boot_mark(
	char mark[33])
{
	char path[PATH_MAX];
	const char *runtime;
	ssize_t count;
	int written;
	int descriptor;
	int attempt;

	/* Without a runtime directory every parent has a mark of its own. */
	runtime = getenv("XDG_RUNTIME_DIR");
	if (runtime == NULL || runtime[0] != '/') {
		daemon_random_mark(mark);
		return 0;
	}

	written = snprintf(path, sizeof(path), "%s/keiland-remote-boot", runtime);
	if (written < 0 || (size_t)written >= sizeof(path))
		return ENAMETOOLONG;

	/* Reads the one there is, else makes one; a race makes it readable at the second try. */
	for (attempt = 0; attempt < 2; attempt++) {
		descriptor = open(path, O_RDONLY | O_CLOEXEC);
		if (descriptor >= 0) {
			count = read(descriptor, mark, 32U);
			(void)close(descriptor);
			if (count == 32) {
				mark[32] = '\0';
				return 0;
			}
		}

		daemon_random_mark(mark);
		descriptor = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
		if (descriptor >= 0) {
			count = write(descriptor, mark, 32U);
			(void)close(descriptor);
			return 0;
		}
	}

	/* A mark that cannot be kept only costs a copy once. */
	daemon_random_mark(mark);
	return 0;
}

/* Writes 32 random digits. */
static void
daemon_random_mark(
	char mark[33])
{
	unsigned char bytes[16];
	size_t index;
	int status;

	/* A random number, or the time and the process when there is none. */
	status = getentropy(bytes, sizeof(bytes));
	if (status != 0) {
		memset(bytes, 0, sizeof(bytes));
		(void)snprintf((char *)bytes, sizeof(bytes), "%lld%d", (long long)time(NULL), (int)getpid());
	}

	/* Two digits for each byte. */
	for (index = 0; index < sizeof(bytes); index++)
		(void)snprintf(mark + index * 2U, 3U, "%02x", bytes[index]);
}

/* Opens the compositor's connection; without it there is no notification and no news. */
static void
daemon_connect_display(
	struct daemon_state *state)
{
	struct kl_network_state network;
	const char *display;
	const char *socket_name;

	/* Only a session that has a compositor. */
	state->connected = 1;
	display = getenv("WAYLAND_DISPLAY");
	socket_name = getenv("WAYLAND_SOCKET");
	if ((display == NULL || display[0] == '\0') && (socket_name == NULL || socket_name[0] == '\0'))
		return;

	/* The connection and what Keiland adds to it. */
	state->display = wl_display_connect(NULL);
	if (state->display == NULL)
		return;
	state->system = kl_system_open(state->display);
	if (state->system == NULL) {
		daemon_drop_display(state);
		return;
	}

	/* Where the network stands now. */
	memset(&network, 0, sizeof(network));
	kl_system_network_get_state(state->system, &network);
	state->connected = (int)network.connected;
}

/* Closes the compositor's connection. */
static void
daemon_drop_display(
	struct daemon_state *state)
{
	/* What Keiland added, then the connection. */
	if (state->system != NULL)
		kl_system_close(state->system);
	state->system = NULL;
	if (state->display != NULL)
		wl_display_disconnect(state->display);
	state->display = NULL;
}

/* Starts every registration that connects at login; nobody answers yet. */
static void
daemon_start_automatic(
	struct daemon_state *state)
{
	size_t index;

	/* One after another; a start that fails tries again on its own. */
	for (index = 0; index < state->servers.count; index++) {
		if (state->servers.entries[index].automatic != 0)
			(void)rf_children_start(state->children, &state->servers.entries[index], 0);
	}
}

/*
 * Clears away the folders of registrations that are no longer in the list: a
 * removal that could not be finished left them.  One that may hold changes not
 * yet sent is kept and told of; one a child still holds waits for a later
 * start.  A list that cannot be read tells nothing, so nothing is cleared then.
 */
static void
daemon_forget_left(
	struct daemon_state *state)
{
	struct rf_registration entry;
	struct rf_registration *known;
	struct dirent *found;
	DIR *folder;
	int fine;
	int held;
	unsigned unsent;

	/* Without the list every folder would look left over. */
	if (state->servers.broken != 0)
		return;
	folder = opendir(state->directory);
	if (folder == NULL)
		return;

	/* Each folder named as an id that no registration has. */
	for (;;) {
		found = readdir(folder);
		if (found == NULL)
			break;
		fine = rf_servers_id_fine(found->d_name);
		if (fine == 0)
			continue;
		known = rf_servers_find(&state->servers, found->d_name);
		if (known != NULL)
			continue;
		held = daemon_left_busy(state, found->d_name);
		if (held != 0)
			continue;
		unsent = rf_requests_unsent(state->directory, found->d_name);
		if (unsent != 0U) {
			rf_requests_left(state->requests, found->d_name);
			continue;
		}

		/* A child clears the folder; its secret's label is no longer known. */
		memset(&entry, 0, sizeof(entry));
		memcpy(entry.id, found->d_name, sizeof(entry.id));
		(void)snprintf(entry.place.scheme, sizeof(entry.place.scheme), "sftp");
		entry.automatic = 0;
		(void)rf_children_forget(state->children, &entry, 1, 0);
	}

	(void)closedir(folder);
}

/* Tells whether a child holds the lock of a folder. */
static int
daemon_left_busy(
	struct daemon_state *state,
	const char *id)
{
	char path[PATH_MAX];
	int written;
	int descriptor;
	int status;

	/* No lock file, no child. */
	written = snprintf(path, sizeof(path), "%s/%s/pid.lock", state->directory, id);
	if (written < 0 || (size_t)written >= sizeof(path))
		return 1;
	descriptor = open(path, O_RDONLY | O_CLOEXEC);
	if (descriptor < 0)
		return 0;

	/* A lock that can be taken is nobody's. */
	status = flock(descriptor, LOCK_EX | LOCK_NB);
	(void)close(descriptor);

	/* Held, or not. */
	return status != 0;
}

/* Makes the marker that has the compositor keep the parent. */
static void
daemon_hold(
	struct daemon_state *state)
{
	int descriptor;

	/* An empty file says it. */
	descriptor = open(state->held, O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
	if (descriptor >= 0)
		(void)close(descriptor);
}

/* Removes the marker. */
static void
daemon_release(
	struct daemon_state *state)
{
	/* A marker that is not there is released already. */
	(void)unlink(state->held);
}

/* Waits and does what comes until there is a reason to end.  The value is the exit status. */
static int
daemon_loop(
	struct daemon_state *state,
	int signal_read)
{
	struct pollfd fds[DAEMON_FDS_MOST];
	size_t used;
	size_t control_first;
	size_t control_count;
	size_t child_first;
	size_t child_count;
	int display_at;
	int64_t now_ms;
	int64_t wake_ms;
	int timeout;
	int control_timeout;
	int ready;
	int ended;
	int error;
	const char *status;
	size_t status_length;

	/* Nothing has been polled yet. */
	child_first = 0U;
	child_count = 0U;
	display_at = -1;
	memset(fds, 0, sizeof(fds));

	/* One turn for each wait. */
	for (;;) {
		now_ms = daemon_clock_ms(CLOCK_MONOTONIC);
		wake_ms = now_ms + DAEMON_SLEEP_MS;

		/* What the children said, and what their waits are over. */
		rf_children_step(state->children, fds + child_first, child_count, now_ms, &wake_ms);

		/* The machine may have slept, or the network come back. */
		daemon_watch_clock(state);
		daemon_watch_network(state);

		/* Ends when the parent is not needed, or when it was told to and the children are gone. */
		if (state->ending == DAEMON_RUNNING) {
			ended = daemon_idle(state, now_ms, &wake_ms);
			if (ended != 0)
				return 0;
		} else {
			ended = rf_children_end(state->children);
			if (ended != 0 || now_ms >= state->end_deadline_ms)
				return 0;
			if (state->end_deadline_ms < wake_ms)
				wake_ms = state->end_deadline_ms;
		}

		/* The watchers learn of changes. */
		status = rf_requests_status(state->requests, &status_length);
		(void)ol_control_server_flush_watches(state->control, now_ms, status, status_length);

		/* The signals, the compositor, the control socket and the children. */
		fds[0].fd = signal_read;
		fds[0].events = POLLIN;
		fds[0].revents = 0;
		used = 1U;
		display_at = -1;
		if (state->display != NULL) {
			error = wl_display_flush(state->display);
			if (error < 0) {
				daemon_drop_display(state);
			} else {
				display_at = (int)used;
				fds[used].fd = wl_display_get_fd(state->display);
				fds[used].events = POLLIN;
				fds[used].revents = 0;
				used++;
			}
		}

		control_first = used;
		control_count = ol_control_server_fill_poll(state->control, &fds[control_first], DAEMON_FDS_MOST - control_first);
		used += control_count;
		child_first = used;
		child_count = rf_children_fill_poll(state->children, &fds[child_first], DAEMON_FDS_MOST - child_first);
		used += child_count;

		/* Sleeps until something comes or the next deadline. */
		timeout = 0;
		if (wake_ms > now_ms)
			timeout = (int)(wake_ms - now_ms);
		control_timeout = ol_control_server_next_timeout(state->control, now_ms);
		if (control_timeout >= 0 && control_timeout < timeout)
			timeout = control_timeout;
		ready = poll(fds, (nfds_t)used, timeout);
		if (ready < 0) {
			if (errno != EINTR)
				return 76;

			/* An interrupted wait has no events; the pipe is read at the next one. */
			child_count = 0U;
			continue;
		}

		now_ms = daemon_clock_ms(CLOCK_MONOTONIC);

		/* The signals. */
		if (fds[0].revents != 0)
			daemon_read_signals(state, signal_read, now_ms);

		/* The compositor. */
		if (display_at >= 0 && fds[display_at].revents != 0) {
			if ((fds[display_at].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0)
				error = -1;
			else
				error = wl_display_dispatch(state->display);
			if (error < 0)
				daemon_drop_display(state);
		}

		/* The control socket and its requests. */
		if (control_count != 0U) {
			status = rf_requests_status(state->requests, &status_length);
			(void)ol_control_server_step(state->control,
						     &fds[control_first],
						     control_count,
						     now_ms,
						     status,
						     status_length);
			rf_requests_take(state->requests, state->ending != DAEMON_RUNNING);
			rf_requests_step(state->requests);
		}
	}
}

/* Has the children try at once after the machine slept. */
static void
daemon_watch_clock(
	struct daemon_state *state)
{
	int64_t wall_ms;
	int64_t mono_ms;
	int64_t jumped_ms;

	/* How much further the wall clock went than the steady one since the last look. */
	wall_ms = daemon_clock_ms(CLOCK_REALTIME);
	mono_ms = daemon_clock_ms(CLOCK_MONOTONIC);
	jumped_ms = (wall_ms - state->wall_ms) - (mono_ms - state->mono_ms);
	state->wall_ms = wall_ms;
	state->mono_ms = mono_ms;

	/* A jump means the machine slept, and the connections may be dead. */
	if (jumped_ms >= DAEMON_JUMP_MS)
		daemon_tell_network(state);
}

/* Has the children try at once when the network comes back. */
static void
daemon_watch_network(
	struct daemon_state *state)
{
	struct kl_network_state network;
	unsigned changed;
	int error;
	int connected;

	/* Without a compositor there is no news. */
	if (state->system == NULL)
		return;

	/* Takes what arrived. */
	error = wl_display_dispatch_pending(state->display);
	if (error < 0) {
		daemon_drop_display(state);
		return;
	}

	/* What Keiland added reads its part of it; an error means the compositor went. */
	changed = 0U;
	error = kl_system_dispatch(state->system, &changed);
	if (error != 0) {
		daemon_drop_display(state);
		return;
	}

	/* A click on a notification opens the window. */
	daemon_take_notifications(state);

	/* Only a network that came back is told. */
	memset(&network, 0, sizeof(network));
	kl_system_network_get_state(state->system, &network);
	connected = (int)network.connected;
	if (connected != 0 && state->connected == 0)
		daemon_tell_network(state);
	state->connected = connected;
}

/* Sends NETWORK to every child. */
static void
daemon_tell_network(
	struct daemon_state *state)
{
	/* A child that cannot be told finds out on its own. */
	(void)rf_children_send(state->children, NULL, RF_WIRE_NETWORK, NULL, 0);
}

/* Decides whether the parent is still needed; 1 when it may end now. */
static int
daemon_idle(
	struct daemon_state *state,
	int64_t now_ms,
	int64_t *wake_ms)
{
	struct stat status;
	size_t clients;
	int quiet;
	int idle;
	int came_back;
	int64_t due_ms;

	/* Nothing registered, no child and nobody on the control socket. */
	clients = ol_control_server_poll_count(state->control);
	if (clients != 0U)
		clients--;
	quiet = rf_children_idle(state->children);
	idle = 0;
	if (state->servers.count == 0U && quiet != 0 && clients == 0U)
		idle = 1;

	/* In the grace a client or a new marker takes the ending back. */
	if (state->grace_until_ms != 0) {
		came_back = stat(state->held, &status);
		if (idle == 0 || came_back == 0) {
			state->grace_until_ms = 0;
			state->idle_since_ms = 0;
			daemon_hold(state);
			return 0;
		}

		if (now_ms >= state->grace_until_ms)
			return 1;
		due_ms = now_ms + DAEMON_GRACE_LOOK_MS / RF_TIME_DIV + 1;
		if (state->grace_until_ms < due_ms)
			due_ms = state->grace_until_ms;
		if (due_ms < *wake_ms)
			*wake_ms = due_ms;
		return 0;
	}

	/* Something to do keeps the parent. */
	if (idle == 0) {
		state->idle_since_ms = 0;
		return 0;
	}

	/* The idle time begins now. */
	if (state->idle_since_ms == 0)
		state->idle_since_ms = now_ms;

	/* After it the marker goes, and the grace begins. */
	due_ms = state->idle_since_ms + DAEMON_IDLE_MS / RF_TIME_DIV;
	if (now_ms >= due_ms) {
		daemon_release(state);
		state->grace_until_ms = now_ms + DAEMON_GRACE_MS / RF_TIME_DIV;
		due_ms = now_ms + DAEMON_GRACE_LOOK_MS / RF_TIME_DIV + 1;
	}

	/* The next look. */
	if (due_ms < *wake_ms)
		*wake_ms = due_ms;
	return 0;
}

/* Reads which signals came; an end asked for starts the ending. */
static void
daemon_read_signals(
	struct daemon_state *state,
	int signal_read,
	int64_t now_ms)
{
	char bytes[64];
	ssize_t count;
	ssize_t index;

	/* Every byte that waits. */
	for (;;) {
		count = read(signal_read, bytes, sizeof(bytes));
		if (count <= 0)
			break;

		/* A child's end is taken up by the children's own step. */
		for (index = 0; index < count; index++) {
			if (bytes[index] == 't' && state->ending == DAEMON_RUNNING) {
				state->ending = DAEMON_ENDING;
				state->end_deadline_ms = now_ms + DAEMON_END_MS / RF_TIME_DIV;
			}
		}
	}
}

/* The status of a registration may have changed. */
static void
daemon_child_changed(
	void *context,
	const char *id)
{
	struct daemon_state *state;

	/* The requests keep the status; before they are there nothing watches. */
	state = context;
	if (state->requests != NULL)
		rf_requests_changed(state->requests, id);
}

/* A child asked something. */
static void
daemon_child_question(
	void *context,
	const char *id,
	struct mj_value *body)
{
	struct daemon_state *state;

	state = context;
	rf_requests_question(state->requests, id, body);
}

/* A child gave up a question, or all of them. */
static void
daemon_child_question_gone(
	void *context,
	const char *id,
	uint32_t number)
{
	struct daemon_state *state;

	state = context;
	rf_requests_question_gone(state->requests, id, number);
}

/* A request's result came, or what a removal left behind is told. */
static void
daemon_child_result(
	void *context,
	const char *id,
	uint64_t token,
	struct mj_value *body)
{
	struct daemon_state *state;

	state = context;
	rf_requests_result(state->requests, id, token, body);
}

/* Shows a notification, when a compositor is there to show it. */
static void
daemon_notify(
	void *context,
	const char *title,
	const char *body)
{
	struct daemon_state *state;
	struct kl_notification notification;

	/* Without a compositor the status and the list still tell. */
	state = context;
	if (state->system == NULL)
		return;

	/* The app's name in the user's language; title and body are copies already. */
	daemon_language();
	memset(&notification, 0, sizeof(notification));
	notification.app = kl_tr("Remote Files");
	notification.title = title;
	notification.body = body;
	notification.flags = KL_NOTIFY_ACTION;
	(void)kl_system_notify(state->system, &notification, NULL);
}

/* Gives a notification's words in the language the screen shows, until the next notification is made. */
static const char *
daemon_words(
	void *context,
	const char *english)
{
	const char *words;

	(void)context;

	/* The language may have changed since the last one. */
	daemon_language();
	words = kl_tr(english);

	/* Succeeded: the words. */
	return words;
}

/* Reads the catalogs of the language the screen shows, English when it cannot be read. */
static void
daemon_language(
	void)
{
	struct kl_settings *settings;
	const char *language;
	int setting;

	/* The screen's language, as Settings keeps it. */
	setting = 0;
	settings = kl_settings_open(NULL, DAEMON_CATALOG);
	if (settings != NULL) {
		setting = kl_settings_get_int(settings, "ui.language", 0);
		kl_settings_close(settings);
	}
	language = kl_tr_language_code(setting);
	if (language == NULL)
		language = "en";

	/* A catalog that cannot be read leaves the English. */
	(void)kl_tr_open(DAEMON_CATALOG, language);
}

/* Takes what the desktop tells of the notifications; a click on one opens the window. */
static void
daemon_take_notifications(
	struct daemon_state *state)
{
	struct kl_notify_event event;
	int taken;

	/* One after another until none is left. */
	for (;;) {
		taken = kl_system_take_notify_event(state->system, &event);
		if (taken == 0)
			break;

		/* The window itself picks the server that asks or failed. */
		if (event.kind == KL_NOTIFY_ACTIVATED)
			daemon_open_window();
	}
}

/*
 * Starts the window without waiting for it: a middle process starts it and
 * ends at once, so that the window is no child of the parent's.
 */
static void
daemon_open_window(
	void)
{
	char *arguments[2];
	pid_t middle;
	pid_t window;
	pid_t ended;
	int status;

	/* The middle process. */
	middle = fork();
	if (middle < 0)
		return;

	/* In the middle one: it starts the window and ends at once. */
	if (middle == 0) {
		window = fork();

		/* In the window's own process: the window takes its place. */
		if (window == 0) {
			arguments[0] = (char *)DAEMON_WINDOW;
			arguments[1] = NULL;
			(void)execvp(DAEMON_WINDOW, arguments);
			_exit(127);
		}
		_exit(0);
	}

	/* The middle one ends at once; a signal only makes the wait start again. */
	for (;;) {
		ended = waitpid(middle, &status, 0);
		if (ended == middle)
			break;
		if (ended < 0 && errno != EINTR)
			break;
	}
}

/* A registration was saved: the parent is to be kept. */
static void
daemon_requests_hold(
	void *context)
{
	daemon_hold(context);
}

/* Reads a clock in milliseconds. */
static int64_t
daemon_clock_ms(
	clockid_t clock)
{
	struct timespec now;
	int64_t milliseconds;

	/* Reads it. */
	(void)clock_gettime(clock, &now);
	milliseconds = (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;

	/* The time. */
	return milliseconds;
}
