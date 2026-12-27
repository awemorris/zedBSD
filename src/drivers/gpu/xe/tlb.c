/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * TLB invalidations of a GT.
 *
 * Before the GT's submission is on, its GGTT translations are dropped
 * through the GuC's invalidation registers.  Once the GuC schedules work,
 * every invalidation goes through it: the request carries a seqno, the
 * GuC answers with the seqno once the translations are gone, and the
 * sender waits for the answer.  The GuC answers in order, so an answer
 * covers every earlier seqno too.
 *
 * Memory is given back only once every GT that may hold its translations
 * answered an invalidation or was reset.  Memory whose GT did neither waits
 * on the device's kept list for that GT's next reset.
 */

#include "xe.h"
#include "regs.h"
#include <kern/clock.h>
#include <kern/klog.h>

#include <uapi/errno.h>

/*
 * How long a sender waits for the GuC's answer: a quarter second for the
 * hardware, and more for the transport.
 *
 * Value referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_tlb_inval.c
 * (tlb_inval_timeout_delay(): HZ / 4 and twice the transport's delay).
 */
#define XE_TLB_ANSWER_MS		1000U

/* How much longer a sender waits after it woke the receiver, in case the answer's interrupt was lost. */
#define XE_TLB_RECHECK_MS		100U

static int xe_tlb_send(struct xe_gt *gt, unsigned ggtt, uint32_t address_space, uint64_t start, uint64_t length);

/*
 * Has a GT drop its GGTT translations.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_tlb_inval.c
 * (send_tlb_inval_ggtt()) and Linux 7.2
 * drivers/gpu/drm/xe/xe_guc_tlb_inval.c lines 87 to 95
 * (send_tlb_inval_ggtt(): the descriptor registers from graphics 20, the
 * control register before).
 */
void
drv_xe_tlb_invalidate_ggtt(
	struct xe_gt *gt)
{
	const struct xe_graphics_ip *ip;
	int error;

	/* Once the GuC schedules work, it does the invalidation and answers it. */
	if (gt->submission.enabled != 0U) {
		error = xe_tlb_send(gt, 1U, 0U, 0U, 0U);
		if (error == 0)
			return;

		kern_logf("xe: %s GT: GGTT invalidation through the GuC failed: %d; using the registers\n", gt->name, error);
	}

	/* The GT must be awake to take the request through the registers. */
	error = drv_xe_gt_wake(gt, XE_WAKE_GT);
	if (error != 0) {
		kern_logf("xe: %s GT: GGTT invalidation skipped: the GT did not wake: %d\n", gt->name, error);
		return;
	}

	/* Both GTs follow the primary GT's description; without one, the older register. */
	ip = gt->device->gts[XE_GT_PRIMARY].graphics;

	/* Asks the GuC's hardware to invalidate the GGTT translations. */
	if (ip != NULL && ip->ggtt_invalidation_descriptor != 0U) {
		drv_xe_mmio_write32(&gt->mmio, XE_REG_TLB_DESCRIPTOR1, XE_TLB_DESCRIPTOR1_INVALIDATE);
		drv_xe_mmio_write32(&gt->mmio, XE_REG_TLB_DESCRIPTOR0, XE_TLB_DESCRIPTOR0_VALID);
	} else {
		drv_xe_mmio_write32(&gt->mmio, XE_REG_TLB_CONTROL, XE_TLB_CONTROL_INVALIDATE);
	}

	drv_xe_gt_sleep(gt, XE_WAKE_GT);
}

/*
 * Has a GT drop the translations of a range of an address space.
 *
 * Procedure referenced: Linux 7.2 drivers/gpu/drm/xe/xe_guc_tlb_inval.c
 * lines 157 to 201 (send_tlb_inval_ppgtt(): lines 175 to 177 fall back to
 * the full invalidation) and drivers/gpu/drm/xe/xe_vm.c line 1789 (address
 * space IDs only where the device has them).
 */
int
drv_xe_tlb_invalidate_range(
	struct xe_gt *gt,
	uint32_t address_space,
	uint64_t start,
	uint64_t length)
{
	const struct xe_graphics_ip *ip;
	struct xe_submission *submission;
	unsigned long enabled;
	unsigned stopped;
	int error;

	submission = &gt->submission;

	/* A GT whose submission was never prepared ran no context. */
	if (submission->initialized == 0U)
		return 0;

	/* A GT reset since its GuC last ran holds no translation: there is nothing to ask. */
	enabled = spin_lock_irqsave(&submission->state_lock);

	stopped = submission->stopped;

	spin_unlock_irqrestore(&submission->state_lock, enabled);

	if (stopped != 0U)
		return 0;

	/* Both GTs follow the primary GT's description. */
	ip = gt->device->gts[XE_GT_PRIMARY].graphics;

	/* A device without range invalidations, or a range too long, drops every translation. */
	length = drv_xe_platform_tlb_length(ip, start, length);
	address_space = drv_xe_platform_tlb_address_space(ip, address_space);

	error = xe_tlb_send(gt, 0U, address_space, start, length);
	if (error != 0)
		return error;

	/* Succeeded: the translations are gone. */
	return 0;
}

