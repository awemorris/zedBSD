/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The command transport between a GT and its GuC.
 *
 * One object holds two rings and their descriptors: the host writes
 * requests into one and rings the GuC's doorbell, the GuC writes replies
 * and events into the other and raises its interrupt.  The rings' places
 * are given to the GuC through the message registers when the transport is
 * turned on, after every load.
 *
 * A sender takes a fence, writes its request and, when it wants a reply,
 * waits for the reply naming its fence.  The replies are read by a
 * receiver thread of the GT's own, which the interrupt wakes: it hands
 * each reply to the sender waiting for it and acts on each event, and it
 * never sends anything itself, so a sender waiting for a reply never waits
 * for the thread that delivers it.  While a sender waits, the receiver also
 * looks at its ring now and then without an interrupt, so a lost interrupt
 * costs time but no reply.
 *
 * A ring whose descriptor holds what neither side wrote marks the
 * transport broken: nothing more is sent, every waiting sender fails, and
 * only a new load (which turns the transport on again) mends it.
 */

#include "xe.h"
#include "regs.h"
#include <kern/clock.h>
#include <kern/device-io.h>
#include <kern/kcrt.h>
#include <kern/klog.h>
#include <kern/sched.h>
#include <kern/thread.h>

#include <uapi/errno.h>

/*
 * How long a sender waits for a reply, how many times and how far apart
 * (a growing number of steps) a request the GuC asks to retry is sent
 * again, and how a sender waits for room in a full ring: sleeps doubling
 * from the first to the last before it gives up.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_ct.c
 * (guc_ct_send_recv(): the wait of HZ, GUC_SEND_RETRY_LIMIT,
 * GUC_SEND_RETRY_MSLEEP; guc_ct_send_locked(): the sleeps from 1 ms to
 * 1024 ms).
 */
#define XE_CT_REPLY_TIMEOUT_MS		1000U
#define XE_CT_RETRY_LIMIT		50U
#define XE_CT_RETRY_STEP_MS		5U
#define XE_CT_FULL_FIRST_MS		1U
#define XE_CT_FULL_LAST_MS		1024U

/* How many busy replies, each giving the sender a new wait, a sender waits through. */
#define XE_CT_BUSY_LIMIT		10U

/* How long the receiver sleeps while a sender waits before it looks at its ring without an interrupt. */
#define XE_CT_RECEIVE_POLL_MS		100U

static void xe_ct_receiver(void *argument);
static void xe_ct_receive(struct xe_gt *gt);
static void xe_ct_reply(struct xe_gt *gt, const struct xe_ct_message *message);
static void xe_ct_event(struct xe_gt *gt, const struct xe_ct_message *message);
static int xe_ct_turn_on(struct xe_gt *gt);
static int xe_ct_configure(struct xe_gt *gt, unsigned key, unsigned words, uint64_t value);
static int xe_ct_send(struct xe_gt *gt, unsigned type, unsigned action, const uint32_t *payload, unsigned words, struct xe_ct_waiter *waiter);
static int xe_ct_write(struct xe_gt *gt, const uint32_t *message, unsigned words);
static int xe_ct_wait(struct xe_ct *ct, struct xe_ct_waiter *waiter);
static void xe_ct_break(struct xe_gt *gt, const char *reason, uint32_t detail);
static void xe_ct_cancel_waiters_locked(struct xe_ct *ct);
static void xe_ct_unlink_locked(struct xe_ct *ct, struct xe_ct_waiter *waiter);
static uint32_t *xe_ct_words(struct xe_ct *ct, uint32_t offset);
static uint32_t xe_ct_descriptor_read(struct xe_ct *ct, uint32_t descriptor, uint32_t field);
static void xe_ct_descriptor_write(struct xe_ct *ct, uint32_t descriptor, uint32_t field, uint32_t value);

/*
 * Makes a GT's command transport: its object and its receiver thread.
 */
int
drv_xe_ct_init(
	struct xe_gt *gt)
{
	struct xe_device *device;
	struct xe_ct *ct;
	struct thread *thread;
	int error;

	device = gt->device;
	ct = &gt->guc.ct;

	/* A transport made by an earlier start is kept. */
	if (ct->initialized != 0U)
		return 0;

	/* Prepares the locks and the queues the senders and the receiver sleep on. */
	(void)mutex_init(&ct->send_lock, LOCK_RANK_DEVICE, "xe ct send");
	(void)mutex_init(&ct->receive_lock, LOCK_RANK_DEVICE, "xe ct receive");
	spin_init(&ct->lock, LOCK_RANK_DEVICE, "xe ct");
	waitq_init(&ct->reply_queue, "xe ct reply");
	waitq_init(&ct->receive_queue, "xe ct receive");

	/* The transport starts off, with no sender waiting. */
	ct->enabled = 0U;
	ct->broken = 0U;
	ct->waiters = NULL;
	ct->send_tail = 0U;
	ct->receive_head = 0U;
	ct->next_fence = 0U;

