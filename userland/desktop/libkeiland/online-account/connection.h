/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The library's side of the account daemon's socket: the handle of
 * <keiland/keiland_online_account.h>, the thread that serves its connection,
 * and the socket helpers the named secrets use too.
 *
 * The lock guards everything the application's threads and the connection
 * thread both touch: closing, listed, changed_queued, the slots, the
 * numbering and the queue of answers.  The fields of the connection belong to
 * the connection thread alone.  Only that thread puts answers in the queue
 * and calls notify, so nothing calls notify after the thread is joined.
 */

#ifndef KEILAND_ONLINE_CONNECTION_H
#define KEILAND_ONLINE_CONNECTION_H

#include "answer.h"

#include "userland/desktop/libkeiland/platform/platform.h"

#include <stddef.h>
#include <stdint.h>

/* The program that serves the socket, on the systems that have one. */
#define KEIUI_ONLINE_DAEMON		"/usr/sbin/accountd"

/* The requests that may wait for an answer at once. */
#define KEIUI_ONLINE_PENDING_MAX	64U

/* The room of a socket address's path (sun_path is at least this). */
#define KEIUI_ONLINE_PATH_SIZE		104U

/*
 * One request that waits for its answer.  number is 0 while the slot is free.
 * frame holds the request until the thread hands it to the socket; sent is
 * then 1 and frame is NULL.  order keeps the calls' order; queued is the
 * monotonic time of the call in milliseconds.
 */
struct keiui_online_slot {
	uint32_t number;
	uint16_t op;
	unsigned char *frame;
	size_t length;
	int sent;
	int cancel_wanted;
	int cancel_sent;
	uint64_t order;
	int64_t queued;
};

/* One program's handle to the accounts: see the header of this file. */
struct kl_online_accounts {
	struct keiui_lock lock;
	struct keiui_wake ready;	/* rung when the queue stops being empty */
	struct keiui_wake kick;		/* wakes the connection thread */
	keiui_thread_id thread;
	void (*notify)(void *context);
	void *context;

	/* Guarded by lock. */
	int closing;
	int listed;			/* a list was asked at least once */
	int changed_queued;		/* a CHANGED is in the queue */
	struct keiui_online_slot slots[KEIUI_ONLINE_PENDING_MAX];
	uint32_t next_number;
	uint64_t next_order;
	struct keiui_online_block *head;
	struct keiui_online_block *tail;

	/* The connection thread's own, set before it starts. */
	char path[KEIUI_ONLINE_PATH_SIZE];
	int overridden;			/* 1 when KL_ACCOUNTD_SOCKET named path */
	int descriptor;			/* -1 while not connected */
	unsigned char *input;		/* ACP_FRAME_MAX bytes of frames read */
	size_t input_length;
	unsigned char *output;		/* the frame being written, or NULL */
	size_t output_length;
	size_t output_offset;
	int owes_changed;		/* the next connection tells a program that listed to list again */
	int heard;			/* the daemon sent a frame on this connection */
	unsigned delay;			/* seconds before the next try */
	int64_t retry_at;
	int64_t connected_at;
};

/* The monotonic time in milliseconds. */
int64_t keiui_online_now(void);

/* The socket's path; *overridden is 1 when KL_ACCOUNTD_SOCKET names it. */
void keiui_online_socket_path(char *path, size_t size, int *overridden);

/* 1 when this system has no account daemon: neither the socket nor the program. */
int keiui_online_missing(const char *path, int overridden);

/* A nonblocking, close-on-exec connection to the socket: 0 or an errno. */
int keiui_online_connect(const char *path, int overridden, int *descriptor);

/* The connection thread: argument is the handle. */
void *keiui_online_run(void *argument);

#endif
