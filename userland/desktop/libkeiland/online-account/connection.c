/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The thread that holds one handle's connection to the account daemon.
 *
 * It writes the requests the calls queued, reads the daemon's frames into
 * answers, and keeps the connection: a lost one is told once with LOST, every
 * request waiting on it is dropped, and it is made again after 1, 2, 4, ...
 * up to 60 seconds.  A request that waits 5 seconds while there is no
 * connection ends with FAILED.  After a loss, or a list that ended so, the
 * next connection tells with CHANGED to list again.  A frame that is not a
 * possible answer loses the connection, so that no request waits for ever.
 */

#include "connection.h"

#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

/* The environment variable that names another socket, and its longest path. */
#define ONLINE_SOCKET_VARIABLE	"KL_ACCOUNTD_SOCKET"
#define ONLINE_SOCKET_MAX	100U

/* How long a request waits while there is no connection, in milliseconds. */
#define ONLINE_WAIT_MS		5000

/* The longest wait between two tries to connect, in seconds. */
#define ONLINE_DELAY_MAX	60U

/* The shortest wait of the loop when something is already due, in milliseconds. */
#define ONLINE_SOON_MS		10

static int peer_uid(int descriptor, uid_t *uid);
static int link_closing(struct kl_online_accounts *accounts);
static void link_push(struct kl_online_accounts *accounts, struct keiui_online_block *block);
static void link_forget_changed(struct kl_online_accounts *accounts);
static void link_changed(struct kl_online_accounts *accounts);
static void link_expire(struct kl_online_accounts *accounts, int64_t now);
static void slot_clear(struct keiui_online_slot *slot);
static void link_try(struct kl_online_accounts *accounts, int64_t now);
static void link_later(struct kl_online_accounts *accounts, int64_t now);
static void link_fill(struct kl_online_accounts *accounts);
static void link_fill_cancel(struct kl_online_accounts *accounts);
static int link_timeout(struct kl_online_accounts *accounts, int64_t now);
static void link_wait(struct kl_online_accounts *accounts, int64_t now);
static void link_write(struct kl_online_accounts *accounts);
static void link_output_free(struct kl_online_accounts *accounts);
static void link_read(struct kl_online_accounts *accounts);
static int link_frame(struct kl_online_accounts *accounts, const struct acp_header *header, const unsigned char *body);
static void link_drop(struct kl_online_accounts *accounts);

/*
 * Reads the monotonic clock in milliseconds.
 */
int64_t
keiui_online_now(void)
{
	struct timespec time_now;

	/* The clock that only goes forward. */
	(void)clock_gettime(CLOCK_MONOTONIC, &time_now);

	/* Its time in milliseconds. */
	return (int64_t)time_now.tv_sec * 1000 + time_now.tv_nsec / 1000000;
}

/*
 * Finds the path of the daemon's socket.
 */
void
keiui_online_socket_path(
	char *path,
	size_t size,
	int *overridden)
{
	const char *named;
	uid_t real;
	uid_t effective;
	size_t length;

	/* The system's socket unless the variable names a usable one. */
	*overridden = 0;
	named = getenv(ONLINE_SOCKET_VARIABLE);

	/* A program running as another user takes no path from its environment. */
	real = getuid();
	effective = geteuid();
	if (real != effective)
		named = NULL;

	/* An absolute path that fits a socket address. */
	length = 0;
	if (named != NULL)
		length = strlen(named);
	if (length != 0 && length <= ONLINE_SOCKET_MAX && named[0] == '/' && length < size) {
		memcpy(path, named, length + 1U);
		*overridden = 1;
		return;
	}

	/* The system's socket. */
	(void)strncpy(path, ACP_SOCKET_PATH, size - 1U);
	path[size - 1U] = '\0';
}

/*
 * Tells whether this system has no account daemon.
 */
