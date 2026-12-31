/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The graphical login's session manager.
 */

#ifndef SESSIOND_H
#define SESSIOND_H

#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdint.h>
#include <sys/types.h>
#include <time.h>

/* The greeter program and the session script sessiond starts by default. */
#define SESSIOND_GREETER	"/usr/bin/wayland"
#define SESSIOND_SESSION	"/etc/keiland/session"

/* The unprivileged account the greeter runs as. */
#define SESSIOND_GREETER_USER	"_greeter"

/* The wallpaper the greeter shows when the image has one. */
#define SESSIOND_WALLPAPER	"/usr/share/keiland/wallpaper.png"

/* The descriptor the greeter talks to sessiond on, and the one the session does. */
#define SESSIOND_AUTH_FD	3
#define SESSIOND_CONTROL_FD	3

/*
 * The descriptor the greeter and the session ask sessiond to open the
 * seat's input devices on (--seat-fd, seat.c), and how many such sockets
 * sessiond keeps at once (a greeter, its session, and the greeter a Log
 * Out starts while the session still shows).
 */
#define SESSIOND_SEAT_FD	4
#define SESSIOND_SEAT_SOCKETS	48U
#define SESSIOND_RDP_SOCKET	"/run/sessiond-rdp.sock"

/* The longest line of the greeter's protocol, and the longest user name. */
#define SESSIOND_LINE_MAX	512U
#define SESSIOND_NAME_MAX	64U

/* The size of the buffer an account's strings are kept in. */
#define SESSIOND_ACCOUNT_BUFFER	2048U

/* The most descriptors a session's request line may carry (SCM_RIGHTS). */
#define SESSIOND_FDS_MAX	4U

/*
 * How a greeter ended: a user logged in, it failed, it ended by itself, or
 * sessiond is being stopped.
 */
enum sessiond_greeter_end {
	SESSIOND_GREETER_LOGIN,
	SESSIOND_GREETER_FAILED,
	SESSIOND_GREETER_ENDED,
	SESSIOND_GREETER_STOP
};

/*
 * One seat's user: who owns the display and uses the input devices, and the
 * buffer passwd's strings for the account live in.
 */
struct sessiond_account {
	struct passwd passwd;
	char buffer[SESSIOND_ACCOUNT_BUFFER];

	/*
	 * Set when the user was read to be in wheel as its session started, and
	 * no read since showed otherwise: what POWER falls back on when the disk
	 * of the group file is gone (power.c).
	 */
	int wheel_at_start;
};

/*
 * What sessiond was started with: the greeter program and the session
 * script.  A greeter that outlives the step that started it (after a
 * login it stays on the screen until the session is ready for the
 * display; at a Log Out it starts while the session still shows): its
 * process (0 for none), sessiond's end of its socket, and when it started.
 */
struct sessiond {
	const char *greeter;
	const char *session;
	pid_t greeter_pid;
	int greeter_socket;
	time_t greeter_started;

	/*
	 * A greeter that has given the display back after a sign in and is still
	 * ending: its process (0 for none), when sessiond stopped holding it, and
	 * what has been sent to it (0 nothing, 1 SIGTERM, 2 SIGKILL).  The
	 * session's loop reaps it, so that its end does not hold the session up.
	 */
	pid_t greeter_left_pid;
	long long greeter_left_ms;
	int greeter_left_told;

	/*
	 * Set by main while the automatic login's session runs at boot, with
	 * no greeter behind it: a session that has not taken the
	 * display within SESSIOND_GREETER_START_SECONDS hangs in its start and
	 * is ended, so that it does not keep the boot logo on the screen.
	 */
	int session_bounded;

	/* Set once the running session has said READY (it took the display), on time or late. */
	int session_ready;

	/*
	 * The session's lock screen: whether the next session starts with it
	 * (the session that crashed showed it), and whether the running one
	 * shows it now (its compositor says LOCKED and UNLOCKED; it starts as
	 * the session was started).
	 */
	int session_start_locked;
	int session_locked;

	/*
	 * Set when the session that ended crashed: it ended by a signal or an
	 * error, without a Log Out, while sessiond was not stopping and the
	 * machine was not ending (sessiond_session_crashed).  The same user's
	 * session is then started again in its place (sessiond_restart_due).
	 */
	int session_crashed;
};

/*
 * The descriptors that came with one line of a session's requests, in
 * the order they came (closed on exec), and whether some were lost (more
 * than there is room for, or cut by the kernel).  Whoever reads the line
 * owns them: the request that takes them, or sessiond_fds_close.
 */
struct sessiond_fds {
	unsigned count;
	int descriptors[SESSIOND_FDS_MAX];
	int lost;
};

/* Set by SIGTERM and SIGINT: sessiond ends its greeter or session and stops. */
extern volatile sig_atomic_t sessiond_stopping;

