/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * sessiond, the graphical login's session manager.
 *
 * init starts it as the service "greeter" in place of the console's getty.
 * It is small and runs as root: it gives the display and the input devices
 * to the seat's user, starts the greeter (the compositor --greeter) as the
 * unprivileged _greeter account, checks the passwords the greeter sends it,
 * starts the user's session (/etc/keiland/session) as the user, and starts
 * the greeter again when the session ends.  It draws nothing and reads no
 * image or font.
 *
 * It keeps to the console when the boot parameters do not ask for the
 * graphical login (login=graphical), when there is no greeter or no display,
 * and when the graphical login fails to start (fallback-rules.c says what a
 * failure is): after six failures in a row, the waits between the tries
 * growing from 1 to 16 seconds (a GPU that a crashed compositor left behind
 * may take a while to be usable again), or once failures in a row have kept
 * the screen for a minute and a half.  The automatic login's session at boot
 * that does not take the display within a minute is ended and is the first of
 * them.  sessiond then exits 0, and init starts the console's getty that the
 * greeter service replaces.  When the graphical login was asked for, it first
 * gives the screen back to the text console through /dev/system: the kernel's
 * messages go to the console again, as with kmsg=console, the boot logo goes,
 * and a line on the console says why the console's login came.  A GPU driver
 * may publish the display (/dev/gpu0) a moment after init has started the
 * services; while the kernel reports a GPU device still attaching
 * (hw.gpu.attaching), sessiond waits for the display for a bounded time.
 *
 * A user's session that crashes is not a new login: the same user's
 * session starts again at once, without the login screen, and with the
 * lock screen when it showed it (session.c); the third crash within two
 * minutes brings the login screen (fallback-rules.c).
 */

#include "sessiond.h"
#include "fallback-rules.h"
#include "../../base/common/account.h"
#include "userland/base/service/service-config.h"

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <poll.h>
#include <shadow.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <syslog.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <uapi/system.h>

/* The wait before the second try, in seconds, doubled for each failure after it up to the longest. */
#define MAIN_RETRY_FIRST	1U
#define MAIN_RETRY_LONGEST	16U

/* The log sessiond writes its lines to. */
#define MAIN_LOG_PATH		"/var/log/sessiond.log"

/* The boot parameter that chooses the graphical login, as the kernel reports it. */
#define MAIN_LOGIN_SYSCTL	"kern.boot.login"

/* The display device the greeter draws on. */
#define MAIN_DISPLAY_PATH	"/dev/gpu0"

/* The device that gives the screen back to the text console, and the console the line about it is written on. */
#define MAIN_SYSTEM_PATH	"/dev/system"
#define MAIN_CONSOLE_PATH	"/dev/console"

/* The line the kernel names the system with, and the boot parameter that hides the text console. */
#define MAIN_BANNER_SYSCTL	"kern.banner"
#define MAIN_KMSG_SYSCTL	"kern.boot.kmsg"

/* The most bytes of that line, with its NUL. */
#define MAIN_BANNER_MAX		160U

/* How long, in milliseconds, the line stays on the text console before the first desktop of a boot. */
#define MAIN_BANNER_WAIT_MS	1000LL

/* Ctrl-C, which asks for the console's login while the line is there. */
#define MAIN_INTERRUPT_BYTE	0x03

/* The kernel's count of GPU devices whose node is still on its way. */
#define MAIN_GPU_ATTACHING_SYSCTL	"hw.gpu.attaching"

/*
 * How long, in milliseconds, sessiond waits for a display that a GPU driver
 * is still attaching.  A driver that loads its firmware from the root file
 * system after a cold power-on can take a minute (the RTX's GSP firmware),
 * so the wait is long; it ends at once when no GPU device is attaching.
 */
#define MAIN_DISPLAY_WAIT_MS	120000LL

/* How long, in nanoseconds, sessiond pauses before it looks for the display again. */
#define MAIN_DISPLAY_POLL_NS	100000000L

/*
 * How long, in milliseconds, the probe of the GPU (an open that may reset
 * a failed GPU, a few seconds) may take before it is ended, and the
 * answer that says the probe itself did not work (no account, no fork, a
 * start that failed, too long): the console's.
 */
#define MAIN_GPU_PROBE_LIMIT_MS	30000LL
#define MAIN_GPU_PROBE_FAILED	(-1)

/* The probe child's exit code when it could not become the greeter's account. */
#define MAIN_GPU_PROBE_NOACCOUNT	255

/* The file naming the account logged in by itself at boot (user decision); without it, the greeter. */
#define MAIN_AUTOLOGIN_PATH	"/etc/keiland/autologin"

/* The room of the automatic login's shadow entry. */
#define MAIN_SHADOW_BUFFER	1024U

/* Set by SIGTERM and SIGINT: sessiond ends its greeter or session and stops. */
volatile sig_atomic_t sessiond_stopping;

/*
 * The pipe SIGTERM and SIGINT write one byte to, so a loop that waits in
 * poll without a time limit wakes for them: [0] is polled, [1] written by
 * main_stop.  Both -1 while there is none (the loops then keep a bound on
 * their wait).  Made before the handlers and kept until sessiond ends.
 */
static int main_stop_pipe[2] = { -1, -1 };

/*
 * sessiond's own process ID, set before the stop handlers are installed.
 * A child forked to do one thing (send a signal as the user, start a
 * helper) inherits the handlers until it execs; a SIGTERM that reaches
 * such a child (another sweep of the user's processes, or a kernel whose
 * kill(-1) reaches the sender too) must not write to the stop pipe it
 * shares with sessiond, or the byte stays there unread and the session
 * loop's poll never waits again.
 */
static pid_t main_pid;

/*
 * Set once the mark that a desktop has taken the display is left.  Only the
 * first desktop of the boot is what init waits for; it is never cleared.
 */
static int main_desktop_marked;

static unsigned main_retry_delay(unsigned failures);
static int main_options(struct sessiond *daemon, int count, char **arguments, int *graphical, int *console);
static int main_boot_graphical(void);
static int main_ready(struct sessiond *daemon);
static int main_wait_display(void);
static unsigned main_gpu_attaching(void);
static void main_stop(int signal_number);
static void main_open_log(void);
static int main_autologin_turn(void);
static int main_autologin(struct sessiond_account *account);
static int main_autologin_allowed(const char *name);
static void main_console_back(const char *reason);
static void main_desktop_mark(const char *why);
static int main_session(struct sessiond *daemon, struct sessiond_account *account);