	/* The rings and descriptors, in one object the GuC reaches through the GGTT. */
	error = drv_xe_object_create(device, XE_CT_BYTES, &ct->object);
	if (error != 0)
		return error;

	error = drv_xe_object_bind(device, &ct->object, device->gts[XE_GT_PRIMARY].graphics->pat_kernel_cached);
	if (error != 0) {
		drv_xe_object_destroy(device, &ct->object);
		return error;
	}

	/*
	 * The receiver counts as running from here on, so a teardown that
	 * follows a successful init always waits for it to leave.
	 */
	ct->receive_pending = 0U;
	ct->receiver_stop = 0U;
	ct->receiver_running = 1U;

	/* Creates the receiver thread, which sleeps until the transport has something. */
	error = kthread_create(xe_ct_receiver, gt, SCHED_PRIORITY_DEFAULT, &thread);
	if (error != 0) {
		ct->receiver_running = 0U;
		drv_xe_object_destroy(device, &ct->object);
		return error;
	}

	/* The receiver reclaims itself when it leaves. */
	ct->receiver = thread;
	thread->detached = 1U;
	thread_start(thread);

	ct->initialized = 1U;

	/* Succeeded: the transport waits to be turned on. */
	return 0;
}

/*
 * Turns a GT's command transport on with its freshly loaded GuC.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_ct.c
 * (xe_guc_ct_enable(), guc_ct_ctb_h2g_init(), guc_ct_ctb_g2h_init(),
 * guc_ct_ctb_h2g_register(), guc_ct_ctb_g2h_register(),
 * guc_ct_control_toggle()) and drivers/gpu/drm/xe/xe_guc.c
 * (xe_guc_enable_communication(), guc_handle_mmio_msg()).
 */
int
drv_xe_ct_enable(
	struct xe_gt *gt)
{
	struct xe_ct *ct;
	uint32_t early;
	unsigned long enabled;
	int error;

	ct = &gt->guc.ct;

	/* A transport that was never made cannot be turned on. */
	if (ct->initialized == 0U)
		return ENODEV;

	/* Keeps every sender and the receiver out while the rings start over. */
	mutex_lock(&ct->send_lock);
	mutex_lock(&ct->receive_lock);

	enabled = spin_lock_irqsave(&ct->lock);

	ct->enabled = 0U;
	ct->broken = 0U;

	spin_unlock_irqrestore(&ct->lock, enabled);

	/* Empties both rings and their descriptors; the GuC reads them only once told where they are. */
	kern_memset(ct->object.buffer.address, 0, XE_CT_BYTES);
	ct->send_tail = 0U;
	ct->receive_head = 0U;
	kern_io_write_barrier();

	/* Gives the GuC the rings and turns the transport on. */
	error = xe_ct_turn_on(gt);
	if (error == 0) {
		enabled = spin_lock_irqsave(&ct->lock);

		ct->enabled = 1U;

		spin_unlock_irqrestore(&ct->lock, enabled);
	}

	mutex_unlock(&ct->receive_lock);
	mutex_unlock(&ct->send_lock);

	/* A GuC that did not take the rings leaves the transport off. */
	if (error != 0) {
		kern_logf("xe: %s GT: the GuC did not take its command transport: %d\n", gt->name, error);
		return error;
	}

	/* What the GuC reported before the transport was on: a crash dump or an exception. */
	early = drv_xe_mmio_read32(&gt->mmio, XE_REG_GUC_SCRATCH + XE_GUC_EARLY_SCRATCH * 4U);
	drv_xe_mmio_write32(&gt->mmio, XE_REG_GUC_SCRATCH + XE_GUC_EARLY_SCRATCH * 4U, 0U);
	if ((early & XE_GUC_EARLY_CRASH_DUMP) != 0U)
		kern_logf("xe: %s GT: the GuC wrote a crash dump to its log before its transport was on\n", gt->name);
	if ((early & XE_GUC_EARLY_EXCEPTION) != 0U)
		kern_logf("xe: %s GT: the GuC took an exception before its transport was on\n", gt->name);

	/* Succeeded: the GuC takes messages. */
	return 0;
}

/*
 * Marks a GT's command transport off and fails every waiting sender.
 */
void
drv_xe_ct_halt(
	struct xe_gt *gt)
{
	struct xe_ct *ct;
	unsigned long enabled;

	ct = &gt->guc.ct;

	/* A transport that was never made has no sender. */
	if (ct->initialized == 0U)
		return;

	/* Turns the sending off and wakes every waiting sender with its request canceled. */
	enabled = spin_lock_irqsave(&ct->lock);

	ct->enabled = 0U;
	xe_ct_cancel_waiters_locked(ct);

	spin_unlock_irqrestore(&ct->lock, enabled);
}

