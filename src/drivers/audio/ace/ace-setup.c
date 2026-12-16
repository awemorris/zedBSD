/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The worker step machine of the Intel ACE audio driver.
 *
 * The worker thread calls ace_setup_run in a loop.  One turn honours a stop
 * request, quiesces for suspend, runs at most one job, serves the link
 * interrupt and re-enables it.  The decisions about the next state and job
 * are made by ace_setup_next, a pure function, so every transition can be
 * checked without hardware.
 */

#include <stddef.h>
#include <stdint.h>

#include <drivers/kapi/klog.h>
#include <drivers/kapi/clock.h>
#include <uapi/errno.h>

#include "ace-internal.h"
#include "ace-regs.h"

/*
 * How long the link settles before the peripheral is looked for, and how long
 * the enumeration waits for it to attach.
 */
#define ACE_SETUP_SETTLE_MS	100U
#define ACE_SETUP_ENUMERATE_MS	2000U

/*
 * The period of the link interrupt poll that replaces an interrupt that does
 * not arrive.
 */
#define ACE_SETUP_POLL_MS	10U

/*
 * How long the set-up waits for the root file system when the codec needs its
 * patch file, the largest patch file it reads, and where the file is.
 */
#define ACE_SETUP_ROOT_MS	30000U
#define ACE_SETUP_PATCH_MAX	0x100000U
#define ACE_SETUP_PATCH_PATH	"/lib/firmware/cs42l43.bin"

/* The volume a stream starts with, in percent. */
#define ACE_SETUP_VOLUME_DEFAULT 100U

/* How many failed restarts end in BROKEN. */
#define ACE_SETUP_RESTART_MAX	3U

/*
 * How long a restart waits before each of its attempts, in milliseconds.
 *
 * The first attempt follows quickly in case the failure was momentary; the
 * later ones give the platform more time.
 */
static const unsigned restart_wait_ms[ACE_SETUP_RESTART_MAX] = {
	100U,
	1000U,
	3000U
};

/* Forward declarations of the static functions. */
static void setup_quiesce_wait(struct ace_controller *ctl);
static enum ace_setup_job setup_step_locked(struct ace_controller *ctl, enum ace_setup_event_kind kind, int error, unsigned hint, struct ace_setup_action *action);
static enum ace_setup_job setup_step(struct ace_controller *ctl, enum ace_setup_event_kind kind, int error, unsigned hint, struct ace_setup_action *action);
static enum ace_setup_job setup_requeue(struct ace_controller *ctl, unsigned *bus_reset);
static void setup_run_job(struct ace_controller *ctl, enum ace_setup_job job, unsigned bus_reset, const struct ace_cancel *cancel);
static void setup_job(struct ace_controller *ctl, unsigned bus_reset, const struct ace_cancel *cancel);
static void setup_fail(struct ace_controller *ctl, const char *stage, int error);
static void setup_amps_probe(struct ace_controller *ctl);
static int setup_boot(struct ace_controller *ctl, const struct ace_cancel *cancel);
static int setup_streams(struct ace_controller *ctl);
static int setup_publish(struct ace_controller *ctl);
static int setup_bus_reset(struct ace_controller *ctl);
static enum ace_setup_job setup_restart(struct ace_controller *ctl, const struct ace_cancel *cancel);
static void setup_recover(struct ace_controller *ctl);
static unsigned setup_events(struct ace_controller *ctl);
static void setup_report_interrupts(struct ace_controller *ctl, unsigned *sdw);
static void next_stage_done(const struct ace_setup_state *state, const struct ace_setup_event *event, struct ace_setup_action *action);
static void next_stage_failed(const struct ace_setup_state *state, struct ace_setup_action *action);
static void next_woke(const struct ace_setup_state *state, const struct ace_setup_event *event, struct ace_setup_action *action);
static void next_lost(const struct ace_setup_state *state, struct ace_setup_action *action);

/*
 * Raises requests for the worker and wakes it.
 */
void
ace_setup_request(
	struct ace_controller *ctl,
	unsigned what)
{
	unsigned long irq_flags;

	/* Marks the requests and wakes the worker under the lock they share. */
	irq_flags = spin_lock_irqsave(&ctl->irq_lock);

	ctl->requests |= what;
	waitq_wake_all(&ctl->worker_wq);

	spin_unlock_irqrestore(&ctl->irq_lock, irq_flags);
}

/*
 * Fills the cancel port that jobs give to the layers below.
 */
void
ace_setup_cancel_init(
	struct ace_controller *ctl,
	struct ace_cancel *cancel)
{
	/* The port asks the controller whether a stop was requested. */
	cancel->requested = ace_setup_cancel_requested;
	cancel->context = ctl;
}

/*
 * Runs one turn of the worker.
 */
void
ace_setup_run(
	struct ace_controller *ctl)
{
	struct ace_cancel cancel;
	enum ace_setup_job job;
	unsigned bus_reset;
	unsigned served;
	unsigned flags;
	uint64_t observed;
	uint64_t deadline;
	unsigned long irq_flags;

	/* The turn starts with no job and with nothing served. */
	ace_setup_cancel_init(ctl, &cancel);
	job = ACE_JOB_NONE;
	bus_reset = 0;

	/*
	 * Looks at the markers and takes the request of the job.  The sequence
	 * of the wait queue is read first, so a wake that comes after this
	 * point is not lost when the worker sleeps at the end of the turn.
	 */
	irq_flags = spin_lock_irqsave(&ctl->irq_lock);

	observed = waitq_sequence(&ctl->worker_wq);

	/* A stop request ends the thread's loop. */
	if ((ctl->requests & ACE_REQ_STOP) != 0U) {
		spin_unlock_irqrestore(&ctl->irq_lock, irq_flags);

		return;
	}

	/* Suspend asks the worker to go quiet and stay quiet until resume. */
	if ((ctl->flags & ACE_FLAG_SUSPENDING) != 0U) {
		setup_quiesce_wait(ctl);
		spin_unlock_irqrestore(&ctl->irq_lock, irq_flags);

		return;
	}

