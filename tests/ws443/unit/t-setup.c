/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The test of the worker's step machine, the pure function that turns the
 * state of the job and an event into the next state and job.
 *
 * Every expected value is written from the rules, not from the function: a
 * step of the set-up moves LINK_UP to ENUMERATING to CODEC_IDENTIFIED to
 * SETUP_DONE1 to FW_ROOT to CODEC_BOOTED to STREAMS to PUBLISHED to AMPS to
 * READY, and a rebuild or a recovery of the amplifier step ends in AMPS and
 * then READY; a failed
 * set-up ends in SETUP_FAILED; a failed restart is tried again until the
 * third failure, which ends in BROKEN; an interrupted
 * job is taken up again from the state it left unless a stop, a suspend or
 * another job's request is waiting; and a bus reset is asked for whenever
 * the state after the link came up is not LINK_UP itself.
 */

#include <errno.h>
#include <string.h>

#include "ace-internal.h"
#include "check.h"
#include "fake-kern.h"

/*
 * Runs one decision and compares it with the expectation.
 */
static void
decide(
	enum ace_ctl_state state,
	unsigned flags,
	enum ace_setup_job job,
	unsigned restart_attempt,
	enum ace_setup_event_kind kind,
	unsigned requests,
	enum ace_ctl_state next,
	enum ace_setup_job next_job,
	unsigned bus_reset)
{
	struct ace_setup_state now;
	struct ace_setup_event event;
	struct ace_setup_action action;

	memset(&now, 0, sizeof(now));
	memset(&event, 0, sizeof(event));
	memset(&action, 0xAA, sizeof(action));
	now.state = state;
	now.flags = flags;
	now.job = job;
	now.restart_attempt = restart_attempt;
	event.kind = kind;
	event.requests = requests;
	CHECK_EQ_INT(ace_setup_next(&now, &event, &action), 0);
	CHECK_EQ_INT(action.next, next);
	CHECK_EQ_INT(action.job, next_job);
	CHECK_EQ_INT(action.bus_reset, bus_reset);
	CHECK_EQ_INT(action.requests, 0);
}

/*
 * Runs one decision for the recovery job, which depends on the record of
 * the recovery as well.
 */
static void
decide_recover(
	enum ace_ctl_state state,
	enum ace_ctl_state recover_from,
	unsigned recover_attempt,
	unsigned bus_reset_done,
	enum ace_setup_event_kind kind,
	enum ace_ctl_state next,
	enum ace_setup_job next_job,
	unsigned bus_reset)
{
	struct ace_setup_state now;
	struct ace_setup_event event;
	struct ace_setup_action action;

	memset(&now, 0, sizeof(now));
	memset(&event, 0, sizeof(event));
	memset(&action, 0xAA, sizeof(action));
	now.state = state;
	now.job = ACE_JOB_RECOVER;
	now.recover_from = recover_from;
	now.recover_attempt = recover_attempt;
	now.bus_reset_done = bus_reset_done;
	event.kind = kind;
	CHECK_EQ_INT(ace_setup_next(&now, &event, &action), 0);
	CHECK_EQ_INT(action.next, next);
	CHECK_EQ_INT(action.job, next_job);
	CHECK_EQ_INT(action.bus_reset, bus_reset);
	CHECK_EQ_INT(action.requests, 0);
}