/*
 * Turns a GT's command transport off, stops its receiver thread and gives
 * its object back.
 */
void
drv_xe_ct_fini(
	struct xe_gt *gt)
{
	struct xe_ct *ct;
	unsigned long enabled;
	uint64_t observed;

	ct = &gt->guc.ct;

	/* A transport that was never made holds nothing. */
	if (ct->initialized == 0U)
		return;

	/* No sender may use it any more. */
	drv_xe_ct_halt(gt);

	/* Asks the receiver to leave and waits until it has; the interrupt no longer wakes it. */
	enabled = spin_lock_irqsave(&ct->lock);

	ct->receiver_stop = 1U;
	ct->initialized = 0U;
	waitq_wake_all(&ct->receive_queue);

	/* Sleeps until the receiver reports that it has left its loop. */
	while (ct->receiver_running != 0U) {
		observed = waitq_sequence(&ct->receive_queue);
		(void)waitq_sleep(&ct->receive_queue, &ct->lock, observed, 0U, 0U);
	}

	spin_unlock_irqrestore(&ct->lock, enabled);

	/* Gives the rings back. */
	drv_xe_object_destroy(gt->device, &ct->object);
	ct->receiver = NULL;
}

/*
 * Sends a request to a GT's GuC through the command transport and waits
 * for its reply.
 *
 * A request the GuC asks to retry is sent again with a new fence after a
 * growing sleep; a busy reply gives the sender a new wait.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_ct.c
 * (guc_ct_send_recv()).
 */
int
drv_xe_ct_request(
	struct xe_gt *gt,
	unsigned action,
	const uint32_t *payload,
	unsigned words,
	uint32_t *data)
{
	struct xe_ct_waiter waiter;
	unsigned retries;
	int error;

	/* Sends the request until the GuC answers it for good. */
	retries = 0U;
	for (;;) {
		/* Writes the request with a waiter for its reply. */
		kern_memset(&waiter, 0, sizeof(waiter));
		error = xe_ct_send(gt, XE_HXG_TYPE_REQUEST, action, payload, words, &waiter);
		if (error != 0)
			return error;

		/* Waits for the reply naming the request's fence. */
		error = xe_ct_wait(&gt->guc.ct, &waiter);
		if (error != 0) {
			kern_logf("xe: %s GT: GuC request 0x%04x (fence %u): no reply: %d\n",
			    gt->name,
			    action,
			    waiter.fence,
			    error);

			/* A GuC that stops answering is mended only by a GT reset. */
			if (error == ETIMEDOUT)
				drv_xe_gt_reset_request(gt, "the GuC did not answer a request");
			return error;
		}

		/* A request the GuC asks to retry is sent again after a sleep that grows with each try. */
		if (waiter.type == XE_HXG_TYPE_RETRY) {
			retries++;
			if (retries > XE_CT_RETRY_LIMIT) {
				kern_logf("xe: %s GT: GuC request 0x%04x: still asked to retry after %u tries\n",
				    gt->name,
				    action,
				    XE_CT_RETRY_LIMIT);
				return ETIMEDOUT;
			}

			kern_usleep_range(XE_CT_RETRY_STEP_MS * retries * 1000U, XE_CT_RETRY_STEP_MS * retries * 1000U * 2U);
			continue;
		}

		/* A refused request reports the GuC's error and hint. */
		if (waiter.type == XE_HXG_TYPE_FAILURE) {
			kern_logf("xe: %s GT: GuC request 0x%04x refused: error 0x%x hint 0x%x\n",
			    gt->name,
			    action,
			    (unsigned)waiter.error,
			    (unsigned)waiter.hint);
			return ENXIO;
		}

		/* Succeeded: the reply's data. */
		*data = waiter.data;
		return 0;
	}
}

/*
 * Sends a request to a GT's GuC through the command transport without
 * waiting for a reply.
 */
int
drv_xe_ct_post(
	struct xe_gt *gt,
	unsigned action,
	const uint32_t *payload,
	unsigned words)
{
	int error;

	/* Writes the request with a fence no sender waits on. */
	error = xe_ct_send(gt, XE_HXG_TYPE_POSTED, action, payload, words, NULL);
	if (error != 0)
		return error;

	/* Succeeded: the request is in the ring and the GuC was told. */
	return 0;
}

/*
 * Wakes a GT's receiver thread.
 */
void
drv_xe_ct_interrupt(
	struct xe_gt *gt)
{
	struct xe_ct *ct;
	unsigned long enabled;

	ct = &gt->guc.ct;

	/*
	 * A GuC's interrupt is unmasked only after its transport is made, and
	 * the device's interrupt is given back before a transport goes away,
	 * so a transport never made is a stray to drop.
	 */
	if (ct->initialized == 0U)
		return;

	/*
	 * receive_pending tells the receiver the ring has something even when
	 * the wake-up comes before it sleeps.
	 */
	enabled = spin_lock_irqsave(&ct->lock);

