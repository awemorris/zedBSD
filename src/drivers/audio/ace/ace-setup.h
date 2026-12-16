/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The worker thread's step machine: the controller's states, the jobs the
 * worker runs (set up, rebuild, restart, recover), the markers that ask the
 * worker to stop or to quiesce, and the wait that prepare and start use
 * while the controller is not ready.
 *
 * The decisions are made by pure functions, so every transition can be
 * checked without hardware.  The flag and request bits that the markers use
 * are defined with the controller structure; a function here takes them as
 * plain unsigned values.
 */

#ifndef ACE_SETUP_H
#define ACE_SETUP_H

#include "ace-io.h"

struct ace_controller;

/*
 * The states of the controller.
 *
 * The first group are the states of attach: UNBOUND, RESET, CAPS, ACPI, IRQ,
 * WORKER and LINK_UP, with STOPPED for a failed attach.  The second group
 * are the steps of the worker's set-up job: ENUMERATING, CODEC_IDENTIFIED,
 * SETUP_DONE1 (the end of the first stage), FW_ROOT, CODEC_BOOTED, STREAMS,
 * PUBLISHED, AMPS and READY, with SETUP_FAILED for a failed job.  The third
 * group are the states of recovery and power: REBUILDING and RECOVERING for
 * the jobs of that name, RESTARTING after a failed synchronous resume,
 * BROKEN after recovery failed (the device node stays and prepare fails),
 * SUSPENDED, STOPPING for detach, and DETACH_FAILED when detach could not
 * stop the worker.  The state is protected by ctl_mutex.
 */
enum ace_ctl_state {
	ACE_STATE_UNBOUND,
	ACE_STATE_RESET,
	ACE_STATE_CAPS,
	ACE_STATE_ACPI,
	ACE_STATE_IRQ,
	ACE_STATE_WORKER,
	ACE_STATE_LINK_UP,
	ACE_STATE_ENUMERATING,
	ACE_STATE_CODEC_IDENTIFIED,
	ACE_STATE_SETUP_DONE1,
	ACE_STATE_FW_ROOT,
	ACE_STATE_CODEC_BOOTED,
	ACE_STATE_STREAMS,
	ACE_STATE_PUBLISHED,
	ACE_STATE_AMPS,
	ACE_STATE_READY,
	ACE_STATE_SETUP_FAILED,
	ACE_STATE_REBUILDING,
	ACE_STATE_RECOVERING,
	ACE_STATE_RESTARTING,
	ACE_STATE_BROKEN,
	ACE_STATE_SUSPENDED,
	ACE_STATE_STOPPING,
	ACE_STATE_STOPPED,
	ACE_STATE_DETACH_FAILED
};

/*
 * The job that resume asks the worker to run next.
 *
 * Suspend decides it: SETUP when the device node was never published, so the
 * set-up starts again from its first step, and REBUILD when it was.
 */
enum ace_resume_job {
	ACE_RESUME_SETUP,
	ACE_RESUME_REBUILD
};

/*
 * The operation that waits for the controller to be ready.
 */
enum ace_ready_op {
	ACE_READY_PREPARE,
	ACE_READY_START
};

/*
 * The verdict of the ready rule for one state and set of markers.
 *
 * READY_NOW: go ahead.  WAIT: sleep until the state changes.  FAIL: return
 * EIO.
 */
enum ace_ready_verdict {
	ACE_READY_NOW,
	ACE_READY_WAIT,
	ACE_READY_FAIL
};

/*
 * The jobs the worker runs, one at a time.
 *
 * NONE means no job is running.
 */
enum ace_setup_job {
	ACE_JOB_NONE,
	ACE_JOB_SETUP,
	ACE_JOB_REBUILD,
	ACE_JOB_RESTART,
	ACE_JOB_RECOVER
};

/*
 * The kinds of event the step machine reacts to.
 *
 * STAGE_DONE: a step succeeded.  STAGE_FAILED: a step failed with the
 * error of the event.  CANCELLED: a step stopped with ECANCELED.  WOKE: the
 * worker begins a turn with no job requested and the step machine decides
 * whether to resume an interrupted job.  LOST: the peripheral disappeared
 * unexpectedly.  TROUBLE: three timeouts in a row.
 */
