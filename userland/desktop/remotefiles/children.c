/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The children of the parent (children.h).  Each child gets its end of a
 * socket as descriptor 3 and its whole task in the first message, START; no
 * argument or environment carries a password.  A child that ends without being
 * asked to is started again after 2, 5, 15 and then every 60 seconds; one that
 * ran for a minute starts over.  A child of an earlier parent that still holds
 * its registration's lock is told to end before the new one starts.  A child
 * told to disconnect now that has not ended after 10 seconds is killed.
 */

#include "userland/desktop/remotefiles/children.h"

#include "userland/desktop/libonline/json.h"
#include "userland/desktop/remotefiles/wire.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* Test builds shrink the waits by dividing them. */
#ifndef RF_TIME_DIV
#define RF_TIME_DIV		1LL
#endif

/* The children there may be at once: every registration, four tests, and what is being forgotten. */
#define CHILDREN_SLOTS		80U

/* The tests of a connection that may run at once. */
#define CHILDREN_TRIES_MOST	4U

/* A token names a test's child with 15 hexadecimal digits. */
#define CHILDREN_TOKEN_LIMIT	(1ULL << 60)

/* A child that ran this long starts over with the short wait. */
#define CHILDREN_STEADY_MS	60000LL

/* How long a child told to disconnect now gets to end before it is killed. */
#ifndef RF_KILL_MS
#define RF_KILL_MS		(10000LL / RF_TIME_DIV)
#endif

/* How soon a child whose socket closed is looked at again. */
#define CHILDREN_REAP_MS	20LL

/* What a slot is used for. */
#define CHILD_FREE		0
#define CHILD_SERVE		1
#define CHILD_TRY		2
#define CHILD_FORGET		3

/* What a result is waited for. */
#define CHILD_NO_ANSWER		0
#define CHILD_AWAIT_TEST	1
#define CHILD_AWAIT_ASK		2
#define CHILD_AWAIT_NOW		3

extern char **environ;

/* The waits before a child that fell is started again. */
static const int64_t children_waits_ms[4] = { 2000LL, 5000LL, 15000LL, 60000LL };

/* One registration's child, a test, or a forgetting. */
struct child_slot {
	int use;			/* CHILD_* */
	char id[RF_SERVER_ID_SIZE];
	struct rf_registration entry;
	pid_t pid;			/* 0: no process runs */
	struct rf_wire *wire;		/* NULL: the socket is closed */
	int answers;			/* somebody answers its questions */
	int stopping;			/* the parent told it to end: it is not started again */
	int again;			/* it was asked for again while ending */
	int forget_after;		/* forget the registration once it ended */
	int forget_folder;
	int forget_secret;
	int awaiting;			/* CHILD_AWAIT_* */
	uint64_t token;
	int64_t started_ms;
	int64_t restart_ms;		/* when it is started again; 0: not waiting */
	int64_t kill_ms;		/* when a child told to disconnect now is killed; 0: none was */
	unsigned failures;		/* the falls since a steady run */
	struct rf_child_view view;
};

/* The children of one parent. */
struct rf_children {
	char program[PATH_MAX];
	char directory[PATH_MAX];
	char boot[64];
	struct rf_children_calls calls;
	int ending;			/* rf_children_end was called: nothing starts */
	struct child_slot slots[CHILDREN_SLOTS];
};

static int64_t children_now_ms(void);
static struct child_slot *children_find(struct rf_children *children, const char *id);
static struct child_slot *children_serve(struct rf_children *children, const char *id);
static struct child_slot *children_allocate(struct rf_children *children);
static void children_off(struct child_slot *slot);
static void children_free(struct child_slot *slot);
static int children_spawn(struct rf_children *children, struct child_slot *slot);
static void children_end_old(struct rf_children *children, const char *id);
static int children_launch(struct rf_children *children, struct child_slot *slot, int descriptor);
static int children_send_start(struct rf_children *children, struct child_slot *slot);
static void children_read(struct rf_children *children, struct child_slot *slot);
static void children_message(struct rf_children *children, struct child_slot *slot, unsigned op, const char *json, size_t length);
static void children_state(struct rf_children *children, struct child_slot *slot, struct mj_value *body);
static void children_copy_text(struct mj_value *body, const char *key, char *out, size_t size);
static uint64_t children_number(struct mj_value *body, const char *key);
static void children_drop_wire(struct child_slot *slot);
static void children_reap(struct rf_children *children, struct child_slot *slot, int status, int64_t now_ms);
static void children_answer(struct rf_children *children, const char *id, uint64_t token, const char *word, const char *detail);
static void children_fell(struct rf_children *children, struct child_slot *slot, int64_t now_ms);
static int children_begin_forget(struct rf_children *children, struct child_slot *slot);
static int children_disconnect_send(struct child_slot *slot, const char *how);
static void children_tell_changed(struct rf_children *children, const char *id);
static void children_tell_gone(struct rf_children *children, const char *id, uint32_t number);

/*
 * Makes the keeper of the children.  program is what every child runs.
 */
int
rf_children_open(
	const char *program,
	const char *directory,
	const char *boot,
	const struct rf_children_calls *calls,
	struct rf_children **children)
{
	struct rf_children *made;
	int written;

