/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The compositor's own notifications and what a click on one does
 * (ws156-p003, plan/ws156/phase001/phase.md section 6): a notification
 * posted with an action keeps it here by its number, and a click of its
 * body runs it (a command started, as the bar's buttons start one).  The
 * battery's warnings are here too: an urgent notification once at 10% and
 * once at 5% while on the battery, again only after charging or climbing
 * back above the mark.  A client that does not answer after its window was
 * asked to close is offered to be ended here too: a click of that
 * notification's body kills its process, unless it has answered or gone.
 * A volume whose disk failed and that takes no more writes is told of here
 * once.
 */

#include "kwl.h"
#include "notify.h"

#include "userland/desktop/wayland/backend/keiland-backend.h"

#include <keiland/keiland.h>

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The battery's marks, in percent: low, then critically low. */
#define NOTIFY_BATTERY_LOW	10
#define NOTIFY_BATTERY_CRITICAL	5

/* How many of the compositor's notifications with an action are kept, and the longest command. */
#define NOTIFY_SYSTEM_ACTIONS	16U
#define NOTIFY_SYSTEM_COMMAND	256U

/*
 * One notification's action: its number (0: a free entry) and what its
 * click does, a command started or, when client is not 0, the client of
 * that number ended (the command is empty then).
 */
struct notify_system_action {
	uint32_t id;
	uint64_t client;
	char command[NOTIFY_SYSTEM_COMMAND];
};

/*
 * The actions of the compositor's notifications, the oldest replaced when
 * all are taken.  Only the main loop touches them; an entry stays after
 * its notification went (its number is not given again).
 */
static struct notify_system_action notify_system_actions[NOTIFY_SYSTEM_ACTIONS];
static unsigned notify_system_next;

static void notify_system_started(struct kwl_server *server, pid_t pid, int error, void *context);
static int notify_client_pid(const struct kwl_client *client, pid_t *pid);
static void notify_client_end(struct kwl_server *server, uint64_t number);

/*
 * Whether the battery's low and critical warnings were given since it was
 * last charging or above their marks (each is given once a discharge).
 */
static int notify_battery_low;
static int notify_battery_critical;

/*
 * Posts a notification of the compositor's own whose body's click starts
 * a command (NULL: no action).  Returns its number, or 0 when it could not
 * be kept.
 */
uint32_t
kwl_notify_system_post(
	struct kwl_server *server,
	const char *title,
	const char *body,
	unsigned flags,
	const char *command)
{
	struct notify_system_action *action;
	uint32_t id;

	/* A notification with an action, when it has one. */
	if (command != NULL)
		flags |= KWL_NOTIFY_ACTION;
	id = kwl_notify_post_system(server, title, body, flags);
	if (id == 0U || command == NULL)
		return id;

	/* Its action, in the next entry. */
	action = &notify_system_actions[notify_system_next];
	notify_system_next = (notify_system_next + 1U) % NOTIFY_SYSTEM_ACTIONS;
	action->id = id;
	action->client = 0U;
	(void)snprintf(action->command, sizeof(action->command), "%s", command);

	/* Succeeded: its number. */
	return id;
}

/*
 * Posts a notification of the compositor's own under an application's
 * name (ws197-p004c), whose body's click starts a command (NULL: no
 * action), with what the lock screen shows of it (NULL: nothing).
 * Returns its number, or 0 when it could not be kept.
 */
uint32_t
kwl_notify_app_post(
	struct kwl_server *server,
	const char *app,
	const char *title,
	const char *body,
	const char *command,
	const char *lock_text)
{
	struct notify_system_action *action;
	unsigned flags;
	uint32_t id;

	/* A notification with an action, when it has one. */
	flags = 0U;
	if (command != NULL)
		flags |= KWL_NOTIFY_ACTION;
	id = kwl_notify_post_as(server, app, title, body, flags, lock_text);
	if (id == 0U || command == NULL)
		return id;

	/* Its action, in the next entry. */
	action = &notify_system_actions[notify_system_next];
	notify_system_next = (notify_system_next + 1U) % NOTIFY_SYSTEM_ACTIONS;
	action->id = id;
	action->client = 0U;
	(void)snprintf(action->command, sizeof(action->command), "%s", command);

	/* Succeeded: its number. */
	return id;
}

/*
 * Offers to end a client that is not responding and whose window was asked
 * to close: a notification whose body's click kills its process.  A client
 * has one offer at a time; an earlier one is taken down and posted again,
 * so that a press after it was dismissed brings it back.
 */
void
kwl_notify_client_stuck(
	struct kwl_client *client)
{
	char title[KWL_NOTIFY_TITLE_MAX + 1U];
	const struct kwl_object *object;
	struct notify_system_action *action;
	const char *name;
	pid_t pid;
	uint32_t id;
	unsigned index;
	int error;

	/* The input method is the compositor's own, and a failed client goes by itself. */
	if (client->ime != 0U || client->fatal)
		return;

	/* The process behind the connection, which must be one that may be ended. */
	error = notify_client_pid(client, &pid);
	if (error != 0) {
		printf("KWL STUCK client=%llu pid=-1 errno=%d\n", (unsigned long long)client->number, error);
		return;
	}

	/* An earlier offer for this client is taken down. */
	for (index = 0U; index < NOTIFY_SYSTEM_ACTIONS; index++) {
		action = &notify_system_actions[index];
		if (action->id == 0U || action->client != client->number)
			continue;

		/* A notification already gone is refused (ENOENT), which changes nothing. */
		(void)kwl_notify_dismiss_id(client->server, action->id);
		action->id = 0U;
	}

	/* The window's title names the client. */
	name = NULL;
	for (object = client->objects; object != NULL; object = object->next) {
		if (object->kind == KWL_SURFACE && !object->dead && object->title[0] != '\0') {
			name = object->title;
			break;
		}
	}

	/* A client whose windows have no title is called a window. */
	if (name == NULL)
		name = kl_tr("Window");

	/* The offer. */
	(void)kl_tr_format(title, sizeof(title), kl_tr("{1} is not responding"), name, (const char *)NULL);
	id = kwl_notify_post_system(client->server, title, kl_tr("Click here to force it to quit. Unsaved work in it is lost."), KWL_NOTIFY_ACTION | KWL_NOTIFY_URGENT);
	if (id == 0U)
		return;

	/* Its action, in the next entry. */
	action = &notify_system_actions[notify_system_next];
	notify_system_next = (notify_system_next + 1U) % NOTIFY_SYSTEM_ACTIONS;
	action->id = id;
	action->client = client->number;
	action->command[0] = '\0';
	printf("KWL STUCK client=%llu pid=%ld notification=%u\n", (unsigned long long)client->number, (long)pid, id);
}

/*
 * Runs the action of a compositor's notification whose body was clicked
 * (kwl_notify_activate): its command is started, or the client it offered
 * to end is ended.
 */
void
kwl_notify_system_activated(
	struct kwl_server *server,
	uint32_t id)
{
	unsigned index;
	char *line;
	int error;

	/* The notification's action, if it has one. */
	for (index = 0U; index < NOTIFY_SYSTEM_ACTIONS; index++) {
		if (notify_system_actions[index].id != id || id == 0U)
			continue;

		/* The offer to end a client that does not respond. */
		if (notify_system_actions[index].client != 0U) {
			notify_client_end(server, notify_system_actions[index].client);
			notify_system_actions[index].id = 0U;
			notify_system_actions[index].client = 0U;
			return;
		}

		/* Its command, started once. */
		line = malloc(strlen(notify_system_actions[index].command) + 64U);
		if (line != NULL)
			(void)sprintf(line, "KWL NOTIFY system-action id=%u command=\"%s\"", id, notify_system_actions[index].command);
		error = kwl_spawn(server, notify_system_actions[index].command, notify_system_started, line);
		if (error != 0) {
			printf("KWL NOTIFY system-action id=%u command=\"%s\" pid=-1 errno=%d\n", id, notify_system_actions[index].command, error);
			free(line);
		}
		notify_system_actions[index].id = 0U;
		return;
	}
}

/*
 * Warns of a low battery from the power state just read (the backend's,
 * kwl_power_read): on the battery, an urgent notification at 10% and
 * another at 5%, each once until the machine charges or the charge is
 * back above its mark.
 */
void
kwl_notify_battery(
	struct kwl_server *server)
{
	char body[KWL_NOTIFY_BODY_MAX + 1U];
	char percent[16];
	int charge;

	/* Charging, or on the mains, or no battery: the warnings may come again later. */
	charge = server->power.percent;
	if (charge < 0 || server->power.charging != 0U || server->power.source != KL_BACKEND_POWER_SOURCE_BATTERY) {
		notify_battery_low = 0;
		notify_battery_critical = 0;
		return;
	}

	/* Back above a mark, its warning may come again. */
	if (charge > NOTIFY_BATTERY_LOW)
		notify_battery_low = 0;
	if (charge > NOTIFY_BATTERY_CRITICAL)
		notify_battery_critical = 0;

	/* The charge left, for the body. */
	(void)snprintf(percent, sizeof(percent), "%d", charge);
	(void)kl_tr_format(body, sizeof(body), kl_tr("{1}% of the battery is left"), percent, (const char *)NULL);

	/* Critically low: once (and the low warning with it). */
	if (charge <= NOTIFY_BATTERY_CRITICAL && !notify_battery_critical) {
		notify_battery_critical = 1;
		notify_battery_low = 1;
		(void)kwl_notify_system_post(server, kl_tr("Battery critically low"), body, KWL_NOTIFY_URGENT, NULL);
		printf("KWL NOTIFY battery percent=%d level=critical\n", charge);
		return;
	}

	/* Low: once. */
	if (charge <= NOTIFY_BATTERY_LOW && !notify_battery_low) {
		notify_battery_low = 1;
		(void)kwl_notify_system_post(server, kl_tr("Battery low"), body, KWL_NOTIFY_URGENT, NULL);
		printf("KWL NOTIFY battery percent=%d level=low\n", charge);
	}
}

/*
 * A mounted volume stopped taking writes because its disk failed: every save
 * on it fails until it is mounted again, which an urgent notification tells
 * once.  place is where it is mounted; "/" is the system's own.
 */
void
kwl_backend_volume_stopped(
	void *data,
	const char *place)
{
	char body[KWL_NOTIFY_BODY_MAX + 1U];
	struct kwl_server *server;
	int differs;

	/* The system's volume is mounted again only by a restart, another one also by connecting it again. */
	server = data;
	differs = strcmp(place, "/");
	if (differs == 0) {
		(void)snprintf(body, sizeof(body), "%s", kl_tr("The disk of this computer failed, and nothing can be saved. Restart the computer."));
	} else {
		(void)kl_tr_format(body, sizeof(body), kl_tr("The disk failed, and nothing can be saved in {1}. Eject it and connect it again, or restart the computer."), place, (const char *)NULL);
	}

	/* One notification, over what is shown. */
	(void)kwl_notify_system_post(server, kl_tr("Files cannot be saved"), body, KWL_NOTIFY_URGENT, NULL);
	printf("KWL NOTIFY volume stopped place=%s\n", place);
}

/* Logs a notification's action started (the line made when it was asked, with the process ID or -1 and the errno). */
static void
notify_system_started(
	struct kwl_server *server,
	pid_t pid,
	int error,
	void *context)
{
	char *line;

	/* The line, then it goes. */
	(void)server;
	line = context;
	if (line == NULL)
		return;
	if (error != 0)
		printf("%s pid=-1 errno=%d\n", line, error);
	else
		printf("%s pid=%ld\n", line, (long)pid);
	free(line);
}

/* Gives the process of a client's connection, refusing one that must not be ended (0 or an errno). */
static int
notify_client_pid(
	const struct kwl_client *client,
	pid_t *pid)
{
	int error;

	/* What the kernel says of the connection's peer. */
	error = kl_backend_peer_pid(client->fd, pid);
	if (error != 0)
		return error;

	/* Neither the first process, nor a process group, nor the compositor itself. */
	if (*pid <= 1 || *pid == getpid())
		return EPERM;

	/* Succeeded: the process may be ended. */
	return 0;
}

/* Ends the client of a number whose offer was clicked, unless it has gone or answers again. */
static void
notify_client_end(
	struct kwl_server *server,
	uint64_t number)
{
	struct kwl_client *client;
	pid_t pid;
	int error;
	int result;

	/* The client, still connected. */
	for (client = server->clients; client != NULL; client = client->next) {
		if (client->number == number && !client->fatal)
			break;
	}

	/* A client that has gone needs nothing. */
	if (client == NULL)
		return;

	/* One that answers again is left running. */
	if (client->unresponsive == 0U) {
		printf("KWL STUCK end client=%llu responsive\n", (unsigned long long)number);
		return;
	}

	/* The connection's process as it is now. */
	error = notify_client_pid(client, &pid);
	if (error != 0) {
		printf("KWL STUCK end client=%llu pid=-1 errno=%d\n", (unsigned long long)number, error);
		return;
	}

	/*
	 * SIGKILL: a stuck or stopped process cannot act on SIGTERM.  The
	 * connection closes with the process, and its windows go as they do
	 * then.
	 */
	error = 0;
	result = kill(pid, SIGKILL);
	if (result != 0)
		error = errno;
	printf("KWL STUCK end client=%llu pid=%ld errno=%d\n", (unsigned long long)number, (long)pid, error);
}
