/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The node's supervised jobs (see session.h).
 *
 * A reservation holds a slot of the session's render context and the
 * completion it was given.  The commit submits the slot as a job that
 * only writes its seqno, so it finishes after every earlier job of the
 * context.  A reservation is committing while its job is submitted, and no
 * cancel takes it then.  A normal cancel gives the slot back with no callback; a fault
 * cancel keeps the reservation, as retained, until the session stops or
 * closes, which end it with an error (it never reached the GPU).
 */

#include "session.h"
#include <kern/kcrt.h>

#include <uapi/errno.h>
#include <stddef.h>
#include <stdint.h>

static int xe_job_reserve(void *opaque, void *private_session, uint32_t timeline, struct drv_gpu_completion *completion, void **reservation);
static int xe_job_commit(void *opaque, void *private_session, void *reservation, struct drv_gpu_completion *completion);
static int xe_job_cancel(void *opaque, void *private_session, void *reservation, struct drv_gpu_completion *completion, unsigned fault);
static int xe_job_capacity(void *opaque, void *private_session, uint32_t timeline, unsigned *available);
static struct xe_reservation *xe_reservation_find_locked(struct xe_session *session, void *token, struct drv_gpu_completion *completion);
static int xe_job_reserve_slot(struct xe_session *session, struct xe_context **context, unsigned *slot);
static int xe_job_submit_reserved(struct xe_device *device, struct xe_context *context, unsigned slot, struct drv_gpu_completion *completion);

/* The supervised-job operations of the node. */
static const struct drv_gpu_job_ops xe_job_ops = {
	xe_job_reserve,
	xe_job_commit,
	xe_job_cancel,
	xe_job_capacity,
	NULL
};

/*
 * Binds the supervised job operations into the node's table.
 */
void
drv_xe_job_bind_ops(
	struct drv_gpu_ops *ops)
{
	ops->jobs = &xe_job_ops;
}

/*
 * Finishes a session's retained reservations with an error, giving their
 * context slots back.
 */
void
drv_xe_job_release_retained(
	struct xe_session *session,
	int error)
{
	struct drv_gpu_completion *finished[XE_SESSION_RESERVATIONS];
	struct xe_reservation *reservation;
	unsigned count;
	unsigned index;
	unsigned long enabled;

	/* Collects the retained completions and frees their records. */
	enabled = spin_lock_irqsave(&session->reservation_lock);

	count = 0U;
	for (index = 0U; index < XE_SESSION_RESERVATIONS; index++) {
		reservation = &session->reservations[index];
		if (reservation->state != XE_RESERVATION_RETAINED)
			continue;

		drv_xe_context_unreserve(reservation->context, reservation->slot);
		finished[count] = reservation->completion;
		count++;
		kern_memset(reservation, 0, sizeof(*reservation));
	}

	spin_unlock_irqrestore(&session->reservation_lock, enabled);

	/* Ends each one with the lock dropped. */
	for (index = 0U; index < count; index++)
		drv_gpu_complete(finished[index], error);
}

