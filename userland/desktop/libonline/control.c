/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Local control socket protocol, server event loop helpers, and multi-kind
 * asynchronous watcher client (control.h).  A request may carry a password, so
 * every byte of a buffer is wiped once it was sent or taken, no buffer grows by
 * a call that would leave an unwiped copy behind, and every buffer is wiped
 * before it is freed.
 */

#include "userland/desktop/libonline/control.h"
#include "userland/desktop/libonline/json.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

/* Maximum kinds tracked simultaneously by one ol_watch handle. */
#define CONTROL_WATCH_KINDS_MAX		16U

/* Maximum queued incoming requests on the server before backpressure drops. */
#define CONTROL_SERVER_INQ_MAX		128U

/* Maximum coalesced store-changed notifications buffered per watch client. */
#define CONTROL_STORE_PENDING_MAX	64U

/* Maximum queued store-changed notifications retained on ol_watch. */
#define CONTROL_WATCH_STORE_MAX		256U

/* Maximum queued answers retained on ol_watch. */
#define CONTROL_WATCH_ANSWERS_MAX	256U

/* Reconnect backoff bounds in milliseconds for ol_watch. */
#define CONTROL_RECONNECT_MIN_MS	1000LL
#define CONTROL_RECONNECT_MAX_MS	30000LL

/* Maximum kind or client name length accepted on the control channel. */
#define CONTROL_NAME_MAX		64U

/*
 * Decoded 16-byte frame header from the wire.
 */
struct control_frame_hdr {
	uint32_t magic;
	uint16_t version;
	uint16_t op;
	uint32_t length;
	uint32_t request;
};

/*
 * Pending store-changed event waiting for the 200 ms watch coalesce window.
 */
struct control_store_item {
	char account[33];
	uint64_t serial;
};

/*
 * One connected client slot on the daemon's control server.
 */
struct control_server_client {
	int fd;
	uint64_t id;
	int watching;
	int watch_status_dirty;
	int64_t watch_status_last_ms;
	struct control_store_item store_pending[CONTROL_STORE_PENDING_MAX];
	size_t store_count;
	int64_t watch_store_last_ms;
	int64_t front_until_ms;
	char front_stream[256];
	unsigned char *inbuf;
	size_t in_len;
	size_t in_cap;
	unsigned char *outbuf;
	size_t out_len;
	size_t out_cap;
};

/*
 * Server-side control socket state embedded into the daemon poll loop.
 */
struct ol_control_server {
	int listen_fd;
	char *socket_path;
	char kind_name[CONTROL_NAME_MAX];
	uint64_t next_client_id;
	struct control_server_client clients[OL_CONTROL_CLIENTS_MAX];
	struct ol_control_request *inq;
	size_t inq_count;
	size_t inq_cap;
};

/*
 * One pending request submitted through ol_watch_send.
 */
struct control_watch_send_item {
	size_t kind;
	unsigned op;
	uint32_t request;
	char *json;
	size_t length;
	int64_t queued_ms;
	int sent;
};

/*
 * One completed answer waiting for ol_watch_answer.
 */
struct control_watch_answer_item {
	size_t kind;
	uint32_t request;
	char *json;
};

/*
 * One store-changed notification waiting for ol_watch_store_changed.
 */
struct control_watch_store_item {
	size_t kind;
	char account[33];
};

/*
 * Per-kind connection state inside ol_watch.
 */
struct control_watch_slot {
	char kind[CONTROL_NAME_MAX];
	char socket_path[PATH_MAX];
	int fd;
	int connecting;
	int hello_sent;
	int watch_sent;
	int ready;
	int64_t next_connect_ms;
	int64_t backoff_ms;
	unsigned char *inbuf;
	size_t in_len;
	size_t in_cap;
	unsigned char *outbuf;
	size_t out_len;
	size_t out_cap;
	struct ol_status status;
	int changed_for_get;
	uint32_t hello_req;
	uint32_t watch_req;
};

/*
 * Asynchronous client handle following one or more kinds on one thread.
 */
struct ol_watch {
	pthread_mutex_t lock;
	pthread_t thread;
	int thread_started;
	int closing;
	int wake_pipe[2];
	char name[CONTROL_NAME_MAX];
	void (*notify)(void *context);
	void *context;
	size_t count;
	struct control_watch_slot *slots;
	uint32_t next_request;
	struct control_watch_send_item send_queue[OL_CONTROL_SEND_QUEUE_MAX];
	size_t send_count;
	struct control_watch_answer_item answers[CONTROL_WATCH_ANSWERS_MAX];
	size_t answer_count;
	struct control_watch_store_item stores[CONTROL_WATCH_STORE_MAX];
	size_t store_count;
};

static int64_t control_clock_ms(void);
static int control_set_nonblock_cloexec(int fd);
static void control_wipe_free(void *buffer, size_t size);
static void control_wake_write(int fd);
static void control_wake_drain(int fd);
static int control_valid_kind_name(const char *kind);
static int control_mkdir_mode(const char *path, mode_t mode);
static uint16_t control_get16(const unsigned char *buf);
static uint32_t control_get32(const unsigned char *buf);
static void control_put16(unsigned char *buf, uint16_t val);
static void control_put32(unsigned char *buf, uint32_t val);
static void control_encode_header(unsigned char hdr[OL_CONTROL_HEADER_SIZE], unsigned op, uint32_t length, uint32_t request);
static int control_decode_header(const unsigned char hdr[OL_CONTROL_HEADER_SIZE], struct control_frame_hdr *out);
static int control_append_bytes(unsigned char **buf, size_t *len, size_t *cap, size_t limit, const void *data, size_t data_len);
static int control_queue_frame(unsigned char **buf, size_t *len, size_t *cap, size_t limit, unsigned op, uint32_t request, const char *json, size_t json_len);
static void control_server_drop_client(struct ol_control_server *server, size_t idx);
static void control_server_accept(struct ol_control_server *server);
static int control_server_push_request(struct ol_control_server *server, uint64_t client_id, unsigned op, uint32_t request, const char *json, size_t length);
static int control_server_handle_frame(struct ol_control_server *server, size_t idx, const struct control_frame_hdr *hdr, const unsigned char *body, int64_t now_ms, const char *status_json, size_t status_len);
static void control_server_read_client(struct ol_control_server *server, size_t idx, int64_t now_ms, const char *status_json, size_t status_len);
static void control_server_write_client(struct ol_control_server *server, size_t idx);
static int control_status_equal(const struct ol_status *left, const struct ol_status *right);
static int control_percent(int64_t number);
static int control_numbers_from_json(struct mj_value *object, const char *key, int64_t *numbers, size_t count);
static int control_numbers_to_json(struct mj_value *object, const char *key, const int64_t *numbers, size_t count);
static void control_batch_from_json(struct mj_value *object, const char *key, int64_t *files, int64_t *all, int *percent);
static int control_batch_to_json(struct mj_value *object, const char *key, int64_t files, int64_t all, int percent);
static void control_work_from_json(struct mj_value *account, struct ol_work *work);
static int control_work_to_json(struct mj_value *account, const struct ol_work *work);
static void control_watch_push_answer_locked(struct ol_watch *watch, size_t kind, uint32_t request, const char *json);
static void control_watch_push_error_locked(struct ol_watch *watch, size_t kind, uint32_t request, int err);
static void control_watch_push_store_locked(struct ol_watch *watch, size_t kind, const char *account);
static void control_watch_drop_slot_locked(struct ol_watch *watch, size_t idx, int64_t now_ms, int *should_notify);
static void control_watch_expire_sends_locked(struct ol_watch *watch, int64_t now_ms, int *should_notify);
static void control_watch_start_connect_locked(struct ol_watch *watch, size_t idx, int64_t now_ms, int *should_notify);
static void control_watch_send_pending_locked(struct ol_watch *watch, size_t idx, int64_t now_ms, int *should_notify);
static void control_watch_handle_frame_locked(struct ol_watch *watch, size_t idx, const struct control_frame_hdr *hdr, const unsigned char *body, int64_t now_ms, int *should_notify);
static void control_watch_read_slot_locked(struct ol_watch *watch, size_t idx, int64_t now_ms, int *should_notify);
static void control_watch_write_slot_locked(struct ol_watch *watch, size_t idx, int64_t now_ms, int *should_notify);
static void *control_watch_thread(void *arg);

/*
 * Resolves and ensures the per-kind runtime directory under
 * $HOME/.local/share/keiland/<kind>.
 *
 * Creates missing parent components with mode 0700 and returns 0, EINVAL,
 * ENOENT (when HOME is unset), ENAMETOOLONG, or an errno from mkdir/stat.
 */
int
ol_kind_directory(
	const char *kind,
	char *path,
	size_t room)
{
	const char *home;
	char p_local[PATH_MAX];
	char p_share[PATH_MAX];
	char p_keiland[PATH_MAX];
	char p_kind[PATH_MAX];
	int valid;
	int n;
	int error;

	/* Validates arguments and the kind identifier. */
	if (path == NULL || room == 0U)
		return EINVAL;
	path[0] = '\0';
	valid = control_valid_kind_name(kind);
	if (valid == 0)
		return EINVAL;

	/* Requires an absolute HOME directory in the environment. */
	home = getenv("HOME");
	if (home == NULL || home[0] != '/')
		return ENOENT;

	/* Formats each directory component and checks buffer capacities. */
	n = snprintf(p_local, sizeof(p_local), "%s/.local", home);
	if (n < 0 || (size_t)n >= sizeof(p_local))
		return ENAMETOOLONG;
	n = snprintf(p_share, sizeof(p_share), "%s/share", p_local);
	if (n < 0 || (size_t)n >= sizeof(p_share))
		return ENAMETOOLONG;
	n = snprintf(p_keiland, sizeof(p_keiland), "%s/keiland", p_share);
	if (n < 0 || (size_t)n >= sizeof(p_keiland))
		return ENAMETOOLONG;
	n = snprintf(p_kind, sizeof(p_kind), "%s/%s", p_keiland, kind);
	if (n < 0 || (size_t)n >= sizeof(p_kind))
		return ENAMETOOLONG;
	if ((size_t)n >= room)
		return ENAMETOOLONG;

	/* Creates each missing directory level with private permissions. */
	error = control_mkdir_mode(p_local, 0700);
	if (error != 0)
		return error;
	error = control_mkdir_mode(p_share, 0700);
	if (error != 0)
		return error;
	error = control_mkdir_mode(p_keiland, 0700);
	if (error != 0)
		return error;
	error = control_mkdir_mode(p_kind, 0700);
	if (error != 0)
		return error;

	/* Copies the resolved directory path into the caller buffer. */
	memcpy(path, p_kind, (size_t)n + 1U);

	/* Succeeded: directory exists and path holds its location. */
	return 0;
}

/*
 * Opens an asynchronous control watcher for the named daemon kinds on a single
 * dedicated background thread.
 *
 * Returns 0 on success or an errno value on invalid inputs or resource
 * allocation failure.
 */
int
ol_watch_open(
	const char *const *kinds,
	size_t count,
	const char *name,
	void (*notify)(void *context),
	void *context,
	struct ol_watch **watch)
{
	struct ol_watch *made;
	char dir_path[PATH_MAX];
	size_t i;
	size_t name_len;
	size_t klen;
	int lock_ready;
	int pipe_ready;
	int error;
	int n;

