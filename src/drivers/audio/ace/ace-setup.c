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

#include <drivers/audio/audio.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/clock.h>
#include <drivers/kapi/kcrt.h>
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

/* How long the set-up waits for the root file system when the codec needs its patch file. */
#define ACE_SETUP_ROOT_MS	30000U

/* How long the worker waits between looks at the amplifiers that play. */
#define ACE_SETUP_AMP_CHECK_MS	1000U

/* How many times in a row the codec's interrupt status is read and acknowledged. */
#define ACE_SETUP_ALERT_ROUNDS	8U

/* The volume a stream starts with, in percent. */
#define ACE_SETUP_VOLUME_DEFAULT 100U

/* How many failed restarts end in BROKEN. */
#define ACE_SETUP_RESTART_MAX	3U

/*
 * How many times a lost peripheral is looked for again before the bus is
 * reset, and how long each look waits for it to attach.
 */
#define ACE_SETUP_RECOVER_MAX	3U
#define ACE_SETUP_REENUMERATE_MS 5000U

/*
 * How often the worker moves a stalled stream on while the controller is
 * broken, in milliseconds: the time one fragment of the one format takes.
 */
#define ACE_SETUP_BROKEN_TICK_MS 21U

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
static enum ace_setup_job setup_rebuild(struct ace_controller *ctl, const struct ace_cancel *cancel, unsigned *bus_reset);
static void setup_recover(struct ace_controller *ctl, unsigned bus_reset, const struct ace_cancel *cancel);
static int setup_revive(struct ace_controller *ctl, const struct ace_cancel *cancel, unsigned enumerate_ms, const char **stage, unsigned *amps_stale);
static int setup_link_reset(struct ace_controller *ctl, const char **stage);
static int setup_route_restore(struct ace_controller *ctl, const struct ace_cancel *cancel);
static void setup_broken(struct ace_controller *ctl);
static uint64_t setup_broken_tick(struct ace_controller *ctl);
static void setup_job(struct ace_controller *ctl, unsigned bus_reset, const struct ace_cancel *cancel);
static void setup_fail(struct ace_controller *ctl, const char *stage, int error);
static void setup_amps_probe(struct ace_controller *ctl);
static int setup_amps(struct ace_controller *ctl, const struct ace_cancel *cancel, unsigned init_spi);
static int setup_amp_one(struct ace_controller *ctl, unsigned index, const struct ace_cancel *cancel);
static void setup_fn_mark(struct ace_controller *ctl, unsigned index, unsigned dev_num, unsigned present);
static void setup_fn_reset(struct ace_controller *ctl);
static int setup_enumerate(struct ace_controller *ctl, const struct ace_cancel *cancel, unsigned enumerate_ms, unsigned only_present);
static int setup_enumerate_link(struct ace_controller *ctl, unsigned link, unsigned wait_mask, const struct ace_cancel *cancel, unsigned enumerate_ms, unsigned *found_mask);
static int setup_identify(struct ace_controller *ctl);
static unsigned setup_amps_verify(struct ace_controller *ctl);
static uint64_t setup_amp_monitor(struct ace_controller *ctl);
static int setup_boot(struct ace_controller *ctl, const struct ace_cancel *cancel);
static int setup_streams(struct ace_controller *ctl);
static int setup_publish(struct ace_controller *ctl);
static int setup_bus_reset(struct ace_controller *ctl);
static enum ace_setup_job setup_restart(struct ace_controller *ctl, const struct ace_cancel *cancel);
static unsigned setup_events(struct ace_controller *ctl);
static void setup_alert(struct ace_controller *ctl, unsigned index);
static void setup_jack_forget(struct ace_controller *ctl);
static void setup_jack_read(struct ace_controller *ctl);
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
	uint64_t broken_deadline;
	uint64_t amp_deadline;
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

	/* Reads what is plugged into the jack when something may have changed it. */
	setup_jack_read(ctl);

	/* Brings the route in line with what the controller can serve now. */
	(void)ace_audio_route_update(ctl, &cancel);

	/* A broken controller keeps its stalled streams moving, so their writers do not wait for ever. */
	broken_deadline = setup_broken_tick(ctl);

	/* The amplifiers that play are looked at for protection events now and then. */
	amp_deadline = setup_amp_monitor(ctl);

	/* Gives the link interrupt back after serving it. */
	if (served != 0U)
		ace_pci_link_interrupt_restore(ctl);

	/*
	 * Sleeps until something is requested.  A poll of the link control
	 * register replaces the interrupt when the interrupt does not arrive,
	 * so the sleep is then short; so is the sleep of a broken controller
	 * with a stalled stream.
	 */
	if (served == 0U) {
		deadline = 0;
		if ((flags & ACE_FLAG_POLL_LCTL) != 0U)
			deadline = clock_ticks() + kern_ms_to_ticks(ACE_SETUP_POLL_MS);
		if (broken_deadline != 0U && (deadline == 0U || broken_deadline < deadline))
			deadline = broken_deadline;
		if (amp_deadline != 0U && (deadline == 0U || amp_deadline < deadline))
			deadline = amp_deadline;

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

	/*
	 * A job that follows a resume starts from hardware that was just
	 * brought up again, so what was asked while the controller slept, or
	 * while the job before it ran, no longer means anything.
	 */
	if (job != (unsigned)ACE_JOB_NONE)
		ctl->requests &= ~(ACE_REQ_RECOVER | ACE_REQ_EVENT | ACE_REQ_AMP_CHECK);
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
		kern_logf_debug(KERN_LOG_CLASS_AUDIO,
			"ace: wait ready %u ms\n",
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
	/* Runs each job; a restart that succeeded, or a rebuild that failed, names the job that follows. */
	while (job != ACE_JOB_NONE) {
		/* Records which job runs, for the machine's decisions. */
		mutex_lock(&ctl->ctl_mutex);
		ctl->setup.job = job;
		mutex_unlock(&ctl->ctl_mutex);

		/*
		 * A plug may come or go while the job runs, and the codec may be
		 * reset by it: the jack is read again once the job is over.
		 */
		setup_jack_forget(ctl);

		if (job == ACE_JOB_SETUP) {
			setup_job(ctl, bus_reset, cancel);
			job = ACE_JOB_NONE;
		} else if (job == ACE_JOB_RESTART) {
			job = setup_restart(ctl, cancel);
			bus_reset = 0;
		} else if (job == ACE_JOB_REBUILD) {
			bus_reset = 0;
			job = setup_rebuild(ctl, cancel, &bus_reset);
		} else {
			setup_recover(ctl, bus_reset, cancel);
			bus_reset = 0;
			job = ACE_JOB_NONE;
		}
	}

	/* No job is left: the record says so. */
	mutex_lock(&ctl->ctl_mutex);
	ctl->setup.job = ACE_JOB_NONE;
	mutex_unlock(&ctl->ctl_mutex);
}

/*
 * Resets the buses to their start: each manager is stopped and started again
 * with the frame it ran with.
 */
static int
setup_bus_reset(
	struct ace_controller *ctl)
{
	unsigned link;
	int error;

	for (link = 0;
	     link < ACE_LINKS_MAX;
	     link++) {
		if ((ctl->link_mask & (1U << link)) == 0U)
			continue;

		/* Stops the manager so that the start finds it idle. */
		sdw_bus_stop(&ctl->links[link].bus);

		/* Starts it again; the bus forgets what it knew of the peripherals. */
		error = sdw_bus_start(&ctl->links[link].bus, &ctl->shape);
		if (error != 0)
			return error;
	}

	/* Succeeded: the managers run again. */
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
	const char *stage;
	uint64_t started;
	unsigned sdw;
	int error;

	/* Remembers when the job began, for the log. */
	started = clock_ticks();

	/* No codec has answered yet in this run of the job. */
	setup_fn_reset(ctl);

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

	/* Waits for the peripherals to attach and gives them their device numbers. */
	stage = "enumerate";
	error = setup_enumerate(ctl, cancel, ACE_SETUP_ENUMERATE_MS, 0);
	if (error != 0) {
		setup_fail(ctl, stage, error);

		return;
	}

	/* Binds each codec to the number the bus gave it, then reads its identity. */
	stage = "identify";
	error = setup_identify(ctl);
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

	/*
	 * The amplifiers are set up once the node is published, so the
	 * headphone is usable while their firmware is read and written.
	 */
	stage = "amps";
	error = setup_amps(ctl, cancel, 1U);
	if (error != 0) {
		setup_fail(ctl, stage, error);

		return;
	}

	(void)setup_step(ctl, ACE_SETUP_STAGE_DONE, 0, 0, &action);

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
	struct ace_fn_inst *fn;
	struct ace_fw_image image;
	int error;

	fn = &ctl->fn[0];

	/* Tries without the patch first; most codecs do not need it. */
	error = fn->ops->boot(fn->priv, NULL, cancel);
	if (error != ENOENT)
		return error;

	/* A codec with no patch file has nothing more to try. */
	if (fn->ops->patch_path == NULL)
		return error;

	/* The patch is on the root file system, which may not be mounted yet. */
	error = ace_fw_wait_root(cancel, ACE_SETUP_ROOT_MS);
	if (error != 0)
		return error;

	error = ace_fw_load(fn->ops->patch_path, fn->ops->patch_max, &image);
	if (error != 0)
		return error;

	error = fn->ops->boot(fn->priv, &image, cancel);
	ace_fw_free(&image);
	if (error != 0)
		return error;

	/* Succeeded: the codec runs with its patch. */
	return 0;
}

/*
 * Takes the DMA streams of playback and recording unless an earlier run of
 * the set-up already took them, and tells the interrupt handler which
 * streams they are.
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

	/* The recording stream is taken the same way. */
	if (ctl->dir[1].hda == NULL) {
		error = ace_stream_get(&ctl->pool, 1, &stream);
		if (error != 0) {
			mutex_unlock(&ctl->ctl_mutex);

			return error;
		}

		ctl->dir[1].hda = stream;
	}

	/* The handler finds each stream's bit of the interrupt status by its index. */
	irq_flags = spin_lock_irqsave(&ctl->irq_lock);

	ctl->irq_index[0] = ctl->dir[0].hda->index;
	ctl->irq_index[1] = ctl->dir[1].hda->index;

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

	/*
	 * The node is published and the amplifiers follow with no point to
	 * stop at in between, so a job that is left unfinished is always
	 * resumed from a state that says how far it got.
	 */
	(void)setup_step_locked(ctl, ACE_SETUP_STAGE_DONE, 0, 0, &action);
	(void)setup_step_locked(ctl, ACE_SETUP_STAGE_DONE, 0, 0, &action);

	mutex_unlock(&ctl->ctl_mutex);

	/* Succeeded: the device node exists. */
	return 0;
}

