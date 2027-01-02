/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * cloudsync: the daemon that shows the files of online accounts as folders in
 * ~/Cloud of the home (~/Cloud/OneDrive, ~/Cloud/Google Drive) and keeps them
 * and the service alike.  The compositor starts it when an account is used for
 * storage (docs/architecture/cloud-storage.md).
 *
 * The loop, the account threads and the control socket are libonline's; run.c
 * puts each account together, and this file gives the loop the kind's table.
 */

#include "userland/desktop/cloudsync/control.h"
#include "userland/desktop/cloudsync/run.h"
#include "userland/desktop/cloudsync/stream.h"

#include "userland/desktop/cloudsync/gdrive.h"

#include <keiland/keiland_online_account.h>

#include <errno.h>
#include <syslog.h>

#define CLOUD_PARALLEL		9U	/* three fetches, the round, three senders, two for the stream */
#define CLOUD_FRONT_MS		30000
#define CLOUD_BACK_MS		300000
#define CLOUD_BATTERY_MS	900000

static unsigned cloud_budget(unsigned service);
static int cloud_urgent(struct ol_worker *worker, unsigned op, struct mj_value *json, struct mj_value **answer);
static int cloud_command(struct ol_worker *worker, unsigned op, struct mj_value *json, struct mj_value **answer);

static struct ol_daemon_kind kind = {
	.name = "cloud",
	.use = KL_ONLINE_USE_STORAGE,
	.parallel = CLOUD_PARALLEL,
	.budget = cloud_budget,
	.begin = cl_run_begin,
	.round = cl_run_round,
	.end = cl_run_end,
	.front_ms = CLOUD_FRONT_MS,
	.back_ms = CLOUD_BACK_MS,
	.battery_ms = CLOUD_BATTERY_MS,
	.command = cloud_command,
	.urgent = cloud_urgent,
	.unsent = cl_leave_unsent,
	.keep = cl_leave_keep,
	.forget = cl_leave_forget,
	.hold = cl_leave_hold
};

/*
 * Runs the daemon until it is told to end or no account needs it.
 */
int
main(
	int argc,
	char **argv)
{
	int status;

	/* The name its lines have in the system log. */
	openlog("cloudsync", 0, LOG_USER);

	/* The services' addresses and the queue's functions, then libonline's loop. */
	kind.services = cl_services(&kind.service_count);
	kind.queue = cl_run_queue_ops();
	status = ol_daemon_main(&kind, argc, argv);

	/* The accounts have ended; the stream's connections and its socket go too. */
	cl_stream_end();

	/* Succeeded: the loop's own exit status. */
	return status;
}

/* The requests a minute allowed: Google counts them per user. */
static unsigned
cloud_budget(
	unsigned service)
{
	if (service == KL_ONLINE_SERVICE_GOOGLE)
		return CL_GDRIVE_BUDGET;

	return 0U;
}

/* Answers the kind's operations on the main thread and at once: where the accounts are mounted, and the rest (control.c). */
static int
cloud_urgent(
	struct ol_worker *worker,
	unsigned op,
	struct mj_value *json,
	struct mj_value **answer)
{
	struct mj_value *made;
	int error;

	/* The rows, the marks and what the windows ask for. */
	if (op != CL_OP_MOUNTS) {
		error = cl_control(worker, op, json, answer);
		return error;
	}
	made = mj_new(MJ_OBJECT);
	if (made == NULL)
		return ENOMEM;
	error = cl_run_mounts(made);
	if (error != 0) {
		mj_free(made);
		return error;
	}
	*answer = made;

	/* Succeeded: the answer is made. */
	return 0;
}

/* Answers what takes long, on the daemon's thread for commands, one at a time in the order they came: downloading, and moving files into the home. */
static int
cloud_command(
	struct ol_worker *worker,
	unsigned op,
	struct mj_value *json,
	struct mj_value **answer)
{
	int error;

	/* Every account is reached through cl_run_each. */
	(void)worker;
	error = cl_control_command(op, json, answer);
	return error;
}