/* What the console's due judgment does when the GPU may be waited for (main_gpu_decide). */
enum main_gpu {
	MAIN_GPU_CONSOLE,
	MAIN_GPU_GREETER,
	MAIN_GPU_STOP
};

static enum main_gpu main_gpu_decide(unsigned recoveries);
static int main_gpu_probe(void);
static int main_probe_open(const char *path, int flags);
static int main_stop_wait(long long milliseconds);
static int main_boot_banner(void);
static int main_wait_interrupt(int console, long long milliseconds);
static int main_read_line(int descriptor, char *line, size_t size, int timeout_ms, int serve_seat);

/*
 * Runs the session manager until it is stopped or gives the console back.
 */
int
main(
	int count,
	char **arguments)
{
	struct sessiond daemon;
	struct sessiond_account account;
	enum sessiond_greeter_end end;
	struct sigaction action;
	struct sessiond_streak streak;
	enum main_gpu gpu;
	long long autologin_ms;
	long long attempt_ms;
	long long elapsed_ms;
	unsigned recoveries;
	unsigned delay;
	int due;
	int took;
	int graphical;
	int console;
	uid_t uid;
	int error;
	int ready;
	int interrupted;

	/* Only root can give devices away and start sessions as other users. */
	uid = geteuid();
	if (uid != 0) {
		fprintf(stderr, "sessiond: must be run as root\n");
		return 1;
	}

	/* Reads the options. */
	memset(&daemon, 0, sizeof(daemon));
	daemon.greeter = SESSIOND_GREETER;
	daemon.session = SESSIOND_SESSION;
	daemon.greeter_socket = -1;
	graphical = 0;
	console = 0;
	error = main_options(&daemon, count, arguments, &graphical, &console);
	if (error != 0) {
		fprintf(stderr, "usage: sessiond [--graphical | --console] [--greeter=/path] [--session=/path]\n");
		return 2;
	}

	/* The log, and the security log for logins. */
	main_open_log();
	openlog("sessiond", LOG_PID, LOG_AUTH);

	/* Nothing of the graphical login is on the display yet: a mark an earlier run left goes. */
	sessiond_login_gone(NULL);

	/* The boot parameters choose the console login unless an option says which. */
	if (!graphical && !console)
		graphical = main_boot_graphical();

	/* The console login: init starts the console's getty when this exits. */
	if (!graphical || console) {
		sessiond_log("SESSIOND CONSOLE reason=boot-parameters");
		return 0;
	}

	/* Without a greeter or a display there is no graphical login either: the console takes the screen back. */
	ready = main_ready(&daemon);
	if (!ready) {
		sessiond_seat_restore();
		main_console_back("there is no greeter or no display");
		return 0;
	}

	/* SIGTERM and SIGINT end the greeter or the session and then sessiond, waking the loops' polls. */
	main_pid = getpid();
	error = pipe2(main_stop_pipe, O_CLOEXEC | O_NONBLOCK);
	if (error != 0) {
		sessiond_log("SESSIOND STOP pipe errno=%d", errno);
		main_stop_pipe[0] = -1;
		main_stop_pipe[1] = -1;
	}
	memset(&action, 0, sizeof(action));
	action.sa_handler = main_stop;
	sigemptyset(&action.sa_mask);
	(void)sigaction(SIGTERM, &action, NULL);
	(void)sigaction(SIGINT, &action, NULL);

	/* A client of the session writing to a closed pipe must not stop sessiond. */
	(void)signal(SIGPIPE, SIG_IGN);

	/* A device plugged in later is the seat's user's at once. */
	sessiond_seat_events_open();

	/* The greeter, then a session for each login, until stopped. */
	sessiond_log("SESSIOND START greeter=%s session=%s pid=%ld", daemon.greeter, daemon.session, (long)getpid());
	sessiond_streak_clear(&streak);
	recoveries = 0U;

	/* A session a sessiond before this one left running holds the display: it ends first. */
	sessiond_session_left();

	/* The system names itself on the text console before the first desktop of the boot. */
	interrupted = main_boot_banner();

	/* Ctrl-C under the line: no desktop, and init starts the console's getty when this exits. */
	if (interrupted) {
		sessiond_log("SESSIOND CONSOLE reason=interrupt");
		main_desktop_mark("refused");
		sessiond_seat_restore();
		return 0;
	}

	/* The account /etc/keiland/autologin names is logged in once in a boot; its Log Out, or a sessiond started again, brings the greeter. */
	memset(&account, 0, sizeof(account));
	error = main_autologin_turn();
	if (error == 0)
		error = main_autologin(&account);
	if (error == 0 && !sessiond_stopping) {
		sessiond_log("SESSIOND AUTOLOGIN user=%s", account.passwd.pw_name);
		syslog(LOG_NOTICE, "automatic login of %s", account.passwd.pw_name);
		autologin_ms = sessiond_milliseconds();
		daemon.session_bounded = 1;
		error = main_session(&daemon, &account);
		daemon.session_bounded = 0;
		memset(&account, 0, sizeof(account));

		/* A login none of whose sessions took the display is the first failure to start in a row. */
		took = error == 0;
		sessiond_streak_autologin(&streak, took, error, autologin_ms);
		if (streak.failures != 0U) {
			sessiond_log("SESSIOND AUTOLOGIN failed errno=%d", error);

			/* The desktop is not coming soon: what init holds back for it need not wait any longer. */
			main_desktop_mark("failed");
		}
	}
	while (!sessiond_stopping) {
		/* A greeter, its start noted for the time failures in a row keep the screen. */
		attempt_ms = sessiond_milliseconds();
		end = sessiond_greeter_run(&daemon, &account);

		/* But for a login, the greeter has left the display. */
		if (end != SESSIOND_GREETER_LOGIN)
			sessiond_login_gone(NULL);

		/* sessiond is being stopped. */
		if (end == SESSIOND_GREETER_STOP)
			break;

		/* A greeter that took the display shows the GPU is usable: a recovery is not counted against the next failure. */
		if (sessiond_greeter_last_ready())
			recoveries = 0U;

		/* A greeter that failed to start: after enough in a row (fallback-rules.c) the console's login takes over. */
		if (end == SESSIOND_GREETER_FAILED) {
			/* The desktop is not coming soon (no display, a GPU still starting): init need not hold the rest for it. */
			main_desktop_mark("failed");

			/* Enough of them, by count or by time, gives the screen back to the console. */
			due = sessiond_streak_greeter_failed(&streak, attempt_ms, sessiond_milliseconds(), &elapsed_ms);
			if (due) {
				/* Failing for want of a GPU that is failed and held: the console could not show itself, so the GPU is waited for. */
				gpu = main_gpu_decide(recoveries);
				if (gpu == MAIN_GPU_STOP)
					break;
				if (gpu == MAIN_GPU_GREETER) {
					recoveries++;
					sessiond_streak_clear(&streak);
					continue;
				}

				sessiond_log("SESSIOND CONSOLE reason=greeter-failed failures=%u streak_ms=%lld", streak.failures, elapsed_ms);
				syslog(LOG_ERR, "the greeter failed %u times; the console login takes over", streak.failures);
				sessiond_seat_restore();
				if (sessiond_reason_no_gpu(sessiond_greeter_last_reason()))
					main_console_back("the graphical login failed to start: no GPU could be opened");
				else
					main_console_back("the graphical login failed to start");
				return 0;
			}

			/* Another try after a wait that grows with the failures (the GPU may still be recovering). */
			delay = main_retry_delay(streak.failures);
			sessiond_log("SESSIOND GREETER retry failures=%u delay=%u", streak.failures, delay);
			sleep(delay);
			continue;
		}

		/* A greeter that ended by itself is started again. */
		sessiond_streak_clear(&streak);
		if (end == SESSIOND_GREETER_ENDED)
			continue;

		/* A login: the user's session (the greeter left on the screen goes once it is ready), and the greeter again when it ends. */
		(void)main_session(&daemon, &account);
		memset(&account, 0, sizeof(account));
	}

	/* Stopped: the devices go back to root first, within init's grace, then a greeter a Log Out left goes. */
	sessiond_seat_restore();
	sessiond_greeter_finish(&daemon);
	sessiond_login_gone(NULL);
	sessiond_log("SESSIOND STOP");

	/* Succeeded: sessiond ended its greeter or session. */
	return 0;
}