/*
 * Records the device number the bus gave a codec and whether it answered.
 *
 * The worker writes both under ctl_mutex; the number is 0 and the codec is
 * not present until an enumeration finds it.
 */
static void
setup_fn_mark(
	struct ace_controller *ctl,
	unsigned index,
	unsigned dev_num,
	unsigned present)
{
	mutex_lock(&ctl->ctl_mutex);

	ctl->fn[index].dev_num = dev_num;
	ctl->fn[index].present = present;

	mutex_unlock(&ctl->ctl_mutex);
}

/*
 * Forgets every codec's number and answer: none has answered yet in a run of
 * the set-up job, and an earlier run's answers say nothing about this one.
 */
static void
setup_fn_reset(
	struct ace_controller *ctl)
{
	unsigned index;

	mutex_lock(&ctl->ctl_mutex);

	for (index = 0;
	     index < ctl->fn_count;
	     index++) {
		ctl->fn[index].dev_num = 0;
		ctl->fn[index].present = 0;
	}

	mutex_unlock(&ctl->ctl_mutex);
}

/*
 * Enumerates the peripherals of every link in use and marks the codecs that
 * answered with the numbers the bus gave them.
 *
 * Only_present is nonzero to wait for the codecs that answered before, as a
 * rebuild does; zero waits for every codec the controller drives.  A link
 * with no codec to wait for is not enumerated.  A codec on a link that did
 * not answer is marked absent and the others go on, unless it is the only
 * codec, which fails the job.  Returns 0 when at least one codec answered,
 * the error of the enumeration, or ENODEV when none did.
 */