	ct->interrupts++;
	ct->receive_pending = 1U;
	waitq_wake_all(&ct->receive_queue);

	spin_unlock_irqrestore(&ct->lock, enabled);
}

/*
 * The receiver thread of a GT: reads the GuC-to-host ring whenever the
 * interrupt says it has something, and now and then while a sender waits,
 * until it is asked to leave.
 */
static void
xe_ct_receiver(
	void *argument)
{
	struct xe_gt *gt;
	struct xe_ct *ct;
	unsigned long enabled;
	uint64_t observed;
	uint64_t deadline;

	/* The thread was created for exactly this GT. */
	gt = argument;
	ct = &gt->guc.ct;

	/* Reads the ring each time it is woken, dropping the lock while it reads. */
	enabled = spin_lock_irqsave(&ct->lock);

	for (;;) {
		/* Leaves once asked. */
		if (ct->receiver_stop != 0U)
			break;

		/* Sleeps until the interrupt, or while a sender waits until the poll is due. */
		if (ct->receive_pending == 0U) {
			deadline = 0U;
			if (ct->waiters != NULL)
				deadline = sched_ticks() + kern_ms_to_ticks(XE_CT_RECEIVE_POLL_MS);

			observed = waitq_sequence(&ct->receive_queue);
			(void)waitq_sleep(&ct->receive_queue, &ct->lock, observed, deadline, 0U);

			/* A wake-up without anything to read and without a waiting sender sleeps again. */
			if (ct->receive_pending == 0U && ct->waiters == NULL)
				continue;
		}

		/* The interrupt that woke it is consumed by the read that follows. */
		ct->receive_pending = 0U;

		spin_unlock_irqrestore(&ct->lock, enabled);

		/* Reads everything the ring holds. */
		xe_ct_receive(gt);

		enabled = spin_lock_irqsave(&ct->lock);
	}

	/* Tells the teardown that the receiver has left its loop. */
	ct->receiver_running = 0U;
	waitq_wake_all(&ct->receive_queue);

	spin_unlock_irqrestore(&ct->lock, enabled);
}

/*
 * Reads every message the GuC-to-host ring holds and hands each on, while
 * the transport is on.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_ct.c
 * (receive_g2h(), dequeue_one_g2h(), g2h_read()).
 */
static void
xe_ct_receive(
	struct xe_gt *gt)
{
	struct xe_ct_message parsed;
	struct xe_ct *ct;
	uint32_t *ring;
	uint32_t status;
	uint32_t tail;
	uint32_t words;
	unsigned long enabled;
	unsigned on;
	int error;

	ct = &gt->guc.ct;
	ring = xe_ct_words(ct, XE_CT_RECEIVE_RING);

	/* Keeps the ring from starting over while it is read. */
	mutex_lock(&ct->receive_lock);

	/* Reads one message at a time until the ring is empty. */
	for (;;) {
		/* A transport that is off, or broken, is not read. */
		enabled = spin_lock_irqsave(&ct->lock);

		on = 0U;
		if (ct->enabled != 0U && ct->broken == 0U)
			on = 1U;

		spin_unlock_irqrestore(&ct->lock, enabled);

		if (on == 0U)
			break;

		/*
		 * A status other than the GuC's own stop means the GuC found the
		 * ring's descriptor overwritten.  The stop alone is harmless: the
		 * GuC wrote what it had before it stopped.
		 */
		status = xe_ct_descriptor_read(ct, XE_CT_RECEIVE_DESCRIPTOR, XE_CT_DESCRIPTOR_STATUS);
		if ((status & ~XE_CT_STATUS_DISABLED) != 0U) {
			xe_ct_break(gt, "the GuC-to-host ring's status", status);
			break;
		}

		/* Reads the GuC's tail, then the words it wrote before it. */
		tail = xe_ct_descriptor_read(ct, XE_CT_RECEIVE_DESCRIPTOR, XE_CT_DESCRIPTOR_TAIL);
		kern_io_read_barrier();
		error = drv_xe_ct_ring_read(ring, XE_CT_RECEIVE_RING_BYTES / 4U, &ct->receive_head, tail, ct->message, &words);
		if (error != 0) {
			xe_ct_break(gt, "the GuC-to-host ring's tail or message length", tail);
			break;
		}

		/* An empty ring ends the read. */
		if (words == 0U)
			break;

		/* Gives the GuC the room back; the message is copied out. */
		xe_ct_descriptor_write(ct, XE_CT_RECEIVE_DESCRIPTOR, XE_CT_DESCRIPTOR_HEAD, ct->receive_head);

		/* Takes the message apart: it must be a reply or an event from the GuC. */
		error = drv_xe_ct_parse(ct->message, words, &parsed);
		if (error != 0) {
			xe_ct_break(gt, "a GuC-to-host message's header", ct->message[1]);
			break;
		}

		/* Hands a reply to its sender, and acts on an event. */
		if (parsed.kind == XE_CT_REPLY) {
			xe_ct_reply(gt, &parsed);
		} else {
			xe_ct_event(gt, &parsed);
		}
	}

