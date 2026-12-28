/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The calls of <keiland/keiland_online_account.h>.
 *
 * Each handle has its own thread (connection.c) that holds the connection to
 * the account daemon.  A call checks its arguments, puts the request's frame
 * in a free slot and wakes that thread; the answers come back in a queue the
 * program takes them from.
 */

#include "connection.h"

#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* The largest structure size the program may claim; larger is not believed. */
#define ONLINE_STRUCT_MAX	4096U

/*
 * The room a request's frame is built in: the longest is a sign-in, with a
 * password of 8192 bytes, a page, an address and an id.
 */
#define ONLINE_FRAME_ROOM	9216U

static int copy_struct(void *known, size_t room, const void *given);
static int check_text(const char *text, size_t most);
static void handle_free(struct kl_online_accounts *accounts);
static int enqueue(struct kl_online_accounts *accounts, uint16_t op, const unsigned char *frame, size_t length, uint32_t *request);
static int finish(struct kl_online_accounts *accounts, uint16_t op, struct acp_writer *writer, uint32_t *request);
static void put32(unsigned char *bytes, uint32_t value);

/*
 * Opens a handle to the user's online accounts.
 */
int
kl_online_accounts_open(
	const struct kl_online_accounts_options *options,
	struct kl_online_accounts **accounts)
{
	struct kl_online_accounts_options known;
	struct kl_online_accounts *made;
	int overridden;
	int missing;
	int error;

	/* Nothing made yet. */
	if (accounts == NULL)
		return EINVAL;
	*accounts = NULL;

	/* The options the program knows about. */
	error = copy_struct(&known, sizeof(known), options);
	if (error != 0)
		return error;

	/* The handle. */
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->descriptor = -1;
	made->ready.ends[0] = -1;
	made->ready.ends[1] = -1;
	made->kick.ends[0] = -1;
	made->kick.ends[1] = -1;
	made->notify = known.notify;
	made->context = known.context;
	made->next_number = 1;
	made->delay = 1;

	/* Where the daemon is, and whether the system has one at all. */
	keiui_online_socket_path(made->path, sizeof(made->path), &overridden);
	missing = keiui_online_missing(made->path, overridden);
	if (missing) {
		free(made);
		return ENOTSUP;
	}

	/* The room the daemon's frames are read into. */
	made->input = malloc(ACP_FRAME_MAX);
	if (made->input == NULL) {
		free(made);
		return ENOMEM;
	}

	/* The lock, then the two wakes. */
	error = keiui_lock_open(&made->lock);
	if (error != 0) {
		free(made->input);
		free(made);
		return error;
	}

	error = keiui_wake_open(&made->ready);
	if (error == 0)
		error = keiui_wake_open(&made->kick);
	if (error != 0) {
		handle_free(made);
		return error;
	}

	/* The thread that serves the connection. */
	error = keiui_thread_start_joined(keiui_online_run, made, &made->thread);
	if (error != 0) {
		handle_free(made);
		return error;
	}

	/* Succeeded: the handle is the caller's until it closes it. */
	*accounts = made;
	return 0;
}

/*
 * Stops the thread, wipes every queued answer and request, and frees the
 * handle.
 */
void
kl_online_accounts_close(
	struct kl_online_accounts *accounts)
{
	/* Nothing to close. */
	if (accounts == NULL)
		return;

	/* The thread ends; after this nothing calls notify. */
	keiui_lock_take(&accounts->lock);

	accounts->closing = 1;

	keiui_lock_give(&accounts->lock);

	keiui_wake_ring(&accounts->kick);
	keiui_thread_join(accounts->thread);

	/* The handle's memory. */
	handle_free(accounts);
}

/*
 * Asks for the accounts used for any of uses.
 */
int
kl_online_accounts_list(
	struct kl_online_accounts *accounts,
	unsigned uses,
	uint32_t *request)
{
	unsigned char frame[ONLINE_FRAME_ROOM];
	struct acp_writer writer;
	int error;

	/* A handle, a place for the number and known uses. */
	if (accounts == NULL || request == NULL || (uses & ~ACP_USES_MASK) != 0U)
		return EINVAL;

	/* The frame. */
	acp_begin(&writer, frame, sizeof(frame), ACP_OP_LIST, 0);
	acp_put_u32(&writer, ACP_TAG_USES, uses);
	error = finish(accounts, ACP_OP_LIST, &writer, request);
	if (error != 0)
		return error;

	/* Changes are told from now on. */
	keiui_lock_take(&accounts->lock);

	accounts->listed = 1;

	keiui_lock_give(&accounts->lock);

	/* Succeeded: the answer comes later. */
	return 0;
}

/*
 * Asks for a token, or the password, of an account for one use.
 */