static int
setup_enumerate(
	struct ace_controller *ctl,
	const struct ace_cancel *cancel,
	unsigned enumerate_ms,
	unsigned only_present)
{
	struct ace_fn_inst *fn;
	unsigned wait_mask;
	unsigned found_mask;
	unsigned answered;
	unsigned number;
	unsigned link;
	unsigned index;
	int error;

	answered = 0;

	for (link = 0;
	     link < ACE_LINKS_MAX;
	     link++) {
		if ((ctl->link_mask & (1U << link)) == 0U)
			continue;

		/* The codecs of the link that are waited for, one bit each by their number. */
		wait_mask = 0;
		for (index = 0;
		     index < ctl->fn_count;
		     index++) {
			fn = &ctl->fn[index];
			if (fn->link != link)
				continue;

			if (only_present != 0U && fn->present == 0U)
				continue;

			wait_mask |= 1U << (fn->acpi_index + 1U);
		}

		/* A link with nothing to wait for is left alone. */
		if (wait_mask == 0U)
			continue;

		found_mask = 0;
		error = setup_enumerate_link(ctl, link, wait_mask, cancel, enumerate_ms, &found_mask);
		if (error != 0 && (error != ETIMEDOUT || ctl->fn_count < 2U))
			return error;

		/* A link whose codecs did not come is reported, and the others go on. */
		if (error != 0) {
			kern_logf("ace: link %u: no peripheral answered\n", link);
			found_mask = 0;
		}

		/* Each codec that came has the number its position in the firmware's list gives it. */
		for (index = 0;
		     index < ctl->fn_count;
		     index++) {
			fn = &ctl->fn[index];
			number = fn->acpi_index + 1U;
			if (fn->link != link || (wait_mask & (1U << number)) == 0U)
				continue;

			if ((found_mask & (1U << number)) == 0U) {
				setup_fn_mark(ctl, index, 0, 0);

				continue;
			}

			setup_fn_mark(ctl, index, number, 1);
			answered++;
		}
	}

	/* No codec answered: the job has nothing to drive. */
	if (answered == 0U)
		return ENODEV;

	/* Succeeded: the codecs that answered have their numbers. */
	return 0;
}

/*
 * Enumerates the peripherals of one link: the firmware's list for the link is
 * the set of entries, and a peripheral the list does not have is numbered and
 * left alone.
 */
static int
setup_enumerate_link(
	struct ace_controller *ctl,
	unsigned link,
	unsigned wait_mask,
	const struct ace_cancel *cancel,
	unsigned enumerate_ms,
	unsigned *found_mask)
{
	const struct ace_acpi_link_info *info;
	struct sdw_adr expected[ACE_ACPI_PERIPHERALS_MAX];
	unsigned dev_num[ACE_ACPI_PERIPHERALS_MAX];
	unsigned index;
	int error;

	info = &ctl->acpi.links[link];

	/* The entries are the peripherals the firmware lists, in the order of their addresses. */
	for (index = 0;
	     index < info->peripheral_count;
	     index++) {
		(void)sdw_adr_decode(info->peripheral[index].adr, &expected[index]);
		dev_num[index] = 0;
	}

	/* Each codec says which interrupt sources of its control port it wants on. */
	for (index = 0;
	     index < ctl->fn_count;
	     index++) {
		if (ctl->fn[index].link != link)
			continue;

		if ((wait_mask & (1U << (ctl->fn[index].acpi_index + 1U))) == 0U)
			continue;

		error = sdw_bus_dev_props(&ctl->links[link].bus, ctl->fn[index].acpi_index + 1U,
					  ctl->fn[index].ops->int1_extra);
		if (error != 0)
			return error;
	}

	error = sdw_bus_enumerate_set(&ctl->links[link].bus, expected, info->peripheral_count,
				      SDW_ENUM_NUMBER_UNKNOWN, wait_mask, enumerate_ms, cancel,
				      dev_num, found_mask);
	if (error != 0)
		return error;

	/* Succeeded: found_mask has the numbers of the peripherals that came. */
	return 0;
}

/*
 * Binds each codec that answered to the number the bus gave it and reads its
 * identity.
 *
 * A codec that cannot be identified fails the job when it is the only one;
 * otherwise it is marked absent and the others go on.  Returns 0 when at
 * least one codec is identified.
 */
static int
setup_identify(
	struct ace_controller *ctl)
{
	struct ace_fn_inst *fn;
	unsigned identified;
	unsigned index;
	int error;

	identified = 0;

	for (index = 0;
	     index < ctl->fn_count;
	     index++) {
		fn = &ctl->fn[index];
		if (fn->present == 0U)
			continue;

		fn->ops->bind(fn->priv, &ctl->links[fn->link].bus, fn->dev_num);

		error = fn->ops->probe(fn->priv);
		if (error != 0 && ctl->fn_count < 2U)
			return error;

		/* One of several codecs that cannot be identified is left out. */
		if (error != 0) {
			kern_logf("ace: link %u: peripheral %04x:%04x not identified: %d\n",
				  fn->link, fn->adr.manufacturer, fn->adr.part, error);
			setup_fn_mark(ctl, index, 0, 0);

			continue;
		}

		identified++;
	}

	/* No codec is left: the job has nothing to drive. */
	if (identified == 0U)
		return ENODEV;

	/* Succeeded: the codecs that answered are identified. */
	return 0;
}

/*
 * Identifies the speaker amplifiers and learns their firmware state after a
 * reset.
 *
 * The amplifiers are the ones the codec's driver lists, at most the two the
 * controller has.  The SPI master of the codec is set up first.  A failure
 * is logged and does not stop the set-up: the machine then has no speaker.
 * The drivers log what they read, so the chip select pin mask the firmware
 * gives each amplifier can be compared with the pin that answered.
 */
static void
setup_amps_probe(
	struct ace_controller *ctl)
{
	struct ace_fn_inst *fn;
	unsigned index;
	int error;

	fn = &ctl->fn[0];

	/* A machine with no amplifier listed has none to read; the codec's driver says so. */
	if (fn->child_count == 0U) {
		(void)fn->ops->children_init(fn->priv, 0);

		return;
	}

	/* The codec's SPI master carries every frame to the amplifiers. */
	error = fn->ops->children_init(fn->priv, fn->child_count);
	if (error != 0)
		return;

	/* Reads the amplifiers one after the other. */
	for (index = 0;
	     index < ctl->amp_slots;
	     index++) {
		if (ctl->amps[index].ops == NULL)
			continue;

		/* The amplifiers share the lock, so their work runs one at a time. */
		mutex_lock(&ctl->amp_mutex);

		error = ctl->amps[index].ops->probe(ctl->amps[index].priv);

		mutex_unlock(&ctl->amp_mutex);

		/* The amplifier's driver logs the one that could not be read. */
		(void)error;
	}
}

/*
 * Sets the amplifiers up: for each one, resets it, reads the firmware files
 * that fit the machine and the amplifier, and applies them.
 *
 * No amplifier can play while they are set up, so the speaker leaves the
 * route until the worker looks at the route again.  init_spi is nonzero to
 * set the codec's SPI master up first, as the set-up after the codec booted
 * needs.  An amplifier that fails costs the speaker only; the headphone goes
 * on.  Returns ECANCELED when a stop request ended the set-up, 0 otherwise.
 */
