/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Local control socket client (ol_watch) and server framing for online sync
 * daemons (libonline CORE).
 *
 * Every message carries a 16-byte little-endian header (magic 0x31434c4f,
 * version 1, opcode, JSON payload length up to 64 KiB, and request number)
 * followed by UTF-8 JSON.  ol_watch tracks one or more service kinds on a
 * single background thread with exponential reconnect backoff while keeping the
 * last known account snapshot across disconnects.
 */

#ifndef LIBONLINE_CONTROL_H
#define LIBONLINE_CONTROL_H

#include <stddef.h>
#include <stdint.h>

/* Wire framing constants shared by control clients and daemon servers. */
#define OL_CONTROL_MAGIC		0x31434c4fU
#define OL_CONTROL_VERSION		1U
#define OL_CONTROL_HEADER_SIZE		16U
#define OL_CONTROL_PAYLOAD_MAX		65536U
#define OL_CONTROL_CLIENTS_MAX		16U
#define OL_CONTROL_OUTBUF_MAX		(256U * 1024U)
#define OL_CONTROL_WATCH_COALESCE_MS	200LL
#define OL_CONTROL_FRONT_MS		60000LL
#define OL_CONTROL_SEND_QUEUE_MAX	32U
#define OL_CONTROL_SEND_TIMEOUT_MS	5000LL

/* Control socket protocol opcodes. */
#define OL_OP_HELLO			1U
#define OL_OP_STATUS			2U
#define OL_OP_WATCH			3U
#define OL_OP_STORE_CHANGED		4U
#define OL_OP_SYNC			5U
#define OL_OP_PAUSE			6U
#define OL_OP_RESUME			7U
#define OL_OP_FRONT			8U
#define OL_OP_TAKE			9U
#define OL_OP_RETRY			10U
#define OL_OP_DISCARD			11U
#define OL_OP_BLOCKED			12U
#define OL_OP_UNSENT			13U
#define OL_OP_HOLD			14U
#define OL_OP_KEEP			15U
#define OL_OP_FORGET			16U
#define OL_OP_UNFORGET			17U
#define OL_OP_RELEASE			18U
#define OL_OP_RESULT			100U
#define OL_OP_KIND_BASE			256U

struct mj_value;

/*
 * How far an account's work is, for the screens.  listing is 1 while a whole
 * list of the service is not through, also while it waits: list_done items
 * are known, of list_total (-1: unknown), and first is 1 when no whole list
 * was ever through.  up_all is how many changes are being sent and up_files
 * how many of them went, down_all and down_files the same of the files asked
 * for; all is 0 without any.  The percents are of bytes, never go back while
 * there is work and stay below 100; -1 is unknown.  percent is of both.
 * no_room is 1 when a fetch asked for stopped for want of room.
 */
struct ol_work {
	int listing;
	int first;
	int64_t list_done;
	int64_t list_total;
	int64_t up_files;
	int64_t up_all;
	int up_percent;
	int64_t down_files;
	int64_t down_all;
	int down_percent;
	int percent;
	int no_room;
};

/*
 * Status summary of one online account reported over the control socket.
 *
 * total == -1 indicates that the total item or byte count is unknown.
 */
struct ol_status_account {
	char id[33];
	char phase[12];
	int64_t last;
	uint32_t pending;
	uint32_t blocked;
	uint32_t skipped;
	int64_t total;
	int64_t done;
	char error[33];
	int paused;
	struct ol_work work;
};

/*
 * Snapshot of one kind's daemon status maintained by ol_watch.
 *
 * more holds the number of accounts that did not fit in the 32-slot array.
 */
struct ol_status {
	int running;
	size_t count;
	struct ol_status_account accounts[32];
	size_t more;
	uint64_t version;
};	/* more: accounts that did not fit */

/*
 * Multi-kind asynchronous control socket watcher running on one dedicated thread.
 */
struct ol_watch;	/* follows the daemons of the kinds named, on one thread of its own */

/*
 * Server-side non-blocking UNIX domain socket loop embedded in ol_daemon.
 */
struct ol_control_server;

/*
 * One incoming control request delivered by ol_control_server_take.
 */
struct ol_control_request {
	uint64_t client_id;
	unsigned op;
	uint32_t request;
	char *json;
	size_t length;
};

int ol_kind_directory(const char *kind, char *path, size_t room);	/* $HOME/.local/share/keiland/<kind>, made when missing */
int ol_watch_open(const char *const *kinds, size_t count, const char *name, void (*notify)(void *context), void *context, struct ol_watch **watch);
int ol_watch_get(struct ol_watch *watch, size_t kind, struct ol_status *status);	/* 1: changed since the last get */
int ol_watch_store_changed(struct ol_watch *watch, size_t kind, char account[33]);	/* 1: one taken */
int ol_watch_send(struct ol_watch *watch, size_t kind, unsigned op, const char *json, uint32_t *request);
int ol_watch_answer(struct ol_watch *watch, size_t *kind, uint32_t *request, char **json);	/* 1: one taken, json malloc'd */
void ol_watch_close(struct ol_watch *watch);

void ol_work_clear(struct ol_work *work);	/* no work: totals and percents -1, the rest 0 */
int ol_work_equal(const struct ol_work *left, const struct ol_work *right);
int ol_work_list_percent(const struct ol_work *work);	/* 0 to 99 of a list under way, -1 when the whole is unknown; the screens all use this */

int ol_status_from_json(const char *json, size_t length, struct ol_status *status);
int ol_status_to_json(const char *kind, const struct ol_status_account *accounts, size_t count, char **json, size_t *length);

int ol_control_server_open(const char *socket_path, const char *kind_name, struct ol_control_server **server);
int ol_control_server_fd(const struct ol_control_server *server);
size_t ol_control_server_poll_count(const struct ol_control_server *server);
size_t ol_control_server_fill_poll(struct ol_control_server *server, void *pollfds, size_t capacity);
int ol_control_server_step(struct ol_control_server *server, const void *pollfds, size_t nfds, int64_t now_ms, const char *status_json, size_t status_len);
int ol_control_server_take(struct ol_control_server *server, struct ol_control_request *req);
int ol_control_server_reply(struct ol_control_server *server, uint64_t client_id, unsigned op, uint32_t request, const char *json, size_t length);
int ol_control_server_reply_error(struct ol_control_server *server, uint64_t client_id, uint32_t request, int error_code);
void ol_control_server_notify_status(struct ol_control_server *server);
void ol_control_server_notify_store(struct ol_control_server *server, const char *account_id, uint64_t serial);
int ol_control_server_flush_watches(struct ol_control_server *server, int64_t now_ms, const char *status_json, size_t status_len);
int ol_control_server_has_front(struct ol_control_server *server, int64_t now_ms, const char *stream);
int ol_control_server_has_client(const struct ol_control_server *server, uint64_t client_id);
void ol_control_server_set_front(struct ol_control_server *server, uint64_t client_id, int64_t until_ms, const char *stream);
int ol_control_server_next_timeout(const struct ol_control_server *server, int64_t now_ms);
void ol_control_server_close(struct ol_control_server *server);

#endif