	/* Makes it, with no child yet. */
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* Keeps the program, the directory of the locks and the mark of this boot. */
	written = snprintf(made->program, sizeof(made->program), "%s", program);
	if (written < 0 || (size_t)written >= sizeof(made->program)) {
		free(made);
		return ENAMETOOLONG;
	}

	written = snprintf(made->directory, sizeof(made->directory), "%s", directory);
	if (written < 0 || (size_t)written >= sizeof(made->directory)) {
		free(made);
		return ENAMETOOLONG;
	}

	written = snprintf(made->boot, sizeof(made->boot), "%s", boot);
	if (written < 0 || (size_t)written >= sizeof(made->boot)) {
		free(made);
		return ENAMETOOLONG;
	}

	made->calls = *calls;
	*children = made;

	/* Succeeded. */
	return 0;
}

/*
 * Starts the child of a registration, or has the one that runs try now.
 */
int
rf_children_start(
	struct rf_children *children,
	const struct rf_registration *entry,
	int answers)
{
	struct child_slot *slot;
	struct mj_value *body;
	int error;

	/* Nothing starts while everything ends. */
	if (children->ending != 0)
		return ECANCELED;

	/* A registration has at most one child. */
	slot = children_serve(children, entry->id);
	if (slot != NULL && slot->pid != 0) {
		/* One that is ending is started again once it is gone. */
		if (slot->stopping != 0) {
			slot->entry = *entry;
			slot->answers = answers;
			slot->again = 1;
			return 0;
		}

		/* One that runs tries now. */
		error = 0;
		if (slot->wire != NULL) {
			error = rf_wire_send(slot->wire, RF_WIRE_RETRY, NULL, 0);
			if (error != 0)
				return error;
		}

		/* It learns that somebody answers now, or nobody does. */
		if (slot->answers != answers && slot->wire != NULL) {
			body = mj_new(MJ_OBJECT);
			if (body == NULL)
				return ENOMEM;
			error = ol_json_set_boolean(body, "on", answers);
			if (error == 0)
				error = rf_wire_send(slot->wire, RF_WIRE_ANSWERS, body, 0);
			mj_free(body);
			if (error != 0)
				return error;
		}

		slot->answers = answers;
		return 0;
	}

	/* One that waits to be started again starts now; else it gets a new slot. */
	if (slot == NULL) {
		slot = children_allocate(children);
		if (slot == NULL)
			return ENOSPC;
		slot->use = CHILD_SERVE;
		memcpy(slot->id, entry->id, sizeof(slot->id));
	}

	/* The child starts with the registration as it is now, and no falls counted. */
	slot->entry = *entry;
	slot->answers = answers;
	slot->restart_ms = 0;
	slot->failures = 0U;
	error = children_spawn(children, slot);
	if (error != 0) {
		children_off(slot);
		children_tell_changed(children, entry->id);
		return error;
	}

	/* Succeeded: it is connecting. */
	children_tell_changed(children, entry->id);
	return 0;
}

/*
 * Starts a child that tries one connection and tells what came of it.
 */
int
rf_children_try(
	struct rf_children *children,
	const struct rf_registration *entry,
	uint64_t token)
{
	struct child_slot *slot;
	size_t index;
	size_t running;
	int error;

	/* Nothing starts while everything ends. */
	if (children->ending != 0)
		return ECANCELED;
	if (token >= CHILDREN_TOKEN_LIMIT)
		return EINVAL;

	/* Only a few tests run at once. */
	running = 0U;
	for (index = 0; index < CHILDREN_SLOTS; index++) {
		if (children->slots[index].use == CHILD_TRY)
			running++;
	}

	/* The one too many is told to try later. */
	if (running >= CHILDREN_TRIES_MOST)
		return EAGAIN;

	/* Makes the slot of the test. */
	slot = children_allocate(children);
	if (slot == NULL)
		return ENOSPC;
	slot->use = CHILD_TRY;
	rf_children_test_id(token, slot->id);
	slot->entry = *entry;
	slot->answers = 1;
	slot->awaiting = CHILD_AWAIT_TEST;
	slot->token = token;

	/* Starts it. */
	error = children_spawn(children, slot);
	if (error != 0) {
		children_free(slot);
		return error;
	}

	/* Succeeded: the result comes later. */
	return 0;
}

/*
 * Gives the name of the slot of a test, which its questions carry.
 */
void
rf_children_test_id(
	uint64_t token,
	char id[RF_SERVER_ID_SIZE])
{
	/* "t" and the token, never the id of a registration. */
	(void)snprintf(id, RF_SERVER_ID_SIZE, "t%015llx", (unsigned long long)token);
}

/*
 * Tells a child to disconnect.
 */
