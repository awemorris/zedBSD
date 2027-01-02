/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The user's session: after a login sessiond gives the seat to the user,
 * makes the user's runtime directory (/run/user/UID, 0700, the user's: the
 * Wayland socket goes there, where no other user can reach it), and runs
 * the session script (/etc/keiland/session) with /bin/sh as the user, the
 * way login starts a shell: initgroups, setgid, setuid, HOME, USER,
 * LOGNAME, PATH, SHELL and XDG_RUNTIME_DIR.  The login is recorded in
 * utmpx.  An account whose home directory is not there yet gets it at its
 * first login.
 *
 * The session's user is also given the group "network" (user decision):
 * networkd's socket admits that group, and the system bar's network menu
 * speaks to networkd as the session's user.
 *
 * networkd is told when the session opens and when it has ended (user
 * decision): while the session is open, the Wi-Fi networks saved in the
 * user's own store are ones networkd joins on its own; after the logout they
 * are not, and what was joined with them ends.  The telling runs "net wifi
 * session open|close UID" in the background, so a slow or absent networkd
 * never holds up a login or a logout.  The opening is told again until
 * networkd answers, since networkd starts after the session of an automatic
 * login at boot, and the closing waits for the opening, so the two reach
 * networkd in order.
 *
 * The session ends when the script ends (the compositor's Log Out).  Whatever
 * of it is left is ended too: its process group, and every process of the
 * user (not for root, whose processes are the system's).
 *
 * At a Log Out the new greeter shows at once, but its input devices are
 * opened only after that: the session is waited for (and killed when it
 * does not end within SESSIOND_LEAVE_LIMIT_MS), what it left is ended, and
 * only then are the seat's requests answered.  When the processes cannot be
 * confirmed gone, sessiond says how many are left and answers all the same,
 * so the machine stays usable.
 *
 * While a session runs, its leader and user are kept in KERN_SESSION_RUNNING.
 * A sessiond that finds the record at its start was preceded by one that
 * ended without its session: that session still holds the display, so it is
 * ended and swept before the login screen starts (sessiond_session_left).
 *
 * The hand-over of the display: the script is given one end of a socket pair
 * as descriptor 3 and the option --control-fd=3 for the compositor (and its
 * seat socket as descriptor 4 with --seat-fd=4, on which sessiond opens the
 * input devices for it while it holds the seat, seat.c).  The greeter stays
 * on the screen while the session starts; the compositor says READY when it
 * is about to take the display, sessiond then has the greeter give it back
 * and answers GO.  A session that never says READY (another script) has the
 * greeter ended after SESSION_READY_SECONDS.  Before GO, sessiond writes
 * LOCK when the session is to start locked (asked for on the login screen,
 * or kept from the session that crashed).  The session's requests on the
 * socket, one line each:
 *
 *   LOCKED, UNLOCKED the lock screen shows, or has gone; no answer.  A
 *                    session that crashes (sessiond_session_crashed) is
 *                    started again for the same user without the login
 *                    screen, with the lock screen (--locked) when it showed
 *                    it: a machine without a keyboard is not left at a
 *                    login it cannot type, and a lock is never skipped
 *   LOGOUT           Log Out with the display handed to a new greeter:
 *                    QUIT comes once the greeter is ready; the session
 *                    answers RELEASED when it has given the display back,
 *                    and ends
 *   UNLOCK style     then the secret on the next line: the lock screen;
 *                    /usr/sbin/passkey checks the session user's
 *                    password, PIN or key as a login does (auth.c);
 *                    OK, or FAIL reason after a delay
 *   CHANGE, CONFIRM, GIVE
 *                    a change of the PIN that sessiond keeps and has the
 *                    person confirm (confirm.c); the lines and their secrets
 *                    are those of confirm-rules.h.  The lock screen, a sleep
 *                    and the session's end end it
 *   STYLES, ENROLLED, ENROLL pin|fido2 label, REMOVE pin|fido2 id, CANCEL
 *                    the session user's ways to unlock, and their changes
 *                    (Settings > Users); the current password and the new
 *                    secret follow on their own lines
 *   SERVICE name on|off|status
 *                    a system service the Sharing page turns on or off
 *                    (service.c: sshd only, root or wheel);
 *                    SERVICE available= enabled= running= port=, DENIED,
 *                    or ERROR
 *   POWER poweroff|reboot
 *                    ends the machine (power.c: the Power Off
 *                    dialog; root or wheel only); OK, FAIL wheel,
 *                    ERROR busy (sessiond is stopping), or ERROR
 *   POWER suspend    sleeps the machine (sleep.c; any session
 *                    user); SLEPT woke=…, NOSLEEP …, ERROR busy or ERROR
 *                    once the sleep is done
 *   POWER cancel     stops a sleep before the kernel is asked; no answer
 *   ADMIN ...        an admin action: a program a definition names, run
 *                    as root once the person allows it in the compositor's
 *                    dialog (admin.c); the lock screen ends what was
 *                    allowed
 */

#include "auth.h"
#include "confirm.h"
#include "fallback-rules.h"
#include "runtime-dir.h"
#include "sweep-rules.h"
#include "userland/base/service/service-config.h"

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <syslog.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <utmpx.h>
#include <uapi/system.h>

/* The search path of the session's programs: root's has the local sbin too. */
#define SESSION_PATH_USER	"PATH=/bin:/sbin:/usr/bin:/usr/sbin:/usr/local/bin"
#define SESSION_PATH_ROOT	SESSION_PATH_USER ":/usr/local/sbin"

/* The utmpx line of the graphical seat. */
#define SESSION_LINE		"seat0"

/* The group networkd's socket admits, which every session's user joins. */
#define SESSION_NETWORK_GROUP	"network"

/* The most groups a session's user is read with. */
#define SESSION_GROUPS_MAX	64

/* The command that tells networkd about the session. */
#define SESSION_NET_COMMAND	"/sbin/net"

/*
 * How long the opening of a session is told to networkd again while networkd
 * does not answer, in seconds, and the longest pause between two tries.
 * networkd is a late service: after an automatic login it starts when the
 * desktop has taken the display or 30 seconds later, so the first try at a
 * login made at boot finds no networkd.
 */
#define SESSION_NETWORK_RETRY_SECONDS	180
#define SESSION_NETWORK_PAUSE_LONGEST	8

/* How long the closing waits for the opening to be told or given up (seconds). */
#define SESSION_NETWORK_ORDER_SECONDS	15

/* How long the greeter stays on the screen for a session that does not say READY (seconds). */
#define SESSION_READY_SECONDS	30

/* How long a session told to quit has to give the display back, in milliseconds, however many lines it sends. */
#define SESSION_RELEASE_MS	5000LL

/*
 * How often the child that ends the user's processes is run again when it
 * does not report that none is left, or root still counts one, and how long
 * one run may take before it is killed, in milliseconds: with the asking
 * first (SIGTERM, then SIGKILL), and killing at once.
 */
#define SESSION_SWEEP_TRIES		3U
#define SESSION_SWEEP_WAIT_MS		6000LL
#define SESSION_SWEEP_KILL_WAIT_MS	4000LL

/* How long a killed sweep child is given to be collected, in milliseconds. */
#define SESSION_SWEEP_REAP_MS		1000LL

/*
 * A sessiond told to stop is killed by init after 5 seconds (init's
 * STOP_GRACE_MS), and within them the session ends, what it left is swept
 * and the input nodes go back to the console: the session has
 * SESSION_STOP_END_MS after SIGTERM, then SIGKILL and SESSION_STOP_KILL_MS
 * more, and the sweep one run of SESSION_STOP_SWEEP_MS; 4 seconds together,
 * the rest for the other cleaning up.  The run asks the processes to end and
 * gives them SESSION_STOP_ASK_MS for it, so that a program that runs beside
 * the session can write what it keeps; what is left of the run is for
 * SIGKILL and the look whether it worked.  When a process is still left
 * then, the nodes stay root's.
 */
#define SESSION_STOP_END_MS		2500LL
#define SESSION_STOP_KILL_MS		500LL
#define SESSION_STOP_SWEEP_MS		1000LL
#define SESSION_STOP_ASK_MS		700LL

/* The states of KERN_SYSTEM_GET_PROCESS for a process that no longer runs (enum process_state in the kernel). */
#define SESSION_PROCESS_ZOMBIE		4U
#define SESSION_PROCESS_DEAD		5U


static int session_runtime(struct sessiond_account *account, char *directory, size_t size);
static void session_home(struct sessiond_account *account);
static void session_runtime_clean(const char *directory);
static void session_child(struct sessiond *daemon, struct sessiond_account *account, const char *directory, int control, int seat);
static void session_network_group(void);
static void session_network_open(const struct sessiond_account *account, int *stop, int *done);
static void session_network_close(const struct sessiond_account *account, int stop, int done);
static void session_network_worker_signals(void);
static void session_network_worker_descriptors(int first, int second);
static int session_network_tell(const char *change, const char *uid);
static int session_handoff(struct sessiond *daemon, int control);
static int session_request(struct sessiond *daemon, struct sessiond_account *account, int control, struct sessiond_exchange *exchange,
    struct sessiond_confirm *confirm);
static void session_logout(struct sessiond *daemon, int control);
static void session_record(int type, pid_t pid, const char *user);
static void session_running_write(pid_t leader, uid_t uid);
static int session_running_read(pid_t *leader, uid_t *uid);
static int session_leader_matches(pid_t leader, uid_t uid);
static int session_leader_end(pid_t leader, uid_t uid);
static int session_sweep(struct sessiond_account *account, pid_t leader);
static int session_sweep_user(uid_t uid, pid_t leader);
static pid_t session_sweep_start(uid_t uid, pid_t leader, long long ask_ms);
static int session_sweep_collect(pid_t child, long long limit_ms);
static int session_sweep_wait(pid_t child, long long limit_ms, int *status);
static void session_left(uid_t uid);
static int session_user_count(uid_t uid);
static void session_sweep_send(void *context, int signal_number);
static int session_sweep_remains(void *context);
static void session_sweep_pause(void *context, long long milliseconds);
static long long session_sweep_now(void *context);

/*
 * Runs a user's session until it ends or sessiond stops.
 *
 * Returns 0 once a session that took the display (said READY) has ended,
 * EIO when it ended without taking the display (an automatic login's
 * session that hung in its start is ended), or the errno value
 * of a session that could not be started.
 */
int
sessiond_session_run(
	struct sessiond *daemon,
	struct sessiond_account *account)
{
	struct sessiond_exchange exchange;
	struct sessiond_confirm confirm;
	struct sessiond_leave leave;
	enum sessiond_leave_step step;
	struct pollfd entry[6 + SESSIOND_SEAT_SOCKETS];
	char directory[64];
	pid_t child;
	pid_t waited;
	long long start_ms;
	long long now_ms;
	long long stop_ms;
	int stop_killed;
	int pair[2];
	int seat_own;
	int seat_child;
	int control;
	int network_stop;
	int network_done;
	int leaving;
	int hung;
	nfds_t entries;
	nfds_t confirm_slot;
	nfds_t sleep_slot;
	nfds_t seat_slot;
	nfds_t sockets_first;
	nfds_t sockets;
	int timeout;
	int stop;
	int busy;
	int changing;
	int ready;
	int plugged;
	int status;
	int asked;
	int gone;
	int error;

	/* What POWER falls back on once the disk is gone, read again for each session. */
	sessiond_power_account(account);

	/* The seat is the user's now (the greeter keeps what it has open until it ends). */
	sessiond_seat_give(account->passwd.pw_uid, account->passwd.pw_gid, 1);

	/* The user's runtime directory (without it, the greeter left on the screen goes). */
	error = session_runtime(account, directory, sizeof(directory));
	if (error != 0) {
		sessiond_greeter_finish(daemon);
		return error;
	}

	/* The user's home directory, made on the first login of an account that has none yet. */
	session_home(account);

	/* The socket the session talks to sessiond on. */
	error = socketpair(AF_UNIX, SOCK_STREAM, 0, pair);
	if (error != 0) {
		error = errno;
		sessiond_log("SESSIOND SESSION socketpair errno=%d", error);
		sessiond_greeter_finish(daemon);
		return error;
	}

	/* The socket it asks for the input devices on; without one the compositor opens them itself. */
	seat_own = -1;
	seat_child = -1;
	error = sessiond_seat_socket(&seat_own, &seat_child);
	if (error != 0)
		seat_child = -1;

	/* The session's process (a seat socket left without its child sees its end and goes). */
	child = fork();
	if (child < 0) {
		sessiond_log("SESSIOND SESSION fork errno=%d", errno);
		(void)close(pair[0]);
		(void)close(pair[1]);
		if (seat_child >= 0)
			(void)close(seat_child);
		sessiond_greeter_finish(daemon);
		return EAGAIN;
	}

	/* The child becomes the session and does not come back. */
	if (child == 0) {
		(void)close(pair[0]);
		session_child(daemon, account, directory, pair[1], seat_child);
	}

	/* sessiond keeps its own ends; the input devices are the session's to ask for (the greeter's are refused). */
	(void)close(pair[1]);
	if (seat_child >= 0) {
		(void)close(seat_child);
		/* Without a login screen on the display nothing else is to read them; with one, the two read side by side a moment. */
		sessiond_seat_hold(seat_own, daemon->greeter_pid <= 0);
	}
	control = pair[0];
	(void)fcntl(control, F_SETFD, FD_CLOEXEC);

	/* For a sessiond that starts after this one ended without the session. */
	session_running_write(child, account->passwd.pw_uid);

	/* The login is on record while the session runs. */
	session_record(USER_PROCESS, child, account->passwd.pw_name);
	sessiond_log("SESSIOND SESSION start user=%s uid=%u pid=%ld runtime=%s at_ms=%lld", account->passwd.pw_name, (unsigned)account->passwd.pw_uid, (long)child, directory,
	    sessiond_milliseconds());

	/* networkd may join the user's saved Wi-Fi networks while the session is open. */
	session_network_open(account, &network_stop, &network_done);

	/* The lock screen as the session starts with it, until its compositor says otherwise. */
	daemon->session_locked = daemon->session_start_locked;
	daemon->session_crashed = 0;

	/* The display goes from the greeter to the session, which may say READY late too. */
	start_ms = sessiond_milliseconds();
	daemon->session_ready = session_handoff(daemon, control);
	sessiond_exchange_init(&exchange, control, account, NULL);

	/* The changes of the PIN the session asks for, none under way yet. */
	sessiond_confirm_init(&confirm, control, account);

	/* The admin actions of this session, nothing kept from one before. */
	sessiond_admin_begin(control, account, daemon->session_locked);

	/*
	 * Waits for it to end, answering it, and giving a device that comes
	 * to the user.  The wait is a second at most, for the session's end,
	 * which is seen by waitpid (no event of a child that ends wakes the
	 * poll).
	 */
	status = 0;
	leaving = 0;
	hung = 0;
	stop_ms = 0;
	stop_killed = 0;
	memset(&leave, 0, sizeof(leave));
	for (;;) {
		/* The greeter still ending after the sign in is reaped here, a second at most after its end. */
		sessiond_greeter_left_tick(daemon);

		/* The session's own end. */
		waited = waitpid(child, &status, WNOHANG);
		if (waited == child)
			break;
		if (waited < 0 && errno != EINTR)
			break;

		/* sessiond is being stopped: no more input devices are opened, and the session is told to end. */
		now_ms = sessiond_milliseconds();
		if (sessiond_stopping && stop_ms == 0) {
			stop_ms = now_ms;
			sessiond_seat_wait(1);
			(void)kill(-child, SIGTERM);
			(void)kill(child, SIGTERM);
		}

		/* One that does not end in time is killed, and in the end left behind: init waits no longer. */
		if (stop_ms != 0 && !stop_killed && now_ms - stop_ms >= SESSION_STOP_END_MS) {
			sessiond_log("SESSIOND SESSION stop kill pid=%ld waited_ms=%lld", (long)child, now_ms - stop_ms);
			(void)kill(-child, SIGKILL);
			(void)kill(child, SIGKILL);
			stop_killed = 1;
		} else if (stop_ms != 0 && now_ms - stop_ms >= SESSION_STOP_END_MS + SESSION_STOP_KILL_MS) {
			sessiond_log("SESSIOND SESSION stop given up pid=%ld waited_ms=%lld", (long)child, now_ms - stop_ms);
			break;
		}

		/* An automatic login's session that has not taken the display in time hangs in its start: it is ended. */
		if (daemon->session_bounded &&
		    !daemon->session_ready &&
		    !hung &&
		    now_ms - start_ms >= SESSIOND_GREETER_START_SECONDS * 1000LL) {
			sessiond_log("SESSIOND SESSION not ready pid=%ld waited_ms=%lld", (long)child, now_ms - start_ms);
			(void)kill(-child, SIGKILL);
			(void)kill(child, SIGKILL);
			hung = 1;
		}

		/* A session told to end that does not is killed, and in the end left behind. */
		step = sessiond_leave_step(&leave, now_ms);
		if (step == SESSIOND_LEAVE_KILL) {
			sessiond_log("SESSIOND SESSION leave kill pid=%ld waited_ms=%lld", (long)child, now_ms - leave.asked_ms);
			(void)kill(-child, SIGKILL);
			(void)kill(child, SIGKILL);
		} else if (step == SESSIOND_LEAVE_GIVE_UP) {
			sessiond_log("SESSIOND SESSION leave given up pid=%ld waited_ms=%lld", (long)child, now_ms - leave.asked_ms);
			break;
		}

		/* A request of the session, passkey's answer, or a second (less while an attempt is under way). */
		entry[0].fd = control;
		entry[0].events = POLLIN;
		entry[0].revents = 0;
		entries = 1;
		entry[1].fd = sessiond_exchange_fd(&exchange);
		entry[1].events = POLLIN;
		entry[1].revents = 0;
		if (entry[1].fd >= 0)
			entries = 2;

		/* The passkey of a change under way. */
		confirm_slot = entries;
		entry[confirm_slot].fd = sessiond_confirm_fd(&confirm);
		entry[confirm_slot].events = POLLIN;
		entry[confirm_slot].revents = 0;
		if (entry[confirm_slot].fd >= 0)
			entries++;

		/* A sleep's answer, whoever asked it (sleep.c). */
		sleep_slot = entries;
		entry[sleep_slot].fd = sessiond_sleep_fd();
		entry[sleep_slot].events = POLLIN;
		entry[sleep_slot].revents = 0;
		if (entry[sleep_slot].fd >= 0)
			entries++;

		/* A device plugged in, given below at once (seat.c). */
		seat_slot = entries;
		entry[seat_slot].fd = sessiond_seat_events_fd();
		entry[seat_slot].events = POLLIN;
		entry[seat_slot].revents = 0;
		if (entry[seat_slot].fd >= 0)
			entries++;

		/* sessiond asked to stop, until the session has been told to end (main.c). */
		stop = -1;
		if (!sessiond_stopping)
			stop = sessiond_stop_fd();
		entry[entries].fd = stop;
		entry[entries].events = POLLIN;
		entry[entries].revents = 0;
		if (stop >= 0)
			entries++;

		/* A compositor's request for an input device (seat.c). */
		sockets_first = entries;
		sockets = sessiond_seat_poll_fill(entry + sockets_first, SESSIOND_SEAT_SOCKETS);
		entries += sockets;
		busy = sessiond_exchange_busy(&exchange);
		changing = sessiond_confirm_busy(&confirm);
		timeout = 1000;
		if (busy || changing)
			timeout = SESSIOND_EXCHANGE_TICK_MS;

		/* The end of a session that is leaving, or stopped, is looked for often: the devices wait for it. */
		if (leaving || stop_ms != 0)
			timeout = (int)SESSIOND_SWEEP_STEP_MS;
		ready = poll(entry, entries, timeout);
		if (ready > 0 && entry[0].revents != 0) {
			asked = session_request(daemon, account, control, &exchange, &confirm);
			if (asked) {
				leaving = 1;
				sessiond_leave_ask(&leave, sessiond_milliseconds());
			}

			/* A session that closed its end says nothing more, and its attempt ends. */
			if ((entry[0].revents & (POLLHUP | POLLERR)) != 0 && (entry[0].revents & POLLIN) == 0) {
				sessiond_exchange_stop(&exchange);
				sessiond_confirm_stop(&confirm);
				sessiond_admin_end(control);
				sessiond_sleep_forget(control);
				(void)close(control);
				control = -1;
			}
		}

		/* The sleep's answer goes to the compositor that asked. */
		if (ready > 0 && sleep_slot < entries && entry[sleep_slot].revents != 0)
			sessiond_sleep_collect();

		/* The input devices asked for are opened for the compositor that holds the seat. */
		if (ready > 0)
			sessiond_seat_poll_done(entry + sockets_first, sockets);

		/* A device that came is heard at once. */
		plugged = 0;
		if (ready > 0 && seat_slot < entries && entry[seat_slot].revents != 0)
			plugged = sessiond_seat_events_collect();

		/* An attempt under way moves on, and an admin request nobody answered runs out. */
		if (control >= 0) {
			sessiond_exchange_tick(&exchange);
			sessiond_confirm_tick(&confirm);
			sessiond_admin_tick();
		}

		/* A device that came is the user's too, until the session hands the seat to the greeter or is stopped. */
		if (plugged && !leaving && stop_ms == 0)
			sessiond_seat_give(account->passwd.pw_uid, account->passwd.pw_gid, 1);
	}

	/* The session has ended and shows nothing more (a Log Out's greeter may). */
	sessiond_login_gone(daemon);

	/* A greeter still ending after the sign in is waited for before anything else is done; at a stop, after the sweep. */
	if (!sessiond_stopping)
		sessiond_greeter_left_finish(daemon);

	/* What is left of it goes, and the record says so.  The next person signs in anew. */
	sessiond_exchange_stop(&exchange);
	sessiond_confirm_stop(&confirm);
	sessiond_recent_forget();
	sessiond_admin_end(control);
	sessiond_sleep_forget(control);
	sessiond_extend_forget(control);
	if (control >= 0)
		(void)close(control);

	/* A crash, not a session ended for not taking the display in time, is started again (main.c). */
	if (!hung)
		daemon->session_crashed = sessiond_session_crashed(status, leaving, sessiond_stopping || sessiond_power_started);
	sessiond_log("SESSIOND SESSION end user=%s pid=%ld status=%d crashed=%d locked=%d at_ms=%lld", account->passwd.pw_name, (long)child, status,
	    daemon->session_crashed, daemon->session_locked, sessiond_milliseconds());
	gone = session_sweep(account, child);
	sessiond_log("SESSIOND SESSION swept at_ms=%lld gone=%d", sessiond_milliseconds(), gone);
	(void)unlink(KERN_SESSION_RUNNING);

	/* A Log Out's greeter has its input devices opened from here on. */
	sessiond_seat_wait(0);
	session_record(DEAD_PROCESS, child, "");
	session_runtime_clean(directory);

	/* The user's saved Wi-Fi networks are no longer joined, and a connection made with them ends. */
	session_network_close(account, network_stop, network_done);

	/* A session that never took the display failed to start. */
	if (!daemon->session_ready)
		return EIO;

	/* Succeeded: the session ran and ended. */
	return 0;
}

/*
 * Ends a session that a sessiond before this one left running, if one did:
 * the record (KERN_SESSION_RUNNING) names its leader and its user.  Only a
 * process that still is that leader (its own session and process group, and
 * the user's) is signalled; the user's other processes are then ended as
 * after a Log Out, root's excepted.  A sessiond told to stop meanwhile
 * leaves the record for the next one.
 */
void
sessiond_session_left(
	void)
{
	struct sessiond_account account;
	pid_t leader;
	uid_t uid;
	int matched;
	int ended;
	int gone;
	int error;

	/* Without a record, no session was left running. */
	error = session_running_read(&leader, &uid);
	if (error == ENOENT)
		return;
	if (error != 0) {
		sessiond_log("SESSIOND SESSION left-over record bad errno=%d", error);
		(void)unlink(KERN_SESSION_RUNNING);
		return;
	}

	/* The leader, asked and then killed, when it still is the one recorded. */
	matched = session_leader_matches(leader, uid);
	ended = 1;
	if (matched)
		ended = session_leader_end(leader, uid);

	/* The user's other processes (no group of the leader's is signalled here); root's are the system's. */
	gone = 1;
	if (uid != 0 && !sessiond_stopping)
		gone = session_sweep_user(uid, 0);

	/* A stopping sessiond leaves the record; the input nodes are not given to the console. */
	if (sessiond_stopping) {
		sessiond_log("SESSIOND SESSION left-over uid=%u pid=%ld leader=%d ended=0 at_ms=%lld", (unsigned)uid, (long)leader, matched, sessiond_milliseconds());
		sessiond_seat_keep_closed();
		return;
	}

	/* Processes that could not be confirmed gone are written down, and the input nodes stay root's. */
	if (!gone)
		session_left(uid);
	if (!gone || !ended)
		sessiond_seat_keep_closed();
	sessiond_log("SESSIOND SESSION left-over uid=%u pid=%ld leader=%d ended=%d at_ms=%lld", (unsigned)uid, (long)leader, matched, gone && ended,
	    sessiond_milliseconds());

	/* As at any end of a session: the record says it ended, and its saved networks are no longer joined. */
	session_record(DEAD_PROCESS, leader, "");
	memset(&account, 0, sizeof(account));
	account.passwd.pw_uid = uid;
	session_network_close(&account, -1, -1);

	/* The record is done with. */
	(void)unlink(KERN_SESSION_RUNNING);
}

/*
 * Hands the display from the greeter to the session: waits for the
 * session's READY (at most SESSION_READY_SECONDS, or until it closes its
 * end), has the greeter give the display back, and answers GO.  The
 * compositors' requests for the input devices are answered while it waits,
 * so that the session reads its devices while the greeter still reads its
 * own, and the greeter's end is not waited for (the session's loop reaps
 * it).  A session to start locked hears LOCK before GO.  Returns 1 when the
 * session said READY.
 */
static int
session_handoff(
	struct sessiond *daemon,
	int control)
{
	long long started;
	long long waited;
	char line[SESSIOND_LINE_MAX];
	ssize_t count;
	int ready;
	int got;
	int match;

	/* READY, a line of its own (anything before it is not the session's to say yet). */
	started = sessiond_milliseconds();
	ready = 0;
	while (!ready && !sessiond_stopping) {
		/* The time left. */
		waited = sessiond_milliseconds() - started;
		if (waited >= SESSION_READY_SECONDS * 1000LL)
			break;

		/* A line, or the end of the wait. */
		got = sessiond_read_line_serving(control, line, sizeof(line), (int)(SESSION_READY_SECONDS * 1000LL - waited));
		if (got <= 0)
			break;
		match = strcmp(line, "READY");
		if (match == 0)
			ready = 1;
	}

	/* The greeter gives the display back. */
	waited = sessiond_milliseconds() - started;
	sessiond_log("SESSIOND HANDOFF session ready=%d waited_ms=%lld", ready, waited);
	sessiond_greeter_release(daemon);

	/*
	 * A lock asked for on the login screen, or kept from the session that
	 * crashed: the session hears of it before it may take the display, so
	 * that its first picture is the lock screen.  A session that has not
	 * said READY hears it too, and locks when it does take the display.
	 */
	if (daemon->session_locked) {
		count = write(control, "LOCK\n", 5U);
		sessiond_log("SESSIOND HANDOFF lock written=%ld", (long)count);
	}

	/* The session may take the display. */
	if (ready) {
		count = write(control, "GO\n", 3U);
		sessiond_log("SESSIOND HANDOFF go written=%ld at_ms=%lld", (long)count, sessiond_milliseconds());

		/* The desktop has the display: init may start the late services. */
		sessiond_desktop_shown();
	}

	/* The greeter goes on its own from here; the session's loop reaps it. */
	sessiond_greeter_leave(daemon);

	/* Succeeded: says whether the session took the display. */
	return ready;
}

/*
 * Answers one request of the session (a line on its socket).  Returns 1
 * when the session has handed the seat to the greeter (LOGOUT).
 */
static int
session_request(
	struct sessiond *daemon,
	struct sessiond_account *account,
	int control,
	struct sessiond_exchange *exchange,
	struct sessiond_confirm *confirm)
{
	char line[SESSIOND_LINE_MAX];
	struct sessiond_fds fds;
	int got;
	int cut;
	int match;

	/* The line and what came with it (a short wait: it came whole or nearly). */
	got = sessiond_read_request(control, line, sizeof(line), 500, &fds, &cut);
	if (got <= 0) {
		sessiond_fds_close(&fds);
		return 0;
	}

	/* The secret line after an ADMIN PASSWORD, erased unread. */
	match = sessiond_admin_secret(control, line);
	if (match) {
		sessiond_fds_close(&fds);
		return 0;
	}

	/* A change's line, or a secret's line after one, unless the line after a request of the exchange is one. */
	match = 0;
	if (exchange->lines_wanted == exchange->lines_have)
		match = sessiond_confirm_take(confirm, line, daemon->session_locked);
	if (match) {
		memset(line, 0, sizeof(line));
		sessiond_fds_close(&fds);
		return 0;
	}

	/* The lock screen's and Settings' requests, or a secret's line after one (erased with the line). */
	match = sessiond_exchange_line(exchange, line);
	if (match) {
		memset(line, 0, sizeof(line));
		sessiond_fds_close(&fds);
		return 0;
	}

	/* An admin action, which alone may take descriptors. */
	match = strncmp(line, "ADMIN ", 6);
	if (match == 0) {
		sessiond_admin_request(control, line + 6, cut, &fds);
		return 0;
	}

	/* No other request carries descriptors. */
	sessiond_fds_close(&fds);

	/* A system service of the Sharing page. */
	match = strncmp(line, "SERVICE ", 8);
	if (match == 0) {
		sessiond_service(account, control, line + 8);
		return 0;
	}

	/* RDP user registration status or update. */
	match = strncmp(line, "RDPUSER ", 8);
	if (match == 0) {
		sessiond_rdp_user(account, control, line + 8);
		return 0;
	}

	/* Power Off, Restart or sleep; a sleep ends a change and what was recent. */
	match = strncmp(line, "POWER ", 6);
	if (match == 0) {
		match = strcmp(line + 6, "suspend");
		if (match == 0) {
			sessiond_confirm_cancel(confirm);
			sessiond_recent_forget();
		}

		/* The machine's end or sleep, as power.c takes it. */
		sessiond_power_session(account, control, line + 6);
		return 0;
	}

	/* One-shot RDP virtual extended display credential request. */
	match = strcmp(line, "EXTEND_PREPARE");
	if (match == 0) {
		char ext_user[64];
		char ext_pass[64];
		unsigned rdp_port = 0U;
		char reply[192];
		int n;
		if (sessiond_extend_prepare(account, control, ext_user, sizeof(ext_user),
					    ext_pass, sizeof(ext_pass), &rdp_port) == 0)
			n = snprintf(reply, sizeof(reply), "EXTEND_OK %s %s %u\n",
				     ext_user, ext_pass, rdp_port);
		else
			n = snprintf(reply, sizeof(reply), "EXTEND_FAIL\n");
		if (n > 0)
			(void)write(control, reply, (size_t)n);
		memset(ext_pass, 0, sizeof(ext_pass));
		memset(reply, 0, sizeof(reply));
		return 0;
	}

	/* The lock screen shows, or has gone (a session started again after a crash starts with it then). */
	match = strcmp(line, "LOCKED");
	if (match == 0) {
		daemon->session_locked = 1;
		sessiond_admin_lock(control, 1);
		sessiond_confirm_cancel(confirm);
		sessiond_recent_forget();
		sessiond_log("SESSIOND SESSION locked user=%s", account->passwd.pw_name);
		return 0;
	}
	match = strcmp(line, "UNLOCKED");
	if (match == 0) {
		daemon->session_locked = 0;
		sessiond_admin_lock(control, 0);
		sessiond_log("SESSIOND SESSION unlocked user=%s", account->passwd.pw_name);
		return 0;
	}

	/* Log Out, handing the display to a new greeter. */
	match = strcmp(line, "LOGOUT");
	if (match == 0) {
		session_logout(daemon, control);
		return 1;
	}

	/* A READY after the hand-over's wait: the session took the display late; answered as anything else. */
	match = strcmp(line, "READY");
	if (match == 0)
		daemon->session_ready = 1;

	/* Anything else. */
	(void)write(control, "ERROR\n", 6U);
	return 0;
}

/*
 * Log Out with the display handed over: the greeter starts
 * while the session still shows, and says READY when it is about to take
 * the display; the session is then told QUIT, gives the display back
 * (RELEASED) and ends, and the greeter is told GO.  The greeter's input
 * devices wait until the session is gone (sessiond_session_run).  main()
 * then carries on with that greeter (sessiond_greeter_run adopts it).
 */
static void
session_logout(
	struct sessiond *daemon,
	int control)
{
	char line[SESSIOND_LINE_MAX];
	long long deadline;
	long long left;
	ssize_t count;
	int released;
	int got;
	int match;
	int error;

	/* A second Log Out of a session already leaving starts no second greeter. */
	if (daemon->greeter_pid > 0)
		return;

	/* The seat's requests wait from here until the session is gone. */
	sessiond_log("SESSIOND HANDOFF logout at_ms=%lld", sessiond_milliseconds());
	sessiond_seat_wait(1);

	/* The greeter, given the seat, until it is ready for the display. */
	error = sessiond_greeter_prepare(daemon);

	/* The session gives the display back, within one bound. */
	count = write(control, "QUIT\n", 5U);
	released = 0;
	deadline = sessiond_milliseconds() + SESSION_RELEASE_MS;
	while (count == 5 && !released) {
		left = deadline - sessiond_milliseconds();
		if (left <= 0)
			break;
		got = sessiond_read_line(control, line, sizeof(line), (int)left);
		if (got <= 0)
			break;
		match = strcmp(line, "RELEASED");
		if (match == 0)
			released = 1;
	}

	/* What came of it. */
	sessiond_log("SESSIOND HANDOFF session released=%d at_ms=%lld", released, sessiond_milliseconds());

	/* The greeter takes it. */
	if (error == 0)
		sessiond_greeter_go(daemon);
}

/* Makes the user's runtime directory: 0700, the user's, and a directory (not a link someone left). */
static int
session_runtime(
	struct sessiond_account *account,
	char *directory,
	size_t size)
{
	const char *step;
	int error;

	/* The directory, by the rule every session's shares (runtime-dir.c). */
	error = session_runtime_prepare(SESSION_RUNTIME_ROOT, account->passwd.pw_uid, account->passwd.pw_gid, directory, size, &step);
	if (error != 0) {
		sessiond_log("SESSIOND SESSION runtime=%s step=\"%s\" errno=%d", directory, step, error);
		syslog(LOG_ERR, "no session for %s: the runtime directory %s: %s: %s", account->passwd.pw_name, directory, step, strerror(error));
		return error;
	}

	/* Succeeded: the directory is ready. */
	return 0;
}

/*
 * Makes the home directory of an account that has none yet:
 * an image can name a person's account (the default user) but
 * cannot give a directory to its owner, so the first login makes it, 0700
 * and the user's.  Anything already at the path is left as it is, and a
 * home outside a root-owned directory that only root may write is not
 * made.  A failure leaves the session in / (session_child).
 */
static void
session_home(
	struct sessiond_account *account)
{
	struct stat status;
	char parent[256];
	char *slash;
	size_t length;
	int descriptor;
	int error;

	/* Only an absolute path below the root, which fits. */
	if (account->passwd.pw_dir == NULL || account->passwd.pw_dir[0] != '/')
		return;
	if (account->passwd.pw_dir[1] == '\0')
		return;
	length = strlen(account->passwd.pw_dir);
	if (length >= sizeof(parent))
		return;

	/* Something already there is the account's home, or not for sessiond to replace. */
	error = lstat(account->passwd.pw_dir, &status);
	if (error == 0)
		return;
	if (errno != ENOENT)
		return;

	/* The directory it goes in: root's, a directory, and writable by root alone (no one can swap the path). */
	snprintf(parent, sizeof(parent), "%s", account->passwd.pw_dir);
	slash = strrchr(parent, '/');
	if (slash == parent) {
		parent[1] = '\0';
	} else {
		*slash = '\0';
	}

	/* What is there now. */
	error = lstat(parent, &status);
	if (error != 0)
		return;

	/* A link or a file in its place is refused. */
	if ((status.st_mode & S_IFMT) != S_IFDIR) {
		sessiond_log("SESSIOND SESSION home=%s parent not a directory", account->passwd.pw_dir);
		return;
	}

	/* So is a directory someone else owns or may write. */
	if (status.st_uid != 0 || (status.st_mode & (S_IWGRP | S_IWOTH)) != 0) {
		sessiond_log("SESSIOND SESSION home=%s parent not root's", account->passwd.pw_dir);
		return;
	}

	/* The directory, private to its user. */
	error = mkdir(account->passwd.pw_dir, 0700);
	if (error != 0) {
		sessiond_log("SESSIOND SESSION home=%s errno=%d", account->passwd.pw_dir, errno);
		return;
	}

	/* The directory just made, opened (not a path that could be followed elsewhere). */
	descriptor = open(account->passwd.pw_dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
	if (descriptor < 0) {
		sessiond_log("SESSIOND SESSION home=%s open errno=%d", account->passwd.pw_dir, errno);
		return;
	}

	/* Given to the user. */
	error = fchown(descriptor, account->passwd.pw_uid, account->passwd.pw_gid);
	(void)close(descriptor);
	if (error != 0) {
		sessiond_log("SESSIOND SESSION home=%s chown errno=%d", account->passwd.pw_dir, errno);
		return;
	}

	/* Succeeded: the home is made and the user's. */
	sessiond_log("SESSIOND SESSION home=%s made uid=%u", account->passwd.pw_dir, (unsigned)account->passwd.pw_uid);
}

/* Removes the session's Wayland socket from its runtime directory. */
static void
session_runtime_clean(
	const char *directory)
{
	char path[96];

	/* The socket and its lock; the log stays for the user to read. */
	snprintf(path, sizeof(path), "%s/wayland-0", directory);
	(void)unlink(path);
	snprintf(path, sizeof(path), "%s/wayland-0.lock", directory);
	(void)unlink(path);
}

/* Becomes the session: the user's ids, the user's environment, then the script. */
static void
session_child(
	struct sessiond *daemon,
	struct sessiond_account *account,
	const char *directory,
	int control,
	int seat)
{
	char *arguments[6];
	char seat_option[24];
	int first_closed;
	int next;
	char *environment[8];
	char home[320];
	char user[96];
	char logname[96];
	char runtime[96];
	char log_path[96];
	int descriptor;
	int error;

	/* Its own session, and the user's groups and ids (the last step as root). */
	(void)setsid();
	error = initgroups(account->passwd.pw_name, account->passwd.pw_gid);
	if (error != 0)
		_exit(126);

	/* The system bar reaches networkd through the group its socket admits. */
	session_network_group();

	/*
	 * Give the session compositor urgent scheduling priority so input
	 * and frame composition are not starved by client threads; apps
	 * spawned by the compositor reset their own nice value to 0.
	 */
	(void)setpriority(PRIO_PROCESS, 0, -10);

	/* The user's ids, which leave root behind. */
	error = setgid(account->passwd.pw_gid);
	if (error != 0)
		_exit(126);
	error = setuid(account->passwd.pw_uid);
	if (error != 0)
		_exit(126);

	/*
	 * Nothing to read, and the output in the runtime directory (opened as
	 * the user).  The log starts empty for each session and is written at
	 * its end: a program of the session before that still writes after the
	 * truncation adds to the end instead of leaving a hole of NUL bytes
	 * (as the compositor's own log).
	 */
	descriptor = open("/dev/null", O_RDONLY);
	if (descriptor >= 0)
		(void)dup2(descriptor, STDIN_FILENO);
	snprintf(log_path, sizeof(log_path), "%s/session.log", directory);
	descriptor = open(log_path, O_WRONLY | O_CREAT | O_TRUNC | O_APPEND, 0600);
	if (descriptor >= 0) {
		(void)dup2(descriptor, STDOUT_FILENO);
		(void)dup2(descriptor, STDERR_FILENO);
	}

	/*
	 * The seat socket is moved above the places the two sockets go first,
	 * so that putting the control socket at descriptor 3 cannot close it.
	 */
	if (seat >= 0)
		seat = fcntl(seat, F_DUPFD, SESSIOND_SEAT_FD + 1);

	/* The socket to sessiond as descriptor 3, the seat socket as 4, and no other descriptor of sessiond's. */
	if (control != SESSIOND_CONTROL_FD)
		(void)dup2(control, SESSIOND_CONTROL_FD);
	first_closed = SESSIOND_CONTROL_FD + 1;
	if (seat >= 0) {
		(void)dup2(seat, SESSIOND_SEAT_FD);
		first_closed = SESSIOND_SEAT_FD + 1;
	}

	/* Nothing above them. */
	for (descriptor = first_closed; descriptor < 256; descriptor++)
		(void)close(descriptor);

	/* The home directory, or / when it cannot be entered. */
	error = chdir(account->passwd.pw_dir);
	if (error != 0)
		(void)chdir("/");

	/* The environment login gives a shell, and the runtime directory. */
	snprintf(home, sizeof(home), "HOME=%s", account->passwd.pw_dir);
	snprintf(user, sizeof(user), "USER=%s", account->passwd.pw_name);
	snprintf(logname, sizeof(logname), "LOGNAME=%s", account->passwd.pw_name);
	snprintf(runtime, sizeof(runtime), "XDG_RUNTIME_DIR=%s", directory);
	environment[0] = home;
	environment[1] = user;
	environment[2] = logname;
	environment[3] = account->passwd.pw_uid == 0 ? SESSION_PATH_ROOT : SESSION_PATH_USER;
	environment[4] = "SHELL=/bin/sh";
	environment[5] = runtime;
	environment[6] = NULL;

	/*
	 * The session script, told the descriptors and whether it starts
	 * locked (it hands its arguments to the compositor); only a failed
	 * exec comes back.
	 */
	arguments[0] = "sh";
	arguments[1] = (char *)daemon->session;
	arguments[2] = "--control-fd=3";
	next = 3;
	if (seat >= 0) {
		snprintf(seat_option, sizeof(seat_option), "--seat-fd=%d", SESSIOND_SEAT_FD);
		arguments[next] = seat_option;
		next++;
	}

	/* The lock screen first, when the session that crashed showed it. */
	if (daemon->session_start_locked) {
		arguments[next] = "--locked";
		next++;
	}

	/* The end of the list. */
	arguments[next] = NULL;
	(void)execve("/bin/sh", arguments, environment);
	_exit(127);
}

/* Adds the group networkd's socket admits to the groups initgroups gave the session. */
static void
session_network_group(
	void)
{
	gid_t groups[SESSION_GROUPS_MAX];
	struct group *network;
	int count;
	int index;
	int error;

	/* The group, which a system without networkd may not have. */
	network = getgrnam(SESSION_NETWORK_GROUP);
	if (network == NULL)
		return;

	/* The groups the user has now, with room for one more. */
	count = getgroups(SESSION_GROUPS_MAX - 1, groups);
	if (count < 0) {
		syslog(LOG_WARNING, "the session's groups could not be read: %s", strerror(errno));
		return;
	}

	/* A user who is a member already keeps the list as it is. */
	for (index = 0; index < count; index++) {
		if (groups[index] == network->gr_gid)
			return;
	}

	/*
	 * The group joins the list.  A failure leaves the session without the
	 * network menu, not without a login.
	 */
	groups[count] = network->gr_gid;
	error = setgroups((size_t)count + 1U, groups);
	if (error != 0)
		syslog(LOG_WARNING, "the session could not join the group %s: %s", SESSION_NETWORK_GROUP, strerror(errno));
}

/*
 * Tells networkd that the session opened, again and again until networkd
 * answers, without waiting for it.
 *
 * A child starts a grandchild, the worker, and ends at once, so sessiond
 * reaps the child now and the worker is init's.  sessiond is root, which
 * networkd lets name the session's account.
 *
 * networkd may not run yet: after an automatic login at boot it starts
 * later than the session.  The worker therefore tries again, with growing
 * pauses, for SESSION_NETWORK_RETRY_SECONDS.  Two pipes keep the opening
 * and the closing in order.  sessiond holds the writing end of *stop for the
 * session's life; closing it tells the worker to give up.  The worker holds
 * the writing end of *done; its end tells the closing that no opening can
 * reach networkd any more.  Both are -1 when the pipes could not be made.
 */
static void
session_network_open(
	const struct sessiond_account *account,
	int *stop,
	int *done)
{
	struct pollfd entry;
	char uid[16];
	pid_t child;
	pid_t worker;
	time_t start;
	time_t now;
	int stop_pipe[2];
	int done_pipe[2];
	int pause_seconds;
	int tries;
	int told;
	int ready;
	int status;
	int error;

	*stop = -1;
	*done = -1;

	/* The account's number, as the command takes it. */
	(void)snprintf(uid, sizeof(uid), "%u", (unsigned)account->passwd.pw_uid);
	sessiond_log("SESSIOND NETWORK session open uid=%s", uid);

	/* The pipe that stops the tries. */
	error = pipe2(stop_pipe, O_CLOEXEC);
	if (error != 0) {
		sessiond_log("SESSIOND NETWORK pipe errno=%d", errno);
		stop_pipe[0] = -1;
		stop_pipe[1] = -1;
	}

	/* The pipe that tells the closing the tries are over. */
	error = pipe2(done_pipe, O_CLOEXEC);
	if (error != 0) {
		sessiond_log("SESSIOND NETWORK pipe errno=%d", errno);
		done_pipe[0] = -1;
		done_pipe[1] = -1;
	}

	/* The child, which only starts the worker. */
	child = fork();
	if (child < 0) {
		sessiond_log("SESSIOND NETWORK fork errno=%d", errno);
		if (stop_pipe[0] >= 0) {
			(void)close(stop_pipe[0]);
			(void)close(stop_pipe[1]);
		}
		if (done_pipe[0] >= 0) {
			(void)close(done_pipe[0]);
			(void)close(done_pipe[1]);
		}
		return;
	}

	/* The worker tells networkd until it answers; the child ends at once. */
	if (child == 0) {
		worker = fork();
		if (worker != 0)
			_exit(worker < 0 ? 1 : 0);

		/* The worker keeps only the standard streams and its own ends of the pipes. */
		session_network_worker_signals();
		session_network_worker_descriptors(stop_pipe[0], done_pipe[1]);

		/* Tries until networkd answers, the session ends, or the bound passes. */
		start = time(NULL);
		pause_seconds = 1;
		tries = 0;
		for (;;) {
			/* Tells networkd once, and stops when it answered (saying so after a retry). */
			told = session_network_tell("open", uid);
			tries++;
			if (told) {
				if (tries > 1)
					sessiond_log("SESSIOND NETWORK session open uid=%s told after %d tries", uid, tries);
				break;
			}

			/* Gives up after the bound. */
			now = time(NULL);
			if (now - start >= SESSION_NETWORK_RETRY_SECONDS) {
				sessiond_log("SESSIOND NETWORK session open uid=%s not told after %d tries", uid, tries);
				break;
			}

			/* Pauses, and stops at once when the session has ended. */
			entry.fd = stop_pipe[0];
			entry.events = POLLIN;
			entry.revents = 0;
			ready = poll(&entry, 1, pause_seconds * 1000);
			if (ready > 0) {
				sessiond_log("SESSIOND NETWORK session open uid=%s given up: the session ended", uid);
				break;
			}

			/* The next pause is longer, up to the longest. */
			pause_seconds *= 2;
			if (pause_seconds > SESSION_NETWORK_PAUSE_LONGEST)
				pause_seconds = SESSION_NETWORK_PAUSE_LONGEST;
		}

		/* Ending closes the worker's end of the done pipe, which the closing waits for. */
		_exit(0);
	}

	/* sessiond keeps the writing end of the stop pipe and the reading end of the done pipe. */
	if (stop_pipe[0] >= 0)
		(void)close(stop_pipe[0]);
	if (done_pipe[1] >= 0)
		(void)close(done_pipe[1]);
	*stop = stop_pipe[1];
	*done = done_pipe[0];

	/* The child is reaped; the worker is left to init. */
	(void)waitpid(child, &status, 0);
}

/*
 * Tells networkd that the session closed, after the opening was told or
 * given up, without waiting for either.
 *
 * Closing stop ends the opening's tries.  The worker that tells the closing
 * waits for the end of done first, up to SESSION_NETWORK_ORDER_SECONDS, so
 * a late opening cannot reach networkd after the closing and leave the
 * session's networks joinable.  stop and done are closed here.
 */
static void
session_network_close(
	const struct sessiond_account *account,
	int stop,
	int done)
{
	struct pollfd entry;
	char uid[16];
	char byte;
	pid_t child;
	pid_t worker;
	time_t start;
	time_t now;
	ssize_t length;
	int ready;
	int status;

	/* The account's number, as the command takes it. */
	(void)snprintf(uid, sizeof(uid), "%u", (unsigned)account->passwd.pw_uid);
	sessiond_log("SESSIOND NETWORK session close uid=%s", uid);

	/* Ends the opening's tries. */
	if (stop >= 0)
		(void)close(stop);

	/* The child, which only starts the worker. */
	child = fork();
	if (child < 0) {
		sessiond_log("SESSIOND NETWORK fork errno=%d", errno);
		if (done >= 0)
			(void)close(done);
		return;
	}

	/* The worker waits for the opening to be over and tells the closing; the child ends at once. */
	if (child == 0) {
		worker = fork();
		if (worker != 0)
			_exit(worker < 0 ? 1 : 0);

		/* The worker keeps only the standard streams and the done pipe. */
		session_network_worker_signals();
		session_network_worker_descriptors(done, -1);

		/* Waits until no worker of the opening holds the done pipe, within the bound. */
		start = time(NULL);
		for (;;) {
			/* Without the pipe, or after the bound, the closing is told at once. */
			now = time(NULL);
			if (done < 0 || now - start >= SESSION_NETWORK_ORDER_SECONDS)
				break;

			/* Waits a second for the end of the pipe. */
			entry.fd = done;
			entry.events = POLLIN;
			entry.revents = 0;
			ready = poll(&entry, 1, 1000);
			if (ready <= 0)
				continue;

			/* The end of the pipe: the opening is over. */
			length = read(done, &byte, 1);
			if (length <= 0)
				break;
		}

		/* Tells networkd once; a networkd that does not run holds no session. */
		(void)session_network_tell("close", uid);
		_exit(0);
	}

	/* sessiond needs the done pipe no more. */
	if (done >= 0)
		(void)close(done);

	/* The child is reaped; the worker is left to init. */
	(void)waitpid(child, &status, 0);
}

/* Gives a worker the default signal actions instead of sessiond's own. */
static void
session_network_worker_signals(
	void)
{
	(void)signal(SIGTERM, SIG_DFL);
	(void)signal(SIGINT, SIG_DFL);
	(void)signal(SIGCHLD, SIG_DFL);
	(void)signal(SIGPIPE, SIG_DFL);
}

/*
 * Closes every descriptor of a worker but the standard streams and first and
 * second (-1 for none).
 *
 * A worker is a copy of sessiond that does not exec, and lives for minutes:
 * the descriptors it was born with (the session's control socket, the
 * seat's sockets, the stop pipe of sessiond's own loop) must not stay open
 * in it, or their peers would not see them close when sessiond closes them.
 */
static void
session_network_worker_descriptors(
	int first,
	int second)
{
	long limit;
	int descriptor;

	/* Finds how many descriptors a process may have. */
	limit = sysconf(_SC_OPEN_MAX);
	if (limit <= 0 || limit > 65536L)
		limit = 1024L;

	/* Closes every one above the standard streams but the two kept. */
	for (descriptor = 3; descriptor < (int)limit; descriptor++) {
		if (descriptor == first || descriptor == second)
			continue;
		(void)close(descriptor);
	}
}

/*
 * Runs "net wifi session CHANGE UID" once and waits for it.
 *
 * Reports 1 when net said networkd took the change, and 0 when net failed,
 * which is mostly a networkd that does not run yet.
 */
static int
session_network_tell(
	const char *change,
	const char *uid)
{
	char *arguments[6];
	pid_t command;
	pid_t waited;
	int status;

	/* Runs the command in a child; without a child, networkd was not told. */
	command = fork();
	if (command < 0)
		return 0;

	/* The child becomes the command. */
	if (command == 0) {
		arguments[0] = "net";
		arguments[1] = "wifi";
		arguments[2] = "session";
		arguments[3] = (char *)change;
		arguments[4] = (char *)uid;
		arguments[5] = NULL;
		(void)execv(SESSION_NET_COMMAND, arguments);
		_exit(127);
	}

	/* Waits for it, through interruptions; a lost child counts as not told. */
	do {
		waited = waitpid(command, &status, 0);
	} while (waited < 0 && errno == EINTR);
	if (waited != command)
		return 0;

	/* Reports a command that did not succeed. */
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
		return 0;

	/* Succeeded: networkd took the change. */
	return 1;
}

/* Writes the session's utmpx record: logged in, or ended. */
static void
session_record(
	int type,
	pid_t pid,
	const char *user)
{
	struct utmpx record;
	struct timespec now;
	int error;

	/* The seat's line, the session's process, and who. */
	memset(&record, 0, sizeof(record));
	record.ut_type = (short)type;
	record.ut_pid = pid;
	strncpy(record.ut_line, SESSION_LINE, sizeof(record.ut_line) - 1U);
	strncpy(record.ut_id, SESSION_LINE, sizeof(record.ut_id));
	strncpy(record.ut_user, user, sizeof(record.ut_user) - 1U);

	/* When. */
	error = clock_gettime(CLOCK_REALTIME, &now);
	if (error == 0) {
		record.ut_tv.tv_sec = now.tv_sec;
		record.ut_tv.tv_usec = (long)(now.tv_nsec / 1000L);
	}

	/* The record takes the place of the seat's earlier one, which is looked for from the start of the database. */
	setutxent();
	(void)pututxline(&record);
}

/*
 * Keeps the leader and the user of the session that runs, so that a sessiond
 * that starts after this one can end it (sessiond_session_left).  Without the
 * record the session runs all the same.
 */
static void
session_running_write(
	pid_t leader,
	uid_t uid)
{
	char line[64];
	ssize_t written;
	int length;
	int descriptor;

	/* A new record, root's own. */
	descriptor = open(KERN_SESSION_RUNNING, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
	if (descriptor < 0) {
		sessiond_log("SESSIOND SESSION record errno=%d", errno);
		return;
	}

	/* "PID UID" on one line; a record cut short is removed. */
	length = snprintf(line, sizeof(line), "%ld %lu\n", (long)leader, (unsigned long)uid);
	written = write(descriptor, line, (size_t)length);
	(void)close(descriptor);
	if (written != (ssize_t)length) {
		sessiond_log("SESSIOND SESSION record not written");
		(void)unlink(KERN_SESSION_RUNNING);
	}
}

/*
 * Reads the record of a session left running.
 *
 * Returns 0, ENOENT without a record, EINVAL for a record that is not a
 * leader above 1 and a user, or the errno value of one that cannot be read.
 */
static int
session_running_read(
	pid_t *leader,
	uid_t *uid)
{
	char line[64];
	char *end;
	char *next;
	long long leader_value;
	long long uid_value;
	ssize_t length;
	int descriptor;
	int error;

	/* No leader until the record names one. */
	*leader = 0;
	*uid = 0;

	/* The record, when there is one. */
	descriptor = open(KERN_SESSION_RUNNING, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (descriptor < 0)
		return errno;
	length = read(descriptor, line, sizeof(line) - 1U);
	error = errno;
	(void)close(descriptor);
	if (length < 0)
		return error;
	line[length] = '\0';

	/* The leader's ID, then the user's, on one line. */
	errno = 0;
	leader_value = strtoll(line, &end, 10);
	if (end == line || *end != ' ' || errno != 0 || leader_value <= 1 || leader_value > INT32_MAX)
		return EINVAL;
	next = end + 1;
	uid_value = strtoll(next, &end, 10);
	if (end == next || strcmp(end, "\n") != 0 || errno != 0 || uid_value < 0 || uid_value >= (long long)UINT32_MAX)
		return EINVAL;

	/* Succeeded: the record's leader and user. */
	*leader = (pid_t)leader_value;
	*uid = (uid_t)uid_value;
	return 0;
}

/*
 * Tells whether a process still is the leader a session had: it lives, it is
 * the leader of its session and of its process group, and it is the user's.
 */
static int
session_leader_matches(
	pid_t leader,
	uid_t uid)
{
	struct process_info info;
	int descriptor;
	int result;

	/* The process after the one before the leader's ID. */
	descriptor = open("/dev/system", O_RDONLY | O_CLOEXEC);
	if (descriptor < 0)
		return 0;
	memset(&info, 0, sizeof(info));
	info.pid = (int32_t)leader - 1;
	result = ioctl(descriptor, KERN_SYSTEM_GET_PROCESS, &info);
	(void)close(descriptor);
	if (result != 0)
		return 0;

	/* The same ID, as a leader still, and of the same user. */
	if (info.pid != (int32_t)leader || info.session != (int32_t)leader || info.process_group != (int32_t)leader || info.uid != (uint32_t)uid)
		return 0;
	if (info.state == SESSION_PROCESS_ZOMBIE || info.state == SESSION_PROCESS_DEAD)
		return 0;

	/* Succeeded: it is the session's leader. */
	return 1;
}

/*
 * Asks a session left running to end, and kills it when it does not in time
 * (sweep-rules.c).  It is not this process's child, so its end is looked for
 * in the list of processes.
 *
 * Reports 1 when it is gone, 0 when it is not or sessiond is told to stop.
 */
static int
session_leader_end(
	pid_t leader,
	uid_t uid)
{
	struct sessiond_leave leave;
	enum sessiond_leave_step step;
	int left;

	/* The leader and its group, asked. */
	(void)kill(-leader, SIGTERM);
	(void)kill(leader, SIGTERM);
	memset(&leave, 0, sizeof(leave));
	sessiond_leave_ask(&leave, sessiond_milliseconds());

	/* Looked at again every step; a KILL goes only to a process just seen to be the leader still. */
	for (;;) {
		if (sessiond_stopping)
			return 0;
		left = session_leader_matches(leader, uid);
		if (!left)
			break;
		step = sessiond_leave_step(&leave, sessiond_milliseconds());
		if (step == SESSIOND_LEAVE_GIVE_UP)
			return 0;
		if (step == SESSIOND_LEAVE_KILL) {
			sessiond_log("SESSIOND SESSION left-over kill pid=%ld", (long)leader);
			(void)kill(-leader, SIGKILL);
			(void)kill(leader, SIGKILL);
		}
		session_sweep_pause(NULL, SESSIOND_SWEEP_STEP_MS);
	}

	/* Succeeded: it has ended. */
	return 1;
}

/*
 * Ends what is left of a session: its process group, then every process of
 * the user.
 *
 * Reports 0 when a process of the user could not be confirmed gone, and 1
 * otherwise (root's processes are the system's and are not looked for).
 */
static int
session_sweep(
	struct sessiond_account *account,
	pid_t leader)
{
	int gone;

	/* The session's process group (the script's children that stayed in it). */
	(void)kill(-leader, SIGTERM);

	/* Root's processes are the system's: only an ordinary user's all go. */
	if (account->passwd.pw_uid == 0)
		return 1;

	/* The user's other processes (applications started in their own sessions), asked, then made to go. */
	gone = session_sweep_user(account->passwd.pw_uid, leader);
	(void)kill(-leader, SIGKILL);

	/* Processes that could not be confirmed gone are written down, and the input nodes stay root's. */
	if (!gone) {
		session_left(account->passwd.pw_uid);
		sessiond_seat_keep_closed();
		return 0;
	}

	/* Succeeded: none of the user's processes is left. */
	return 1;
}

/* What the sweep of a user's processes knows: the session's process group (0: none). */
struct session_sweep_state {
	pid_t leader;
};

/*
 * Asks every process of a user to end and kills those that stay, from a
 * child that has become that user (sweep-rules.c decides how long to wait).
 * The child runs as the user, so its word alone is not taken: when it says
 * that none is left, root counts the user's processes too.  The child runs
 * again when it does not say so or root still counts one; a sessiond that
 * is stopping runs it once, and gives both the processes and it less time.
 *
 * Reports 1 when a child and the count agreed that none is left, 0 when they
 * never did.
 */
static int
session_sweep_user(
	uid_t uid,
	pid_t leader)
{
	long long ask_ms;
	long long limit_ms;
	pid_t child;
	unsigned attempt;
	int count;
	int gone;

	/* The first run asks the processes to end; a later one kills at once; a run that says none is left is the last. */
	gone = 0;
	for (attempt = 0U; attempt < SESSION_SWEEP_TRIES && !gone; attempt++) {
		ask_ms = SESSIOND_SWEEP_LIMIT_MS;
		limit_ms = SESSION_SWEEP_WAIT_MS;
		if (attempt > 0U) {
			ask_ms = 0;
			limit_ms = SESSION_SWEEP_KILL_WAIT_MS;
		}

		/* A stopping sessiond has time for one short run only. */
		if (sessiond_stopping) {
			if (attempt > 0U)
				break;
			ask_ms = SESSION_STOP_ASK_MS;
			limit_ms = SESSION_STOP_SWEEP_MS;
		}

		/* A run that could not be started counts as one. */
		child = session_sweep_start(uid, leader, ask_ms);
		if (child < 0) {
			sessiond_log("SESSIOND SESSION sweep fork errno=%d", errno);
			continue;
		}

		/* A run that does not say that none is left does not count. */
		gone = session_sweep_collect(child, limit_ms);
		if (!gone)
			continue;

		/* Root looks too: a process left, or a list that cannot be read, is not taken as gone. */
		count = session_user_count(uid);
		if (count != 0) {
			sessiond_log("SESSIOND SESSION sweep not confirmed uid=%u count=%d", (unsigned)uid, count);
			gone = 0;
		}
	}

	/* None of the runs could say so. */
	if (!gone)
		return 0;

	/* Succeeded: none of the user's processes is left. */
	return 1;
}

/* Starts the child that ends the user's processes; reports its process, or -1 when it could not be started. */
static pid_t
session_sweep_start(
	uid_t uid,
	pid_t leader,
	long long ask_ms)
{
	struct sessiond_sweep_ops ops;
	struct session_sweep_state state;
	pid_t child;
	int gone;
	int error;

	/*
	 * kill(-1) as the user reaches exactly the user's other processes: the
	 * kernel's kill(-1) leaves out the sender, init and the kernel, so the
	 * child that sends it is never among those it looks for (signal.c,
	 * signal_kill_all_selects).  The child ignores SIGTERM and SIGINT, so
	 * that a signal that reaches it all the same does not run sessiond's
	 * handlers, which it inherits.
	 */
	child = fork();
	if (child != 0)
		return child;

	/* The child becomes the user and ends the user's processes. */
	(void)signal(SIGTERM, SIG_IGN);
	(void)signal(SIGINT, SIG_IGN);
	error = setuid(uid);
	if (error != 0)
		_exit(126);
	state.leader = leader;
	ops.send = session_sweep_send;
	ops.remains = session_sweep_remains;
	ops.pause = session_sweep_pause;
	ops.now = session_sweep_now;
	gone = sessiond_sweep_run(&ops, &state, ask_ms);

	/* Exits 0 only when none is left. */
	if (!gone)
		_exit(1);
	_exit(0);
}

/*
 * Waits for a sweep child within the limit, killing one that does not end.
 *
 * Reports 1 only when the child ended by itself and said that none is left:
 * it runs as the user, so nothing else it does is taken as that.
 */
static int
session_sweep_collect(
	pid_t child,
	long long limit_ms)
{
	int status;
	int ended;

	/* A child that does not end in time is killed, and collected if it can be. */
	ended = session_sweep_wait(child, limit_ms, &status);
	if (!ended) {
		sessiond_log("SESSIOND SESSION sweep killed pid=%ld", (long)child);
		(void)kill(child, SIGKILL);
		(void)session_sweep_wait(child, SESSION_SWEEP_REAP_MS, &status);
		return 0;
	}

	/* A child that was killed, or that says that some are left, does not count. */
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
		return 0;

	/* Succeeded: none is left. */
	return 1;
}

/* Waits for a child for at most a number of milliseconds; reports 1 when it was collected. */
static int
session_sweep_wait(
	pid_t child,
	long long limit_ms,
	int *status)
{
	long long deadline;
	long long now_ms;
	pid_t waited;

	/* Looks again every step, until it is collected or the limit has passed. */
	deadline = sessiond_milliseconds() + limit_ms;
	for (;;) {
		waited = waitpid(child, status, WNOHANG);
		if (waited == child)
			break;
		if (waited < 0 && errno != EINTR)
			return 0;
		now_ms = sessiond_milliseconds();
		if (now_ms >= deadline)
			return 0;
		session_sweep_pause(NULL, SESSIOND_SWEEP_STEP_MS);
	}

	/* Succeeded: the child was collected. */
	return 1;
}

/* Writes down the processes of a user that could not be confirmed gone, and how many are left. */
static void
session_left(
	uid_t uid)
{
	int count;

	/* The kernel's list of processes, read as root: the child that swept is not asked. */
	count = session_user_count(uid);
	if (count < 0) {
		sessiond_log("SESSIOND SESSION left uid=%u count=unknown", (unsigned)uid);
		syslog(LOG_ERR, "processes of uid %u could not be confirmed gone (they could not be counted)", (unsigned)uid);
		return;
	}

	/* The count, which only informs. */
	sessiond_log("SESSIOND SESSION left uid=%u count=%d", (unsigned)uid, count);
	syslog(LOG_ERR, "processes of uid %u could not be confirmed gone (%d left)", (unsigned)uid, count);
}

/*
 * Counts the live processes of a user as the kernel lists them (a process
 * that has ended and only waits to be collected is not one).
 *
 * Reports the count, or -1 when they could not be listed.
 */
static int
session_user_count(
	uid_t uid)
{
	struct process_info info;
	int descriptor;
	int32_t after;
	int result;
	int count;

	/* The system's device lists the processes. */
	descriptor = open("/dev/system", O_RDONLY | O_CLOEXEC);
	if (descriptor < 0)
		return -1;

	/* Each process after the one before, in the order of their IDs, until there is none. */
	count = 0;
	after = 0;
	for (;;) {
		memset(&info, 0, sizeof(info));
		info.pid = after;
		result = ioctl(descriptor, KERN_SYSTEM_GET_PROCESS, &info);
		if (result != 0 && errno == ENOENT)
			break;
		if (result != 0 || info.pid <= after) {
			count = -1;
			break;
		}

		/* The next one is asked after this one. */
		after = info.pid;
		if (info.uid == (uint32_t)uid && info.state != SESSION_PROCESS_ZOMBIE && info.state != SESSION_PROCESS_DEAD)
			count++;
	}

	/* The device is done with. */
	(void)close(descriptor);

	/* Succeeded: reports the count, or that the list broke off. */
	return count;
}

/* Sends a signal to every process of the user, from the child. */
static void
session_sweep_send(
	void *context,
	int signal_number)
{
	(void)context;
	(void)kill(-1, signal_number);
}

/*
 * Tells whether a process of the user is left, from the child: kill(-1, 0)
 * sends nothing and succeeds only when it found a process of the user it
 * may signal.  The kernel's kill(-1) reports ESRCH when no process is left
 * to select, and EPERM when the ones left (root's daemons, always there)
 * are not the user's to signal, so only success means one is left.  The
 * session's process group is looked at too, for what the script left in it.
 */
static int
session_sweep_remains(
	void *context)
{
	struct session_sweep_state *state;
	int error;

	/* The user's processes. */
	state = context;
	error = kill(-1, 0);
	if (error == 0)
		return 1;

	/* The session's process group, when there is one to look at. */
	if (state->leader > 1) {
		error = kill(-state->leader, 0);
		if (error == 0)
			return 1;
	}

	/* None is left. */
	return 0;
}

/* Waits for a number of milliseconds, from the child. */
static void
session_sweep_pause(
	void *context,
	long long milliseconds)
{
	struct timespec span;

	(void)context;
	span.tv_sec = (time_t)(milliseconds / 1000LL);
	span.tv_nsec = (long)((milliseconds % 1000LL) * 1000000LL);
	(void)nanosleep(&span, NULL);
}

/* Reads the monotonic clock in milliseconds, from the child. */
static long long
session_sweep_now(
	void *context)
{
	struct timespec now;
	int error;

	(void)context;
	error = clock_gettime(CLOCK_MONOTONIC, &now);
	if (error != 0)
		return 0;
	return (long long)now.tv_sec * 1000LL + (long long)(now.tv_nsec / 1000000L);
}