static void
test_stage_done(void)
{
	/* The set-up walks the three states of the first stage. */
	decide(ACE_STATE_LINK_UP, 0, ACE_JOB_SETUP, 0, ACE_SETUP_STAGE_DONE, 0,
	       ACE_STATE_ENUMERATING, ACE_JOB_SETUP, 0);
	decide(ACE_STATE_ENUMERATING, 0, ACE_JOB_SETUP, 0, ACE_SETUP_STAGE_DONE, 0,
	       ACE_STATE_CODEC_IDENTIFIED, ACE_JOB_SETUP, 0);
	decide(ACE_STATE_CODEC_IDENTIFIED, 0, ACE_JOB_SETUP, 0, ACE_SETUP_STAGE_DONE, 0,
	       ACE_STATE_SETUP_DONE1, ACE_JOB_SETUP, 0);

	/* The second stage follows without resting: boot, streams, publish. */
	decide(ACE_STATE_SETUP_DONE1, 0, ACE_JOB_SETUP, 0, ACE_SETUP_STAGE_DONE, 0,
	       ACE_STATE_FW_ROOT, ACE_JOB_SETUP, 0);
	decide(ACE_STATE_FW_ROOT, 0, ACE_JOB_SETUP, 0, ACE_SETUP_STAGE_DONE, 0,
	       ACE_STATE_CODEC_BOOTED, ACE_JOB_SETUP, 0);
	decide(ACE_STATE_CODEC_BOOTED, 0, ACE_JOB_SETUP, 0, ACE_SETUP_STAGE_DONE, 0,
	       ACE_STATE_STREAMS, ACE_JOB_SETUP, 0);
	decide(ACE_STATE_STREAMS, 0, ACE_JOB_SETUP, 0, ACE_SETUP_STAGE_DONE, 0,
	       ACE_STATE_PUBLISHED, ACE_JOB_SETUP, 0);

	/* The amplifiers follow the publish without a point to stop at, and end the set-up. */
	decide(ACE_STATE_PUBLISHED, 0, ACE_JOB_SETUP, 0, ACE_SETUP_STAGE_DONE, 0,
	       ACE_STATE_AMPS, ACE_JOB_SETUP, 0);
	decide(ACE_STATE_AMPS, 0, ACE_JOB_SETUP, 0, ACE_SETUP_STAGE_DONE, 0,
	       ACE_STATE_READY, ACE_JOB_NONE, 0);

	/* A restart that worked starts the set-up from the link. */
	decide(ACE_STATE_RESTARTING, 0, ACE_JOB_RESTART, 1, ACE_SETUP_STAGE_DONE, 0,
	       ACE_STATE_LINK_UP, ACE_JOB_SETUP, 0);

	/* The resume job named in the event decides what follows the restart. */
	decide(ACE_STATE_RESTARTING, 0, ACE_JOB_RESTART, 1, ACE_SETUP_STAGE_DONE,
	       ACE_REQ_REBUILD, ACE_STATE_REBUILDING, ACE_JOB_REBUILD, 0);

	/* A rebuild that worked goes on to the amplifiers, which end it. */
	decide(ACE_STATE_REBUILDING, 0, ACE_JOB_REBUILD, 0, ACE_SETUP_STAGE_DONE, 0,
	       ACE_STATE_AMPS, ACE_JOB_NONE, 0);
	decide(ACE_STATE_AMPS, 0, ACE_JOB_REBUILD, 0, ACE_SETUP_STAGE_DONE, 0,
	       ACE_STATE_READY, ACE_JOB_NONE, 0);

	/* A rebuild's step in any other state changes nothing. */
	decide(ACE_STATE_READY, 0, ACE_JOB_REBUILD, 0, ACE_SETUP_STAGE_DONE, 0,
	       ACE_STATE_READY, ACE_JOB_NONE, 0);

	/* A recovery that worked returns to the state it started from. */
	decide_recover(ACE_STATE_RECOVERING, ACE_STATE_PUBLISHED, 0, 0, ACE_SETUP_STAGE_DONE,
		       ACE_STATE_PUBLISHED, ACE_JOB_NONE, 0);
	decide_recover(ACE_STATE_RECOVERING, ACE_STATE_READY, 2, 1, ACE_SETUP_STAGE_DONE,
		       ACE_STATE_READY, ACE_JOB_NONE, 0);
	decide_recover(ACE_STATE_RECOVERING, ACE_STATE_AMPS, 1, 0, ACE_SETUP_STAGE_DONE,
		       ACE_STATE_AMPS, ACE_JOB_NONE, 0);

	/* The amplifier step of a recovery ends in READY, as every other. */
	decide_recover(ACE_STATE_AMPS, ACE_STATE_AMPS, 1, 0, ACE_SETUP_STAGE_DONE,
		       ACE_STATE_READY, ACE_JOB_NONE, 0);

	/* A recovery's step outside RECOVERING changes nothing. */
	decide_recover(ACE_STATE_READY, ACE_STATE_PUBLISHED, 0, 0, ACE_SETUP_STAGE_DONE,
		       ACE_STATE_READY, ACE_JOB_NONE, 0);
}