int
rf_children_disconnect(
	struct rf_children *children,
	const char *id,
	const char *how,
	uint64_t token)
{
	struct child_slot *slot;
	uint64_t replaced;
	int64_t deadline;
	int taking_over;
	int now;
	int error;

	/* Finds the child. */
	slot = children_find(children, id);
	if (slot == NULL)
		return ENOTCONN;

	/* One that only waits to be started again is let go of at once. */
	if (slot->pid == 0) {
		children_off(slot);
		children_tell_changed(children, id);
		return ENOTCONN;
	}

	/* One that is ending is not asked again, nor started again. */
	if (slot->use == CHILD_SERVE && slot->stopping != 0 && slot->awaiting == CHILD_NO_ANSWER) {
		slot->again = 0;
		return ENOTCONN;
	}

	/* One disconnection at a time, but "now" may take the place of an "ask" that waits. */
	now = strcmp(how, "now");
	taking_over = 0;
	if (slot->use == CHILD_SERVE && slot->awaiting != CHILD_NO_ANSWER) {
		if (slot->awaiting == CHILD_AWAIT_NOW || now != 0)
			return EALREADY;
		taking_over = 1;
	}

	/* Says it to the child; one that was not told keeps the time it had. */
	deadline = slot->kill_ms;
	error = children_disconnect_send(slot, how);
	if (error != 0) {
		slot->kill_ms = deadline;
		return error;
	}

	/* "now" ends it; "ask" leaves it to answer whether it did. */
	if (now == 0) {
		slot->stopping = 1;
		slot->again = 0;
	}

	/* A test keeps its own result. */
	replaced = slot->token;
	if (slot->use == CHILD_SERVE) {
		slot->awaiting = CHILD_AWAIT_ASK;
		if (now == 0)
			slot->awaiting = CHILD_AWAIT_NOW;
		slot->token = token;
	}

	/* The "ask" whose place was taken is answered. */
	if (taking_over != 0)
		children_answer(children, id, replaced, "canceled", "");

	/* Succeeded: the child answers or ends. */
	return 0;
}

/*
 * Has the folder or the secret of a removed registration cleared away.
 */
int
rf_children_forget(
	struct rf_children *children,
	const struct rf_registration *entry,
	int folder,
	int secret)
{
	struct child_slot *slot;
	int error;

	/* A secret alone is erased beside the serving child, which goes on. */
	slot = NULL;
	if (folder != 0)
		slot = children_serve(children, entry->id);

	/* A child whose folder goes ends first. */
	if (slot != NULL && slot->pid != 0) {
		slot->forget_after = 1;
		slot->forget_folder = folder;
		slot->forget_secret = secret;
		slot->stopping = 1;
		slot->again = 0;
		error = children_disconnect_send(slot, "now");
		if (error != 0)
			return error;
		return 0;
	}

	/* Else the forgetting takes its slot, or a new one. */
	if (slot == NULL) {
		slot = children_allocate(children);
		if (slot == NULL)
			return ENOSPC;
		memcpy(slot->id, entry->id, sizeof(slot->id));
	}

	/* The forgetting child gets the registration and what to clear. */
	slot->entry = *entry;
	slot->forget_folder = folder;
	slot->forget_secret = secret;
	error = children_begin_forget(children, slot);
	if (error != 0)
		return error;

	/* Succeeded: the registration reads "off". */
	children_tell_changed(children, entry->id);
	return 0;
}

/*
 * Sends a message to one child, or to all.  What the children are to know when
 * they start again is kept.
 */
int
rf_children_send(
	struct rf_children *children,
	const char *id,
	unsigned op,
	const struct mj_value *body,
	int secret)
{
	struct child_slot *slot;
	size_t index;
	int answers;
	int has_answers;
	int same;
	int error;
	int sent_error;

	/* Reads whether somebody answers now, to tell a later start. */
	answers = 0;
	has_answers = 0;
	if (op == RF_WIRE_ANSWERS && body != NULL) {
		error = ol_json_boolean((struct mj_value *)body, "on", &answers);
		if (error == 0)
			has_answers = 1;
	}

	/* One child, or every one of them. */
	sent_error = ENOTCONN;
	for (index = 0; index < CHILDREN_SLOTS; index++) {
		slot = &children->slots[index];
		if (slot->use != CHILD_SERVE && slot->use != CHILD_TRY)
			continue;
		if (id != NULL) {
			same = strcmp(slot->id, id);
			if (same != 0)
				continue;
		}

		/* Keeps what a later start is told. */
		if (has_answers != 0)
			slot->answers = answers;

		/* A network that changed, or a retry, starts a waiting child at once. */
		if (slot->pid == 0 && (op == RF_WIRE_NETWORK || op == RF_WIRE_RETRY) && slot->restart_ms != 0)
			slot->restart_ms = 1;

		/* Sends to the one that listens. */
		if (slot->wire == NULL)
			continue;
		error = rf_wire_send(slot->wire, op, body, secret);
		if (error != 0 && id != NULL)
			return error;
		sent_error = 0;
	}

	/* All of them: there is nothing to fail. */
	if (id == NULL)
		return 0;
	if (sent_error != 0)
		return sent_error;

	/* Succeeded. */
	return 0;
}

/*
 * Tells what is known of a registration's child.
 */
void
rf_children_view(
	struct rf_children *children,
	const char *id,
	struct rf_child_view *view)
{
	struct child_slot *slot;

	/* A registration without a child is off. */
	slot = children_serve(children, id);
	if (slot == NULL) {
		memset(view, 0, sizeof(*view));
		memcpy(view->phase, "off", 4U);
		return;
	}

	*view = slot->view;
}

/*
 * Tells whether nothing runs and nothing waits.
 */