/*
 * Runs a login's session, and starts the same user's session again each
 * time it crashes until the crashes come too often (sessiond_restart_due):
 * with the lock screen when the session that crashed showed it, and with
 * the bound of a session without a greeter behind it (one that does not
 * take the display in time is ended, and the login screen comes).
 * Returns 0 when any session of the login took the display (said READY),
 * else the last sessiond_session_run's error: a session that took the
 * display and crashed too often is not a login that failed to start.
 */
static int
main_session(
	struct sessiond *daemon,
	struct sessiond_account *account)
{
	struct sessiond_crashes crashes;
	int bounded;
	int took;
	int due;
	unsigned pause;
	int error;

	/* A new login starts unlocked, with no crash behind it. */
	took = 0;
	sessiond_crashes_clear(&crashes);
	bounded = daemon->session_bounded;
	daemon->session_start_locked = 0;
	for (;;) {
		error = sessiond_session_run(daemon, account);

		/* A session that ended, or never started, shows nothing (a Log Out's greeter may). */
		sessiond_login_gone(daemon);
		if (daemon->session_ready)
			took = 1;
		if (!daemon->session_crashed || sessiond_stopping)
			break;

		/* Too many crashes: the login screen. */
		due = sessiond_restart_due(&crashes, sessiond_milliseconds());
		if (!due) {
			sessiond_log("SESSIOND SESSION restart refused user=%s crashes=%u", account->passwd.pw_name, SESSIOND_RESTART_CRASHES);
			syslog(LOG_WARNING, "the session of %s crashed %u times; the login screen comes", account->passwd.pw_name, SESSIOND_RESTART_CRASHES);
			break;
		}

		/* The same user's session again, locked when it was. */
		daemon->session_start_locked = daemon->session_locked;
		daemon->session_bounded = 1;
		sessiond_log("SESSIOND SESSION restart user=%s locked=%d crashes=%u at_ms=%lld", account->passwd.pw_name, daemon->session_start_locked, crashes.count,
		    sessiond_milliseconds());
		syslog(LOG_NOTICE, "the session of %s crashed and starts again%s", account->passwd.pw_name, daemon->session_start_locked ? " locked" : "");
		pause = sessiond_restart_pause(daemon->session_ready);
		if (pause != 0U)
			sleep(pause);
	}

	/* The next login starts unlocked, with the caller's bound. */
	daemon->session_start_locked = 0;
	daemon->session_bounded = bounded;
	return took ? 0 : error;
}

/*
 * Writes one line to sessiond's log with the time in front.
 */
void
sessiond_log(
	const char *format,
	...)
{
	char text[SESSIOND_LINE_MAX];
	va_list arguments;

	/* Formats the line. */
	va_start(arguments, format);
	(void)vsnprintf(text, sizeof(text), format, arguments);
	va_end(arguments);

	/* Writes it whole. */
	printf("%lld %s\n", (long long)time(NULL), text);
	fflush(stdout);
}

/*
 * Leaves the marks that the login screen or a desktop has taken the display.
 *
 * The first one of a boot is what init waits for before it starts the
 * services the desktop does not need at once (the network, sound, sshd), so
 * that they do not compete with the desktop's start; a mark that cannot be
 * made only makes init wait its bound.  The other, KERN_LOGIN_SHOWN, is
 * there only while something is on the display (login-mark.c).
 */
void
sessiond_desktop_shown(
	void)
{
	/* The mark, with the word the log has always had for it. */
	main_desktop_mark("shown");

	/* And the one that says something is on the display now. */
	sessiond_login_shown();
}

/*
 * Leaves the mark init waits for, once a boot: when a desktop has taken the
 * display (why is "shown"), or when the first start of the login or of the
 * automatic login's session failed ("failed").  A desktop that failed to
 * start may take many tries or never come (no display, a GPU still starting),
 * and init would otherwise hold the network, sshd and the others back for
 * its whole bound; it waits for the desktop, not for its failures.
 */