static void
test_stage_failed(void)
{
	/* A failed set-up stops in SETUP_FAILED, whichever step failed. */
	decide(ACE_STATE_LINK_UP, 0, ACE_JOB_SETUP, 0, ACE_SETUP_STAGE_FAILED, 0,
	       ACE_STATE_SETUP_FAILED, ACE_JOB_NONE, 0);
	decide(ACE_STATE_ENUMERATING, 0, ACE_JOB_SETUP, 0, ACE_SETUP_STAGE_FAILED, 0,
	       ACE_STATE_SETUP_FAILED, ACE_JOB_NONE, 0);
	decide(ACE_STATE_CODEC_IDENTIFIED, 0, ACE_JOB_SETUP, 0, ACE_SETUP_STAGE_FAILED, 0,
	       ACE_STATE_SETUP_FAILED, ACE_JOB_NONE, 0);

	/* The first and second failure of a restart try again. */
	decide(ACE_STATE_RESTARTING, 0, ACE_JOB_RESTART, 1, ACE_SETUP_STAGE_FAILED, 0,
	       ACE_STATE_RESTARTING, ACE_JOB_RESTART, 0);
	decide(ACE_STATE_RESTARTING, 0, ACE_JOB_RESTART, 2, ACE_SETUP_STAGE_FAILED, 0,
	       ACE_STATE_RESTARTING, ACE_JOB_RESTART, 0);

	/* The third failure gives up. */
	decide(ACE_STATE_RESTARTING, 0, ACE_JOB_RESTART, 3, ACE_SETUP_STAGE_FAILED, 0,
	       ACE_STATE_BROKEN, ACE_JOB_NONE, 0);

	/* A failed rebuild is recovered, the recovery starting with a reset of the bus. */
	decide(ACE_STATE_REBUILDING, 0, ACE_JOB_REBUILD, 0, ACE_SETUP_STAGE_FAILED, 0,
	       ACE_STATE_RECOVERING, ACE_JOB_RECOVER, 1);
}

static void
test_recover_failed(void)
{
	unsigned attempt;

	/* The first and second failure look for the peripheral again, without a reset. */
	for (attempt = 1; attempt < 3; attempt++)
		decide_recover(ACE_STATE_RECOVERING, ACE_STATE_PUBLISHED, attempt, 0, ACE_SETUP_STAGE_FAILED,
			       ACE_STATE_RECOVERING, ACE_JOB_RECOVER, 0);

	/* The third failure asks for the bus to be reset. */
	decide_recover(ACE_STATE_RECOVERING, ACE_STATE_PUBLISHED, 3, 0, ACE_SETUP_STAGE_FAILED,
		       ACE_STATE_RECOVERING, ACE_JOB_RECOVER, 1);
	decide_recover(ACE_STATE_RECOVERING, ACE_STATE_READY, 3, 0, ACE_SETUP_STAGE_FAILED,
		       ACE_STATE_RECOVERING, ACE_JOB_RECOVER, 1);

	/* A failure after the bus was reset gives up, whatever the count says. */
	for (attempt = 0; attempt <= 3; attempt++)
		decide_recover(ACE_STATE_RECOVERING, ACE_STATE_PUBLISHED, attempt, 1, ACE_SETUP_STAGE_FAILED,
			       ACE_STATE_BROKEN, ACE_JOB_NONE, 0);

	/* A cancelled recovery stays where it was. */
	decide_recover(ACE_STATE_RECOVERING, ACE_STATE_PUBLISHED, 1, 0, ACE_SETUP_CANCELLED,
		       ACE_STATE_RECOVERING, ACE_JOB_NONE, 0);
}