	/*
	 * A request to abandon the job means nothing without suspend, and
	 * nothing needs an amplifier check yet.
	 */
	ctl->requests &= ~(ACE_REQ_STOP_JOB | ACE_REQ_AMP_CHECK);

	/*
	 * A stopped link makes the requests that need it meaningless: the
	 * hardware was stopped on purpose and is started again by a resume or
	 * a restart.
	 */
	if ((ctl->flags & ACE_FLAG_LINK_ON) == 0U)
		ctl->requests &= ~(ACE_REQ_RECOVER | ACE_REQ_EVENT);

	/* Takes the job to run, by priority: restart, rebuild, recover, set up. */
	if ((ctl->requests & ACE_REQ_RESTART) != 0U) {
		job = ACE_JOB_RESTART;
		ctl->requests &= ~ACE_REQ_RESTART;
	} else if ((ctl->requests & ACE_REQ_REBUILD) != 0U) {
		job = ACE_JOB_REBUILD;
		ctl->requests &= ~ACE_REQ_REBUILD;
	} else if ((ctl->requests & ACE_REQ_RECOVER) != 0U) {
		job = ACE_JOB_RECOVER;
		ctl->requests &= ~ACE_REQ_RECOVER;
	} else if ((ctl->requests & ACE_REQ_SETUP) != 0U) {
		job = ACE_JOB_SETUP;
		ctl->requests &= ~ACE_REQ_SETUP;
	}

	flags = ctl->flags;

	spin_unlock_irqrestore(&ctl->irq_lock, irq_flags);

	/* With no job requested, resumes the one an interruption left behind. */
	if (job == ACE_JOB_NONE)
		job = setup_requeue(ctl, &bus_reset);

	/* Runs the job, which may hand over to the next one in the same turn. */
	served = 0;
	if (job != ACE_JOB_NONE) {
		served = 1;
		setup_run_job(ctl, job, bus_reset, &cancel);
	}

	/* Serves the link interrupt, from its request or from the poll. */
	served |= setup_events(ctl);

	/* Brings the route in line with what the controller can serve now. */
	(void)ace_audio_route_update(ctl, &cancel);

	/* Gives the link interrupt back after serving it. */
	if (served != 0U)
		ace_pci_link_interrupt_restore(ctl);

	/*
	 * Sleeps until something is requested.  A poll of the link control
	 * register replaces the interrupt when the interrupt does not arrive,
	 * so the sleep is then short.
	 */
	if (served == 0U) {
		deadline = 0;
		if ((flags & ACE_FLAG_POLL_LCTL) != 0U)
			deadline = clock_ticks() + kern_ms_to_ticks(ACE_SETUP_POLL_MS);

		irq_flags = spin_lock_irqsave(&ctl->irq_lock);

		(void)waitq_sleep(&ctl->worker_wq, &ctl->irq_lock, observed, deadline, 0);

		spin_unlock_irqrestore(&ctl->irq_lock, irq_flags);
	}
}

/*
 * Asks the worker to stop its job and waits until it is quiescent.
 */
int
ace_setup_quiesce(
	struct ace_controller *ctl,
	unsigned timeout_ms)
{
	uint64_t deadline;
	uint64_t observed;
	uint64_t now;
	unsigned long irq_flags;
	int error;

	/* The wait ends at a fixed time however often the worker is woken. */
	deadline = clock_ticks() + kern_ms_to_ticks(timeout_ms);

	/* Marks the suspend and asks the job to stop, then wakes the worker. */
	irq_flags = spin_lock_irqsave(&ctl->irq_lock);

	ctl->flags |= ACE_FLAG_SUSPENDING;
	ctl->requests |= ACE_REQ_STOP_JOB;
	waitq_wake_all(&ctl->worker_wq);

	/*
	 * Waits for the worker's answer.  A controller without a worker has
	 * nothing to wait for.  The sequence is read before the marker, so the
	 * answer cannot slip in between.
	 */
	error = 0;
	for (;;) {
		observed = waitq_sequence(&ctl->quiesce_wq);

		/* The worker answered. */
		if ((ctl->flags & ACE_FLAG_QUIESCENT) != 0U)
			break;

		/* No worker exists to answer. */
		if (ctl->worker == NULL) {
			ctl->flags |= ACE_FLAG_QUIESCENT;
			break;
		}

		/* The worker did not answer in time. */
		now = clock_ticks();
		if (now >= deadline) {
			error = EBUSY;
			break;
		}

		(void)waitq_sleep(&ctl->quiesce_wq, &ctl->irq_lock, observed, deadline, 0);
	}

	spin_unlock_irqrestore(&ctl->irq_lock, irq_flags);

	/* Reports whether the worker is quiet. */
	if (error != 0)
		return error;

	/* Succeeded: the worker is quiescent. */
	return 0;
}

/*
 * Ends the quiescent state and starts a job.
 */
void
ace_setup_unquiesce(
	struct ace_controller *ctl,
	unsigned job)
{
	unsigned long irq_flags;

	ACE_ASSERT_HELD_VOID(&ctl->ctl_mutex);

	/*
	 * Clears the suspend markers and the request to abandon the job
	 * together, so the job that is asked for next is not cancelled at its
	 * start, then asks for that job.
	 */
	irq_flags = spin_lock_irqsave(&ctl->irq_lock);

	ctl->flags &= ~(ACE_FLAG_SUSPENDING | ACE_FLAG_QUIESCENT);
	ctl->requests &= ~ACE_REQ_STOP_JOB;
	if (job == (unsigned)ACE_JOB_SETUP)
		ctl->requests |= ACE_REQ_SETUP;
	else if (job == (unsigned)ACE_JOB_REBUILD)
		ctl->requests |= ACE_REQ_REBUILD;
	else if (job == (unsigned)ACE_JOB_RESTART)
		ctl->requests |= ACE_REQ_RESTART;
	waitq_wake_all(&ctl->worker_wq);

	spin_unlock_irqrestore(&ctl->irq_lock, irq_flags);

	/* Wakes the callers that wait for the controller to be ready again. */
	waitq_wake_all(&ctl->ready_wq);
}

/*
 * Changes the controller state and wakes the waiters.
 */
