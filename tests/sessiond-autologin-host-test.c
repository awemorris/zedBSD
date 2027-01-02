/*
 * zedBSD
 * Copyright (C) 2027 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of sessiond's automatic login, which has one turn in each boot:
 * userland/desktop/sessiond/main.c, unchanged.
 *
 * sessiond's own main is run once for every start of it in a pretended boot.
 * The marks are files in a directory of the test's; the sessions, the
 * greeter, the accounts and the console are the test's own.  It is built and
 * run by tests/sessiond-autologin-host-test.sh.
 */

#include "sessiond.h"
#include "fallback-rules.h"
#include "userland/base/common/account.h"
#include "userland/base/service/service-config.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pwd.h>
#include <shadow.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

/* The descriptor of the pretend console; no real descriptor has it. */
#define CONSOLE_DESCRIPTOR 1000

/* The marks of this run, in the directory the script gives. */
static char done_path[512];
static char shown_path[512];
static char no_directory_path[512];
#undef KERN_AUTOLOGIN_DONE
#undef KERN_INIT_DESKTOP_SHOWN
#define KERN_AUTOLOGIN_DONE done_path
#define KERN_INIT_DESKTOP_SHOWN shown_path

/* The checks that failed and the checks made. */
static unsigned failures;
static unsigned checks;

/* What the case gives: the name in the file, Ctrl-C under the line, and a stop as the left session is ended. */
static const char *autologin_name;
static int interrupt_typed;
static int stop_early;

/* What one start of sessiond did: the sessions, whether the mark was there as they began, and the greeters. */
static int sessions;
static int mark_at_session;
static int greeters;

static int test_open(const char *path, int flags, ...);
static FILE *test_fopen(const char *path, const char *mode);
static int test_sysctlbyname(const char *name, void *value, size_t *size, const void *new_value, size_t new_size);
static int test_getpwnam_r(const char *name, struct passwd *entry, char *buffer, size_t size, struct passwd **found);
static int test_getspnam_r(const char *name, struct spwd *entry, char *buffer, size_t size, struct spwd **found);
static int test_poll(struct pollfd *entries, nfds_t count, int milliseconds);
static ssize_t test_read(int descriptor, void *bytes, size_t size);
static ssize_t test_write(int descriptor, const void *bytes, size_t size);
static int test_close(int descriptor);

/* The included source meets the test's calls, not the system's. */
#define open test_open
#define fopen test_fopen
#define sysctlbyname test_sysctlbyname
#define getpwnam_r test_getpwnam_r
#define getspnam_r test_getspnam_r
#define poll test_poll
#define read test_read
#define write test_write
#define close test_close
#define geteuid() 0
#define access(path, mode) test_access(path, mode)
#define stat(path, status) test_stat(path, status)
#define mkdir(path, mode) 0
#define tcgetattr(descriptor, settings) (memset(settings, 0, sizeof(*(settings))), 0)
#define tcsetattr(descriptor, action, settings) 0
#define main sessiond_main
static int test_access(const char *path, int mode);
static int test_stat(const char *path, struct stat *status);
#ifndef SESSIOND_MAIN_C
#define SESSIOND_MAIN_C "userland/desktop/sessiond/main.c"
#endif
#include SESSIOND_MAIN_C
#undef main
#undef open
#undef fopen
#undef sysctlbyname
#undef getpwnam_r
#undef getspnam_r
#undef poll
#undef read
#undef write
#undef close
#undef access
#undef stat

static void check(int condition, const char *name);
static void boot(void);
static void start(void);
static void case_once(void);
static void case_named_later(void);
static void case_interrupt(void);
static void case_stopped(void);
static void case_gone(void);
static void case_no_mark(void);

/*
 * Runs the cases in the directory given.
 */
int
main(
	int count,
	char **arguments)
{
	/* The files of this run. */
	if (count != 2)
		return 2;
	snprintf(done_path, sizeof(done_path), "%s/autologin-done", arguments[1]);
	snprintf(shown_path, sizeof(shown_path), "%s/desktop-shown", arguments[1]);
	snprintf(no_directory_path, sizeof(no_directory_path), "%s/none/autologin-done", arguments[1]);

	/* Each begins with a boot; the last one loses the mark's directory. */
	case_once();
	case_named_later();
	case_interrupt();
	case_stopped();
	case_gone();
	case_no_mark();

	/* Reports the checks. */
	printf("%u checks, %u failed\n", checks, failures);
	if (failures != 0U)
		return 1;
	return 0;
}

