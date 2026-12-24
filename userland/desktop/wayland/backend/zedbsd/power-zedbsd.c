/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The power on zedBSD: the login screen's Shut
 * Down and Restart, and a session's Power Off and Restart (the Power Off
 * dialog), through sessiond.
 *
 * sessiond takes "POWER poweroff" and "POWER reboot" on the login screen's
 * descriptor (sessiond/greeter.c) and on a session's descriptor, from root
 * or a member of wheel only (sessiond/session.c, power.c): a session of
 * another user is offered no action.  The request is one short line
 * written whole.  sessiond's answer (OK, FAIL wheel,
 * ERROR busy, ERROR) comes back on the same descriptor as its answers to
 * the other requests, and the session (session-zedbsd.c) reads them all; a
 * refusal lets the action be asked again.
 *
 * A sleep: "POWER suspend" on either descriptor, any user's,
 * when the kernel says the machine can sleep (KERN_SYSTEM_POWER_FLAG_CAN_SLEEP);
 * sessiond answers once the machine slept and woke, or did not
 * (power-outcome.c reads the answer into kl_backend_power_outcome), and
 * "POWER cancel" asks it to stop before the kernel is asked (no answer).
 *
 * The power source and the battery are the kernel's KERN_SYSTEM_GET_POWER,
 * read on a descriptor of /dev/system of their own, so that the state may
 * be read from any thread: AC when the adapter is plugged,
 * the battery when it is not, unknown when the machine has no adapter the
 * kernel knows; the charge in percent of the first battery, -1 without one.
 *
 * The power strategy is the kernel's thermal strategy (/dev/thermal): it is
 * read and chosen here, and a choice is written to /etc/thermal.conf for the
 * next start (kl_backend_power_strategy_get and kl_backend_power_strategy_set).
 */

#include "userland/desktop/wayland/backend/backend-private.h"

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <pwd.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <uapi/system.h>
#include <uapi/thermal.h>

/* The longest request line. */
#define POWER_LINE_MAX 32U

static unsigned power_actions(const struct kl_backend *backend, unsigned can_sleep);
static int power_administrator(void);
static int power_administrator_unread(int error);
static void power_read(struct kl_backend_power_state *state);
static int power_sleep(struct kl_backend *backend);
static void power_strategy_save(unsigned strategy);

/*
 * Whether the account files last read showed the compositor's user in wheel,
 * what stands when the disk that holds them is gone.  Read from the main
 * thread and the device I/O thread, so atomic.
 */
static atomic_int power_wheel_last;

/*
 * Copies the power's state: the source and the charge the kernel knows,
 * and the actions the login screen may ask for.
 */
int
kl_backend_power_get_state(
	const struct kl_backend *backend,
	struct kl_backend_power_state *state)
{
	/* A state needs a backend and somewhere to put it. */
	if (backend == NULL || state == NULL)
		return EINVAL;

	/* The source and the charge, as the kernel knows them. */
	power_read(state);

	/* The actions sessiond takes from this compositor. */
	state->actions = power_actions(backend, state->can_sleep);

	/* Succeeded: the state is filled. */
	return 0;
}

/* Copies what the last sleep came to. */
int
kl_backend_power_outcome(
	const struct kl_backend *backend,
	struct kl_backend_power_outcome *outcome)
{
	/* An outcome needs a backend and somewhere to put it. */
	if (backend == NULL || outcome == NULL)
		return EINVAL;

	/* Succeeded: the last answer's outcome. */
	memcpy(outcome, &backend->power_outcome, sizeof(*outcome));
	return 0;
}

/* Asks sessiond to stop the sleep asked for before the kernel is asked; never answered. */
int
kl_backend_power_cancel_sleep(
	struct kl_backend *backend)
{
	int error;

	/* Only a sleep asked for. */
	if (backend == NULL)
		return EINVAL;
	if (backend->power_asked != KL_BACKEND_POWER_SUSPEND)
		return EALREADY;

	/* The line, not awaiting an answer (the sleep's own answer is still awaited). */
	error = kl_backend_session_send(backend, KL_BACKEND_SESSION_NONE, "POWER cancel\n");
	if (error != 0)
		return error;