int
keiui_online_missing(
	const char *path,
	int overridden)
{
	int status;

	/* A socket named by the variable is waited for. */
	if (overridden)
		return 0;

	/* The socket is there. */
	status = access(path, F_OK);
	if (status == 0)
		return 0;

	/* The program that would make it is there. */
	status = access(KEIUI_ONLINE_DAEMON, F_OK);
	if (status == 0)
		return 0;

	/* Neither: the system has no online accounts. */
	return 1;
}

/*
 * Connects to the daemon's socket without blocking and checks the peer's user.
 */
int
keiui_online_connect(
	const char *path,
	int overridden,
	int *descriptor)
{
	struct sockaddr_un address;
	size_t length;
	uid_t peer;
	uid_t effective;
	int opened;
	int status;
	int allowed;
	int error;

	/* Nothing connected yet. */
	*descriptor = -1;

	/* The address. */
	length = strlen(path);
	if (length >= sizeof(address.sun_path))
		return ENAMETOOLONG;
	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	memcpy(address.sun_path, path, length + 1U);

	/* A socket that blocks no call and passes to no child. */
	opened = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	if (opened < 0)
		return errno;

	/* A local connection is made or refused at once (EAGAIN: its backlog is full). */
	status = connect(opened, (const struct sockaddr *)&address, (socklen_t)(offsetof(struct sockaddr_un, sun_path) + length + 1U));
	if (status != 0) {
		error = errno;
		(void)close(opened);
		return error;
	}

	/* Reads the listening peer's effective user before sending any bytes. */
	peer = (uid_t)-1;
	error = peer_uid(opened, &peer);
	if (error != 0) {
		(void)close(opened);
		return error;
	}

	/* Accepts root, and the caller's own effective user on an overridden socket. */
	allowed = 0;
	if (peer == 0) {
		allowed = 1;
	} else if (overridden != 0) {
		effective = geteuid();
		if (peer == effective)
			allowed = 1;
	}

	/* Closes the socket when the listening peer is not allowed. */
	if (!allowed) {
		(void)close(opened);
		return EPERM;
	}

	/* Succeeded: the caller owns the connection. */
	*descriptor = opened;
	return 0;
}

/*
 * Serves one handle's connection until the handle closes.
 */
void *
keiui_online_run(
	void *argument)
{
	struct kl_online_accounts *accounts;
	int64_t now;
	int closing;

	/* The handle the thread serves. */
	accounts = argument;
	keiui_thread_name("kl-accounts");

	/* Ends the due requests, connects, queues a frame and waits, until closing. */
	for (;;) {
		closing = link_closing(accounts);
		if (closing)
			break;
		now = keiui_online_now();
		link_expire(accounts, now);

		/* A connection is tried again when its time has come. */
		if (accounts->descriptor < 0 && now >= accounts->retry_at)
			link_try(accounts, now);
		link_fill(accounts);
		link_wait(accounts, now);
	}

	/* The connection and what was being written go with the handle. */
	if (accounts->descriptor >= 0)
		(void)close(accounts->descriptor);
	accounts->descriptor = -1;
	link_output_free(accounts);

	/* Ended. */
	return NULL;
}

/* Reports the effective user at the other end of a connected socket; 0 or an errno value. */
static int
peer_uid(
	int descriptor,
	uid_t *uid)
{
#ifdef __linux__
	struct ucred credentials;
	socklen_t size;
	int status;
	int error;

	/* Linux host tests query peer credentials through SO_PEERCRED. */
	size = sizeof(credentials);
	status = getsockopt(descriptor, SOL_SOCKET, SO_PEERCRED, &credentials, &size);
	if (status != 0) {
		error = errno;
		if (error == 0)
			error = EIO;
		return error;
	}

	/* Succeeded: reports the peer's effective user. */
	*uid = credentials.uid;
	return 0;
#else
	gid_t gid;
	int status;
	int error;

	/* Queries the peer's effective user recorded by the kernel. */
	status = getpeereid(descriptor, uid, &gid);
	if (status != 0) {
		error = errno;
		if (error == 0)
			error = EIO;
		return error;
	}

	/* Succeeded: reports the peer's effective user. */
	return 0;
#endif
}