void
ace_setup_set_state(
	struct ace_controller *ctl,
	enum ace_ctl_state state)
{
	ACE_ASSERT_HELD_VOID(&ctl->ctl_mutex);

	/* Stores the state, then wakes whoever waits for it to change. */
	ctl->state = state;
	waitq_wake_all(&ctl->ready_wq);
}

/*
 * Waits until prepare or start may proceed.
 */
int
ace_setup_wait_ready(
	struct ace_controller *ctl,
	int capture,
	enum ace_ready_op op,
	unsigned timeout_ms)
{
	enum ace_stream_state stream_state;
	enum ace_ctl_state seen_state;
	unsigned seen_markers;
	unsigned markers;
	unsigned direction;
	unsigned waited;
	uint64_t observed;
	uint64_t started;
	uint64_t deadline;
	uint64_t now;
	int verdict;
	int error;

	ACE_ASSERT_HELD(&ctl->ctl_mutex);

	/* The first evaluation starts the deadline; the wait has not begun. */
	started = clock_ticks();
	deadline = started + kern_ms_to_ticks(timeout_ms);
	seen_state = ctl->state;
	seen_markers = ace_pci_flags(ctl) & (ACE_FLAG_SUSPENDING | ACE_FLAG_DETACHING);
	waited = 0;

	/*
	 * Evaluates the rule until it lets the caller go or fails.  The wake
	 * sequence is read before the state and the markers are looked at,
	 * so a change made after the look is not lost when the wait begins.
	 */
	for (;;) {
		observed = waitq_sequence(&ctl->ready_wq);

		markers = ace_pci_flags(ctl);
		verdict = ace_setup_ready_rule(ctl->state, markers);

		/* The rule says go ahead. */
		if (verdict == (int)ACE_READY_NOW)
			break;

		/* The rule says the operation cannot be done. */
		if (verdict == (int)ACE_READY_FAIL)
			return EIO;

		/*
		 * A change of the state or of the markers gives the wait a
		 * new full deadline, and so does every look while a suspend
		 * is under way, so the time spent suspended is not counted.
		 */
		now = clock_ticks();
		if (ctl->state != seen_state || (markers & (ACE_FLAG_SUSPENDING | ACE_FLAG_DETACHING)) != seen_markers ||
		    (markers & ACE_FLAG_SUSPENDING) != 0U) {
			seen_state = ctl->state;
			seen_markers = markers & (ACE_FLAG_SUSPENDING | ACE_FLAG_DETACHING);
			deadline = now + kern_ms_to_ticks(timeout_ms);
		}

		/* The state did not change for the whole time allowed. */
		if (now >= deadline)
			return ETIMEDOUT;

		/* Sleeps with ctl_mutex released until the state may have changed. */
		waited = 1;
		(void)mutex_wait(&ctl->ctl_mutex, &ctl->ready_wq, observed, deadline, 0);
	}

	/* A caller that had to wait tells how long it took, for the log. */
	if (waited != 0U)
		kern_logf("ace: wait ready %u ms\n",
			  (unsigned)kern_ticks_to_ms(clock_ticks() - started));

	/* Checks the stream of the direction against what the operation needs. */
	direction = capture != 0 ? 1U : 0U;
	stream_state = ctl->dir[direction].state;
	error = 0;

	if (op == ACE_READY_PREPARE) {
		/* Prepare is for a stream that is idle or already prepared. */
		if (stream_state == ACE_STREAM_RUNNING || stream_state == ACE_STREAM_STALLED)
			error = EBUSY;
	} else if (stream_state == ACE_STREAM_IDLE) {
		/* A reset voided the preparation, so the start cannot go on. */
		error = EIO;
	} else if (stream_state != ACE_STREAM_PREPARED) {
		/* A running or stalled stream cannot be started again. */
		error = EBUSY;
	}

	if (error != 0)
		return error;

	/* Succeeded: the controller is ready and the stream is in a fit state. */
	return 0;
}

/*
 * Tells whether the worker was asked to stop or abandon its job.
 */
int
ace_setup_cancel_requested(
	void *controller)
{
	struct ace_controller *ctl;
	unsigned requests;
	unsigned long irq_flags;

	/* Reads the requests under the lock that guards them. */
	ctl = controller;

	irq_flags = spin_lock_irqsave(&ctl->irq_lock);

	requests = ctl->requests;

	spin_unlock_irqrestore(&ctl->irq_lock, irq_flags);

	/* A stop or an abandon request is a request to cancel. */
	if ((requests & (ACE_REQ_STOP | ACE_REQ_STOP_JOB)) != 0U)
		return 1;

	/* Nothing asked the worker to stop. */
	return 0;
}

/*
 * Decides the next state and job for an event.
 */
int
ace_setup_next(
	const struct ace_setup_state *state,
	const struct ace_setup_event *event,
	struct ace_setup_action *action)
{
	/* Refuses a missing argument. */
	if (state == NULL || event == NULL || action == NULL)
		return EINVAL;

	/* Refuses a kind of event the machine does not know. */
	if ((unsigned)event->kind > (unsigned)ACE_SETUP_TROUBLE)
		return EINVAL;

	/* The default decision changes nothing and runs nothing. */
	action->next = state->state;
	action->job = ACE_JOB_NONE;
	action->requests = 0;
	action->bus_reset = 0;

	/* Decides by the kind of event. */
	switch (event->kind) {
	case ACE_SETUP_STAGE_DONE:
		next_stage_done(state, event, action);
		break;

	case ACE_SETUP_STAGE_FAILED:
		next_stage_failed(state, action);
		break;

	case ACE_SETUP_CANCELLED:
		/*
		 * An interrupted job leaves the state where it was; the next
		 * turn of the worker resumes the job from the state.
		 */
		break;

	case ACE_SETUP_WOKE:
		next_woke(state, event, action);
		break;

	case ACE_SETUP_LOST:
	case ACE_SETUP_TROUBLE:
		next_lost(state, action);
		break;
	}

	/* Succeeded: the action holds the decision. */
	return 0;
}

/*
 * Applies the ready rule to a state and the markers.
 */