int
rf_children_idle(
	const struct rf_children *children)
{
	size_t index;

	/* Looks for a slot in use. */
	for (index = 0; index < CHILDREN_SLOTS; index++) {
		if (children->slots[index].use != CHILD_FREE)
			return 0;
	}

	/* Every slot is free. */
	return 1;
}

/*
 * Puts the sockets of the children into fds.
 */
size_t
rf_children_fill_poll(
	struct rf_children *children,
	struct pollfd *fds,
	size_t capacity)
{
	struct child_slot *slot;
	size_t index;
	size_t used;

	/* One entry for each open socket. */
	used = 0U;
	for (index = 0; index < CHILDREN_SLOTS && used < capacity; index++) {
		slot = &children->slots[index];
		if (slot->use == CHILD_FREE || slot->wire == NULL)
			continue;
		fds[used].fd = rf_wire_descriptor(slot->wire);
		fds[used].events = rf_wire_wants(slot->wire);
		fds[used].revents = 0;
		used++;
	}

	/* How many were filled. */
	return used;
}

/*
 * Reads what the children said, takes up those that ended and starts those
 * whose wait is over.
 */
void
rf_children_step(
	struct rf_children *children,
	const struct pollfd *fds,
	size_t count,
	int64_t now_ms,
	int64_t *wake_ms)
{
	struct child_slot *slot;
	size_t index;
	size_t at;
	short revents;
	pid_t ended;
	int descriptor;
	int status;
	int error;

	/* One slot after another. */
	for (index = 0; index < CHILDREN_SLOTS; index++) {
		slot = &children->slots[index];
		if (slot->use == CHILD_FREE)
			continue;

		/* Reads what arrived on its socket. */
		if (slot->wire != NULL) {
			descriptor = rf_wire_descriptor(slot->wire);
			revents = 0;
			for (at = 0; at < count; at++) {
				if (fds[at].fd == descriptor)
					revents = fds[at].revents;
			}

			/* A socket that is closed or broken is closed here. */
			error = rf_wire_step(slot->wire, revents);
			children_read(children, slot);
			if (error != 0) {
				if (error == EPROTO && slot->pid != 0)
					(void)kill(slot->pid, SIGKILL);
				children_drop_wire(slot);
			}
		}

		/* A child that was to end at once and did not is killed. */
		if (slot->pid != 0 && slot->kill_ms != 0) {
			if (now_ms >= slot->kill_ms) {
				slot->kill_ms = 0;
				(void)kill(slot->pid, SIGKILL);
				if (now_ms + CHILDREN_REAP_MS / RF_TIME_DIV < *wake_ms)
					*wake_ms = now_ms + CHILDREN_REAP_MS / RF_TIME_DIV + 1;
			} else if (slot->kill_ms < *wake_ms) {
				*wake_ms = slot->kill_ms;
			}
		}

		/* Takes up a process that ended. */
		if (slot->pid != 0) {
			status = 0;
			ended = waitpid(slot->pid, &status, WNOHANG);
			if (ended == slot->pid || (ended < 0 && errno == ECHILD)) {
				/* What it said before ending is still read. */
				if (slot->wire != NULL) {
					(void)rf_wire_step(slot->wire, POLLIN);
					children_read(children, slot);
					children_drop_wire(slot);
				}

				children_reap(children, slot, status, now_ms);
			} else if (slot->wire == NULL && now_ms + CHILDREN_REAP_MS / RF_TIME_DIV < *wake_ms) {
				/* Its socket closed before it ended; looks again soon. */
				*wake_ms = now_ms + CHILDREN_REAP_MS / RF_TIME_DIV + 1;
			}
		}

		/* Starts again one whose wait is over. */
		if (slot->use == CHILD_SERVE && slot->pid == 0 && slot->restart_ms != 0) {
			if (now_ms >= slot->restart_ms) {
				slot->restart_ms = 0;
				error = children_spawn(children, slot);
				if (error != 0)
					children_fell(children, slot, now_ms);
				children_tell_changed(children, slot->id);
			}
		}

		/* The next step is wanted when a wait is over. */
		if (slot->use == CHILD_SERVE && slot->restart_ms != 0 && slot->restart_ms < *wake_ms)
			*wake_ms = slot->restart_ms;
	}
}

/*
 * Tells every child to end.  Returns 1 when none is left.
 */
int
rf_children_end(
	struct rf_children *children)
{
	struct child_slot *slot;
	size_t index;
	int left;

	/* Nothing starts from now on. */
	children->ending = 1;

	/* Tells each one once; a forgetting is left to finish. */
	left = 0;
	for (index = 0; index < CHILDREN_SLOTS; index++) {
		slot = &children->slots[index];
		if (slot->use == CHILD_FREE)
			continue;

		/* One that only waits is let go of. */
		if (slot->pid == 0) {
			children_off(slot);
			continue;
		}

		left = 1;
		if (slot->use != CHILD_FORGET && slot->stopping == 0) {
			slot->stopping = 1;
			slot->again = 0;
			(void)kill(slot->pid, SIGTERM);
		}
	}

	/* A child is still running. */
	if (left != 0)
		return 0;

	/* Succeeded: none is left. */
	return 1;
}

/*
 * Kills what is left and frees everything.
 */
void
rf_children_close(
	struct rf_children *children)
{
	struct child_slot *slot;
	size_t index;
	int status;
	pid_t ended;