static int
setup_amps(
	struct ace_controller *ctl,
	const struct ace_cancel *cancel,
	unsigned init_spi)
{
	struct ace_fn_inst *fn;
	unsigned index;
	int error;

	/* No amplifier serves audio while they are set up. */
	mutex_lock(&ctl->ctl_mutex);

	ctl->amp_ready = 0;
	ctl->amp_held = 0;

	mutex_unlock(&ctl->ctl_mutex);

	/* A machine with no amplifier has nothing to do here. */
	fn = &ctl->fn[0];
	if (fn->child_count == 0U)
		return 0;

	/* The codec's SPI master carries every frame to the amplifiers. */
	if (init_spi != 0U) {
		error = fn->ops->children_init(fn->priv, fn->child_count);
		if (error != 0)
			return 0;
	}

	/* The amplifiers are set up one after the other. */
	for (index = 0;
	     index < ctl->amp_slots;
	     index++) {
		if (ctl->amps[index].ops == NULL)
			continue;

		if (ace_cancel_requested(cancel) != 0)
			return ECANCELED;

		error = setup_amp_one(ctl, index, cancel);
		if (error == ECANCELED)
			return ECANCELED;
	}

	/* Succeeded: every amplifier is ready, or is given up. */
	return 0;
}

/*
 * Sets one amplifier up and, when its firmware runs, lets the speaker use it.
 *
 * Returns ECANCELED when a stop request ended the set-up, 0 otherwise; an
 * amplifier that fails is logged and left out.
 */
static int
setup_amp_one(
	struct ace_controller *ctl,
	unsigned index,
	const struct ace_cancel *cancel)
{
	const struct ace_acpi_link_info *info;
	const struct ace_acpi_peripheral *peripheral;
	const struct ace_fn_inst *fn;
	struct ace_fn_env env;
	unsigned ready;
	int error;

	/* The codec the amplifier sits under names the peripheral whose properties the amplifier reads. */
	fn = &ctl->fn[ctl->amps[index].parent];
	info = &ctl->acpi.links[fn->link];
	peripheral = &info->peripheral[fn->acpi_index];

	/* What the amplifier's driver may look at while it starts. */
	memset(&env, 0, sizeof(env));
	env.link = fn->link;
	env.adr = peripheral->adr;
	env.ssid_vendor = drv_pci_device_subvendor(ctl->pci);
	env.ssid_device = drv_pci_device_subproduct(ctl->pci);

	/* The amplifiers share the lock, so their work runs one at a time. */
	mutex_lock(&ctl->amp_mutex);

	/* Resets it, reads the firmware files that fit and applies them. */
	ready = 0;
	error = ctl->amps[index].ops->start(ctl->amps[index].priv, &env, info->prop + peripheral->prop_first,
					    peripheral->prop_count, cancel, &ready);

	mutex_unlock(&ctl->amp_mutex);

	if (error == ECANCELED)
		return ECANCELED;

	/* A ready amplifier joins the speaker route at the worker's next look. */
	if (ready != 0U) {
		mutex_lock(&ctl->ctl_mutex);

		ctl->amp_ready |= 1U << index;

		mutex_unlock(&ctl->ctl_mutex);

		ace_setup_request(ctl, 0);
	}

	/* Succeeded: the amplifier is ready or left out. */
	return 0;
}

/*
 * Checks, after the codec's chip was reset, that the amplifiers that were
 * ready still are.
 *
 * An amplifier is checked by reading its identity: it must answer and still
 * have its firmware.  An amplifier that is not ready is left alone.
 * Returns the number of amplifiers that failed the check.
 */
static unsigned
setup_amps_verify(
	struct ace_controller *ctl)
{
	unsigned index;
	unsigned ready;
	unsigned stale;
	int error;

	stale = 0;

	for (index = 0;
	     index < ctl->amp_slots;
	     index++) {
		if (ctl->amps[index].ops == NULL)
			continue;

		mutex_lock(&ctl->ctl_mutex);

		ready = ctl->amp_ready & (1U << index);

		mutex_unlock(&ctl->ctl_mutex);

		if (ready == 0U)
			continue;

		/* The amplifier's driver reads its identity and logs the one that lost its firmware. */
		mutex_lock(&ctl->amp_mutex);

		error = ctl->amps[index].ops->verify(ctl->amps[index].priv);

		mutex_unlock(&ctl->amp_mutex);

		if (error != 0)
			stale++;
	}

	/* The number of amplifiers to set up again. */
	return stale;
}

/*
 * Looks at the amplifiers that play for a protection event now and then.
 *
 * An amplifier that reports one is paused and stays paused until the next
 * start.  An amplifier whose lock is held, because it is being set up, is
 * skipped until the next look.  Returns the tick of the next look, or 0 when
 * no amplifier plays.
 */
static uint64_t
setup_amp_monitor(
	struct ace_controller *ctl)
{
	unsigned long irq_flags;
	uint64_t now;
	uint64_t due;
	uint32_t events;
	unsigned flags;
	unsigned count;
	unsigned index;
	unsigned watched;
	int error;

	mutex_lock(&ctl->ctl_mutex);

	/* Only a running stream whose speaker amplifiers play is watched. */
	irq_flags = spin_lock_irqsave(&ctl->irq_lock);

	flags = ctl->flags;

	spin_unlock_irqrestore(&ctl->irq_lock, irq_flags);

	watched = ctl->amp_ready & ~ctl->amp_held;
	if (ctl->dir[0].state != ACE_STREAM_RUNNING || watched == 0U || (flags & ACE_FLAG_LINK_ON) == 0U ||
	    (flags & ACE_FLAG_SUSPENDING) != 0U) {
		mutex_unlock(&ctl->ctl_mutex);

		return 0;
	}

	/* Looks at them when a second has passed since the last look. */
	now = clock_ticks();
	if (now >= ctl->amp_check_next) {
		count = ctl->fn[0].child_count;
		if (count > ACE_AMPS_EMBEDDED)
			count = ACE_AMPS_EMBEDDED;

		for (index = 0;
		     index < count;
		     index++) {
			if ((watched & (1U << index)) == 0U)
				continue;
			if (ctl->amps[index].ops == NULL)
				continue;

			/* A lock that is not free means the amplifier is being set up. */
			if (mutex_trylock(&ctl->amp_mutex) == 0)
				continue;

			/* The driver reports a failed read and an event in its own words; one that does not play has none. */
			events = 0;
			error = ctl->amps[index].ops->check(ctl->amps[index].priv, &events);
			if (error == 0 && events != 0U) {
				/* It stays paused until the stream is started again. */
				(void)ctl->amps[index].ops->pause(ctl->amps[index].priv, 0);
				ctl->amp_held |= 1U << index;
			}

			mutex_unlock(&ctl->amp_mutex);
		}

		ctl->amp_check_next = now + kern_ms_to_ticks(ACE_SETUP_AMP_CHECK_MS);
	}