/* Tells whether the handle is closing. */
static int
link_closing(
	struct kl_online_accounts *accounts)
{
	int closing;

	/* Reads the flag kl_online_accounts_close sets. */
	keiui_lock_take(&accounts->lock);

	closing = accounts->closing;

	keiui_lock_give(&accounts->lock);

	/* The flag. */
	return closing;
}

/*
 * Puts an answer at the end of the queue and, when the queue was empty, wakes
 * the program.  notify is called without the lock.
 */
static void
link_push(
	struct kl_online_accounts *accounts,
	struct keiui_online_block *block)
{
	int was_empty;

	/* The time a token's remaining life is counted from. */
	block->received = keiui_online_now();

	/* Appends the answer. */
	keiui_lock_take(&accounts->lock);

	was_empty = 0;
	if (accounts->head == NULL)
		was_empty = 1;

	/* A lost connection makes a CHANGED not yet taken stale; one may follow it. */
	if (block->answer.kind == KL_ONLINE_ANSWER_LOST)
		link_forget_changed(accounts);

	/* The queue's end. */
	block->next = NULL;
	if (accounts->head == NULL) {
		accounts->head = block;
	} else {
		accounts->tail->next = block;
	}

	accounts->tail = block;
	if (block->answer.kind == KL_ONLINE_ANSWER_CHANGED)
		accounts->changed_queued = 1;

	keiui_lock_give(&accounts->lock);

	/* Only the change from empty wakes the program. */
	if (!was_empty)
		return;
	keiui_wake_ring(&accounts->ready);
	if (accounts->notify != NULL)
		accounts->notify(accounts->context);
}

/* Takes the CHANGED out of the queue (the lock is held). */
static void
link_forget_changed(
	struct kl_online_accounts *accounts)
{
	struct keiui_online_block *block;
	struct keiui_online_block *previous;
	struct keiui_online_block *next;

	/* Walks the queue, unlinking each CHANGED. */
	previous = NULL;
	for (block = accounts->head;
	     block != NULL;
	     block = next) {
		next = block->next;
		if (block->answer.kind != KL_ONLINE_ANSWER_CHANGED) {
			previous = block;
			continue;
		}

		if (previous == NULL) {
			accounts->head = next;
		} else {
			previous->next = next;
		}

		if (accounts->tail == block)
			accounts->tail = previous;
		keiui_online_answer_discard(block);
	}

	accounts->changed_queued = 0;
}

/* Queues a CHANGED unless one waits to be taken or nothing was ever listed. */
static void
link_changed(
	struct kl_online_accounts *accounts)
{
	struct keiui_online_block *block;
	int wanted;

	/* Whether the program is owed one. */
	keiui_lock_take(&accounts->lock);

	wanted = 0;
	if (accounts->listed && !accounts->changed_queued)
		wanted = 1;

	keiui_lock_give(&accounts->lock);

	/* None is owed. */
	if (!wanted)
		return;

	/* The notice; without memory the next change tells again. */
	block = keiui_online_answer_make(0, KL_ONLINE_ANSWER_CHANGED, KL_ONLINE_OK);
	if (block == NULL)
		return;
	link_push(accounts, block);
}

/*
 * Ends the requests not sent yet that are due: cancelled ones, and, without a
 * connection, those that have waited too long.
 */
static void
link_expire(
	struct kl_online_accounts *accounts,
	int64_t now)
{
	struct keiui_online_slot *slot;
	struct keiui_online_block *block;
	unsigned result;
	size_t i;
	int due;

	/* Each slot in turn; its answer is queued without the lock. */
	for (i = 0; i < KEIUI_ONLINE_PENDING_MAX; i++) {
		block = NULL;
		keiui_lock_take(&accounts->lock);

		slot = &accounts->slots[i];
		due = 0;
		result = KL_ONLINE_FAILED;
		if (slot->number != 0 && !slot->sent) {
			if (slot->cancel_wanted) {
				due = 1;
				result = KL_ONLINE_CANCELLED;
			} else if (accounts->descriptor < 0 && now - slot->queued >= ONLINE_WAIT_MS) {
				due = 1;

				/* The program is told when listing can work again. */
				if (slot->op == ACP_OP_LIST)
					accounts->owes_changed = 1;
			}
		}

		/* The slot is freed only with its answer made. */
		if (due) {
			block = keiui_online_answer_make(slot->number, keiui_online_answer_kind(slot->op), result);
			if (block != NULL)
				slot_clear(slot);
		}

		keiui_lock_give(&accounts->lock);

		if (block != NULL)
			link_push(accounts, block);
	}
}