/* Reserves a slot of the session's render context before any submission. */
static int
xe_job_reserve(
	void *opaque,
	void *private_session,
	uint32_t timeline,
	struct drv_gpu_completion *completion,
	void **token)
{
	struct xe_device *device;
	struct xe_session *session;
	struct xe_context *context;
	struct xe_reservation *reservation;
	unsigned slot;
	unsigned index;
	unsigned long enabled;
	int error;

	device = opaque;
	session = private_session;

	/* A reservation needs its callback and a place for the token. */
	if (completion == NULL || token == NULL)
		return EINVAL;
	*token = NULL;

	/* Jobs name a queue timeline: nonzero, and one the capset can name. */
	if (timeline == XE_TIMELINE_DEFAULT || timeline >= XE_TIMELINE_LIMIT)
		return EINVAL;

	/* A failed device or a stopping session takes no new work. */
	if (device->recovery.failed != 0U || session->stopping != 0U)
		return ENODEV;

	/* The context is made at the session's first job, which reaches the GuC and the GGTT: the device is awake until the reservation is made. */
	error = drv_xe_rpm_get(&device->rpm);
	if (error != 0)
		return error;

	error = xe_job_reserve_slot(session, &context, &slot);

	drv_xe_rpm_put(&device->rpm);

	if (error != 0)
		return error;

	/* A record for it; there are as many records as slots. */
	enabled = spin_lock_irqsave(&session->reservation_lock);

	reservation = NULL;
	for (index = 0U; index < XE_SESSION_RESERVATIONS; index++) {
		if (session->reservations[index].state == XE_RESERVATION_FREE) {
			reservation = &session->reservations[index];
			break;
		}
	}

	if (reservation != NULL) {
		reservation->state = XE_RESERVATION_RESERVED;
		reservation->context = context;
		reservation->slot = slot;
		reservation->completion = completion;
	}

	spin_unlock_irqrestore(&session->reservation_lock, enabled);

	if (reservation == NULL) {
		drv_xe_context_unreserve(context, slot);
		return EAGAIN;
	}

	*token = reservation;

	/* Succeeded: the framework supervises the reservation until its commit or cancel. */
	return 0;
}

/* Submits a reserved slot as a job that only writes its seqno. */
static int
xe_job_commit(
	void *opaque,
	void *private_session,
	void *token,
	struct drv_gpu_completion *completion)
{
	struct xe_device *device;
	struct xe_session *session;
	struct xe_reservation *reservation;
	struct xe_context *context;
	unsigned slot;
	unsigned long enabled;
	int error;

	device = opaque;
	session = private_session;

	if (token == NULL || completion == NULL)
		return EINVAL;

	/* The token must name a reservation that still holds this callback. */
	enabled = spin_lock_irqsave(&session->reservation_lock);

	reservation = xe_reservation_find_locked(session, token, completion);
	context = NULL;
	slot = 0U;
	error = ESTALE;
	if (reservation != NULL && reservation->state == XE_RESERVATION_RESERVED) {
		context = reservation->context;
		slot = reservation->slot;
		error = 0;
	}

	/* No commit follows a failure or a stop. */
	if (error == 0 && (device->recovery.failed != 0U || session->stopping != 0U))
		error = ENODEV;

	/* While the job is submitted, no cancel takes the reservation. */
	if (error == 0)
		reservation->state = XE_RESERVATION_COMMITTING;

	spin_unlock_irqrestore(&session->reservation_lock, enabled);

	if (error != 0)
		return error;

	/* The job: its completion follows every earlier job of the context. */
	error = xe_job_submit_reserved(device, context, slot, completion);

	/* Submitted, the slot is the context's and the record is free; refused, the reservation stands. */
	enabled = spin_lock_irqsave(&session->reservation_lock);

	if (error == 0) {
		kern_memset(reservation, 0, sizeof(*reservation));
	} else {
		reservation->state = XE_RESERVATION_RESERVED;
	}

	spin_unlock_irqrestore(&session->reservation_lock, enabled);

	if (error != 0)
		return error;

	/* Succeeded: the completion is delivered when the seqno is written or the context fails. */
	return 0;
}