	due = ctl->amp_check_next;

	mutex_unlock(&ctl->ctl_mutex);

	/* The time of the next look. */
	return due;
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

	kern_logf_debug(KERN_LOG_CLASS_AUDIO, "ace: irq gis %u cis %u sdw %u\n", gis, cis, *sdw);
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

			mutex_lock(&ctl->ctl_mutex);
			setup_broken(ctl);
			mutex_unlock(&ctl->ctl_mutex);

			return ACE_JOB_NONE;
		}
	}
}

/*
 * Brings the peripheral side back after the link is up: finds the codec on
 * the bus again, brings the data ports and the codec back to what they were,
 * writes the route and sets the streams that were stalled running again.
 *
 * *stage names the step that failed.  A stop request ends it with ECANCELED.
 * *amps_stale tells whether a chip reset left an amplifier that has to be set
 * up again.
 */
static int
setup_revive(
	struct ace_controller *ctl,
	const struct ace_cancel *cancel,
	unsigned enumerate_ms,
	const char **stage,
	unsigned *amps_stale)
{
	struct ace_fn_inst *fn;
	uint32_t relid;
	unsigned link;
	unsigned has_route;
	unsigned clock_held;
	int error;

	/* No amplifier needs to be set up again unless the checks below say so. */
	*amps_stale = 0;

	/* The codecs that were there attach again at the default number and are given their numbers. */
	*stage = "enumerate";
	error = setup_enumerate(ctl, cancel, enumerate_ms, 1);
	if (error != 0)
		return error;

	/* The data ports of both sides start from a state both agree on. */
	*stage = "ports";
	for (link = 0;
	     link < ACE_LINKS_MAX;
	     link++) {
		if ((ctl->link_mask & (1U << link)) == 0U)
			continue;

		error = sdw_port_realign(&ctl->links[link].ports);
		if (error != 0)
			return error;
	}

	/* The codecs are identified again, as after the first enumeration. */
	*stage = "identify";
	error = setup_identify(ctl);
	if (error != 0)
		return error;

	fn = &ctl->fn[0];

	/* A reset indicator of 0 shows that the chip was reset, which loses the SPI master's set-up. */
	*stage = "reset-indicator";
	error = fn->ops->reset_seen(fn->priv, &relid);
	if (error != 0)
		return error;

	*stage = "boot";
	error = setup_boot(ctl, cancel);
	if (error != 0)
		return error;

	/*
	 * The SPI master is set up again after a chip reset, in a step of its
	 * own, without the codec's lock.  Only the speaker needs it, so a
	 * failure is logged by the codec's driver and the headphone goes on.
	 */
	if (relid == 0U && fn->child_count != 0U) {
		error = fn->ops->children_init(fn->priv, fn->child_count);

		/*
		 * The amplifiers were not reset with the codec, but they only
		 * keep their firmware if nothing else reset them; one that
		 * does not answer, or has lost it, is set up again.
		 */
		if (error == 0)
			*amps_stale = setup_amps_verify(ctl);
	}

	/* Checks whether a route has to be written back, which requires the codec's clock. */
	has_route = 0;

	mutex_lock(&ctl->ctl_mutex);

	if (ctl->route_out != ACE_OUT_NONE || ctl->route_in != ACE_IN_NONE)
		has_route = 1;

	mutex_unlock(&ctl->ctl_mutex);

	/*
	 * Holds the codec's clock across the route restore and the stream
	 * restart so the amplifiers can start up and any stalled stream
	 * inherits the running clock without cycling it.
	 */
	clock_held = 0;
	if (has_route != 0U) {
		*stage = "clock";
		error = fn->ops->clock_get(fn->priv, cancel);
		if (error != 0)
			return error;

		clock_held = 1;
	}

	/* The route and the volume the codec lost are written back. */
	*stage = "route";
	error = setup_route_restore(ctl, cancel);
	if (error != 0) {
		if (clock_held != 0U)
			fn->ops->clock_put(fn->priv);

		return error;
	}

	/* The streams that stalled run again from where the framework counted. */
	*stage = "unpark";
	mutex_lock(&ctl->ctl_mutex);

	error = ace_audio_unpark(ctl);

	mutex_unlock(&ctl->ctl_mutex);

	/* Drops the temporary clock reference; any restarted stream holds its own. */
	if (clock_held != 0U)
		fn->ops->clock_put(fn->priv);

	/* Reports a failed stream restart after returning the clock reference. */
	if (error != 0)
		return error;

	/* Succeeded: the peripheral side is as it was. */
	return 0;
}

/*
 * Writes the route and the volume the codec held before it was booted again.
 *
 * A route that was never written has nothing to restore.
 */
static int
setup_route_restore(
	struct ace_controller *ctl,
	const struct ace_cancel *cancel)
{
	struct audio_volume volume;
	enum ace_out out;
	enum ace_in in;
	int error;

	/* Takes what the mixer holds; nothing else changes it while the worker runs this. */
	mutex_lock(&ctl->ctl_mutex);

	out = ctl->route_out;
	in = ctl->route_in;
	volume = ctl->volume[0];

	mutex_unlock(&ctl->ctl_mutex);

	if (out == ACE_OUT_NONE && in == ACE_IN_NONE)
		return 0;

	error = ctl->fn[0].ops->route_set(ctl->fn[0].priv, out, in, cancel);
	if (error != 0)
		return error;

	error = ctl->fn[0].ops->volume_set(ctl->fn[0].priv, &volume);
	if (error != 0)
		return error;

	/* Succeeded: the codec holds the route and the volume. */
	return 0;
}

/*
 * Resets the link: the manager, the link's power and the controller go down
 * and come up again, so the peripheral starts from nothing.
 */
static int
setup_link_reset(
	struct ace_controller *ctl,
	const char **stage)
{
	int error;

	mutex_lock(&ctl->ctl_mutex);

	ace_pci_hw_down(ctl);

	mutex_unlock(&ctl->ctl_mutex);

	*stage = "bus-reset";
	error = ace_pci_hw_up(ctl, stage);
	if (error != 0) {
		mutex_lock(&ctl->ctl_mutex);

		ace_pci_hw_down(ctl);

		mutex_unlock(&ctl->ctl_mutex);

		return error;
	}

	/* Succeeded: the link runs again. */
	return 0;
}