	mutex_unlock(&ct->receive_lock);
}

/*
 * Hands a reply to the sender waiting for its fence.  A busy reply keeps
 * the sender waiting, with a new wait; any other reply ends the wait.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_ct.c
 * (parse_g2h_response()).
 */
static void
xe_ct_reply(
	struct xe_gt *gt,
	const struct xe_ct_message *message)
{
	struct xe_ct_waiter *waiter;
	struct xe_ct *ct;
	unsigned long enabled;

	ct = &gt->guc.ct;

	/* A reply to a request no sender waits on reports that request's failure. */
	if ((message->fence & XE_CT_FENCE_UNTRACKED) != 0U) {
		ct->strays++;
		kern_logf("xe: %s GT: posted GuC request (fence 0x%x) answered with type %u: error 0x%x hint 0x%x\n",
		    gt->name,
		    message->fence,
		    message->type,
		    (unsigned)message->error,
		    (unsigned)message->hint);
		return;
	}

	/* Finds the waiting sender and gives it the reply. */
	enabled = spin_lock_irqsave(&ct->lock);

	/* Looks for the sender whose request carried the fence. */
	for (waiter = ct->waiters;
	     waiter != NULL;
	     waiter = waiter->next) {
		if (waiter->fence == message->fence)
			break;
	}

	/* A busy GuC answers later: the sender waits again and stays linked for the final reply. */
	if (waiter != NULL && message->type == XE_HXG_TYPE_BUSY) {
		waiter->busy = 1U;
		waitq_wake_all(&ct->reply_queue);
	} else if (waiter != NULL) {
		/* A final reply: the sender reads it once it is unlinked. */
		waiter->type = message->type;
		waiter->data = message->data;
		waiter->error = message->error;
		waiter->hint = message->hint;
		waiter->answered = 1U;
		xe_ct_unlink_locked(ct, waiter);
		waitq_wake_all(&ct->reply_queue);
	}

	spin_unlock_irqrestore(&ct->lock, enabled);

	/* A reply no sender waits for any more came after its sender gave up. */
	if (waiter == NULL) {
		ct->strays++;
		kern_logf("xe: %s GT: GuC reply to fence %u after its sender gave up\n", gt->name, message->fence);
		return;
	}

	ct->replies++;
}

/*
 * Acts on an event the GuC sent: a crash dump or an exception is
 * reported; the events about contexts, engines and TLB invalidations go
 * to the submission (context.c).
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_ct.c
 * (process_g2h_msg(), guc_crash_process_msg()).
 */
static void
xe_ct_event(
	struct xe_gt *gt,
	const struct xe_ct_message *message)
{
	struct xe_ct *ct;
	int handled;

	ct = &gt->guc.ct;
	ct->events++;

	/* Reports the event by its action. */
	switch (message->action) {
	case XE_GUC_EVENT_CRASH_DUMP:
		/* The GuC's log holds the dump. */
		kern_logf("xe: %s GT: the GuC wrote a crash dump to its log\n", gt->name);
		break;
	case XE_GUC_EVENT_EXCEPTION:
		/* The GuC stopped on a fault of its own. */
		kern_logf("xe: %s GT: the GuC took an exception\n", gt->name);
		break;
	default:
		/* The submission's events are acted on there. */
		handled = drv_xe_submission_event(gt, message->action, message->payload, message->payload_words);
		if (handled != 0)
			break;

		/* An event of a kind the driver does not act on yet. */
		ct->strays++;
		kern_logf("xe: %s GT: GuC event 0x%04x (%u words) not acted on\n",
		    gt->name,
		    message->action,
		    message->payload_words);
		break;
	}
}

/*
 * Gives the GuC both rings' descriptors, addresses and sizes, and turns
 * the transport on, through the message registers.
 */
static int
xe_ct_turn_on(
	struct xe_gt *gt)
{
	struct xe_ct *ct;
	uint64_t base;
	uint32_t request[2];
	uint32_t data;
	int error;

	ct = &gt->guc.ct;
	base = ct->object.ggtt_address;

	/* The host-to-GuC ring: its descriptor, its words and its size. */
	error = xe_ct_configure(gt, XE_KLV_SEND_DESCRIPTOR, 2U, base + XE_CT_SEND_DESCRIPTOR);
	if (error != 0)
		return error;

	error = xe_ct_configure(gt, XE_KLV_SEND_RING, 2U, base + XE_CT_SEND_RING);
	if (error != 0)
		return error;

	error = xe_ct_configure(gt, XE_KLV_SEND_RING_BYTES, 1U, XE_CT_SEND_RING_BYTES);
	if (error != 0)
		return error;