/*
 * Records the GuC's answer to a TLB invalidation.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_tlb_inval.c
 * (xe_tlb_inval_done_handler(): an answer covers every earlier seqno).
 */
void
drv_xe_tlb_done(
	struct xe_gt *gt,
	uint32_t seqno)
{
	struct xe_submission *submission;
	unsigned long enabled;

	submission = &gt->submission;

	/* The answered seqno, and every sender waiting for it or an earlier one wakes. */
	enabled = spin_lock_irqsave(&submission->state_lock);

	submission->tlb_done = seqno;
	submission->tlb_silent = 0U;
	waitq_wake_all(&submission->state_queue);

	spin_unlock_irqrestore(&submission->state_lock, enabled);
}

/*
 * Reports how many times a GT was reset.
 */
uint32_t
drv_xe_submission_proofs(
	struct xe_gt *gt)
{
	struct xe_submission *submission;
	uint32_t proofs;
	unsigned long enabled;

	submission = &gt->submission;

	/* A GT whose submission was never prepared was never reset. */
	if (submission->initialized == 0U)
		return 0U;

	enabled = spin_lock_irqsave(&submission->state_lock);

	proofs = submission->proofs;

	spin_unlock_irqrestore(&submission->state_lock, enabled);

	/* The count so far. */
	return proofs;
}

/*
 * Adds a GT to those a record waits for.
 */
void
drv_xe_kept_note(
	struct xe_device *device,
	struct xe_kept *kept,
	unsigned gt_index,
	uint32_t proof)
{
	unsigned long enabled;
	unsigned bit;

	bit = 1U << gt_index;

	/* Of two counts the newer is kept, which the resets pass last. */
	enabled = spin_lock_irqsave(&device->kept_lock);

	if ((kept->gts & bit) == 0U || (int32_t)(proof - kept->proofs[gt_index]) > 0)
		kept->proofs[gt_index] = proof;
	kept->gts |= bit;

	spin_unlock_irqrestore(&device->kept_lock, enabled);
}

/*
 * Puts a noted record on its device's list.
 */
void
drv_xe_keep(
	struct xe_device *device,
	struct xe_kept *kept,
	void *holder,
	void (*give_back)(void *holder))
{
	unsigned long enabled;

	kept->holder = holder;
	kept->give_back = give_back;

	enabled = spin_lock_irqsave(&device->kept_lock);

	kept->next = device->kept;
	device->kept = kept;

	spin_unlock_irqrestore(&device->kept_lock, enabled);

	/* A reset that ran before the record was on the list found nothing: this finds it. */
	drv_xe_kept_release(device);
}

/*
 * Reports whether a record on the device's list waits for a GT.
 */
int
drv_xe_kept_waits(
	struct xe_device *device,
	unsigned gt_index)
{
	const struct xe_kept *kept;
	unsigned long enabled;
	int waits;

	enabled = spin_lock_irqsave(&device->kept_lock);

	waits = 0;
	for (kept = device->kept; kept != NULL; kept = kept->next) {
		if ((kept->gts & (1U << gt_index)) != 0U) {
			waits = 1;
			break;
		}
	}

	spin_unlock_irqrestore(&device->kept_lock, enabled);

	/* Nonzero when the GT's reset would give memory back. */
	return waits;
}

/*
 * Gives back the records whose GTs were all reset since their note.
 */
void
drv_xe_kept_release(
	struct xe_device *device)
{
	struct xe_kept **link;
	struct xe_kept *kept;
	struct xe_kept *returned;
	uint32_t proofs[XE_GT_COUNT];
	unsigned index;
	unsigned long enabled;

	/* The counts are read before the list: a record noted with a newer one then waits on. */
	for (index = 0U; index < XE_GT_COUNT; index++)
		proofs[index] = drv_xe_submission_proofs(&device->gts[index]);

	/* Takes off the list each record that waits for no GT any more. */
	returned = NULL;
	enabled = spin_lock_irqsave(&device->kept_lock);