	/* Nothing was made. */
	if (children == NULL)
		return;

	/* A process that did not end in time is killed and taken up. */
	for (index = 0; index < CHILDREN_SLOTS; index++) {
		slot = &children->slots[index];
		if (slot->use == CHILD_FREE)
			continue;
		children_drop_wire(slot);
		if (slot->pid != 0) {
			(void)kill(slot->pid, SIGKILL);
			do {
				ended = waitpid(slot->pid, &status, 0);
			} while (ended < 0 && errno == EINTR);
		}
	}

	/* The registrations in the slots hold no secret. */
	free(children);
}

/* Gives CLOCK_MONOTONIC in milliseconds. */
static int64_t
children_now_ms(
	void)
{
	struct timespec now;
	int64_t milliseconds;

	/* Reads the steady clock. */
	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	milliseconds = (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;

	/* The time. */
	return milliseconds;
}

/* Finds the child of a registration or of a test by its name. */
static struct child_slot *
children_find(
	struct rf_children *children,
	const char *id)
{
	struct child_slot *slot;
	size_t index;
	int same;

	/* Looks at every child that serves or tests. */
	for (index = 0; index < CHILDREN_SLOTS; index++) {
		slot = &children->slots[index];
		if (slot->use != CHILD_SERVE && slot->use != CHILD_TRY)
			continue;
		same = strcmp(slot->id, id);
		if (same == 0)
			return slot;
	}

	/* No child has the name. */
	return NULL;
}

/* Finds the serving child of a registration. */
static struct child_slot *
children_serve(
	struct rf_children *children,
	const char *id)
{
	struct child_slot *slot;

	/* A test never serves. */
	slot = children_find(children, id);
	if (slot == NULL || slot->use != CHILD_SERVE)
		return NULL;

	/* The serving child. */
	return slot;
}

/* Gives a cleared free slot, or NULL. */
static struct child_slot *
children_allocate(
	struct rf_children *children)
{
	struct child_slot *slot;
	size_t index;

	/* The first slot nobody uses. */
	for (index = 0; index < CHILDREN_SLOTS; index++) {
		slot = &children->slots[index];
		if (slot->use == CHILD_FREE) {
			children_free(slot);
			memcpy(slot->view.phase, "off", 4U);
			return slot;
		}
	}

	/* Every slot is in use. */
	return NULL;
}

/* Lets a serving slot go; the registration reads "off" from now on. */
static void
children_off(
	struct child_slot *slot)
{
	/* The socket goes with the slot. */
	children_drop_wire(slot);
	children_free(slot);
}

/* Clears a slot. */
static void
children_free(
	struct child_slot *slot)
{
	/* Every field becomes empty. */
	memset(slot, 0, sizeof(*slot));
	slot->use = CHILD_FREE;
}

/* Starts the process of a slot and sends it its task. */
static int
children_spawn(
	struct rf_children *children,
	struct child_slot *slot)
{
	int descriptors[2];
	int moved;
	int status;
	int error;

	/* A child of an earlier parent that still holds the lock is told to end. */
	if (slot->use == CHILD_SERVE)
		children_end_old(children, slot->id);

	/* The pair of sockets; both ends are closed by any exec but the one below. */
	status = socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, descriptors);
	if (status != 0)
		return errno;

	/* The child's end must not already be 3, or the dup would keep its close-on-exec. */
	if (descriptors[1] == 3) {
		moved = fcntl(descriptors[1], F_DUPFD_CLOEXEC, 4);
		if (moved < 0) {
			error = errno;
			(void)close(descriptors[0]);
			(void)close(descriptors[1]);
			return error;
		}

		(void)close(descriptors[1]);
		descriptors[1] = moved;
	}

	/* The process. */
	error = children_launch(children, slot, descriptors[1]);
	(void)close(descriptors[1]);
	if (error != 0) {
		(void)close(descriptors[0]);
		return error;
	}

	/* The parent's end. */
	error = rf_wire_open(descriptors[0], &slot->wire);
	if (error != 0) {
		(void)close(descriptors[0]);
		(void)kill(slot->pid, SIGKILL);
		(void)waitpid(slot->pid, &status, 0);
		slot->pid = 0;
		return error;
	}

	/* Its task; a child that cannot be told it is not one. */
	error = children_send_start(children, slot);
	if (error != 0) {
		children_drop_wire(slot);
		(void)kill(slot->pid, SIGKILL);
		(void)waitpid(slot->pid, &status, 0);
		slot->pid = 0;
		return error;
	}

	/* The new process is asked nothing yet. */
	slot->kill_ms = 0;
	slot->stopping = 0;
	slot->again = 0;
	slot->started_ms = children_now_ms();
	if (slot->use == CHILD_SERVE) {
		memset(&slot->view, 0, sizeof(slot->view));
		memcpy(slot->view.phase, "connecting", 11U);
	}

	/* Succeeded. */
	return 0;
}