int
kl_online_accounts_token(
	struct kl_online_accounts *accounts,
	const char *id,
	unsigned use,
	uint64_t rejected,
	uint32_t *request)
{
	unsigned char frame[ONLINE_FRAME_ROOM];
	struct acp_writer writer;
	int error;

	/* A handle, an account and a place for the number. */
	if (accounts == NULL || id == NULL || request == NULL)
		return EINVAL;

	/* The frame; the account's id and the one use are checked with it. */
	acp_begin(&writer, frame, sizeof(frame), ACP_OP_TOKEN, 0);
	acp_put_text(&writer, ACP_TAG_ID, id);
	acp_put_u32(&writer, ACP_TAG_USES, use);
	acp_put_u64(&writer, ACP_TAG_SERIAL, rejected);
	error = finish(accounts, ACP_OP_TOKEN, &writer, request);
	if (error != 0)
		return error;

	/* Succeeded: the answer comes later. */
	return 0;
}

/*
 * Takes the next answer, if one is ready.
 */
int
kl_online_accounts_take(
	struct kl_online_accounts *accounts,
	struct kl_online_answer **answer)
{
	struct keiui_online_block *block;
	int64_t elapsed;

	/* Nothing handed out yet. */
	if (answer == NULL)
		return 0;
	*answer = NULL;
	if (accounts == NULL)
		return 0;

	/* The oldest answer. */
	keiui_lock_take(&accounts->lock);

	block = accounts->head;
	if (block != NULL) {
		accounts->head = block->next;
		if (accounts->head == NULL)
			accounts->tail = NULL;
		if (block->answer.kind == KL_ONLINE_ANSWER_CHANGED)
			accounts->changed_queued = 0;
	}

	keiui_lock_give(&accounts->lock);

	/* None is ready. */
	if (block == NULL)
		return 0;

	/* A token's life left is counted from when it arrived. */
	if (block->answer.kind == KL_ONLINE_ANSWER_TOKEN && block->answer.valid != 0U) {
		elapsed = (keiui_online_now() - block->received) / 1000;
		if (elapsed >= (int64_t)block->answer.valid) {
			block->answer.valid = 0;
		} else {
			block->answer.valid -= (uint32_t)elapsed;
		}
	}

	/* Succeeded: the caller frees it. */
	*answer = &block->answer;
	return 1;
}

/*
 * Wipes and frees an answer.
 */
void
kl_online_answer_free(
	struct kl_online_answer *answer)
{
	struct keiui_online_block *block;

	/* Nothing to free. */
	if (answer == NULL)
		return;

	/* The block the answer is in. */
	block = (struct keiui_online_block *)(void *)((char *)answer - offsetof(struct keiui_online_block, answer));
	keiui_online_answer_discard(block);
}

/*
 * Waits until an answer can be taken.
 */
int
kl_online_accounts_wait(
	struct kl_online_accounts *accounts,
	uint32_t timeout_ms)
{
	struct pollfd waited;
	int64_t deadline;
	int64_t left;
	int ready;

	/* A handle. */
	if (accounts == NULL)
		return EINVAL;

	/* Until when. */
	deadline = keiui_online_now() + (int64_t)timeout_ms;

	/* Sleeps on the wake until the queue holds something or the time is out. */
	for (;;) {
		/* The wake is cleared only while the queue is empty, so no ring is lost. */
		keiui_lock_take(&accounts->lock);

		ready = 0;
		if (accounts->head != NULL) {
			ready = 1;
		} else {
			keiui_wake_clear(&accounts->ready);
		}

		keiui_lock_give(&accounts->lock);

		if (ready)
			break;

		/* What is left of the wait. */
		left = deadline - keiui_online_now();
		if (left <= 0)
			return ETIMEDOUT;
		if (left > INT_MAX)
			left = INT_MAX;

		/* A ring, a signal or the end of the time: each is looked at again. */
		waited.fd = keiui_wake_descriptor(&accounts->ready);
		waited.events = POLLIN;
		waited.revents = 0;
		(void)poll(&waited, 1, (int)left);
	}

	/* Succeeded: an answer can be taken. */
	return 0;
}

/*
 * Starts adding an account, or signing in to one again.
 */
