/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tells when this start has come to the login.
 *
 * A graphical start is judged by the mark sessiond keeps while a screen is on
 * the display.  A sessiond that died cannot remove its mark, so init is asked
 * too, and the greeter must run as the same process the whole time.  A console
 * start is judged by the accounting records: getty's LOGIN_PROCESS, or the
 * USER_PROCESS a login turns it into, on the line "console", with its process
 * alive.  A login on any other line, over the network for one, does not count.
 */

#include "login.h"

#include "userland/base/service/service-config.h"
#include "userland/base/service/zsv1-client.h"

#include <errno.h>
#include <signal.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utmpx.h>

/* The mark's path (a test names one of its own). */
#ifndef CONFIRM_LOGIN_MARK
#define CONFIRM_LOGIN_MARK KERN_LOGIN_SHOWN
#endif

/* How long the mark and the greeter must stay as they are. */
#define CONFIRM_SHOWN_MS 5000

/* How long init is given to answer. */
#define CONFIRM_ASK_SECONDS 2U

static int login_graphical(struct confirm_login *login, long long now_ms);
static int login_console(void);
static int login_greeter_ask(pid_t *service);

/*
 * Starts watching one start for its login.
 */
void
confirm_login_start(
	struct confirm_login *login,
	int graphical)
{
	/* Nothing has been seen yet, and init is the one asked about the greeter. */
	memset(login, 0, sizeof(*login));
	login->graphical = graphical;
	login->greeter = login_greeter_ask;
}

/*
 * Reports whether this start has come to the login, at the time given in
 * milliseconds of a clock that only runs forward.  It is asked about once a
 * second.
 */
int
confirm_login_reached(
	struct confirm_login *login,
	long long now_ms)
{
	int reached;

	/* The form the start was asked for decides what is looked at. */
	if (login->graphical) {
		reached = login_graphical(login, now_ms);
		return reached;
	}

	reached = login_console();
	return reached;
}

/* Whether the mark and the greeter have stayed as they are long enough. */
static int
login_graphical(
	struct confirm_login *login,
	long long now_ms)
{
	struct stat mark;
	pid_t service;
	int status;
	int running;

	/* Without the mark no screen is up, and init need not be asked. */
	status = stat(CONFIRM_LOGIN_MARK, &mark);
	if (status != 0) {
		login->seen = 0;
		return 0;
	}

	/* The greeter must be running: a sessiond that died leaves its mark. */
	service = 0;
	running = login->greeter(&service);
	if (!running) {
		login->seen = 0;
		return 0;
	}

	/* A new mark or another greeter starts the count again. */
	if (login->seen == 0 ||
	    login->inode != mark.st_ino ||
	    login->made.tv_sec != mark.st_mtim.tv_sec ||
	    login->made.tv_nsec != mark.st_mtim.tv_nsec ||
	    login->service != service) {
		login->seen = 1;
		login->inode = mark.st_ino;
		login->made = mark.st_mtim;
		login->service = service;
		login->since_ms = now_ms;
		return 0;
	}

	if (now_ms - login->since_ms < CONFIRM_SHOWN_MS)
		return 0;

	/* The screen has been up, with the same greeter, long enough. */
	return 1;
}

/* Whether a console login or session is in the accounting records. */
static int
login_console(
	void)
{
	struct utmpx *record;
	int found;
	int difference;
	int alive;

	/* Reads the records from the start. */
	found = 0;
	setutxent();
	for (;;) {
		record = getutxent();
		if (record == NULL)
			break;

		/* getty's record, or the session that follows it, on the console. */
		if (record->ut_type != LOGIN_PROCESS && record->ut_type != USER_PROCESS)
			continue;
		difference = strncmp(record->ut_line, "console", sizeof(record->ut_line));
		if (difference != 0)
			continue;
		if (record->ut_pid <= 0)
			continue;

		/* A process of another user is still alive though no signal may reach it. */
		alive = kill(record->ut_pid, 0);
		if (alive != 0 && errno != EPERM)
			continue;

		found = 1;
		break;
	}
	endutxent();

	/* Reports what the records hold. */
	return found;
}

/* Asks init whether the greeter is running, and as which process. */
static int
login_greeter_ask(
	pid_t *service)
{
	static struct zsv1_response response;
	struct zsv1_request request;
	int status;

	/* Asks about the service of that name, with a short deadline. */
	memset(&request, 0, sizeof(request));
	memset(&response, 0, sizeof(response));
	request.command = ZSV1_COMMAND_SHOW;
	strcpy(request.service, "greeter");
	status = zsv1_client_call_within(ZSV1_INIT_SOCKET, &request, &response, CONFIRM_ASK_SECONDS);
	if (status != 0)
		return 0;

	/* Only a whole answer about one running service counts. */
	if (!response.ended || response.error_present || response.service_count != 1U)
		return 0;
	if (response.services[0].state != ZSV1_STATE_RUNNING || response.services[0].pid <= 0)
		return 0;

	/* Succeeded: the greeter runs as this process. */
	*service = response.services[0].pid;
	return 1;
}