/* The account is logged in by itself at the first start only, and again after a boot. */
static void
case_once(
	void)
{
	struct stat status;
	int error;

	boot();
	autologin_name = "kei";
	start();
	check(sessions == 1, "first start: the account is logged in");
	check(mark_at_session == 1, "first start: the mark is there before the session");
	check(greeters == 1, "first start: the login screen after the session");

	/* A mark only root can read. */
	memset(&status, 0, sizeof(status));
	error = stat(done_path, &status);
	check(error == 0 && (status.st_mode & 0777) == 0600, "the mark's mode");

	/* Started again, as init does after a sessiond that was killed. */
	start();
	check(sessions == 0 && greeters == 1, "second start: the login screen");
	start();
	check(sessions == 0 && greeters == 1, "third start: the login screen");

	/* The next boot. */
	boot();
	start();
	check(sessions == 1 && mark_at_session == 1, "next boot: the account is logged in again");
}

/* An account named after the boot's start is for the next boot. */
static void
case_named_later(
	void)
{
	boot();
	autologin_name = "";
	start();
	check(sessions == 0 && greeters == 1, "nobody named: the login screen");
	autologin_name = "kei";
	start();
	check(sessions == 0 && greeters == 1, "named later: the login screen in this boot");
	boot();
	start();
	check(sessions == 1, "named later: logged in at the next boot");
}

/* Ctrl-C under the system's line leaves the turn. */
static void
case_interrupt(
	void)
{
	boot();
	autologin_name = "kei";
	interrupt_typed = 1;
	start();
	check(sessions == 0 && greeters == 0, "Ctrl-C: no desktop");
	interrupt_typed = 0;
	start();
	check(sessions == 1, "after Ctrl-C: a later start logs the account in");
	start();
	check(sessions == 0 && greeters == 1, "after Ctrl-C: once only");
}

/* A sessiond told to stop before the login leaves the turn. */
static void
case_stopped(
	void)
{
	boot();
	autologin_name = "kei";
	stop_early = 1;
	start();
	check(sessions == 0 && greeters == 0, "stopped: nothing is started");
	stop_early = 0;
	start();
	check(sessions == 1, "after a stop: a later start logs the account in");
}

/* A named account that is not there any longer, removed or under another name, brings the login screen. */
static void
case_gone(
	void)
{
	boot();
	autologin_name = "gone";
	start();
	check(sessions == 0 && greeters == 1, "no such account: the login screen");
}

/* Without a mark nobody is logged in by itself. */
static void
case_no_mark(
	void)
{
	boot();
	autologin_name = "kei";
	memcpy(done_path, no_directory_path, sizeof(done_path));
	start();
	check(sessions == 0 && greeters == 1, "no mark can be made: the login screen");
}

/* Counts one check. */
static void
check(
	int condition,
	const char *name)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL %s\n", name);
	}
}

/* What init does to the marks at a boot. */
static void
boot(
	void)
{
	(void)unlink(done_path);
	(void)unlink(shown_path);
	interrupt_typed = 0;
	stop_early = 0;
}

/* Starts sessiond, a new process each time, until its first greeter ends it. */
static void
start(
	void)
{
	char name[] = "sessiond";
	char option[] = "--graphical";
	char *arguments[] = { name, option, NULL };

	sessions = 0;
	mark_at_session = 0;
	greeters = 0;
	sessiond_stopping = 0;
	main_desktop_marked = 0;
	(void)sessiond_main(2, arguments);
}

/* The marks are real files; the console is pretended, and there is nothing else. */
static int
test_open(
	const char *path,
	int flags,
	...)
{
	int differs;
	int descriptor;

	differs = strcmp(path, MAIN_CONSOLE_PATH);
	if (differs == 0)
		return CONSOLE_DESCRIPTOR;
	if (path != done_path && path != shown_path) {
		errno = ENOENT;
		return -1;
	}
	descriptor = open(path, flags, 0600);
	return descriptor;
}

/* Gives the file that names the account. */
static FILE *
test_fopen(
	const char *path,
	const char *mode)
{
	FILE *file;
	int differs;

	differs = strcmp(path, "/etc/keiland/autologin");
	check(differs == 0, "the automatic login's file is the one opened");
	if (autologin_name[0] == '\0') {
		errno = ENOENT;
		return NULL;
	}
	file = fmemopen((void *)(size_t)autologin_name, strlen(autologin_name), mode);
	return file;
}