/* Sends SIGTERM to the process that holds a registration's lock, once. */
static void
children_end_old(
	struct rf_children *children,
	const char *id)
{
	char path[PATH_MAX];
	char text[32];
	char *end;
	long pid;
	ssize_t count;
	int written;
	int descriptor;
	int status;

	/* The lock of the registration. */
	written = snprintf(path, sizeof(path), "%s/%s/pid.lock", children->directory, id);
	if (written < 0 || (size_t)written >= sizeof(path))
		return;
	descriptor = open(path, O_RDONLY | O_CLOEXEC);
	if (descriptor < 0)
		return;

	/* A lock nobody holds is free. */
	status = flock(descriptor, LOCK_EX | LOCK_NB);
	if (status == 0) {
		(void)flock(descriptor, LOCK_UN);
		(void)close(descriptor);
		return;
	}

	/* Held: the number in it is the process that holds it. */
	count = read(descriptor, text, sizeof(text) - 1U);
	(void)close(descriptor);
	if (count <= 0)
		return;
	text[count] = '\0';
	errno = 0;
	pid = strtol(text, &end, 10);
	if (errno != 0 || end == text || pid <= 1 || pid == (long)getpid())
		return;
	(void)kill((pid_t)pid, SIGTERM);
}

/* Runs the program with its socket as descriptor 3. */
static int
children_launch(
	struct rf_children *children,
	struct child_slot *slot,
	int descriptor)
{
	posix_spawn_file_actions_t actions;
	char name[] = "remotefilesd";
	char serve[] = "--serve";
	char test[] = "--try";
	char forget[] = "--forget";
	char id[RF_SERVER_ID_SIZE];
	char *arguments[4];
	pid_t pid;
	int error;

	/* The kind of child, and for a serving one its registration. */
	arguments[0] = name;
	arguments[1] = serve;
	arguments[2] = NULL;
	arguments[3] = NULL;
	if (slot->use == CHILD_SERVE) {
		memcpy(id, slot->id, sizeof(id));
		arguments[2] = id;
	} else if (slot->use == CHILD_TRY) {
		arguments[1] = test;
	} else {
		arguments[1] = forget;
	}

	/* Its socket becomes descriptor 3. */
	error = posix_spawn_file_actions_init(&actions);
	if (error != 0)
		return error;
	error = posix_spawn_file_actions_adddup2(&actions, descriptor, 3);
	if (error != 0) {
		(void)posix_spawn_file_actions_destroy(&actions);
		return error;
	}

	/* Runs it with the parent's environment, which holds no password. */
	error = posix_spawn(&pid, children->program, &actions, NULL, arguments, environ);
	(void)posix_spawn_file_actions_destroy(&actions);
	if (error != 0)
		return error;
	slot->pid = pid;

	/* Succeeded. */
	return 0;
}

/* Sends START: what the child is for and what it needs for it. */
static int
children_send_start(
	struct rf_children *children,
	struct child_slot *slot)
{
	struct mj_value *body;
	struct mj_value *server;
	const char *use;
	int error;

	/* The message and the registration in it. */
	body = mj_new(MJ_OBJECT);
	if (body == NULL)
		return ENOMEM;
	server = mj_new(MJ_OBJECT);
	if (server == NULL) {
		mj_free(body);
		return ENOMEM;
	}

	/* The message owns the registration from now on. */
	error = mj_attach(body, "server", server);
	if (error != 0) {
		mj_free(server);
		mj_free(body);
		return error;
	}

	/* The fields, in the order the child reads them. */
	use = "serve";
	if (slot->use == CHILD_TRY)
		use = "test";
	if (slot->use == CHILD_FORGET)
		use = "forget";
	error = rf_registration_to_json(&slot->entry, server);
	if (error == 0)
		error = ol_json_set_text(body, "use", use);
	if (error == 0)
		error = ol_json_set_text(body, "boot", children->boot);
	if (error == 0)
		error = ol_json_set_boolean(body, "answers", slot->answers);
	if (error == 0)
		error = ol_json_set_boolean(body, "forget_folder", slot->forget_folder);
	if (error == 0)
		error = ol_json_set_boolean(body, "forget_secret", slot->forget_secret);

	/* Sends it and writes it at once. */
	if (error == 0)
		error = rf_wire_send(slot->wire, RF_WIRE_START, body, 0);
	mj_free(body);
	if (error != 0)
		return error;
	error = rf_wire_step(slot->wire, 0);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Takes every message that has arrived from a child. */
static void
children_read(
	struct rf_children *children,
	struct child_slot *slot)
{
	unsigned op;
	char *json;
	size_t length;
	int taken;

