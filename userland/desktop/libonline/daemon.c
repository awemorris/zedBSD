/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Common synchronization daemon loop, per-account worker threads, account
 * adoption and extra-account reload handling (daemon.h).
 */

#include "userland/desktop/libonline/daemon.h"
#include "userland/desktop/libonline/leave.h"
#include "userland/desktop/libonline/queue-internal.h"
#include "userland/desktop/libonline/words.h"

#include <keiland/keiland_settings.h>
#include <wayland-client.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

/* Clock divisor used only by test builds to shrink multi-minute intervals. */
#ifndef OL_DAEMON_TIME_DIV
#define OL_DAEMON_TIME_DIV		1LL
#endif

/* Standard scheduling durations in milliseconds (before OL_DAEMON_TIME_DIV). */
#define DAEMON_HEARTBEAT_MS		60000LL
#define DAEMON_MISSING_GRACE_MS		60000LL
#define DAEMON_IDLE_EXIT_MS		60000LL
#define DAEMON_BROKEN_RETRY_MS		300000LL
#define DAEMON_HOLD_WAIT_MS		10000LL
#define DAEMON_EBUSY_FIRST_MS		5000LL
#define DAEMON_EBUSY_NEXT_MS		60000LL
#define DAEMON_LOCAL_DEBOUNCE_MS	2000LL
#define DAEMON_AGAIN_DELAY_MS		5000LL
#define DAEMON_NET_RECOVER_BASE_MS	5000LL
#define DAEMON_NET_RECOVER_JITTER_MS	10000LL
#define DAEMON_WAIT_CAP_MS		3600000LL
#define DAEMON_WAIT_RESET_GOOD_MS	3600000LL
#define DAEMON_SLEEP_JUMP_MS		60000LL
#define DAEMON_STOP_GRACE_MS		3000LL
#define DAEMON_WORKERS_MAX		64U
#define DAEMON_DEFERRED_MAX		128U

/* Why a worker round ran. */
#define DAEMON_WHY_TIMER		0U
#define DAEMON_WHY_MANUAL		1U
#define DAEMON_WHY_FRONT		2U

/* Main-thread work item kinds queued by worker threads. */
#define DAEMON_JOB_NOTIFY		1U
#define DAEMON_JOB_RUN			2U
#define DAEMON_JOB_CMD_REPLY		3U
#define DAEMON_JOB_STATUS		4U
#define DAEMON_JOB_STORE		5U
#define DAEMON_JOB_WORKER_EXITED	6U
#define DAEMON_JOB_WORKER_BEGUN		7U
#define DAEMON_JOB_LEAVE_CHECK		8U

/* Internal worker command opcodes synthesized by the main loop. */
#define DAEMON_CMD_INTERNAL_RELEASE	0xFFFF0001U

/*
 * Queued IPC command handed to a worker thread when urgent returned ENOTSUP.
 */
struct daemon_worker_cmd {
	uint64_t client_id;
	unsigned op;
	uint32_t request;
	char *json;
	size_t length;
	struct daemon_worker_cmd *next;
};

/*
 * Cross-thread job delivered to the daemon's main poll loop.
 */
struct daemon_main_job {
	unsigned kind;
	struct ol_worker *worker;
	void (*run)(struct kl_system *system, void *context);
	void *context;
	struct kl_notification notif;
	char *app_str;
	char *title_str;
	char *body_str;
	uint64_t client_id;
	unsigned op;
	uint32_t request;
	int error_code;
	char *reply_json;
	size_t reply_len;
	uint64_t serial;
	struct daemon_main_job *next;
};

/*
 * Deferred control request held while an extra worker restarts from end to begin.
 */
struct daemon_deferred_req {
	struct ol_control_request req;
	char target_id[33];
};

/*
 * Per-account worker thread and persisted status state.
 */
struct ol_worker {
	struct ol_daemon *daemon;
	struct ol_account account;
	int is_extra;
	char *settings;
	char dir[PATH_MAX];
	int paused;
	int missing;
	int64_t missing_since_mono;
	int broken;
	int newer;
	int damaged_open;
	int damaged_for_kind;
	int restarting;
	int pending_extra_restart;
	int pending_adopt_retry;
	int64_t broken_retry_mono;
	char phase[12];
	char error[33];
	char reason[33];		/* why the kind cannot work with the account, "" when it said nothing; the worker thread's */
	char round_apart_word[33];
	int64_t last_sync_s;
	uint32_t pending;
	uint32_t blocked;
	uint32_t skipped;
	int64_t total;
	int64_t done;
	struct ol_work work;		/* what is listed, sent and fetched; under state_lock */
	uint64_t last_notified_serial;
	struct ol_db *db;
	struct ol_queue *queue;
	struct ol_session *session;
	struct ol_http *http;
	struct ol_cancel *cancel;
	pthread_t thread;
	int thread_running;
	int ended;			/* the thread has done its last work and may be joined; under state_lock */
	pthread_mutex_t lock;
	pthread_cond_t cond;
	int stop_flag;
	int need_sync;
	int need_take;
	int64_t local_run_mono;
	int64_t next_round_mono;
	int64_t wait_backoff_ms;
	int64_t good_since_mono;
	int eio_retried;
	int held;
	uint64_t hold_client_id;
	int hold_use;
	int hold_used_kind_hold;
	int hold_ended;
	int hold_pending;
	uint64_t hold_pending_client_id;
	uint32_t hold_pending_req;
	int hold_pending_use;
	int64_t hold_deadline_mono;
	int hold_cancel_sent;
	int hold_releasing;
	int keeping;
	int has_forget;
	uint64_t forget_client_id;
	int64_t forget_grace_mono;
	int64_t leave_retry_mono;
	int leave_ebusy_seen;
	int leave_keep_store;
	int purge_failed_restore;
	struct daemon_worker_cmd *cmd_head;
	struct daemon_worker_cmd *cmd_tail;
	struct daemon_worker_cmd *hand_head;	/* the kind's commands, for the thread that does them; under lock */
	struct daemon_worker_cmd *hand_tail;
	pthread_cond_t hand_cond;		/* that thread's wait, with lock */
	pthread_t hand;
	int hand_running;			/* there is such a thread and it takes commands; under lock */
	int hand_stop;				/* that thread is to end, whatever is listed; under lock */
};

/*
 * Process-wide state for the common synchronization daemon.
 */
struct ol_daemon {
	const struct ol_daemon_kind *kind;
	char kind_dir[PATH_MAX];
	int lock_fd;
	int sig_pipe[2];
	int worker_pipe[2];
	int accounts_pipe[2];
	struct ol_control_server *control;
	struct ol_accounts *accounts;
	struct wl_display *display;
	struct kl_system *system;
	struct kl_settings *settings;
	int net_connected;
	unsigned power_source;
	int battery_percent;
	int known;
	int stopping;
	int exit_code;
	int status_dirty;
	int accounts_dirty;
	int extra_dirty;
	int held_present;
	int64_t idle_since_mono;
	int64_t last_heartbeat_mono;
	int64_t last_wall_s;
	int64_t next_tick_ms;
	uint64_t next_tmp_seq;
	int pause_all;
	char (*paused_ids)[33];
	size_t paused_count;
	char (*resumed_ids)[33];
	size_t resumed_count;
	struct ol_extra *extra_items;
	size_t extra_count;
	struct ol_worker *workers[DAEMON_WORKERS_MAX];
	size_t worker_count;
	struct daemon_deferred_req deferred[DAEMON_DEFERRED_MAX];
	size_t deferred_count;
	pthread_mutex_t state_lock;
	struct daemon_main_job *job_head;
	struct daemon_main_job *job_tail;
	char *cached_status_json;
	size_t cached_status_len;
	uint32_t rng_state;
};

/*
 * Global wakeup pipe file descriptor updated only on startup/teardown for
 * async-signal-safe SIGTERM/SIGINT notification on the main thread.
 */
static volatile sig_atomic_t daemon_sig_write_fd = -1;

/*
 * What ol_daemon_tick_soon leaves for the main loop: the loop's wake pipe (-1
 * while no loop runs) and whether a tick is asked for, under their lock.
 */
static pthread_mutex_t daemon_tick_lock = PTHREAD_MUTEX_INITIALIZER;
static int daemon_tick_fd = -1;
static int daemon_tick_asked;

static int64_t daemon_scale_ms(int64_t ms, int64_t floor_ms);
static int daemon_set_nonblock_cloexec(int fd);
static void daemon_pipe_wake(int fd);
static void daemon_pipe_drain(int fd);
static void daemon_sig_handler(int sig);
static void daemon_accounts_cb(void *context);
static uint32_t daemon_rand_u32(struct ol_daemon *d);
static int daemon_write_atomic(const char *dir_path, const char *file_name, const void *bytes, size_t len);
static int daemon_fsync_path(const char *path);
static int daemon_mkdir_0700(const char *path);
static int daemon_ensure_held(struct ol_daemon *d);
static void daemon_remove_held_if_empty(struct ol_daemon *d);
static int daemon_load_control_json(struct ol_daemon *d);
static int daemon_save_control_json(const struct ol_daemon *d);
static int daemon_id_in_list(char (*const list)[33], size_t count, const char *id);
static void daemon_list_add_id(char (**list)[33], size_t *count, const char *id);
static void daemon_list_remove_id(char (*list)[33], size_t *count, const char *id);
static int daemon_is_account_paused(const struct ol_daemon *d, const char *id);
static void daemon_apply_pause_state(struct ol_daemon *d);
static int daemon_write_account_json(const char *dir_path, const struct ol_account *acct, int is_extra);
static int daemon_read_account_json(const char *dir_path, struct ol_account *acct, int *is_extra);
static const struct ol_service *daemon_find_service(const struct ol_daemon_kind *kind, unsigned service);
static int daemon_settings_equal(const char *a, const char *b);
static int daemon_accounts_equal(const struct ol_account *a, const struct ol_account *b);
static void daemon_free_extra_array(struct ol_extra *items, size_t count);
static void daemon_post_job(struct ol_daemon *d, struct daemon_main_job *job);
static void daemon_post_simple_job(struct ol_daemon *d, struct ol_worker *w, unsigned kind, uint64_t serial);
static int daemon_background_enabled(const struct ol_daemon *d);
static int64_t daemon_worker_interval_ms(const struct ol_daemon *d, const struct ol_worker *w);
static void daemon_spawn_program(const char *program);
static struct ol_worker *daemon_find_worker(struct ol_daemon *d, const char *id);
static struct ol_worker *daemon_first_running(struct ol_daemon *d);
static struct ol_worker *daemon_find_adoptable(struct ol_daemon *d, const struct ol_account *acct, int is_extra);
static int daemon_start_worker_thread(struct ol_worker *w);
static void daemon_request_worker_stop(struct ol_worker *w);
static void daemon_join_worker_thread(struct ol_worker *w);
static int daemon_adopt_directory(struct ol_daemon *d, struct ol_worker *old_w, const char *old_dir, const struct ol_account *new_acct, int is_extra, const char *settings, struct ol_worker **out_w);
static int daemon_create_account_dir(struct ol_daemon *d, const struct ol_account *acct, int is_extra, const char *settings, struct ol_worker **out_w);
static void daemon_scan_existing_dirs(struct ol_daemon *d);
static void daemon_reload_extra(struct ol_daemon *d);
static void daemon_reconcile(struct ol_daemon *d);
static void daemon_trigger_network_recovery(struct ol_daemon *d);
static void daemon_refresh_status_cache(struct ol_daemon *d);
static void daemon_handle_blocked_req(struct ol_daemon *d, const struct ol_control_request *req, struct mj_value *root);
static void daemon_handle_retry_req(struct ol_daemon *d, const struct ol_control_request *req, struct mj_value *root);
static void daemon_handle_discard_req(struct ol_daemon *d, const struct ol_control_request *req, struct mj_value *root);
static void daemon_handle_control_request(struct ol_daemon *d, struct ol_control_request *req, int defer_if_restarting);
static void daemon_drain_deferred(struct ol_daemon *d);
static void daemon_drain_jobs(struct ol_daemon *d);
static void daemon_handle_system_events(struct ol_daemon *d);
static void daemon_worker_reset_streams(struct ol_db *db);
static void daemon_worker_refresh_counts(struct ol_worker *w);
static void daemon_worker_map_outcome(struct ol_worker *w, const struct ol_outcome *outcome, int64_t now_ms);
static void daemon_worker_add_command(struct ol_worker *w, struct daemon_worker_cmd *cmd, int kinds);
static void daemon_worker_handle_commands(struct ol_worker *w);
static void daemon_worker_do_command(struct ol_worker *w, struct daemon_worker_cmd *cmd);
static void daemon_worker_start_hand(struct ol_worker *w);
static void daemon_worker_stop_hand(struct ol_worker *w);
static void *daemon_worker_hand(void *arg);
static void daemon_drop_commands(struct daemon_worker_cmd **head, struct daemon_worker_cmd **tail);
static void daemon_worker_refresh_cancel(struct ol_worker *w);
static uint32_t daemon_count_core_damaged(struct ol_worker *w);
static int daemon_collect_unsent(struct ol_worker *w, uint64_t *through_out, struct ol_unsent *u_out, uint32_t *damaged_out, uint64_t *copy_out, uint64_t *lost_out);
static int daemon_worker_exec_unsent(struct ol_worker *w, struct mj_value **answer);
static int daemon_worker_exec_keep(struct ol_worker *w, struct mj_value **answer);
static int daemon_worker_exec_forget(struct ol_worker *w, uint64_t client_id, struct mj_value *json);
static int daemon_worker_exec_unforget(struct ol_worker *w);
static int daemon_worker_exec_release(struct ol_worker *w);
static void daemon_worker_process_pending_hold(struct ol_worker *w);
static void daemon_check_hold_timeouts_and_disconnects(struct ol_daemon *d, int64_t now_ms);
static int daemon_leave_end_cb(void *context);
static int daemon_leave_forget_cb(void *context);
static void daemon_leave_close_store_cb(void *context);
static int daemon_leave_reopen_store_cb(void *context);
static void daemon_evaluate_leaves(struct ol_daemon *d);
static void daemon_worker_tell_broken(struct ol_worker *w, int error);
static int daemon_worker_open_handles(struct ol_worker *w);
static void daemon_worker_close_handles(struct ol_worker *w);
static void *daemon_worker_thread(void *arg);

/*
 * Runs the common synchronization daemon main loop until exit 0, 75, 76 or 78.
 */