/*
 * Ends the controller in BROKEN: the streams are put aside, the manager and
 * the link stop and the controller is held in reset.  The device node stays
 * and prepare fails until a later resume builds everything again.
 *
 * The caller holds ctl_mutex and has put the state in BROKEN.
 */
static void
setup_broken(
	struct ace_controller *ctl)
{
	/* Nothing may keep running on a hardware that is about to be reset. */
	ace_audio_park(ctl, ACE_PARK_BROKEN);

	ace_pci_hw_down(ctl);
}

/*
 * Runs the rebuild job after a resume of a controller whose device node
 * exists: the peripheral side is brought back and the stalled streams run
 * again.
 *
 * Returns the job that follows, ACE_JOB_NONE or the recovery after a
 * failure; *bus_reset says whether that job starts by resetting the bus.
 */
static enum ace_setup_job
setup_rebuild(
	struct ace_controller *ctl,
	const struct ace_cancel *cancel,
	unsigned *bus_reset)
{
	struct ace_setup_action action;
	enum ace_setup_job job;
	const char *stage;
	unsigned long irq_flags;
	uint64_t started;
	unsigned stale;
	unsigned sdw;
	int error;

	started = clock_ticks();

	/* Gives the peripheral time to start after the link comes up. */
	stage = "settle";
	error = ace_io_sleep_cancel(&ctl->io, cancel, ACE_SETUP_SETTLE_MS);
	if (error == 0)
		error = setup_revive(ctl, cancel, ACE_SETUP_ENUMERATE_MS, &stage, &stale);

	/* A stop request leaves the job to be taken up again from the state. */
	if (error == ECANCELED) {
		(void)setup_step(ctl, ACE_SETUP_CANCELLED, error, 0, &action);

		return ACE_JOB_NONE;
	}

	if (error != 0) {
		kern_logf("ace: rebuild failed at %s: %d\n", stage, error);

		mutex_lock(&ctl->ctl_mutex);

		/* A stream that would not stop already broke the controller. */
		if (ctl->state == ACE_STATE_BROKEN) {
			mutex_unlock(&ctl->ctl_mutex);

			return ACE_JOB_NONE;
		}

		/*
		 * The recovery goes straight to resetting the bus, and ends in
		 * the amplifier step, which the rebuild did not reach.
		 */
		ctl->setup.recover_from = ACE_STATE_AMPS;
		ctl->setup.recover_attempt = ACE_SETUP_RECOVER_MAX;
		ctl->setup.bus_reset_done = 0;

		job = setup_step_locked(ctl, ACE_SETUP_STAGE_FAILED, error, 0, &action);

		mutex_unlock(&ctl->ctl_mutex);

		*bus_reset = action.bus_reset;

		return job;
	}

	/*
	 * The peripheral side is back, so a prepare may go on while the
	 * amplifiers are set up again; they follow in a state of their own.
	 */
	(void)setup_step(ctl, ACE_SETUP_STAGE_DONE, 0, 0, &action);

	error = setup_amps(ctl, cancel, 0);
	if (error != 0) {
		(void)setup_step(ctl, ACE_SETUP_CANCELLED, error, 0, &action);

		return ACE_JOB_NONE;
	}

	/* The rebuild finished: what was asked of the controller while it ran is stale. */
	job = setup_step(ctl, ACE_SETUP_STAGE_DONE, 0, 0, &action);

	irq_flags = spin_lock_irqsave(&ctl->irq_lock);

	ctl->requests &= ~(ACE_REQ_RECOVER | ACE_REQ_AMP_CHECK);

	spin_unlock_irqrestore(&ctl->irq_lock, irq_flags);

	setup_report_interrupts(ctl, &sdw);

	kern_logf_debug(KERN_LOG_CLASS_AUDIO,
		"ace: rebuild done in %u ms\n",
		(unsigned)kern_ticks_to_ms(clock_ticks() - started));

	/* Succeeded: the controller is as it was before it slept. */
	return job;
}

/*
 * Runs the recover job: the peripheral was lost or the bus kept timing out.
 *
 * Before anything is published the loss ends the set-up.  Afterwards the
 * streams are put aside and the peripheral is looked for again, up to three
 * times; then the bus is reset once; if that fails too the controller is
 * BROKEN.  bus_reset says that the job starts with the bus reset.
 */