enum ace_setup_event_kind {
	/* fields: begin */
	ACE_SETUP_STAGE_DONE,
	ACE_SETUP_STAGE_FAILED,
	ACE_SETUP_CANCELLED,
	ACE_SETUP_WOKE,
	ACE_SETUP_LOST,
	ACE_SETUP_TROUBLE
	/* fields: end */
};

/*
 * The record of the worker's job.
 *
 * One instance stands for the job in progress and its retry counters.  The
 * worker owns it while a job runs; resume may write it while the worker is
 * quiescent.  state and flags are copies taken before each decision: state
 * under ctl_mutex, flags under irq_lock.
 */
struct ace_setup_state {
	/* fields: begin */
	enum ace_ctl_state state;
	unsigned flags;
	enum ace_setup_job job;
	enum ace_ctl_state recover_from;
	unsigned recover_attempt;
	unsigned bus_reset_done;
	unsigned restart_attempt;
	/* fields: end */
};

/*
 * One event given to the step machine.
 *
 * error is the errno of a failed step, 0 otherwise; requests is a copy of
 * the requests taken under irq_lock.
 */
struct ace_setup_event {
	/* fields: begin */
	enum ace_setup_event_kind kind;
	int error;
	unsigned requests;
	/* fields: end */
};

/*
 * The decision the step machine returns.
 *
 * next is the state to enter (the current state when it does not change),
 * job is the job to run next (NONE to end the job) and requests are the
 * requests to raise.
 */
struct ace_setup_action {
	/* fields: begin */
	enum ace_ctl_state next;
	enum ace_setup_job job;
	unsigned requests;
	unsigned bus_reset;	/* nonzero: reset the bus before the job's first step */
	/* fields: end */
};

/*
 * Raises requests for the worker and wakes it.
 *
 * Input: ctl is a controller; what is a set of request bits, or 0 to wake the
 * worker without raising anything (used when the worker's wait deadline
 * changed).
 * Output: the request bits are set and the worker is woken, both under
 * irq_lock.
 * Precondition: none.
 * Errors: none.
 * Spec: none.
 * Untrusted input: unknown bits are stored and ignored.
 * Locks: takes irq_lock; the caller must not hold it.  Callable from a hook
 * that runs with the bus lock held.
 */
void
ace_setup_request(
	struct ace_controller *ctl,
	unsigned what);

/*
 * Fills the cancel port that jobs give to the layers below.
 *
 * Input: ctl is a controller; cancel is not NULL.
 * Output: cancel reports a stop when the worker was asked to stop or to
 * abandon the job.
 * Precondition: none.
 * Errors: none.
 * Spec: none.
 * Untrusted input: not applicable.
 * Locks: none.
 */
void
ace_setup_cancel_init(
	struct ace_controller *ctl,
	struct ace_cancel *cancel);

/*
 * Runs one turn of the worker.
 *
 * Input: ctl is a controller.
 * Output: one turn: honours stop, quiesces for suspend, runs one job,
 * serves events, updates routes, checks the amplifiers and re-enables the
 * link interrupt, then sleeps or returns.  An interrupted job is resumed
 * from the state.
 * Precondition: called only by the worker thread, holding no lock.
 * Errors: none; failures are recorded as states and logged.
 * Spec: none.
 * Untrusted input: not applicable.
 * Locks: takes irq_lock, ctl_mutex and amp_mutex inside; the caller holds
 * none.
 */
void
ace_setup_run(
	struct ace_controller *ctl);

/*
 * Asks the worker to stop its job and waits until it is quiescent.
 *
 * Input: ctl is a controller; timeout_ms is the longest wait.
 * Output: on success the worker is idle, the suspending and stop-job markers
 * are set and the quiescent marker is seen.  On EBUSY the markers stay set
 * and the caller must call ace_setup_unquiesce.
 * Precondition: used by suspend only.
 * Errors: EBUSY when the worker is not quiescent at the deadline.
 * Spec: none.
 * Untrusted input: not applicable.
 * Locks: takes irq_lock; may sleep; the caller holds neither irq_lock nor
 * ctl_mutex.
 */
int
ace_setup_quiesce(
	struct ace_controller *ctl,
	unsigned timeout_ms);