static void
test_cancelled(void)
{
	/* A cancelled job leaves the state and ends; the next turn takes it up. */
	decide(ACE_STATE_ENUMERATING, 0, ACE_JOB_SETUP, 0, ACE_SETUP_CANCELLED, 0,
	       ACE_STATE_ENUMERATING, ACE_JOB_NONE, 0);
	decide(ACE_STATE_RESTARTING, 0, ACE_JOB_RESTART, 2, ACE_SETUP_CANCELLED, 0,
	       ACE_STATE_RESTARTING, ACE_JOB_NONE, 0);
}

/* The states that name a job to take up, and the job. */
static void
test_woke_jobs(void)
{
	enum ace_ctl_state state;

	/* The three jobs of their own state. */
	decide(ACE_STATE_RESTARTING, 0, ACE_JOB_NONE, 2, ACE_SETUP_WOKE, 0,
	       ACE_STATE_RESTARTING, ACE_JOB_RESTART, 0);
	decide(ACE_STATE_REBUILDING, 0, ACE_JOB_NONE, 0, ACE_SETUP_WOKE, 0,
	       ACE_STATE_REBUILDING, ACE_JOB_REBUILD, 0);
	decide(ACE_STATE_RECOVERING, 0, ACE_JOB_NONE, 0, ACE_SETUP_WOKE, 0,
	       ACE_STATE_RECOVERING, ACE_JOB_RECOVER, 0);

	/* From the link-up state the set-up goes on without a bus reset. */
	decide(ACE_STATE_LINK_UP, 0, ACE_JOB_NONE, 0, ACE_SETUP_WOKE, 0,
	       ACE_STATE_LINK_UP, ACE_JOB_SETUP, 0);

	/* From a later step of the set-up it starts again with a bus reset. */
	decide(ACE_STATE_ENUMERATING, 0, ACE_JOB_NONE, 0, ACE_SETUP_WOKE, 0,
	       ACE_STATE_LINK_UP, ACE_JOB_SETUP, 1);
	decide(ACE_STATE_CODEC_IDENTIFIED, 0, ACE_JOB_NONE, 0, ACE_SETUP_WOKE, 0,
	       ACE_STATE_LINK_UP, ACE_JOB_SETUP, 1);
	decide(ACE_STATE_FW_ROOT, 0, ACE_JOB_NONE, 0, ACE_SETUP_WOKE, 0,
	       ACE_STATE_LINK_UP, ACE_JOB_SETUP, 1);
	decide(ACE_STATE_CODEC_BOOTED, 0, ACE_JOB_NONE, 0, ACE_SETUP_WOKE, 0,
	       ACE_STATE_LINK_UP, ACE_JOB_SETUP, 1);
	decide(ACE_STATE_STREAMS, 0, ACE_JOB_NONE, 0, ACE_SETUP_WOKE, 0,
	       ACE_STATE_LINK_UP, ACE_JOB_SETUP, 1);

	/* The amplifier step is recovered, not set up again. */
	decide(ACE_STATE_AMPS, 0, ACE_JOB_NONE, 0, ACE_SETUP_WOKE, 0,
	       ACE_STATE_AMPS, ACE_JOB_RECOVER, 0);

	/* The resting states take nothing up. */
	for (state = ACE_STATE_UNBOUND; state <= ACE_STATE_WORKER; state++)
		decide(state, 0, ACE_JOB_NONE, 0, ACE_SETUP_WOKE, 0, state, ACE_JOB_NONE, 0);
	decide(ACE_STATE_SETUP_DONE1, 0, ACE_JOB_NONE, 0, ACE_SETUP_WOKE, 0,
	       ACE_STATE_SETUP_DONE1, ACE_JOB_NONE, 0);
	decide(ACE_STATE_PUBLISHED, 0, ACE_JOB_NONE, 0, ACE_SETUP_WOKE, 0,
	       ACE_STATE_PUBLISHED, ACE_JOB_NONE, 0);
	decide(ACE_STATE_READY, 0, ACE_JOB_NONE, 0, ACE_SETUP_WOKE, 0,
	       ACE_STATE_READY, ACE_JOB_NONE, 0);
	decide(ACE_STATE_SETUP_FAILED, 0, ACE_JOB_NONE, 0, ACE_SETUP_WOKE, 0,
	       ACE_STATE_SETUP_FAILED, ACE_JOB_NONE, 0);
	decide(ACE_STATE_BROKEN, 0, ACE_JOB_NONE, 0, ACE_SETUP_WOKE, 0,
	       ACE_STATE_BROKEN, ACE_JOB_NONE, 0);
	decide(ACE_STATE_SUSPENDED, 0, ACE_JOB_NONE, 0, ACE_SETUP_WOKE, 0,
	       ACE_STATE_SUSPENDED, ACE_JOB_NONE, 0);
	decide(ACE_STATE_STOPPING, 0, ACE_JOB_NONE, 0, ACE_SETUP_WOKE, 0,
	       ACE_STATE_STOPPING, ACE_JOB_NONE, 0);
	decide(ACE_STATE_STOPPED, 0, ACE_JOB_NONE, 0, ACE_SETUP_WOKE, 0,
	       ACE_STATE_STOPPED, ACE_JOB_NONE, 0);
	decide(ACE_STATE_DETACH_FAILED, 0, ACE_JOB_NONE, 0, ACE_SETUP_WOKE, 0,
	       ACE_STATE_DETACH_FAILED, ACE_JOB_NONE, 0);
}