/* Gives the kernel's line, and nothing for the other variables. */
static int
test_sysctlbyname(
	const char *name,
	void *value,
	size_t *size,
	const void *new_value,
	size_t new_size)
{
	int differs;

	(void)new_value;
	(void)new_size;
	differs = strcmp(name, "kern.banner");
	if (differs != 0) {
		errno = ENOENT;
		return -1;
	}
	(void)snprintf(value, *size, "zedBSD");
	return 0;
}

/* Gives a user of that name; there is no "gone". */
static int
test_getpwnam_r(
	const char *name,
	struct passwd *entry,
	char *buffer,
	size_t size,
	struct passwd **found)
{
	int differs;

	*found = NULL;
	differs = strcmp(name, "gone");
	if (differs == 0)
		return 0;
	(void)snprintf(buffer, size, "%s", name);
	memset(entry, 0, sizeof(*entry));
	entry->pw_name = buffer;
	entry->pw_uid = 1001;
	*found = entry;
	return 0;
}

/* Gives a shadow entry that is neither locked nor expired. */
static int
test_getspnam_r(
	const char *name,
	struct spwd *entry,
	char *buffer,
	size_t size,
	struct spwd **found)
{
	(void)name;
	(void)snprintf(buffer, size, "$6$x$y");
	memset(entry, 0, sizeof(*entry));
	entry->sp_pwdp = buffer;
	entry->sp_expire = -1;
	*found = entry;
	return 0;
}

/* Gives Ctrl-C when the case types it; else the second goes by at once. */
static int
test_poll(
	struct pollfd *entries,
	nfds_t count,
	int milliseconds)
{
	(void)milliseconds;
	(void)count;
	if (!interrupt_typed)
		return 0;
	entries[1].revents = POLLIN;
	return 1;
}

/* Reads Ctrl-C from the pretend console. */
static ssize_t
test_read(
	int descriptor,
	void *bytes,
	size_t size)
{
	(void)descriptor;
	(void)size;
	memcpy(bytes, "\003", 1U);
	return 1;
}

/* Takes what is written to the pretend console. */
static ssize_t
test_write(
	int descriptor,
	const void *bytes,
	size_t size)
{
	(void)descriptor;
	(void)bytes;
	return (ssize_t)size;
}

/* Closes what is real. */
static int
test_close(
	int descriptor)
{
	if (descriptor == CONSOLE_DESCRIPTOR)
		return 0;
	return close(descriptor);
}

/* The mark of a desktop is a real file; the greeter is there. */
static int
test_access(
	const char *path,
	int mode)
{
	if (path != shown_path)
		return 0;
	return access(path, mode);
}

/* The display is there. */
static int
test_stat(
	const char *path,
	struct stat *status)
{
	(void)path;
	memset(status, 0, sizeof(*status));
	return 0;
}

/* A session that takes the display and is logged out of. */
int
sessiond_session_run(
	struct sessiond *daemon,
	struct sessiond_account *account)
{
	int differs;
	int error;

	sessions++;
	differs = strcmp(account->passwd.pw_name, "kei");
	check(differs == 0, "the session is the named account's");
	error = access(done_path, F_OK);
	mark_at_session = error == 0;
	daemon->session_ready = 1;
	daemon->session_crashed = 0;
	sessiond_desktop_shown();
	return 0;
}

/* A greeter that is stopped. */
enum sessiond_greeter_end
sessiond_greeter_run(
	struct sessiond *daemon,
	struct sessiond_account *account)
{
	(void)daemon;
	(void)account;
	greeters++;
	sessiond_desktop_shown();
	return SESSIOND_GREETER_STOP;
}

/* The place of a stop that comes before the login. */
void
sessiond_session_left(
	void)
{
	if (stop_early)
		sessiond_stopping = 1;
}

/* No account is locked. */
enum account_kind
account_password_kind(
	const char *text,
	size_t length)
{
	(void)text;
	(void)length;
	return ACCOUNT_KIND_HASH;
}

/* The rest of sessiond, which these cases do not look at. */
const char *sessiond_greeter_last_reason(void) { return ""; }
int sessiond_greeter_last_ready(void) { return 1; }
void sessiond_greeter_finish(struct sessiond *daemon) { (void)daemon; }
void sessiond_seat_restore(void) { }
void sessiond_seat_events_open(void) { }
nfds_t sessiond_seat_poll_fill(struct pollfd *entries, nfds_t room) { (void)entries; (void)room; return 0; }
void sessiond_seat_poll_done(const struct pollfd *entries, nfds_t count) { (void)entries; (void)count; }
void sessiond_login_shown(void) { }
void sessiond_login_gone(const struct sessiond *daemon) { (void)daemon; }
