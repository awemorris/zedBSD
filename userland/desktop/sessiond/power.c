/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Ending the machine through sessiond: the login screen's
 * "POWER poweroff|reboot" (greeter.c) and a session's (the console
 * session's Power Off dialog), decided by power-rules.c.
 *
 * No program is started, so that a machine whose disk is gone can still be
 * turned off: sessiond asks init on its control socket (under /run, held in
 * memory), waiting SESSIOND_POWER_WAIT_SECONDS at most, and when that fails
 * sends init the signal that asks the same.  A session's answer is OK,
 * "FAIL wheel" (the session's user is neither root nor in wheel),
 * "ERROR busy" (sessiond is stopping) or ERROR (another word, or init could
 * not be asked).  Once init has answered on its socket that it scheduled a
 * request, nothing more is asked; after the signal alone, which proves
 * nothing, a later request asks again.  Every request is logged to the
 * authentication log.
 *
 * A session's user's membership of wheel is read from the group file at
 * each request; when the disk that holds it is gone, the answer read as the
 * session started stands (sessiond_power_wheel).
 */

#include "sessiond.h"
#include "power-rules.h"
#include "../../base/common/account.h"
#include "../../base/service/zsv1-client.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <syslog.h>
#include <unistd.h>

/*
 * How long init's answer is waited for.  init, once it stops the machine,
 * no longer reads its socket; it sends sessiond SIGTERM and waits five
 * seconds for it, so sessiond must be back within those to end the session.
 */
#define SESSIOND_POWER_WAIT_SECONDS	3U

static int power_ask_init(const struct sessiond_power_way *way);

/*
 * Whether a request to end the machine went to init, by its socket or its
 * signal: the machine is taken to be ending (a sleep is then refused,
 * sleep.c).  sessiond's one thread sets and reads it.
 */
int sessiond_power_started;

/*
 * Whether init answered on its socket that it scheduled a request: then it
 * has one for certain, and nothing more is asked.
 */
static int power_scheduled;

/*
 * Asks init to end the machine the given way: on its control socket, and
 * when that fails by the signal that asks the same.  Logs who asked.
 * Returns 0 (also when init has scheduled a request already), EBUSY while
 * sessiond is stopping, or the errno of the signal when neither way reached
 * init.
 */
int
sessiond_power_ask(
	const struct sessiond_power_way *way,
	const char *what,
	const char *from)
{
	const char *asked;
	int socket_error;
	int signal_error;
	int result;

	/* init has scheduled a request already. */
	if (power_scheduled) {
		syslog(LOG_NOTICE, "%s from %s not sent: init has scheduled a request", what, from);
		sessiond_log("SESSIOND POWER %s from=%s asked=no reason=scheduled", what, from);
		return 0;
	}

	/*
	 * sessiond is stopping, most likely as the machine goes down and writes
	 * out its disks: the screen is told to wait, not that it failed.
	 */
	if (sessiond_stopping) {
		syslog(LOG_NOTICE, "%s from %s not sent: sessiond is stopping", what, from);
		sessiond_log("SESSIOND POWER %s from=%s asked=no reason=stopping", what, from);
		return EBUSY;
	}

	/* Logged to the system log first: the machine may be gone soon after. */
	syslog(LOG_NOTICE, "%s from %s", what, from);

	/* init's socket first, then its signal. */
	asked = "socket";
	signal_error = 0;
	socket_error = power_ask_init(way);
	if (socket_error != 0) {
		asked = "signal";
		result = kill(1, way->signal_number);
		if (result != 0) {
			signal_error = errno;
			asked = "none";
		}
	}

	/* Logged only after asking: the log is a file, and a lost disk may hold up its write. */
	sessiond_log("SESSIOND POWER %s from=%s asked=%s socket=%d signal=%d", what, from, asked, socket_error, signal_error);

	/* Neither way reached init. */
	if (signal_error != 0)
		return signal_error;

	/* Only init's own answer settles it; after the signal alone a later request asks again. */
	if (socket_error == 0)
		power_scheduled = 1;

	/* Succeeded: the machine is ending (no sleep from now on). */
	sessiond_power_started = 1;
	return 0;
}

/*
 * Notes whether the account is in wheel as its session starts: what POWER
 * falls back on when the disk of the group file is gone.
 */
void
sessiond_power_account(
	struct sessiond_account *account)
{
	int in_wheel;
	int error;

	/* Read now; a file that cannot be read gives nothing to fall back on. */
	error = account_wheel_read(account->passwd.pw_name, account->passwd.pw_gid, &in_wheel);
	account->wheel_at_start = error == 0 && in_wheel;
}

/*
 * Answers a session's "POWER poweroff|reboot": decided by power-rules.c (root
 * or wheel), then carried out; "POWER suspend" and "POWER cancel" go to the
 * sleep (sleep.c), for any session user.
 */
void
sessiond_power_session(
	struct sessiond_account *account,
	int control,
	const char *what)
{
	struct sessiond_power_way way;
	const char *name;
	int in_wheel;
	int may;
	int unread;
	int decided;
	int differs;
	int error;

	/* The sleep is any session user's; its cancel is never answered. */
	name = account->passwd.pw_name;
	differs = strcmp(what, "suspend");
	if (differs == 0) {
		sessiond_sleep_request(control, name);
		return;
	}
	differs = strcmp(what, "cancel");
	if (differs == 0) {
		sessiond_sleep_cancel();
		return;
	}

	/*
	 * The group file is read now and its answer holds; once it shows the
	 * user not in wheel, the answer of the session's start is taken back
	 * too.  Only a lost disk leaves that answer to decide.
	 */
	unread = account_wheel_read(name, account->passwd.pw_gid, &in_wheel);
	if (unread == 0 && !in_wheel)
		account->wheel_at_start = 0;
	may = sessiond_power_wheel(unread, in_wheel, account->wheel_at_start);

	/* Decided: the word and the user's right. */
	decided = sessiond_power_decide(what, account->passwd.pw_uid, may, &way);
	if (decided == EPERM) {
		if (unread != 0)
			sessiond_log("SESSIOND POWER by %s: errno=%d reading the group file, wheel_at_start=%d", name, unread, account->wheel_at_start);
		sessiond_log("SESSIOND POWER %.16s by %s refused (not in wheel)", what, name);
		syslog(LOG_WARNING, "%.16s by %s refused (not in wheel)", what, name);
		(void)write(control, "FAIL wheel\n", 11U);
		return;
	}

	/* Another word is not one a session may ask. */
	if (decided != 0) {
		sessiond_log("SESSIOND POWER \"%.16s\" by %s refused", what, name);
		(void)write(control, "ERROR\n", 6U);
		return;
	}

	/* Carried out: init is asked. */
	error = sessiond_power_ask(&way, what, name);

	/* Logged only after asking: the log is a file, and may be on the lost disk. */
	if (unread != 0)
		sessiond_log("SESSIOND POWER by %s: errno=%d reading the group file, wheel_at_start=%d", name, unread, account->wheel_at_start);

	/* sessiond is stopping. */
	if (error == EBUSY) {
		(void)write(control, "ERROR busy\n", 11U);
		return;
	}

	/* Neither way reached init. */
	if (error != 0) {
		(void)write(control, "ERROR\n", 6U);
		return;
	}

	/* Succeeded: OK. */
	(void)write(control, "OK\n", 3U);
}

/* Asks init on its control socket; returns 0 once it has scheduled the way, or an errno value. */
static int
power_ask_init(
	const struct sessiond_power_way *way)
{
	struct zsv1_request request;
	struct zsv1_response response;
	int differs;
	int result;

	/* The request. */
	memset(&request, 0, sizeof(request));
	memset(&response, 0, sizeof(response));
	request.command = way->command;

	/* Asked, with the short wait. */
	result = zsv1_client_call_within(ZSV1_INIT_SOCKET, &request, &response, SESSIOND_POWER_WAIT_SECONDS);
	if (result != 0 && errno != 0)
		return errno;
	if (result != 0)
		return EPROTO;

	/* A refusal says why. */
	if (response.error_present && response.error_number != 0)
		return response.error_number;

	/* Only the whole answer that says the action is scheduled counts. */
	if (!response.ended || response.error_present || !response.ok_present)
		return EPROTO;
	differs = strcmp(response.ok_token, "scheduled");
	if (differs != 0 || response.service_count != 0U || response.dependency_count != 0U)
		return EPROTO;

	/* Succeeded: init will end the machine. */
	return 0;
}