int
ace_setup_ready_rule(
	enum ace_ctl_state state,
	unsigned flags)
{
	/* Detach has started: nothing new is allowed. */
	if ((flags & ACE_FLAG_DETACHING) != 0U)
		return (int)ACE_READY_FAIL;

	/* A suspend is under way: the state will change, so wait for it. */
	if ((flags & ACE_FLAG_SUSPENDING) != 0U)
		return (int)ACE_READY_WAIT;

	/* Otherwise the state decides. */
	switch (state) {
	case ACE_STATE_PUBLISHED:
	case ACE_STATE_AMPS:
	case ACE_STATE_READY:
		return (int)ACE_READY_NOW;

	case ACE_STATE_SUSPENDED:
	case ACE_STATE_RESTARTING:
	case ACE_STATE_REBUILDING:
	case ACE_STATE_RECOVERING:
		return (int)ACE_READY_WAIT;

	default:
		/* The other states, and any unknown value, cannot serve audio. */
		break;
	}

	/* Fails: the controller will not become ready by waiting. */
	return (int)ACE_READY_FAIL;
}

/*
 * Goes quiet for suspend and waits until the marker is gone.
 *
 * The caller holds irq_lock; it is released while sleeping.
 */
static void
setup_quiesce_wait(
	struct ace_controller *ctl)
{
	uint64_t observed;

	/*
	 * Tells the suspend that the worker is quiet and sleeps until resume
	 * or an unsuccessful suspend clears the marker, or the thread is asked
	 * to stop.  The sequence is read before the marker is looked at.
	 */
	ctl->flags |= ACE_FLAG_QUIESCENT;
	waitq_wake_all(&ctl->quiesce_wq);

	for (;;) {
		observed = waitq_sequence(&ctl->worker_wq);

		/* The thread is asked to stop. */
		if ((ctl->requests & ACE_REQ_STOP) != 0U)
			break;

		/* Resume or the end of a failed suspend woke the worker. */
		if ((ctl->flags & ACE_FLAG_SUSPENDING) == 0U)
			break;

		(void)waitq_sleep(&ctl->worker_wq, &ctl->irq_lock, observed, 0, 0);
	}
}

/*
 * Feeds one event to the step machine and applies the decision.
 *
 * The caller holds ctl_mutex.  hint carries the requests the decision may
 * depend on.  Returns the job to run next.
 */
static enum ace_setup_job
setup_step_locked(
	struct ace_controller *ctl,
	enum ace_setup_event_kind kind,
	int error,
	unsigned hint,
	struct ace_setup_action *action)
{
	struct ace_setup_state record;
	struct ace_setup_event event;
	int decided;

	/* Copies the record and fills in the state and the markers. */
	record = ctl->setup;
	record.state = ctl->state;
	record.flags = ace_pci_flags(ctl);

	/* Describes what happened. */
	event.kind = kind;
	event.error = error;
	event.requests = hint;

	/* Asks the machine what follows. */
	decided = ace_setup_next(&record, &event, action);
	if (decided != 0) {
		/* An undecidable event leaves everything as it was. */
		action->next = ctl->state;
		action->job = ACE_JOB_NONE;
		action->requests = 0;
		action->bus_reset = 0;
	}

	/* Applies the decision. */
	ace_setup_set_state(ctl, action->next);
	ctl->setup.job = action->job;

	/* Reports the job that follows. */
	return action->job;
}

/*
 * Feeds one event to the step machine under ctl_mutex.
 */
static enum ace_setup_job
setup_step(
	struct ace_controller *ctl,
	enum ace_setup_event_kind kind,
	int error,
	unsigned hint,
	struct ace_setup_action *action)
{
	enum ace_setup_job job;

	/* Decides and applies the decision with the state held steady. */
	mutex_lock(&ctl->ctl_mutex);

	job = setup_step_locked(ctl, kind, error, hint, action);

	mutex_unlock(&ctl->ctl_mutex);

	/* Reports the job that follows. */
	return job;
}

/*
 * Resumes the job an interruption left behind, judged from the state.
 *
 * Returns the job to run, or ACE_JOB_NONE.  *bus_reset says whether the
 * job must reset the bus first.
 */
static enum ace_setup_job
setup_requeue(
	struct ace_controller *ctl,
	unsigned *bus_reset)
{
	struct ace_setup_state record;
	struct ace_setup_event event;
	struct ace_setup_action action;
	unsigned long irq_flags;
	int decided;

	/*
	 * Reads the state under ctl_mutex, then the markers; a request or a
	 * suspend that arrived meanwhile makes the machine decide to do
	 * nothing.
	 */
	mutex_lock(&ctl->ctl_mutex);

	record = ctl->setup;
	record.state = ctl->state;

	irq_flags = spin_lock_irqsave(&ctl->irq_lock);

	record.flags = ctl->flags;
	event.requests = ctl->requests;

	spin_unlock_irqrestore(&ctl->irq_lock, irq_flags);

	event.kind = ACE_SETUP_WOKE;
	event.error = 0;

	/* Asks the machine whether a job was left unfinished. */
	decided = ace_setup_next(&record, &event, &action);
	if (decided != 0 || action.job == ACE_JOB_NONE) {
		mutex_unlock(&ctl->ctl_mutex);

		return ACE_JOB_NONE;
	}

	/* Enters the state the job continues from. */
	ace_setup_set_state(ctl, action.next);
	ctl->setup.job = action.job;

	mutex_unlock(&ctl->ctl_mutex);

	/* Passes on whether the bus must be reset first. */
	*bus_reset = action.bus_reset;

	/* Reports the job to run. */
	return action.job;
}

/*
 * Runs a job and the jobs it hands over to, until none is left.
 */