	/* Validates arguments and clears output handle. */
	if (watch == NULL)
		return EINVAL;
	*watch = NULL;
	if (kinds == NULL || count == 0U || count > CONTROL_WATCH_KINDS_MAX)
		return EINVAL;
	if (name == NULL || name[0] == '\0')
		return EINVAL;
	name_len = strlen(name);
	if (name_len >= CONTROL_NAME_MAX)
		return EINVAL;

	/* Allocates zero-initialized watcher state. */
	lock_ready = 0;
	pipe_ready = 0;
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->wake_pipe[0] = -1;
	made->wake_pipe[1] = -1;
	made->notify = notify;
	made->context = context;
	made->count = count;
	made->next_request = 1U;
	memcpy(made->name, name, name_len + 1U);

	/* Allocates per-kind connection slots. */
	made->slots = calloc(count, sizeof(*made->slots));
	if (made->slots == NULL) {
		free(made);
		return ENOMEM;
	}
	for (i = 0U; i < count; i++) {
		made->slots[i].fd = -1;
		made->slots[i].backoff_ms = CONTROL_RECONNECT_MIN_MS;
	}

	/* Resolves each kind directory and control socket path. */
	for (i = 0U; i < count; i++) {
		if (control_valid_kind_name(kinds[i]) == 0) {
			error = EINVAL;
			goto fail;
		}
		klen = strlen(kinds[i]);
		if (klen >= CONTROL_NAME_MAX) {
			error = EINVAL;
			goto fail;
		}
		memcpy(made->slots[i].kind, kinds[i], klen + 1U);
		error = ol_kind_directory(kinds[i], dir_path, sizeof(dir_path));
		if (error != 0)
			goto fail;
		n = snprintf(made->slots[i].socket_path,
			     sizeof(made->slots[i].socket_path),
			     "%s/control.sock",
			     dir_path);
		if (n < 0 || (size_t)n >= sizeof(made->slots[i].socket_path)) {
			error = ENAMETOOLONG;
			goto fail;
		}
	}

	/* Initializes the mutex protecting shared snapshots and queues. */
	lock_ready = 0;
	error = pthread_mutex_init(&made->lock, NULL);
	if (error != 0)
		goto fail;
	lock_ready = 1;

	/* Opens the non-blocking wakeup pipe for the poll loop thread. */
	pipe_ready = 0;
	if (pipe(made->wake_pipe) != 0) {
		error = errno;
		goto fail;
	}
	(void)control_set_nonblock_cloexec(made->wake_pipe[0]);
	(void)control_set_nonblock_cloexec(made->wake_pipe[1]);
	pipe_ready = 1;

	/*
	 * Starts the single background thread managing all control sockets.  The
	 * handle is stored first: notify may run as soon as the thread does, and
	 * it reads the handle from the caller's record.
	 */
	*watch = made;
	error = pthread_create(&made->thread, NULL, control_watch_thread, made);
	if (error != 0) {
		*watch = NULL;
		goto fail;
	}

	made->thread_started = 1;

	/* Succeeded: watcher thread is active. */
	return 0;

fail:
	if (pipe_ready != 0) {
		(void)close(made->wake_pipe[0]);
		(void)close(made->wake_pipe[1]);
	}
	if (lock_ready != 0)
		(void)pthread_mutex_destroy(&made->lock);
	free(made->slots);
	free(made);
	return error;
}

/*
 * Copies the latest status snapshot for kind into status.
 *
 * Returns 1 if the status changed since the previous call to ol_watch_get, or
 * 0 if unchanged or if kind is out of range.
 */
int
ol_watch_get(
	struct ol_watch *watch,
	size_t kind,
	struct ol_status *status)
{
	int changed;

	/* Validates arguments before taking the watcher lock. */
	if (watch == NULL || status == NULL)
		return 0;
	if (kind >= watch->count) {
		memset(status, 0, sizeof(*status));
		return 0;
	}

	/* Copies the latest snapshot and resets the per-kind change flag. */
	(void)pthread_mutex_lock(&watch->lock);

	*status = watch->slots[kind].status;
	changed = watch->slots[kind].changed_for_get;
	watch->slots[kind].changed_for_get = 0;

	(void)pthread_mutex_unlock(&watch->lock);

	/* Reports whether a new snapshot arrived since the last get. */
	return changed != 0 ? 1 : 0;
}

/*
 * Pops one pending store-changed account identifier for kind.
 *
 * Returns 1 when an account id was copied into account, or 0 when none is
 * pending.
 */
int
ol_watch_store_changed(
	struct ol_watch *watch,
	size_t kind,
	char account[33])
{
	size_t i;
	int found;

	/* Validates arguments before checking the queued events. */
	if (watch == NULL || account == NULL || kind >= watch->count)
		return 0;
	account[0] = '\0';

	/* Removes the oldest store-changed notification matching kind. */
	found = 0;
	(void)pthread_mutex_lock(&watch->lock);

	for (i = 0U; i < watch->store_count; i++) {
		if (watch->stores[i].kind != kind)
			continue;
		memcpy(account, watch->stores[i].account, 33U);
		if (i + 1U < watch->store_count) {
			memmove(&watch->stores[i],
				&watch->stores[i + 1U],
				(watch->store_count - i - 1U) * sizeof(watch->stores[0]));
		}
		watch->store_count--;
		found = 1;
		break;
	}

	(void)pthread_mutex_unlock(&watch->lock);

	/* Reports whether a store-changed entry was returned. */
	return found;
}

/*
 * Queues a request frame to the daemon of kind and returns its request ID.
 *
 * Returns 0 on success, EINVAL for invalid inputs, EMSGSIZE past 64 KiB,
 * EAGAIN if 32 outgoing requests are already queued, or ENOMEM.
 */
int
ol_watch_send(
	struct ol_watch *watch,
	size_t kind,
	unsigned op,
	const char *json,
	uint32_t *request)
{
	size_t json_len;
	char *copy;
	uint32_t req_id;
	int wake_fd;

	/* Validates arguments and payload bounds. */
	if (watch == NULL || kind >= watch->count)
		return EINVAL;
	if (json == NULL)
		json = "{}";
	json_len = strlen(json);
	if (json_len > OL_CONTROL_PAYLOAD_MAX)
		return EMSGSIZE;

	/* Duplicates the JSON payload before taking the watcher lock. */
	copy = malloc(json_len + 1U);
	if (copy == NULL)
		return ENOMEM;
	memcpy(copy, json, json_len + 1U);

	/* Enqueues the request up to the 32-item limit and wakes the poll thread. */
	(void)pthread_mutex_lock(&watch->lock);

	if (watch->closing != 0) {
		(void)pthread_mutex_unlock(&watch->lock);
		control_wipe_free(copy, json_len);
		return ECANCELED;
	}
	if (watch->send_count >= OL_CONTROL_SEND_QUEUE_MAX) {
		(void)pthread_mutex_unlock(&watch->lock);
		control_wipe_free(copy, json_len);
		return EAGAIN;
	}
	req_id = watch->next_request;
	watch->next_request++;
	if (watch->next_request == 0U)
		watch->next_request = 1U;

	watch->send_queue[watch->send_count].kind = kind;
	watch->send_queue[watch->send_count].op = op;
	watch->send_queue[watch->send_count].request = req_id;
	watch->send_queue[watch->send_count].json = copy;
	watch->send_queue[watch->send_count].length = json_len;
	watch->send_queue[watch->send_count].queued_ms = control_clock_ms();
	watch->send_queue[watch->send_count].sent = 0;
	watch->send_count++;
	wake_fd = watch->wake_pipe[1];

	(void)pthread_mutex_unlock(&watch->lock);

	if (request != NULL)
		*request = req_id;
	control_wake_write(wake_fd);

	/* Succeeded: request is queued for transmission. */
	return 0;
}

/*
 * Pops the next completed answer from any kind.
 *
 * Returns 1 with *kind, *request and malloc'd *json set, or 0 when none is
 * available.
 */
int
ol_watch_answer(
	struct ol_watch *watch,
	size_t *kind,
	uint32_t *request,
	char **json)
{
	int found;

	/* Validates destination pointer before taking the lock. */
	if (watch == NULL || json == NULL)
		return 0;
	*json = NULL;

	/* Dequeues the oldest completed answer if present. */
	found = 0;
	(void)pthread_mutex_lock(&watch->lock);

	if (watch->answer_count > 0U) {
		if (kind != NULL)
			*kind = watch->answers[0].kind;
		if (request != NULL)
			*request = watch->answers[0].request;
		*json = watch->answers[0].json;
		if (watch->answer_count > 1U) {
			memmove(&watch->answers[0],
				&watch->answers[1],
				(watch->answer_count - 1U) * sizeof(watch->answers[0]));
		}
		watch->answer_count--;
		found = 1;
	}

	(void)pthread_mutex_unlock(&watch->lock);

	/* Reports whether an answer was returned. */
	return found;
}

/*
 * Stops the watcher thread and frees all sockets, buffers and queued replies.
 */
void
ol_watch_close(
	struct ol_watch *watch)
{
	size_t i;

	/* Ignores a NULL watcher safely. */
	if (watch == NULL)
		return;

	/* Signals closing and wakes the background thread. */
	(void)pthread_mutex_lock(&watch->lock);

	watch->closing = 1;
	control_wake_write(watch->wake_pipe[1]);

	(void)pthread_mutex_unlock(&watch->lock);

	/* Joins the background thread before releasing resources. */
	if (watch->thread_started != 0)
		(void)pthread_join(watch->thread, NULL);

	/* Closes sockets, frees per-slot buffers and pending queues. */
	for (i = 0U; i < watch->count; i++) {
		if (watch->slots[i].fd >= 0)
			(void)close(watch->slots[i].fd);
		control_wipe_free(watch->slots[i].inbuf, watch->slots[i].in_cap);
		control_wipe_free(watch->slots[i].outbuf, watch->slots[i].out_cap);
	}
	free(watch->slots);
	for (i = 0U; i < watch->send_count; i++)
		control_wipe_free(watch->send_queue[i].json, watch->send_queue[i].length);
	for (i = 0U; i < watch->answer_count; i++)
		free(watch->answers[i].json);
	if (watch->wake_pipe[0] >= 0)
		(void)close(watch->wake_pipe[0]);
	if (watch->wake_pipe[1] >= 0)
		(void)close(watch->wake_pipe[1]);
	(void)pthread_mutex_destroy(&watch->lock);
	free(watch);
}

/*
 * Sets an account's work to none: nothing listed, sent or fetched.
 */
void
ol_work_clear(
	struct ol_work *work)
{
	/* The counts are zero; a whole and a percent that are not known are -1. */
	memset(work, 0, sizeof(*work));
	work->list_total = -1;
	work->up_percent = -1;
	work->down_percent = -1;
	work->percent = -1;
}

/*
 * Compares two accounts' work; 1 when they say the same.
 */
int
ol_work_equal(
	const struct ol_work *left,
	const struct ol_work *right)
{
	/* The list. */
	if (left->listing != right->listing ||
	    left->first != right->first ||
	    left->list_done != right->list_done ||
	    left->list_total != right->list_total)
		return 0;

	/* The changes being sent. */
	if (left->up_files != right->up_files ||
	    left->up_all != right->up_all ||
	    left->up_percent != right->up_percent)
		return 0;

	/* The files being fetched, and both together. */
	if (left->down_files != right->down_files ||
	    left->down_all != right->down_all ||
	    left->down_percent != right->down_percent ||
	    left->percent != right->percent ||
	    left->no_room != right->no_room)
		return 0;

	/* Succeeded: nothing differs. */
	return 1;
}