	link = &device->kept;
	while (*link != NULL) {
		kept = *link;
		for (index = 0U; index < XE_GT_COUNT; index++) {
			/* A count that moved past the noted one is a reset since the note. */
			if ((kept->gts & (1U << index)) != 0U && (int32_t)(proofs[index] - kept->proofs[index]) > 0)
				kept->gts &= ~(1U << index);
		}

		if (kept->gts != 0U) {
			link = &kept->next;
			continue;
		}

		*link = kept->next;
		kept->next = returned;
		returned = kept;
	}

	spin_unlock_irqrestore(&device->kept_lock, enabled);

	/* Gives each back with no lock held; its record goes with it. */
	while (returned != NULL) {
		kept = returned;
		returned = kept->next;
		kept->give_back(kept->holder);
	}
}

/*
 * Sends one invalidation with the next seqno and waits for its answer.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_tlb_inval.c
 * (xe_tlb_inval_fence_prep(): the seqno counts from 1 below
 * TLB_INVALIDATION_SEQNO_MAX; xe_tlb_inval_seqno_past()).
 */
static int
xe_tlb_send(
	struct xe_gt *gt,
	unsigned ggtt,
	uint32_t address_space,
	uint64_t start,
	uint64_t length)
{
	struct xe_submission *submission;
	uint32_t message[XE_GUC_TLB_WORDS_MAX];
	uint32_t seqno;
	uint32_t distance;
	uint64_t observed;
	uint64_t deadline;
	unsigned words;
	unsigned rechecked;
	unsigned long enabled;
	int error;

	submission = &gt->submission;

	/* Takes the next seqno and sends the request with it, in seqno order. */
	mutex_lock(&submission->lock);

	enabled = spin_lock_irqsave(&submission->state_lock);

	/* A GuC that left an invalidation unanswered is not waited for again before its reset. */
	if (submission->tlb_silent != 0U) {
		spin_unlock_irqrestore(&submission->state_lock, enabled);
		mutex_unlock(&submission->lock);
		return ETIMEDOUT;
	}

	seqno = submission->tlb_next;
	submission->tlb_next = (submission->tlb_next + 1U) % XE_GUC_TLB_SEQNO_LIMIT;
	if (submission->tlb_next == 0U)
		submission->tlb_next = 1U;
	spin_unlock_irqrestore(&submission->state_lock, enabled);

	words = drv_xe_guc_tlb_message(message, seqno, ggtt, address_space, start, length);
	error = drv_xe_ct_post(gt, XE_GUC_ACTION_TLB, message + 1, words - 1U);

	mutex_unlock(&submission->lock);

	if (error != 0)
		return error;

	/* Waits until the answered seqno reaches this one, counting within half the seqno range. */
	deadline = clock_ticks() + kern_ms_to_ticks(XE_TLB_ANSWER_MS);
	enabled = spin_lock_irqsave(&submission->state_lock);

	error = ETIMEDOUT;
	rechecked = 0U;
	for (;;) {
		distance = (submission->tlb_done - seqno + XE_GUC_TLB_SEQNO_LIMIT) % XE_GUC_TLB_SEQNO_LIMIT;
		if (distance < XE_GUC_TLB_SEQNO_LIMIT / 2U) {
			error = 0;
			break;
		}

		/*
		 * The deadline passed.  An answer whose interrupt was lost still
		 * lies in the ring, so the receiver is woken once and given a
		 * little longer.
		 */
		if (clock_ticks() >= deadline) {
			if (rechecked != 0U)
				break;

			rechecked = 1U;
			spin_unlock_irqrestore(&submission->state_lock, enabled);
			drv_xe_ct_interrupt(gt);
			enabled = spin_lock_irqsave(&submission->state_lock);
			deadline = clock_ticks() + kern_ms_to_ticks(XE_TLB_RECHECK_MS);
			continue;
		}

		observed = waitq_sequence(&submission->state_queue);
		(void)waitq_sleep(&submission->state_queue, &submission->state_lock, observed, deadline, 0U);
	}

	if (error != 0)
		submission->tlb_silent = 1U;

	spin_unlock_irqrestore(&submission->state_lock, enabled);

	/* The GuC did not answer in time: its GT is reset, which also gives back what waits for it. */
	if (error != 0) {
		kern_logf("xe: %s GT: TLB invalidation %u was not answered\n", gt->name, (unsigned)seqno);
		drv_xe_gt_reset_request(gt, "a TLB invalidation the GuC did not answer");
		return error;
	}

	/* Succeeded: the GuC answered. */
	return 0;
}