int
kl_online_accounts_sign_in(
	struct kl_online_accounts *accounts,
	const struct kl_online_sign_in *sign_in,
	uint32_t *request)
{
	struct kl_online_sign_in known;
	unsigned char frame[ONLINE_FRAME_ROOM];
	struct acp_writer writer;
	size_t length;
	int error;

	/* A handle and a place for the number. */
	if (accounts == NULL || request == NULL)
		return EINVAL;

	/* The members the program knows about. */
	error = copy_struct(&known, sizeof(known), sign_in);
	if (error != 0)
		return error;

	/* A password is UTF-8 without control characters, and not empty. */
	if (known.password != NULL) {
		error = check_text(known.password, ACP_NAMED_SECRET_MAX);
		if (error != 0)
			return error;
	}

	/* The frame; the other members are checked with it. */
	acp_begin(&writer, frame, sizeof(frame), ACP_OP_SIGN_IN, 0);
	acp_put_u32(&writer, ACP_TAG_SERVICE, known.service);
	acp_put_u32(&writer, ACP_TAG_USES, known.uses);
	if (known.id != NULL)
		acp_put_text(&writer, ACP_TAG_ID, known.id);
	if (known.page != NULL)
		acp_put_text(&writer, ACP_TAG_PAGE, known.page);
	if (known.address != NULL)
		acp_put_text(&writer, ACP_TAG_ADDRESS, known.address);
	if (known.password != NULL) {
		length = strlen(known.password);
		acp_put_bytes(&writer, ACP_TAG_SECRET, known.password, length);
	}

	error = finish(accounts, ACP_OP_SIGN_IN, &writer, request);

	/* The frame held the password. */
	explicit_bzero(frame, sizeof(frame));
	if (error != 0)
		return error;

	/* Succeeded: OPEN, then END, come later. */
	return 0;
}

/*
 * Asks for a waiting request to end as cancelled.
 */
int
kl_online_accounts_cancel(
	struct kl_online_accounts *accounts,
	uint32_t request)
{
	size_t i;

	/* A handle and a number a request can have. */
	if (accounts == NULL || request == 0U)
		return EINVAL;

	/* The request, if it still waits; one that has ended is left alone. */
	keiui_lock_take(&accounts->lock);

	for (i = 0; i < KEIUI_ONLINE_PENDING_MAX; i++) {
		if (accounts->slots[i].number == request)
			accounts->slots[i].cancel_wanted = 1;
	}

	keiui_lock_give(&accounts->lock);

	keiui_wake_ring(&accounts->kick);

	/* Succeeded: the request ends with CANCELLED. */
	return 0;
}

/*
 * Changes what an account is used for.
 */
int
kl_online_accounts_set_uses(
	struct kl_online_accounts *accounts,
	const char *id,
	unsigned uses,
	uint32_t *request)
{
	unsigned char frame[ONLINE_FRAME_ROOM];
	struct acp_writer writer;
	int error;

	/* A handle, an account and a place for the number. */
	if (accounts == NULL || id == NULL || request == NULL)
		return EINVAL;

	/* The frame; the id and the uses are checked with it. */
	acp_begin(&writer, frame, sizeof(frame), ACP_OP_SET_USES, 0);
	acp_put_text(&writer, ACP_TAG_ID, id);
	acp_put_u32(&writer, ACP_TAG_USES, uses);
	error = finish(accounts, ACP_OP_SET_USES, &writer, request);
	if (error != 0)
		return error;

	/* Succeeded: the answer comes later. */
	return 0;
}

/*
 * Removes an account and what the daemon keeps of it.
 */
int
kl_online_accounts_remove(
	struct kl_online_accounts *accounts,
	const char *id,
	uint32_t *request)
{
	unsigned char frame[ONLINE_FRAME_ROOM];
	struct acp_writer writer;
	int error;

	/* A handle, an account and a place for the number. */
	if (accounts == NULL || id == NULL || request == NULL)
		return EINVAL;

	/* The frame; the id is checked with it. */
	acp_begin(&writer, frame, sizeof(frame), ACP_OP_REMOVE, 0);
	acp_put_text(&writer, ACP_TAG_ID, id);
	error = finish(accounts, ACP_OP_REMOVE, &writer, request);
	if (error != 0)
		return error;

	/* Succeeded: the answer comes later. */
	return 0;
}

/*
 * Copies a structure of the program's into one of the library's version:
 * members past the program's size are 0, and bytes past what the library
 * knows must be 0.  Returns 0 or EINVAL.
 */
static int
copy_struct(
	void *known,
	size_t room,
	const void *given)
{
	const unsigned char *bytes;
	size_t size;
	size_t i;

	/* Clears the members the program may not have. */
	memset(known, 0, room);

	/* A structure that says its size, which must at least hold that. */
	if (given == NULL)
		return EINVAL;
	memcpy(&size, given, sizeof(size));
	if (size < sizeof(size) || size > ONLINE_STRUCT_MAX)
		return EINVAL;

	/* Members a newer program has and this library does not know must be 0. */
	bytes = given;
	for (i = room; i < size; i++) {
		if (bytes[i] != 0U)
			return EINVAL;
	}

	/* The members both know. */
	if (size > room)
		size = room;
	memcpy(known, given, size);

	/* Succeeded. */
	return 0;
}