static void
setup_recover(
	struct ace_controller *ctl,
	unsigned bus_reset,
	const struct ace_cancel *cancel)
{
	struct ace_setup_action action;
	enum ace_ctl_state before;
	const char *stage;
	const char *why;
	unsigned long irq_flags;
	uint64_t started;
	unsigned attempt;
	unsigned reset;
	unsigned stale;
	int error;

	started = clock_ticks();

	/* Asks the machine what a lost peripheral means in this state. */
	mutex_lock(&ctl->ctl_mutex);

	before = ctl->state;
	if (before == ACE_STATE_PUBLISHED || before == ACE_STATE_AMPS || before == ACE_STATE_READY) {
		ctl->setup.recover_from = before;
		ctl->setup.recover_attempt = 0;
		ctl->setup.bus_reset_done = 0;
	}

	(void)setup_step_locked(ctl, ACE_SETUP_LOST, 0, 0, &action);

	/* Before anything is published the loss ends the set-up. */
	if (action.next == ACE_STATE_SETUP_FAILED) {
		kern_logf("ace: setup stopped at lost: %d\n", ENODEV);

		ace_pci_hw_down(ctl);

		mutex_unlock(&ctl->ctl_mutex);

		return;
	}

	/* The recovery runs, whichever state it was entered from. */
	if (action.next == ACE_STATE_RECOVERING)
		ctl->setup.job = ACE_JOB_RECOVER;

	mutex_unlock(&ctl->ctl_mutex);

	/* A state with nothing to recover leaves the request unanswered. */
	if (action.next != ACE_STATE_RECOVERING)
		return;

	/* Tries until the peripheral is back, the attempts run out or a stop comes. */
	for (;;) {
		mutex_lock(&ctl->ctl_mutex);

		reset = bus_reset != 0U || ctl->setup.recover_attempt >= ACE_SETUP_RECOVER_MAX ? 1U : 0U;
		attempt = ctl->setup.recover_attempt + 1U;
		if (reset != 0U)
			ctl->setup.bus_reset_done = 1;

		/* The streams stop before the hardware under them is reset or lost. */
		ace_audio_park(ctl, reset != 0U ? ACE_PARK_BUS_RESET : ACE_PARK_LOST);

		mutex_unlock(&ctl->ctl_mutex);

		why = "lost";
		if (reset != 0U) {
			why = "bus reset";
			attempt = 1;
		}

		stage = "bus-reset";
		stale = 0;
		error = 0;
		if (reset != 0U)
			error = setup_link_reset(ctl, &stage);
		if (error == 0)
			error = setup_revive(ctl, cancel, ACE_SETUP_REENUMERATE_MS, &stage, &stale);

		/* A stop request leaves the job to be taken up again from the state. */
		if (error == ECANCELED) {
			(void)setup_step(ctl, ACE_SETUP_CANCELLED, error, 0, &action);

			return;
		}

		kern_logf("ace: recover %s attempt %u: %d\n", why, attempt, error);

		/* The peripheral is back: the controller returns to the state it was in. */
		if (error == 0) {
			/* An amplifier a chip reset left unusable sends it through the amplifier set-up. */
			if (stale != 0U) {
				mutex_lock(&ctl->ctl_mutex);

				ctl->setup.recover_from = ACE_STATE_AMPS;

				mutex_unlock(&ctl->ctl_mutex);
			}

			(void)setup_step(ctl, ACE_SETUP_STAGE_DONE, 0, 0, &action);

			/* The amplifiers are set up again when the recovery came from their set-up. */
			if (action.next == ACE_STATE_AMPS) {
				error = setup_amps(ctl, cancel, 0);
				if (error != 0) {
					(void)setup_step(ctl, ACE_SETUP_CANCELLED, error, 0, &action);

					return;
				}

				(void)setup_step(ctl, ACE_SETUP_STAGE_DONE, 0, 0, &action);
			}

			/* What was asked while recovery ran is stale; a bus reset also gave the interrupt back. */
			irq_flags = spin_lock_irqsave(&ctl->irq_lock);

			ctl->requests &= ~(ACE_REQ_RECOVER | ACE_REQ_AMP_CHECK);
			if (reset != 0U)
				ctl->requests &= ~ACE_REQ_EVENT;

			spin_unlock_irqrestore(&ctl->irq_lock, irq_flags);

			kern_logf_debug(KERN_LOG_CLASS_AUDIO,
				"ace: recover done in %u ms\n",
				(unsigned)kern_ticks_to_ms(clock_ticks() - started));

			return;
		}

		/* The attempt failed: the machine says whether to try again, reset the bus or give up. */
		mutex_lock(&ctl->ctl_mutex);

		/* A stream that would not stop already broke the controller. */
		if (ctl->state == ACE_STATE_BROKEN) {
			mutex_unlock(&ctl->ctl_mutex);

			return;
		}

		if (reset == 0U)
			ctl->setup.recover_attempt++;

		(void)setup_step_locked(ctl, ACE_SETUP_STAGE_FAILED, error, 0, &action);

		/* The last attempt failed: the controller stays down. */
		if (action.next == ACE_STATE_BROKEN) {
			kern_logf("ace: recover failed at %s: %d\n", stage, error);

			setup_broken(ctl);

			mutex_unlock(&ctl->ctl_mutex);

			return;
		}

		mutex_unlock(&ctl->ctl_mutex);

		bus_reset = action.bus_reset;
	}
}

/*
 * Moves the streams a broken controller stalled on, one fragment at a time,
 * as if they played silence, so their writers go on and the position and the
 * framework's count stay together.
 *
 * Returns the tick at which the next move is due, or 0 when there is nothing
 * to move.
 */
static uint64_t
setup_broken_tick(
	struct ace_controller *ctl)
{
	struct ace_stream *hda;
	unsigned long irq_flags;
	uint64_t now;
	uint64_t due;
	unsigned fragment;
	unsigned stalled;
	unsigned direction;

	mutex_lock(&ctl->ctl_mutex);

	/* Only a broken controller has streams that nobody will start again soon. */
	stalled = 0;
	if (ctl->state == ACE_STATE_BROKEN) {
		for (direction = 0; direction < ACE_DIRECTIONS; direction++) {
			if (ctl->dir[direction].state == ACE_STREAM_STALLED && ctl->dir[direction].hda != NULL)
				stalled = 1;
		}
	}

	if (stalled == 0U) {
		mutex_unlock(&ctl->ctl_mutex);

		return 0;
	}

	/* Moves the streams on when a fragment's time has passed. */
	now = clock_ticks();
	if (now >= ctl->broken_next) {
		for (direction = 0; direction < ACE_DIRECTIONS; direction++) {
			if (ctl->dir[direction].state != ACE_STREAM_STALLED)
				continue;

			hda = ctl->dir[direction].hda;
			if (hda == NULL)
				continue;

			irq_flags = spin_lock_irqsave(&ctl->irq_lock);

			fragment = ctl->irq_frag_done[direction] + 1U;
			if (fragment >= ctl->irq_fragments[direction])
				fragment = 0;
			ctl->irq_frag_done[direction] = fragment;
			ace_stream_freeze(hda, fragment);

			/* The framework counts the fragment as it counts a completed one. */
			if (ctl->irq_audio != NULL)
				drv_audio_interrupt(ctl->irq_audio, (int)direction);

			spin_unlock_irqrestore(&ctl->irq_lock, irq_flags);
		}

		ctl->broken_next = now + kern_ms_to_ticks(ACE_SETUP_BROKEN_TICK_MS);
	}

	due = ctl->broken_next;

	mutex_unlock(&ctl->ctl_mutex);

	return due;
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
	struct ace_fn_inst *fn;
	unsigned long irq_flags;
	unsigned flags;
	unsigned requested;
	unsigned link;
	unsigned index;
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

	/* The link interrupt is shared, so every link in use is looked at. */
	for (link = 0;
	     link < ACE_LINKS_MAX;
	     link++) {
		if ((ctl->link_mask & (1U << link)) == 0U)
			continue;

		/* Reads the status of the peripherals and clears the manager's causes. */
		error = sdw_bus_service(&ctl->links[link].bus, &changes);
		if (error != 0) {
			kern_logf("ace: sdw service failed: %d\n", error);

			continue;
		}

		/* What happened is told to the codec that has the number; a number no codec has is ignored. */
		for (index = 0;
		     index < ctl->fn_count;
		     index++) {
			fn = &ctl->fn[index];
			if (fn->link != link || fn->present == 0U || fn->dev_num == 0U)
				continue;

			/* The codec left the bus unexpectedly: asks for the recovery. */
			if ((changes.detached & (1U << fn->dev_num)) != 0U) {
				kern_logf("ace: sdw dev%u detached\n", fn->dev_num);
				ace_setup_request(ctl, ACE_REQ_RECOVER);
			}

			/* The codec asks for service: its interrupts are read. */
			if ((changes.alert & (1U << fn->dev_num)) != 0U)
				setup_alert(ctl, index);
		}
	}