	/* Succeeded: sessiond has the cancel. */
	return 0;
}

/*
 * Reads the kernel's thermal strategy and its generation.
 */
int
kl_backend_power_strategy_get(
	unsigned *strategy,
	uint32_t *generation)
{
	struct thermal_strategy request;
	int descriptor;
	int result;
	int error;

	/* The answer needs somewhere to go. */
	if (strategy == NULL || generation == NULL)
		return EINVAL;

	/* The thermal device, read-only: the question changes nothing. */
	descriptor = open("/dev/thermal", O_RDONLY);
	if (descriptor < 0)
		return errno;

	/* The strategy in force. */
	memset(&request, 0, sizeof(request));
	result = ioctl(descriptor, KERN_THERMAL_GET_STRATEGY, &request);
	error = errno;
	(void)close(descriptor);
	if (result < 0)
		return error;

	/* The three a user may choose keep their numbers; any other is OTHER. */
	if (request.value == KERN_THERMAL_STRATEGY_PERFORMANCE)
		*strategy = KL_BACKEND_POWER_STRATEGY_PERFORMANCE;
	else if (request.value == KERN_THERMAL_STRATEGY_BALANCED)
		*strategy = KL_BACKEND_POWER_STRATEGY_BALANCED;
	else if (request.value == KERN_THERMAL_STRATEGY_POWERSAVE)
		*strategy = KL_BACKEND_POWER_STRATEGY_POWERSAVE;
	else
		*strategy = KL_BACKEND_POWER_STRATEGY_OTHER;
	*generation = request.generation;

	/* Succeeded. */
	return 0;
}

/*
 * Chooses the kernel's thermal strategy and keeps it for the next start.
 */
int
kl_backend_power_strategy_set(
	unsigned strategy,
	uint32_t *generation)
{
	struct thermal_strategy request;
	int descriptor;
	int result;
	int error;

	/* Only the three a user may choose. */
	if (strategy != KL_BACKEND_POWER_STRATEGY_PERFORMANCE &&
	    strategy != KL_BACKEND_POWER_STRATEGY_BALANCED &&
	    strategy != KL_BACKEND_POWER_STRATEGY_POWERSAVE)
		return EINVAL;

	/* The thermal device, to change it. */
	descriptor = open("/dev/thermal", O_RDWR);
	if (descriptor < 0)
		return errno;

	/* The kernel's numbers for the three are the interface's. */
	memset(&request, 0, sizeof(request));
	request.value = strategy;
	result = ioctl(descriptor, KERN_THERMAL_SET_STRATEGY, &request);
	error = errno;
	(void)close(descriptor);
	if (result < 0)
		return error;

	/* The choice in force is kept for the next start, and its generation given. */
	power_strategy_save(strategy);
	if (generation != NULL)
		*generation = request.generation;

	/* Succeeded. */
	return 0;
}

/*
 * Asks sessiond to power the machine off, restart it, or sleep it.
 */
int
kl_backend_power_action(
	struct kl_backend *backend,
	unsigned action)
{
	char line[POWER_LINE_MAX];
	const char *word;
	unsigned offered;
	unsigned bit;
	int error;

	/* An action needs a backend. */
	if (backend == NULL)
		return EINVAL;

	/* A sleep is asked otherwise. */
	if (action == KL_BACKEND_POWER_SUSPEND) {
		error = power_sleep(backend);
		return error;
	}

	/* Only the actions sessiond takes from this compositor. */
	if (action >= 32U)
		return ENOTSUP;
	offered = power_actions(backend, 0U);
	bit = KL_BACKEND_POWER_ACTION_BIT(action);
	if ((offered & bit) == 0U)
		return ENOTSUP;

	/* One action at a time, and none while another request of sessiond's awaits its answer. */
	if (backend->power_asked != 0U || backend->session_request != KL_BACKEND_SESSION_NONE)
		return EBUSY;

	/* The request's word. */
	word = "poweroff";
	if (action == KL_BACKEND_POWER_REBOOT)
		word = "reboot";

	/* The whole line, on the login screen's descriptor or the session's (session-zedbsd.c). */
	(void)snprintf(line, sizeof(line), "POWER %s\n", word);
	error = kl_backend_session_send(backend, KL_BACKEND_SESSION_POWER, line);
	if (error != 0)
		return error;

	/* Succeeded: sessiond ends the machine; its answer comes as session_answer(KL_BACKEND_SESSION_POWER). */
	backend->power_asked = action;
	return 0;
}