/* Checks that a string is UTF-8 without control characters, 1 to most bytes. */
static int
check_text(
	const char *text,
	size_t most)
{
	char checked[ACP_NAMED_SECRET_MAX + 1U];
	struct acp_item item;
	size_t length;
	int error;

	/* Its length. */
	length = strlen(text);
	if (length == 0 || length > most || length > ACP_NAMED_SECRET_MAX)
		return EINVAL;

	/* The protocol's test of a text, on a copy that is wiped. */
	item.tag = 0;
	item.data = (const unsigned char *)text;
	item.length = length;
	error = acp_text(&item, checked, sizeof(checked));
	explicit_bzero(checked, sizeof(checked));
	if (error != 0)
		return EINVAL;

	/* Succeeded. */
	return 0;
}

/* Frees a handle whose thread does not run. */
static void
handle_free(
	struct kl_online_accounts *accounts)
{
	struct keiui_online_block *block;
	struct keiui_online_block *next;
	size_t i;

	/* The answers not taken. */
	for (block = accounts->head;
	     block != NULL;
	     block = next) {
		next = block->next;
		keiui_online_answer_discard(block);
	}

	/* The requests not sent, which may hold a password. */
	for (i = 0; i < KEIUI_ONLINE_PENDING_MAX; i++) {
		if (accounts->slots[i].frame != NULL) {
			explicit_bzero(accounts->slots[i].frame, accounts->slots[i].length);
			free(accounts->slots[i].frame);
		}
	}

	/* The wakes, the lock and the memory. */
	keiui_wake_close(&accounts->ready);
	keiui_wake_close(&accounts->kick);
	keiui_lock_close(&accounts->lock);
	explicit_bzero(accounts->input, ACP_FRAME_MAX);
	free(accounts->input);
	free(accounts);
}

/* Puts a request's frame in a free slot under a new number, and wakes the thread. */
static int
enqueue(
	struct kl_online_accounts *accounts,
	uint16_t op,
	const unsigned char *frame,
	size_t length,
	uint32_t *request)
{
	struct keiui_online_slot *slot;
	unsigned char *copy;
	uint32_t number;
	size_t i;
	int used;

	/* The frame the thread sends later. */
	copy = malloc(length);
	if (copy == NULL)
		return ENOMEM;
	memcpy(copy, frame, length);

	/* A free slot and a number. */
	keiui_lock_take(&accounts->lock);

	slot = NULL;
	for (i = 0; i < KEIUI_ONLINE_PENDING_MAX; i++) {
		if (accounts->slots[i].number == 0) {
			slot = &accounts->slots[i];
			break;
		}
	}

	if (slot == NULL) {
		keiui_lock_give(&accounts->lock);
		explicit_bzero(copy, length);
		free(copy);

		return EBUSY;
	}

	/* Numbers go up from 1, skipping 0 and those still waiting. */
	for (;;) {
		number = accounts->next_number;
		accounts->next_number++;
		if (number == 0U)
			continue;
		used = 0;
		for (i = 0; i < KEIUI_ONLINE_PENDING_MAX; i++) {
			if (accounts->slots[i].number == number)
				used = 1;
		}

		if (!used)
			break;
	}

	/* The number goes into the frame's header. */
	put32(copy + 8, number);
	slot->number = number;
	slot->op = op;
	slot->frame = copy;
	slot->length = length;
	slot->sent = 0;
	slot->cancel_wanted = 0;
	slot->cancel_sent = 0;
	slot->order = accounts->next_order;
	accounts->next_order++;
	slot->queued = keiui_online_now();

	keiui_lock_give(&accounts->lock);

	keiui_wake_ring(&accounts->kick);

	/* Succeeded: the thread sends the request. */
	*request = number;
	return 0;
}

/* Checks a built frame against the protocol and queues it. */
static int
finish(
	struct kl_online_accounts *accounts,
	uint16_t op,
	struct acp_writer *writer,
	uint32_t *request)
{
	size_t length;
	int error;

	/* A frame that did not fit held a value longer than it may be. */
	length = acp_end(writer);
	if (length == 0)
		return EINVAL;

	/* Every value within the protocol's limits. */
	error = acp_check(op, writer->bytes + ACP_HEADER_SIZE, length - ACP_HEADER_SIZE);
	if (error != 0)
		return EINVAL;

	/* Into the queue. */
	error = enqueue(accounts, op, writer->bytes, length, request);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Writes a 32-bit number little endian. */
static void
put32(
	unsigned char *bytes,
	uint32_t value)
{
	/* Stores the low byte first. */
	bytes[0] = (unsigned char)(value & 0xffU);
	bytes[1] = (unsigned char)((value >> 8) & 0xffU);
	bytes[2] = (unsigned char)((value >> 16) & 0xffU);
	bytes[3] = (unsigned char)((value >> 24) & 0xffU);
}