/* Frees a slot and wipes the frame it still holds. */
static void
slot_clear(
	struct keiui_online_slot *slot)
{
	/* The frame may hold a password. */
	if (slot->frame != NULL) {
		explicit_bzero(slot->frame, slot->length);
		free(slot->frame);
	}

	memset(slot, 0, sizeof(*slot));
}

/* Tries to connect; on a connection that is owed, tells the program to list again. */
static void
link_try(
	struct kl_online_accounts *accounts,
	int64_t now)
{
	int descriptor;
	int error;
	int again;

	/* A failed try waits longer for the next. */
	error = keiui_online_connect(accounts->path, accounts->overridden, &descriptor);
	if (error != 0) {
		link_later(accounts, now);
		return;
	}

	/* The new connection has said nothing yet. */
	accounts->descriptor = descriptor;
	accounts->input_length = 0;
	accounts->heard = 0;
	accounts->connected_at = now;

	/* After a loss or a failed list, the program lists again. */
	again = accounts->owes_changed;
	accounts->owes_changed = 0;
	if (again)
		link_changed(accounts);
}

/* Sets the time of the next try, twice as far off each time, up to a minute. */
static void
link_later(
	struct kl_online_accounts *accounts,
	int64_t now)
{
	/* The wait this time. */
	accounts->retry_at = now + (int64_t)accounts->delay * 1000;

	/* The next one. */
	accounts->delay *= 2U;
	if (accounts->delay > ONLINE_DELAY_MAX)
		accounts->delay = ONLINE_DELAY_MAX;
}

/* Hands the next frame to the socket: a cancel, or the oldest request not sent. */
static void
link_fill(
	struct kl_online_accounts *accounts)
{
	struct keiui_online_slot *slot;
	struct keiui_online_slot *oldest;
	size_t i;

	/* One frame is written at a time, on a connection. */
	if (accounts->descriptor < 0 || accounts->output != NULL)
		return;

	/* A request to be cancelled goes first. */
	link_fill_cancel(accounts);
	if (accounts->output != NULL)
		return;

	/* The oldest request not sent. */
	keiui_lock_take(&accounts->lock);

	oldest = NULL;
	for (i = 0; i < KEIUI_ONLINE_PENDING_MAX; i++) {
		slot = &accounts->slots[i];
		if (slot->number == 0 || slot->sent || slot->cancel_wanted)
			continue;
		if (oldest == NULL || slot->order < oldest->order)
			oldest = slot;
	}

	/* The frame passes to the connection. */
	if (oldest != NULL) {
		accounts->output = oldest->frame;
		accounts->output_length = oldest->length;
		accounts->output_offset = 0;
		oldest->frame = NULL;
		oldest->sent = 1;
	}

	keiui_lock_give(&accounts->lock);
}

/* Writes a CANCEL for a sent request that is to be cancelled. */
static void
link_fill_cancel(
	struct kl_online_accounts *accounts)
{
	struct keiui_online_slot *slot;
	unsigned char *frame;
	struct acp_writer writer;
	size_t i;

	/* The first such request. */
	keiui_lock_take(&accounts->lock);

	for (i = 0; i < KEIUI_ONLINE_PENDING_MAX; i++) {
		slot = &accounts->slots[i];
		if (slot->number == 0 || !slot->sent || !slot->cancel_wanted || slot->cancel_sent)
			continue;

		/* A frame with no items; without memory it is tried again later. */
		frame = malloc(ACP_HEADER_SIZE);
		if (frame == NULL)
			break;
		acp_begin(&writer, frame, ACP_HEADER_SIZE, ACP_OP_CANCEL, slot->number);
		accounts->output = frame;
		accounts->output_length = acp_end(&writer);
		accounts->output_offset = 0;
		slot->cancel_sent = 1;
		break;
	}