static void
main_desktop_mark(
	const char *why)
{
	int descriptor;

	/* Only the first of the boot counts. */
	if (main_desktop_marked)
		return;
	main_desktop_marked = 1;

	/* An empty file is the mark. */
	descriptor = open(KERN_INIT_DESKTOP_SHOWN, O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
	if (descriptor < 0) {
		sessiond_log("SESSIOND DESKTOP mark errno=%d", errno);
		return;
	}

	(void)close(descriptor);
	sessiond_log("SESSIOND DESKTOP %s at_ms=%lld", why, sessiond_milliseconds());
}

/*
 * Reads one line from a descriptor, a byte at a time (nothing after it is
 * taken), waiting at most timeout_ms in all.  Returns 1 with the line (its
 * line end removed; a line too long is cut), 0 when the time ran out, or
 * -1 at the end of the stream or on an error.
 */
int
sessiond_read_line(
	int descriptor,
	char *line,
	size_t size,
	int timeout_ms)
{
	int got;

	/* The line alone; the seat's sockets are not heard meanwhile. */
	got = main_read_line(descriptor, line, size, timeout_ms, 0);

	/* Succeeded: what the read found. */
	return got;
}

/*
 * Reads one line as sessiond_read_line, answering the compositors'
 * requests on the seat sockets (seat.c) while it waits, for a wait in which
 * a compositor asks for its input devices: at a sign in, the session's
 * asks while the greeter still holds the display.
 */
int
sessiond_read_line_serving(
	int descriptor,
	char *line,
	size_t size,
	int timeout_ms)
{
	int got;

	/* The line, and the seat's sockets meanwhile. */
	got = main_read_line(descriptor, line, size, timeout_ms, 1);

	/* Succeeded: what the read found. */
	return got;
}

/* Returns a monotonic time in milliseconds (0 when the clock cannot be read). */
long long
sessiond_milliseconds(
	void)
{
	struct timespec now;
	int error;

	/* The monotonic clock. */
	error = clock_gettime(CLOCK_MONOTONIC, &now);
	if (error != 0)
		return 0;

	/* Succeeded. */
	return (long long)now.tv_sec * 1000LL + (long long)(now.tv_nsec / 1000000L);
}

/*
 * Reports the descriptor that becomes readable once sessiond is asked to
 * stop (and stays so), or -1 when there is none: a loop that polls it
 * needs no time limit to see sessiond_stopping.
 */
int
sessiond_stop_fd(
	void)
{
	/* The pipe's read end, or -1. */
	return main_stop_pipe[0];
}

/* Reads one line as sessiond_read_line does; serve_seat also answers the seat's sockets while it waits. */
static int
main_read_line(
	int descriptor,
	char *line,
	size_t size,
	int timeout_ms,
	int serve_seat)
{
	struct pollfd entries[1 + SESSIOND_SEAT_SOCKETS];
	long long deadline;
	long long left;
	size_t used;
	nfds_t sockets;
	ssize_t count;
	char byte;
	int ready;

	/* Byte after byte until the line ends. */
	deadline = sessiond_milliseconds() + timeout_ms;
	used = 0;
	for (;;) {
		/* The time left. */
		left = deadline - sessiond_milliseconds();
		if (left <= 0)
			return 0;

		/* The line's descriptor, and the seat's sockets when they are answered meanwhile. */
		entries[0].fd = descriptor;
		entries[0].events = POLLIN;
		entries[0].revents = 0;
		sockets = 0;
		if (serve_seat)
			sockets = sessiond_seat_poll_fill(entries + 1, SESSIOND_SEAT_SOCKETS);

		/* A byte, a request of the seat's, or the end of the wait. */
		ready = poll(entries, 1 + sockets, (int)left);
		if (ready < 0 && errno == EINTR)
			continue;
		if (ready < 0)
			return -1;
		if (ready == 0)
			return 0;

		/* The seat's requests are answered. */
		if (serve_seat)
			sessiond_seat_poll_done(entries + 1, sockets);

		/* Nothing on the line yet. */
		if (entries[0].revents == 0)
			continue;
		count = read(descriptor, &byte, 1U);
		if (count < 0 && (errno == EINTR || errno == EAGAIN))
			continue;
		if (count <= 0)
			return -1;

		/* The line ends, or grows while there is room. */
		if (byte == '\n')
			break;
		if (used + 1U < size)
			line[used++] = byte;
	}

	/* Succeeded: a whole line. */
	line[used] = '\0';
	return 1;
}

/* Reads the options: which greeter and session, and whether to go graphical regardless of the boot parameters. */
static int
main_options(
	struct sessiond *daemon,
	int count,
	char **arguments,
	int *graphical,
	int *console)
{
	const char *argument;
	int index;
	int match;

	/* Each option on its own. */
	for (index = 1; index < count; index++) {
		argument = arguments[index];

		/* The graphical login, whatever the boot parameters say (tests). */
		match = strcmp(argument, "--graphical");
		if (match == 0) {
			*graphical = 1;
			continue;
		}

		/* The console login, whatever the boot parameters say. */
		match = strcmp(argument, "--console");
		if (match == 0) {
			*console = 1;
			continue;
		}

		/* Another greeter program (an absolute path). */
		match = strncmp(argument, "--greeter=", 10);
		if (match == 0 && argument[10] == '/') {
			daemon->greeter = argument + 10;
			continue;
		}

		/* Another session script (an absolute path). */
		match = strncmp(argument, "--session=", 10);
		if (match == 0 && argument[10] == '/') {
			daemon->session = argument + 10;
			continue;
		}

		/* Anything else is a mistake. */
		return EINVAL;
	}

	/* Succeeded: every option is understood. */
	return 0;
}

/* Reports whether the boot parameters ask for the graphical login (login=graphical). */
static int
main_boot_graphical(
	void)
{
	char value[32];
	size_t size;
	int error;
	int equal;

	/* Asks the kernel for the login= boot parameter. */
	memset(value, 0, sizeof(value));
	size = sizeof(value) - 1U;
	error = sysctlbyname(MAIN_LOGIN_SYSCTL, value, &size, NULL, 0);
	if (error != 0)
		return 0;

	/* Only login=graphical asks for it; login=console and no parameter do not. */
	equal = strcmp(value, "graphical");
	if (equal != 0)
		return 0;

	/* Succeeded: the boot parameters ask for the graphical login. */
	return 1;
}

/* Reports whether a graphical login can start: the greeter is there, and so is the display. */
static int
main_ready(
	struct sessiond *daemon)
{
	int error;

	/* The greeter program. */
	error = access(daemon->greeter, X_OK);
	if (error != 0) {
		sessiond_log("SESSIOND CONSOLE reason=no-greeter path=%s errno=%d", daemon->greeter, errno);
		return 0;
	}

	/* The display, which a GPU driver still attaching its device publishes shortly. */
	error = main_wait_display();
	if (error != 0) {
		sessiond_log("SESSIOND CONSOLE reason=no-display errno=%d", error);
		return 0;
	}

	/* Succeeded: the greeter can start. */
	return 1;
}

/*
 * Waits for the display while a GPU driver is still attaching a device.
 *
 * The display being there is not enough while a device is attaching, so
 * the greeter finds every node (sessiond_display_next).  A machine where
 * no GPU device is attaching gets its answer at once, so its console
 * login is not delayed.  Returns 0 when the display is there, or the errno
 * of the last look for it.
 */
static int
main_wait_display(
	void)
{
	enum sessiond_display_step step;
	struct stat status;
	struct timespec pause;
	long long start;
	long long waited;
	unsigned attaching;
	unsigned looks;
	int present;
	int error;

	/* Looks until the display is there with no device attaching, none is attaching, or the time is up. */
	start = sessiond_milliseconds();
	looks = 0U;
	for (;;) {
		/* Looks for the display. */
		error = stat(MAIN_DISPLAY_PATH, &status);
		present = error == 0;
		if (!present)
			error = errno;

		/* Decides from the display and the number of devices on their way. */
		attaching = main_gpu_attaching();
		waited = sessiond_milliseconds() - start;
		step = sessiond_display_next(present, attaching, waited, MAIN_DISPLAY_WAIT_MS);
		if (step == SESSIOND_DISPLAY_READY)
			break;

		/*
		 * No GPU device is on its way, so the display will not come.
		 * A node published between the look and the count is taken by
		 * a last look.
		 */
		if (step == SESSIOND_DISPLAY_NONE) {
			error = stat(MAIN_DISPLAY_PATH, &status);
			if (error == 0)
				break;
			return errno;
		}

		/* The wait is bounded: a display that is there is used, else the console is given back. */
		if (step == SESSIOND_DISPLAY_TIMEOUT) {
			sessiond_log("SESSIOND DISPLAY timeout waited_ms=%lld attaching=%u present=%d", waited, attaching, present);
			if (present)
				break;
			return error;
		}

		/* Looks again after a moment. */
		looks++;
		pause.tv_sec = 0;
		pause.tv_nsec = MAIN_DISPLAY_POLL_NS;
		(void)nanosleep(&pause, NULL);
	}

	/* Notes a wait in the log, so the time the GPU took can be read afterwards. */
	if (looks != 0U) {
		waited = sessiond_milliseconds() - start;
		sessiond_log("SESSIOND DISPLAY waited_ms=%lld", waited);
	}

	/* Succeeded: the display is there. */
	return 0;
}

/* Reports how many GPU devices the kernel still has on their way to a node (0 when it cannot tell). */
static unsigned
main_gpu_attaching(
	void)
{
	uint32_t attaching;
	size_t size;
	int error;

	/* Asks the kernel; a kernel without the count never makes sessiond wait. */
	attaching = 0U;
	size = sizeof(attaching);
	error = sysctlbyname(MAIN_GPU_ATTACHING_SYSCTL, &attaching, &size, NULL, 0);
	if (error != 0)
		return 0U;

	/* An answer of another size is not the count. */
	if (size != sizeof(attaching))
		return 0U;

	/* Succeeded: the number of devices still attaching. */
	return (unsigned)attaching;
}

/* Asks the main loop to end the greeter or the session and stop. */
static void
main_stop(
	int signal_number)
{
	char byte;
	ssize_t written;
	pid_t self;
	int saved;

	(void)signal_number;

	/* A forked child that has not exec'd yet is not sessiond: the request is not for it. */
	self = getpid();
	if (self != main_pid)
		return;

	/* The loops see this between their steps. */
	sessiond_stopping = 1;

	/* A loop waiting in poll wakes (the pipe holds one byte at most that matters; a full one is awake already). */
	if (main_stop_pipe[1] < 0)
		return;
	saved = errno;
	byte = 0;
	written = write(main_stop_pipe[1], &byte, 1U);
	(void)written;
	errno = saved;
}

/* Sends sessiond's output to its log (the console has no one reading it). */
static void
main_open_log(
	void)
{
	int descriptor;

	/* The log's directory may not be there yet on a new root. */
	(void)mkdir("/var/log", 0755);

	/* Appends to the log; without one, output stays where it was. */
	descriptor = open(MAIN_LOG_PATH, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0640);
	if (descriptor < 0)
		return;

	/* Standard output and error go to it; the original descriptor is not kept. */
	(void)dup2(descriptor, STDOUT_FILENO);
	(void)dup2(descriptor, STDERR_FILENO);
	(void)close(descriptor);
	setvbuf(stdout, NULL, _IOLBF, 0);
}

/*
 * Takes this boot's one turn of the automatic login.
 *
 * The mark (KERN_AUTOLOGIN_DONE) is made before the login, and also when no
 * account is logged in by itself: whatever ends this sessiond later, the next
 * one of the boot finds it and shows the login screen.  Returns 0 with the
 * turn taken, EINTR when sessiond is being stopped (the turn is left), EEXIST
 * when it was taken before, or the error of a mark that cannot be made, when
 * nobody is logged in by itself either.
 */
static int
main_autologin_turn(
	void)
{
	int descriptor;
	int error;

	/* A sessiond being stopped logs nobody in. */
	if (sessiond_stopping)
		return EINTR;

	/* The mark, which only one sessiond of the boot can make. */
	descriptor = open(KERN_AUTOLOGIN_DONE, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
	if (descriptor < 0) {
		error = errno;
		sessiond_log("SESSIOND AUTOLOGIN no turn errno=%d", error);
		return error;
	}

	/* Succeeded: an empty file is the mark. */
	(void)close(descriptor);
	return 0;
}

/*
 * Looks up the account /etc/keiland/autologin names (its first line) for
 * the login at boot.  Returns 0, or ENOENT when there is no such file or
 * no such account, or the account may not be logged in by itself (root,
 * or a locked or expired account).
 */
static int
main_autologin(
	struct sessiond_account *account)
{
	struct passwd *found;
	char name[64];
	size_t length;
	FILE *file;
	char *line;
	int allowed;
	int error;

	/* The file's first line, without its newline. */
	file = fopen(MAIN_AUTOLOGIN_PATH, "r");
	if (file == NULL)
		return ENOENT;
	line = fgets(name, sizeof(name), file);
	(void)fclose(file);
	if (line == NULL)
		return ENOENT;
	length = strcspn(name, "\r\n \t");
	name[length] = '\0';
	if (length == 0U)
		return ENOENT;

	/* The account by its name. */
	found = NULL;
	error = getpwnam_r(name, &account->passwd, account->buffer, sizeof(account->buffer), &found);
	if (error != 0 || found == NULL) {
		sessiond_log("SESSIOND AUTOLOGIN no account=%s", name);
		return ENOENT;
	}

	/* root is not logged in without a password. */
	if (account->passwd.pw_uid == 0) {
		sessiond_log("SESSIOND AUTOLOGIN refused account=%s uid=0", name);
		return ENOENT;
	}

	/* A locked or expired account gets the greeter. */
	allowed = main_autologin_allowed(name);
	if (!allowed)
		return ENOENT;

	/* Succeeded: the account to log in. */
	return 0;
}

/*
 * Says whether the account the automatic login names may log in without
 * the greeter: its shadow entry is there, not locked ('!' or '*' before
 * the hash; usermod -L, or an account made without a password and not
 * given a PIN or a key), and not expired.  An empty hash is not a lock, nor
 * is *passkey (an account that signs in with a PIN or a key).  A refusal
 * is said in the log.
 */
static int
main_autologin_allowed(
	const char *name)
{
	char buffer[MAIN_SHADOW_BUFFER];
	struct spwd shadow;
	struct spwd *found;
	volatile char *byte;
	enum account_kind kind;
	size_t index;
	long today;
	int allowed;
	int error;

	/* The account's shadow entry. */
	found = NULL;
	error = getspnam_r(name, &shadow, buffer, sizeof(buffer), &found);
	if (error != 0 || found == NULL) {
		sessiond_log("SESSIOND AUTOLOGIN refused account=%s no-shadow", name);
		return 0;
	}

	/* A lock before the hash. */
	kind = account_password_kind(shadow.sp_pwdp, strlen(shadow.sp_pwdp));
	allowed = 1;
	if (kind == ACCOUNT_KIND_LOCKED) {
		sessiond_log("SESSIOND AUTOLOGIN refused account=%s locked", name);
		allowed = 0;
	}

	/* An expiry reached. */
	today = (long)(time(NULL) / 86400);
	if (allowed &&
	    shadow.sp_expire > 0 &&
	    today >= shadow.sp_expire) {
		sessiond_log("SESSIOND AUTOLOGIN refused account=%s expired", name);
		allowed = 0;
	}

	/* The entry's copy holds the hash: it is wiped, byte by byte so that the compiler keeps the writes. */
	byte = buffer;
	for (index = 0; index < sizeof(buffer); index++)
		byte[index] = '\0';

	/* Allowed or not. */
	return allowed;
}

/* Reports the wait before the next greeter after some failures in a row: 1, 2, 4, 8, then 16 seconds. */
static unsigned
main_retry_delay(
	unsigned failures)
{
	unsigned delay;
	unsigned count;

	/* Doubled for each failure after the first, up to the longest. */
	delay = MAIN_RETRY_FIRST;
	for (count = 1; count < failures && delay < MAIN_RETRY_LONGEST; count++)
		delay *= 2U;
	if (delay > MAIN_RETRY_LONGEST)
		delay = MAIN_RETRY_LONGEST;

	/* The wait. */
	return delay;
}

/*
 * Gives the screen back to the text console when the graphical login asked
 * for cannot start: /dev/system sends the kernel's messages to
 * the console again (as kmsg=console would) and ends the boot logo, and a
 * line on the console says why the console's login comes.  init then starts
 * the console's getty.  A failure is only noted: the getty's first read
 * shows a quiet console too.
 */
static void
main_console_back(
	const char *reason)
{
	char line[256];
	ssize_t written;
	int descriptor;
	int error;
	int length;

	/* The graphical login leaves the display. */
	sessiond_login_gone(NULL);

	/* The kernel's messages to the console, the logo gone. */
	descriptor = open(MAIN_SYSTEM_PATH, O_RDONLY | O_CLOEXEC);
	if (descriptor < 0) {
		sessiond_log("SESSIOND CONSOLE show open errno=%d", errno);
	} else {
		error = ioctl(descriptor, KERN_SYSTEM_SHOW_CONSOLE);
		if (error != 0)
			sessiond_log("SESSIOND CONSOLE show errno=%d", errno);
		else
			sessiond_log("SESSIOND CONSOLE show");

		/* /dev/system is not needed again. */
		(void)close(descriptor);
	}

	/* The console the line goes to. */
	descriptor = open(MAIN_CONSOLE_PATH, O_WRONLY | O_NOCTTY | O_CLOEXEC);
	if (descriptor < 0)
		return;

	/* Says on the console, in one write, why its login came instead of the graphical one. */
	length = snprintf(line, sizeof(line), "sessiond: %s; the console login takes over\n", reason);
	if (length > 0 && (size_t)length < sizeof(line)) {
		written = write(descriptor, line, (size_t)length);
		if (written != (ssize_t)length)
			sessiond_log("SESSIOND CONSOLE line lost");
	}

	/* The console is not needed again. */
	(void)close(descriptor);
}

/*
 * Decides what happens when the console's login is due after greeters that
 * failed: when the last one failed for want of a GPU, the GPU is probed
 * (main_gpu_probe) before the screen is given to the console.  A GPU that
 * failed and is held cannot show the console either (the text console stays
 * off the display), so it is waited for, the probes at growing intervals,
 * until it opens, the console becomes the answer for another reason, or
 * sessiond is stopped.  A GPU that opens starts the greeter again, once
 * without a READY in between (sessiond_gpu_spent).  Returns the step.
 */
static enum main_gpu
main_gpu_decide(
	unsigned recoveries)
{
	enum sessiond_gpu_step step;
	long long waited_from;
	unsigned interval;
	unsigned probes;
	int probe_errno;
	int last_errno;
	int waiting;
	int no_gpu;
	int stopped;

	/* Not a failure for want of a GPU: the console's. */
	no_gpu = sessiond_reason_no_gpu(sessiond_greeter_last_reason());
	if (!no_gpu)
		return MAIN_GPU_CONSOLE;

	/* A GPU that opened once and still gave no READY is not waited for again. */
	if (sessiond_gpu_spent(recoveries)) {
		sessiond_log("SESSIOND GPU recovery without READY recoveries=%u; the console takes over", recoveries);
		return MAIN_GPU_CONSOLE;
	}

	/* Probes, waiting between them while the GPU is failed and held. */
	waiting = 0;
	waited_from = 0;
	last_errno = MAIN_GPU_PROBE_FAILED - 1;
	probes = 0U;
	for (;;) {
		probe_errno = main_gpu_probe();
		if (sessiond_stopping)
			return MAIN_GPU_STOP;
		step = sessiond_gpu_next(no_gpu, probe_errno, recoveries);
		if (step != SESSIOND_GPU_WAIT)
			break;

		/* The first wait of this failure is said once, in the log and in syslog. */
		if (!waiting) {
			waiting = 1;
			waited_from = sessiond_milliseconds();
			sessiond_log("SESSIOND GPU wait start reason=failed");
			syslog(LOG_ERR, "no GPU could be opened and the console cannot be shown; the graphical login waits for the GPU (find what holds %s)", MAIN_DISPLAY_PATH);
		}

		/* The probe's answer when it changes. */
		interval = sessiond_gpu_interval(probes);
		probes++;
		if (probe_errno != last_errno)
			sessiond_log("SESSIOND GPU probe errno=%d next_s=%u", probe_errno, interval);
		last_errno = probe_errno;

		/* Looks again after the interval, unless sessiond is stopped. */
		stopped = main_stop_wait((long long)interval * 1000LL);
		if (stopped)
			return MAIN_GPU_STOP;
	}

	/* The wait is over, whichever way. */
	if (waiting)
		sessiond_log("SESSIOND GPU wait end waited_ms=%lld probe_errno=%d", sessiond_milliseconds() - waited_from, probe_errno);

	/* Succeeded: the greeter again, or the console. */
	if (step == SESSIOND_GPU_GREETER) {
		sessiond_log("SESSIOND GPU recovered: the greeter starts again");
		return MAIN_GPU_GREETER;
	}
	return MAIN_GPU_CONSOLE;
}

/* Opens a path as the probe does (open is variadic, so the seam takes it through this). */
static int
main_probe_open(
	const char *path,
	int flags)
{
	/* The seat's display node. */
	return open(path, flags);
}

/*
 * Probes the display: a child process that has become the greeter's
 * account opens the node and closes it.  Only a process that is not root
 * is told a failed GPU that is held (root's open goes through).  The seat
 * stays the greeter's.  Returns 0 when it opened, the errno the open ended
 * with, or MAIN_GPU_PROBE_FAILED when the probe did not work.
 */
static int
main_gpu_probe(void)
{
	struct sessiond_account probe_account;
	struct passwd *found;
	long long deadline;
	pid_t child;
	pid_t waited;
	int status;
	int error;

	/* The greeter's account. */
	found = NULL;
	error = getpwnam_r(SESSIOND_GREETER_USER, &probe_account.passwd, probe_account.buffer, sizeof(probe_account.buffer), &found);
	if (error != 0 || found == NULL) {
		sessiond_log("SESSIOND GPU probe no account=%s", SESSIOND_GREETER_USER);
		return MAIN_GPU_PROBE_FAILED;
	}

	/* The child. */
	child = fork();
	if (child < 0) {
		sessiond_log("SESSIOND GPU probe fork errno=%d", errno);
		return MAIN_GPU_PROBE_FAILED;
	}
	if (child == 0) {
		(void)signal(SIGTERM, SIG_DFL);
		(void)signal(SIGINT, SIG_DFL);
		error = initgroups(probe_account.passwd.pw_name, probe_account.passwd.pw_gid);
		if (error != 0)
			_exit(MAIN_GPU_PROBE_NOACCOUNT);
		error = setgid(probe_account.passwd.pw_gid);
		if (error != 0)
			_exit(MAIN_GPU_PROBE_NOACCOUNT);
		error = setuid(probe_account.passwd.pw_uid);
		if (error != 0)
			_exit(MAIN_GPU_PROBE_NOACCOUNT);
		error = sessiond_gpu_probe_open(MAIN_DISPLAY_PATH, main_probe_open);
		if (error > MAIN_GPU_PROBE_NOACCOUNT - 1)
			error = MAIN_GPU_PROBE_NOACCOUNT;
		_exit(error);
	}

	/* Its end, within the limit and unless sessiond is stopped. */
	deadline = sessiond_milliseconds() + MAIN_GPU_PROBE_LIMIT_MS;
	for (;;) {
		waited = waitpid(child, &status, WNOHANG);
		if (waited == child)
			break;
		if (waited < 0 && errno != EINTR) {
			sessiond_log("SESSIOND GPU probe wait errno=%d", errno);
			return MAIN_GPU_PROBE_FAILED;
		}
		if (sessiond_stopping || sessiond_milliseconds() >= deadline) {
			if (!sessiond_stopping)
				sessiond_log("SESSIOND GPU probe timeout waited_ms=%lld", MAIN_GPU_PROBE_LIMIT_MS);
			(void)kill(child, SIGKILL);
			(void)waitpid(child, &status, 0);
			return MAIN_GPU_PROBE_FAILED;
		}
		(void)main_stop_wait(50LL);
	}

	/* A status that is not an exit, or the child that could not become the account, is not an answer. */
	if (!WIFEXITED(status) || WEXITSTATUS(status) == MAIN_GPU_PROBE_NOACCOUNT) {
		sessiond_log("SESSIOND GPU probe status=%d", status);
		return MAIN_GPU_PROBE_FAILED;
	}

	/* Succeeded: 0 or the open's errno. */
	return WEXITSTATUS(status);
}

/*
 * Waits up to the time for sessiond to be asked to stop.  Returns 1 when
 * it is (the stop pipe's byte, or SIGTERM or SIGINT), 0 when the time is up.
 */
static int
main_stop_wait(
	long long milliseconds)
{
	struct pollfd entry;
	struct timespec pause;
	long long deadline;
	long long left;
	int stop;
	int ready;

	/* Until the time is up or sessiond is stopping. */
	deadline = sessiond_milliseconds() + milliseconds;
	for (;;) {
		if (sessiond_stopping)
			return 1;
		left = deadline - sessiond_milliseconds();
		if (left <= 0)
			return 0;

		/* The stop pipe wakes the wait; without one a short pause does. */
		stop = sessiond_stop_fd();
		if (stop < 0) {
			pause.tv_sec = 0;
			pause.tv_nsec = left > 100 ? 100000000L : (long)left * 1000000L;
			(void)nanosleep(&pause, NULL);
			continue;
		}
		entry.fd = stop;
		entry.events = POLLIN;
		entry.revents = 0;
		ready = poll(&entry, 1, left > 1000 ? 1000 : (int)left);
		if (ready > 0)
			return 1;
	}
}

/*
 * Names the system on the text console and lets the line be read for a
 * moment, before the first desktop of a boot takes the display.
 *
 * It is the line the getty shows over the console's login, and the wait is
 * meant.  Init's mark of the boot's first desktop keeps a Log Out and a
 * sessiond started again from showing it.  A console kept off the screen
 * (kmsg=quiet) shows nothing, so there is no wait either.
 *
 * Returns 1 when Ctrl-C was typed meanwhile: the console's login is wanted
 * instead of a desktop.  Else 0.
 */
static int
main_boot_banner(
	void)
{
	char banner[MAIN_BANNER_MAX];
	char line[MAIN_BANNER_MAX + 2U];
	char kmsg[32];
	struct termios saved;
	struct termios typed;
	size_t size;
	ssize_t written;
	int descriptor;
	int length;
	int differs;
	int interrupted;
	int changed;
	int error;

	/* Only before the first desktop of the boot. */
	error = access(KERN_INIT_DESKTOP_SHOWN, F_OK);
	if (error == 0)
		return 0;

	/* A quiet boot keeps the text console off the screen. */
	memset(kmsg, 0, sizeof(kmsg));
	size = sizeof(kmsg) - 1U;
	error = sysctlbyname(MAIN_KMSG_SYSCTL, kmsg, &size, NULL, 0);
	differs = strcmp(kmsg, "quiet");
	if (error == 0 && differs == 0)
		return 0;

	/* The kernel's line; an older kernel does not give it. */
	memset(banner, 0, sizeof(banner));
	size = sizeof(banner) - 1U;
	error = sysctlbyname(MAIN_BANNER_SYSCTL, banner, &size, NULL, 0);
	if (error != 0 || banner[0] == '\0')
		return 0;

	/* The console the line goes to, and the keys come from. */
	descriptor = open(MAIN_CONSOLE_PATH, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
	if (descriptor < 0)
		return 0;

	/* Each key as it is typed, unseen, and Ctrl-C as a byte: it signals no one here. */
	changed = 0;
	error = tcgetattr(descriptor, &saved);
	if (error == 0) {
		typed = saved;
		typed.c_lflag &= ~(tcflag_t)(ECHO | ICANON | IEXTEN | ISIG);
		typed.c_cc[VMIN] = 1;
		typed.c_cc[VTIME] = 0;
		error = tcsetattr(descriptor, TCSANOW, &typed);
		if (error == 0)
			changed = 1;
	}

	/* The line under an empty one, in one write, then time to read it. */
	length = snprintf(line, sizeof(line), "\n%s\n", banner);
	written = write(descriptor, line, (size_t)length);
	interrupted = 0;
	if (written == (ssize_t)length) {
		sessiond_log("SESSIOND BANNER at_ms=%lld", sessiond_milliseconds());
		interrupted = main_wait_interrupt(changed ? descriptor : -1, MAIN_BANNER_WAIT_MS);
	}

	/* The console as it was, however the wait ended. */
	if (changed)
		(void)tcsetattr(descriptor, TCSANOW, &saved);
	(void)close(descriptor);

	/* Whether the console's login is wanted. */
	return interrupted;
}

/*
 * Waits up to the time for Ctrl-C on the console (-1: no console to listen
 * to) or for sessiond to be asked to stop.  Other keys are dropped, as the
 * getty drops what was typed before its prompt.  Returns 1 for Ctrl-C, else 0;
 * a request to stop comes before a Ctrl-C.
 */
static int
main_wait_interrupt(
	int console,
	long long milliseconds)
{
	struct pollfd entries[2];
	char bytes[32];
	const char *found;
	long long deadline;
	long long left;
	ssize_t count;
	int stop;
	int ready;

	/* Until the time is up, a stop or Ctrl-C. */
	deadline = sessiond_milliseconds() + milliseconds;
	for (;;) {
		if (sessiond_stopping)
			return 0;
		left = deadline - sessiond_milliseconds();
		if (left <= 0)
			return 0;

		/* The stop pipe wakes the wait; without one it looks again every 100 ms.  poll passes over -1. */
		stop = sessiond_stop_fd();
		if (stop < 0 && left > 100)
			left = 100;
		memset(entries, 0, sizeof(entries));
		entries[0].fd = stop;
		entries[0].events = POLLIN;
		entries[1].fd = console;
		entries[1].events = POLLIN;
		ready = poll(entries, 2, (int)left);
		if (ready <= 0 || entries[1].revents == 0)
			continue;

		/* What was typed; a console that cannot be read is listened to no more. */
		count = read(console, bytes, sizeof(bytes));
		if (count < 0 && (errno == EAGAIN || errno == EINTR))
			continue;
		if (count <= 0) {
			console = -1;
			continue;
		}
		found = memchr(bytes, MAIN_INTERRUPT_BYTE, (size_t)count);
		if (found != NULL && !sessiond_stopping)
			return 1;
	}
}