static void
test_woke_blocked(void)
{
	unsigned blockers[5];
	unsigned index;

	blockers[0] = ACE_REQ_STOP;
	blockers[1] = ACE_REQ_SETUP;
	blockers[2] = ACE_REQ_REBUILD;
	blockers[3] = ACE_REQ_RESTART;
	blockers[4] = ACE_REQ_RECOVER;

	/* A stop or a request for any job keeps the worker from taking one up. */
	for (index = 0; index < 5; index++) {
		decide(ACE_STATE_RESTARTING, 0, ACE_JOB_NONE, 0, ACE_SETUP_WOKE,
		       blockers[index], ACE_STATE_RESTARTING, ACE_JOB_NONE, 0);
		decide(ACE_STATE_ENUMERATING, 0, ACE_JOB_NONE, 0, ACE_SETUP_WOKE,
		       blockers[index], ACE_STATE_ENUMERATING, ACE_JOB_NONE, 0);
	}

	/* So does a suspend in progress. */
	decide(ACE_STATE_REBUILDING, ACE_FLAG_SUSPENDING, ACE_JOB_NONE, 0, ACE_SETUP_WOKE, 0,
	       ACE_STATE_REBUILDING, ACE_JOB_NONE, 0);

	/* An event or an amplifier check does not: they are not jobs. */
	decide(ACE_STATE_RESTARTING, 0, ACE_JOB_NONE, 0, ACE_SETUP_WOKE,
	       ACE_REQ_EVENT | ACE_REQ_AMP_CHECK, ACE_STATE_RESTARTING, ACE_JOB_RESTART, 0);

	/* The other markers do not stop it either. */
	decide(ACE_STATE_RESTARTING, ACE_FLAG_LINK_ON | ACE_FLAG_DETACHING | ACE_FLAG_POLL_LCTL,
	       ACE_JOB_NONE, 0, ACE_SETUP_WOKE, 0,
	       ACE_STATE_RESTARTING, ACE_JOB_RESTART, 0);
}