/* Readable once sessiond_stopping is set, or -1 (main.c). */
int sessiond_stop_fd(void);

const char *sessiond_greeter_last_reason(void);
int sessiond_greeter_last_ready(void);
enum sessiond_greeter_end sessiond_greeter_run(struct sessiond *daemon, struct sessiond_account *account);
void sessiond_greeter_finish(struct sessiond *daemon);
void sessiond_greeter_release(struct sessiond *daemon);
void sessiond_greeter_leave(struct sessiond *daemon);
void sessiond_greeter_left_tick(struct sessiond *daemon);
void sessiond_greeter_left_finish(struct sessiond *daemon);
int sessiond_greeter_prepare(struct sessiond *daemon);
void sessiond_greeter_go(struct sessiond *daemon);
int sessiond_read_line(int descriptor, char *line, size_t size, int timeout_ms);
int sessiond_read_line_serving(int descriptor, char *line, size_t size, int timeout_ms);

/* A session's request line with the descriptors that came with it, and their closing (admin.c). */
int sessiond_read_request(int descriptor, char *line, size_t size, int timeout_ms, struct sessiond_fds *fds, int *cut);
void sessiond_fds_close(struct sessiond_fds *fds);

long long sessiond_milliseconds(void);
int sessiond_session_run(struct sessiond *daemon, struct sessiond_account *account);
void sessiond_session_left(void);
void sessiond_seat_give(uid_t uid, gid_t gid, int keys);
void sessiond_seat_restore(void);
void sessiond_seat_keep_closed(void);

/* The system's events of the seat's devices: a device that comes is given at once (seat.c). */
void sessiond_seat_events_open(void);
int sessiond_seat_events_fd(void);
int sessiond_seat_events_collect(void);

/* The compositors' seat sockets: the input devices opened for the one that holds the seat (seat.c). */
int sessiond_seat_socket(int *own, int *child);
void sessiond_seat_hold(int own, int alone);
void sessiond_seat_wait(int waiting);
nfds_t sessiond_seat_poll_fill(struct pollfd *entries, nfds_t room);
void sessiond_seat_poll_done(const struct pollfd *entries, nfds_t count);

void sessiond_log(const char *format, ...) __attribute__((format(printf, 1, 2)));

/*
 * The display has been taken: leaves the mark init waits for, once a boot
 * (KERN_INIT_DESKTOP_SHOWN), and the login mark (KERN_LOGIN_SHOWN).
 */
void sessiond_desktop_shown(void);

/* The mark that the login screen or a desktop is on the display (KERN_LOGIN_SHOWN, login-mark.c). */
void sessiond_login_shown(void);
void sessiond_login_gone(const struct sessiond *daemon);

/* Ending the machine: the login screen's and a session's POWER (power.c); nonzero once init was asked. */
struct sessiond_power_way;
extern int sessiond_power_started;
int sessiond_power_ask(const struct sessiond_power_way *way, const char *what, const char *from);
void sessiond_power_account(struct sessiond_account *account);
void sessiond_power_session(struct sessiond_account *account, int control, const char *what);

/* The machine's sleep: POWER suspend and POWER cancel (sleep.c). */
void sessiond_sleep_request(int control, const char *from);
void sessiond_sleep_cancel(void);
int sessiond_sleep_fd(void);
void sessiond_sleep_collect(void);
void sessiond_sleep_forget(int control);

/* A session's SERVICE request (service.c). */
void sessiond_service(const struct sessiond_account *account, int control, const char *arguments);
void sessiond_rdp_user(const struct sessiond_account *account, int control, const char *arguments);

/* A session's ADMIN requests: */
/* One-shot RDP extend credentials and attachment (seat.c). */
int sessiond_extend_prepare(const struct sessiond_account *account, int control, char *out_user, size_t user_cap, char *out_pass, size_t pass_cap, unsigned *out_port);
int sessiond_extend_lookup(const char *extend_user, uint8_t out_nt_hash[16]);
int sessiond_extend_consume(const char *extend_user, uint32_t width, uint32_t height, int *out_rdp_fd);
void sessiond_extend_forget(int control);

/*
 * A session's ADMIN requests: the admin actions run as root once the
 * person at the screen allows them (admin.c).  begin and end bracket a
 * session; lock follows its lock screen; tick runs out what waits.
 */
void sessiond_admin_begin(int control, const struct sessiond_account *account, int locked);
int sessiond_admin_secret(int control, char *line);
void sessiond_admin_request(int control, const char *arguments, int cut, struct sessiond_fds *fds);
void sessiond_admin_lock(int control, int locked);
void sessiond_admin_tick(void);
void sessiond_admin_end(int control);
int sessiond_admin_greeter_reply(const char *arguments, char *reply, size_t size);

#endif