	/* One after another. */
	while (slot->wire != NULL) {
		json = NULL;
		taken = rf_wire_take(slot->wire, &op, &json, &length);
		if (taken == 0)
			break;
		children_message(children, slot, op, json, length);
		explicit_bzero(json, length);
		free(json);
	}
}

/* Does what one message says. */
static void
children_message(
	struct rf_children *children,
	struct child_slot *slot,
	unsigned op,
	const char *json,
	size_t length)
{
	struct mj_value *body;
	const char *word;
	int different;
	uint64_t token;
	uint64_t number;
	char id[RF_SERVER_ID_SIZE];
	int error;

	/* A child that says something that is not JSON is broken. */
	body = NULL;
	error = ol_json_parse(json, length, &body);
	if (error != 0) {
		if (slot->pid != 0)
			(void)kill(slot->pid, SIGKILL);
		return;
	}

	/* The name is kept, as a call below may change the slot. */
	memcpy(id, slot->id, sizeof(id));

	/* The operation says what the body is. */
	switch (op) {
	case RF_WIRE_STATE:
		if (slot->use == CHILD_SERVE)
			children_state(children, slot, body);
		break;
	case RF_WIRE_QUESTION:
		if (children->calls.question != NULL)
			children->calls.question(children->calls.context, id, body);
		break;
	case RF_WIRE_QUESTION_GONE:
		number = children_number(body, "number");
		children_tell_gone(children, id, (uint32_t)number);
		break;
	case RF_WIRE_RESULT:
		/* A "now" is never answered with open files: that answers an "ask" it took the place of. */
		number = children_number(body, "busy");
		if (slot->awaiting == CHILD_AWAIT_NOW && number != 0U)
			break;
		if (slot->awaiting != CHILD_NO_ANSWER) {
			token = slot->token;
			slot->awaiting = CHILD_NO_ANSWER;

			/*
			 * A serving child that says nothing is open is ending: what is asked
			 * of it from here on waits for it to be gone.
			 */
			word = ol_json_text(body, "error");
			different = word != NULL ? strcmp(word, "") : 1;
			if (slot->use == CHILD_SERVE && different == 0 && number == 0U) {
				slot->stopping = 1;
				slot->again = 0;
				memset(&slot->view, 0, sizeof(slot->view));
				(void)snprintf(slot->view.phase, sizeof(slot->view.phase), "off");
				children_tell_gone(children, id, 0U);
				children_tell_changed(children, id);
			}

			if (children->calls.result != NULL)
				children->calls.result(children->calls.context, id, token, body);
		}
		break;
	default:
		break;
	}

	/* The body is done with. */
	mj_free(body);
}

/* Keeps what a child tells of its connection. */
static void
children_state(
	struct rf_children *children,
	struct child_slot *slot,
	struct mj_value *body)
{
	struct rf_child_view view;
	int mounted;
	int error;
	int same;

	/* Reads every field into a cleared view. */
	memset(&view, 0, sizeof(view));
	children_copy_text(body, "phase", view.phase, sizeof(view.phase));
	children_copy_text(body, "error", view.error, sizeof(view.error));
	children_copy_text(body, "detail", view.detail, sizeof(view.detail));
	mounted = 0;
	error = ol_json_boolean(body, "mounted", &mounted);
	if (error == 0 && mounted != 0)
		children_copy_text(body, "path", view.path, sizeof(view.path));
	view.total = children_number(body, "total");
	view.left = children_number(body, "left");
	view.pending = (uint32_t)children_number(body, "pending");
	view.blocked = (uint32_t)children_number(body, "blocked");