	keiui_lock_give(&accounts->lock);
}

/* How long the loop may sleep: until the next try or the next request is due. */
static int
link_timeout(
	struct kl_online_accounts *accounts,
	int64_t now)
{
	const struct keiui_online_slot *slot;
	int64_t due;
	int64_t left;
	size_t i;

	/* A connection waits only on its socket and the calls. */
	if (accounts->descriptor >= 0)
		return -1;

	/* The next try. */
	due = accounts->retry_at;

	/* A request that would end before it. */
	keiui_lock_take(&accounts->lock);

	for (i = 0; i < KEIUI_ONLINE_PENDING_MAX; i++) {
		slot = &accounts->slots[i];
		if (slot->number == 0 || slot->sent)
			continue;
		if (slot->queued + ONLINE_WAIT_MS < due)
			due = slot->queued + ONLINE_WAIT_MS;
	}

	keiui_lock_give(&accounts->lock);

	/* What is left until then. */
	left = due - now;
	if (left < ONLINE_SOON_MS)
		left = ONLINE_SOON_MS;
	if (left > INT_MAX)
		left = INT_MAX;

	/* Milliseconds. */
	return (int)left;
}

/* Sleeps until a call, the socket or a time, and serves the socket. */
static void
link_wait(
	struct kl_online_accounts *accounts,
	int64_t now)
{
	struct pollfd waited[2];
	nfds_t count;
	int timeout;
	int status;

	/* The calls' wake, and the connection when there is one. */
	waited[0].fd = keiui_wake_descriptor(&accounts->kick);
	waited[0].events = POLLIN;
	waited[0].revents = 0;
	waited[1].fd = accounts->descriptor;
	waited[1].events = POLLIN;
	waited[1].revents = 0;
	count = 1;
	if (accounts->descriptor >= 0) {
		count = 2;
		if (accounts->output != NULL)
			waited[1].events |= POLLOUT;
	}

	/* Sleeps. */
	timeout = link_timeout(accounts, now);
	status = poll(waited, count, timeout);
	if (status <= 0)
		return;

	/* A call woke the thread: the loop looks at the slots again. */
	if (waited[0].revents != 0)
		keiui_wake_clear(&accounts->kick);

	/* Writing, then reading; an end or an error is met by the read. */
	if (count == 2 && (waited[1].revents & POLLOUT) != 0)
		link_write(accounts);
	if (count == 2 && accounts->descriptor >= 0 && (waited[1].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) != 0)
		link_read(accounts);
}

/* Writes what the socket takes of the frame. */
static void
link_write(
	struct kl_online_accounts *accounts)
{
	ssize_t written;

	/* As much as goes. */
	written = send(accounts->descriptor, accounts->output + accounts->output_offset,
		       accounts->output_length - accounts->output_offset, MSG_NOSIGNAL);
	if (written < 0) {
		if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
			return;
		link_drop(accounts);
		return;
	}

	/* The whole frame is gone. */
	accounts->output_offset += (size_t)written;
	if (accounts->output_offset >= accounts->output_length)
		link_output_free(accounts);
}

/* Wipes and frees the frame being written. */
static void
link_output_free(
	struct kl_online_accounts *accounts)
{
	/* The frame may hold a password. */
	if (accounts->output != NULL) {
		explicit_bzero(accounts->output, accounts->output_length);
		free(accounts->output);
	}

	accounts->output = NULL;
	accounts->output_length = 0;
	accounts->output_offset = 0;
}

/* Reads from the socket and takes each whole frame. */
static void
link_read(
	struct kl_online_accounts *accounts)
{
	struct acp_header header;
	ssize_t got;
	size_t taken;
	int error;