	/* The GuC-to-host ring likewise. */
	error = xe_ct_configure(gt, XE_KLV_RECEIVE_DESCRIPTOR, 2U, base + XE_CT_RECEIVE_DESCRIPTOR);
	if (error != 0)
		return error;

	error = xe_ct_configure(gt, XE_KLV_RECEIVE_RING, 2U, base + XE_CT_RECEIVE_RING);
	if (error != 0)
		return error;

	error = xe_ct_configure(gt, XE_KLV_RECEIVE_RING_BYTES, 1U, XE_CT_RECEIVE_RING_BYTES);
	if (error != 0)
		return error;

	/* Turns the transport on; the reply carries no data. */
	request[0] = (XE_HXG_TYPE_REQUEST << XE_HXG_TYPE_SHIFT) | XE_GUC_ACTION_TRANSPORT;
	request[1] = XE_GUC_TRANSPORT_ON;
	error = drv_xe_guc_message(gt, request, 2U, &data);
	if (error != 0)
		return error;

	if (data != 0U)
		return EPROTO;

	/* Succeeded: the GuC reads the host-to-GuC ring and writes the other. */
	return 0;
}

/*
 * Gives the GuC one configuration key and its value through the message
 * registers.  Returns 0, ENOENT for a key the GuC does not know, EPROTO
 * for a reply that took more than the key, or the message's failure.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc.c
 * (guc_self_cfg()).
 */
static int
xe_ct_configure(
	struct xe_gt *gt,
	unsigned key,
	unsigned words,
	uint64_t value)
{
	uint32_t request[4];
	uint32_t taken;
	int error;

	/* The request, the key with the value's length in words, and the value's low and high words. */
	request[0] = (XE_HXG_TYPE_REQUEST << XE_HXG_TYPE_SHIFT) | XE_GUC_ACTION_CONFIGURE;
	request[1] = ((uint32_t)key << XE_KLV_KEY_SHIFT) | (words & XE_KLV_WORDS_MASK);
	request[2] = (uint32_t)value;
	request[3] = (uint32_t)(value >> 32);
	error = drv_xe_guc_message(gt, request, 4U, &taken);
	if (error != 0)
		return error;

	/* The reply counts the keys the GuC took: exactly this one. */
	if (taken == 0U) {
		kern_logf("xe: %s GT: the GuC does not know configuration key 0x%04x\n", gt->name, key);
		return ENOENT;
	}

	if (taken != 1U)
		return EPROTO;

	/* Succeeded: the GuC took the key. */
	return 0;
}

/*
 * Writes one request into the host-to-GuC ring with a new fence and rings
 * the GuC's doorbell.  A waiter is linked under the fence before the
 * request is written, so its reply always finds it; without a waiter the
 * fence is marked as one no sender waits on.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_ct.c
 * (__guc_ct_send_locked(), next_ct_seqno(), h2g_write()) and
 * drivers/gpu/drm/xe/xe_guc.c (xe_guc_notify()).
 */
static int
xe_ct_send(
	struct xe_gt *gt,
	unsigned type,
	unsigned action,
	const uint32_t *payload,
	unsigned words,
	struct xe_ct_waiter *waiter)
{
	struct xe_ct *ct;
	uint32_t message[XE_CT_MESSAGE_WORDS];
	unsigned long enabled;
	unsigned fence;
	unsigned index;
	int error;

	ct = &gt->guc.ct;

	/* A message holds its header, the request's first word and at most the rest of the format's words. */
	if (words + 2U > XE_CT_MESSAGE_WORDS)
		return EINVAL;

	/* A transport that was never made takes nothing. */
	if (ct->initialized == 0U)
		return ENODEV;

	/* One writer at a time owns the ring's tail and the fence count. */
	mutex_lock(&ct->send_lock);

	/* Takes the next fence and links the waiter under it, while the transport is on. */
	enabled = spin_lock_irqsave(&ct->lock);

	/* A transport that is off or broken takes nothing. */
	error = 0;
	if (ct->enabled == 0U) {
		error = ENODEV;
	} else if (ct->broken != 0U) {
		error = EPIPE;
	}

	/* The fence counts on; one no sender waits on is marked as such. */
	fence = ct->next_fence & XE_CT_FENCE_COUNTER_MASK;
	if (error == 0) {
		ct->next_fence = (ct->next_fence + 1U) & XE_CT_FENCE_COUNTER_MASK;
		if (waiter != NULL) {
			waiter->fence = fence;
			waiter->next = ct->waiters;
			ct->waiters = waiter;
		} else {
			fence |= XE_CT_FENCE_UNTRACKED;
		}
	}

	spin_unlock_irqrestore(&ct->lock, enabled);

	if (error != 0) {
		mutex_unlock(&ct->send_lock);
		return error;
	}