static void
setup_run_job(
	struct ace_controller *ctl,
	enum ace_setup_job job,
	unsigned bus_reset,
	const struct ace_cancel *cancel)
{
	/* Runs each job; a restart that succeeds names the job that follows. */
	while (job != ACE_JOB_NONE) {
		/* Records which job runs, for the machine's decisions. */
		mutex_lock(&ctl->ctl_mutex);
		ctl->setup.job = job;
		mutex_unlock(&ctl->ctl_mutex);

		if (job == ACE_JOB_SETUP) {
			setup_job(ctl, bus_reset, cancel);
			job = ACE_JOB_NONE;
		} else if (job == ACE_JOB_RESTART) {
			job = setup_restart(ctl, cancel);
			bus_reset = 0;
		} else if (job == ACE_JOB_RECOVER) {
			setup_recover(ctl);
			job = ACE_JOB_NONE;
		} else {
			/* No other job exists in this stage of the driver. */
			kern_logf("ace: job %u is not available\n", (unsigned)job);
			mutex_lock(&ctl->ctl_mutex);
			ctl->setup.job = ACE_JOB_NONE;
			mutex_unlock(&ctl->ctl_mutex);
			job = ACE_JOB_NONE;
		}
	}
}

/*
 * Resets the bus to its start: the manager is stopped and started again with
 * the frame it ran with.
 */
static int
setup_bus_reset(
	struct ace_controller *ctl)
{
	int error;

	/* Stops the manager so that the start finds it idle. */
	sdw_bus_stop(&ctl->bus);

	/* Starts it again; the bus forgets what it knew of the peripherals. */
	error = sdw_bus_start(&ctl->bus, &ctl->shape);
	if (error != 0)
		return error;

	/* Succeeded: the manager runs again. */
	return 0;
}

/*
 * Runs the set-up job: lets the link settle, waits for the peripheral,
 * identifies it, reads the amplifiers, boots the codec, takes the playback
 * stream and publishes the device node.
 */
static void
setup_job(
	struct ace_controller *ctl,
	unsigned bus_reset,
	const struct ace_cancel *cancel)
{
	struct ace_setup_action action;
	struct cs42l43_identity identity;
	const char *stage;
	uint64_t started;
	unsigned device;
	unsigned sdw;
	int error;

	/* Remembers when the job began, for the log. */
	started = clock_ticks();

	/* An interrupted job restarts from a bus that is reset. */
	stage = "bus-reset";
	if (bus_reset != 0U) {
		error = setup_bus_reset(ctl);
		if (error != 0) {
			setup_fail(ctl, stage, error);

			return;
		}
	}

	/* The link is up: enumeration begins. */
	(void)setup_step(ctl, ACE_SETUP_STAGE_DONE, 0, 0, &action);

	/* Gives the peripheral time to start after the link comes up. */
	stage = "settle";
	error = ace_io_sleep_cancel(&ctl->io, cancel, ACE_SETUP_SETTLE_MS);
	if (error != 0) {
		setup_fail(ctl, stage, error);

		return;
	}

	/* Waits for the peripheral to attach and gives it its device number. */
	stage = "enumerate";
	error = sdw_bus_enumerate(&ctl->bus, &ctl->codec_adr, ACE_SETUP_ENUMERATE_MS, cancel, &device);
	if (error != 0) {
		setup_fail(ctl, stage, error);

		return;
	}

	/* Binds the codec to the number the bus gave it, then reads its identity. */
	ctl->codec_dev = device;
	cs42l43_bind(&ctl->codec, &ctl->bus, device);

	stage = "identify";
	error = cs42l43_probe(&ctl->codec, &identity);
	if (error != 0) {
		setup_fail(ctl, stage, error);

		return;
	}

	/* The codec is identified. */
	(void)setup_step(ctl, ACE_SETUP_STAGE_DONE, 0, 0, &action);

	/*
	 * Reads what the two speaker amplifiers behind the codec say, before
	 * and after a reset.  An amplifier that cannot be read costs the
	 * speaker only, so the set-up goes on.
	 */
	setup_amps_probe(ctl);

	/* With the amplifiers read, the first stage is done. */
	(void)setup_step(ctl, ACE_SETUP_STAGE_DONE, 0, 0, &action);

	/*
	 * The codec boots, and waits for the root file system only when it needs
	 * its patch file.  This step follows the first stage without a point to
	 * stop at in between.
	 */
	(void)setup_step(ctl, ACE_SETUP_STAGE_DONE, 0, 0, &action);

	stage = "boot";
	error = setup_boot(ctl, cancel);
	if (error != 0) {
		setup_fail(ctl, stage, error);

		return;
	}

	/* The codec is booted: a stop is looked for before the streams are taken. */
	(void)setup_step(ctl, ACE_SETUP_STAGE_DONE, 0, 0, &action);

	if (ace_cancel_requested(cancel) != 0) {
		setup_fail(ctl, "streams", ECANCELED);

		return;
	}

	(void)setup_step(ctl, ACE_SETUP_STAGE_DONE, 0, 0, &action);

	/* Takes the DMA stream of playback, then publishes the device node. */
	stage = "streams";
	error = setup_streams(ctl);
	if (error != 0) {
		setup_fail(ctl, stage, error);

		return;
	}

	error = setup_publish(ctl);
	if (error != 0)
		return;

	/*
	 * Reports how many interrupts arrived.  A link interrupt that never
	 * reached the controller's status is replaced by a poll of the link
	 * control register.
	 */
	setup_report_interrupts(ctl, &sdw);
	if (sdw == 0U) {
		kern_logf("ace: no link interrupt seen, polling the link\n");
		ace_pci_flags_update(ctl, ACE_FLAG_POLL_LCTL, 0);
	}

	kern_logf("ace: setup done in %u ms\n",
		  (unsigned)kern_ticks_to_ms(clock_ticks() - started));
}

/*
 * Boots the codec.
 *
 * The codec boots from the firmware in its ROM when it can.  When it needs
 * its patch file, this waits for the root file system, reads the file and
 * boots again with it.
 */
static int
setup_boot(
	struct ace_controller *ctl,
	const struct ace_cancel *cancel)
{
	struct ace_fw_image image;
	int error;

	/* Tries without the patch first; most codecs do not need it. */
	error = cs42l43_boot(&ctl->codec, NULL, cancel);
	if (error != ENOENT)
		return error;

	/* The patch is on the root file system, which may not be mounted yet. */
	error = ace_fw_wait_root(cancel, ACE_SETUP_ROOT_MS);
	if (error != 0)
		return error;

	error = ace_fw_load(ACE_SETUP_PATCH_PATH, ACE_SETUP_PATCH_MAX, &image);
	if (error != 0)
		return error;

	error = cs42l43_boot(&ctl->codec, &image, cancel);
	ace_fw_free(&image);
	if (error != 0)
		return error;

	/* Succeeded: the codec runs with its patch. */
	return 0;
}