/*
 * Computes how much of a list under way is through, 0 to 99, or -1 when no
 * list is under way or its whole is unknown.
 */
int
ol_work_list_percent(
	const struct ol_work *work)
{
	uint64_t percent;

	/* Without a list, or a whole to measure it against, there is no percent. */
	if (work->listing == 0)
		return -1;
	if (work->list_total <= 0)
		return -1;

	/* A list under way never says it is all through. */
	percent = (uint64_t)work->list_done * 100U / (uint64_t)work->list_total;
	if (percent > 99U)
		return 99;

	/* Succeeded: the percent of the items. */
	return (int)percent;
}

/*
 * Parses a status JSON payload into an ol_status snapshot.
 *
 * Sets status->running to 1, stores up to 32 accounts, and sets status->more
 * to the overflow count.  Returns 0 or an errno value.
 */
int
ol_status_from_json(
	const char *json,
	size_t length,
	struct ol_status *status)
{
	struct mj_value *root;
	struct mj_value *accounts;
	struct mj_value *obj;
	struct ol_status_account *dst;
	const char *text;
	int64_t num;
	int bval;
	size_t total;
	size_t limit;
	size_t i;
	int error;

	/* Validates arguments and clears output structure. */
	if (json == NULL || status == NULL)
		return EINVAL;
	memset(status, 0, sizeof(*status));

	/* Parses and validates the JSON payload. */
	root = NULL;
	error = ol_json_parse(json, length, &root);
	if (error != 0)
		return error;
	if (root->type != MJ_OBJECT) {
		mj_free(root);
		return EINVAL;
	}

	/* Reads the accounts array when present. */
	status->running = 1;
	accounts = ol_json_array(root, "accounts");
	if (accounts != NULL) {
		total = 0U;
		for (obj = accounts->child; obj != NULL; obj = obj->next)
			total++;
		limit = total > 32U ? 32U : total;
		status->more = total > 32U ? (total - 32U) : 0U;
		status->count = 0U;

		/* Extracts each account object up to the 32-slot capacity. */
		i = 0U;
		for (obj = accounts->child; obj != NULL && i < limit; obj = obj->next) {
			i++;
			if (obj->type != MJ_OBJECT)
				continue;

			dst = &status->accounts[status->count];
			memset(dst, 0, sizeof(*dst));
			dst->total = -1;
			dst->done = 0;
			ol_work_clear(&dst->work);

			text = ol_json_text(obj, "id");
			if (text != NULL)
				(void)snprintf(dst->id, sizeof(dst->id), "%s", text);
			text = ol_json_text(obj, "phase");
			if (text != NULL)
				(void)snprintf(dst->phase, sizeof(dst->phase), "%s", text);
			text = ol_json_text(obj, "error");
			if (text != NULL)
				(void)snprintf(dst->error, sizeof(dst->error), "%s", text);
			if (ol_json_integer(obj, "last", &num) == 0)
				dst->last = num;
			if (ol_json_integer(obj, "pending", &num) == 0 && num >= 0)
				dst->pending = (uint32_t)num;
			if (ol_json_integer(obj, "blocked", &num) == 0 && num >= 0)
				dst->blocked = (uint32_t)num;
			if (ol_json_integer(obj, "skipped", &num) == 0 && num >= 0)
				dst->skipped = (uint32_t)num;
			if (ol_json_integer(obj, "total", &num) == 0)
				dst->total = num;
			if (ol_json_integer(obj, "done", &num) == 0)
				dst->done = num;
			if (ol_json_boolean(obj, "paused", &bval) == 0)
				dst->paused = bval;
			else if (ol_json_integer(obj, "paused", &num) == 0)
				dst->paused = num != 0 ? 1 : 0;
			control_work_from_json(obj, &dst->work);

			status->count++;
		}
	}

	mj_free(root);

	/* Succeeded: status snapshot populated. */
	return 0;
}

/*
 * Serializes a kind name and account status array into a JSON status payload.
 *
 * Omits "total" when account->total < 0, and "work" when there is none.
 * Returns 0 or an errno value.
 */
int
ol_status_to_json(
	const char *kind,
	const struct ol_status_account *accounts,
	size_t count,
	char **json,
	size_t *length)
{
	struct mj_value *root;
	struct mj_value *arr;
	struct mj_value *obj;
	size_t i;
	int error;

	/* Validates arguments and clears outputs. */
	if (kind == NULL || json == NULL)
		return EINVAL;
	*json = NULL;
	if (length != NULL)
		*length = 0U;

	/* Builds the top-level JSON object and accounts array. */
	root = mj_new(MJ_OBJECT);
	if (root == NULL)
		return ENOMEM;
	error = ol_json_set_text(root, "kind", kind);
	if (error != 0) {
		mj_free(root);
		return error;
	}
	arr = mj_new(MJ_ARRAY);
	if (arr == NULL) {
		mj_free(root);
		return ENOMEM;
	}
	if (mj_attach(root, "accounts", arr) != 0) {
		mj_free(arr);
		mj_free(root);
		return ENOMEM;
	}

	/* Appends each account summary without exposing paths or subjects. */
	for (i = 0U; i < count; i++) {
		obj = mj_new(MJ_OBJECT);
		if (obj == NULL) {
			mj_free(root);
			return ENOMEM;
		}
		error = ol_json_set_text(obj, "id", accounts[i].id);
		if (error == 0)
			error = ol_json_set_text(obj, "phase", accounts[i].phase);
		if (error == 0)
			error = ol_json_set_integer(obj, "last", accounts[i].last);
		if (error == 0)
			error = ol_json_set_integer(obj, "pending", (int64_t)accounts[i].pending);
		if (error == 0)
			error = ol_json_set_integer(obj, "blocked", (int64_t)accounts[i].blocked);
		if (error == 0 && accounts[i].total >= 0)
			error = ol_json_set_integer(obj, "total", accounts[i].total);
		if (error == 0)
			error = ol_json_set_integer(obj, "done", accounts[i].done);
		if (error == 0)
			error = ol_json_set_text(obj, "error", accounts[i].error);
		if (error == 0)
			error = ol_json_set_integer(obj, "skipped", (int64_t)accounts[i].skipped);
		if (error == 0)
			error = ol_json_set_integer(obj, "paused", accounts[i].paused != 0 ? 1 : 0);
		if (error == 0)
			error = control_work_to_json(obj, &accounts[i].work);
		if (error != 0) {
			mj_free(obj);
			mj_free(root);
			return error;
		}
		mj_append(arr, obj);
	}

	/* Serializes and validates the final JSON string. */
	error = ol_json_write(root, json, length);
	mj_free(root);
	if (error != 0)
		return error;

	/* Succeeded: caller owns the serialized JSON buffer. */
	return 0;
}

/*
 * Opens and binds the daemon's local control socket at socket_path.
 *
 * Returns ENAMETOOLONG if socket_path does not fit in sockaddr_un.sun_path,
 * unlinks any stale socket left by an earlier process, binds with 0600 mode
 * and verifies peer uids via getpeereid on accept.
 */
int
ol_control_server_open(
	const char *socket_path,
	const char *kind_name,
	struct ol_control_server **server)
{
	struct sockaddr_un addr;
	struct ol_control_server *made;
	size_t path_len;
	size_t kind_len;
	size_t i;
	int fd;
	int error;

	/* Validates arguments and checks sockaddr_un path limit before socket creation. */
	if (server == NULL)
		return EINVAL;
	*server = NULL;
	if (socket_path == NULL || socket_path[0] == '\0' || kind_name == NULL || kind_name[0] == '\0')
		return EINVAL;
	path_len = strlen(socket_path);
	if (path_len >= sizeof(addr.sun_path))
		return ENAMETOOLONG;
	kind_len = strlen(kind_name);
	if (kind_len >= CONTROL_NAME_MAX)
		return EINVAL;

	/* Allocates server state and initializes client slots. */
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->listen_fd = -1;
	made->next_client_id = 1U;
	memcpy(made->kind_name, kind_name, kind_len + 1U);
	for (i = 0U; i < OL_CONTROL_CLIENTS_MAX; i++)
		made->clients[i].fd = -1;
	made->socket_path = malloc(path_len + 1U);
	if (made->socket_path == NULL) {
		free(made);
		return ENOMEM;
	}
	memcpy(made->socket_path, socket_path, path_len + 1U);

	/* Removes any leftover socket file left by an earlier daemon instance. */
	if (unlink(socket_path) != 0 && errno != ENOENT) {
		error = errno;
		free(made->socket_path);
		free(made);
		return error;
	}

	/* Creates, binds and listens on the non-blocking UNIX stream socket. */
	fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0) {
		error = errno;
		free(made->socket_path);
		free(made);
		return error;
	}
	(void)control_set_nonblock_cloexec(fd);

	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	memcpy(addr.sun_path, socket_path, path_len + 1U);
	if (bind(fd, (const struct sockaddr *)&addr, sizeof(addr)) != 0) {
		error = errno;
		(void)close(fd);
		free(made->socket_path);
		free(made);
		return error;
	}
	(void)chmod(socket_path, 0600);
	if (listen(fd, 16) != 0) {
		error = errno;
		(void)close(fd);
		(void)unlink(socket_path);
		free(made->socket_path);
		free(made);
		return error;
	}
	made->listen_fd = fd;
	*server = made;

	/* Succeeded: listening socket is bound and ready for poll. */
	return 0;
}

/*
 * Returns the listening descriptor of server, or -1 if invalid.
 */
int
ol_control_server_fd(
	const struct ol_control_server *server)
{
	/* Returns -1 for NULL handles. */
	if (server == NULL)
		return -1;

	/* Reports the listening descriptor. */
	return server->listen_fd;
}

/*
 * Returns the number of pollfd slots needed by server (listener plus clients).
 */
size_t
ol_control_server_poll_count(
	const struct ol_control_server *server)
{
	size_t count;
	size_t i;

	/* Returns 0 when no server handle is active. */
	if (server == NULL || server->listen_fd < 0)
		return 0U;

	/* Counts listener plus each active client descriptor. */
	count = 1U;
	for (i = 0U; i < OL_CONTROL_CLIENTS_MAX; i++) {
		if (server->clients[i].fd >= 0)
			count++;
	}

	/* Reports total pollfd entries required. */
	return count;
}

/*
 * Populates pollfds up to capacity and returns the number of entries written.
 */
size_t
ol_control_server_fill_poll(
	struct ol_control_server *server,
	void *pollfds,
	size_t capacity)
{
	struct pollfd *fds;
	size_t used;
	size_t i;

	/* Validates arguments before populating poll descriptors. */
	if (server == NULL || pollfds == NULL || capacity == 0U || server->listen_fd < 0)
		return 0U;
	fds = (struct pollfd *)pollfds;

	/* Adds the listening socket first. */
	used = 0U;
	fds[used].fd = server->listen_fd;
	fds[used].events = POLLIN;
	fds[used].revents = 0;
	used++;

	/* Adds each connected client with POLLIN and optional POLLOUT. */
	for (i = 0U; i < OL_CONTROL_CLIENTS_MAX && used < capacity; i++) {
		if (server->clients[i].fd < 0)
			continue;
		fds[used].fd = server->clients[i].fd;
		fds[used].events = POLLIN;
		if (server->clients[i].out_len > 0U)
			fds[used].events |= POLLOUT;
		fds[used].revents = 0;
		used++;
	}

	/* Reports the number of pollfd entries filled. */
	return used;
}