/*
 * Ends the quiescent state and starts a job.
 *
 * Input: ctl is a controller; job is the job to request: ACE_JOB_SETUP,
 * ACE_JOB_REBUILD, ACE_JOB_RESTART, or ACE_JOB_NONE after a failed suspend.
 * Output: the suspending, stop-job and quiescent markers are cleared, the job
 * is requested, and the worker and the waiters for readiness are woken.
 * With ACE_JOB_NONE a job that was interrupted is not lost: the worker
 * resumes it from the state at the start of its next turn.
 * Precondition: the caller holds ctl_mutex.
 * Errors: none.
 * Spec: none.
 * Untrusted input: not applicable.
 * Locks: ctl_mutex held by the caller; takes irq_lock.
 */
void
ace_setup_unquiesce(
	struct ace_controller *ctl,
	unsigned job);

/*
 * Changes the controller state and wakes the waiters.
 *
 * Input: ctl is a controller; state is the new state.
 * Output: the state is stored and every waiter for readiness is woken.
 * Every change of the state goes through this function.
 * Precondition: the caller holds ctl_mutex.
 * Errors: none.
 * Spec: none.
 * Untrusted input: not applicable.
 * Locks: ctl_mutex held by the caller; it wakes a queue whose condition lock
 * is ctl_mutex.
 */
void
ace_setup_set_state(
	struct ace_controller *ctl,
	enum ace_ctl_state state);

/*
 * Waits until prepare or start may proceed.
 *
 * Input: ctl is a controller; capture is nonzero for the recording
 * direction; op is the operation; timeout_ms is the longest time the
 * controller may stay in one state.
 * Output: returns 0 when the rule says go.  While it says wait, ctl_mutex is
 * released and the caller sleeps; after each wake the rule is evaluated again.
 * The deadline restarts whenever the state or a marker changes, and time
 * spent with the suspending marker set does not count.  On return 0 the
 * direction's stream is checked: for prepare it must be idle or prepared;
 * for start it must be prepared.
 * Precondition: the caller holds ctl_mutex.
 * Errors: EIO when the rule says fail, or when a start finds the stream idle
 * because a reset voided its preparation; ETIMEDOUT when the deadline
 * passes; EBUSY when the stream is in an unexpected state.
 * Spec: none.
 * Untrusted input: not applicable.
 * Locks: ctl_mutex held by the caller and released while sleeping.
 */
int
ace_setup_wait_ready(
	struct ace_controller *ctl,
	int capture,
	enum ace_ready_op op,
	unsigned timeout_ms);

/*
 * Tells whether the worker was asked to stop or abandon its job.
 *
 * Input: controller is a struct ace_controller pointer, as the context of a
 * cancel port.
 * Output: returns nonzero when a stop marker is set.
 * Precondition: none.
 * Errors: none.
 * Spec: none.
 * Untrusted input: not applicable.
 * Locks: takes irq_lock; it never sleeps.  Callable with any lock held.
 */
int
ace_setup_cancel_requested(
	void *controller);

/*
 * Decides the next state and job for an event.
 *
 * Input: state is the machine's record; event is the event; action is not
 * NULL.
 * Output: on success action holds the decision.  No input is modified.
 * Precondition: none.
 * Errors: EINVAL for a NULL argument or an event kind outside the enumeration.
 * Spec: none.
 * Untrusted input: not applicable.
 * Locks: none; the function is pure.
 */
int
ace_setup_next(
	const struct ace_setup_state *state,
	const struct ace_setup_event *event,
	struct ace_setup_action *action);

/*
 * Applies the ready rule to a state and the markers.
 *
 * Input: state is the controller state; flags are the markers under irq_lock.
 * Output: returns a value of enum ace_ready_verdict.  The
 * markers outrank the state: detaching fails, then suspending waits, and
 * otherwise the state decides: published, amplifier set-up and ready states
 * go ahead, the suspended, restarting, rebuilding and recovering states wait,
 * and everything else fails.
 * Precondition: none.
 * Errors: none.
 * Spec: none.
 * Untrusted input: an unknown state fails.
 * Locks: none; the function is pure.
 */
int
ace_setup_ready_rule(
	enum ace_ctl_state state,
	unsigned flags);

#endif