/*
 * Takes the DMA stream of playback unless an earlier run of the set-up
 * already took it, and tells the interrupt handler which stream it is.
 */
static int
setup_streams(
	struct ace_controller *ctl)
{
	struct ace_stream *stream;
	unsigned long irq_flags;
	int error;

	mutex_lock(&ctl->ctl_mutex);

	/* A stream taken before stays, so a repeated set-up does not take another. */
	if (ctl->dir[0].hda == NULL) {
		error = ace_stream_get(&ctl->pool, 0, &stream);
		if (error != 0) {
			mutex_unlock(&ctl->ctl_mutex);

			return error;
		}

		ctl->dir[0].hda = stream;
		ctl->volume[0].left = ACE_SETUP_VOLUME_DEFAULT;
		ctl->volume[0].right = ACE_SETUP_VOLUME_DEFAULT;
		ctl->volume[0].muted = 0;
	}

	/* The handler finds the stream's bit of the interrupt status by this index. */
	irq_flags = spin_lock_irqsave(&ctl->irq_lock);

	ctl->irq_index[0] = ctl->dir[0].hda->index;

	spin_unlock_irqrestore(&ctl->irq_lock, irq_flags);

	mutex_unlock(&ctl->ctl_mutex);

	/* Succeeded: the stream is taken. */
	return 0;
}

/*
 * Publishes the device node and moves the controller to PUBLISHED.
 *
 * A detach that started makes the publish end the set-up without stopping
 * the hardware, which the detach does.  Returns the error that ended the
 * set-up, 0 on success.
 */
static int
setup_publish(
	struct ace_controller *ctl)
{
	struct ace_setup_action action;
	int error;

	/* The state change and the publish happen under one hold of the mutex. */
	mutex_lock(&ctl->ctl_mutex);

	error = ace_audio_publish(ctl);
	if (error != 0) {
		kern_logf("ace: setup stopped at publish: %d\n", error);

		(void)setup_step_locked(ctl, ACE_SETUP_STAGE_FAILED, error, 0, &action);
		if (error != ECANCELED)
			ace_pci_hw_down(ctl);

		mutex_unlock(&ctl->ctl_mutex);

		return error;
	}

	(void)setup_step_locked(ctl, ACE_SETUP_STAGE_DONE, 0, 0, &action);

	mutex_unlock(&ctl->ctl_mutex);

	/* Succeeded: the device node exists. */
	return 0;
}

/*
 * Identifies the speaker amplifiers and learns their firmware state after a
 * reset.
 *
 * The amplifiers are the ones the firmware's sidecar list names, at most the
 * two the controller has.  The SPI master of the codec is set up first.  A
 * failure is logged and does not stop the set-up: the machine then has no
 * speaker.  The chip select pin mask the firmware gives each amplifier is
 * logged so that it can be compared with the pin that answered.
 */
static void
setup_amps_probe(
	struct ace_controller *ctl)
{
	struct cs35l56_identity identity;
	unsigned count;
	unsigned index;
	int error;

	/* A machine with no sidecar list has no amplifier to read. */
	count = ctl->acpi.sidecar_count;
	if (count == 0U) {
		kern_logf("cs35l56: no amplifier is listed\n");

		return;
	}

	/* The controller has two amplifiers. */
	if (count > 2U)
		count = 2U;

	/* The codec's SPI master carries every frame to the amplifiers. */
	error = cs42l43_spi_init(&ctl->codec);
	if (error != 0) {
		kern_logf("cs42l43: spi master setup failed: %d\n", error);

		return;
	}

	/* Reads the amplifiers one after the other. */
	for (index = 0;
	     index < count;
	     index++) {
		kern_logf("cs35l56: amp %u acpi type %#x spi mask %#x\n", index,
			  (unsigned)ctl->acpi.sidecar_type[index],
			  (unsigned)ctl->acpi.sidecar_spi_mask[index]);

		/* The amplifiers share the lock, so their work runs one at a time. */
		mutex_lock(&ctl->amp_mutex);

		error = cs35l56_identify(&ctl->amp[index], &identity);
		if (error == 0)
			error = cs35l56_probe_reset(&ctl->amp[index], &identity);

		mutex_unlock(&ctl->amp_mutex);

		/* Reports the amplifier that could not be read. */
		if (error != 0)
			kern_logf("cs35l56: amp %u probe failed: %d\n", index, error);
	}
}

/*
 * Logs the interrupt counters and reports how many link interrupts there
 * were.
 */
static void
setup_report_interrupts(
	struct ace_controller *ctl,
	unsigned *sdw)
{
	unsigned gis;
	unsigned cis;
	unsigned long irq_flags;

	/* Reads the counters the interrupt handler keeps under irq_lock. */
	irq_flags = spin_lock_irqsave(&ctl->irq_lock);

	gis = ctl->counters.gis;
	cis = ctl->counters.cis;
	*sdw = ctl->counters.sdw;

	spin_unlock_irqrestore(&ctl->irq_lock, irq_flags);

	kern_logf("ace: irq gis %u cis %u sdw %u\n", gis, cis, *sdw);
}

/*
 * Ends a set-up job that stopped: records the failure, stops the link and
 * leaves the controller in SETUP_FAILED.  A stop request only leaves the
 * state for the next turn to resume.
 */
static void
setup_fail(
	struct ace_controller *ctl,
	const char *stage,
	int error)
{
	struct ace_setup_action action;

	/* A stop request leaves the job to be resumed. */
	if (error == ECANCELED) {
		(void)setup_step(ctl, ACE_SETUP_CANCELLED, error, 0, &action);

		return;
	}

	/* Names the step that failed. */
	kern_logf("ace: setup stopped at %s: %d\n", stage, error);

	/*
	 * Records the failure and stops the link together, so nothing that
	 * waits for the controller sees the state before the hardware is
	 * quiet.
	 */
	mutex_lock(&ctl->ctl_mutex);

	(void)setup_step_locked(ctl, ACE_SETUP_STAGE_FAILED, error, 0, &action);
	ace_pci_hw_down(ctl);

	mutex_unlock(&ctl->ctl_mutex);
}