	/* The message: the header, the request's first word with its type and action, and the payload. */
	message[0] = drv_xe_ct_header(fence, words + 1U);
	message[1] = ((uint32_t)type << XE_HXG_TYPE_SHIFT) | (action & XE_HXG_ACTION_MASK);
	for (index = 0U; index < words; index++)
		message[2U + index] = payload[index];

	/* Writes the message and tells the GuC. */
	error = xe_ct_write(gt, message, words + 2U);

	/* A request that was not written has no reply to wait for. */
	if (error != 0 && waiter != NULL) {
		enabled = spin_lock_irqsave(&ct->lock);

		xe_ct_unlink_locked(ct, waiter);

		spin_unlock_irqrestore(&ct->lock, enabled);
	}

	mutex_unlock(&ct->send_lock);

	/* Reports why the request was not sent. */
	if (error != 0)
		return error;

	/* Succeeded: the GuC has the request. */
	return 0;
}

/*
 * Writes one message into the host-to-GuC ring, waiting for room with
 * sleeps that double up to a bound, and rings the GuC's doorbell.  The
 * caller holds the send lock.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_ct.c
 * (guc_ct_send_locked(), h2g_write()) and drivers/gpu/drm/xe/xe_guc.c
 * (xe_guc_notify()).
 */
static int
xe_ct_write(
	struct xe_gt *gt,
	const uint32_t *message,
	unsigned words)
{
	struct xe_ct *ct;
	uint32_t *ring;
	uint32_t status;
	uint32_t head;
	uint32_t doorbell;
	unsigned sleep_ms;
	int error;

	ct = &gt->guc.ct;
	ring = xe_ct_words(ct, XE_CT_SEND_RING);

	/* Writes the message once the ring has room for it. */
	sleep_ms = XE_CT_FULL_FIRST_MS;
	for (;;) {
		/* A status the GuC set means it found the ring's descriptor overwritten. */
		status = xe_ct_descriptor_read(ct, XE_CT_SEND_DESCRIPTOR, XE_CT_DESCRIPTOR_STATUS);
		if (status != 0U) {
			xe_ct_break(gt, "the host-to-GuC ring's status", status);
			return EPIPE;
		}

		/* Writes at the tail, short of the GuC's head. */
		head = xe_ct_descriptor_read(ct, XE_CT_SEND_DESCRIPTOR, XE_CT_DESCRIPTOR_HEAD);
		error = drv_xe_ct_ring_write(ring, XE_CT_SEND_RING_BYTES / 4U, head, &ct->send_tail, message, words);

		/* The rest of the ring became empty messages: the GuC may pass them, and the write starts over at 0. */
		if (error == EAGAIN) {
			kern_io_write_barrier();
			xe_ct_descriptor_write(ct, XE_CT_SEND_DESCRIPTOR, XE_CT_DESCRIPTOR_TAIL, ct->send_tail);
			continue;
		}

		/* A full ring waits for the GuC to read, a little longer each time, up to the bound. */
		if (error == ENOSPC) {
			if (sleep_ms > XE_CT_FULL_LAST_MS) {
				xe_ct_break(gt, "the host-to-GuC ring stayed full; the GuC reads nothing", head);
				return ETIMEDOUT;
			}

			kern_usleep_range(sleep_ms * 1000U, sleep_ms * 1000U + 1000U);
			sleep_ms *= 2U;
			continue;
		}

		/* A head the GuC put outside the ring breaks the transport. */
		if (error != 0) {
			xe_ct_break(gt, "the host-to-GuC ring's head", head);
			return EPIPE;
		}

		break;
	}

	/* Publishes the tail once the message's words are in memory, then rings the doorbell. */
	kern_io_write_barrier();
	xe_ct_descriptor_write(ct, XE_CT_SEND_DESCRIPTOR, XE_CT_DESCRIPTOR_TAIL, ct->send_tail);
	kern_io_write_barrier();

	doorbell = XE_REG_GUC_DOORBELL_PRIMARY;
	if (gt->index == XE_GT_MEDIA)
		doorbell = XE_REG_GUC_DOORBELL_MEDIA;

	drv_xe_mmio_write32(&gt->mmio, doorbell, 0U);

	/* Succeeded: the message is in the ring and the GuC was told. */
	return 0;
}

/*
 * Waits for the reply to a sender's request.  A busy reply gives a new
 * wait, up to a bound.  A sender whose wait ends without a reply unlinks
 * itself, so a late reply finds no one.
 *
 * Returns 0 once a final reply came, ECANCELED when the transport was
 * halted, or ETIMEDOUT.
 */
static int
xe_ct_wait(
	struct xe_ct *ct,
	struct xe_ct_waiter *waiter)
{
	unsigned long enabled;
	uint64_t observed;
	uint64_t deadline;
	uint64_t now;
	unsigned busy_waits;
	int error;

	/* Wakes the receiver, so it looks at its ring while this sender waits. */
	enabled = spin_lock_irqsave(&ct->lock);