	/* Succeeded: the interrupt was served. */
	return 1;
}

/*
 * Serves the codec's request for service: reads what the peripheral reports,
 * has the codec read and clear its own causes, and acknowledges the report,
 * again while something is still asked.
 *
 * A plug or an unplug at the jack makes the jack be read again.  The end of
 * the type detect is not such a cause: the detect that reads the jack ends
 * with that report itself, and acting on it would read the jack again for
 * ever.
 */
static void
setup_alert(
	struct ace_controller *ctl,
	unsigned index)
{
	struct ace_fn_inst *fn;
	struct sdw_bus *bus;
	unsigned changed;
	unsigned round;
	unsigned plug;
	uint8_t status;
	int still;
	int error;

	fn = &ctl->fn[index];
	bus = &ctl->links[fn->link].bus;
	plug = 0;

	for (round = 0; round < ACE_SETUP_ALERT_ROUNDS; round++) {
		/* Reads what the peripheral reports; a peripheral that stopped asking has nothing. */
		error = sdw_bus_alert_read(bus, fn->dev_num, &status);
		if (error != 0) {
			if (error != ENOENT)
				kern_logf("ace: alert read failed: %d\n", error);

			break;
		}

		if (status == 0U)
			break;

		/* The codec reads and clears its own causes when it has one. */
		if ((status & SDW_PR_INT1_IMPL_DEF) != 0U) {
			changed = 0;

			error = fn->ops->alert(fn->priv, &changed);
			if (error != 0)
				kern_logf("ace: codec interrupt service failed: %d\n", error);
			else if (changed != 0U)
				plug = 1;
		}

		/* The report is acknowledged whatever the service made of it, or it would be raised again. */
		error = sdw_bus_alert_ack(bus, fn->dev_num, status, &still);
		if (error != 0) {
			kern_logf("ace: alert acknowledge failed: %d\n", error);

			break;
		}

		if (still == 0)
			break;
	}

	/* A plug or an unplug makes the jack be read again. */
	if (plug != 0U)
		setup_jack_forget(ctl);
}

/*
 * Forgets what is known of the jack, so the worker reads it again.
 */
static void
setup_jack_forget(
	struct ace_controller *ctl)
{
	mutex_lock(&ctl->ctl_mutex);

	ctl->jack = ACE_JACK_UNKNOWN;
	ctl->jack_pending = 1;

	mutex_unlock(&ctl->ctl_mutex);
}

/*
 * Reads what is plugged into the jack when something may have changed it,
 * if the hardware can answer, and records it for the route.
 *
 * The read is tried once for each change.  One that fails leaves the jack
 * unknown, which the route takes for a plug of no kind, until the next
 * change.
 */
static void
setup_jack_read(
	struct ace_controller *ctl)
{
	enum ace_jack jack;
	unsigned flags;
	unsigned go;
	int verdict;
	int error;

	/* Looks at whether there is something to read and whether it can be. */
	flags = ace_pci_flags(ctl);
	go = 0;

	mutex_lock(&ctl->ctl_mutex);

	verdict = ace_setup_ready_rule(ctl->state, flags);
	if (ctl->jack_pending != 0U && verdict == (int)ACE_READY_NOW && (flags & ACE_FLAG_LINK_ON) != 0U) {
		/* The try is used up whether or not the read works. */
		ctl->jack_pending = 0;
		go = 1;
	}

	mutex_unlock(&ctl->ctl_mutex);

	if (go == 0U)
		return;

	error = ctl->fn[0].ops->jack_read(ctl->fn[0].priv, &jack);
	if (error != 0) {
		kern_logf("ace: jack read failed: %d\n", error);

		return;
	}

	mutex_lock(&ctl->ctl_mutex);

	ctl->jack = jack;

	mutex_unlock(&ctl->ctl_mutex);
}

/*
 * Decides what a finished step leads to.
 *
 * The set-up job walks LINK_UP, ENUMERATING, CODEC_IDENTIFIED, SETUP_DONE1,
 * FW_ROOT, CODEC_BOOTED, STREAMS, PUBLISHED and AMPS, which ends in READY;
 * a restart that succeeded continues as the job the resume asked for, which
 * event->requests names.
 */
static void
next_stage_done(
	const struct ace_setup_state *state,
	const struct ace_setup_event *event,
	struct ace_setup_action *action)
{
	/* The amplifiers are the last step of every job that reaches them. */
	if (state->state == ACE_STATE_AMPS) {
		action->next = ACE_STATE_READY;
		action->job = ACE_JOB_NONE;

		return;
	}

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

	/* A rebuild that worked goes on to the amplifiers, as the set-up does. */
	if (state->job == ACE_JOB_REBUILD) {
		if (state->state == ACE_STATE_REBUILDING)
			action->next = ACE_STATE_AMPS;

		return;
	}

	/* A recovery that worked returns to the state it started from. */
	if (state->job == ACE_JOB_RECOVER) {
		if (state->state == ACE_STATE_RECOVERING)
			action->next = state->recover_from;

		return;
	}

	/* Only the set-up job has the steps below. */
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
		action->job = ACE_JOB_SETUP;
		break;

	case ACE_STATE_PUBLISHED:
		action->next = ACE_STATE_AMPS;
		action->job = ACE_JOB_SETUP;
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

	/* A failed rebuild is recovered, starting with a reset of the bus. */
	if (state->job == ACE_JOB_REBUILD) {
		action->next = ACE_STATE_RECOVERING;
		action->job = ACE_JOB_RECOVER;
		action->bus_reset = 1;

		return;
	}

	/*
	 * A failed recovery looks for the peripheral again until the attempts
	 * run out, then resets the bus once, then gives up; recover_attempt
	 * already counts the failure.
	 */
	if (state->job == ACE_JOB_RECOVER) {
		if (state->bus_reset_done != 0U) {
			action->next = ACE_STATE_BROKEN;
		} else {
			action->next = ACE_STATE_RECOVERING;
			action->job = ACE_JOB_RECOVER;
			if (state->recover_attempt >= ACE_SETUP_RECOVER_MAX)
				action->bus_reset = 1;
		}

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