/*
 * Processes I/O readiness across the server's poll descriptors and flushes
 * coalesced watch events.
 *
 * Returns 0 on success or an errno value on internal allocation errors.
 */
int
ol_control_server_step(
	struct ol_control_server *server,
	const void *pollfds,
	size_t nfds,
	int64_t now_ms,
	const char *status_json,
	size_t status_len)
{
	const struct pollfd *fds;
	size_t p;
	size_t i;

	/* Validates server handle before servicing descriptors. */
	if (server == NULL)
		return EINVAL;
	fds = (const struct pollfd *)pollfds;

	/* Accepts new clients and services active client sockets matching pollfds. */
	for (p = 0U; p < nfds; p++) {
		if (fds[p].revents == 0)
			continue;
		if (fds[p].fd == server->listen_fd) {
			control_server_accept(server);
			continue;
		}
		for (i = 0U; i < OL_CONTROL_CLIENTS_MAX; i++) {
			if (server->clients[i].fd != fds[p].fd)
				continue;
			if ((fds[p].revents & (POLLERR | POLLNVAL)) != 0) {
				control_server_drop_client(server, i);
				break;
			}
			if ((fds[p].revents & POLLOUT) != 0)
				control_server_write_client(server, i);
			if (server->clients[i].fd >= 0 && (fds[p].revents & (POLLIN | POLLHUP)) != 0)
				control_server_read_client(server, i, now_ms, status_json, status_len);
			break;
		}
	}

	/* Flushes any coalesced watch notifications due at now_ms. */
	return ol_control_server_flush_watches(server, now_ms, status_json, status_len);
}

/*
 * Pops the next queued incoming request from clients.
 *
 * Returns 1 with req populated (caller frees req->json) or 0 when empty.
 */
int
ol_control_server_take(
	struct ol_control_server *server,
	struct ol_control_request *req)
{
	/* Validates arguments before popping from the queue. */
	if (server == NULL || req == NULL)
		return 0;
	memset(req, 0, sizeof(*req));
	if (server->inq_count == 0U)
		return 0;

	/* Transfers ownership of the oldest queued request to the caller. */
	*req = server->inq[0];
	if (server->inq_count > 1U) {
		memmove(&server->inq[0],
			&server->inq[1],
			(server->inq_count - 1U) * sizeof(server->inq[0]));
	}
	server->inq_count--;

	/* Reports that a request was returned. */
	return 1;
}

/*
 * Queues a reply frame for client_id, closing the client if its 256 KiB output
 * buffer would overflow.
 */
int
ol_control_server_reply(
	struct ol_control_server *server,
	uint64_t client_id,
	unsigned op,
	uint32_t request,
	const char *json,
	size_t length)
{
	size_t i;
	int error;

	/* Validates arguments and payload size bounds. */
	if (server == NULL || length > OL_CONTROL_PAYLOAD_MAX)
		return EINVAL;

	/* Finds the target client and appends the encoded reply frame. */
	for (i = 0U; i < OL_CONTROL_CLIENTS_MAX; i++) {
		if (server->clients[i].fd < 0 || server->clients[i].id != client_id)
			continue;
		error = control_queue_frame(&server->clients[i].outbuf,
					    &server->clients[i].out_len,
					    &server->clients[i].out_cap,
					    OL_CONTROL_OUTBUF_MAX,
					    op,
					    request,
					    json,
					    length);
		if (error != 0) {
			control_server_drop_client(server, i);
			return error;
		}
		control_server_write_client(server, i);
		return 0;
	}

	/* Client already disconnected before the reply was sent. */
	return ENOENT;
}

/*
 * Sends an OL_OP_RESULT frame containing {"error":error_code} to client_id.
 */
int
ol_control_server_reply_error(
	struct ol_control_server *server,
	uint64_t client_id,
	uint32_t request,
	int error_code)
{
	char body[64];
	int n;

	/* Formats the compact RESULT JSON payload. */
	n = snprintf(body, sizeof(body), "{\"error\":%d}", error_code);
	if (n < 0 || (size_t)n >= sizeof(body))
		return EINVAL;

	/* Sends the formatted RESULT frame. */
	return ol_control_server_reply(server, client_id, OL_OP_RESULT, request, body, (size_t)n);
}

/*
 * Marks all watching clients dirty so the next coalesced status update is sent.
 */
void
ol_control_server_notify_status(
	struct ol_control_server *server)
{
	size_t i;

	/* Ignores NULL servers safely. */
	if (server == NULL)
		return;

	/* Marks every subscribed watch client for a coalesced status frame. */
	for (i = 0U; i < OL_CONTROL_CLIENTS_MAX; i++) {
		if (server->clients[i].fd >= 0 && server->clients[i].watching != 0)
			server->clients[i].watch_status_dirty = 1;
	}
}

/*
 * Records a store-changed notification for account_id and serial on all
 * watching clients, coalescing repeated changes to the same account.
 */
void
ol_control_server_notify_store(
	struct ol_control_server *server,
	const char *account_id,
	uint64_t serial)
{
	size_t i;
	size_t j;

	/* Validates server and account identifier. */
	if (server == NULL || account_id == NULL || account_id[0] == '\0')
		return;

	/* Appends or updates the coalesced entry on each watching client. */
	for (i = 0U; i < OL_CONTROL_CLIENTS_MAX; i++) {
		struct control_server_client *cl;
		int updated;

		cl = &server->clients[i];
		if (cl->fd < 0 || cl->watching == 0)
			continue;

		updated = 0;
		for (j = 0U; j < cl->store_count; j++) {
			if (strcmp(cl->store_pending[j].account, account_id) == 0) {
				cl->store_pending[j].serial = serial;
				updated = 1;
				break;
			}
		}
		if (updated != 0)
			continue;
		if (cl->store_count < CONTROL_STORE_PENDING_MAX) {
			(void)snprintf(cl->store_pending[cl->store_count].account,
				       sizeof(cl->store_pending[cl->store_count].account),
				       "%s",
				       account_id);
			cl->store_pending[cl->store_count].serial = serial;
			cl->store_count++;
		}
	}
}

/*
 * Flushes coalesced status and store-changed frames whose 200 ms interval has
 * elapsed, closing any client whose output buffer exceeds 256 KiB.
 */
int
ol_control_server_flush_watches(
	struct ol_control_server *server,
	int64_t now_ms,
	const char *status_json,
	size_t status_len)
{
	size_t i;
	size_t j;
	int error;

	/* Validates server handle before flushing clients. */
	if (server == NULL)
		return EINVAL;

	/* Checks each watching client for expired 200 ms coalesce windows. */
	for (i = 0U; i < OL_CONTROL_CLIENTS_MAX; i++) {
		struct control_server_client *cl;

		cl = &server->clients[i];
		if (cl->fd < 0 || cl->watching == 0)
			continue;

		/* Sends at most one status snapshot per 200 ms window. */
		if (cl->watch_status_dirty != 0 &&
		    status_json != NULL &&
		    (cl->watch_status_last_ms == 0 ||
		     now_ms - cl->watch_status_last_ms >= OL_CONTROL_WATCH_COALESCE_MS)) {
			error = control_queue_frame(&cl->outbuf,
						    &cl->out_len,
						    &cl->out_cap,
						    OL_CONTROL_OUTBUF_MAX,
						    OL_OP_WATCH,
						    0U,
						    status_json,
						    status_len);
			if (error != 0) {
				control_server_drop_client(server, i);
				continue;
			}
			cl->watch_status_dirty = 0;
			cl->watch_status_last_ms = now_ms;
		}

		/* Sends coalesced store-changed notifications per 200 ms window. */
		if (cl->store_count > 0U &&
		    (cl->watch_store_last_ms == 0 ||
		     now_ms - cl->watch_store_last_ms >= OL_CONTROL_WATCH_COALESCE_MS)) {
			for (j = 0U; j < cl->store_count; j++) {
				char body[128];
				int n;

				n = snprintf(body,
					     sizeof(body),
					     "{\"account\":\"%s\",\"serial\":%llu}",
					     cl->store_pending[j].account,
					     (unsigned long long)cl->store_pending[j].serial);
				if (n < 0 || (size_t)n >= sizeof(body))
					continue;
				error = control_queue_frame(&cl->outbuf,
							    &cl->out_len,
							    &cl->out_cap,
							    OL_CONTROL_OUTBUF_MAX,
							    OL_OP_STORE_CHANGED,
							    0U,
							    body,
							    (size_t)n);
				if (error != 0) {
					control_server_drop_client(server, i);
					break;
				}
			}
			if (cl->fd >= 0) {
				cl->store_count = 0U;
				cl->watch_store_last_ms = now_ms;
			}
		}

		/* Flushes queued bytes immediately when writable. */
		if (cl->fd >= 0 && cl->out_len > 0U)
			control_server_write_client(server, i);
	}

	/* Succeeded: due watch notifications queued. */
	return 0;
}

/*
 * Reports whether any connected client currently holds an active FRONT lease
 * matching stream (or all streams when stream is NULL or lease stream is empty).
 */
int
ol_control_server_has_front(
	struct ol_control_server *server,
	int64_t now_ms,
	const char *stream)
{
	size_t i;

	/* Returns 0 without a server handle. */
	if (server == NULL)
		return 0;

	/* Scans connected clients for an unexpired FRONT lease. */
	for (i = 0U; i < OL_CONTROL_CLIENTS_MAX; i++) {
		const struct control_server_client *cl;

		cl = &server->clients[i];
		if (cl->fd < 0 || cl->front_until_ms <= now_ms)
			continue;
		if (cl->front_stream[0] == '\0' || stream == NULL || strcmp(cl->front_stream, stream) == 0)
			return 1;
	}

	/* No active front window matched. */
	return 0;
}

/*
 * Reports whether client_id is currently connected to server (1) or has
 * disconnected (0).
 */
int
ol_control_server_has_client(
	const struct ol_control_server *server,
	uint64_t client_id)
{
	size_t i;

	/* Rejects invalid handles or zero client identifiers. */
	if (server == NULL || client_id == 0U)
		return 0;

	/* Scans active client slots for the matching connection ID. */
	for (i = 0U; i < OL_CONTROL_CLIENTS_MAX; i++) {
		if (server->clients[i].fd >= 0 && server->clients[i].id == client_id)
			return 1;
	}

	/* Client connection is no longer present. */
	return 0;
}

/*
 * Sets or refreshes the active FRONT lease on client_id until until_ms.
 */
void
ol_control_server_set_front(
	struct ol_control_server *server,
	uint64_t client_id,
	int64_t until_ms,
	const char *stream)
{
	size_t i;

	/* Ignores NULL servers safely. */
	if (server == NULL)
		return;

	/* Updates the matching client's front deadline and stream filter. */
	for (i = 0U; i < OL_CONTROL_CLIENTS_MAX; i++) {
		if (server->clients[i].fd < 0 || server->clients[i].id != client_id)
			continue;
		server->clients[i].front_until_ms = until_ms;
		if (stream != NULL && stream[0] != '\0')
			(void)snprintf(server->clients[i].front_stream, sizeof(server->clients[i].front_stream), "%s", stream);
		else
			server->clients[i].front_stream[0] = '\0';
		return;
	}
}

/*
 * Returns milliseconds until the next coalesced watch send or FRONT expiry,
 * or -1 when no watch timer is pending.
 */