/*
 * The actions sessiond takes: power off and restart, from the login screen
 * or a session of root or wheel; and a sleep, from the login screen or any
 * user's session, when the machine can sleep and sessiond has not answered
 * that it cannot (none without sessiond).
 */
static unsigned
power_actions(
	const struct kl_backend *backend,
	unsigned can_sleep)
{
	unsigned actions;
	int administrator;

	/* Without sessiond's descriptor nothing can be asked. */
	if (backend->options.greeter_descriptor < 0 && backend->options.session_descriptor < 0)
		return 0U;
	if (backend->session_gone)
		return 0U;

	/* A sleep, by any user, on a machine that can sleep and has not been refused for good. */
	actions = 0U;
	if (can_sleep && backend->power_outcome.kind != KL_BACKEND_SLEEP_UNSUPPORTED)
		actions |= KL_BACKEND_POWER_ACTION_BIT(KL_BACKEND_POWER_SUSPEND);

	/* A session's user that is neither root nor in wheel may not power off or restart (sessiond refuses it too, power.c). */
	if (backend->options.greeter_descriptor < 0) {
		administrator = power_administrator();
		if (!administrator)
			return actions;
	}

	/* Succeeded: power off and restart too. */
	actions |= KL_BACKEND_POWER_ACTION_BIT(KL_BACKEND_POWER_POWEROFF) |
	    KL_BACKEND_POWER_ACTION_BIT(KL_BACKEND_POWER_REBOOT);
	return actions;
}

/*
 * Reads the source and the charge from the kernel; what it does not know
 * (or a kernel without KERN_SYSTEM_GET_POWER) stays unknown.
 */
static void
power_read(
	struct kl_backend_power_state *state)
{
	struct system_power_info info;
	int descriptor;
	int result;

	/* Unknown unless the kernel says. */
	state->source = KL_BACKEND_POWER_SOURCE_UNKNOWN;
	state->percent = -1;
	state->charging = 0U;
	state->lid = -1;
	state->can_sleep = 0U;

	/* The kernel's state, on a descriptor of this call's own. */
	descriptor = open("/dev/system", O_RDONLY | O_CLOEXEC);
	if (descriptor < 0)
		return;
	memset(&info, 0, sizeof(info));
	result = ioctl(descriptor, KERN_SYSTEM_GET_POWER, &info);
	(void)close(descriptor);
	if (result != 0)
		return;

	/* The adapter: plugged or not. */
	if ((info.known & KERN_SYSTEM_POWER_HAS_AC) != 0U) {
		state->source = KL_BACKEND_POWER_SOURCE_BATTERY;
		if (info.ac_online != 0U)
			state->source = KL_BACKEND_POWER_SOURCE_AC;
	}

	/* The battery's charge, and whether it charges. */
	if ((info.known & KERN_SYSTEM_POWER_HAS_BATTERY) != 0U) {
		state->percent = (int)info.battery_percent;
		if (info.battery_charging != 0U)
			state->charging = 1U;
	}

	/* The lid: open or closed. */
	if ((info.known & KERN_SYSTEM_POWER_HAS_LID) != 0U) {
		state->lid = 0;
		if (info.lid_open != 0U)
			state->lid = 1;
	}

	/* Whether the machine can sleep to idle. */
	if ((info.flags & KERN_SYSTEM_POWER_FLAG_CAN_SLEEP) != 0U)
		state->can_sleep = 1U;
}

/*
 * Asks sessiond to sleep the machine: any user's, from the
 * login screen or a session, when the machine can sleep.  EALREADY while a
 * sleep is asked; EBUSY while another action or another request awaits
 * its answer (to be asked again).
 */