	/* Only a change is told. */
	same = memcmp(&view, &slot->view, sizeof(view));
	if (same == 0)
		return;
	memcpy(&slot->view, &view, sizeof(view));
	children_tell_changed(children, slot->id);
}

/* Copies a text field, cut between characters when it is too long; "" when it is missing. */
static void
children_copy_text(
	struct mj_value *body,
	const char *key,
	char *out,
	size_t size)
{
	const char *text;
	size_t length;

	/* A field that is not there stays empty. */
	text = ol_json_text(body, key);
	if (text == NULL)
		return;

	/* Cuts before the character that would not fit. */
	length = strlen(text);
	if (length >= size) {
		length = size - 1U;
		while (length > 0U && ((unsigned char)text[length] & 0xc0U) == 0x80U)
			length--;
	}

	memcpy(out, text, length);
	out[length] = '\0';
}

/* Reads a number field that is not negative; 0 when it is missing or wrong. */
static uint64_t
children_number(
	struct mj_value *body,
	const char *key)
{
	int64_t number;
	int error;

	/* Reads it. */
	number = 0;
	error = ol_json_integer(body, key, &number);
	if (error != 0 || number < 0)
		return 0U;

	/* The number. */
	return (uint64_t)number;
}

/* Closes the socket of a slot. */
static void
children_drop_wire(
	struct child_slot *slot)
{
	/* A NULL wire is closed already. */
	rf_wire_close(slot->wire);
	slot->wire = NULL;
}

/* Decides what a process that ended means. */
static void
children_reap(
	struct rf_children *children,
	struct child_slot *slot,
	int status,
	int64_t now_ms)
{
	char id[RF_SERVER_ID_SIZE];
	const char *word;
	int clean;
	int use;
	int error;

	/* It ended with 0, as one that was asked to or whose mount was taken away does. */
	clean = 0;
	if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
		clean = 1;
	slot->pid = 0;
	use = slot->use;
	memcpy(id, slot->id, sizeof(id));

	/* A result that was not sent is made up: a clean "now" is done. */
	if (slot->awaiting != CHILD_NO_ANSWER) {
		word = "lost";
		if (slot->awaiting == CHILD_AWAIT_NOW && clean != 0)
			word = "";
		slot->awaiting = CHILD_NO_ANSWER;
		children_answer(children, id, slot->token, word, "");

		/* The parent may have started or forgotten it again while it heard. */
		if (slot->use != use || slot->pid != 0)
			return;
	}

	/* A test and a forgetting are over; a forgetting that failed is told. */
	if (use != CHILD_SERVE) {
		children_free(slot);
		if (use == CHILD_TRY)
			children_tell_gone(children, id, 0U);
		if (use == CHILD_FORGET && clean == 0)
			children_answer(children, id, RF_CHILDREN_FORGET_TOKEN, "forget", "what it left could not be cleared");
		return;
	}

	/* Its questions went with it. */
	children_tell_gone(children, id, 0U);

	/* A removed registration is forgotten now. */
	if (slot->forget_after != 0) {
		error = children_begin_forget(children, slot);
		if (error != 0)
			children_answer(children, id, RF_CHILDREN_FORGET_TOKEN, "forget", strerror(error));
		children_tell_changed(children, id);
		return;
	}

	/* One asked for again while it ended starts afresh. */
	if (slot->again != 0 && children->ending == 0) {
		slot->again = 0;
		slot->stopping = 0;
		slot->failures = 0U;
		error = children_spawn(children, slot);
		if (error != 0)
			children_fell(children, slot, now_ms);
		children_tell_changed(children, id);
		return;
	}

	/* Asked to end, or unmounted by the user: it is off. */
	if (slot->stopping != 0 || clean != 0 || children->ending != 0) {
		children_off(slot);
		children_tell_changed(children, id);
		return;
	}

	/* Else it fell; it is started again after a wait. */
	children_fell(children, slot, now_ms);
	children_tell_changed(children, id);
}

/* Gives a token its result when the child does not send it. */
static void
children_answer(
	struct rf_children *children,
	const char *id,
	uint64_t token,
	const char *word,
	const char *detail)
{
	struct mj_value *body;
	int error;

	/* A parent may not care. */
	if (children->calls.result == NULL)
		return;

	/* The body a child would have sent. */
	body = mj_new(MJ_OBJECT);
	if (body == NULL)
		return;
	error = ol_json_set_text(body, "error", word);
	if (error == 0)
		error = ol_json_set_text(body, "detail", detail);
	if (error == 0)
		error = ol_json_set_integer(body, "busy", 0);
	if (error == 0)
		error = ol_json_set_integer(body, "pending", 0);
	if (error == 0)
		children->calls.result(children->calls.context, id, token, body);
	mj_free(body);
}

/* Sets the wait before a fallen child is started again. */
static void
children_fell(
	struct rf_children *children,
	struct child_slot *slot,
	int64_t now_ms)
{
	int64_t steady_ms;
	int64_t wait_ms;
	unsigned step;

	/* Nothing is started while everything ends. */
	if (children->ending != 0) {
		children_off(slot);
		return;
	}

	/* A run of a minute starts the waits over. */
	steady_ms = CHILDREN_STEADY_MS / RF_TIME_DIV;
	if (slot->started_ms != 0 && now_ms - slot->started_ms >= steady_ms)
		slot->failures = 0U;

	/* The wait grows with each fall. */
	step = slot->failures;
	if (step > 3U)
		step = 3U;
	wait_ms = children_waits_ms[step] / RF_TIME_DIV;
	slot->failures++;
	slot->restart_ms = now_ms + wait_ms;
	slot->started_ms = 0;

	/* Until then it is connecting, the connection lost. */
	memset(&slot->view, 0, sizeof(slot->view));
	memcpy(slot->view.phase, "connecting", 11U);
	memcpy(slot->view.error, "lost", 5U);
}

/* Turns a slot into a forgetting and starts it. */
static int
children_begin_forget(
	struct rf_children *children,
	struct child_slot *slot)
{
	int error;

	/* Nothing is started while everything ends. */
	if (children->ending != 0) {
		children_off(slot);
		return ECANCELED;
	}

	/* The slot forgets and serves no longer. */
	children_drop_wire(slot);
	slot->use = CHILD_FORGET;
	slot->awaiting = CHILD_NO_ANSWER;
	slot->forget_after = 0;
	slot->restart_ms = 0;
	slot->answers = 0;
	error = children_spawn(children, slot);
	if (error != 0) {
		children_free(slot);
		return error;
	}

	/* Succeeded. */
	return 0;
}

/* Sends DISCONNECT with how it is to be done. */
static int
children_disconnect_send(
	struct child_slot *slot,
	const char *how)
{
	struct mj_value *body;
	int now;
	int error;

	/* A child told to end at once has a time to do it in. */
	now = strcmp(how, "now");
	if (now == 0 && slot->kill_ms == 0)
		slot->kill_ms = children_now_ms() + RF_KILL_MS;

	/* A closed socket has a child that is ending anyway. */
	if (slot->wire == NULL)
		return 0;

	/* The message. */
	body = mj_new(MJ_OBJECT);
	if (body == NULL)
		return ENOMEM;
	error = ol_json_set_text(body, "how", how);
	if (error == 0)
		error = rf_wire_send(slot->wire, RF_WIRE_DISCONNECT, body, 0);
	mj_free(body);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Tells the parent that a registration's view changed. */
static void
children_tell_changed(
	struct rf_children *children,
	const char *id)
{
	/* A parent may not care. */
	if (children->calls.changed != NULL)
		children->calls.changed(children->calls.context, id);
}

/* Tells the parent that a question of a child is gone. */
static void
children_tell_gone(
	struct rf_children *children,
	const char *id,
	uint32_t number)
{
	/* A parent may not care. */
	if (children->calls.question_gone != NULL)
		children->calls.question_gone(children->calls.context, id, number);
}