int
ol_control_server_next_timeout(
	const struct ol_control_server *server,
	int64_t now_ms)
{
	int best;
	size_t i;

	/* Returns -1 when no server is open. */
	if (server == NULL)
		return -1;

	/* Inspects pending watch flushes across all connected clients. */
	best = -1;
	for (i = 0U; i < OL_CONTROL_CLIENTS_MAX; i++) {
		const struct control_server_client *cl;
		int64_t due;
		int wait_ms;

		cl = &server->clients[i];
		if (cl->fd < 0)
			continue;
		if (cl->watching != 0 && cl->watch_status_dirty != 0) {
			due = cl->watch_status_last_ms == 0 ? now_ms : (cl->watch_status_last_ms + OL_CONTROL_WATCH_COALESCE_MS);
			wait_ms = due <= now_ms ? 0 : (int)(due - now_ms);
			if (best < 0 || wait_ms < best)
				best = wait_ms;
		}
		if (cl->watching != 0 && cl->store_count > 0U) {
			due = cl->watch_store_last_ms == 0 ? now_ms : (cl->watch_store_last_ms + OL_CONTROL_WATCH_COALESCE_MS);
			wait_ms = due <= now_ms ? 0 : (int)(due - now_ms);
			if (best < 0 || wait_ms < best)
				best = wait_ms;
		}
		if (cl->front_until_ms > now_ms) {
			int64_t diff;

			diff = cl->front_until_ms - now_ms;
			wait_ms = diff > INT_MAX ? INT_MAX : (int)diff;
			if (best < 0 || wait_ms < best)
				best = wait_ms;
		}
	}

	/* Reports shortest pending timer or -1 when idle. */
	return best;
}

/*
 * Closes the listening socket and all connected clients, unlinking the socket
 * path if created.
 */
void
ol_control_server_close(
	struct ol_control_server *server)
{
	size_t i;

	/* Ignores NULL servers safely. */
	if (server == NULL)
		return;

	/* Closes every connected client and pending queued request. */
	for (i = 0U; i < OL_CONTROL_CLIENTS_MAX; i++) {
		if (server->clients[i].fd >= 0)
			control_server_drop_client(server, i);
	}
	for (i = 0U; i < server->inq_count; i++)
		control_wipe_free(server->inq[i].json, server->inq[i].length);
	free(server->inq);
	if (server->listen_fd >= 0)
		(void)close(server->listen_fd);
	if (server->socket_path != NULL) {
		(void)unlink(server->socket_path);
		free(server->socket_path);
	}
	free(server);
}

/* Reads CLOCK_MONOTONIC in milliseconds. */
static int64_t
control_clock_ms(void)
{
	struct timespec ts;

	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
		return 0;

	return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
}