int
ol_daemon_main(
	const struct ol_daemon_kind *kind,
	int argc,
	char **argv)
{
	struct ol_daemon d;
	struct rlimit rl;
	struct sigaction sa;
	sigset_t block_set;
	sigset_t orig_set;
	char lock_path[PATH_MAX];
	char sock_path[PATH_MAX];
	const char *home;
	const char *wdisp;
	const char *wsock;
	int use_wayland;
	int error;
	size_t i;
	struct pollfd fds[OL_CONTROL_CLIENTS_MAX + 8U];
	nfds_t base_nfds;
	size_t ctrl_nfds;
	int display_idx;
	int timeout_ms;
	int64_t now_ms;
	int64_t next_hb_ms;
	int64_t wake_ms;
	int64_t wall_now;
	int64_t wall_delta_ms;
	int64_t mono_delta_ms;
	int64_t next_t;
	int64_t idle_due;
	int64_t m_due;
	int ended;
	int ctrl_to;
	int poll_rc;
	struct ol_worker *wk;
	struct ol_control_request req;

	(void)argc;
	(void)argv;

	if (kind == NULL || kind->name == NULL || kind->name[0] == '\0')
		return 78;

	/* Hardens process umask, core dump limit and SIGPIPE before opening secrets or files. */
	umask(077);
	rl.rlim_cur = 0;
	rl.rlim_max = 0;
	(void)setrlimit(RLIMIT_CORE, &rl);
	(void)signal(SIGPIPE, SIG_IGN);

	home = getenv("HOME");
	if (home == NULL || home[0] != '/')
		return 78;

	memset(&d, 0, sizeof(d));
	d.kind = kind;
	d.lock_fd = -1;
	d.sig_pipe[0] = -1;
	d.sig_pipe[1] = -1;
	d.worker_pipe[0] = -1;
	d.worker_pipe[1] = -1;
	d.accounts_pipe[0] = -1;
	d.accounts_pipe[1] = -1;
	d.net_connected = 1;
	d.power_source = KL_POWER_SOURCE_AC;
	d.battery_percent = 100;
	d.rng_state = (uint32_t)getpid() ^ (uint32_t)time(NULL);
	if (d.rng_state == 0U)
		d.rng_state = 1U;

	error = pthread_mutex_init(&d.state_lock, NULL);
	if (error != 0)
		return 78;

	/* Ensures the per-kind runtime directory and acquires the exclusive lock. */
	error = ol_kind_directory(kind->name, d.kind_dir, sizeof(d.kind_dir));
	if (error != 0) {
		(void)pthread_mutex_destroy(&d.state_lock);
		return 78;
	}
	if (snprintf(lock_path, sizeof(lock_path), "%s/lock", d.kind_dir) >= (int)sizeof(lock_path)) {
		(void)pthread_mutex_destroy(&d.state_lock);
		return 78;
	}
	d.lock_fd = open(lock_path, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
	if (d.lock_fd < 0) {
		(void)pthread_mutex_destroy(&d.state_lock);
		return 78;
	}
	if (flock(d.lock_fd, LOCK_EX | LOCK_NB) != 0) {
		(void)close(d.lock_fd);
		(void)pthread_mutex_destroy(&d.state_lock);
		return 75;
	}

	/* Opens the control socket after acquiring the exclusive lock. */
	if (snprintf(sock_path, sizeof(sock_path), "%s/control.sock", d.kind_dir) >= (int)sizeof(sock_path)) {
		(void)close(d.lock_fd);
		(void)pthread_mutex_destroy(&d.state_lock);
		return 78;
	}
	error = ol_control_server_open(sock_path, kind->name, &d.control);
	if (error != 0) {
		if (error == ENAMETOOLONG)
			syslog(LOG_ERR, "the daemon ends: the home's path is too long for its control socket");
		else
			syslog(LOG_ERR, "the daemon ends: its control socket could not be opened: errno=%d", error);
		(void)close(d.lock_fd);
		(void)pthread_mutex_destroy(&d.state_lock);
		return 78;
	}

	/* Initializes self-pipes for signals, worker notifications and accountd updates. */
	if (pipe(d.sig_pipe) != 0 || pipe(d.worker_pipe) != 0 || pipe(d.accounts_pipe) != 0) {
		ol_control_server_close(d.control);
		(void)close(d.lock_fd);
		(void)pthread_mutex_destroy(&d.state_lock);
		return 78;
	}
	(void)daemon_set_nonblock_cloexec(d.sig_pipe[0]);
	(void)daemon_set_nonblock_cloexec(d.sig_pipe[1]);
	(void)daemon_set_nonblock_cloexec(d.worker_pipe[0]);
	(void)daemon_set_nonblock_cloexec(d.worker_pipe[1]);
	(void)daemon_set_nonblock_cloexec(d.accounts_pipe[0]);
	(void)daemon_set_nonblock_cloexec(d.accounts_pipe[1]);

	/* Blocks SIGTERM/SIGINT across worker threads and installs main-thread handlers. */
	sigemptyset(&block_set);
	sigaddset(&block_set, SIGTERM);
	sigaddset(&block_set, SIGINT);
	(void)pthread_sigmask(SIG_BLOCK, &block_set, &orig_set);

	daemon_sig_write_fd = d.sig_pipe[1];
	(void)pthread_mutex_lock(&daemon_tick_lock);
	daemon_tick_fd = d.worker_pipe[1];
	(void)pthread_mutex_unlock(&daemon_tick_lock);
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = daemon_sig_handler;
	sigemptyset(&sa.sa_mask);
	(void)sigaction(SIGTERM, &sa, NULL);
	(void)sigaction(SIGINT, &sa, NULL);

	/* Loads persisted pause rules before spawning workers. */
	(void)daemon_load_control_json(&d);

	/* Connects to Wayland/kl_system when a display environment variable is set. */
	wdisp = getenv("WAYLAND_DISPLAY");
	wsock = getenv("WAYLAND_SOCKET");
	use_wayland = ((wdisp != NULL && wdisp[0] != '\0') || (wsock != NULL && wsock[0] != '\0')) ? 1 : 0;
	if (use_wayland != 0) {
		d.display = wl_display_connect(NULL);
		if (d.display == NULL) {
			d.stopping = 1;
			d.exit_code = 76;
		} else {
			d.system = kl_system_open(d.display);
			if (d.system == NULL) {
				d.stopping = 1;
				d.exit_code = 76;
			} else {
				daemon_handle_system_events(&d);
			}
			if (kind->background != NULL)
				d.settings = kl_settings_open(d.display, kind->name);
		}
	} else if (kind->background != NULL) {
		d.settings = kl_settings_open(NULL, kind->name);
	}

	if (d.stopping == 0) {
		(void)ol_leave_startup_cleanup(d.kind_dir);
		if (ol_leave_has_held_entries(d.kind_dir) != 0)
			(void)daemon_ensure_held(&d);
		(void)ol_accounts_open(daemon_accounts_cb, &d, &d.accounts);
		daemon_scan_existing_dirs(&d);
		daemon_reload_extra(&d);
		daemon_reconcile(&d);
	}

	d.last_heartbeat_mono = ol_clock_ms();
	d.last_wall_s = (int64_t)time(NULL);
	d.status_dirty = 1;

	/* Unblocks SIGTERM/SIGINT solely on the main thread. */
	(void)pthread_sigmask(SIG_SETMASK, &orig_set, NULL);

	/* Runs the main event loop until idle exit (0) or signal/display disconnect (76). */
	while (d.stopping == 0) {
		now_ms = ol_clock_ms();

		if (d.accounts_dirty != 0 || d.extra_dirty != 0) {
			d.accounts_dirty = 0;
			if (d.extra_dirty != 0) {
				d.extra_dirty = 0;
				daemon_reload_extra(&d);
			}
			daemon_reconcile(&d);
		}

		daemon_drain_jobs(&d);
		daemon_check_hold_timeouts_and_disconnects(&d, now_ms);
		daemon_drain_deferred(&d);

		/* Evaluates pending removal marks whose grace or retry timer expired. */
		for (i = 0U; i < d.worker_count; i++) {
			wk = d.workers[i];
			if (wk->has_forget == 0 || wk->purge_failed_restore != 0)
				continue;
			if ((wk->leave_retry_mono > 0 && now_ms >= wk->leave_retry_mono) ||
			    (wk->forget_grace_mono > 0 &&
			     now_ms - wk->forget_grace_mono >= daemon_scale_ms(DAEMON_MISSING_GRACE_MS, 50LL))) {
				daemon_evaluate_leaves(&d);
				break;
			}
		}

		/* Runs the periodic 60-second extra reload, sleep jump check and missing/idle checks. */
		next_hb_ms = d.last_heartbeat_mono + daemon_scale_ms(DAEMON_HEARTBEAT_MS, 50LL);
		if (now_ms >= next_hb_ms) {
			wall_now = (int64_t)time(NULL);
			wall_delta_ms = (wall_now - d.last_wall_s) * 1000LL;
			mono_delta_ms = now_ms - d.last_heartbeat_mono;
			d.last_wall_s = wall_now;
			d.last_heartbeat_mono = now_ms;

			if (wall_delta_ms - mono_delta_ms >= DAEMON_SLEEP_JUMP_MS)
				daemon_trigger_network_recovery(&d);

			daemon_reload_extra(&d);
			daemon_reconcile(&d);
			next_hb_ms = d.last_heartbeat_mono + daemon_scale_ms(DAEMON_HEARTBEAT_MS, 50LL);
		}

		/* Checks whether any 60-second missing grace or broken adoption retry has expired. */
		for (i = 0U; i < d.worker_count; i++) {
			wk = d.workers[i];
			if (wk->missing == 0 && wk->missing_since_mono > 0 &&
			    now_ms - wk->missing_since_mono >= daemon_scale_ms(DAEMON_MISSING_GRACE_MS, 50LL)) {
				daemon_reconcile(&d);
				break;
			}
			if (wk->pending_adopt_retry != 0 && now_ms >= wk->broken_retry_mono) {
				daemon_reconcile(&d);
				break;
			}
		}

		/* Exits cleanly with 0 only when known == 1, no account dirs/extra exist, and background != 1 for 60s. */
		if (d.idle_since_mono > 0 &&
		    now_ms - d.idle_since_mono >= daemon_scale_ms(DAEMON_IDLE_EXIT_MS, 50LL)) {
			d.stopping = 1;
			d.exit_code = 0;
			break;
		}

		/* A tick another thread asked for is due now. */
		(void)pthread_mutex_lock(&daemon_tick_lock);
		if (daemon_tick_asked != 0) {
			daemon_tick_asked = 0;
			d.next_tick_ms = 0;
		}
		(void)pthread_mutex_unlock(&daemon_tick_lock);

		/* Calls kind->tick when scheduled on the main thread. */
		if (kind->tick != NULL && d.system != NULL &&
		    (d.next_tick_ms == 0 || now_ms >= d.next_tick_ms)) {
			next_t = kind->tick(&d, d.system, now_ms);
			d.next_tick_ms = next_t > 0 ? next_t : 0;
		}

		if (d.status_dirty != 0)
			daemon_refresh_status_cache(&d);

		(void)ol_control_server_flush_watches(d.control, now_ms, d.cached_status_json, d.cached_status_len);

		if (d.display != NULL) {
			if (wl_display_dispatch_pending(d.display) < 0 || wl_display_flush(d.display) < 0) {
				d.stopping = 1;
				d.exit_code = 76;
				break;
			}
			if (d.system != NULL)
				daemon_handle_system_events(&d);
			if (d.settings != NULL)
				(void)kl_settings_dispatch(d.settings);
		}

		/* Computes the nearest wakeup timeout so idle waits do not wake spuriously. */
		wake_ms = next_hb_ms;
		if (d.idle_since_mono > 0) {
			idle_due = d.idle_since_mono + daemon_scale_ms(DAEMON_IDLE_EXIT_MS, 50LL);
			if (idle_due < wake_ms)
				wake_ms = idle_due;
		}
		for (i = 0U; i < d.worker_count; i++) {
			wk = d.workers[i];
			if (wk->missing == 0 && wk->missing_since_mono > 0) {
				m_due = wk->missing_since_mono + daemon_scale_ms(DAEMON_MISSING_GRACE_MS, 50LL);
				if (m_due < wake_ms)
					wake_ms = m_due;
			}
			if (wk->pending_adopt_retry != 0 && wk->broken_retry_mono < wake_ms)
				wake_ms = wk->broken_retry_mono;
			if (wk->hold_pending != 0 && wk->hold_cancel_sent == 0 && wk->hold_deadline_mono < wake_ms)
				wake_ms = wk->hold_deadline_mono;
			if (wk->has_forget != 0 && wk->purge_failed_restore == 0) {
				if (wk->leave_retry_mono > 0 && wk->leave_retry_mono < wake_ms)
					wake_ms = wk->leave_retry_mono;
				if (wk->forget_grace_mono > 0) {
					m_due = wk->forget_grace_mono + daemon_scale_ms(DAEMON_MISSING_GRACE_MS, 50LL);
					if (m_due < wake_ms)
						wake_ms = m_due;
				}
			}
		}
		if (kind->tick != NULL && d.next_tick_ms > 0 && d.next_tick_ms < wake_ms)
			wake_ms = d.next_tick_ms;

		timeout_ms = wake_ms <= now_ms ? 0 : (int)(wake_ms - now_ms);
		ctrl_to = ol_control_server_next_timeout(d.control, now_ms);
		if (ctrl_to >= 0 && ctrl_to < timeout_ms)
			timeout_ms = ctrl_to;

		/* Populates poll descriptors for pipes, optional Wayland display, and control sockets. */
		fds[0].fd = d.sig_pipe[0];
		fds[0].events = POLLIN;
		fds[0].revents = 0;
		fds[1].fd = d.worker_pipe[0];
		fds[1].events = POLLIN;
		fds[1].revents = 0;
		fds[2].fd = d.accounts_pipe[0];
		fds[2].events = POLLIN;
		fds[2].revents = 0;
		base_nfds = 3;
		display_idx = -1;
		if (d.display != NULL) {
			fds[base_nfds].fd = wl_display_get_fd(d.display);
			fds[base_nfds].events = POLLIN;
			fds[base_nfds].revents = 0;
			display_idx = (int)base_nfds;
			base_nfds++;
		}
		ctrl_nfds = ol_control_server_fill_poll(d.control,
							&fds[base_nfds],
							(sizeof(fds) / sizeof(fds[0])) - (size_t)base_nfds);

		poll_rc = poll(fds, base_nfds + (nfds_t)ctrl_nfds, timeout_ms);
		if (poll_rc < 0) {
			if (errno == EINTR)
				continue;
			d.stopping = 1;
			d.exit_code = 76;
			break;
		}

		now_ms = ol_clock_ms();

		if (fds[0].revents != 0) {
			daemon_pipe_drain(d.sig_pipe[0]);
			d.stopping = 1;
			d.exit_code = 76;
			break;
		}
		if (fds[1].revents != 0) {
			daemon_pipe_drain(d.worker_pipe[0]);
			daemon_drain_jobs(&d);
			daemon_drain_deferred(&d);
		}
		if (fds[2].revents != 0) {
			daemon_pipe_drain(d.accounts_pipe[0]);
			d.accounts_dirty = 1;
		}
		if (display_idx >= 0 && fds[display_idx].revents != 0) {
			if ((fds[display_idx].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0 ||
			    wl_display_dispatch(d.display) < 0) {
				d.stopping = 1;
				d.exit_code = 76;
				break;
			}
			if (d.system != NULL)
				daemon_handle_system_events(&d);
			if (d.settings != NULL)
				(void)kl_settings_dispatch(d.settings);
		}

		if (ctrl_nfds > 0U) {
			if (d.status_dirty != 0)
				daemon_refresh_status_cache(&d);
			(void)ol_control_server_step(d.control,
						     &fds[base_nfds],
						     ctrl_nfds,
						     now_ms,
						     d.cached_status_json,
						     d.cached_status_len);
			daemon_check_hold_timeouts_and_disconnects(&d, now_ms);
			while (ol_control_server_take(d.control, &req) != 0)
				daemon_handle_control_request(&d, &req, 1);
		}
	}

	/*
	 * Cancels all workers and, on signal teardown, joins each one that has
	 * ended, waiting up to 3 seconds for one that does not.
	 */
	for (i = 0U; i < d.worker_count; i++)
		daemon_request_worker_stop(d.workers[i]);

	if (d.exit_code == 76) {
		int64_t stop_deadline;

		stop_deadline = ol_clock_ms() + DAEMON_STOP_GRACE_MS;
		for (;;) {
			int any_alive;

			daemon_drain_jobs(&d);
			any_alive = 0;
			for (i = 0U; i < d.worker_count; i++) {
				if (d.workers[i]->thread_running == 0)
					continue;
				(void)pthread_mutex_lock(&d.state_lock);
				ended = d.workers[i]->ended;
				(void)pthread_mutex_unlock(&d.state_lock);
				if (ended != 0)
					daemon_join_worker_thread(d.workers[i]);
				else
					any_alive = 1;
			}
			if (any_alive == 0)
				break;
			if (ol_clock_ms() >= stop_deadline)
				_exit(76);
			(void)poll(NULL, 0, 10);
		}
	}

	for (i = 0U; i < d.worker_count; i++) {
		daemon_join_worker_thread(d.workers[i]);
		free(d.workers[i]->settings);
		(void)pthread_cond_destroy(&d.workers[i]->cond);
		(void)pthread_cond_destroy(&d.workers[i]->hand_cond);
		(void)pthread_mutex_destroy(&d.workers[i]->lock);
		free(d.workers[i]);
	}

	for (i = 0U; i < d.deferred_count; i++)
		free(d.deferred[i].req.json);
	daemon_drain_jobs(&d);
	daemon_free_extra_array(d.extra_items, d.extra_count);
	free(d.paused_ids);
	free(d.resumed_ids);
	free(d.cached_status_json);

	if (d.accounts != NULL)
		ol_accounts_close(d.accounts);
	if (d.settings != NULL)
		kl_settings_close(d.settings);
	if (d.system != NULL)
		kl_system_close(d.system);
	if (d.display != NULL)
		wl_display_disconnect(d.display);
	ol_control_server_close(d.control);
	(void)pthread_mutex_lock(&daemon_tick_lock);
	daemon_tick_fd = -1;
	(void)pthread_mutex_unlock(&daemon_tick_lock);
	if (d.sig_pipe[0] >= 0)
		(void)close(d.sig_pipe[0]);
	if (d.sig_pipe[1] >= 0)
		(void)close(d.sig_pipe[1]);
	if (d.worker_pipe[0] >= 0)
		(void)close(d.worker_pipe[0]);
	if (d.worker_pipe[1] >= 0)
		(void)close(d.worker_pipe[1]);
	if (d.accounts_pipe[0] >= 0)
		(void)close(d.accounts_pipe[0]);
	if (d.accounts_pipe[1] >= 0)
		(void)close(d.accounts_pipe[1]);
	if (d.lock_fd >= 0)
		(void)close(d.lock_fd);
	daemon_sig_write_fd = -1;
	(void)pthread_mutex_destroy(&d.state_lock);

	return d.exit_code;
}

/*
 * Returns the database handle owned by worker.
 */
struct ol_db *
ol_worker_db(
	struct ol_worker *worker)
{
	if (worker == NULL)
		return NULL;
	return worker->db;
}

/*
 * Returns the local change queue handle owned by worker.
 */
struct ol_queue *
ol_worker_queue(
	struct ol_worker *worker)
{
	if (worker == NULL)
		return NULL;
	return worker->queue;
}

/*
 * Returns the accountd-backed service session for worker, or NULL for extra
 * and missing accounts.
 */
struct ol_session *
ol_worker_session(
	struct ol_worker *worker)
{
	if (worker == NULL)
		return NULL;
	return worker->session;
}

/*
 * Returns the per-thread HTTPS client owned by worker.
 */
struct ol_http *
ol_worker_http(
	struct ol_worker *worker)
{
	if (worker == NULL)
		return NULL;
	return worker->http;
}

/*
 * Returns the cancellation token that aborts worker I/O on stop or restart.
 */
struct ol_cancel *
ol_worker_cancel(
	struct ol_worker *worker)
{
	if (worker == NULL)
		return NULL;
	return worker->cancel;
}

/*
 * Returns the immutable snapshot of worker's account metadata.
 */
const struct ol_account *
ol_worker_account(
	const struct ol_worker *worker)
{
	if (worker == NULL)
		return NULL;
	return &worker->account;
}

/*
 * Returns the immutable copy of extra settings captured when worker began, or
 * NULL if worker is backed by accountd.
 */
const char *
ol_worker_settings(
	const struct ol_worker *worker)
{
	if (worker == NULL || worker->is_extra == 0)
		return NULL;
	return worker->settings;
}

/*
 * Returns the filesystem directory holding worker's database and spool files.
 */
const char *
ol_worker_directory(
	const struct ol_worker *worker)
{
	if (worker == NULL)
		return NULL;
	return worker->dir;
}

/*
 * Reports whether an application currently holds a FRONT lease for stream.
 */
int
ol_worker_front(
	const struct ol_worker *worker,
	const char *stream)
{
	struct ol_daemon *d;
	int front;

	if (worker == NULL || worker->daemon == NULL)
		return 0;
	d = worker->daemon;

	(void)pthread_mutex_lock(&d->state_lock);

	front = ol_control_server_has_front(d->control, ol_clock_ms(), stream);

	(void)pthread_mutex_unlock(&d->state_lock);

	return front;
}

/*
 * Updates worker's current progress counters and wakes the control watch loop.
 */
void
ol_worker_progress(
	struct ol_worker *worker,
	int64_t done,
	int64_t total)
{
	struct ol_daemon *d;

	if (worker == NULL || worker->daemon == NULL)
		return;
	d = worker->daemon;

	(void)pthread_mutex_lock(&d->state_lock);

	worker->done = done;
	worker->total = total;

	(void)pthread_mutex_unlock(&d->state_lock);

	daemon_post_simple_job(d, worker, DAEMON_JOB_STATUS, 0U);
}

/*
 * Updates worker's progress counters and its work together, so that one
 * status tells of both, and wakes the control watch loop.
 */
void
ol_worker_work(
	struct ol_worker *worker,
	int64_t done,
	int64_t total,
	const struct ol_work *work)
{
	struct ol_daemon *d;

	/* A worker that is gone tells nothing. */
	if (worker == NULL || worker->daemon == NULL || work == NULL)
		return;
	d = worker->daemon;

	/* The status reads the three under the same lock. */
	(void)pthread_mutex_lock(&d->state_lock);

	worker->done = done;
	worker->total = total;
	worker->work = *work;

	(void)pthread_mutex_unlock(&d->state_lock);

	/* One status for all of it. */
	daemon_post_simple_job(d, worker, DAEMON_JOB_STATUS, 0U);
}

/*
 * Posts a desktop notification on the main thread via kl_system_notify.
 */
void
ol_worker_notify(
	struct ol_worker *worker,
	const struct kl_notification *notification)
{
	struct daemon_main_job *job;

	if (worker == NULL || worker->daemon == NULL || notification == NULL)
		return;
	job = calloc(1U, sizeof(*job));
	if (job == NULL)
		return;
	job->kind = DAEMON_JOB_NOTIFY;
	job->worker = worker;
	job->notif = *notification;
	if (notification->app != NULL)
		job->app_str = strdup(notification->app);
	if (notification->title != NULL)
		job->title_str = strdup(notification->title);
	if (notification->body != NULL)
		job->body_str = strdup(notification->body);
	job->notif.app = job->app_str;
	job->notif.title = job->title_str;
	job->notif.body = job->body_str;
	daemon_post_job(worker->daemon, job);
}

/*
 * Reports whether the database was found damaged or newly initialized without
 * n/last when this worker opened it.
 */
int
ol_worker_damaged(
	const struct ol_worker *worker)
{
	if (worker == NULL)
		return 0;
	return worker->damaged_for_kind;
}

/*
 * Reports whether automatic synchronization is currently paused for worker.
 */
int
ol_worker_paused(
	const struct ol_worker *worker)
{
	int paused;

	if (worker == NULL || worker->daemon == NULL)
		return 0;
	(void)pthread_mutex_lock(&worker->daemon->state_lock);

	paused = worker->paused;

	(void)pthread_mutex_unlock(&worker->daemon->state_lock);
	return paused;
}

/*
 * Wakes worker from any thread to perform a sync round immediately.
 */
void
ol_worker_wake(
	struct ol_worker *worker,
	const char *stream)
{
	(void)stream;

	if (worker == NULL)
		return;
	(void)pthread_mutex_lock(&worker->lock);

	worker->need_sync = 1;
	(void)pthread_cond_broadcast(&worker->cond);

	(void)pthread_mutex_unlock(&worker->lock);
}

/*
 * Keeps word as the reason the status gives when the begin or the round under
 * way fails, on the worker's own thread.  It is forgotten when begin is called
 * again.
 */
void
ol_worker_reason(
	struct ol_worker *worker,
	const char *word)
{
	(void)snprintf(worker->reason, sizeof(worker->reason), "%s", word);
}

/*
 * Schedules run(system, context) to execute on the daemon's main loop thread.
 */
void
ol_worker_on_main(
	struct ol_worker *worker,
	void (*run)(struct kl_system *system, void *context),
	void *context)
{
	struct daemon_main_job *job;

	if (worker == NULL || worker->daemon == NULL || run == NULL)
		return;
	job = calloc(1U, sizeof(*job));
	if (job == NULL)
		return;
	job->kind = DAEMON_JOB_RUN;
	job->worker = worker;
	job->run = run;
	job->context = context;
	daemon_post_job(worker->daemon, job);
}

/*
 * Notifies the daemon that extra accounts changed and should be re-read.
 */
void
ol_daemon_accounts_changed(
	struct ol_daemon *daemon)
{
	if (daemon == NULL)
		return;
	(void)pthread_mutex_lock(&daemon->state_lock);

	daemon->extra_dirty = 1;

	(void)pthread_mutex_unlock(&daemon->state_lock);
	daemon_pipe_wake(daemon->worker_pipe[1]);
}

/*
 * Has the running daemon call its tick at once, from any thread; without a
 * running daemon the next one calls it in its first turn.
 */
void
ol_daemon_tick_soon(
	void)
{
	(void)pthread_mutex_lock(&daemon_tick_lock);
	daemon_tick_asked = 1;
	daemon_pipe_wake(daemon_tick_fd);
	(void)pthread_mutex_unlock(&daemon_tick_lock);
}

/*
 * Sends a notification on the main thread via kl_system_notify.
 */
int
ol_daemon_notify(
	struct ol_daemon *daemon,
	const struct kl_notification *notification,
	uint32_t *request)
{
	if (daemon == NULL || notification == NULL)
		return EINVAL;
	if (daemon->system == NULL)
		return ENOTSUP;
	return kl_system_notify(daemon->system, notification, request);
}

/* Scales ms by OL_DAEMON_TIME_DIV with a lower bound when ms > 0. */
static int64_t
daemon_scale_ms(
	int64_t ms,
	int64_t floor_ms)
{
	int64_t div;
	int64_t res;

	if (ms <= 0)
		return 0;
	div = OL_DAEMON_TIME_DIV;
	if (div <= 1LL)
		return ms;
	res = ms / div;
	if (res < floor_ms)
		res = floor_ms;
	return res;
}

/* Marks fd non-blocking and closed across exec. */
static int
daemon_set_nonblock_cloexec(
	int fd)
{
	int flags;

	flags = fcntl(fd, F_GETFL, 0);
	if (flags >= 0)
		(void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
	(void)fcntl(fd, F_SETFD, FD_CLOEXEC);
	return 0;
}

/* Writes one wake byte onto a self-pipe. */
static void
daemon_pipe_wake(
	int fd)
{
	const char byte = 1;
	ssize_t written;

	if (fd < 0)
		return;
	written = write(fd, &byte, 1U);
	(void)written;
}

/* Drains all bytes from a non-blocking self-pipe. */
static void
daemon_pipe_drain(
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

/* Async-signal-safe SIGTERM/SIGINT handler waking the main loop pipe. */
static void
daemon_sig_handler(
	int sig)
{
	int saved_errno;
	const char byte = 1;
	ssize_t wrote;

	(void)sig;
	saved_errno = errno;
	if (daemon_sig_write_fd >= 0) {
		wrote = write((int)daemon_sig_write_fd, &byte, 1U);
		(void)wrote;
	}
	errno = saved_errno;
}

/* Callback invoked on accountd thread when account list changes. */
static void
daemon_accounts_cb(
	void *context)
{
	struct ol_daemon *d;

	d = (struct ol_daemon *)context;
	if (d != NULL)
		daemon_pipe_wake(d->accounts_pipe[1]);
}

/* Advances the per-daemon xorshift32 PRNG for jittering reconnect delays. */
static uint32_t
daemon_rand_u32(
	struct ol_daemon *d)
{
	uint32_t x;

	x = d->rng_state;
	x ^= x << 13U;
	x ^= x >> 17U;
	x ^= x << 5U;
	d->rng_state = x;
	return x;
}

/* Writes bytes atomically to dir_path/file_name via temp + fsync + rename + dir fsync. */
static int
daemon_write_atomic(
	const char *dir_path,
	const char *file_name,
	const void *bytes,
	size_t len)
{
	char tmp_path[PATH_MAX];
	char dst_path[PATH_MAX];
	int fd;
	size_t off;
	ssize_t wrote;
	int error;

	if (snprintf(tmp_path, sizeof(tmp_path), "%s/.%s.tmp", dir_path, file_name) >= (int)sizeof(tmp_path) ||
	    snprintf(dst_path, sizeof(dst_path), "%s/%s", dir_path, file_name) >= (int)sizeof(dst_path)) {
		return ENAMETOOLONG;
	}
	fd = open(tmp_path, O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC, 0600);
	if (fd < 0)
		return errno;

	off = 0U;
	while (off < len) {
		wrote = write(fd, (const char *)bytes + off, len - off);
		if (wrote < 0) {
			if (errno == EINTR)
				continue;
			error = errno;
			(void)close(fd);
			(void)unlink(tmp_path);
			return error;
		}
		off += (size_t)wrote;
	}
	if (fsync(fd) != 0) {
		error = errno;
		(void)close(fd);
		(void)unlink(tmp_path);
		return error;
	}
	(void)close(fd);
	if (rename(tmp_path, dst_path) != 0) {
		error = errno;
		(void)unlink(tmp_path);
		return error;
	}
	return daemon_fsync_path(dir_path);
}

/* Flushes directory or file metadata to disk. */
static int
daemon_fsync_path(
	const char *path)
{
	int fd;
	int error;

	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return errno;
	error = fsync(fd) == 0 ? 0 : errno;
	(void)close(fd);
	return error;
}

/* Creates directory path with 0700 if missing. */
static int
daemon_mkdir_0700(
	const char *path)
{
	struct stat st;

	if (mkdir(path, 0700) == 0)
		return 0;
	if (errno != EEXIST)
		return errno;
	if (stat(path, &st) != 0)
		return errno;
	return S_ISDIR(st.st_mode) ? 0 : ENOTDIR;
}

/* Ensures <kind>/held exists before creating any account directory. */
static int
daemon_ensure_held(
	struct ol_daemon *d)
{
	char held_path[PATH_MAX];
	int fd;
	int error;

	if (d->held_present != 0)
		return 0;
	if (snprintf(held_path, sizeof(held_path), "%s/held", d->kind_dir) >= (int)sizeof(held_path))
		return ENAMETOOLONG;
	fd = open(held_path, O_CREAT | O_WRONLY | O_CLOEXEC, 0600);
	if (fd < 0)
		return errno;
	error = fsync(fd) == 0 ? 0 : errno;
	(void)close(fd);
	if (error != 0)
		return error;
	error = daemon_fsync_path(d->kind_dir);
	if (error == 0)
		d->held_present = 1;
	return error;
}

/* Removes <kind>/held when no account directories remain. */
static void
daemon_remove_held_if_empty(
	struct ol_daemon *d)
{
	char held_path[PATH_MAX];

	if (d->worker_count > 0U || ol_leave_has_held_entries(d->kind_dir) != 0)
		return;
	if (snprintf(held_path, sizeof(held_path), "%s/held", d->kind_dir) >= (int)sizeof(held_path))
		return;
	if (unlink(held_path) == 0 || errno == ENOENT) {
		d->held_present = 0;
		(void)daemon_fsync_path(d->kind_dir);
	}
}

/* Loads persisted pause rules from <kind>/control.json when present. */
static int
daemon_load_control_json(
	struct ol_daemon *d)
{
	char path[PATH_MAX];
	int fd;
	struct stat st;
	char *buf;
	ssize_t got;
	size_t off;
	struct mj_value *root;
	struct mj_value *arr;
	struct mj_value *item;
	int bval;
	int error;

	if (snprintf(path, sizeof(path), "%s/control.json", d->kind_dir) >= (int)sizeof(path))
		return ENAMETOOLONG;
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return errno == ENOENT ? 0 : errno;
	if (fstat(fd, &st) != 0 || st.st_size <= 0 || st.st_size > 1024 * 1024) {
		(void)close(fd);
		return 0;
	}
	buf = malloc((size_t)st.st_size + 1U);
	if (buf == NULL) {
		(void)close(fd);
		return ENOMEM;
	}
	off = 0U;
	while (off < (size_t)st.st_size) {
		got = read(fd, buf + off, (size_t)st.st_size - off);
		if (got <= 0)
			break;
		off += (size_t)got;
	}
	(void)close(fd);
	buf[off] = '\0';

	root = NULL;
	error = ol_json_parse(buf, off, &root);
	free(buf);
	if (error != 0)
		return error;

	if (ol_json_boolean(root, "pause_all", &bval) == 0)
		d->pause_all = bval != 0 ? 1 : 0;
	arr = ol_json_array(root, "paused");
	if (arr != NULL) {
		for (item = arr->child; item != NULL; item = item->next) {
			if (item->type == MJ_STRING && item->text != NULL && item->text[0] != '\0')
				daemon_list_add_id(&d->paused_ids, &d->paused_count, item->text);
		}
	}
	arr = ol_json_array(root, "resumed");
	if (arr != NULL) {
		for (item = arr->child; item != NULL; item = item->next) {
			if (item->type == MJ_STRING && item->text != NULL && item->text[0] != '\0')
				daemon_list_add_id(&d->resumed_ids, &d->resumed_count, item->text);
		}
	}
	mj_free(root);
	return 0;
}

/* Persists pause state atomically to <kind>/control.json. */
static int
daemon_save_control_json(
	const struct ol_daemon *d)
{
	struct mj_value *root;
	struct mj_value *paused_arr;
	struct mj_value *resumed_arr;
	struct mj_value *item;
	char *text;
	size_t len;
	size_t i;
	int error;

	root = mj_new(MJ_OBJECT);
	if (root == NULL)
		return ENOMEM;
	error = ol_json_set_boolean(root, "pause_all", d->pause_all);
	paused_arr = mj_new(MJ_ARRAY);
	resumed_arr = mj_new(MJ_ARRAY);
	if (error != 0 || paused_arr == NULL || resumed_arr == NULL) {
		mj_free(paused_arr);
		mj_free(resumed_arr);
		mj_free(root);
		return error != 0 ? error : ENOMEM;
	}
	if (mj_attach(root, "paused", paused_arr) != 0) {
		mj_free(paused_arr);
		mj_free(resumed_arr);
		mj_free(root);
		return ENOMEM;
	}
	if (mj_attach(root, "resumed", resumed_arr) != 0) {
		mj_free(resumed_arr);
		mj_free(root);
		return ENOMEM;
	}

	for (i = 0U; i < d->paused_count; i++) {
		item = mj_new(MJ_STRING);
		if (item == NULL || (item->text = strdup(d->paused_ids[i])) == NULL) {
			mj_free(item);
			mj_free(root);
			return ENOMEM;
		}
		mj_append(paused_arr, item);
	}
	for (i = 0U; i < d->resumed_count; i++) {
		item = mj_new(MJ_STRING);
		if (item == NULL || (item->text = strdup(d->resumed_ids[i])) == NULL) {
			mj_free(item);
			mj_free(root);
			return ENOMEM;
		}
		mj_append(resumed_arr, item);
	}

	text = NULL;
	len = 0U;
	error = ol_json_write(root, &text, &len);
	mj_free(root);
	if (error != 0)
		return error;

	error = daemon_write_atomic(d->kind_dir, "control.json", text, len);
	free(text);
	return error;
}

/* Returns 1 if id appears in list. */
static int
daemon_id_in_list(
	char (*const list)[33],
	size_t count,
	const char *id)
{
	size_t i;

	for (i = 0U; i < count; i++) {
		if (strcmp(list[i], id) == 0)
			return 1;
	}
	return 0;
}

/* Adds id to list if not already present. */
static void
daemon_list_add_id(
	char (**list)[33],
	size_t *count,
	const char *id)
{
	char (*grown)[33];

	if (id == NULL || id[0] == '\0')
		return;
	if (daemon_id_in_list(*list, *count, id) != 0)
		return;
	grown = realloc(*list, (*count + 1U) * sizeof((*list)[0]));
	if (grown == NULL)
		return;
	*list = grown;
	(void)snprintf((*list)[*count], 33U, "%s", id);
	(*count)++;
}

/* Removes id from list if present. */
static void
daemon_list_remove_id(
	char (*list)[33],
	size_t *count,
	const char *id)
{
	size_t i;

	if (id == NULL || id[0] == '\0')
		return;
	for (i = 0U; i < *count; i++) {
		if (strcmp(list[i], id) == 0) {
			if (i + 1U < *count)
				memcpy(list[i], list[*count - 1U], 33U);
			(*count)--;
			return;
		}
	}
}

/* Computes whether id should currently be paused under persisted rules. */
static int
daemon_is_account_paused(
	const struct ol_daemon *d,
	const char *id)
{
	if (daemon_id_in_list(d->paused_ids, d->paused_count, id) != 0)
		return 1;
	if (d->pause_all != 0 && daemon_id_in_list(d->resumed_ids, d->resumed_count, id) == 0)
		return 1;
	return 0;
}

/* Applies current pause state to all workers and wakes any newly unpaused workers. */
static void
daemon_apply_pause_state(
	struct ol_daemon *d)
{
	size_t i;

	for (i = 0U; i < d->worker_count; i++) {
		struct ol_worker *w;
		int new_paused;
		int old_paused;

		w = d->workers[i];
		new_paused = daemon_is_account_paused(d, w->account.id);
		(void)pthread_mutex_lock(&d->state_lock);
		old_paused = w->paused;
		w->paused = new_paused;
		if (w->missing == 0 && w->broken == 0 && w->held == 0 && w->keeping == 0 && w->has_forget == 0) {
			if (new_paused != 0)
				(void)snprintf(w->phase, sizeof(w->phase), "paused");
			else if (old_paused != 0)
				(void)snprintf(w->phase, sizeof(w->phase), "waiting");
		}
		(void)pthread_mutex_unlock(&d->state_lock);

		if (old_paused == 0 && new_paused != 0) {
			/* The calls of the account's work end; the session goes on for what the user opens. */
			if (w->cancel != NULL)
				ol_cancel_set(w->cancel);
		} else if (old_paused != 0 && new_paused == 0) {
			ol_cancel_reset(w->cancel);
			(void)pthread_mutex_lock(&w->lock);
			w->next_round_mono = ol_clock_ms();
			(void)pthread_cond_broadcast(&w->cond);
			(void)pthread_mutex_unlock(&w->lock);
		}
	}
	d->status_dirty = 1;
}

/* Writes account metadata atomically to <dir>/account.json. */
static int
daemon_write_account_json(
	const char *dir_path,
	const struct ol_account *acct,
	int is_extra)
{
	struct mj_value *root;
	char *text;
	size_t len;
	int error;

	root = mj_new(MJ_OBJECT);
	if (root == NULL)
		return ENOMEM;
	error = ol_json_set_text(root, "id", acct->id);
	if (error == 0)
		error = ol_json_set_integer(root, "service", (int64_t)acct->service);
	if (error == 0)
		error = ol_json_set_text(root, "address", acct->address);
	if (error == 0)
		error = ol_json_set_integer(root, "uses", (int64_t)acct->uses);
	if (error == 0)
		error = ol_json_set_boolean(root, "extra", is_extra != 0 ? 1 : 0);
	if (error != 0) {
		mj_free(root);
		return error;
	}
	text = NULL;
	len = 0U;
	error = ol_json_write(root, &text, &len);
	mj_free(root);
	if (error != 0)
		return error;

	error = daemon_write_atomic(dir_path, "account.json", text, len);
	free(text);
	return error;
}

/* Reads <dir>/account.json into acct and is_extra. */
static int
daemon_read_account_json(
	const char *dir_path,
	struct ol_account *acct,
	int *is_extra)
{
	char path[PATH_MAX];
	int fd;
	struct stat st;
	char *buf;
	size_t off;
	ssize_t got;
	struct mj_value *root;
	const char *id_txt;
	const char *addr_txt;
	int64_t svc;
	int64_t uses;
	int extra_b;
	int error;

	if (snprintf(path, sizeof(path), "%s/account.json", dir_path) >= (int)sizeof(path))
		return ENAMETOOLONG;
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return errno;
	if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 || st.st_size > 65536) {
		(void)close(fd);
		return EINVAL;
	}
	buf = malloc((size_t)st.st_size + 1U);
	if (buf == NULL) {
		(void)close(fd);
		return ENOMEM;
	}
	off = 0U;
	while (off < (size_t)st.st_size) {
		got = read(fd, buf + off, (size_t)st.st_size - off);
		if (got <= 0)
			break;
		off += (size_t)got;
	}
	(void)close(fd);
	buf[off] = '\0';

	root = NULL;
	error = ol_json_parse(buf, off, &root);
	free(buf);
	if (error != 0)
		return error;

	id_txt = ol_json_text(root, "id");
	addr_txt = ol_json_text(root, "address");
	if (id_txt == NULL || id_txt[0] == '\0' || ol_json_integer(root, "service", &svc) != 0) {
		mj_free(root);
		return EINVAL;
	}
	memset(acct, 0, sizeof(*acct));
	(void)snprintf(acct->id, sizeof(acct->id), "%s", id_txt);
	acct->service = (unsigned)svc;
	if (addr_txt != NULL)
		(void)snprintf(acct->address, sizeof(acct->address), "%s", addr_txt);
	if (ol_json_integer(root, "uses", &uses) == 0 && uses >= 0)
		acct->uses = (unsigned)uses;
	extra_b = 0;
	(void)ol_json_boolean(root, "extra", &extra_b);
	if (is_extra != NULL)
		*is_extra = extra_b != 0 ? 1 : 0;
	mj_free(root);
	return 0;
}

/* Finds the service descriptor matching service ID in kind->services. */
static const struct ol_service *
daemon_find_service(
	const struct ol_daemon_kind *kind,
	unsigned service)
{
	size_t i;

	if (kind == NULL || kind->services == NULL)
		return NULL;
	for (i = 0U; i < kind->service_count; i++) {
		if (kind->services[i].service == service)
			return &kind->services[i];
	}
	return NULL;
}

/* Compares two nullable extra settings strings for equality. */
static int
daemon_settings_equal(
	const char *a,
	const char *b)
{
	if (a == NULL && b == NULL)
		return 1;
	if (a == NULL || b == NULL)
		return 0;
	return strcmp(a, b) == 0 ? 1 : 0;
}

/* Compares all fields of two ol_account snapshots. */
static int
daemon_accounts_equal(
	const struct ol_account *a,
	const struct ol_account *b)
{
	if (a->service != b->service || a->uses != b->uses || a->state != b->state)
		return 0;
	if (strcmp(a->id, b->id) != 0 || strcmp(a->address, b->address) != 0)
		return 0;
	return 1;
}

/* Frees an array of ol_extra returned by kind->extra. */
static void
daemon_free_extra_array(
	struct ol_extra *items,
	size_t count)
{
	size_t i;

	if (items == NULL)
		return;
	for (i = 0U; i < count; i++)
		free(items[i].settings);
	free(items);
}

/* Enqueues a cross-thread main-loop job and wakes worker_pipe. */
static void
daemon_post_job(
	struct ol_daemon *d,
	struct daemon_main_job *job)
{
	(void)pthread_mutex_lock(&d->state_lock);

	job->next = NULL;
	if (d->job_tail != NULL)
		d->job_tail->next = job;
	else
		d->job_head = job;
	d->job_tail = job;

	(void)pthread_mutex_unlock(&d->state_lock);
	daemon_pipe_wake(d->worker_pipe[1]);
}

/* Enqueues a simple main-loop notification job without extra heap payloads. */
static void
daemon_post_simple_job(
	struct ol_daemon *d,
	struct ol_worker *w,
	unsigned kind,
	uint64_t serial)
{
	struct daemon_main_job *job;

	job = calloc(1U, sizeof(*job));
	if (job == NULL)
		return;
	job->kind = kind;
	job->worker = w;
	job->serial = serial;
	daemon_post_job(d, job);
}

/* Returns 1 when kind->background is configured and currently set to 1. */
static int
daemon_background_enabled(
	const struct ol_daemon *d)
{
	if (d->kind->background == NULL || d->settings == NULL)
		return 0;
	return kl_settings_get_int(d->settings, d->kind->background, 0) == 1 ? 1 : 0;
}

/* Computes the current round polling interval for worker based on front and power state. */
static int64_t
daemon_worker_interval_ms(
	const struct ol_daemon *d,
	const struct ol_worker *w)
{
	int64_t base_ms;
	int front;

	front = ol_control_server_has_front(d->control, ol_clock_ms(), NULL);
	if (front != 0) {
		base_ms = d->kind->front_ms > 0 ? d->kind->front_ms : 60000LL;
	} else if (d->power_source == KL_POWER_SOURCE_BATTERY) {
		if (d->battery_percent >= 0 && d->battery_percent < 20)
			return 0;
		base_ms = d->kind->battery_ms > 0 ? d->kind->battery_ms : 900000LL;
	} else {
		base_ms = d->kind->back_ms > 0 ? d->kind->back_ms : 300000LL;
	}

	if (w->wait_backoff_ms > base_ms)
		base_ms = w->wait_backoff_ms;
	return daemon_scale_ms(base_ms, 50LL);
}

/* Launches kind->program asynchronously via double-fork without leaving zombies. */
static void
daemon_spawn_program(
	const char *program)
{
	pid_t pid;
	pid_t grand;

	if (program == NULL || program[0] == '\0')
		return;
	pid = fork();
	if (pid != 0)
		return;
	grand = fork();
	if (grand == 0) {
		char *args[2];

		args[0] = (char *)program;
		args[1] = NULL;
		(void)execvp(program, args);
		_exit(127);
	}
	_exit(0);
}

/* Finds a worker by account id. */
static struct ol_worker *
daemon_find_worker(
	struct ol_daemon *d,
	const char *id)
{
	size_t i;

	if (id == NULL || id[0] == '\0')
		return NULL;
	for (i = 0U; i < d->worker_count; i++) {
		if (strcmp(d->workers[i]->account.id, id) == 0)
			return d->workers[i];
	}
	return NULL;
}

/* The first worker whose thread runs and is not being started again, or NULL. */
static struct ol_worker *
daemon_first_running(
	struct ol_daemon *d)
{
	size_t i;

	for (i = 0U; i < d->worker_count; i++) {
		if (d->workers[i]->restarting == 0 && d->workers[i]->thread_running != 0)
			return d->workers[i];
	}
	return NULL;
}

/* Finds an inactive/missing worker directory matching id or (service, address) for adoption. */
static struct ol_worker *
daemon_find_adoptable(
	struct ol_daemon *d,
	const struct ol_account *acct,
	int is_extra)
{
	size_t i;

	for (i = 0U; i < d->worker_count; i++) {
		struct ol_worker *w;

		w = d->workers[i];
		if (w->is_extra != is_extra)
			continue;
		if (w->has_forget != 0 || w->held != 0 || w->hold_pending != 0 || w->purge_failed_restore != 0)
			continue;
		if (w->missing == 0 && w->missing_since_mono == 0 && w->pending_adopt_retry == 0)
			continue;
		if (strcmp(w->account.id, acct->id) == 0)
			return w;
	}
	for (i = 0U; i < d->worker_count; i++) {
		struct ol_worker *w;

		w = d->workers[i];
		if (w->is_extra != is_extra)
			continue;
		if (w->has_forget != 0 || w->held != 0 || w->hold_pending != 0 || w->purge_failed_restore != 0)
			continue;
		if (w->missing == 0 && w->missing_since_mono == 0 && w->pending_adopt_retry == 0)
			continue;
		if (w->account.service == acct->service &&
		    acct->address[0] != '\0' &&
		    strcmp(w->account.address, acct->address) == 0) {
			return w;
		}
	}
	return NULL;
}

/* Starts the background thread for worker w. */
static int
daemon_start_worker_thread(
	struct ol_worker *w)
{
	int error;

	if (w->thread_running != 0)
		return 0;
	w->stop_flag = 0;
	if (w->cancel == NULL) {
		error = ol_cancel_new(&w->cancel);
		if (error != 0)
			return error;
	}
	w->ended = 0;
	error = pthread_create(&w->thread, NULL, daemon_worker_thread, w);
	if (error != 0)
		return error;
	w->thread_running = 1;
	return 0;
}

/* Requests worker w to cancel network I/O and exit its thread. */
static void
daemon_request_worker_stop(
	struct ol_worker *w)
{
	if (w->cancel != NULL)
		ol_cancel_set(w->cancel);
	if (w->session != NULL)
		ol_session_stop(w->session);
	(void)pthread_mutex_lock(&w->lock);

	w->stop_flag = 1;
	(void)pthread_cond_broadcast(&w->cond);

	(void)pthread_mutex_unlock(&w->lock);
}

/* Joins worker w's thread if currently running. */
static void
daemon_join_worker_thread(
	struct ol_worker *w)
{
	if (w->thread_running != 0) {
		(void)pthread_join(w->thread, NULL);
		w->thread_running = 0;
	}
	if (w->cancel != NULL) {
		ol_cancel_free(w->cancel);
		w->cancel = NULL;
	}
}

/*
 * Adopts an existing inactive/missing directory into new_acct following the
 * strict durability order before starting its worker.
 */
static int
daemon_adopt_directory(
	struct ol_daemon *d,
	struct ol_worker *old_w,
	const char *old_dir,
	const struct ol_account *new_acct,
	int is_extra,
	const char *settings,
	struct ol_worker **out_w)
{
	char db_path[PATH_MAX];
	char new_dir[PATH_MAX];
	struct ol_db *db;
	struct ol_queue *q;
	unsigned damaged;
	void *tmp_val;
	size_t tmp_len;
	int has_n_last;
	int error;

	/* Stops any active missing-mode worker on the directory before touching its DB. */
	if (old_w != NULL) {
		daemon_request_worker_stop(old_w);
		daemon_join_worker_thread(old_w);
	}

	if (snprintf(db_path, sizeof(db_path), "%s/data.db", old_dir) >= (int)sizeof(db_path) ||
	    snprintf(new_dir, sizeof(new_dir), "%s/%s", d->kind_dir, new_acct->id) >= (int)sizeof(new_dir)) {
		return ENAMETOOLONG;
	}

	db = NULL;
	damaged = 0U;
	error = ol_db_open(db_path, OL_DB_WRITE, &db, &damaged);
	if (error != 0)
		return error;

	/* Marks n/begin when n/last is missing without clearing it here. */
	tmp_val = NULL;
	tmp_len = 0U;
	has_n_last = (ol_db_get(db, "n/last", &tmp_val, &tmp_len) == 0);
	free(tmp_val);
	if (has_n_last == 0) {
		struct ol_batch *nb;

		error = ol_batch_new(&nb);
		if (error == 0) {
			error = ol_batch_put(nb, "n/begin", "1", 1U);
			if (error == 0)
				error = ol_db_commit(db, nb);
			ol_batch_free(nb);
		}
		if (error != 0) {
			ol_db_close(db);
			return error;
		}
	}

	/* Opens the queue (draining incoming/) without calling ol_db_damage_done. */
	q = NULL;
	error = ol_queue_open(db, old_dir, damaged, d->kind->queue, old_w, &q);
	if (error != 0) {
		ol_db_close(db);
		return error;
	}

	error = ol_queue_hold(q, "returned");
	if (error != 0) {
		ol_queue_close(q);
		ol_db_close(db);
		return error;
	}

	daemon_worker_reset_streams(db);

	error = daemon_write_account_json(old_dir, new_acct, is_extra);
	ol_queue_close(q);
	ol_db_close(db);
	if (error != 0)
		return error;

	if (strcmp(old_dir, new_dir) != 0) {
		if (rename(old_dir, new_dir) != 0)
			return errno;
		error = daemon_fsync_path(d->kind_dir);
		if (error != 0)
			return error;
	}

	if (old_w != NULL) {
		(void)snprintf(old_w->dir, sizeof(old_w->dir), "%s", new_dir);
		old_w->account = *new_acct;
		old_w->is_extra = is_extra;
		free(old_w->settings);
		old_w->settings = settings != NULL ? strdup(settings) : NULL;
		old_w->missing = 0;
		old_w->missing_since_mono = 0;
		old_w->broken = 0;
		old_w->newer = 0;
		old_w->pending_adopt_retry = 0;
		old_w->paused = daemon_is_account_paused(d, new_acct->id);
		(void)snprintf(old_w->phase, sizeof(old_w->phase), "%s", old_w->paused ? "paused" : "waiting");
		old_w->error[0] = '\0';
		*out_w = old_w;
		return daemon_start_worker_thread(old_w);
	}

	return 0;
}

/* Initializes a worker condition variable using CLOCK_MONOTONIC deadlines. */
static void
daemon_init_mono_cond(
	pthread_cond_t *cond)
{
	pthread_condattr_t attr;

	if (pthread_condattr_init(&attr) == 0) {
		if (pthread_condattr_setclock(&attr, CLOCK_MONOTONIC) == 0) {
			(void)pthread_cond_init(cond, &attr);
			(void)pthread_condattr_destroy(&attr);
			return;
		}
		(void)pthread_condattr_destroy(&attr);
	}
	(void)pthread_cond_init(cond, NULL);
}

/* Creates a brand new account directory atomically via temp dir -> account.json -> rename. */
static int
daemon_create_account_dir(
	struct ol_daemon *d,
	const struct ol_account *acct,
	int is_extra,
	const char *settings,
	struct ol_worker **out_w)
{
	char tmp_dir[PATH_MAX];
	char final_dir[PATH_MAX];
	struct ol_worker *w;
	int error;

	if (d->worker_count >= DAEMON_WORKERS_MAX)
		return ENOMEM;

	error = daemon_ensure_held(d);
	if (error != 0)
		return error;

	d->next_tmp_seq++;
	if (snprintf(tmp_dir, sizeof(tmp_dir), "%s/tmp-%llu", d->kind_dir, (unsigned long long)d->next_tmp_seq) >= (int)sizeof(tmp_dir) ||
	    snprintf(final_dir, sizeof(final_dir), "%s/%s", d->kind_dir, acct->id) >= (int)sizeof(final_dir)) {
		return ENAMETOOLONG;
	}

	error = daemon_mkdir_0700(tmp_dir);
	if (error != 0)
		return error;
	error = daemon_write_account_json(tmp_dir, acct, is_extra);
	if (error != 0)
		return error;
	if (rename(tmp_dir, final_dir) != 0)
		return errno;
	error = daemon_fsync_path(d->kind_dir);
	if (error != 0)
		return error;

	w = calloc(1U, sizeof(*w));
	if (w == NULL)
		return ENOMEM;
	w->daemon = d;
	w->account = *acct;
	w->is_extra = is_extra;
	w->settings = settings != NULL ? strdup(settings) : NULL;
	(void)snprintf(w->dir, sizeof(w->dir), "%s", final_dir);
	w->total = -1;
	ol_work_clear(&w->work);
	w->paused = daemon_is_account_paused(d, acct->id);
	(void)snprintf(w->phase, sizeof(w->phase), "%s", w->paused ? "paused" : "waiting");
	(void)pthread_mutex_init(&w->lock, NULL);
	daemon_init_mono_cond(&w->cond);
	daemon_init_mono_cond(&w->hand_cond);

	d->workers[d->worker_count++] = w;
	*out_w = w;
	return daemon_start_worker_thread(w);
}

/* Scans <kind_dir> at startup for existing account directories bearing account.json. */
static void
daemon_scan_existing_dirs(
	struct ol_daemon *d)
{
	DIR *dir;
	struct dirent *de;

	dir = opendir(d->kind_dir);
	if (dir == NULL)
		return;
	while ((de = readdir(dir)) != NULL) {
		char sub[PATH_MAX];
		struct stat st;
		struct ol_account acct;
		int is_extra;
		struct ol_worker *w;

		if (de->d_name[0] == '.')
			continue;
		if (strncmp(de->d_name, "tmp-", 4) == 0 ||
		    strncmp(de->d_name, "purge-", 6) == 0 ||
		    strncmp(de->d_name, "gone-", 5) == 0) {
			continue;
		}
		if (snprintf(sub, sizeof(sub), "%s/%s", d->kind_dir, de->d_name) >= (int)sizeof(sub))
			continue;
		if (stat(sub, &st) != 0 || !S_ISDIR(st.st_mode))
			continue;
		is_extra = 0;
		if (daemon_read_account_json(sub, &acct, &is_extra) != 0)
			continue;
		if (d->worker_count >= DAEMON_WORKERS_MAX)
			break;
		(void)daemon_ensure_held(d);
		w = calloc(1U, sizeof(*w));
		if (w == NULL)
			break;
		w->daemon = d;
		w->account = acct;
		w->is_extra = is_extra;
		(void)snprintf(w->dir, sizeof(w->dir), "%s", sub);
		w->total = -1;
		ol_work_clear(&w->work);
		w->paused = daemon_is_account_paused(d, acct.id);
		{
			struct ol_leave_forget_mark fmark;
			int fpres;

			fpres = 0;
			if (ol_leave_read_forget(sub, &fmark, &fpres) == 0 && fpres != 0)
				w->has_forget = 1;
		}
		(void)snprintf(w->phase, sizeof(w->phase), "%s", w->has_forget ? "held" : (w->paused ? "paused" : "waiting"));
		(void)pthread_mutex_init(&w->lock, NULL);
		daemon_init_mono_cond(&w->cond);
		daemon_init_mono_cond(&w->hand_cond);
		d->workers[d->worker_count++] = w;
	}
	(void)closedir(dir);
}

/* Re-reads kind->extra, keeping the prior snapshot if extra fails with errno != 0. */
static void
daemon_reload_extra(
	struct ol_daemon *d)
{
	struct ol_extra *fresh;
	size_t fresh_count;

	if (d->kind->extra == NULL)
		return;
	errno = 0;
	fresh_count = 0U;
	fresh = d->kind->extra(&fresh_count);
	if (fresh == NULL && errno != 0)
		return;

	daemon_free_extra_array(d->extra_items, d->extra_count);
	d->extra_items = fresh;
	d->extra_count = fresh_count;
}

/*
 * Reconciles active workers against accountd (when known == 1) and kind->extra,
 * handling adoption, 60s missing grace, extra settings restarts, held, and idle exit.
 */
static void
daemon_reconcile(
	struct ol_daemon *d)
{
	struct ol_account target_accts[DAEMON_WORKERS_MAX];
	size_t target_count;
	int known;
	int64_t now_ms;
	size_t i;
	size_t j;

	now_ms = ol_clock_ms();
	known = 0;
	target_count = 0U;
	if (d->accounts != NULL) {
		target_count = ol_accounts_copy(d->accounts,
						d->kind->use,
						target_accts,
						DAEMON_WORKERS_MAX,
						&known);
		if (target_count > DAEMON_WORKERS_MAX)
			target_count = DAEMON_WORKERS_MAX;
	}
	d->known = known;

	/* Starts any startup worker holding forget.json so its DB opens before leave evaluation. */
	for (i = 0U; i < d->worker_count; i++) {
		struct ol_worker *w;

		w = d->workers[i];
		if (w->has_forget != 0 && w->thread_running == 0 && w->broken == 0 && w->purge_failed_restore == 0)
			(void)daemon_start_worker_thread(w);
	}

	/* Evaluates pending removal marks before adoption so L20 resolves marks first. */
	daemon_evaluate_leaves(d);

	/* Processes extra accounts regardless of whether accountd is reachable. */
	for (i = 0U; i < d->extra_count; i++) {
		const struct ol_extra *ex;
		struct ol_worker *w;

		ex = &d->extra_items[i];
		w = daemon_find_worker(d, ex->account.id);
		if (w != NULL && w->is_extra != 0) {
			if (w->has_forget != 0 || w->held != 0 || w->hold_pending != 0 || w->purge_failed_restore != 0) {
				if (daemon_accounts_equal(&w->account, &ex->account) == 0 ||
				    daemon_settings_equal(w->settings, ex->settings) == 0) {
					w->pending_extra_restart = 1;
				}
				continue;
			}
			if (w->missing != 0 || w->pending_adopt_retry != 0) {
				int err;

				err = daemon_adopt_directory(d, w, w->dir, &ex->account, 1, ex->settings, &w);
				if (err != 0) {
					w->pending_adopt_retry = 1;
					w->broken = 1;
					w->newer = (err == ENOTSUP) ? 1 : 0;
					w->broken_retry_mono = now_ms + daemon_scale_ms(DAEMON_BROKEN_RETRY_MS, 100LL);
					(void)snprintf(w->phase, sizeof(w->phase), "broken");
					(void)snprintf(w->error, sizeof(w->error), "%s", err == ENOTSUP ? "newer" : "");
				}
			} else if (daemon_accounts_equal(&w->account, &ex->account) == 0 ||
				   daemon_settings_equal(w->settings, ex->settings) == 0) {
				if (strcmp(w->phase, "held") == 0 || strcmp(w->phase, "keeping") == 0) {
					w->pending_extra_restart = 1;
				} else if (w->restarting == 0) {
					w->restarting = 1;
					daemon_request_worker_stop(w);
					daemon_join_worker_thread(w);
					w->account = ex->account;
					free(w->settings);
					w->settings = ex->settings != NULL ? strdup(ex->settings) : NULL;
					(void)daemon_write_account_json(w->dir, &w->account, 1);
					(void)daemon_start_worker_thread(w);
				}
			} else {
				if (w->missing_since_mono > 0) {
					w->missing_since_mono = 0;
					ol_cancel_reset(w->cancel);
				}
				if (w->thread_running == 0 && w->restarting == 0) {
					free(w->settings);
					w->settings = ex->settings != NULL ? strdup(ex->settings) : NULL;
					(void)daemon_start_worker_thread(w);
				}
			}
			continue;
		}

		w = daemon_find_adoptable(d, &ex->account, 1);
		if (w != NULL) {
			int err;

			err = daemon_adopt_directory(d, w, w->dir, &ex->account, 1, ex->settings, &w);
			if (err != 0) {
				w->pending_adopt_retry = 1;
				w->broken = 1;
				w->newer = (err == ENOTSUP) ? 1 : 0;
				w->broken_retry_mono = now_ms + daemon_scale_ms(DAEMON_BROKEN_RETRY_MS, 100LL);
				(void)snprintf(w->phase, sizeof(w->phase), "broken");
				(void)snprintf(w->error, sizeof(w->error), "%s", err == ENOTSUP ? "newer" : "");
			}
		} else {
			(void)daemon_create_account_dir(d, &ex->account, 1, ex->settings, &w);
		}
	}

	/* Marks missing extra accounts and transitions them after 60 seconds. */
	for (i = 0U; i < d->worker_count; i++) {
		struct ol_worker *w;
		int found;

		w = d->workers[i];
		if (w->is_extra == 0)
			continue;
		found = 0;
		for (j = 0U; j < d->extra_count; j++) {
			if (strcmp(w->account.id, d->extra_items[j].account.id) == 0) {
				found = 1;
				break;
			}
		}
		if (found != 0)
			continue;
		if (w->missing != 0 || w->has_forget != 0 || w->held != 0 || w->hold_pending != 0 || w->keeping != 0 || w->purge_failed_restore != 0)
			continue;
		if (w->missing_since_mono == 0) {
			w->missing_since_mono = now_ms;
			if (w->cancel != NULL)
				ol_cancel_set(w->cancel);
		} else if (now_ms - w->missing_since_mono >= daemon_scale_ms(DAEMON_MISSING_GRACE_MS, 50LL)) {
			daemon_request_worker_stop(w);
			daemon_join_worker_thread(w);
			w->missing = 1;
			(void)pthread_mutex_lock(&d->state_lock);
			(void)snprintf(w->phase, sizeof(w->phase), "missing");
			w->error[0] = '\0';
			(void)pthread_mutex_unlock(&d->state_lock);
			(void)daemon_start_worker_thread(w);
		}
	}

	/* Only reconciles accountd-backed accounts once known == 1. */
	if (known != 0) {
		for (i = 0U; i < target_count; i++) {
			const struct ol_account *ta;
			struct ol_worker *w;

			ta = &target_accts[i];
			w = daemon_find_worker(d, ta->id);
			if (w != NULL && w->is_extra == 0) {
				if (w->has_forget != 0 || w->held != 0 || w->hold_pending != 0 || w->purge_failed_restore != 0) {
					if (w->thread_running == 0 && w->restarting == 0 && w->purge_failed_restore == 0)
						(void)daemon_start_worker_thread(w);
					continue;
				}
				if (w->missing != 0 || w->pending_adopt_retry != 0) {
					int err;

					err = daemon_adopt_directory(d, w, w->dir, ta, 0, NULL, &w);
					if (err != 0) {
						w->pending_adopt_retry = 1;
						w->broken = 1;
						w->newer = (err == ENOTSUP) ? 1 : 0;
						w->broken_retry_mono = now_ms + daemon_scale_ms(DAEMON_BROKEN_RETRY_MS, 100LL);
						(void)snprintf(w->phase, sizeof(w->phase), "broken");
						(void)snprintf(w->error, sizeof(w->error), "%s", err == ENOTSUP ? "newer" : "");
					}
				} else {
					int became_ok;

					became_ok = (w->account.state != KL_ONLINE_OK && ta->state == KL_ONLINE_OK) ? 1 : 0;
					w->account = *ta;
					if (w->missing_since_mono > 0) {
						w->missing_since_mono = 0;
						ol_cancel_reset(w->cancel);
					}
					if (w->thread_running == 0) {
						(void)daemon_start_worker_thread(w);
					} else if (became_ok != 0) {
						if (w->session != NULL)
							ol_session_network_changed(w->session);
						if (w->queue != NULL)
							ol_queue_wake(w->queue);
						(void)pthread_mutex_lock(&w->lock);
						w->need_sync = 1;
						(void)pthread_cond_broadcast(&w->cond);
						(void)pthread_mutex_unlock(&w->lock);
					}
				}
				continue;
			}

			w = daemon_find_adoptable(d, ta, 0);
			if (w != NULL) {
				int err;

				err = daemon_adopt_directory(d, w, w->dir, ta, 0, NULL, &w);
				if (err != 0) {
					w->pending_adopt_retry = 1;
					w->broken = 1;
					w->newer = (err == ENOTSUP) ? 1 : 0;
					w->broken_retry_mono = now_ms + daemon_scale_ms(DAEMON_BROKEN_RETRY_MS, 100LL);
					(void)snprintf(w->phase, sizeof(w->phase), "broken");
					(void)snprintf(w->error, sizeof(w->error), "%s", err == ENOTSUP ? "newer" : "");
				}
			} else {
				int defer_for_leave;

				defer_for_leave = 0;
				for (j = 0U; j < d->worker_count; j++) {
					struct ol_worker *ow;

					ow = d->workers[j];
					if (ow->is_extra == 0 && ow->has_forget != 0 &&
					    ow->broken == 0 && ow->newer == 0 &&
					    ow->account.service == ta->service &&
					    ta->address[0] != '\0' &&
					    strcmp(ow->account.address, ta->address) == 0) {
						defer_for_leave = 1;
						break;
					}
				}
				if (defer_for_leave == 0)
					(void)daemon_create_account_dir(d, ta, 0, NULL, &w);
			}
		}

		/* Stops network on absent accountd accounts and marks missing after 60 seconds. */
		for (i = 0U; i < d->worker_count; i++) {
			struct ol_worker *w;
			int found;

			w = d->workers[i];
			if (w->is_extra != 0)
				continue;
			found = 0;
			for (j = 0U; j < target_count; j++) {
				if (strcmp(w->account.id, target_accts[j].id) == 0) {
					found = 1;
					break;
				}
			}
			if (found != 0)
				continue;
			if (w->missing != 0 || w->has_forget != 0 || w->held != 0 || w->hold_pending != 0 || w->keeping != 0 || w->purge_failed_restore != 0)
				continue;
			if (w->missing_since_mono == 0) {
				w->missing_since_mono = now_ms;
				if (w->cancel != NULL)
					ol_cancel_set(w->cancel);
			} else if (now_ms - w->missing_since_mono >= daemon_scale_ms(DAEMON_MISSING_GRACE_MS, 50LL)) {
				daemon_request_worker_stop(w);
				daemon_join_worker_thread(w);
				w->missing = 1;
				(void)pthread_mutex_lock(&d->state_lock);
				(void)snprintf(w->phase, sizeof(w->phase), "missing");
				w->error[0] = '\0';
				(void)pthread_mutex_unlock(&d->state_lock);
				(void)daemon_start_worker_thread(w);
			}
		}
	} else {
		/* While known == 0, still start startup workers so they answer control ops in waiting. */
		for (i = 0U; i < d->worker_count; i++) {
			if (d->workers[i]->is_extra == 0 && d->workers[i]->thread_running == 0 && d->workers[i]->restarting == 0)
				(void)daemon_start_worker_thread(d->workers[i]);
		}
	}

	/* Updates <kind>/held and 60-second idle exit timer. */
	if (d->worker_count == 0U)
		daemon_remove_held_if_empty(d);

	if (known != 0 && target_count == 0U && d->extra_count == 0U && d->worker_count == 0U &&
	    daemon_background_enabled(d) == 0) {
		if (d->idle_since_mono == 0)
			d->idle_since_mono = now_ms;
	} else {
		d->idle_since_mono = 0;
	}
	d->status_dirty = 1;
}

/* Wakes all active workers with staggered 5s + 0..10s jitter on connectivity recovery. */
static void
daemon_trigger_network_recovery(
	struct ol_daemon *d)
{
	int64_t now_ms;
	size_t i;

	now_ms = ol_clock_ms();
	for (i = 0U; i < d->worker_count; i++) {
		struct ol_worker *w;
		int64_t jitter;

		w = d->workers[i];
		if (w->missing != 0 || w->paused != 0 || w->broken != 0)
			continue;
		if (w->session != NULL)
			ol_session_network_changed(w->session);
		if (w->queue != NULL)
			ol_queue_wake(w->queue);

		jitter = (int64_t)(daemon_rand_u32(d) % (uint32_t)(DAEMON_NET_RECOVER_JITTER_MS + 1LL));
		(void)pthread_mutex_lock(&w->lock);
		w->next_round_mono = now_ms + daemon_scale_ms(DAEMON_NET_RECOVER_BASE_MS + jitter, 20LL);
		w->local_run_mono = now_ms + daemon_scale_ms(DAEMON_NET_RECOVER_BASE_MS + jitter, 20LL);
		(void)pthread_cond_broadcast(&w->cond);
		(void)pthread_mutex_unlock(&w->lock);
	}
}

/* Rebuilds the cached JSON string for STATUS and WATCH broadcasts. */
static void
daemon_refresh_status_cache(
	struct ol_daemon *d)
{
	struct ol_status_account accts[DAEMON_WORKERS_MAX];
	char *json;
	size_t len;
	size_t i;

	(void)pthread_mutex_lock(&d->state_lock);

	for (i = 0U; i < d->worker_count; i++) {
		const struct ol_worker *w;
		struct ol_status_account *dst;

		w = d->workers[i];
		dst = &accts[i];
		memset(dst, 0, sizeof(*dst));
		(void)snprintf(dst->id, sizeof(dst->id), "%s", w->account.id);
		(void)snprintf(dst->phase, sizeof(dst->phase), "%s", w->phase);
		(void)snprintf(dst->error, sizeof(dst->error), "%s", w->error);
		dst->last = w->last_sync_s;
		dst->pending = w->pending;
		dst->blocked = w->blocked;
		dst->skipped = w->skipped;
		dst->total = w->total;
		dst->done = w->done;
		dst->work = w->work;
		dst->paused = w->paused;
	}

	(void)pthread_mutex_unlock(&d->state_lock);

	json = NULL;
	len = 0U;
	if (ol_status_to_json(d->kind->name, accts, d->worker_count, &json, &len) == 0) {
		free(d->cached_status_json);
		d->cached_status_json = json;
		d->cached_status_len = len;
		ol_control_server_notify_status(d->control);
	}
	d->status_dirty = 0;
}

/* Replies to OP_BLOCKED (up to 50 items after seq) on req->client_id. */
static void
daemon_handle_blocked_req(
	struct ol_daemon *d,
	const struct ol_control_request *req,
	struct mj_value *root)
{
	const char *acct_id;
	int64_t after_seq;
	struct ol_worker *w;
	struct mj_value *resp;
	struct mj_value *arr;
	char cursor[OL_DB_KEY_MAX + 1U];
	int has_cursor;
	size_t count;
	int more;
	char *out_json;
	size_t out_len;
	int error;

	acct_id = ol_json_text(root, "account");
	after_seq = 0;
	(void)ol_json_integer(root, "after", &after_seq);
	if (acct_id == NULL || acct_id[0] == '\0') {
		(void)ol_control_server_reply_error(d->control, req->client_id, req->request, EINVAL);
		return;
	}
	w = daemon_find_worker(d, acct_id);
	if (w == NULL) {
		(void)ol_control_server_reply_error(d->control, req->client_id, req->request, ENOENT);
		return;
	}
	if (w->newer != 0) {
		(void)ol_control_server_reply_error(d->control, req->client_id, req->request, ENOTSUP);
		return;
	}
	if (w->db == NULL) {
		(void)ol_control_server_reply_error(d->control, req->client_id, req->request, EAGAIN);
		return;
	}

	resp = mj_new(MJ_OBJECT);
	arr = mj_new(MJ_ARRAY);
	if (resp == NULL || arr == NULL || mj_attach(resp, "changes", arr) != 0) {
		mj_free(arr);
		mj_free(resp);
		(void)ol_control_server_reply_error(d->control, req->client_id, req->request, ENOMEM);
		return;
	}

	count = 0U;
	more = 0;
	has_cursor = 0;
	if (after_seq > 0) {
		(void)snprintf(cursor, sizeof(cursor), "q/%020llu", (unsigned long long)after_seq);
		has_cursor = 1;
	}

	for (;;) {
		char qkey[OL_DB_KEY_MAX + 1U];
		struct ol_change ch;
		int unreadable;
		int is_auto;
		int include;
		int trying;
		struct mj_value *item;
		struct mj_value *det_obj;

		error = ol_db_next(w->db, "q/", has_cursor != 0 ? cursor : NULL, qkey, sizeof(qkey));
		if (error == ENOENT) {
			error = 0;
			break;
		}
		if (error != 0)
			break;
		(void)snprintf(cursor, sizeof(cursor), "%s", qkey);
		has_cursor = 1;

		memset(&ch, 0, sizeof(ch));
		unreadable = 0;
		error = ol_queue_db_read_change(w->db, qkey, &ch, &unreadable);
		if (error != 0)
			break;
		if (unreadable != 0) {
			ol_change_clear(&ch);
			continue;
		}

		is_auto = (ch.error[0] != '\0' && (ol_word_find(ch.error)->flags & OL_WORD_AUTO) != 0U) ? 1 : 0;
		include = (ch.state == OL_CHANGE_BLOCKED || is_auto != 0 || ch.unsure != 0) ? 1 : 0;
		if (include == 0) {
			ol_change_clear(&ch);
			continue;
		}

		if (count >= 50U) {
			more = 1;
			ol_change_clear(&ch);
			break;
		}

		trying = (ch.state != OL_CHANGE_BLOCKED) ? 1 : 0;
		item = mj_new(MJ_OBJECT);
		if (item == NULL) {
			ol_change_clear(&ch);
			error = ENOMEM;
			break;
		}
		error = ol_json_set_integer(item, "seq", (int64_t)ch.seq);
		if (error == 0)
			error = ol_json_set_text(item, "object", ch.object != NULL ? ch.object : "");
		if (error == 0)
			error = ol_json_set_integer(item, "op", (int64_t)ch.op);
		if (error == 0)
			error = ol_json_set_text(item, "error", ch.error);
		if (error == 0)
			error = ol_json_set_integer(item, "added", ch.added);
		if (error == 0)
			error = ol_json_set_integer(item, "trying", trying);
		if (error == 0)
			error = ol_json_set_integer(item, "unsure", ch.unsure != 0 ? 1 : 0);
		if (error == 0) {
			det_obj = NULL;
			if (ch.detail != NULL && ch.detail[0] != '\0')
				(void)ol_json_parse(ch.detail, strlen(ch.detail), &det_obj);
			if (det_obj == NULL)
				det_obj = mj_new(MJ_OBJECT);
			if (det_obj == NULL || mj_attach(item, "detail", det_obj) != 0) {
				mj_free(det_obj);
				error = ENOMEM;
			}
		}
		ol_change_clear(&ch);
		if (error != 0) {
			mj_free(item);
			break;
		}
		mj_append(arr, item);
		count++;
	}

	if (error == 0)
		error = ol_json_set_integer(resp, "more", more);
	if (error != 0) {
		mj_free(resp);
		(void)ol_control_server_reply_error(d->control, req->client_id, req->request, error);
		return;
	}

	out_json = NULL;
	out_len = 0U;
	error = ol_json_write(resp, &out_json, &out_len);
	mj_free(resp);
	if (error != 0) {
		(void)ol_control_server_reply_error(d->control, req->client_id, req->request, error);
		return;
	}
	(void)ol_control_server_reply(d->control, req->client_id, OL_OP_BLOCKED, req->request, out_json, out_len);
	free(out_json);
}

/* Handles OP_RETRY for a single seq (with optional twice) or all retryable blocked items. */
static void
daemon_handle_retry_req(
	struct ol_daemon *d,
	const struct ol_control_request *req,
	struct mj_value *root)
{
	const char *acct_id;
	int64_t seq;
	int64_t twice;
	int has_seq;
	struct ol_worker *w;
	int error;

	acct_id = ol_json_text(root, "account");
	if (acct_id == NULL || acct_id[0] == '\0') {
		(void)ol_control_server_reply_error(d->control, req->client_id, req->request, EINVAL);
		return;
	}
	w = daemon_find_worker(d, acct_id);
	if (w == NULL) {
		(void)ol_control_server_reply_error(d->control, req->client_id, req->request, ENOENT);
		return;
	}
	if (w->newer != 0) {
		(void)ol_control_server_reply_error(d->control, req->client_id, req->request, ENOTSUP);
		return;
	}
	if (w->queue == NULL) {
		(void)ol_control_server_reply_error(d->control, req->client_id, req->request, EAGAIN);
		return;
	}

	seq = 0;
	has_seq = (ol_json_integer(root, "seq", &seq) == 0 && seq > 0) ? 1 : 0;
	twice = 0;
	if (has_seq != 0)
		(void)ol_json_integer(root, "twice", &twice);

	if (has_seq != 0) {
		error = ol_queue_retry(w->queue, (uint64_t)seq, twice != 0 ? 1 : 0);
	} else {
		uint64_t *seqs;
		size_t seq_count;
		size_t seq_cap;
		char cursor[OL_DB_KEY_MAX + 1U];
		int has_cursor;
		size_t i;

		seqs = NULL;
		seq_count = 0U;
		seq_cap = 0U;
		has_cursor = 0;
		error = 0;

		for (;;) {
			char qkey[OL_DB_KEY_MAX + 1U];
			struct ol_change ch;
			int unreadable;

			error = ol_db_next(w->db, "q/", has_cursor != 0 ? cursor : NULL, qkey, sizeof(qkey));
			if (error == ENOENT) {
				error = 0;
				break;
			}
			if (error != 0)
				break;
			(void)snprintf(cursor, sizeof(cursor), "%s", qkey);
			has_cursor = 1;

			memset(&ch, 0, sizeof(ch));
			unreadable = 0;
			error = ol_queue_db_read_change(w->db, qkey, &ch, &unreadable);
			if (error != 0)
				break;
			if (unreadable == 0 && ch.state == OL_CHANGE_BLOCKED &&
			    strcmp(ch.error, "returned") != 0 &&
			    strcmp(ch.error, "conflict") != 0 &&
			    strcmp(ch.error, "needs") != 0 &&
			    strcmp(ch.error, "unreadable") != 0 &&
			    strcmp(ch.error, "damaged") != 0) {
				if (seq_count == seq_cap) {
					size_t ncap;
					uint64_t *grown;

					ncap = seq_cap == 0U ? 16U : seq_cap * 2U;
					grown = realloc(seqs, ncap * sizeof(*grown));
					if (grown == NULL) {
						ol_change_clear(&ch);
						error = ENOMEM;
						break;
					}
					seqs = grown;
					seq_cap = ncap;
				}
				seqs[seq_count++] = ch.seq;
			}
			ol_change_clear(&ch);
		}

		for (i = 0U; i < seq_count && error == 0; i++)
			error = ol_queue_retry(w->queue, seqs[i], 0);
		free(seqs);
	}

	if (error == 0) {
		daemon_worker_refresh_counts(w);
		(void)pthread_mutex_lock(&w->lock);
		w->local_run_mono = ol_clock_ms();
		(void)pthread_cond_broadcast(&w->cond);
		(void)pthread_mutex_unlock(&w->lock);
		d->status_dirty = 1;
	}
	(void)ol_control_server_reply_error(d->control, req->client_id, req->request, error);
}

/* Handles OP_DISCARD for a single queued change. */
static void
daemon_handle_discard_req(
	struct ol_daemon *d,
	const struct ol_control_request *req,
	struct mj_value *root)
{
	const char *acct_id;
	int64_t seq;
	struct ol_worker *w;
	int error;

	acct_id = ol_json_text(root, "account");
	seq = 0;
	if (acct_id == NULL || acct_id[0] == '\0' || ol_json_integer(root, "seq", &seq) != 0 || seq <= 0) {
		(void)ol_control_server_reply_error(d->control, req->client_id, req->request, EINVAL);
		return;
	}
	w = daemon_find_worker(d, acct_id);
	if (w == NULL) {
		(void)ol_control_server_reply_error(d->control, req->client_id, req->request, ENOENT);
		return;
	}
	if (w->newer != 0) {
		(void)ol_control_server_reply_error(d->control, req->client_id, req->request, ENOTSUP);
		return;
	}
	if (w->queue == NULL) {
		(void)ol_control_server_reply_error(d->control, req->client_id, req->request, EAGAIN);
		return;
	}

	error = ol_queue_discard(w->queue, (uint64_t)seq);
	if (error == 0) {
		daemon_worker_refresh_counts(w);
		d->status_dirty = 1;
		ol_control_server_notify_store(d->control, w->account.id, ol_db_serial(w->db));
	}
	(void)ol_control_server_reply_error(d->control, req->client_id, req->request, error);
}

/* Dispatches one incoming control request or defers it while its worker restarts. */
static void
daemon_handle_control_request(
	struct ol_daemon *d,
	struct ol_control_request *req,
	int defer_if_restarting)
{
	struct mj_value *root;
	const char *acct_id;
	struct ol_worker *w;
	int error;
	size_t i;

	root = NULL;
	error = ol_json_parse(req->json != NULL ? req->json : "{}",
			      req->json != NULL ? req->length : 2U,
			      &root);
	if (error != 0 || root->type != MJ_OBJECT) {
		mj_free(root);
		(void)ol_control_server_reply_error(d->control, req->client_id, req->request, EINVAL);
		free(req->json);
		req->json = NULL;
		return;
	}

	acct_id = ol_json_text(root, "account");
	w = acct_id != NULL ? daemon_find_worker(d, acct_id) : NULL;

	/* Defers requests targeting a restarting extra worker until its begin completes. */
	if (defer_if_restarting != 0 && w != NULL && w->restarting != 0 &&
	    d->deferred_count < DAEMON_DEFERRED_MAX) {
		mj_free(root);
		d->deferred[d->deferred_count].req = *req;
		(void)snprintf(d->deferred[d->deferred_count].target_id, 33U, "%s", acct_id);
		d->deferred_count++;
		return;
	}

	switch (req->op) {
	case OL_OP_STATUS:
		if (d->status_dirty != 0)
			daemon_refresh_status_cache(d);
		if (d->cached_status_json != NULL) {
			(void)ol_control_server_reply(d->control,
						      req->client_id,
						      OL_OP_STATUS,
						      req->request,
						      d->cached_status_json,
						      d->cached_status_len);
		} else {
			(void)ol_control_server_reply_error(d->control, req->client_id, req->request, EIO);
		}
		break;
	case OL_OP_SYNC:
		if (acct_id == NULL || acct_id[0] == '\0') {
			int any_unpaused;

			daemon_reload_extra(d);
			daemon_reconcile(d);
			any_unpaused = 0;
			for (i = 0U; i < d->worker_count; i++) {
				struct ol_worker *wk;

				wk = d->workers[i];
				if (wk->paused == 0)
					any_unpaused = 1;
				if (wk->missing != 0 || wk->paused != 0 || wk->broken != 0)
					continue;
				if (wk->session != NULL)
					ol_session_network_changed(wk->session);
				if (wk->queue != NULL)
					ol_queue_wake(wk->queue);
				(void)pthread_mutex_lock(&wk->lock);
				wk->need_sync = 1;
				(void)pthread_cond_broadcast(&wk->cond);
				(void)pthread_mutex_unlock(&wk->lock);
			}
			error = (d->worker_count > 0U && any_unpaused == 0) ? EPERM : 0;
			(void)ol_control_server_reply_error(d->control, req->client_id, req->request, error);
		} else if (w == NULL) {
			(void)ol_control_server_reply_error(d->control, req->client_id, req->request, ENOENT);
		} else if (w->paused != 0) {
			(void)ol_control_server_reply_error(d->control, req->client_id, req->request, EPERM);
		} else {
			if (w->session != NULL)
				ol_session_network_changed(w->session);
			if (w->queue != NULL)
				ol_queue_wake(w->queue);
			(void)pthread_mutex_lock(&w->lock);
			w->need_sync = 1;
			(void)pthread_cond_broadcast(&w->cond);
			(void)pthread_mutex_unlock(&w->lock);
			(void)ol_control_server_reply_error(d->control, req->client_id, req->request, 0);
		}
		break;
	case OL_OP_PAUSE:
		if (acct_id == NULL || acct_id[0] == '\0') {
			d->pause_all = 1;
			d->resumed_count = 0U;
		} else {
			daemon_list_add_id(&d->paused_ids, &d->paused_count, acct_id);
			daemon_list_remove_id(d->resumed_ids, &d->resumed_count, acct_id);
		}
		error = daemon_save_control_json(d);
		if (error == 0)
			daemon_apply_pause_state(d);
		(void)ol_control_server_reply_error(d->control, req->client_id, req->request, error);
		break;
	case OL_OP_RESUME:
		if (acct_id == NULL || acct_id[0] == '\0') {
			d->pause_all = 0;
			d->paused_count = 0U;
			d->resumed_count = 0U;
		} else {
			daemon_list_remove_id(d->paused_ids, &d->paused_count, acct_id);
			if (d->pause_all != 0)
				daemon_list_add_id(&d->resumed_ids, &d->resumed_count, acct_id);
		}
		error = daemon_save_control_json(d);
		if (error == 0)
			daemon_apply_pause_state(d);
		(void)ol_control_server_reply_error(d->control, req->client_id, req->request, error);
		break;
	case OL_OP_FRONT:
		{
			const char *stream;
			int64_t until_ms;

			stream = ol_json_text(root, "stream");
			until_ms = ol_clock_ms() + daemon_scale_ms(OL_CONTROL_FRONT_MS, 50LL);
			(void)pthread_mutex_lock(&d->state_lock);
			ol_control_server_set_front(d->control, req->client_id, until_ms, stream);
			(void)pthread_mutex_unlock(&d->state_lock);
			for (i = 0U; i < d->worker_count; i++) {
				struct ol_worker *wk;

				wk = d->workers[i];
				(void)pthread_mutex_lock(&wk->lock);
				if (wk->next_round_mono > ol_clock_ms() + daemon_worker_interval_ms(d, wk))
					wk->next_round_mono = ol_clock_ms() + daemon_worker_interval_ms(d, wk);
				(void)pthread_cond_broadcast(&wk->cond);
				(void)pthread_mutex_unlock(&wk->lock);
			}
			(void)ol_control_server_reply_error(d->control, req->client_id, req->request, 0);
		}
		break;
	case OL_OP_TAKE:
		if (w == NULL) {
			(void)ol_control_server_reply_error(d->control, req->client_id, req->request, ENOENT);
		} else {
			(void)pthread_mutex_lock(&w->lock);
			w->need_take = 1;
			(void)pthread_cond_broadcast(&w->cond);
			(void)pthread_mutex_unlock(&w->lock);
			(void)ol_control_server_reply_error(d->control, req->client_id, req->request, 0);
		}
		break;
	case OL_OP_RETRY:
		daemon_handle_retry_req(d, req, root);
		break;
	case OL_OP_DISCARD:
		daemon_handle_discard_req(d, req, root);
		break;
	case OL_OP_BLOCKED:
		daemon_handle_blocked_req(d, req, root);
		break;
	case OL_OP_UNSENT:
	case OL_OP_HOLD:
	case OL_OP_KEEP:
	case OL_OP_FORGET:
	case OL_OP_UNFORGET:
	case OL_OP_RELEASE:
		if (acct_id == NULL || acct_id[0] == '\0') {
			(void)ol_control_server_reply_error(d->control, req->client_id, req->request, EINVAL);
			break;
		}
		if (w == NULL) {
			(void)ol_control_server_reply_error(d->control, req->client_id, req->request, ENOENT);
			break;
		}
		if (w->purge_failed_restore != 0) {
			(void)ol_control_server_reply_error(d->control, req->client_id, req->request, EIO);
			break;
		}
		if (req->op == OL_OP_HOLD) {
			int64_t use_v;
			int use_err;
			uint64_t owner_id;
			int cur_held;
			int cur_pending;
			int cur_releasing;

			use_v = 0;
			use_err = ol_json_integer(root, "use", &use_v);
			if (use_err != 0 && use_err != ENOENT) {
				(void)ol_control_server_reply_error(d->control, req->client_id, req->request, EINVAL);
				break;
			}
			if (use_err == 0 && use_v != 0 && use_v != 1) {
				(void)ol_control_server_reply_error(d->control, req->client_id, req->request, EINVAL);
				break;
			}
			if (w->newer != 0) {
				(void)ol_control_server_reply_error(d->control, req->client_id, req->request, ENOTSUP);
				break;
			}
			if (w->broken != 0) {
				(void)ol_control_server_reply_error(d->control, req->client_id, req->request, EIO);
				break;
			}
			(void)pthread_mutex_lock(&w->lock);
			cur_held = w->held;
			cur_pending = w->hold_pending;
			cur_releasing = w->hold_releasing;
			owner_id = cur_pending != 0 ? w->hold_pending_client_id : w->hold_client_id;
			if (cur_releasing != 0) {
				(void)pthread_mutex_unlock(&w->lock);
				(void)ol_control_server_reply_error(d->control, req->client_id, req->request, EBUSY);
				break;
			}
			if (owner_id != 0 && owner_id != req->client_id &&
			    ol_control_server_has_client(d->control, owner_id) != 0) {
				(void)pthread_mutex_unlock(&w->lock);
				(void)ol_control_server_reply_error(d->control, req->client_id, req->request, EBUSY);
				break;
			}
			if (cur_pending != 0 && owner_id == req->client_id) {
				(void)pthread_mutex_unlock(&w->lock);
				(void)ol_control_server_reply_error(d->control, req->client_id, req->request, EBUSY);
				break;
			}
			if (cur_held != 0 && (owner_id == req->client_id || owner_id == 0)) {
				w->hold_client_id = req->client_id;
				w->hold_use = (int)use_v;
				(void)pthread_mutex_unlock(&w->lock);
				(void)ol_control_server_reply_error(d->control, req->client_id, req->request, 0);
				break;
			}
			w->hold_pending = 1;
			w->hold_pending_client_id = req->client_id;
			w->hold_pending_req = req->request;
			w->hold_pending_use = (int)use_v;
			w->hold_deadline_mono = ol_clock_ms() + daemon_scale_ms(DAEMON_HOLD_WAIT_MS, 100LL);
			w->hold_cancel_sent = 0;
			(void)pthread_cond_broadcast(&w->cond);
			(void)pthread_mutex_unlock(&w->lock);
			break;
		}
		if (req->op != OL_OP_UNFORGET && req->op != OL_OP_RELEASE) {
			if (w->newer != 0) {
				(void)ol_control_server_reply_error(d->control, req->client_id, req->request, ENOTSUP);
				break;
			}
			if (w->broken != 0) {
				(void)ol_control_server_reply_error(d->control, req->client_id, req->request, EIO);
				break;
			}
		}
		if (req->op == OL_OP_KEEP || req->op == OL_OP_FORGET) {
			if (w->held == 0 || w->hold_client_id != req->client_id) {
				(void)ol_control_server_reply_error(d->control, req->client_id, req->request, EPERM);
				break;
			}
			if (req->op == OL_OP_KEEP && d->kind->keep == NULL) {
				(void)ol_control_server_reply_error(d->control, req->client_id, req->request, ENOTSUP);
				break;
			}
			if (req->op == OL_OP_FORGET) {
				int64_t thr_v;

				thr_v = -1;
				if (ol_json_integer(root, "through", &thr_v) != 0 || thr_v < 0 ||
				    ol_json_text(root, "stay") == NULL) {
					(void)ol_control_server_reply_error(d->control, req->client_id, req->request, EINVAL);
					break;
				}
			}
		} else if (req->op == OL_OP_UNFORGET || req->op == OL_OP_RELEASE) {
			if (w->held != 0 && w->hold_client_id != 0 && w->hold_client_id != req->client_id) {
				(void)ol_control_server_reply_error(d->control, req->client_id, req->request, EPERM);
				break;
			}
			if (req->op == OL_OP_RELEASE && w->held == 0 && w->hold_pending == 0) {
				(void)ol_control_server_reply_error(d->control, req->client_id, req->request, 0);
				break;
			}
			if (req->op == OL_OP_RELEASE && w->keeping != 0) {
				(void)pthread_mutex_lock(&w->lock);
				if (w->cancel != NULL)
					ol_cancel_set(w->cancel);
				(void)pthread_mutex_unlock(&w->lock);
			}
		}
		{
			struct daemon_worker_cmd *cmd;

			cmd = calloc(1U, sizeof(*cmd));
			if (cmd == NULL) {
				(void)ol_control_server_reply_error(d->control, req->client_id, req->request, ENOMEM);
				break;
			}
			cmd->client_id = req->client_id;
			cmd->op = req->op;
			cmd->request = req->request;
			cmd->json = strdup(req->json != NULL ? req->json : "{}");
			cmd->length = cmd->json != NULL ? strlen(cmd->json) : 0U;
			(void)pthread_mutex_lock(&w->lock);
			if (req->op == OL_OP_KEEP)
				w->keeping = 1;
			daemon_worker_add_command(w, cmd, 0);
			(void)pthread_mutex_unlock(&w->lock);
		}
		break;
	default:
		if (req->op >= OL_OP_KIND_BASE) {
			struct ol_worker *target;

			target = w;
			if (target == NULL && (acct_id == NULL || acct_id[0] == '\0') && d->worker_count == 1U)
				target = d->workers[0];
			if (acct_id != NULL && acct_id[0] != '\0' && target == NULL) {
				(void)ol_control_server_reply_error(d->control, req->client_id, req->request, ENOENT);
				break;
			}
			if (d->kind->urgent != NULL) {
				struct mj_value *ans;
				int rc;

				ans = NULL;
				rc = d->kind->urgent(target, req->op, root, &ans);
				if (rc != ENOTSUP) {
					if (rc == 0 && ans != NULL) {
						char *ans_json;
						size_t ans_len;

						ans_json = NULL;
						ans_len = 0U;
						if (ol_json_write(ans, &ans_json, &ans_len) == 0) {
							(void)ol_control_server_reply(d->control,
										      req->client_id,
										      req->op,
										      req->request,
										      ans_json,
										      ans_len);
							free(ans_json);
						} else {
							(void)ol_control_server_reply_error(d->control, req->client_id, req->request, ENOMEM);
						}
					} else {
						(void)ol_control_server_reply_error(d->control, req->client_id, req->request, rc);
					}
					mj_free(ans);
					break;
				}
				mj_free(ans);
			}
			/* Naming no account, of several: any running one does it, and the kind looks at all. */
			if (d->kind->command != NULL && target == NULL && (acct_id == NULL || acct_id[0] == '\0'))
				target = daemon_first_running(d);
			if (d->kind->command != NULL && target != NULL) {
				struct daemon_worker_cmd *cmd;

				cmd = calloc(1U, sizeof(*cmd));
				if (cmd == NULL) {
					(void)ol_control_server_reply_error(d->control, req->client_id, req->request, ENOMEM);
					break;
				}
				cmd->client_id = req->client_id;
				cmd->op = req->op;
				cmd->request = req->request;
				cmd->json = strdup(req->json != NULL ? req->json : "{}");
				cmd->length = cmd->json != NULL ? strlen(cmd->json) : 0U;
				(void)pthread_mutex_lock(&target->lock);
				daemon_worker_add_command(target, cmd, 1);
				(void)pthread_mutex_unlock(&target->lock);
			} else {
				(void)ol_control_server_reply_error(d->control, req->client_id, req->request, ENOTSUP);
			}
		} else {
			(void)ol_control_server_reply_error(d->control, req->client_id, req->request, ENOTSUP);
		}
		break;
	}

	mj_free(root);
	free(req->json);
	req->json = NULL;
}

/* Replays deferred control requests whose worker has finished restarting. */
static void
daemon_drain_deferred(
	struct ol_daemon *d)
{
	size_t i;

	i = 0U;
	while (i < d->deferred_count) {
		struct ol_worker *w;

		w = daemon_find_worker(d, d->deferred[i].target_id);
		if (w != NULL && w->restarting != 0) {
			i++;
			continue;
		}
		{
			struct ol_control_request r;

			r = d->deferred[i].req;
			if (i + 1U < d->deferred_count) {
				memmove(&d->deferred[i],
					&d->deferred[i + 1U],
					(d->deferred_count - i - 1U) * sizeof(d->deferred[0]));
			}
			d->deferred_count--;
			daemon_handle_control_request(d, &r, 0);
		}
	}
}

/* Executes all pending main-thread jobs queued by worker threads. */
static void
daemon_drain_jobs(
	struct ol_daemon *d)
{
	struct daemon_main_job *list;
	struct daemon_main_job *cur;

	(void)pthread_mutex_lock(&d->state_lock);

	list = d->job_head;
	d->job_head = NULL;
	d->job_tail = NULL;

	(void)pthread_mutex_unlock(&d->state_lock);

	while (list != NULL) {
		cur = list;
		list = cur->next;

		switch (cur->kind) {
		case DAEMON_JOB_NOTIFY:
			if (d->system != NULL)
				(void)kl_system_notify(d->system, &cur->notif, NULL);
			free(cur->app_str);
			free(cur->title_str);
			free(cur->body_str);
			break;
		case DAEMON_JOB_RUN:
			if (cur->run != NULL)
				cur->run(d->system, cur->context);
			break;
		case DAEMON_JOB_CMD_REPLY:
			if (cur->error_code == 0 && cur->reply_json != NULL) {
				(void)ol_control_server_reply(d->control,
							      cur->client_id,
							      cur->op,
							      cur->request,
							      cur->reply_json,
							      cur->reply_len);
			} else {
				(void)ol_control_server_reply_error(d->control,
								    cur->client_id,
								    cur->request,
								    cur->error_code);
			}
			free(cur->reply_json);
			break;
		case DAEMON_JOB_STATUS:
			d->status_dirty = 1;
			break;
		case DAEMON_JOB_STORE:
			if (cur->worker != NULL)
				ol_control_server_notify_store(d->control, cur->worker->account.id, cur->serial);
			break;
		case DAEMON_JOB_WORKER_BEGUN:
			if (cur->worker != NULL) {
				cur->worker->restarting = 0;
				if (cur->worker->has_forget != 0)
					daemon_reconcile(d);
			}
			d->status_dirty = 1;
			break;
		case DAEMON_JOB_WORKER_EXITED:
			d->status_dirty = 1;
			break;
		case DAEMON_JOB_LEAVE_CHECK:
			daemon_evaluate_leaves(d);
			break;
		default:
			break;
		}
		free(cur);
	}
}

/* Processes network, power and notification events from kl_system. */
static void
daemon_handle_system_events(
	struct ol_daemon *d)
{
	unsigned changed;
	struct kl_network_state net;
	struct kl_power_state pwr;
	struct kl_notify_event ev;
	int old_conn;
	size_t i;

	changed = 0U;
	if (kl_system_dispatch(d->system, &changed) != 0) {
		d->stopping = 1;
		d->exit_code = 76;
		return;
	}

	if ((changed & KL_SYSTEM_CHANGED_NETWORK) != 0U || d->last_heartbeat_mono == 0) {
		memset(&net, 0, sizeof(net));
		kl_system_network_get_state(d->system, &net);
		old_conn = d->net_connected;
		d->net_connected = net.connected != 0U ? 1 : 0;
		if (old_conn == 0 && d->net_connected != 0)
			daemon_trigger_network_recovery(d);
	}

	if ((changed & KL_SYSTEM_CHANGED_POWER) != 0U || d->last_heartbeat_mono == 0) {
		memset(&pwr, 0, sizeof(pwr));
		kl_system_power_get_state(d->system, &pwr);
		d->power_source = pwr.source;
		d->battery_percent = pwr.percent;
		for (i = 0U; i < d->worker_count; i++) {
			struct ol_worker *w;

			w = d->workers[i];
			(void)pthread_mutex_lock(&w->lock);
			if (w->next_round_mono > ol_clock_ms() + daemon_worker_interval_ms(d, w))
				w->next_round_mono = ol_clock_ms() + daemon_worker_interval_ms(d, w);
			(void)pthread_cond_broadcast(&w->cond);
			(void)pthread_mutex_unlock(&w->lock);
		}
	}

	if ((changed & KL_SYSTEM_CHANGED_NOTIFY) != 0U) {
		while (kl_system_take_notify_event(d->system, &ev) != 0) {
			if (d->kind->notified != NULL)
				d->kind->notified(d, &ev);
			else if (ev.kind == KL_NOTIFY_ACTIVATED && d->kind->program != NULL)
				daemon_spawn_program(d->kind->program);
		}
	}
}

/* Resets all streams found under m/ and i/ on a damaged database. */
static void
daemon_worker_reset_streams(
	struct ol_db *db)
{
	char (*streams)[OL_DB_KEY_MAX + 1U];
	size_t stream_count;
	size_t stream_cap;
	char cursor[OL_DB_KEY_MAX + 1U];
	int has_cursor;
	size_t i;

	streams = NULL;
	stream_count = 0U;
	stream_cap = 0U;

	/* Collects streams from m/<stream>. */
	has_cursor = 0;
	for (;;) {
		char key[OL_DB_KEY_MAX + 1U];
		char dec[OL_DB_KEY_MAX + 1U];
		const char *p;
		size_t out;
		int exists;

		if (ol_db_next(db, "m/", has_cursor != 0 ? cursor : NULL, key, sizeof(key)) != 0)
			break;
		(void)snprintf(cursor, sizeof(cursor), "%s", key);
		has_cursor = 1;

		out = 0U;
		for (p = key + 2U; *p != '\0' && out < OL_DB_KEY_MAX; p++) {
			if (p[0] == '%' && p[1] != '\0' && p[2] != '\0') {
				unsigned int v;

				if (sscanf(p + 1, "%2x", &v) == 1) {
					dec[out++] = (char)(unsigned char)v;
					p += 2;
					continue;
				}
			}
			dec[out++] = *p;
		}
		dec[out] = '\0';
		if (dec[0] == '\0')
			continue;

		exists = 0;
		for (i = 0U; i < stream_count; i++) {
			if (strcmp(streams[i], dec) == 0) {
				exists = 1;
				break;
			}
		}
		if (exists == 0) {
			if (stream_count == stream_cap) {
				size_t ncap;
				char (*grown)[OL_DB_KEY_MAX + 1U];

				ncap = stream_cap == 0U ? 8U : stream_cap * 2U;
				grown = realloc(streams, ncap * sizeof(*grown));
				if (grown == NULL)
					break;
				streams = grown;
				stream_cap = ncap;
			}
			(void)snprintf(streams[stream_count++], OL_DB_KEY_MAX + 1U, "%s", dec);
		}
	}

	/* Collects streams from i/<stream>/<id> even when m/<stream> is absent. */
	has_cursor = 0;
	for (;;) {
		char key[OL_DB_KEY_MAX + 1U];
		char dec[OL_DB_KEY_MAX + 1U];
		const char *p;
		const char *slash;
		size_t out;
		int exists;

		if (ol_db_next(db, "i/", has_cursor != 0 ? cursor : NULL, key, sizeof(key)) != 0)
			break;
		(void)snprintf(cursor, sizeof(cursor), "%s", key);
		has_cursor = 1;

		slash = strchr(key + 2U, '/');
		if (slash == NULL)
			continue;
		out = 0U;
		for (p = key + 2U; p < slash && out < OL_DB_KEY_MAX; p++) {
			if (p[0] == '%' && p + 2 < slash) {
				unsigned int v;

				if (sscanf(p + 1, "%2x", &v) == 1) {
					dec[out++] = (char)(unsigned char)v;
					p += 2;
					continue;
				}
			}
			dec[out++] = *p;
		}
		dec[out] = '\0';
		if (dec[0] == '\0')
			continue;

		exists = 0;
		for (i = 0U; i < stream_count; i++) {
			if (strcmp(streams[i], dec) == 0) {
				exists = 1;
				break;
			}
		}
		if (exists == 0) {
			if (stream_count == stream_cap) {
				size_t ncap;
				char (*grown)[OL_DB_KEY_MAX + 1U];

				ncap = stream_cap == 0U ? 8U : stream_cap * 2U;
				grown = realloc(streams, ncap * sizeof(*grown));
				if (grown == NULL)
					break;
				streams = grown;
				stream_cap = ncap;
			}
			(void)snprintf(streams[stream_count++], OL_DB_KEY_MAX + 1U, "%s", dec);
		}
	}

	for (i = 0U; i < stream_count; i++)
		(void)ol_sync_reset(db, streams[i]);
	free(streams);
}

/* Refreshes pending/blocked counts, apart error words, and store-changed notifications. */
static void
daemon_worker_refresh_counts(
	struct ol_worker *w)
{
	size_t waiting;
	size_t blocked;
	uint64_t serial;
	char apart_word[33];
	char cursor[OL_DB_KEY_MAX + 1U];
	int has_cursor;

	if (w->queue == NULL || w->db == NULL)
		return;
	waiting = 0U;
	blocked = 0U;
	ol_queue_counts(w->queue, &waiting, &blocked);

	/* Prunes stale apart_waits entries for ops with no queued changes remaining. */
	apart_word[0] = '\0';
	ol_queue_lock(w->queue);
	if (w->queue->apart_count > 0U) {
		size_t i;

		i = 0U;
		while (i < w->queue->apart_count) {
			unsigned op_check;
			int has_op;

			op_check = w->queue->apart_waits[i].op;
			has_op = 0;
			has_cursor = 0;
			for (;;) {
				char qkey[OL_DB_KEY_MAX + 1U];
				struct ol_change ch;
				int unreadable;

				if (ol_db_next(w->db, "q/", has_cursor != 0 ? cursor : NULL, qkey, sizeof(qkey)) != 0)
					break;
				(void)snprintf(cursor, sizeof(cursor), "%s", qkey);
				has_cursor = 1;
				memset(&ch, 0, sizeof(ch));
				unreadable = 0;
				if (ol_queue_db_read_change(w->db, qkey, &ch, &unreadable) == 0 &&
				    unreadable == 0 && ch.op == op_check) {
					has_op = 1;
				}
				ol_change_clear(&ch);
				if (has_op != 0)
					break;
			}
			if (has_op == 0) {
				w->queue->apart_waits[i] = w->queue->apart_waits[w->queue->apart_count - 1U];
				w->queue->apart_count--;
			} else {
				if (apart_word[0] == '\0')
					(void)snprintf(apart_word, sizeof(apart_word), "%s", w->queue->apart_waits[i].word);
				i++;
			}
		}
	}
	ol_queue_unlock(w->queue);

	if (apart_word[0] == '\0' && w->round_apart_word[0] != '\0')
		(void)snprintf(apart_word, sizeof(apart_word), "%s", w->round_apart_word);

	serial = ol_db_serial(w->db);
	if (serial > w->last_notified_serial) {
		w->last_notified_serial = serial;
		daemon_post_simple_job(w->daemon, w, DAEMON_JOB_STORE, serial);
	}

	(void)pthread_mutex_lock(&w->daemon->state_lock);

	w->pending = (uint32_t)(waiting + blocked);
	w->blocked = (uint32_t)blocked;
	if (w->broken == 0 && w->missing == 0 && w->paused == 0 &&
	    w->held == 0 && w->keeping == 0 && w->has_forget == 0) {
		if (apart_word[0] != '\0')
			(void)snprintf(w->error, sizeof(w->error), "%s", apart_word);
		else if (w->damaged_open != 0)
			(void)snprintf(w->error, sizeof(w->error), "damaged");
		else if (strcmp(w->phase, "idle") == 0)
			w->error[0] = '\0';
	}

	(void)pthread_mutex_unlock(&w->daemon->state_lock);
	daemon_post_simple_job(w->daemon, w, DAEMON_JOB_STATUS, 0U);
}

/* Maps round outcome to worker phase, error and WAIT backoff without disturbing apart outcomes. */
static void
daemon_worker_map_outcome(
	struct ol_worker *w,
	const struct ol_outcome *outcome,
	int64_t now_ms)
{
	const char *word;
	const struct ol_word *wentry;

	if (outcome->apart != 0) {
		word = NULL;
		if (outcome->word[0] != '\0') {
			wentry = ol_word_find(outcome->word);
			if (strcmp(wentry->word, outcome->word) == 0)
				word = wentry->word;
		}
		if (word == NULL) {
			if (outcome->kind == OL_SIGN_IN)
				word = "sign_in";
			else if (outcome->kind == OL_OFFLINE)
				word = "offline";
			else if (outcome->kind == OL_DENIED)
				word = "denied";
			else
				word = "service";
		}
		(void)snprintf(w->round_apart_word, sizeof(w->round_apart_word), "%s", word);
		(void)pthread_mutex_lock(&w->daemon->state_lock);
		(void)snprintf(w->phase, sizeof(w->phase), "%s", w->paused != 0 ? "paused" : "idle");
		(void)snprintf(w->error, sizeof(w->error), "%s", word);
		(void)pthread_mutex_unlock(&w->daemon->state_lock);
		return;
	}

	w->round_apart_word[0] = '\0';

	(void)pthread_mutex_lock(&w->daemon->state_lock);

	switch (outcome->kind) {
	case OL_DONE:
		w->last_sync_s = (int64_t)time(NULL);
		w->damaged_open = 0;
		(void)snprintf(w->phase, sizeof(w->phase), "%s", w->paused != 0 ? "paused" : "idle");
		w->error[0] = '\0';
		if (w->good_since_mono == 0)
			w->good_since_mono = now_ms;
		else if (now_ms - w->good_since_mono >= daemon_scale_ms(DAEMON_WAIT_RESET_GOOD_MS, 100LL))
			w->wait_backoff_ms = 0;
		break;
	case OL_SIGN_IN:
		(void)snprintf(w->phase, sizeof(w->phase), "sign_in");
		(void)snprintf(w->error, sizeof(w->error), "sign_in");
		w->good_since_mono = 0;
		break;
	case OL_DENIED:
		(void)snprintf(w->phase, sizeof(w->phase), "denied");
		(void)snprintf(w->error, sizeof(w->error), "denied");
		w->good_since_mono = 0;
		break;
	case OL_FULL:
		(void)snprintf(w->phase, sizeof(w->phase), "full");
		(void)snprintf(w->error, sizeof(w->error), "full");
		w->good_since_mono = 0;
		break;
	case OL_OFFLINE:
		(void)snprintf(w->phase, sizeof(w->phase), "offline");
		(void)snprintf(w->error, sizeof(w->error), "offline");
		w->good_since_mono = 0;
		break;
	case OL_WAIT:
		(void)snprintf(w->phase, sizeof(w->phase), "waiting");
		(void)snprintf(w->error, sizeof(w->error), "service");
		w->good_since_mono = 0;
		if (w->wait_backoff_ms <= 0)
			w->wait_backoff_ms = daemon_worker_interval_ms(w->daemon, w) * 2LL;
		else
			w->wait_backoff_ms *= 2LL;
		if (w->wait_backoff_ms > DAEMON_WAIT_CAP_MS)
			w->wait_backoff_ms = DAEMON_WAIT_CAP_MS;
		break;
	case OL_SERVER:
	case OL_BROKEN:
		(void)snprintf(w->phase, sizeof(w->phase), "waiting");
		(void)snprintf(w->error, sizeof(w->error), "service");
		w->good_since_mono = 0;
		break;
	default:
		(void)snprintf(w->phase, sizeof(w->phase), "%s", w->paused != 0 ? "paused" : "idle");
		if (w->damaged_open != 0)
			(void)snprintf(w->error, sizeof(w->error), "damaged");
		break;
	}

	(void)pthread_mutex_unlock(&w->daemon->state_lock);
}

/* Appends a command to the list of the thread that is to do it and wakes it; w->lock is held. */
static void
daemon_worker_add_command(
	struct ol_worker *w,
	struct daemon_worker_cmd *cmd,
	int kinds)
{
	/* A kind's command does not wait for the account's thread while there is one for them. */
	if (kinds != 0 && w->hand_running != 0) {
		if (w->hand_tail != NULL)
			w->hand_tail->next = cmd;
		else
			w->hand_head = cmd;
		w->hand_tail = cmd;
		(void)pthread_cond_broadcast(&w->hand_cond);
		return;
	}

	/* The command waits its turn behind the ones already there. */
	if (w->cmd_tail != NULL)
		w->cmd_tail->next = cmd;
	else
		w->cmd_head = cmd;
	w->cmd_tail = cmd;

	/* The thread may be waiting for work. */
	(void)pthread_cond_broadcast(&w->cond);
}

/* Executes queued commands on the worker's own thread. */
static void
daemon_worker_handle_commands(
	struct ol_worker *w)
{
	for (;;) {
		struct daemon_worker_cmd *cmd;

		(void)pthread_mutex_lock(&w->lock);
		cmd = w->cmd_head;
		if (cmd != NULL) {
			w->cmd_head = cmd->next;
			if (w->cmd_head == NULL)
				w->cmd_tail = NULL;
		}
		(void)pthread_mutex_unlock(&w->lock);
		if (cmd == NULL)
			return;

		daemon_worker_do_command(w, cmd);
	}
}

/* Executes one command taken from a list, posts its answer and frees it. */
static void
daemon_worker_do_command(
	struct ol_worker *w,
	struct daemon_worker_cmd *cmd)
{
	struct mj_value *json;
	struct mj_value *answer;
	struct daemon_main_job *job;
	int rc;

	json = NULL;
	answer = NULL;
	if (ol_json_parse(cmd->json != NULL ? cmd->json : "{}",
			  cmd->json != NULL ? cmd->length : 2U,
			  &json) != 0) {
		rc = EINVAL;
	} else if (cmd->op == OL_OP_UNSENT) {
		rc = daemon_worker_exec_unsent(w, &answer);
	} else if (cmd->op == OL_OP_KEEP) {
		rc = daemon_worker_exec_keep(w, &answer);
		(void)pthread_mutex_lock(&w->lock);
		w->keeping = 0;
		(void)pthread_mutex_unlock(&w->lock);
	} else if (cmd->op == OL_OP_FORGET) {
		rc = daemon_worker_exec_forget(w, cmd->client_id, json);
	} else if (cmd->op == OL_OP_UNFORGET) {
		rc = daemon_worker_exec_unforget(w);
	} else if (cmd->op == OL_OP_RELEASE || cmd->op == DAEMON_CMD_INTERNAL_RELEASE) {
		rc = daemon_worker_exec_release(w);
	} else if (w->daemon->kind->command != NULL) {
		rc = w->daemon->kind->command(w, cmd->op, json, &answer);
	} else {
		rc = ENOTSUP;
	}
	mj_free(json);

	if (cmd->client_id != 0U) {
		job = calloc(1U, sizeof(*job));
		if (job != NULL) {
			job->kind = DAEMON_JOB_CMD_REPLY;
			job->worker = w;
			job->client_id = cmd->client_id;
			job->op = cmd->op;
			job->request = cmd->request;
			if (rc == 0 && answer != NULL) {
				if (ol_json_write(answer, &job->reply_json, &job->reply_len) != 0)
					job->error_code = ENOMEM;
			} else {
				job->error_code = rc;
			}
			daemon_post_job(w->daemon, job);
		}
	}
	if (cmd->op == OL_OP_FORGET && rc == 0)
		daemon_post_simple_job(w->daemon, w, DAEMON_JOB_LEAVE_CHECK, 0U);
	mj_free(answer);
	free(cmd->json);
	free(cmd);
}

/*
 * Starts the thread that does the kind's commands, so that one is answered
 * while the account's thread waits for the service.  Without it the account's
 * thread does them.
 */
static void
daemon_worker_start_hand(
	struct ol_worker *w)
{
	struct daemon_worker_cmd *rest;
	struct daemon_worker_cmd *cmd;
	int kinds;
	int error;

	/* A kind with no command has nothing for the thread to do. */
	if (w->daemon->kind->command == NULL)
		return;

	/* The thread takes commands once it is made; it waits for the lock until the list is set. */
	(void)pthread_mutex_lock(&w->lock);

	w->hand_stop = 0;
	error = pthread_create(&w->hand, NULL, daemon_worker_hand, w);
	if (error == 0) {
		w->hand_running = 1;

		/* What came before the thread did is listed again, the kind's commands to it, in their order. */
		rest = w->cmd_head;
		w->cmd_head = NULL;
		w->cmd_tail = NULL;
		while (rest != NULL) {
			cmd = rest;
			rest = cmd->next;
			cmd->next = NULL;
			kinds = 0;
			if (cmd->op >= OL_OP_KIND_BASE && cmd->op != DAEMON_CMD_INTERNAL_RELEASE)
				kinds = 1;
			daemon_worker_add_command(w, cmd, kinds);
		}
	}

	(void)pthread_mutex_unlock(&w->lock);
}

/* Ends the thread for the kind's commands once the one under way is done. */
static void
daemon_worker_stop_hand(
	struct ol_worker *w)
{
	int running;

	/* From here a command goes to the account's list, and what that thread has not begun stays. */
	(void)pthread_mutex_lock(&w->lock);

	running = w->hand_running;
	w->hand_running = 0;
	w->hand_stop = 1;
	(void)pthread_cond_broadcast(&w->hand_cond);

	(void)pthread_mutex_unlock(&w->lock);

	/* The command under way ends before the kind does. */
	if (running != 0)
		(void)pthread_join(w->hand, NULL);
}

/* Does the kind's commands one at a time, in the order they came. */
static void *
daemon_worker_hand(
	void *arg)
{
	struct ol_worker *w;
	struct daemon_worker_cmd *cmd;

	/* Takes one command at a time until the stop. */
	w = (struct ol_worker *)arg;
	for (;;) {
		(void)pthread_mutex_lock(&w->lock);

		/* Waits for a command or the stop. */
		while (w->hand_stop == 0 && w->hand_head == NULL)
			(void)pthread_cond_wait(&w->hand_cond, &w->lock);

		/* The stop goes before the list: what is not begun is left. */
		if (w->hand_stop != 0) {
			(void)pthread_mutex_unlock(&w->lock);
			break;
		}
		cmd = w->hand_head;
		w->hand_head = cmd->next;
		if (w->hand_head == NULL)
			w->hand_tail = NULL;

		(void)pthread_mutex_unlock(&w->lock);

		daemon_worker_do_command(w, cmd);
	}

	/* Succeeded: the account's thread joins this one. */
	return NULL;
}

/* Frees the commands of a list that are not going to be done; the list's lock is held. */
static void
daemon_drop_commands(
	struct daemon_worker_cmd **head,
	struct daemon_worker_cmd **tail)
{
	struct daemon_worker_cmd *cmd;

	/* One at a time from the head. */
	while (*head != NULL) {
		cmd = *head;
		*head = cmd->next;
		free(cmd->json);
		free(cmd);
	}
	*tail = NULL;
}

/* Opens DB, queue, HTTP and session handles and calls kind->begin. */
static int
daemon_worker_open_handles(
	struct ol_worker *w)
{
	char db_path[PATH_MAX];
	unsigned db_damaged;
	void *tmp;
	size_t tmp_len;
	int has_n_last;
	int has_n_begin;
	const struct ol_service *svc;
	int error;

	/* What stopped the opening before may be over. */
	w->reason[0] = '\0';

	if (w->db != NULL && w->queue != NULL && w->hold_ended != 0) {
		w->broken = 0;
		return 0;
	}

	if (snprintf(db_path, sizeof(db_path), "%s/data.db", w->dir) >= (int)sizeof(db_path))
		return ENAMETOOLONG;

	db_damaged = 0U;
	error = ol_db_open(db_path, OL_DB_WRITE, &w->db, &db_damaged);
	if (error != 0) {
		w->newer = (error == ENOTSUP) ? 1 : 0;
		w->broken = 1;
		return error;
	}

	w->newer = 0;
	w->damaged_open = db_damaged != 0U ? 1 : 0;

	/* Checks n/last and n/begin before ol_queue_open writes n/last. */
	tmp = NULL;
	tmp_len = 0U;
	has_n_last = (ol_db_get(w->db, "n/last", &tmp, &tmp_len) == 0);
	free(tmp);

	tmp = NULL;
	tmp_len = 0U;
	has_n_begin = (ol_db_get(w->db, "n/begin", &tmp, &tmp_len) == 0);
	free(tmp);

	if (has_n_last == 0) {
		struct ol_batch *nb;

		error = ol_batch_new(&nb);
		if (error == 0) {
			error = ol_batch_put(nb, "n/begin", "1", 1U);
			if (error == 0)
				error = ol_db_commit(w->db, nb);
			ol_batch_free(nb);
		}
		if (error != 0) {
			ol_db_close(w->db);
			w->db = NULL;
			w->broken = 1;
			return error;
		}
		has_n_begin = 1;
	}

	w->damaged_for_kind = (db_damaged != 0U || has_n_last == 0 || has_n_begin != 0) ? 1 : 0;

	if (db_damaged != 0U) {
		daemon_worker_reset_streams(w->db);
		(void)pthread_mutex_lock(&w->daemon->state_lock);
		(void)snprintf(w->error, sizeof(w->error), "damaged");
		(void)pthread_mutex_unlock(&w->daemon->state_lock);
	}

	error = ol_queue_open(w->db, w->dir, db_damaged, w->daemon->kind->queue, w, &w->queue);
	if (error != 0) {
		ol_db_close(w->db);
		w->db = NULL;
		w->broken = 1;
		return error;
	}

	if (w->missing != 0)
		(void)ol_queue_hold(w->queue, "returned");

	if (w->hold_ended != 0) {
		w->broken = 0;
		w->last_notified_serial = ol_db_serial(w->db);
		return 0;
	}

	svc = daemon_find_service(w->daemon->kind, w->account.service);
	error = ol_http_open(svc != NULL ? svc->ca_file : NULL, &w->http);
	if (error != 0) {
		ol_queue_close(w->queue);
		ol_db_close(w->db);
		w->queue = NULL;
		w->db = NULL;
		w->broken = 1;
		return error;
	}

	if (w->is_extra == 0 && w->missing == 0 && w->daemon->accounts != NULL && svc != NULL) {
		struct ol_session_options opts;

		memset(&opts, 0, sizeof(opts));
		opts.accounts = w->daemon->accounts;
		opts.id = w->account.id;
		opts.use = w->daemon->kind->use;
		opts.service = svc;
		opts.parallel = w->daemon->kind->parallel > 0U ? w->daemon->kind->parallel : 1U;
		opts.budget = w->daemon->kind->budget != NULL ? w->daemon->kind->budget(w->account.service) : 0U;
		error = ol_session_open(&opts, &w->session);
		if (error != 0) {
			daemon_worker_close_handles(w);
			w->broken = 1;
			return error;
		}
	}

	/* Calls kind->begin and clears n/begin and damage marker only after begin returns 0. */
	if (w->missing == 0 && w->daemon->kind->begin != NULL) {
		error = w->daemon->kind->begin(w);
		if (error != 0) {
			daemon_worker_close_handles(w);
			w->broken = 1;
			return error;
		}
	}

	if (w->missing == 0 && has_n_begin != 0) {
		struct ol_batch *db_b;

		if (ol_batch_new(&db_b) == 0) {
			if (ol_batch_delete(db_b, "n/begin") == 0)
				(void)ol_db_commit(w->db, db_b);
			ol_batch_free(db_b);
		}
	}

	if (w->missing == 0 && db_damaged != 0U) {
		int dd_err;

		dd_err = ol_db_damage_done(w->db);
		if (dd_err != 0)
			syslog(LOG_ERR, "ol_db_damage_done failed: errno=%d", dd_err);
	}

	w->broken = 0;
	w->last_notified_serial = ol_db_serial(w->db);
	return 0;
}

/* Calls kind->end and closes session, HTTP, queue and database handles in order. */
static void
daemon_worker_close_handles(
	struct ol_worker *w)
{
	if (w->session != NULL)
		ol_session_stop(w->session);
	if (w->cancel != NULL)
		ol_cancel_set(w->cancel);
	if (w->daemon->kind->end != NULL && w->missing == 0 && w->db != NULL && w->hold_ended == 0) {
		w->daemon->kind->end(w);
		if (w->leave_keep_store != 0)
			w->hold_ended = 1;
	}
	if (w->leave_keep_store == 0 && w->queue != NULL) {
		ol_queue_close(w->queue);
		w->queue = NULL;
	}
	if (w->session != NULL) {
		ol_session_close(w->session);
		w->session = NULL;
	}
	if (w->http != NULL) {
		ol_http_close(w->http);
		w->http = NULL;
	}
	if (w->leave_keep_store == 0 && w->db != NULL) {
		ol_db_close(w->db);
		w->db = NULL;
		w->hold_ended = 0;
	}
}

/* Shows worker w as broken, with the reason its kind gave, else what error says. */
static void
daemon_worker_tell_broken(
	struct ol_worker *w,
	int error)
{
	const char *word;

	word = w->reason;
	if (word[0] == '\0' && error == ENOTSUP)
		word = "newer";

	(void)pthread_mutex_lock(&w->daemon->state_lock);
	(void)snprintf(w->phase, sizeof(w->phase), "broken");
	(void)snprintf(w->error, sizeof(w->error), "%s", word);
	(void)pthread_mutex_unlock(&w->daemon->state_lock);
}

/* Executes one account worker thread lifecycle: open -> loop -> end/close. */
static void *
daemon_worker_thread(
	void *arg)
{
	struct ol_worker *w;
	int open_err;
	int64_t now_ms;

	w = (struct ol_worker *)arg;

	/* The kind's commands are taken from the start, the opening included. */
	daemon_worker_start_hand(w);
	open_err = daemon_worker_open_handles(w);
	now_ms = ol_clock_ms();

	if (open_err != 0) {
		daemon_worker_tell_broken(w, open_err);
		w->broken_retry_mono = now_ms + daemon_scale_ms(DAEMON_BROKEN_RETRY_MS, 100LL);
	} else {
		(void)pthread_mutex_lock(&w->daemon->state_lock);
		if (w->held != 0 || w->has_forget != 0) {
			(void)snprintf(w->phase, sizeof(w->phase), "held");
			w->error[0] = '\0';
		} else if (w->missing != 0) {
			(void)snprintf(w->phase, sizeof(w->phase), "missing");
			w->error[0] = '\0';
		} else if (w->paused != 0) {
			(void)snprintf(w->phase, sizeof(w->phase), "paused");
		} else {
			(void)snprintf(w->phase, sizeof(w->phase), "waiting");
		}
		(void)pthread_mutex_unlock(&w->daemon->state_lock);
		daemon_worker_refresh_counts(w);
		w->next_round_mono = now_ms;
	}

	daemon_post_simple_job(w->daemon, w, DAEMON_JOB_WORKER_BEGUN, 0U);

	for (;;) {
		int do_sync;
		int do_take;
		int do_local_run;
		int do_reopen;
		int sync_blocked;
		int64_t wake_mono;
		int64_t q_next;
		int q_again;
		int run_err;

		daemon_worker_handle_commands(w);
		daemon_worker_process_pending_hold(w);

		(void)pthread_mutex_lock(&w->lock);
		if (w->stop_flag != 0) {
			(void)pthread_mutex_unlock(&w->lock);
			break;
		}
		now_ms = ol_clock_ms();
		sync_blocked = (w->held != 0 || w->hold_pending != 0 || w->has_forget != 0 || w->hold_ended != 0 ||
				w->broken != 0 || w->missing != 0 || w->paused != 0 ||
				(w->is_extra == 0 && w->daemon->known == 0)) ? 1 : 0;
		do_sync = (sync_blocked == 0) ? w->need_sync : 0;
		do_take = w->need_take;
		do_local_run = (sync_blocked == 0 && w->local_run_mono > 0 && now_ms >= w->local_run_mono) ? 1 : 0;
		do_reopen = (w->broken != 0 && now_ms >= w->broken_retry_mono) ? 1 : 0;
		if (sync_blocked == 0 &&
		    w->next_round_mono > 0 && now_ms >= w->next_round_mono) {
			do_sync = 1;
		}

		if (do_sync == 0 && do_take == 0 && do_local_run == 0 && do_reopen == 0) {
			/* A command put in since the last look is done before the wait. */
			if (w->cmd_head != NULL) {
				(void)pthread_mutex_unlock(&w->lock);
				continue;
			}
			wake_mono = 0;
			if (w->broken != 0) {
				wake_mono = w->broken_retry_mono;
			} else if (sync_blocked == 0) {
				if (w->next_round_mono > 0)
					wake_mono = w->next_round_mono;
				if (w->local_run_mono > 0 && (wake_mono == 0 || w->local_run_mono < wake_mono))
					wake_mono = w->local_run_mono;
			}
			if (wake_mono > 0) {
				struct timespec ts;

				ts.tv_sec = (time_t)(wake_mono / 1000LL);
				ts.tv_nsec = (long)((wake_mono % 1000LL) * 1000000LL);
				(void)pthread_cond_timedwait(&w->cond, &w->lock, &ts);
			} else {
				(void)pthread_cond_wait(&w->cond, &w->lock);
			}
			(void)pthread_mutex_unlock(&w->lock);
			continue;
		}
		if (sync_blocked == 0)
			w->need_sync = 0;
		w->need_take = 0;
		if (do_local_run != 0)
			w->local_run_mono = 0;
		(void)pthread_mutex_unlock(&w->lock);

		/* Retries opening a broken or ENOTSUP database on the 5-minute schedule. */
		if (do_reopen != 0) {
			daemon_worker_close_handles(w);
			ol_cancel_reset(w->cancel);
			open_err = daemon_worker_open_handles(w);
			now_ms = ol_clock_ms();
			if (open_err != 0) {
				daemon_worker_tell_broken(w, open_err);
				w->broken_retry_mono = now_ms + daemon_scale_ms(DAEMON_BROKEN_RETRY_MS, 100LL);
				daemon_post_simple_job(w->daemon, w, DAEMON_JOB_STATUS, 0U);
				continue;
			} else {
				w->broken = 0;
			}
			daemon_worker_refresh_counts(w);
			do_sync = (w->paused == 0 && w->missing == 0) ? 1 : 0;
		}

		if (w->broken != 0 || w->missing != 0 || w->queue == NULL)
			continue;

		/* Always drains incoming/ on TAKE, even while paused. */
		if (do_take != 0) {
			unsigned taken;

			taken = 0U;
			run_err = ol_queue_take(w->queue, &taken);
			if (run_err == EIO) {
				if (w->eio_retried == 0) {
					w->eio_retried = 1;
					w->broken = 1;
					w->broken_retry_mono = ol_clock_ms();
				} else {
					w->broken = 1;
					w->broken_retry_mono = ol_clock_ms() + daemon_scale_ms(DAEMON_BROKEN_RETRY_MS, 100LL);
					(void)pthread_mutex_lock(&w->daemon->state_lock);
					(void)snprintf(w->phase, sizeof(w->phase), "broken");
					w->error[0] = '\0';
					(void)pthread_mutex_unlock(&w->daemon->state_lock);
				}
				daemon_post_simple_job(w->daemon, w, DAEMON_JOB_STATUS, 0U);
				continue;
			}
			daemon_worker_refresh_counts(w);
			if (taken > 0U && w->paused == 0 && w->held == 0 && w->hold_pending == 0 && w->has_forget == 0) {
				(void)pthread_mutex_lock(&w->lock);
				w->local_run_mono = ol_clock_ms() + daemon_scale_ms(DAEMON_LOCAL_DEBOUNCE_MS, 20LL);
				(void)pthread_cond_broadcast(&w->cond);
				(void)pthread_mutex_unlock(&w->lock);
			}
		}

		if (w->paused != 0 || w->held != 0 || w->hold_pending != 0 || w->has_forget != 0 || w->hold_ended != 0 ||
		    (w->is_extra == 0 && w->daemon->known == 0)) {
			continue;
		}

		/* Handles local queue debounce run without running kind->round. */
		if (do_local_run != 0 && do_sync == 0) {
			q_next = 0;
			q_again = 0;
			run_err = ol_queue_run(w->queue, w->cancel, &q_next, &q_again);
			if (run_err == EIO || run_err == ENOSPC) {
				if (run_err == EIO && w->eio_retried == 0) {
					w->eio_retried = 1;
					w->broken = 1;
					w->broken_retry_mono = ol_clock_ms();
				} else {
					w->broken = 1;
					w->broken_retry_mono = ol_clock_ms() + daemon_scale_ms(DAEMON_BROKEN_RETRY_MS, 100LL);
					(void)pthread_mutex_lock(&w->daemon->state_lock);
					(void)snprintf(w->phase, sizeof(w->phase), "broken");
					w->error[0] = '\0';
					(void)pthread_mutex_unlock(&w->daemon->state_lock);
				}
				daemon_post_simple_job(w->daemon, w, DAEMON_JOB_STATUS, 0U);
				continue;
			}
			w->eio_retried = 0;
			daemon_worker_refresh_counts(w);
			(void)pthread_mutex_lock(&w->lock);
			if (q_again != 0)
				w->local_run_mono = ol_clock_ms() + daemon_scale_ms(DAEMON_AGAIN_DELAY_MS, 20LL);
			else if (q_next > 0)
				w->local_run_mono = q_next;
			(void)pthread_cond_broadcast(&w->cond);
			(void)pthread_mutex_unlock(&w->lock);
			continue;
		}

		/* Executes a full synchronization round: take + queue_run -> kind->round -> queue_run. */
		if (do_sync != 0) {
			struct ol_outcome outcome;
			int64_t interval_ms;
			unsigned why;

			(void)pthread_mutex_lock(&w->daemon->state_lock);
			(void)snprintf(w->phase, sizeof(w->phase), "syncing");
			(void)pthread_mutex_unlock(&w->daemon->state_lock);
			daemon_post_simple_job(w->daemon, w, DAEMON_JOB_STATUS, 0U);

			run_err = ol_queue_take(w->queue, NULL);
			if (run_err == EIO) {
				if (w->eio_retried == 0) {
					w->eio_retried = 1;
					w->broken = 1;
					w->broken_retry_mono = ol_clock_ms();
				} else {
					w->broken = 1;
					w->broken_retry_mono = ol_clock_ms() + daemon_scale_ms(DAEMON_BROKEN_RETRY_MS, 100LL);
					(void)pthread_mutex_lock(&w->daemon->state_lock);
					(void)snprintf(w->phase, sizeof(w->phase), "broken");
					w->error[0] = '\0';
					(void)pthread_mutex_unlock(&w->daemon->state_lock);
				}
				daemon_post_simple_job(w->daemon, w, DAEMON_JOB_STATUS, 0U);
				continue;
			}

			q_next = 0;
			q_again = 0;
			run_err = ol_queue_run(w->queue, w->cancel, &q_next, &q_again);
			if (run_err == EIO || run_err == ENOSPC) {
				if (run_err == EIO && w->eio_retried == 0) {
					w->eio_retried = 1;
					w->broken = 1;
					w->broken_retry_mono = ol_clock_ms();
				} else {
					w->broken = 1;
					w->broken_retry_mono = ol_clock_ms() + daemon_scale_ms(DAEMON_BROKEN_RETRY_MS, 100LL);
					(void)pthread_mutex_lock(&w->daemon->state_lock);
					(void)snprintf(w->phase, sizeof(w->phase), "broken");
					w->error[0] = '\0';
					(void)pthread_mutex_unlock(&w->daemon->state_lock);
				}
				daemon_post_simple_job(w->daemon, w, DAEMON_JOB_STATUS, 0U);
				continue;
			}

			memset(&outcome, 0, sizeof(outcome));
			why = ol_worker_front(w, NULL) != 0 ? DAEMON_WHY_FRONT : DAEMON_WHY_TIMER;
			if (w->daemon->kind->round != NULL && w->stop_flag == 0) {
				w->daemon->kind->round(w, why, &outcome);
				if (outcome.kind == OL_FAILED && errno == EIO) {
					ol_outcome_clear(&outcome);
					if (w->eio_retried == 0) {
						w->eio_retried = 1;
						w->broken = 1;
						w->broken_retry_mono = ol_clock_ms();
					} else {
						w->broken = 1;
						w->broken_retry_mono = ol_clock_ms() + daemon_scale_ms(DAEMON_BROKEN_RETRY_MS, 100LL);
						daemon_worker_tell_broken(w, EIO);
					}
					daemon_post_simple_job(w->daemon, w, DAEMON_JOB_STATUS, 0U);
					continue;
				}
			}

			now_ms = ol_clock_ms();
			daemon_worker_map_outcome(w, &outcome, now_ms);
			ol_outcome_clear(&outcome);

			q_next = 0;
			q_again = 0;
			if (w->stop_flag == 0) {
				run_err = ol_queue_run(w->queue, w->cancel, &q_next, &q_again);
				if (run_err == EIO || run_err == ENOSPC) {
					if (run_err == EIO && w->eio_retried == 0) {
						w->eio_retried = 1;
						w->broken = 1;
						w->broken_retry_mono = ol_clock_ms();
					} else {
						w->broken = 1;
						w->broken_retry_mono = ol_clock_ms() + daemon_scale_ms(DAEMON_BROKEN_RETRY_MS, 100LL);
						(void)pthread_mutex_lock(&w->daemon->state_lock);
						(void)snprintf(w->phase, sizeof(w->phase), "broken");
						w->error[0] = '\0';
						(void)pthread_mutex_unlock(&w->daemon->state_lock);
					}
					daemon_post_simple_job(w->daemon, w, DAEMON_JOB_STATUS, 0U);
					continue;
				}
			}

			w->eio_retried = 0;
			daemon_worker_refresh_counts(w);

			interval_ms = daemon_worker_interval_ms(w->daemon, w);
			(void)pthread_mutex_lock(&w->lock);
			if (q_again != 0)
				w->next_round_mono = ol_clock_ms() + daemon_scale_ms(DAEMON_AGAIN_DELAY_MS, 20LL);
			else if (interval_ms > 0)
				w->next_round_mono = ol_clock_ms() + interval_ms;
			else
				w->next_round_mono = 0;
			if (q_next > 0)
				w->local_run_mono = q_next;
			(void)pthread_mutex_unlock(&w->lock);
		}
	}

	/* Nothing of the kind's runs beside its end. */
	daemon_worker_stop_hand(w);
	daemon_worker_close_handles(w);

	/* What was not begun is dropped. */
	(void)pthread_mutex_lock(&w->lock);

	daemon_drop_commands(&w->cmd_head, &w->cmd_tail);
	daemon_drop_commands(&w->hand_head, &w->hand_tail);

	(void)pthread_mutex_unlock(&w->lock);

	/* Tells the teardown that joining this thread no longer waits for its work. */
	(void)pthread_mutex_lock(&w->daemon->state_lock);
	w->ended = 1;
	(void)pthread_mutex_unlock(&w->daemon->state_lock);
	daemon_post_simple_job(w->daemon, w, DAEMON_JOB_WORKER_EXITED, 0U);
	return NULL;
}

/*
 * Unsets worker w's cancel token for the work after a hold or a release.  The
 * token stays: calls still running and the main thread hold its pointer.
 */
static void
daemon_worker_refresh_cancel(
	struct ol_worker *w)
{
	ol_cancel_reset(w->cancel);
}

/* Counts core damaged items: unreadable/damaged queue entries plus incoming .bad files. */
static uint32_t
daemon_count_core_damaged(
	struct ol_worker *w)
{
	uint32_t total;
	char cursor[OL_DB_KEY_MAX + 1U];
	int has_cursor;
	char inc_dir[PATH_MAX];
	DIR *dp;
	struct dirent *de;

	total = 0U;
	has_cursor = 0;
	for (;;) {
		char qkey[OL_DB_KEY_MAX + 1U];
		struct ol_change ch;
		int unreadable;
		int err;

		err = ol_db_next(w->db, "q/", has_cursor != 0 ? cursor : NULL, qkey, sizeof(qkey));
		if (err != 0)
			break;
		(void)snprintf(cursor, sizeof(cursor), "%s", qkey);
		has_cursor = 1;

		memset(&ch, 0, sizeof(ch));
		unreadable = 0;
		if (ol_queue_db_read_change(w->db, qkey, &ch, &unreadable) != 0)
			continue;
		if (unreadable != 0) {
			total++;
		} else if (ch.state == OL_CHANGE_BLOCKED &&
			   (strcmp(ch.error, "unreadable") == 0 || strcmp(ch.error, "damaged") == 0)) {
			total++;
		}
		ol_change_clear(&ch);
	}

	if (snprintf(inc_dir, sizeof(inc_dir), "%s/incoming", w->dir) < (int)sizeof(inc_dir)) {
		dp = opendir(inc_dir);
		if (dp != NULL) {
			while ((de = readdir(dp)) != NULL) {
				size_t nlen;
				struct stat st;

				if (de->d_name[0] == '.')
					continue;
				nlen = strlen(de->d_name);
				if (nlen <= 4U || strcmp(de->d_name + nlen - 4U, ".bad") != 0)
					continue;
				if (fstatat(dirfd(dp), de->d_name, &st, AT_SYMLINK_NOFOLLOW) == 0 &&
				    S_ISREG(st.st_mode)) {
					total++;
				}
			}
			(void)closedir(dp);
		}
	}

	return total;
}

/* Imports incoming/, freezes N = ol_queue_last, and aggregates kind->unsent + damaged. */
static int
daemon_collect_unsent(
	struct ol_worker *w,
	uint64_t *through_out,
	struct ol_unsent *u_out,
	uint32_t *damaged_out,
	uint64_t *copy_out,
	uint64_t *lost_out)
{
	int err;
	uint64_t n_seq;
	uint32_t damaged_cnt;
	uint64_t copy_cnt;
	uint64_t lost_cnt;
	size_t i;

	*through_out = 0U;
	memset(u_out, 0, sizeof(*u_out));
	*damaged_out = 0U;
	*copy_out = 0U;
	*lost_out = 0U;

	if (w->db == NULL || w->queue == NULL)
		return EIO;

	err = ol_queue_take(w->queue, NULL);
	if (err != 0)
		return err;

	n_seq = ol_queue_last(w->queue);
	if (w->daemon->kind->unsent != NULL) {
		err = w->daemon->kind->unsent(w, u_out);
		if (err != 0)
			return err;
	}
	if (u_out->count > 7U)
		u_out->count = 7U;

	damaged_cnt = daemon_count_core_damaged(w);
	copy_cnt = 0U;
	lost_cnt = (uint64_t)damaged_cnt;
	for (i = 0U; i < u_out->count; i++) {
		if (w->daemon->kind->keep == NULL)
			u_out->items[i].copy = 0;
		if (u_out->items[i].copy != 0)
			copy_cnt += (uint64_t)u_out->items[i].count;
		else
			lost_cnt += (uint64_t)u_out->items[i].count;
	}

	*through_out = n_seq;
	*damaged_out = damaged_cnt;
	*copy_out = copy_cnt;
	*lost_out = lost_cnt;
	return 0;
}

/* Executes OP_UNSENT on the worker thread and builds the JSON reply. */
static int
daemon_worker_exec_unsent(
	struct ol_worker *w,
	struct mj_value **answer)
{
	uint64_t n_seq;
	struct ol_unsent u;
	uint32_t damaged_cnt;
	uint64_t copy_cnt;
	uint64_t lost_cnt;
	char stay_tok[65];
	int stay_present;
	struct mj_value *root;
	struct mj_value *arr;
	size_t i;
	int err;

	*answer = NULL;
	if (w->newer != 0)
		return ENOTSUP;
	if (w->broken != 0 || w->db == NULL || w->queue == NULL)
		return EIO;

	err = daemon_collect_unsent(w, &n_seq, &u, &damaged_cnt, &copy_cnt, &lost_cnt);
	if (err != 0)
		return err;

	stay_tok[0] = '\0';
	stay_present = 0;
	err = ol_leave_read_stay(w->dir, stay_tok, sizeof(stay_tok), &stay_present);
	if (err != 0)
		return err;

	root = mj_new(MJ_OBJECT);
	arr = mj_new(MJ_ARRAY);
	if (root == NULL || arr == NULL || mj_attach(root, "items", arr) != 0) {
		mj_free(arr);
		mj_free(root);
		return ENOMEM;
	}

	err = ol_json_set_integer(root, "through", (int64_t)n_seq);
	if (err == 0)
		err = ol_json_set_text(root, "stay", stay_tok);
	if (err == 0)
		err = ol_json_set_integer(root, "copy", (int64_t)copy_cnt);
	if (err == 0)
		err = ol_json_set_integer(root, "bytes", (int64_t)u.bytes);
	if (err == 0)
		err = ol_json_set_integer(root, "lost", (int64_t)lost_cnt);

	for (i = 0U; i < u.count && err == 0; i++) {
		struct mj_value *it;

		it = mj_new(MJ_OBJECT);
		if (it == NULL) {
			err = ENOMEM;
			break;
		}
		err = ol_json_set_text(it, "word", u.items[i].word);
		if (err == 0)
			err = ol_json_set_integer(it, "count", (int64_t)u.items[i].count);
		if (err == 0)
			err = ol_json_set_integer(it, "copy", u.items[i].copy != 0 ? 1 : 0);
		if (err != 0) {
			mj_free(it);
			break;
		}
		mj_append(arr, it);
	}

	if (err == 0 && damaged_cnt > 0U) {
		struct mj_value *it;

		it = mj_new(MJ_OBJECT);
		if (it == NULL) {
			err = ENOMEM;
		} else {
			err = ol_json_set_text(it, "word", "damaged");
			if (err == 0)
				err = ol_json_set_integer(it, "count", (int64_t)damaged_cnt);
			if (err == 0)
				err = ol_json_set_integer(it, "copy", 0);
			if (err != 0)
				mj_free(it);
			else
				mj_append(arr, it);
		}
	}

	if (err != 0) {
		mj_free(root);
		return err;
	}
	*answer = root;
	return 0;
}

/* Executes OP_KEEP on the worker thread, reusing k/keep when unchanged. */
static int
daemon_worker_exec_keep(
	struct ol_worker *w,
	struct mj_value **answer)
{
	uint64_t n_seq;
	struct ol_unsent u;
	uint32_t damaged_cnt;
	uint64_t copy_cnt;
	uint64_t lost_cnt;
	char mark_hex[17];
	void *kval;
	size_t klen;
	char reuse_name[256];
	uint64_t reuse_count;
	int reused;
	char parent_buf[PATH_MAX];
	char name_buf[256];
	struct mj_value *resp;
	int err;

	*answer = NULL;
	if (w->newer != 0 || w->daemon->kind->keep == NULL)
		return ENOTSUP;
	if (w->broken != 0 || w->db == NULL || w->queue == NULL)
		return EIO;
	if (w->held == 0)
		return EPERM;
	if (w->cancel != NULL && ol_cancel_is_set(w->cancel) != 0)
		return ECANCELED;

	err = daemon_collect_unsent(w, &n_seq, &u, &damaged_cnt, &copy_cnt, &lost_cnt);
	if (err != 0)
		return err;
	(void)snprintf(mark_hex, sizeof(mark_hex), "%016llx", (unsigned long long)u.mark);

	/* Reuses k/keep when both through and mark match and the folder still exists. */
	reused = 0;
	reuse_name[0] = '\0';
	reuse_count = 0U;
	kval = NULL;
	klen = 0U;
	if (ol_db_get(w->db, "k/keep", &kval, &klen) == 0) {
		struct mj_value *kobj;

		kobj = NULL;
		if (ol_json_parse(kval, klen, &kobj) == 0) {
			int64_t k_through;
			int64_t k_count;
			const char *k_mark;
			const char *k_name;
			const char *k_parent;

			k_through = -1;
			k_count = 0;
			k_mark = ol_json_text(kobj, "mark");
			k_name = ol_json_text(kobj, "name");
			k_parent = ol_json_text(kobj, "parent");
			if (ol_json_integer(kobj, "through", &k_through) == 0 &&
			    ol_json_integer(kobj, "count", &k_count) == 0 &&
			    (uint64_t)k_through == n_seq &&
			    k_mark != NULL && strcmp(k_mark, mark_hex) == 0 &&
			    k_name != NULL && k_parent != NULL) {
				if (k_name[0] == '\0' && copy_cnt == 0U) {
					reused = 1;
					reuse_count = (uint64_t)k_count;
				} else if (k_name[0] != '\0' && k_parent[0] != '\0') {
					char full_dir[PATH_MAX * 2];
					struct stat st;

					if (snprintf(full_dir, sizeof(full_dir), "%s/%s", k_parent, k_name) < (int)sizeof(full_dir) &&
					    stat(full_dir, &st) == 0 && S_ISDIR(st.st_mode)) {
						reused = 1;
						(void)snprintf(reuse_name, sizeof(reuse_name), "%s", k_name);
						reuse_count = (uint64_t)k_count;
					}
				}
			}
			mj_free(kobj);
		}
		free(kval);
	}

	if (reused == 0) {
		parent_buf[0] = '\0';
		name_buf[0] = '\0';

		(void)pthread_mutex_lock(&w->daemon->state_lock);
		(void)snprintf(w->phase, sizeof(w->phase), "keeping");
		w->done = 0;
		w->total = (int64_t)u.bytes;
		(void)pthread_mutex_unlock(&w->daemon->state_lock);
		daemon_post_simple_job(w->daemon, w, DAEMON_JOB_STATUS, 0U);

		err = w->daemon->kind->keep(w, parent_buf, sizeof(parent_buf), name_buf, sizeof(name_buf));

		(void)pthread_mutex_lock(&w->daemon->state_lock);
		(void)snprintf(w->phase, sizeof(w->phase), "held");
		w->done = 0;
		w->total = -1;
		ol_work_clear(&w->work);
		(void)pthread_mutex_unlock(&w->daemon->state_lock);
		daemon_post_simple_job(w->daemon, w, DAEMON_JOB_STATUS, 0U);

		if (err != 0)
			return err;

		/* Persists k/keep so retrying KEEP does not create a duplicate directory. */
		{
			struct mj_value *kobj;
			char *ktxt;
			size_t ktlen;

			kobj = mj_new(MJ_OBJECT);
			if (kobj == NULL)
				return ENOMEM;
			err = ol_json_set_integer(kobj, "through", (int64_t)n_seq);
			if (err == 0)
				err = ol_json_set_text(kobj, "mark", mark_hex);
			if (err == 0)
				err = ol_json_set_text(kobj, "name", name_buf);
			if (err == 0)
				err = ol_json_set_text(kobj, "parent", parent_buf);
			if (err == 0)
				err = ol_json_set_integer(kobj, "count", (int64_t)copy_cnt);
			ktxt = NULL;
			ktlen = 0U;
			if (err == 0)
				err = ol_json_write(kobj, &ktxt, &ktlen);
			mj_free(kobj);
			if (err == 0) {
				struct ol_batch *kb;

				err = ol_batch_new(&kb);
				if (err == 0) {
					err = ol_batch_put(kb, "k/keep", ktxt, ktlen);
					if (err == 0)
						err = ol_db_commit(w->db, kb);
					ol_batch_free(kb);
				}
				free(ktxt);
			}
			if (err != 0)
				return err;
		}
		(void)snprintf(reuse_name, sizeof(reuse_name), "%s", name_buf);
		reuse_count = copy_cnt;
	}

	resp = mj_new(MJ_OBJECT);
	if (resp == NULL)
		return ENOMEM;
	err = ol_json_set_integer(resp, "error", 0);
	if (err == 0)
		err = ol_json_set_text(resp, "name", reuse_name);
	if (err == 0)
		err = ol_json_set_integer(resp, "count", (int64_t)reuse_count);
	if (err == 0)
		err = ol_json_set_integer(resp, "lost", (int64_t)lost_cnt);
	if (err == 0)
		err = ol_json_set_integer(resp, "through", (int64_t)n_seq);
	if (err != 0) {
		mj_free(resp);
		return err;
	}
	*answer = resp;
	return 0;
}

/* Executes OP_FORGET on the worker thread after verifying beyond, stay and kind->forget. */
static int
daemon_worker_exec_forget(
	struct ol_worker *w,
	uint64_t client_id,
	struct mj_value *json)
{
	int64_t through_v;
	const char *stay_req;
	int beyond;
	char stay_disk[65];
	int stay_present;
	struct ol_leave_forget_mark mark;
	int err;

	if (w->newer != 0)
		return ENOTSUP;
	if (w->broken != 0 || w->db == NULL || w->queue == NULL)
		return EIO;
	if (w->held == 0)
		return EPERM;

	through_v = -1;
	stay_req = ol_json_text(json, "stay");
	if (ol_json_integer(json, "through", &through_v) != 0 || through_v < 0 || stay_req == NULL)
		return EINVAL;

	beyond = 1;
	err = ol_queue_beyond(w->queue, (uint64_t)through_v, &beyond);
	if (err != 0)
		return err;
	if (beyond != 0)
		return EAGAIN;

	stay_disk[0] = '\0';
	stay_present = 0;
	err = ol_leave_read_stay(w->dir, stay_disk, sizeof(stay_disk), &stay_present);
	if (err != 0)
		return err;
	if (strcmp(stay_req, stay_disk) != 0)
		return ECANCELED;

	memset(&mark, 0, sizeof(mark));
	mark.use = w->hold_use;
	mark.through = (uint64_t)through_v;
	(void)snprintf(mark.stay, sizeof(mark.stay), "%s", stay_disk);
	mark.time_s = (int64_t)time(NULL);
	err = ol_leave_write_forget(w->dir, &mark);
	if (err != 0)
		return err;

	if (w->daemon->kind->forget != NULL) {
		err = w->daemon->kind->forget(w);
		if (err != 0) {
			(void)ol_leave_remove_forget(w->dir);
			return err;
		}
	}

	w->has_forget = 1;
	w->forget_client_id = client_id;
	w->forget_grace_mono = 0;
	w->leave_retry_mono = 0;
	w->leave_ebusy_seen = 0;
	return 0;
}

/* Executes OP_UNFORGET on the worker thread while preserving HOLD. */
static int
daemon_worker_exec_unforget(
	struct ol_worker *w)
{
	int err;

	err = ol_leave_remove_forget(w->dir);
	if (err != 0)
		return err;

	w->has_forget = 0;
	w->forget_client_id = 0;
	w->forget_grace_mono = 0;
	w->leave_retry_mono = 0;
	w->leave_ebusy_seen = 0;
	return 0;
}

/* Releases HOLD on the worker thread by calling kind->hold(0) or re-calling kind->begin. */
static int
daemon_worker_exec_release(
	struct ol_worker *w)
{
	int err;

	daemon_worker_refresh_cancel(w);

	err = 0;
	if (w->missing == 0) {
		if (w->hold_ended != 0) {
			const struct ol_service *svc;

			svc = daemon_find_service(w->daemon->kind, w->account.service);
			if (w->http == NULL)
				err = ol_http_open(svc != NULL ? svc->ca_file : NULL, &w->http);
			if (err == 0 && w->is_extra == 0 && w->session == NULL &&
			    w->daemon->accounts != NULL && svc != NULL) {
				struct ol_session_options opts;

				memset(&opts, 0, sizeof(opts));
				opts.accounts = w->daemon->accounts;
				opts.id = w->account.id;
				opts.use = w->daemon->kind->use;
				opts.service = svc;
				opts.parallel = w->daemon->kind->parallel > 0U ? w->daemon->kind->parallel : 1U;
				opts.budget = w->daemon->kind->budget != NULL ? w->daemon->kind->budget(w->account.service) : 0U;
				err = ol_session_open(&opts, &w->session);
			}
			w->reason[0] = '\0';
			if (err == 0 && w->daemon->kind->begin != NULL)
				err = w->daemon->kind->begin(w);
			if (err == 0)
				w->hold_ended = 0;
			else
				w->broken = 1;
		} else if (w->hold_used_kind_hold != 0 && w->daemon->kind->hold != NULL) {
			(void)w->daemon->kind->hold(w, 0);
			w->hold_used_kind_hold = 0;
		}
	}

	(void)pthread_mutex_lock(&w->lock);
	w->held = 0;
	w->hold_client_id = 0;
	w->hold_pending = 0;
	w->hold_releasing = 0;
	w->next_round_mono = ol_clock_ms();
	(void)pthread_cond_broadcast(&w->cond);
	(void)pthread_mutex_unlock(&w->lock);

	(void)pthread_mutex_lock(&w->daemon->state_lock);
	if (w->broken != 0) {
		(void)snprintf(w->phase, sizeof(w->phase), "broken");
		(void)snprintf(w->error, sizeof(w->error), "%s", w->reason);
	} else if (w->has_forget != 0) {
		(void)snprintf(w->phase, sizeof(w->phase), "held");
		w->error[0] = '\0';
	} else if (w->missing != 0) {
		(void)snprintf(w->phase, sizeof(w->phase), "missing");
		w->error[0] = '\0';
	} else if (w->paused != 0) {
		(void)snprintf(w->phase, sizeof(w->phase), "paused");
	} else {
		(void)snprintf(w->phase, sizeof(w->phase), "waiting");
	}
	(void)pthread_mutex_unlock(&w->daemon->state_lock);
	daemon_post_simple_job(w->daemon, w, DAEMON_JOB_STATUS, 0U);
	if (w->pending_extra_restart != 0) {
		w->pending_extra_restart = 0;
		daemon_post_simple_job(w->daemon, w, DAEMON_JOB_LEAVE_CHECK, 0U);
	}
	return err;
}

/* Transitions worker w into HOLD on the worker thread once active network work stops. */
static void
daemon_worker_process_pending_hold(
	struct ol_worker *w)
{
	uint64_t cid;
	uint32_t req_id;
	int use_val;
	int rc;
	struct daemon_main_job *job;

	(void)pthread_mutex_lock(&w->lock);
	if (w->hold_pending == 0) {
		(void)pthread_mutex_unlock(&w->lock);
		return;
	}
	cid = w->hold_pending_client_id;
	req_id = w->hold_pending_req;
	use_val = w->hold_pending_use;
	(void)pthread_mutex_unlock(&w->lock);

	daemon_worker_refresh_cancel(w);

	rc = 0;
	if (w->missing == 0 && w->hold_ended == 0) {
		if (w->daemon->kind->hold != NULL) {
			rc = w->daemon->kind->hold(w, 1);
			if (rc == 0)
				w->hold_used_kind_hold = 1;
		} else if (w->daemon->kind->end != NULL) {
			w->daemon->kind->end(w);
			w->hold_ended = 1;
		}
	}

	(void)pthread_mutex_lock(&w->lock);

	/*
	 * A hold that took longer than the main thread waits had the calls
	 * cancelled; neither what follows the hold (a copy) nor, when it was
	 * refused, the account's next round is to be refused for it.  A worker
	 * told to stop stays cancelled.
	 */
	if (w->hold_cancel_sent != 0 && w->stop_flag == 0)
		daemon_worker_refresh_cancel(w);
	w->hold_pending = 0;
	w->hold_pending_client_id = 0;
	w->hold_cancel_sent = 0;
	if (rc == 0) {
		w->held = 1;
		w->hold_client_id = cid;
		w->hold_use = use_val;
	} else {
		w->held = 0;
		w->hold_client_id = 0;
		w->next_round_mono = ol_clock_ms();
	}
	(void)pthread_cond_broadcast(&w->cond);
	(void)pthread_mutex_unlock(&w->lock);

	if (rc == 0) {
		(void)pthread_mutex_lock(&w->daemon->state_lock);
		(void)snprintf(w->phase, sizeof(w->phase), "held");
		w->error[0] = '\0';
		(void)pthread_mutex_unlock(&w->daemon->state_lock);
		daemon_post_simple_job(w->daemon, w, DAEMON_JOB_STATUS, 0U);
	}

	job = calloc(1U, sizeof(*job));
	if (job != NULL) {
		job->kind = DAEMON_JOB_CMD_REPLY;
		job->worker = w;
		job->client_id = cid;
		job->op = OL_OP_HOLD;
		job->request = req_id;
		job->error_code = rc;
		daemon_post_job(w->daemon, job);
	}
}

/* Enforces the 10-second HOLD cancellation timeout and auto-releases disconnected HOLD owners. */
static void
daemon_check_hold_timeouts_and_disconnects(
	struct ol_daemon *d,
	int64_t now_ms)
{
	size_t i;

	for (i = 0U; i < d->worker_count; i++) {
		struct ol_worker *w;

		w = d->workers[i];
		(void)pthread_mutex_lock(&w->lock);
		if (w->hold_pending != 0 && w->hold_cancel_sent == 0 && now_ms >= w->hold_deadline_mono) {
			w->hold_cancel_sent = 1;
			if (w->cancel != NULL)
				ol_cancel_set(w->cancel);
		}
		if (w->held != 0 && w->hold_client_id != 0 &&
		    ol_control_server_has_client(d->control, w->hold_client_id) == 0) {
			w->hold_client_id = 0;
			if (w->has_forget == 0 && w->hold_releasing == 0) {
				struct daemon_worker_cmd *cmd;

				w->hold_releasing = 1;
				if (w->keeping != 0 && w->cancel != NULL)
					ol_cancel_set(w->cancel);
				cmd = calloc(1U, sizeof(*cmd));
				if (cmd != NULL) {
					cmd->client_id = 0U;
					cmd->op = DAEMON_CMD_INTERNAL_RELEASE;
					cmd->request = 0U;
					cmd->json = strdup("{}");
					cmd->length = 2U;
					daemon_worker_add_command(w, cmd, 0);
				}
			}
		}
		(void)pthread_mutex_unlock(&w->lock);
	}
}

/* Stops worker w and runs kind->end(w) while keeping db and queue open for condition 4. */
static int
daemon_leave_end_cb(
	void *context)
{
	struct ol_worker *w;

	w = (struct ol_worker *)context;
	if (w->thread_running != 0) {
		w->leave_keep_store = 1;
		daemon_request_worker_stop(w);
		daemon_join_worker_thread(w);
		w->leave_keep_store = 0;
	}
	if (w->missing == 0 && w->hold_ended == 0 && w->daemon->kind->end != NULL && w->db != NULL) {
		w->daemon->kind->end(w);
		w->hold_ended = 1;
	}
	return 0;
}

/* Invokes kind->forget(w) for leave condition 4. */
static int
daemon_leave_forget_cb(
	void *context)
{
	struct ol_worker *w;

	w = (struct ol_worker *)context;
	if (w->daemon->kind->forget != NULL)
		return w->daemon->kind->forget(w);
	return 0;
}

/* Closes queue and database handles right before renaming <id>/ to purge-<id>/. */
static void
daemon_leave_close_store_cb(
	void *context)
{
	struct ol_worker *w;

	w = (struct ol_worker *)context;
	if (w->queue != NULL) {
		ol_queue_close(w->queue);
		w->queue = NULL;
	}
	if (w->db != NULL) {
		ol_db_close(w->db);
		w->db = NULL;
	}
}

/* Reopens database and queue handles if purge step 2 renames purge-<id>/ back to <id>/. */
static int
daemon_leave_reopen_store_cb(
	void *context)
{
	struct ol_worker *w;
	char db_path[PATH_MAX];
	unsigned damaged;
	int err;

	w = (struct ol_worker *)context;
	if (snprintf(db_path, sizeof(db_path), "%s/data.db", w->dir) >= (int)sizeof(db_path))
		return ENAMETOOLONG;
	damaged = 0U;
	err = ol_db_open(db_path, OL_DB_WRITE, &w->db, &damaged);
	if (err != 0)
		return err;
	err = ol_queue_open(w->db, w->dir, damaged, w->daemon->kind->queue, w, &w->queue);
	if (err != 0) {
		ol_db_close(w->db);
		w->db = NULL;
		return err;
	}
	return 0;
}

/* Evaluates leave marks across all workers and handles purges, EBUSY waits, and returned cancels. */
static void
daemon_evaluate_leaves(
	struct ol_daemon *d)
{
	struct ol_account all_accts[DAEMON_WORKERS_MAX];
	size_t all_count;
	int known;
	int64_t now_ms;
	size_t i;

	now_ms = ol_clock_ms();
	known = 0;
	all_count = 0U;
	if (d->accounts != NULL) {
		all_count = ol_accounts_copy(d->accounts, 0U, all_accts, DAEMON_WORKERS_MAX, &known);
		if (all_count > DAEMON_WORKERS_MAX)
			all_count = DAEMON_WORKERS_MAX;
	}

	i = 0U;
	while (i < d->worker_count) {
		struct ol_worker *w;
		struct ol_leave_request lreq;
		int in_any;
		int in_use;
		size_t j;
		unsigned action;

		w = d->workers[i];
		if (w->has_forget == 0 || w->purge_failed_restore != 0) {
			i++;
			continue;
		}
		if (w->db == NULL || w->queue == NULL) {
			if (w->thread_running == 0 && w->broken == 0)
				(void)daemon_start_worker_thread(w);
			i++;
			continue;
		}

		in_any = 0;
		in_use = 0;
		if (w->is_extra == 0) {
			for (j = 0U; j < all_count; j++) {
				if (strcmp(all_accts[j].id, w->account.id) == 0) {
					in_any = 1;
					if ((all_accts[j].uses & d->kind->use) != 0U)
						in_use = 1;
					break;
				}
			}
		} else {
			for (j = 0U; j < d->extra_count; j++) {
				if (strcmp(d->extra_items[j].account.id, w->account.id) == 0) {
					in_any = 1;
					in_use = 1;
					break;
				}
			}
		}

		memset(&lreq, 0, sizeof(lreq));
		lreq.kind_dir = d->kind_dir;
		lreq.acct_id = w->account.id;
		lreq.acct_dir = w->dir;
		lreq.db_ready = (w->db != NULL && w->broken == 0 && w->newer == 0) ? 1 : 0;
		lreq.queue_ref = &w->queue;
		lreq.list_known = (w->is_extra != 0) ? 1 : known;
		lreq.in_list_for_use = in_use;
		lreq.in_list_any_use = in_any;
		lreq.client_connected = ol_control_server_has_client(d->control, w->forget_client_id);
		lreq.now_ms = now_ms;
		lreq.grace_ms = daemon_scale_ms(DAEMON_MISSING_GRACE_MS, 50LL);
		lreq.ebusy_first_ms = daemon_scale_ms(DAEMON_EBUSY_FIRST_MS, 50LL);
		lreq.ebusy_next_ms = daemon_scale_ms(DAEMON_EBUSY_NEXT_MS, 50LL);
		lreq.enospc_retry_ms = daemon_scale_ms(DAEMON_BROKEN_RETRY_MS, 100LL);
		lreq.end_cb = daemon_leave_end_cb;
		lreq.forget_cb = daemon_leave_forget_cb;
		lreq.close_store_cb = daemon_leave_close_store_cb;
		lreq.reopen_store_cb = daemon_leave_reopen_store_cb;
		lreq.cb_context = w;
		lreq.has_forget = &w->has_forget;
		lreq.grace_since_mono = &w->forget_grace_mono;
		lreq.retry_mono = &w->leave_retry_mono;
		lreq.ebusy_seen = &w->leave_ebusy_seen;

		action = ol_leave_decide_and_purge(&lreq);
		if (action == OL_LEAVE_PURGED) {
			daemon_request_worker_stop(w);
			daemon_join_worker_thread(w);
			free(w->settings);
			(void)pthread_cond_destroy(&w->cond);
			(void)pthread_cond_destroy(&w->hand_cond);
			(void)pthread_mutex_destroy(&w->lock);
			free(w);
			if (i + 1U < d->worker_count)
				memmove(&d->workers[i], &d->workers[i + 1U], (d->worker_count - i - 1U) * sizeof(d->workers[0]));
			d->worker_count--;
			daemon_remove_held_if_empty(d);
			d->status_dirty = 1;
			continue;
		}
		if (action == OL_LEAVE_PURGE_STUCK) {
			w->purge_failed_restore = 1;
			w->broken = 1;
			(void)pthread_mutex_lock(&d->state_lock);
			(void)snprintf(w->phase, sizeof(w->phase), "broken");
			w->error[0] = '\0';
			(void)pthread_mutex_unlock(&d->state_lock);
			d->status_dirty = 1;
			i++;
			continue;
		}
		if (action == OL_LEAVE_RETURNED_SYNC) {
			if (w->hold_ended != 0 || w->thread_running == 0) {
				daemon_request_worker_stop(w);
				daemon_join_worker_thread(w);
				daemon_leave_close_store_cb(w);
				w->hold_ended = 0;
				w->held = 0;
				w->hold_client_id = 0;
				w->hold_used_kind_hold = 0;
				w->missing = 0;
				(void)daemon_start_worker_thread(w);
			} else {
				(void)daemon_worker_exec_release(w);
			}
			d->status_dirty = 1;
			i++;
			continue;
		}
		if (action == OL_LEAVE_RETURNED_MISSING) {
			daemon_request_worker_stop(w);
			daemon_join_worker_thread(w);
			daemon_leave_close_store_cb(w);
			w->held = 0;
			w->hold_client_id = 0;
			w->hold_used_kind_hold = 0;
			w->missing = 1;
			(void)pthread_mutex_lock(&d->state_lock);
			(void)snprintf(w->phase, sizeof(w->phase), "missing");
			w->error[0] = '\0';
			(void)pthread_mutex_unlock(&d->state_lock);
			(void)daemon_start_worker_thread(w);
			d->status_dirty = 1;
			i++;
			continue;
		}
		if (action == OL_LEAVE_RETRY_LATER) {
			if (w->hold_ended != 0 && w->thread_running == 0 && w->db != NULL && w->queue != NULL)
				(void)daemon_start_worker_thread(w);
			(void)pthread_mutex_lock(&d->state_lock);
			if (w->has_forget != 0 && w->broken == 0)
				(void)snprintf(w->phase, sizeof(w->phase), "held");
			(void)pthread_mutex_unlock(&d->state_lock);
			d->status_dirty = 1;
		}
		i++;
	}
}