/*
 * Runs the restart job: after a wait, brings the hardware up again and
 * hands over to the job the resume asked for.
 *
 * Returns the job that follows, or ACE_JOB_NONE.
 */
static enum ace_setup_job
setup_restart(
	struct ace_controller *ctl,
	const struct ace_cancel *cancel)
{
	struct ace_setup_action action;
	const char *stage;
	unsigned attempt;
	unsigned hint;
	enum ace_setup_job follow;
	int cancelled;
	int error;

	/* The job that follows a restart is the one the resume asked for. */
	hint = 0;
	if (ctl->resume_job == ACE_RESUME_REBUILD)
		hint = ACE_REQ_REBUILD;

	/* Tries until the hardware is up, the attempts run out or a stop comes. */
	for (;;) {
		/* Waits longer before each later attempt. */
		attempt = ctl->setup.restart_attempt;
		if (attempt >= ACE_SETUP_RESTART_MAX)
			attempt = ACE_SETUP_RESTART_MAX - 1U;

		error = ace_io_sleep_cancel(&ctl->io, cancel, restart_wait_ms[attempt]);
		if (error != 0) {
			(void)setup_step(ctl, ACE_SETUP_CANCELLED, error, 0, &action);

			return ACE_JOB_NONE;
		}

		/* Brings the controller and the link up from reset. */
		stage = "bring-up";
		error = ace_pci_hw_up(ctl, &stage);

		/* A stop that came during the bring-up undoes it. */
		cancelled = ace_cancel_requested(cancel);
		if (error == 0 && cancelled != 0) {
			ace_pci_hw_down(ctl);
			(void)setup_step(ctl, ACE_SETUP_CANCELLED, ECANCELED, 0, &action);

			return ACE_JOB_NONE;
		}

		kern_logf("ace: restart attempt %u: %d\n", attempt + 1U, error);

		/* The hardware is up: the job the resume asked for follows. */
		if (error == 0) {
			follow = setup_step(ctl, ACE_SETUP_STAGE_DONE, 0, hint, &action);

			return follow;
		}

		/*
		 * Stops the hardware again and counts the failure; the third
		 * one ends the restarts.
		 */
		mutex_lock(&ctl->ctl_mutex);

		ace_pci_hw_down(ctl);
		ctl->setup.restart_attempt++;
		(void)setup_step_locked(ctl, ACE_SETUP_STAGE_FAILED, error, 0, &action);

		mutex_unlock(&ctl->ctl_mutex);

		/* The last attempt failed: the controller stays down. */
		if (action.next == ACE_STATE_BROKEN) {
			kern_logf("ace: restart failed at %s: %d\n", stage, error);

			return ACE_JOB_NONE;
		}
	}
}

/*
 * Runs the recover job: the peripheral was lost or the bus kept timing out.
 */
static void
setup_recover(
	struct ace_controller *ctl)
{
	struct ace_setup_action action;
	enum ace_setup_job job;

	/* Asks the machine what a lost peripheral means in this state. */
	job = setup_step(ctl, ACE_SETUP_LOST, 0, 0, &action);

	/* Before anything is published the loss ends the set-up. */
	if (action.next == ACE_STATE_SETUP_FAILED) {
		kern_logf("ace: setup stopped at lost: %d\n", ENODEV);

		mutex_lock(&ctl->ctl_mutex);
		ace_pci_hw_down(ctl);
		mutex_unlock(&ctl->ctl_mutex);

		return;
	}

	/* Recovery of a published controller is not available. */
	if (job != ACE_JOB_NONE)
		kern_logf("ace: recover is not available\n");
}

/*
 * Serves the link interrupt: from its request, or from the poll of the link
 * control register.
 *
 * Returns nonzero when an interrupt was served.
 */
static unsigned
setup_events(
	struct ace_controller *ctl)
{
	struct sdw_bus_changes changes;
	unsigned long irq_flags;
	unsigned flags;
	unsigned requested;
	int pending;
	int error;

	/* Takes the request of the interrupt and reads the markers. */
	irq_flags = spin_lock_irqsave(&ctl->irq_lock);

	flags = ctl->flags;
	requested = ctl->requests & ACE_REQ_EVENT;
	ctl->requests &= ~ACE_REQ_EVENT;

	spin_unlock_irqrestore(&ctl->irq_lock, irq_flags);

	/* A stopped link has nothing to serve. */
	if ((flags & ACE_FLAG_LINK_ON) == 0U)
		return 0;

	/* Without an interrupt, looks at the link control register instead. */
	if (requested == 0U && (flags & ACE_FLAG_POLL_LCTL) != 0U) {
		pending = ace_pci_link_interrupt_pending(ctl);
		if (pending != 0)
			requested = ACE_REQ_EVENT;
	}

	/* Nothing happened on the link. */
	if (requested == 0U)
		return 0;

	/* Reads the status of the peripherals and clears the manager's causes. */
	error = sdw_bus_service(&ctl->bus, &changes);
	if (error != 0) {
		kern_logf("ace: sdw service failed: %d\n", error);

		return 1;
	}

	/* The codec left the bus unexpectedly: asks for the recovery. */
	if (ctl->codec_dev != 0U && (changes.detached & (1U << ctl->codec_dev)) != 0U) {
		kern_logf("ace: sdw dev%u detached\n", ctl->codec_dev);
		ace_setup_request(ctl, ACE_REQ_RECOVER);
	}

	/* Succeeded: the interrupt was served. */
	return 1;
}

/*
 * Decides what a finished step leads to.
 *
 * The set-up job walks LINK_UP, ENUMERATING, CODEC_IDENTIFIED, SETUP_DONE1,
 * FW_ROOT, CODEC_BOOTED, STREAMS and PUBLISHED; a restart that succeeded
 * continues as the job the resume asked for, which event->requests names.
 */