/* Marks a file descriptor non-blocking and closed on exec. */
static int
control_set_nonblock_cloexec(
	int fd)
{
	int flags;

	flags = fcntl(fd, F_GETFL, 0);
	if (flags >= 0)
		(void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
	(void)fcntl(fd, F_SETFD, FD_CLOEXEC);
	return 0;
}

/* Wipes a buffer that may hold a secret of a request, and frees it; NULL is fine. */
static void
control_wipe_free(
	void *buffer,
	size_t size)
{
	if (buffer == NULL)
		return;
	explicit_bzero(buffer, size);
	free(buffer);
}

/* Writes one wake byte onto a non-blocking pipe. */
static void
control_wake_write(
	int fd)
{
	const char byte = 1;
	ssize_t written;

	if (fd < 0)
		return;
	written = write(fd, &byte, 1U);
	(void)written;
}

/* Drains all pending bytes from a non-blocking wakeup pipe. */
static void
control_wake_drain(
	int fd)
{
	char buf[64];
	ssize_t got;

	if (fd < 0)
		return;
	for (;;) {
		got = read(fd, buf, sizeof(buf));
		if (got <= 0)
			break;
	}
}

/* Checks that a kind name is safe for use as a single directory component. */
static int
control_valid_kind_name(
	const char *kind)
{
	size_t i;

	if (kind == NULL || kind[0] == '\0')
		return 0;
	for (i = 0U; kind[i] != '\0'; i++) {
		unsigned char ch;

		ch = (unsigned char)kind[i];
		if ((ch >= 'a' && ch <= 'z') ||
		    (ch >= '0' && ch <= '9') ||
		    ch == '-' ||
		    ch == '_') {
			continue;
		}
		return 0;
	}
	return 1;
}

/* Creates path as a directory with mode if missing, verifying it is a directory. */
static int
control_mkdir_mode(
	const char *path,
	mode_t mode)
{
	struct stat st;

	if (mkdir(path, mode) == 0)
		return 0;
	if (errno != EEXIST)
		return errno;
	if (stat(path, &st) != 0)
		return errno;
	if (!S_ISDIR(st.st_mode))
		return ENOTDIR;
	return 0;
}

/* Decodes a 16-bit little-endian integer. */
static uint16_t
control_get16(
	const unsigned char *buf)
{
	return (uint16_t)((uint16_t)buf[0] | ((uint16_t)buf[1] << 8U));
}

/* Decodes a 32-bit little-endian integer. */
static uint32_t
control_get32(
	const unsigned char *buf)
{
	return (uint32_t)buf[0] |
	       ((uint32_t)buf[1] << 8U) |
	       ((uint32_t)buf[2] << 16U) |
	       ((uint32_t)buf[3] << 24U);
}

/* Encodes a 16-bit little-endian integer. */
static void
control_put16(
	unsigned char *buf,
	uint16_t val)
{
	buf[0] = (unsigned char)(val & 0xffU);
	buf[1] = (unsigned char)((val >> 8U) & 0xffU);
}

/* Encodes a 32-bit little-endian integer. */
static void
control_put32(
	unsigned char *buf,
	uint32_t val)
{
	buf[0] = (unsigned char)(val & 0xffU);
	buf[1] = (unsigned char)((val >> 8U) & 0xffU);
	buf[2] = (unsigned char)((val >> 16U) & 0xffU);
	buf[3] = (unsigned char)((val >> 24U) & 0xffU);
}

/* Encodes a 16-byte wire header. */
static void
control_encode_header(
	unsigned char hdr[OL_CONTROL_HEADER_SIZE],
	unsigned op,
	uint32_t length,
	uint32_t request)
{
	control_put32(hdr, OL_CONTROL_MAGIC);
	control_put16(hdr + 4, (uint16_t)OL_CONTROL_VERSION);
	control_put16(hdr + 6, (uint16_t)op);
	control_put32(hdr + 8, length);
	control_put32(hdr + 12, request);
}

/* Decodes and validates a 16-byte wire header. */
static int
control_decode_header(
	const unsigned char hdr[OL_CONTROL_HEADER_SIZE],
	struct control_frame_hdr *out)
{
	out->magic = control_get32(hdr);
	out->version = control_get16(hdr + 4);
	out->op = control_get16(hdr + 6);
	out->length = control_get32(hdr + 8);
	out->request = control_get32(hdr + 12);

	if (out->magic != OL_CONTROL_MAGIC)
		return EPROTO;
	if (out->version != OL_CONTROL_VERSION)
		return EPROTO;
	if (out->length > OL_CONTROL_PAYLOAD_MAX)
		return EMSGSIZE;

	return 0;
}

/* Appends bytes to a growable buffer subject to limit. */
static int
control_append_bytes(
	unsigned char **buf,
	size_t *len,
	size_t *cap,
	size_t limit,
	const void *data,
	size_t data_len)
{
	size_t need;
	size_t new_cap;
	unsigned char *grown;

	if (data_len > limit || *len > limit - data_len)
		return ENOBUFS;
	need = *len + data_len;
	if (need > *cap) {
		new_cap = *cap == 0U ? 1024U : *cap;
		while (new_cap < need) {
			if (new_cap > limit / 2U)
				new_cap = limit;
			else
				new_cap *= 2U;
		}
		/* By hand, because realloc would leave the old bytes where they were. */
		grown = malloc(new_cap);
		if (grown == NULL)
			return ENOMEM;
		if (*len != 0U)
			memcpy(grown, *buf, *len);
		control_wipe_free(*buf, *cap);
		*buf = grown;
		*cap = new_cap;
	}
	if (data_len > 0U)
		memcpy(*buf + *len, data, data_len);
	*len = need;
	return 0;
}

/* Encodes and appends one frame to an output buffer bounded by limit. */
static int
control_queue_frame(
	unsigned char **buf,
	size_t *len,
	size_t *cap,
	size_t limit,
	unsigned op,
	uint32_t request,
	const char *json,
	size_t json_len)
{
	unsigned char hdr[OL_CONTROL_HEADER_SIZE];
	int error;

	if (json_len > OL_CONTROL_PAYLOAD_MAX)
		return EMSGSIZE;
	if (OL_CONTROL_HEADER_SIZE + json_len > limit ||
	    *len > limit - (OL_CONTROL_HEADER_SIZE + json_len)) {
		return ENOBUFS;
	}
	control_encode_header(hdr, op, (uint32_t)json_len, request);
	error = control_append_bytes(buf, len, cap, limit, hdr, sizeof(hdr));
	if (error != 0)
		return error;
	if (json_len > 0U && json != NULL)
		error = control_append_bytes(buf, len, cap, limit, json, json_len);
	return error;
}

/* Closes a server client slot and frees its buffers. */
static void
control_server_drop_client(
	struct ol_control_server *server,
	size_t idx)
{
	struct control_server_client *cl;

	cl = &server->clients[idx];
	if (cl->fd >= 0)
		(void)close(cl->fd);
	control_wipe_free(cl->inbuf, cl->in_cap);
	control_wipe_free(cl->outbuf, cl->out_cap);
	memset(cl, 0, sizeof(*cl));
	cl->fd = -1;
}

/* Accepts pending client connections, verifying peer uid and slot limits. */
static void
control_server_accept(
	struct ol_control_server *server)
{
	int client_fd;
	uid_t peer_uid;
	gid_t peer_gid;
	size_t i;
	size_t free_idx;

	for (;;) {
		client_fd = accept(server->listen_fd, NULL, NULL);
		if (client_fd < 0)
			break;

		/* Verifies the peer effective UID matches this daemon's UID. */
		if (getpeereid(client_fd, &peer_uid, &peer_gid) != 0 || peer_uid != geteuid()) {
			(void)close(client_fd);
			continue;
		}

		/* Finds an unused slot among the 16 concurrent client limit. */
		free_idx = OL_CONTROL_CLIENTS_MAX;
		for (i = 0U; i < OL_CONTROL_CLIENTS_MAX; i++) {
			if (server->clients[i].fd < 0) {
				free_idx = i;
				break;
			}
		}
		if (free_idx >= OL_CONTROL_CLIENTS_MAX) {
			(void)close(client_fd);
			continue;
		}

		(void)control_set_nonblock_cloexec(client_fd);
		memset(&server->clients[free_idx], 0, sizeof(server->clients[free_idx]));
		server->clients[free_idx].fd = client_fd;
		server->clients[free_idx].id = server->next_client_id;
		server->next_client_id++;
		if (server->next_client_id == 0U)
			server->next_client_id = 1U;
	}
}

/* Appends a parsed client request to the server's incoming queue. */
static int
control_server_push_request(
	struct ol_control_server *server,
	uint64_t client_id,
	unsigned op,
	uint32_t request,
	const char *json,
	size_t length)
{
	char *copy;
	size_t new_cap;
	struct ol_control_request *grown;

	if (server->inq_count >= CONTROL_SERVER_INQ_MAX)
		return ENOBUFS;
	if (server->inq_count == server->inq_cap) {
		new_cap = server->inq_cap == 0U ? 16U : (server->inq_cap * 2U);
		grown = realloc(server->inq, new_cap * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		server->inq = grown;
		server->inq_cap = new_cap;
	}
	copy = malloc(length + 1U);
	if (copy == NULL)
		return ENOMEM;
	if (length > 0U && json != NULL)
		memcpy(copy, json, length);
	copy[length] = '\0';

	server->inq[server->inq_count].client_id = client_id;
	server->inq[server->inq_count].op = op;
	server->inq[server->inq_count].request = request;
	server->inq[server->inq_count].json = copy;
	server->inq[server->inq_count].length = length;
	server->inq_count++;
	return 0;
}

/* Dispatches one complete incoming frame from client idx. */
static int
control_server_handle_frame(
	struct ol_control_server *server,
	size_t idx,
	const struct control_frame_hdr *hdr,
	const unsigned char *body,
	int64_t now_ms,
	const char *status_json,
	size_t status_len)
{
	struct control_server_client *cl;
	const char *json_text;
	size_t json_len;
	int error;

	cl = &server->clients[idx];
	json_text = hdr->length > 0U ? (const char *)body : "{}";
	json_len = hdr->length > 0U ? hdr->length : 2U;

	/* Handles HELLO and WATCH directly or forwards daemon commands to inq. */
	if (hdr->op == OL_OP_HELLO) {
		char reply_json[128];
		int n;

		n = snprintf(reply_json, sizeof(reply_json), "{\"error\":0,\"kind\":\"%s\"}", server->kind_name);
		if (n < 0 || (size_t)n >= sizeof(reply_json))
			return EINVAL;
		error = control_queue_frame(&cl->outbuf,
					    &cl->out_len,
					    &cl->out_cap,
					    OL_CONTROL_OUTBUF_MAX,
					    OL_OP_RESULT,
					    hdr->request,
					    reply_json,
					    (size_t)n);
		if (error != 0)
			return error;
		control_server_write_client(server, idx);
		return 0;
	}

	if (hdr->op == OL_OP_WATCH) {
		cl->watching = 1;
		cl->watch_status_dirty = 1;
		error = control_queue_frame(&cl->outbuf,
					    &cl->out_len,
					    &cl->out_cap,
					    OL_CONTROL_OUTBUF_MAX,
					    OL_OP_RESULT,
					    hdr->request,
					    "{\"error\":0}",
					    11U);
		if (error != 0)
			return error;
		if (status_json != NULL) {
			error = control_queue_frame(&cl->outbuf,
						    &cl->out_len,
						    &cl->out_cap,
						    OL_CONTROL_OUTBUF_MAX,
						    OL_OP_WATCH,
						    0U,
						    status_json,
						    status_len);
			if (error != 0)
				return error;
			cl->watch_status_dirty = 0;
			cl->watch_status_last_ms = now_ms;
		}
		control_server_write_client(server, idx);
		return 0;
	}

	/* Enqueues all remaining ops (STATUS, SYNC, PAUSE, FRONT, kind ops, etc.) for daemon handling. */
	return control_server_push_request(server, cl->id, hdr->op, hdr->request, json_text, json_len);
}

/* Reads available bytes from client idx and processes complete frames. */
static void
control_server_read_client(
	struct ol_control_server *server,
	size_t idx,
	int64_t now_ms,
	const char *status_json,
	size_t status_len)
{
	struct control_server_client *cl;
	unsigned char chunk[4096];
	ssize_t got;
	int error;

	cl = &server->clients[idx];
	for (;;) {
		got = read(cl->fd, chunk, sizeof(chunk));
		if (got < 0) {
			if (errno == EINTR)
				continue;
			if (errno == EAGAIN || errno == EWOULDBLOCK)
				break;
			control_server_drop_client(server, idx);
			return;
		}
		if (got == 0) {
			control_server_drop_client(server, idx);
			return;
		}
		error = control_append_bytes(&cl->inbuf,
					     &cl->in_len,
					     &cl->in_cap,
					     OL_CONTROL_HEADER_SIZE + OL_CONTROL_PAYLOAD_MAX,
					     chunk,
					     (size_t)got);
		explicit_bzero(chunk, (size_t)got);
		if (error != 0) {
			control_server_drop_client(server, idx);
			return;
		}

		/* Parses as many complete frames as have arrived. */
		while (cl->in_len >= OL_CONTROL_HEADER_SIZE) {
			struct control_frame_hdr hdr;
			size_t total;

			error = control_decode_header(cl->inbuf, &hdr);
			if (error != 0) {
				control_server_drop_client(server, idx);
				return;
			}
			total = OL_CONTROL_HEADER_SIZE + (size_t)hdr.length;
			if (cl->in_len < total)
				break;
			error = control_server_handle_frame(server,
							    idx,
							    &hdr,
							    cl->inbuf + OL_CONTROL_HEADER_SIZE,
							    now_ms,
							    status_json,
							    status_len);
			if (error != 0 || cl->fd < 0) {
				if (cl->fd >= 0)
					control_server_drop_client(server, idx);
				return;
			}
			/* The frame that was taken goes, and no copy of it stays behind the rest. */
			if (cl->in_len > total)
				memmove(cl->inbuf, cl->inbuf + total, cl->in_len - total);
			explicit_bzero(cl->inbuf + (cl->in_len - total), total);
			cl->in_len -= total;
		}
	}
}

/* Flushes buffered outgoing bytes on client idx without blocking. */
static void
control_server_write_client(
	struct ol_control_server *server,
	size_t idx)
{
	struct control_server_client *cl;
	ssize_t wrote;

	cl = &server->clients[idx];
	while (cl->out_len > 0U) {
		wrote = write(cl->fd, cl->outbuf, cl->out_len);
		if (wrote < 0) {
			if (errno == EINTR)
				continue;
			if (errno == EAGAIN || errno == EWOULDBLOCK)
				return;
			control_server_drop_client(server, idx);
			return;
		}
		if (wrote == 0)
			return;
		if ((size_t)wrote < cl->out_len)
			memmove(cl->outbuf, cl->outbuf + wrote, cl->out_len - (size_t)wrote);
		explicit_bzero(cl->outbuf + (cl->out_len - (size_t)wrote), (size_t)wrote);
		cl->out_len -= (size_t)wrote;
	}
}

/* Compares two ol_status snapshots (ignoring version) to detect changes. */
static int
control_status_equal(
	const struct ol_status *left,
	const struct ol_status *right)
{
	size_t i;
	int same_work;

	if (left->running != right->running || left->count != right->count || left->more != right->more)
		return 0;
	for (i = 0U; i < left->count; i++) {
		const struct ol_status_account *a;
		const struct ol_status_account *b;

		a = &left->accounts[i];
		b = &right->accounts[i];
		if (strcmp(a->id, b->id) != 0 ||
		    strcmp(a->phase, b->phase) != 0 ||
		    strcmp(a->error, b->error) != 0 ||
		    a->last != b->last ||
		    a->pending != b->pending ||
		    a->blocked != b->blocked ||
		    a->skipped != b->skipped ||
		    a->total != b->total ||
		    a->done != b->done ||
		    a->paused != b->paused) {
			return 0;
		}

		/* A change of the work alone is a change too. */
		same_work = ol_work_equal(&a->work, &b->work);
		if (same_work == 0)
			return 0;
	}
	return 1;
}

/* Keeps a percent read from the wire between -1 and 99. */
static int
control_percent(
	int64_t number)
{
	/* What is below the range is unknown. */
	if (number < 0)
		return -1;

	/* Work that is told of is never all through. */
	if (number > 99)
		return 99;

	/* Succeeded: the percent. */
	return (int)number;
}

/* Reads a member holding an array of exactly count whole numbers; EINVAL without one. */
static int
control_numbers_from_json(
	struct mj_value *object,
	const char *key,
	int64_t *numbers,
	size_t count)
{
	struct mj_value *array;
	struct mj_value *element;
	long long number;
	char *end;
	size_t at;

	/* The member must be an array. */
	array = ol_json_array(object, key);
	if (array == NULL)
		return EINVAL;

	/* Takes each element as a whole number. */
	at = 0U;
	for (element = array->child; element != NULL; element = element->next) {
		if (at == count)
			return EINVAL;
		if (element->type != MJ_NUMBER || element->text == NULL)
			return EINVAL;
		errno = 0;
		number = strtoll(element->text, &end, 10);
		if (errno != 0 || end == element->text || *end != '\0')
			return EINVAL;
		numbers[at] = (int64_t)number;
		at++;
	}

	/* A shorter array says less than was asked for. */
	if (at != count)
		return EINVAL;

	/* Succeeded: every number is read. */
	return 0;
}

/* Adds a member holding an array of whole numbers. */
static int
control_numbers_to_json(
	struct mj_value *object,
	const char *key,
	const int64_t *numbers,
	size_t count)
{
	struct mj_value *array;
	struct mj_value *element;
	char text[32];
	size_t at;
	int error;

	/* The array hangs on the object, which frees it from here on. */
	array = mj_new(MJ_ARRAY);
	if (array == NULL)
		return ENOMEM;
	error = mj_attach(object, key, array);
	if (error != 0) {
		mj_free(array);
		return ENOMEM;
	}

	/* One number element after another. */
	for (at = 0U; at < count; at++) {
		element = mj_new(MJ_NUMBER);
		if (element == NULL)
			return ENOMEM;
		(void)snprintf(text, sizeof(text), "%lld", (long long)numbers[at]);
		element->text = strdup(text);
		if (element->text == NULL) {
			mj_free(element);
			return ENOMEM;
		}
		mj_append(array, element);
	}

	/* Succeeded: the object holds the array. */
	return 0;
}

/* Reads "up" or "down": the files through, all of them and the percent of their bytes. */
static void
control_batch_from_json(
	struct mj_value *object,
	const char *key,
	int64_t *files,
	int64_t *all,
	int *percent)
{
	int64_t numbers[3];
	int error;

	/* A member that does not read, or has no file, says there is none. */
	error = control_numbers_from_json(object, key, numbers, 3U);
	if (error != 0 || numbers[0] < 0 || numbers[1] <= 0)
		return;

	*files = numbers[0];
	*all = numbers[1];
	*percent = control_percent(numbers[2]);
}

/* Adds "up" or "down"; nothing when there is no file. */
static int
control_batch_to_json(
	struct mj_value *object,
	const char *key,
	int64_t files,
	int64_t all,
	int percent)
{
	int64_t numbers[3];
	int error;

	/* Without a file the member is left out. */
	if (all <= 0)
		return 0;
	numbers[0] = files;
	numbers[1] = all;
	numbers[2] = percent;
	error = control_numbers_to_json(object, key, numbers, 3U);
	if (error != 0)
		return error;

	/* Succeeded: the member is added. */
	return 0;
}

/* Reads an account's "work"; a part that does not read is left as none. */
static void
control_work_from_json(
	struct mj_value *account,
	struct ol_work *work)
{
	struct mj_value *object;
	int64_t numbers[2];
	int64_t number;
	int error;

	/* An account without work has no member. */
	object = ol_json_object(account, "work");
	if (object == NULL)
		return;

	/* The list: how many are known, of how many. */
	error = control_numbers_from_json(object, "list", numbers, 2U);
	if (error == 0 && numbers[0] >= 0 && numbers[1] >= -1) {
		work->listing = 1;
		work->list_done = numbers[0];
		work->list_total = numbers[1];
		error = ol_json_integer(object, "first", &number);
		if (error == 0 && number == 1)
			work->first = 1;
	}

	error = ol_json_integer(object, "no_room", &number);
	if (error == 0 && number == 1)
		work->no_room = 1;

	/* The changes being sent and the files being fetched. */
	control_batch_from_json(object, "up", &work->up_files, &work->up_all, &work->up_percent);
	control_batch_from_json(object, "down", &work->down_files, &work->down_all, &work->down_percent);

	/* The percent of both, which only sent and fetched files have. */
	if (work->up_all == 0 && work->down_all == 0)
		return;
	error = ol_json_integer(object, "percent", &number);
	if (error == 0)
		work->percent = control_percent(number);
}

/* Adds an account's "work" to its status object; nothing when there is none. */
static int
control_work_to_json(
	struct mj_value *account,
	const struct ol_work *work)
{
	struct mj_value *object;
	int64_t numbers[2];
	int error;

	/* An account without work says nothing of it. */
	if (work->listing == 0 && work->up_all <= 0 && work->down_all <= 0 && work->no_room == 0)
		return 0;

	/* The object hangs on the account, which frees it from here on. */
	object = mj_new(MJ_OBJECT);
	if (object == NULL)
		return ENOMEM;
	error = mj_attach(account, "work", object);
	if (error != 0) {
		mj_free(object);
		return ENOMEM;
	}

	/* The list, while one is not through. */
	if (work->listing != 0) {
		numbers[0] = work->list_done;
		numbers[1] = work->list_total;
		error = control_numbers_to_json(object, "list", numbers, 2U);
		if (error != 0)
			return error;
		error = ol_json_set_integer(object, "first", work->first != 0 ? 1 : 0);
		if (error != 0)
			return error;
	}

	if (work->no_room != 0) {
		error = ol_json_set_integer(object, "no_room", 1);
		if (error != 0)
			return error;
	}

	/* The changes being sent and the files being fetched. */
	error = control_batch_to_json(object, "up", work->up_files, work->up_all, work->up_percent);
	if (error != 0)
		return error;
	error = control_batch_to_json(object, "down", work->down_files, work->down_all, work->down_percent);
	if (error != 0)
		return error;

	/* The percent of both, when anything is sent or fetched. */
	if (work->up_all > 0 || work->down_all > 0) {
		error = ol_json_set_integer(object, "percent", work->percent);
		if (error != 0)
			return error;
	}

	/* Succeeded: the work is in the status. */
	return 0;
}

/* Appends an answer string to watch->answers while holding watch->lock. */
static void
control_watch_push_answer_locked(
	struct ol_watch *watch,
	size_t kind,
	uint32_t request,
	const char *json)
{
	size_t len;
	char *copy;

	if (watch->answer_count >= CONTROL_WATCH_ANSWERS_MAX)
		return;
	len = strlen(json);
	copy = malloc(len + 1U);
	if (copy == NULL)
		return;
	memcpy(copy, json, len + 1U);

	watch->answers[watch->answer_count].kind = kind;
	watch->answers[watch->answer_count].request = request;
	watch->answers[watch->answer_count].json = copy;
	watch->answer_count++;
}

/* Appends a synthetic {"error":err} answer while holding watch->lock. */
static void
control_watch_push_error_locked(
	struct ol_watch *watch,
	size_t kind,
	uint32_t request,
	int err)
{
	char json[64];

	(void)snprintf(json, sizeof(json), "{\"error\":%d}", err);
	control_watch_push_answer_locked(watch, kind, request, json);
}

/* Appends a store-changed entry while holding watch->lock. */
static void
control_watch_push_store_locked(
	struct ol_watch *watch,
	size_t kind,
	const char *account)
{
	size_t i;

	for (i = 0U; i < watch->store_count; i++) {
		if (watch->stores[i].kind == kind && strcmp(watch->stores[i].account, account) == 0)
			return;
	}
	if (watch->store_count >= CONTROL_WATCH_STORE_MAX)
		return;
	watch->stores[watch->store_count].kind = kind;
	(void)snprintf(watch->stores[watch->store_count].account,
		       sizeof(watch->stores[watch->store_count].account),
		       "%s",
		       account);
	watch->store_count++;
}

/* Closes a watcher slot, preserves previous accounts with running = 0, and fails sent requests. */
static void
control_watch_drop_slot_locked(
	struct ol_watch *watch,
	size_t idx,
	int64_t now_ms,
	int *should_notify)
{
	struct control_watch_slot *slot;
	size_t i;

	slot = &watch->slots[idx];
	if (slot->fd >= 0) {
		(void)close(slot->fd);
		slot->fd = -1;
	}
	slot->connecting = 0;
	slot->hello_sent = 0;
	slot->watch_sent = 0;
	slot->ready = 0;
	if (slot->inbuf != NULL)
		explicit_bzero(slot->inbuf, slot->in_cap);
	if (slot->outbuf != NULL)
		explicit_bzero(slot->outbuf, slot->out_cap);
	slot->in_len = 0U;
	slot->out_len = 0U;
	slot->hello_req = 0U;
	slot->watch_req = 0U;
	slot->next_connect_ms = now_ms + slot->backoff_ms;
	if (slot->backoff_ms < CONTROL_RECONNECT_MAX_MS) {
		slot->backoff_ms *= 2LL;
		if (slot->backoff_ms > CONTROL_RECONNECT_MAX_MS)
			slot->backoff_ms = CONTROL_RECONNECT_MAX_MS;
	}

	/* Preserves last known accounts while marking running = 0. */
	if (slot->status.running != 0) {
		slot->status.running = 0;
		slot->status.version++;
		slot->changed_for_get = 1;
		*should_notify = 1;
	}

	/* Completes any already-sent requests for this kind with ENOTCONN. */
	i = 0U;
	while (i < watch->send_count) {
		if (watch->send_queue[i].kind == idx && watch->send_queue[i].sent != 0) {
			control_watch_push_error_locked(watch, idx, watch->send_queue[i].request, ENOTCONN);
			control_wipe_free(watch->send_queue[i].json, watch->send_queue[i].length);
			if (i + 1U < watch->send_count) {
				memmove(&watch->send_queue[i],
					&watch->send_queue[i + 1U],
					(watch->send_count - i - 1U) * sizeof(watch->send_queue[0]));
			}
			watch->send_count--;
			*should_notify = 1;
		} else {
			i++;
		}
	}
}

/* Completes queued requests that waited 5 seconds without a live connection. */
static void
control_watch_expire_sends_locked(
	struct ol_watch *watch,
	int64_t now_ms,
	int *should_notify)
{
	size_t i;

	i = 0U;
	while (i < watch->send_count) {
		struct control_watch_send_item *item;

		item = &watch->send_queue[i];
		if (item->sent == 0 &&
		    watch->slots[item->kind].ready == 0 &&
		    now_ms - item->queued_ms >= OL_CONTROL_SEND_TIMEOUT_MS) {
			control_watch_push_error_locked(watch, item->kind, item->request, ENOTCONN);
			control_wipe_free(item->json, item->length);
			if (i + 1U < watch->send_count) {
				memmove(&watch->send_queue[i],
					&watch->send_queue[i + 1U],
					(watch->send_count - i - 1U) * sizeof(watch->send_queue[0]));
			}
			watch->send_count--;
			*should_notify = 1;
		} else {
			i++;
		}
	}
}

/* Initiates a non-blocking UNIX socket connect attempt for slot idx. */
static void
control_watch_start_connect_locked(
	struct ol_watch *watch,
	size_t idx,
	int64_t now_ms,
	int *should_notify)
{
	struct control_watch_slot *slot;
	struct sockaddr_un addr;
	size_t plen;
	int fd;
	int rc;

	slot = &watch->slots[idx];
	plen = strlen(slot->socket_path);
	if (plen >= sizeof(addr.sun_path)) {
		slot->next_connect_ms = now_ms + slot->backoff_ms;
		return;
	}

	fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0) {
		slot->next_connect_ms = now_ms + slot->backoff_ms;
		return;
	}
	(void)control_set_nonblock_cloexec(fd);

	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	memcpy(addr.sun_path, slot->socket_path, plen + 1U);
	rc = connect(fd, (const struct sockaddr *)&addr, sizeof(addr));
	if (rc == 0) {
		slot->fd = fd;
		slot->connecting = 0;

		/* A daemon that is back reports running again, so the caller must hear of it. */
		control_watch_send_pending_locked(watch, idx, now_ms, should_notify);
		return;
	}
	if (errno == EINPROGRESS) {
		slot->fd = fd;
		slot->connecting = 1;
		return;
	}

	(void)close(fd);
	control_watch_drop_slot_locked(watch, idx, now_ms, should_notify);
}

/* Queues HELLO, WATCH and pending client frames once slot idx is connected. */
static void
control_watch_send_pending_locked(
	struct ol_watch *watch,
	size_t idx,
	int64_t now_ms,
	int *should_notify)
{
	struct control_watch_slot *slot;
	size_t i;
	int error;

	slot = &watch->slots[idx];
	if (slot->fd < 0 || slot->connecting != 0)
		return;

	/* Sends HELLO and WATCH immediately upon connecting. */
	if (slot->hello_sent == 0) {
		char hello_json[128];
		int n;

		slot->hello_req = watch->next_request++;
		if (watch->next_request == 0U)
			watch->next_request = 1U;
		n = snprintf(hello_json, sizeof(hello_json), "{\"name\":\"%s\"}", watch->name);
		if (n < 0 || (size_t)n >= sizeof(hello_json)) {
			control_watch_drop_slot_locked(watch, idx, now_ms, should_notify);
			return;
		}
		error = control_queue_frame(&slot->outbuf,
					    &slot->out_len,
					    &slot->out_cap,
					    OL_CONTROL_OUTBUF_MAX,
					    OL_OP_HELLO,
					    slot->hello_req,
					    hello_json,
					    (size_t)n);
		if (error != 0) {
			control_watch_drop_slot_locked(watch, idx, now_ms, should_notify);
			return;
		}
		slot->hello_sent = 1;
	}

	if (slot->watch_sent == 0) {
		slot->watch_req = watch->next_request++;
		if (watch->next_request == 0U)
			watch->next_request = 1U;
		error = control_queue_frame(&slot->outbuf,
					    &slot->out_len,
					    &slot->out_cap,
					    OL_CONTROL_OUTBUF_MAX,
					    OL_OP_WATCH,
					    slot->watch_req,
					    "{}",
					    2U);
		if (error != 0) {
			control_watch_drop_slot_locked(watch, idx, now_ms, should_notify);
			return;
		}
		slot->watch_sent = 1;
	}

	/* Marks slot ready and flushes any unsent caller requests for this kind. */
	if (slot->ready == 0) {
		slot->ready = 1;
		if (slot->status.running == 0) {
			slot->status.running = 1;
			slot->status.version++;
			slot->changed_for_get = 1;
			*should_notify = 1;
		}
	}

	for (i = 0U; i < watch->send_count; i++) {
		struct control_watch_send_item *item;

		item = &watch->send_queue[i];
		if (item->kind != idx || item->sent != 0)
			continue;
		error = control_queue_frame(&slot->outbuf,
					    &slot->out_len,
					    &slot->out_cap,
					    OL_CONTROL_OUTBUF_MAX,
					    item->op,
					    item->request,
					    item->json,
					    item->length);
		if (error != 0) {
			control_watch_drop_slot_locked(watch, idx, now_ms, should_notify);
			return;
		}
		item->sent = 1;
	}

	control_watch_write_slot_locked(watch, idx, now_ms, should_notify);
}

/* Handles one incoming frame on slot idx while holding watch->lock. */
static void
control_watch_handle_frame_locked(
	struct ol_watch *watch,
	size_t idx,
	const struct control_frame_hdr *hdr,
	const unsigned char *body,
	int64_t now_ms,
	int *should_notify)
{
	struct control_watch_slot *slot;
	const char *json_text;
	size_t json_len;
	size_t i;

	slot = &watch->slots[idx];
	slot->backoff_ms = CONTROL_RECONNECT_MIN_MS;
	json_text = hdr->length > 0U ? (const char *)body : "{}";
	json_len = hdr->length > 0U ? hdr->length : 2U;

	/* Absorbs internal HELLO and WATCH handshake replies. */
	if (hdr->request != 0U &&
	    (hdr->request == slot->hello_req || hdr->request == slot->watch_req)) {
		return;
	}

	/* Updates status snapshot on pushed WATCH notifications. */
	if (hdr->op == OL_OP_WATCH && hdr->request == 0U) {
		struct ol_status parsed;

		if (ol_status_from_json(json_text, json_len, &parsed) == 0) {
			parsed.running = 1;
			if (control_status_equal(&slot->status, &parsed) == 0) {
				uint64_t ver;

				ver = slot->status.version + 1U;
				slot->status = parsed;
				slot->status.version = ver;
				slot->changed_for_get = 1;
				*should_notify = 1;
			}
		}
		return;
	}

	/* Records pushed store-changed notifications. */
	if (hdr->op == OL_OP_STORE_CHANGED && hdr->request == 0U) {
		struct mj_value *root;

		root = NULL;
		if (ol_json_parse(json_text, json_len, &root) == 0) {
			const char *acct;

			acct = ol_json_text(root, "account");
			if (acct != NULL && acct[0] != '\0') {
				control_watch_push_store_locked(watch, idx, acct);
				*should_notify = 1;
			}
			mj_free(root);
		}
		return;
	}

	/* Delivers request answers back to ol_watch_answer. */
	if (hdr->request != 0U) {
		char *copy;

		copy = malloc(json_len + 1U);
		if (copy == NULL) {
			control_watch_drop_slot_locked(watch, idx, now_ms, should_notify);
			return;
		}
		memcpy(copy, json_text, json_len);
		copy[json_len] = '\0';

		for (i = 0U; i < watch->send_count; i++) {
			if (watch->send_queue[i].kind == idx &&
			    watch->send_queue[i].request == hdr->request) {
				control_wipe_free(watch->send_queue[i].json, watch->send_queue[i].length);
				if (i + 1U < watch->send_count) {
					memmove(&watch->send_queue[i],
						&watch->send_queue[i + 1U],
						(watch->send_count - i - 1U) * sizeof(watch->send_queue[0]));
				}
				watch->send_count--;
				break;
			}
		}
		control_watch_push_answer_locked(watch, idx, hdr->request, copy);
		free(copy);
		*should_notify = 1;
	}
}

/* Reads available bytes from watcher slot idx while holding watch->lock. */
static void
control_watch_read_slot_locked(
	struct ol_watch *watch,
	size_t idx,
	int64_t now_ms,
	int *should_notify)
{
	struct control_watch_slot *slot;
	unsigned char chunk[4096];
	ssize_t got;
	int error;

	slot = &watch->slots[idx];
	for (;;) {
		got = read(slot->fd, chunk, sizeof(chunk));
		if (got < 0) {
			if (errno == EINTR)
				continue;
			if (errno == EAGAIN || errno == EWOULDBLOCK)
				return;
			control_watch_drop_slot_locked(watch, idx, now_ms, should_notify);
			return;
		}
		if (got == 0) {
			control_watch_drop_slot_locked(watch, idx, now_ms, should_notify);
			return;
		}
		error = control_append_bytes(&slot->inbuf,
					     &slot->in_len,
					     &slot->in_cap,
					     OL_CONTROL_HEADER_SIZE + OL_CONTROL_PAYLOAD_MAX,
					     chunk,
					     (size_t)got);
		explicit_bzero(chunk, (size_t)got);
		if (error != 0) {
			control_watch_drop_slot_locked(watch, idx, now_ms, should_notify);
			return;
		}

		while (slot->in_len >= OL_CONTROL_HEADER_SIZE) {
			struct control_frame_hdr hdr;
			size_t total;

			error = control_decode_header(slot->inbuf, &hdr);
			if (error != 0) {
				control_watch_drop_slot_locked(watch, idx, now_ms, should_notify);
				return;
			}
			total = OL_CONTROL_HEADER_SIZE + (size_t)hdr.length;
			if (slot->in_len < total)
				break;
			control_watch_handle_frame_locked(watch,
							  idx,
							  &hdr,
							  slot->inbuf + OL_CONTROL_HEADER_SIZE,
							  now_ms,
							  should_notify);
			if (slot->fd < 0)
				return;
			if (slot->in_len > total)
				memmove(slot->inbuf, slot->inbuf + total, slot->in_len - total);
			explicit_bzero(slot->inbuf + (slot->in_len - total), total);
			slot->in_len -= total;
		}
	}
}

/* Flushes buffered outgoing bytes on watcher slot idx while holding watch->lock. */
static void
control_watch_write_slot_locked(
	struct ol_watch *watch,
	size_t idx,
	int64_t now_ms,
	int *should_notify)
{
	struct control_watch_slot *slot;
	ssize_t wrote;

	slot = &watch->slots[idx];
	while (slot->out_len > 0U) {
		wrote = write(slot->fd, slot->outbuf, slot->out_len);
		if (wrote < 0) {
			if (errno == EINTR)
				continue;
			if (errno == EAGAIN || errno == EWOULDBLOCK)
				return;
			control_watch_drop_slot_locked(watch, idx, now_ms, should_notify);
			return;
		}
		if (wrote == 0)
			return;
		if ((size_t)wrote < slot->out_len)
			memmove(slot->outbuf, slot->outbuf + wrote, slot->out_len - (size_t)wrote);
		explicit_bzero(slot->outbuf + (slot->out_len - (size_t)wrote), (size_t)wrote);
		slot->out_len -= (size_t)wrote;
	}
}

/* Runs the single asynchronous socket loop for ol_watch. */
static void *
control_watch_thread(
	void *arg)
{
	struct ol_watch *watch;
	struct pollfd fds[CONTROL_WATCH_KINDS_MAX + 1U];
	size_t slot_map[CONTROL_WATCH_KINDS_MAX + 1U];
	nfds_t nfds;
	int timeout_ms;
	int64_t now_ms;
	int should_notify;
	void (*notify_fn)(void *context);
	void *notify_ctx;
	size_t i;

	watch = (struct ol_watch *)arg;
	notify_fn = watch->notify;
	notify_ctx = watch->context;

	for (;;) {
		should_notify = 0;

		(void)pthread_mutex_lock(&watch->lock);

		if (watch->closing != 0) {
			(void)pthread_mutex_unlock(&watch->lock);
			break;
		}

		now_ms = control_clock_ms();
		timeout_ms = -1;

		/* Attempts reconnects whose backoff timers have expired. */
		for (i = 0U; i < watch->count; i++) {
			struct control_watch_slot *slot;

			slot = &watch->slots[i];
			if (slot->fd < 0 && now_ms >= slot->next_connect_ms)
				control_watch_start_connect_locked(watch, i, now_ms, &should_notify);
			if (slot->fd >= 0 && slot->connecting == 0)
				control_watch_send_pending_locked(watch, i, now_ms, &should_notify);
		}

		/* Expires unsent requests stuck past 5 seconds without a connection. */
		control_watch_expire_sends_locked(watch, now_ms, &should_notify);

		/* Computes nearest reconnect or send-expiry deadline. */
		for (i = 0U; i < watch->count; i++) {
			if (watch->slots[i].fd < 0) {
				int64_t diff;
				int w;

				diff = watch->slots[i].next_connect_ms - now_ms;
				w = diff <= 0 ? 0 : (diff > INT_MAX ? INT_MAX : (int)diff);
				if (timeout_ms < 0 || w < timeout_ms)
					timeout_ms = w;
			}
		}
		for (i = 0U; i < watch->send_count; i++) {
			if (watch->send_queue[i].sent == 0) {
				int64_t due;
				int64_t diff;
				int w;

				due = watch->send_queue[i].queued_ms + OL_CONTROL_SEND_TIMEOUT_MS;
				diff = due - now_ms;
				w = diff <= 0 ? 0 : (diff > INT_MAX ? INT_MAX : (int)diff);
				if (timeout_ms < 0 || w < timeout_ms)
					timeout_ms = w;
			}
		}

		/* Builds the pollfd array for the wakeup pipe and all live sockets. */
		fds[0].fd = watch->wake_pipe[0];
		fds[0].events = POLLIN;
		fds[0].revents = 0;
		slot_map[0] = CONTROL_WATCH_KINDS_MAX;
		nfds = 1;
		for (i = 0U; i < watch->count; i++) {
			struct control_watch_slot *slot;

			slot = &watch->slots[i];
			if (slot->fd < 0)
				continue;
			fds[nfds].fd = slot->fd;
			fds[nfds].events = slot->connecting != 0 ? POLLOUT : POLLIN;
			if (slot->connecting == 0 && slot->out_len > 0U)
				fds[nfds].events |= POLLOUT;
			fds[nfds].revents = 0;
			slot_map[nfds] = i;
			nfds++;
		}

		(void)pthread_mutex_unlock(&watch->lock);

		/* Notifies the application outside watch->lock before sleeping. */
		if (should_notify != 0 && notify_fn != NULL)
			notify_fn(notify_ctx);

		if (poll(fds, nfds, timeout_ms) < 0) {
			if (errno == EINTR)
				continue;
			break;
		}

		should_notify = 0;
		(void)pthread_mutex_lock(&watch->lock);

		now_ms = control_clock_ms();
		if (fds[0].revents != 0)
			control_wake_drain(watch->wake_pipe[0]);

		/* Services readable/writable sockets and completed non-blocking connects. */
		for (i = 1U; i < (size_t)nfds; i++) {
			size_t sidx;
			struct control_watch_slot *slot;

			if (fds[i].revents == 0)
				continue;
			sidx = slot_map[i];
			slot = &watch->slots[sidx];
			if (slot->fd != fds[i].fd)
				continue;

			if (slot->connecting != 0) {
				int sock_err;
				socklen_t slen;

				sock_err = 0;
				slen = sizeof(sock_err);
				if (getsockopt(slot->fd, SOL_SOCKET, SO_ERROR, &sock_err, &slen) != 0 || sock_err != 0) {
					control_watch_drop_slot_locked(watch, sidx, now_ms, &should_notify);
					continue;
				}
				slot->connecting = 0;
				control_watch_send_pending_locked(watch, sidx, now_ms, &should_notify);
				continue;
			}

			if ((fds[i].revents & (POLLERR | POLLNVAL)) != 0) {
				control_watch_drop_slot_locked(watch, sidx, now_ms, &should_notify);
				continue;
			}
			if ((fds[i].revents & POLLOUT) != 0)
				control_watch_write_slot_locked(watch, sidx, now_ms, &should_notify);
			if (slot->fd >= 0 && (fds[i].revents & (POLLIN | POLLHUP)) != 0)
				control_watch_read_slot_locked(watch, sidx, now_ms, &should_notify);
		}

		(void)pthread_mutex_unlock(&watch->lock);

		if (should_notify != 0 && notify_fn != NULL)
			notify_fn(notify_ctx);
	}

	return NULL;
}