/* Withdraws a reservation; a fault cancel keeps its callback until the session stops. */
static int
xe_job_cancel(
	void *opaque,
	void *private_session,
	void *token,
	struct drv_gpu_completion *completion,
	unsigned fault)
{
	struct xe_device *device;
	struct xe_session *session;
	struct xe_reservation *reservation;
	unsigned long enabled;
	int error;

	device = opaque;
	session = private_session;

	if (token == NULL || completion == NULL || fault > 1U)
		return EINVAL;

	enabled = spin_lock_irqsave(&session->reservation_lock);

	/* The token must name a reservation that still holds this callback. */
	reservation = xe_reservation_find_locked(session, token, completion);
	error = 0;
	if (reservation == NULL)
		error = ESTALE;

	/* A reservation being committed is the commit's; a normal cancel needs one not yet retained. */
	if (error == 0 && reservation->state == XE_RESERVATION_COMMITTING)
		error = ESTALE;
	if (error == 0 && fault == 0U && reservation->state != XE_RESERVATION_RESERVED)
		error = ESTALE;

	if (error == 0) {
		if (fault != 0U) {
			/* An uncertain outcome keeps the slot and the callback. */
			reservation->state = XE_RESERVATION_RETAINED;
		} else {
			/* A definite withdrawal gives the slot back with no callback. */
			drv_xe_context_unreserve(reservation->context, reservation->slot);
			kern_memset(reservation, 0, sizeof(*reservation));
		}
	}

	spin_unlock_irqrestore(&session->reservation_lock, enabled);

	if (error != 0)
		return error;

	/* The freed slot is capacity for the next reservation. */
	if (fault == 0U && device->node != NULL && device->node->gpu != NULL)
		drv_gpu_capacity_changed(device->node->gpu);

	/* Succeeded. */
	return 0;
}

/* Reports how many jobs the session's render context can take now. */
static int
xe_job_capacity(
	void *opaque,
	void *private_session,
	uint32_t timeline,
	unsigned *available)
{
	struct xe_device *device;
	struct xe_session *session;
	struct xe_context *context;

	device = opaque;
	session = private_session;

	if (available == NULL)
		return EINVAL;
	*available = 0U;

	if (timeline == XE_TIMELINE_DEFAULT || timeline >= XE_TIMELINE_LIMIT)
		return EINVAL;

	/* A failed device has none. */
	if (device->recovery.failed != 0U)
		return ENODEV;

	/* A session before its first job has every slot of the context it will make. */
	context = session->contexts[XE_SESSION_RENDER];
	if (context == NULL) {
		*available = XE_CONTEXT_JOBS;
		return 0;
	}

	*available = drv_xe_context_capacity(context);

	/* Succeeded: the framework combines it with its own ledger. */
	return 0;
}

/* Resolves a token to the session's reservation with that callback, or NULL; the caller holds the reservation lock. */
static struct xe_reservation *
xe_reservation_find_locked(
	struct xe_session *session,
	void *token,
	struct drv_gpu_completion *completion)
{
	unsigned index;

	/* Compares addresses only; the token is never followed before it is found. */
	for (index = 0U; index < XE_SESSION_RESERVATIONS; index++) {
		if (token != (void *)&session->reservations[index])
			continue;

		if (session->reservations[index].state != XE_RESERVATION_FREE &&
		    session->reservations[index].completion == completion)
			return &session->reservations[index];
	}

	return NULL;
}

/* Reports the session's render context, made at its first job, with a free slot reserved in it. */
static int
xe_job_reserve_slot(
	struct xe_session *session,
	struct xe_context **context,
	unsigned *slot)
{
	int error;

	error = drv_xe_session_context(session, XE_SESSION_RENDER, context);
	if (error != 0)
		return error;

	/* A slot of the context. */
	error = drv_xe_context_reserve(*context, slot);
	if (error != 0)
		return error;

	/* Succeeded: the slot is the caller's until it submits or gives it back. */
	return 0;
}

/* Submits a reserved slot's job with the device awake until the submission is through. */
static int
xe_job_submit_reserved(
	struct xe_device *device,
	struct xe_context *context,
	unsigned slot,
	struct drv_gpu_completion *completion)
{
	uint32_t seqno;
	int error;

	/* The job reaches the GuC, so the device is awake until it is submitted (the job holds its own user from there). */
	error = drv_xe_rpm_get(&device->rpm);
	if (error != 0)
		return error;

	error = drv_xe_context_submit(context, slot, NULL, 0U, 0U, completion, &seqno);

	drv_xe_rpm_put(&device->rpm);

	/* The submission's result. */
	return error;
}