static void
next_stage_done(
	const struct ace_setup_state *state,
	const struct ace_setup_event *event,
	struct ace_setup_action *action)
{
	/* A restart hands over to the job the resume asked for. */
	if (state->job == ACE_JOB_RESTART) {
		if ((event->requests & ACE_REQ_REBUILD) != 0U) {
			action->next = ACE_STATE_REBUILDING;
			action->job = ACE_JOB_REBUILD;
		} else {
			action->next = ACE_STATE_LINK_UP;
			action->job = ACE_JOB_SETUP;
		}

		return;
	}

	/* Only the set-up job has steps of its own in this stage. */
	if (state->job != ACE_JOB_SETUP)
		return;

	/* Each step of the set-up moves to the next state. */
	switch (state->state) {
	case ACE_STATE_LINK_UP:
		action->next = ACE_STATE_ENUMERATING;
		action->job = ACE_JOB_SETUP;
		break;

	case ACE_STATE_ENUMERATING:
		action->next = ACE_STATE_CODEC_IDENTIFIED;
		action->job = ACE_JOB_SETUP;
		break;

	case ACE_STATE_CODEC_IDENTIFIED:
		action->next = ACE_STATE_SETUP_DONE1;
		action->job = ACE_JOB_SETUP;
		break;

	case ACE_STATE_SETUP_DONE1:
		action->next = ACE_STATE_FW_ROOT;
		action->job = ACE_JOB_SETUP;
		break;

	case ACE_STATE_FW_ROOT:
		action->next = ACE_STATE_CODEC_BOOTED;
		action->job = ACE_JOB_SETUP;
		break;

	case ACE_STATE_CODEC_BOOTED:
		action->next = ACE_STATE_STREAMS;
		action->job = ACE_JOB_SETUP;
		break;

	case ACE_STATE_STREAMS:
		action->next = ACE_STATE_PUBLISHED;
		action->job = ACE_JOB_NONE;
		break;

	default:
		/* The other states belong to later steps and stay as they are. */
		break;
	}
}

/*
 * Decides what a failed step leads to.
 *
 * A failed set-up stops in SETUP_FAILED.  A failed restart tries again until
 * the third failure, which ends in BROKEN; restart_attempt already counts
 * the failure.
 */
static void
next_stage_failed(
	const struct ace_setup_state *state,
	struct ace_setup_action *action)
{
	/* A failed set-up ends the job. */
	if (state->job == ACE_JOB_SETUP) {
		action->next = ACE_STATE_SETUP_FAILED;
		action->job = ACE_JOB_NONE;

		return;
	}

	/* A failed restart tries again, or gives up after the last attempt. */
	if (state->job == ACE_JOB_RESTART) {
		if (state->restart_attempt >= ACE_SETUP_RESTART_MAX) {
			action->next = ACE_STATE_BROKEN;
			action->job = ACE_JOB_NONE;
		} else {
			action->next = ACE_STATE_RESTARTING;
			action->job = ACE_JOB_RESTART;
		}
	}
}

/*
 * Decides whether a job that an interruption left unfinished is resumed.
 *
 * It is resumed only when nothing else asks for the worker: not a stop, not
 * a suspend and not another job.  The state says how far the job got; a
 * state after the link came up needs a bus reset first, because the
 * hardware's state in the middle of a step is not known.
 */
static void
next_woke(
	const struct ace_setup_state *state,
	const struct ace_setup_event *event,
	struct ace_setup_action *action)
{
	unsigned job_requests;

	/* Anything else that wants the worker comes first. */
	job_requests = ACE_REQ_STOP | ACE_REQ_SETUP | ACE_REQ_REBUILD | ACE_REQ_RESTART | ACE_REQ_RECOVER;
	if ((event->requests & job_requests) != 0U)
		return;
	if ((state->flags & ACE_FLAG_SUSPENDING) != 0U)
		return;

	/* Chooses the job from the state the interruption left. */
	switch (state->state) {
	case ACE_STATE_RESTARTING:
		action->job = ACE_JOB_RESTART;
		break;

	case ACE_STATE_REBUILDING:
		action->job = ACE_JOB_REBUILD;
		break;

	case ACE_STATE_RECOVERING:
		action->job = ACE_JOB_RECOVER;
		break;

	case ACE_STATE_LINK_UP:
		action->next = ACE_STATE_LINK_UP;
		action->job = ACE_JOB_SETUP;
		break;

	case ACE_STATE_ENUMERATING:
	case ACE_STATE_CODEC_IDENTIFIED:
	case ACE_STATE_FW_ROOT:
	case ACE_STATE_CODEC_BOOTED:
	case ACE_STATE_STREAMS:
		action->next = ACE_STATE_LINK_UP;
		action->job = ACE_JOB_SETUP;
		action->bus_reset = 1;
		break;

	case ACE_STATE_AMPS:
		action->job = ACE_JOB_RECOVER;
		break;

	default:
		/* The other states are resting states: nothing was interrupted. */
		break;
	}
}

/*
 * Decides what the loss of the peripheral, or three timeouts in a row, leads
 * to.
 *
 * Before anything is published it ends the set-up; after, the controller
 * recovers.
 */
static void
next_lost(
	const struct ace_setup_state *state,
	struct ace_setup_action *action)
{
	/* Chooses by how far the controller got. */
	switch (state->state) {
	case ACE_STATE_LINK_UP:
	case ACE_STATE_ENUMERATING:
	case ACE_STATE_CODEC_IDENTIFIED:
	case ACE_STATE_SETUP_DONE1:
	case ACE_STATE_FW_ROOT:
	case ACE_STATE_CODEC_BOOTED:
	case ACE_STATE_STREAMS:
		action->next = ACE_STATE_SETUP_FAILED;
		action->job = ACE_JOB_NONE;
		break;

	case ACE_STATE_PUBLISHED:
	case ACE_STATE_AMPS:
	case ACE_STATE_READY:
		action->next = ACE_STATE_RECOVERING;
		action->job = ACE_JOB_RECOVER;
		break;

	default:
		/* The other states have nothing to lose. */
		break;
	}
}