static int
power_sleep(
	struct kl_backend *backend)
{
	struct kl_backend_power_state state;
	int error;

	/* Without sessiond's descriptor nothing can be asked. */
	if (backend->options.greeter_descriptor < 0 && backend->options.session_descriptor < 0)
		return ENOTSUP;
	if (backend->session_gone)
		return ENOTSUP;

	/* Only a machine that can sleep. */
	power_read(&state);
	if (!state.can_sleep)
		return ENOTSUP;

	/* One sleep at a time; another action or request is waited for. */
	if (backend->power_asked == KL_BACKEND_POWER_SUSPEND)
		return EALREADY;
	if (backend->power_asked != 0U || backend->session_request != KL_BACKEND_SESSION_NONE)
		return EBUSY;

	/* The line; the answer comes once the machine slept and woke, or did not. */
	error = kl_backend_session_send(backend, KL_BACKEND_SESSION_POWER, "POWER suspend\n");
	if (error != 0)
		return error;

	/* Succeeded: the sleep is asked. */
	backend->power_asked = KL_BACKEND_POWER_SUSPEND;
	return 0;
}

/*
 * Tells whether the compositor's user is root or a member of wheel (its
 * primary group, or named in the group), so that the power actions are
 * offered; sessiond decides for good.  The account files are read each time
 * (a change shows at the next look); when the disk that holds them is gone,
 * the last answer read stands.
 */
static int
power_administrator(void)
{
	struct passwd *user;
	struct group *wheel;
	unsigned index;
	uid_t uid;
	int member;
	int same;
	int answer;

	/* Root may. */
	uid = getuid();
	if (uid == 0)
		return 1;

	/* The user and the wheel group, both known. */
	errno = 0;
	user = getpwuid(uid);
	if (user == NULL) {
		answer = power_administrator_unread(errno);
		return answer;
	}
	errno = 0;
	wheel = getgrnam("wheel");
	if (wheel == NULL) {
		answer = power_administrator_unread(errno);
		return answer;
	}

	/* Wheel as the primary group, or a member by name. */
	member = wheel->gr_gid == user->pw_gid;
	for (index = 0U; !member && wheel->gr_mem != NULL && wheel->gr_mem[index] != NULL; index++) {
		same = strcmp(wheel->gr_mem[index], user->pw_name);
		if (same == 0)
			member = 1;
	}

	/* Succeeded: read, and remembered. */
	atomic_store(&power_wheel_last, member);
	return member;
}

/* Answers when the account files gave no user or group, by the errno of the read (0 for none there). */
static int
power_administrator_unread(
	int error)
{
	int last;

	/* The disk is gone: what was read last. */
	if (error == ENXIO || error == EIO) {
		last = atomic_load(&power_wheel_last);
		return last;
	}

	/* Not there: no, and no longer remembered as yes. */
	if (error == 0 || error == ENOENT)
		atomic_store(&power_wheel_last, 0);

	/* A failure that may pass keeps what was read last, for another time. */
	return 0;
}

/*
 * Writes the strategy to /etc/thermal.conf, which the next start reads.
 * A file that cannot be written leaves the choice in force until then.
 */
static void
power_strategy_save(
	unsigned strategy)
{
	const char *name;
	char line[64];
	int length;
	int descriptor;

	/* The word the file uses for each strategy. */
	if (strategy == KL_BACKEND_POWER_STRATEGY_POWERSAVE)
		name = "powersave";
	else if (strategy == KL_BACKEND_POWER_STRATEGY_PERFORMANCE)
		name = "performance";
	else
		name = "balanced";

	/* The one line. */
	length = snprintf(line, sizeof(line), "strategy %s\n", name);
	if (length <= 0 || (size_t)length >= sizeof(line))
		return;

	/* Replaces the file's content; a missing file is not made. */
	descriptor = open("/etc/thermal.conf", O_WRONLY | O_TRUNC);
	if (descriptor < 0)
		return;
	(void)write(descriptor, line, (size_t)length);
	(void)close(descriptor);
}