	waitq_wake_all(&ct->receive_queue);

	/* Sleeps until the reply, a halt, or the deadline. */
	busy_waits = 0U;
	deadline = sched_ticks() + kern_ms_to_ticks(XE_CT_REPLY_TIMEOUT_MS);
	error = ETIMEDOUT;
	for (;;) {
		/* A final reply ends the wait. */
		if (waiter->answered != 0U) {
			error = 0;
			break;
		}

		/* A halted transport canceled the request. */
		if (waiter->canceled != 0U) {
			error = ECANCELED;
			break;
		}

		/* A busy GuC earns a new wait, up to the bound. */
		if (waiter->busy != 0U) {
			waiter->busy = 0U;
			busy_waits++;
			if (busy_waits > XE_CT_BUSY_LIMIT)
				break;

			deadline = sched_ticks() + kern_ms_to_ticks(XE_CT_REPLY_TIMEOUT_MS);
		}

		/* The deadline passed without a reply. */
		now = sched_ticks();
		if (now >= deadline)
			break;

		/* Sleeps until the receiver or a halt wakes it, or the deadline. */
		observed = waitq_sequence(&ct->reply_queue);
		(void)waitq_sleep(&ct->reply_queue, &ct->lock, observed, deadline, 0U);
	}

	/* A sender that gives up leaves the waiters, so a late reply finds no one. */
	if (error == ETIMEDOUT)
		xe_ct_unlink_locked(ct, waiter);

	spin_unlock_irqrestore(&ct->lock, enabled);

	/* Reports why the wait ended without a reply. */
	if (error != 0)
		return error;

	/* Succeeded: the waiter holds the final reply. */
	return 0;
}

/*
 * Marks a GT's transport broken and fails every waiting sender, saying
 * what was found.  Only a new load, which turns the transport on again,
 * mends it.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_ct.c
 * (CT_DEAD(), the broken state of h2g_write() and g2h_read()).
 */
static void
xe_ct_break(
	struct xe_gt *gt,
	const char *reason,
	uint32_t detail)
{
	struct xe_ct *ct;
	unsigned long enabled;

	ct = &gt->guc.ct;

	/* Stops every further send and fails every waiting sender. */
	enabled = spin_lock_irqsave(&ct->lock);

	ct->broken = 1U;
	xe_ct_cancel_waiters_locked(ct);

	spin_unlock_irqrestore(&ct->lock, enabled);

	kern_logf("xe: %s GT: command transport broken: %s (0x%08x)\n", gt->name, reason, (unsigned)detail);

	/* Only a new load mends the transport: the GT is reset. */
	drv_xe_gt_reset_request(gt, "the command transport broke");
}

/* Fails and unlinks every waiting sender and wakes them; the caller holds the lock. */
static void
xe_ct_cancel_waiters_locked(
	struct xe_ct *ct)
{
	struct xe_ct_waiter *waiter;

	/* Each waiter learns its request was canceled once it is unlinked. */
	while (ct->waiters != NULL) {
		waiter = ct->waiters;
		ct->waiters = waiter->next;
		waiter->next = NULL;
		waiter->canceled = 1U;
	}

	waitq_wake_all(&ct->reply_queue);
}

/* Takes a waiter out of its transport's waiters if it is there; the caller holds the lock. */
static void
xe_ct_unlink_locked(
	struct xe_ct *ct,
	struct xe_ct_waiter *waiter)
{
	struct xe_ct_waiter **link;

	/* Finds the link that points at the waiter and skips it. */
	for (link = &ct->waiters;
	     *link != NULL;
	     link = &(*link)->next) {
		if (*link == waiter) {
			*link = waiter->next;
			waiter->next = NULL;
			break;
		}
	}
}

/* Points at a ring's words, by its byte offset in the transport's object. */
static uint32_t *
xe_ct_words(
	struct xe_ct *ct,
	uint32_t offset)
{
	/* The object is mapped whole and page aligned. */
	return (uint32_t *)((uint8_t *)ct->object.buffer.address + offset);
}

/*
 * Reads a field of a ring's descriptor, which the GuC writes too, so every
 * read goes to memory.
 */
static uint32_t
xe_ct_descriptor_read(
	struct xe_ct *ct,
	uint32_t descriptor,
	uint32_t field)
{
	const volatile uint32_t *word;

	/* The field's word, read once. */
	word = (const volatile uint32_t *)((uint8_t *)ct->object.buffer.address + descriptor + field);
	return *word;
}

/* Writes a field of a ring's descriptor straight to memory. */
static void
xe_ct_descriptor_write(
	struct xe_ct *ct,
	uint32_t descriptor,
	uint32_t field,
	uint32_t value)
{
	volatile uint32_t *word;

	/* The field's word, written once. */
	word = (volatile uint32_t *)((uint8_t *)ct->object.buffer.address + descriptor + field);
	*word = value;
}