static void
test_lost(void)
{
	enum ace_setup_event_kind kinds[2];
	unsigned index;

	kinds[0] = ACE_SETUP_LOST;
	kinds[1] = ACE_SETUP_TROUBLE;

	/* The two events lead to the same decision. */
	for (index = 0; index < 2; index++) {
		/* Before anything is published the set-up ends. */
		decide(ACE_STATE_LINK_UP, 0, ACE_JOB_SETUP, 0, kinds[index], 0,
		       ACE_STATE_SETUP_FAILED, ACE_JOB_NONE, 0);
		decide(ACE_STATE_ENUMERATING, 0, ACE_JOB_SETUP, 0, kinds[index], 0,
		       ACE_STATE_SETUP_FAILED, ACE_JOB_NONE, 0);
		decide(ACE_STATE_CODEC_IDENTIFIED, 0, ACE_JOB_NONE, 0, kinds[index], 0,
		       ACE_STATE_SETUP_FAILED, ACE_JOB_NONE, 0);
		decide(ACE_STATE_SETUP_DONE1, 0, ACE_JOB_NONE, 0, kinds[index], 0,
		       ACE_STATE_SETUP_FAILED, ACE_JOB_NONE, 0);
		decide(ACE_STATE_STREAMS, 0, ACE_JOB_NONE, 0, kinds[index], 0,
		       ACE_STATE_SETUP_FAILED, ACE_JOB_NONE, 0);

		/* After publishing the controller recovers. */
		decide(ACE_STATE_PUBLISHED, 0, ACE_JOB_NONE, 0, kinds[index], 0,
		       ACE_STATE_RECOVERING, ACE_JOB_RECOVER, 0);
		decide(ACE_STATE_AMPS, 0, ACE_JOB_NONE, 0, kinds[index], 0,
		       ACE_STATE_RECOVERING, ACE_JOB_RECOVER, 0);
		decide(ACE_STATE_READY, 0, ACE_JOB_NONE, 0, kinds[index], 0,
		       ACE_STATE_RECOVERING, ACE_JOB_RECOVER, 0);

		/* A state that has nothing to lose is left alone. */
		decide(ACE_STATE_SUSPENDED, 0, ACE_JOB_NONE, 0, kinds[index], 0,
		       ACE_STATE_SUSPENDED, ACE_JOB_NONE, 0);
		decide(ACE_STATE_BROKEN, 0, ACE_JOB_NONE, 0, kinds[index], 0,
		       ACE_STATE_BROKEN, ACE_JOB_NONE, 0);
		decide(ACE_STATE_RESTARTING, 0, ACE_JOB_NONE, 0, kinds[index], 0,
		       ACE_STATE_RESTARTING, ACE_JOB_NONE, 0);
	}
}

static void
test_arguments(void)
{
	struct ace_setup_state now;
	struct ace_setup_event event;
	struct ace_setup_action action;

	memset(&now, 0, sizeof(now));
	memset(&event, 0, sizeof(event));

	/* A missing argument and an event kind outside the list are refused. */
	CHECK_EQ_INT(ace_setup_next(NULL, &event, &action), EINVAL);
	CHECK_EQ_INT(ace_setup_next(&now, NULL, &action), EINVAL);
	CHECK_EQ_INT(ace_setup_next(&now, &event, NULL), EINVAL);
	event.kind = (enum ace_setup_event_kind)(ACE_SETUP_TROUBLE + 1);
	CHECK_EQ_INT(ace_setup_next(&now, &event, &action), EINVAL);
}

int
main(void)
{
	fake_kern_reset();
	test_stage_done();
	test_stage_failed();
	test_recover_failed();
	test_cancelled();
	test_woke_jobs();
	test_woke_blocked();
	test_lost();
	test_arguments();
	return fake_kern_finish() != 0;
}