	/* What has come; an end of file or an error loses the connection. */
	got = read(accounts->descriptor, accounts->input + accounts->input_length, ACP_FRAME_MAX - accounts->input_length);
	if (got < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
		return;
	if (got <= 0) {
		link_drop(accounts);
		return;
	}

	accounts->input_length += (size_t)got;

	/* Each frame that is whole. */
	for (;;) {
		if (accounts->input_length < ACP_HEADER_SIZE)
			break;
		error = acp_header_read(accounts->input, &header);
		if (error != 0) {
			link_drop(accounts);
			return;
		}

		taken = header.length;
		if (accounts->input_length < taken)
			break;
		error = link_frame(accounts, &header, accounts->input + ACP_HEADER_SIZE);
		if (error != 0) {
			link_drop(accounts);
			return;
		}

		/* The rest moves to the front; what was taken is wiped. */
		memmove(accounts->input, accounts->input + taken, accounts->input_length - taken);
		accounts->input_length -= taken;
		explicit_bzero(accounts->input + accounts->input_length, taken);
	}
}

/*
 * Takes one frame.  Returns 0, or an errno when the connection cannot go on:
 * a frame that is not a possible one, or no memory for its answer.
 */
static int
link_frame(
	struct kl_online_accounts *accounts,
	const struct acp_header *header,
	const unsigned char *body)
{
	struct keiui_online_slot *slot;
	struct keiui_online_block *block;
	uint16_t asked;
	size_t length;
	size_t i;
	int error;

	/* The frame's items. */
	length = header->length - ACP_HEADER_SIZE;
	error = acp_check(header->op, body, length);
	if (error != 0)
		return error;
	accounts->heard = 1;

	/* A change is not the answer to a request. */
	if (header->op == ACP_OP_CHANGED) {
		link_changed(accounts);
		return 0;
	}

	/* The request the frame answers; an answer to none is dropped. */
	keiui_lock_take(&accounts->lock);

	slot = NULL;
	asked = 0;
	for (i = 0; i < KEIUI_ONLINE_PENDING_MAX; i++) {
		if (accounts->slots[i].number != header->request || !accounts->slots[i].sent)
			continue;
		slot = &accounts->slots[i];
		asked = slot->op;
		break;
	}

	keiui_lock_give(&accounts->lock);

	if (slot == NULL || header->request == 0)
		return 0;

	/* The answer; only this thread frees slots, so the slot is still the request's. */
	error = keiui_online_answer_read(header->op, asked, header->request, body, length, &block);
	if (error != 0)
		return error;

	/* Every frame but OPEN ends the request. */
	if (header->op != ACP_OP_OPEN) {
		keiui_lock_take(&accounts->lock);

		slot_clear(slot);

		keiui_lock_give(&accounts->lock);
	}

	link_push(accounts, block);

	/* Succeeded. */
	return 0;
}

/* Gives up the connection: the waiting requests are dropped and LOST is told. */
static void
link_drop(
	struct kl_online_accounts *accounts)
{
	struct keiui_online_block *block;
	int64_t now;
	size_t i;

	/* The socket, and everything read or being written. */
	(void)close(accounts->descriptor);
	accounts->descriptor = -1;
	explicit_bzero(accounts->input, ACP_FRAME_MAX);
	accounts->input_length = 0;
	link_output_free(accounts);
	accounts->owes_changed = 1;

	/* Every request open goes with the connection. */
	keiui_lock_take(&accounts->lock);

	for (i = 0; i < KEIUI_ONLINE_PENDING_MAX; i++)
		slot_clear(&accounts->slots[i]);

	keiui_lock_give(&accounts->lock);

	/* One notice. */
	block = keiui_online_answer_make(0, KL_ONLINE_ANSWER_LOST, KL_ONLINE_OK);
	if (block != NULL)
		link_push(accounts, block);

	/* A connection that worked is tried again soon; one that said nothing waits longer each time. */
	now = keiui_online_now();
	if (accounts->heard || now - accounts->connected_at >= ONLINE_WAIT_MS)
		accounts->delay = 1U;
	link_later(accounts, now);
}
