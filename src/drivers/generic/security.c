/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The security chips' class (drivers/generic/security.h,
 * docs/architecture/security.md).
 *
 * Each registered chip gets the lowest free number N and the character device
 * securityN.  Any number of files may be open on it; SECURITY_CLAIM gives it
 * to one of them, until SECURITY_RELEASE or that file's last close.  The
 * driver's operations run one at a time under the node's operations mutex;
 * the claim, the generation and the state are guarded by the node's
 * spinlock, so that the information never waits for a command.  A record
 * lives as long as the system: a chip is never taken away.
 *
 * SECURITY_TRANSMIT and the stops for the sleep and the shutdown are not
 * implemented yet.
 */

#include <drivers/generic/security.h>

#include "drivers/kapi/cdev.h"
#include "drivers/kapi/clock.h"
#include "drivers/kapi/cred.h"
#include "drivers/kapi/klog.h"
#include "drivers/kapi/kmem.h"
#include "drivers/kapi/lock.h"
#include "drivers/kapi/uaccess.h"
#include <drivers/kapi/kcrt.h>
#include <uapi/errno.h>

/* The device numbers of the class: one major, the minor is N. */
#define SECURITY_DEVICE_BASE	0x001c0000U

/* How long a claim gives a stuck chip to come back, in milliseconds. */
#define SECURITY_RECOVER_MS	2000U

/* One published chip. */
struct drv_security {
	/*
	 * Guards claim, claiming, generation, condition, suspended and down.
	 * Never held while an operation of the driver runs.
	 */
	struct spinlock lock;

	/*
	 * The open file that holds the chip, and the one whose claim is still
	 * being prepared; both NULL while the chip is free.  Only one of them
	 * is set, and a file that only claims holds nothing yet.
	 */
	struct file *claim;
	struct file *claiming;

	/* Grows whenever the chip lost its loaded keys and sessions; it begins at 1. */
	uint32_t generation;

	/* The chip's own condition: READY, STUCK or FAILED. */
	uint32_t condition;

	/* Set while the system sleeps or wakes, and once the power goes away. */
	unsigned suspended;
	unsigned down;

	/* Held around every operation of the driver and around the end of a claim. */
	struct mutex ops_lock;
	const struct drv_security_ops *ops;
	void *context;

	/* What the chip is; state, flags and generation are filled per request. */
	struct security_info info;

	/* The N of securityN. */
	unsigned number;
};

static int security_close(struct file *file);
static int security_ioctl(struct file *file, unsigned long request, uintptr_t argument);
static int security_get_info(struct drv_security *security, struct file *file, uintptr_t argument);
static int security_claim_request(struct drv_security *security, struct file *file, uintptr_t argument);
static int security_claim_take(struct drv_security *security, struct file *file);
static int security_claim_prepare(struct drv_security *security);
static void security_claim_settle(struct drv_security *security, struct file *file, int error);
static int security_release(struct drv_security *security, struct file *file);
static int security_claimed_by(struct drv_security *security, struct file *file);
static uint32_t security_visible_state(const struct drv_security *security);
static uint32_t security_state(struct drv_security *security);
static int security_state_refusal(uint32_t state);
static int security_operation_error(struct drv_security *security);
static int security_slot_claim(struct drv_security *security);
static void security_slot_release(struct drv_security *security);

/* The operations of every node; read, write and poll are left out. */
static const struct cdev_ops security_cdev_ops = {
	.close = security_close,
	.ioctl = security_ioctl
};

/* The chip holding each number, NULL for a free one; guarded by security_registry_lock. */
static struct drv_security *security_chips[DRV_SECURITY_MAX];

/* Serializes the claiming and the release of the numbers for the kernel's life. */
static struct spinlock security_registry_lock = {
	{ 0 }, LOCK_RANK_DEVICE, "security registry", 0, 0
};

/*
 * Publishes the node of a chip.
 *
 * The record is written to *security before the node appears, so the driver
 * holds it when a program's first request reaches an operation.
 */
int
drv_security_register(
	const struct drv_security_ops *ops,
	void *context,
	const struct security_info *info,
	struct drv_security **security)
{
	struct drv_security *record;
	char node_name[32];
	int error;

	/* A chip driver says what the chip is and does every operation. */
	if (ops == NULL ||
	    info == NULL ||
	    security == NULL)
		return EINVAL;
	if (ops->check == NULL ||
	    ops->transmit == NULL ||
	    ops->flush == NULL ||
	    ops->recover == NULL ||
	    ops->suspend == NULL ||
	    ops->resume == NULL ||
	    ops->shutdown == NULL)
		return EINVAL;

	/* A chip begins ready, stuck or failed. */
	if (info->state != SECURITY_STATE_READY &&
	    info->state != SECURITY_STATE_STUCK &&
	    info->state != SECURITY_STATE_FAILED)
		return EINVAL;

	/* The chip's record. */
	record = kern_calloc(1U, sizeof(*record));
	if (record == NULL)
		return ENOMEM;

	/* The operations' lock. */
	error = mutex_init(&record->ops_lock, LOCK_RANK_DEVICE, "security ops");
	if (error != 0) {
		kern_free(record);
		return error;
	}

	/* The driver, what the chip is and the condition it begins with. */
	spin_init(&record->lock, LOCK_RANK_DEVICE, "security");
	record->ops = ops;
	record->context = context;
	record->generation = 1U;
	record->condition = info->state;
	record->info = *info;
	kern_memset(record->info.reserved, 0, sizeof(record->info.reserved));

	/* No command or response is larger than the interface allows. */
	if (record->info.max_command > SECURITY_MESSAGE_MAX)
		record->info.max_command = SECURITY_MESSAGE_MAX;
	if (record->info.max_response > SECURITY_MESSAGE_MAX)
		record->info.max_response = SECURITY_MESSAGE_MAX;

	/* The lowest free number. */
	error = security_slot_claim(record);
	if (error != 0) {
		kern_free(record);
		return error;
	}

	/* Publishes securityN; devfs gives the node to root alone from its first inode. */
	*security = record;
	kern_snprintf(node_name, sizeof(node_name), "security%u", record->number);
	error = cdev_register(node_name,
	    (dev_t)(SECURITY_DEVICE_BASE + record->number),
	    &security_cdev_ops,
	    record);
	if (error != 0) {
		*security = NULL;
		security_slot_release(record);
		kern_free(record);
		return error;
	}

	/* Says which node the chip got. */
	kern_logf("security: /dev/%s\n", node_name);

	/* Succeeded: the node is published and the record is the driver's handle. */
	return 0;
}

/*
 * Tells a driver whether the system wants the chip to stop.
 */
int
drv_security_stopping(
	struct drv_security *security)
{
	uint32_t state;
	int refusal;

	/* The sleep and the shutdown stop the chip; its own condition does not. */
	state = security_state(security);
	refusal = 0;
	if (state == SECURITY_STATE_SUSPENDED)
		refusal = EAGAIN;
	if (state == SECURITY_STATE_DOWN)
		refusal = ENXIO;

	/* Succeeded: reports whether the operation is to give up. */
	return refusal;
}

/*
 * Takes a driver's report of the chip's own condition.  A failure lasts until
 * a restart; anything that is not a condition of the chip is ignored.
 */
void
drv_security_condition(
	struct drv_security *security,
	uint32_t condition)
{
	unsigned long irq;

	/* Only READY, STUCK and FAILED are the chip's own. */
	if (condition != SECURITY_STATE_READY &&
	    condition != SECURITY_STATE_STUCK &&
	    condition != SECURITY_STATE_FAILED)
		return;

	/* Records it, unless the chip already failed. */
	irq = spin_lock_irqsave(&security->lock);

	if (security->condition != SECURITY_STATE_FAILED)
		security->condition = condition;

	spin_unlock_irqrestore(&security->lock, irq);
}

/*
 * Stops every chip and saves its state before the system sleeps.
 */
void
drv_security_suspend_all(void)
{
	/* Not implemented yet. */
}

/*
 * Starts every chip again after the system woke.
 */
void
drv_security_resume_all(void)
{
	/* Not implemented yet. */
}

/*
 * Stops every chip and tells it that the power goes away.
 */
void
drv_security_shutdown_all(void)
{
	/* Not implemented yet. */
}

/* Closes an open: the claim it holds, if any, ends as by SECURITY_RELEASE. */
static int
security_close(
	struct file *file)
{
	struct drv_security *security;

	/* The chip the node was opened on. */
	security = cdev_file_node_data(file);
	if (security == NULL)
		return 0;

	/* Releases what this open holds; an open without the claim has nothing to give back. */
	(void)security_release(security, file);

	/* Succeeded: the open is closed. */
	return 0;
}

/* Answers the requests. */
static int
security_ioctl(
	struct file *file,
	unsigned long request,
	uintptr_t argument)
{
	struct drv_security *security;
	int error;

	/* The chip the node was opened on. */
	security = cdev_file_node_data(file);
	if (security == NULL)
		return ENODEV;

	/* Each request. */
	switch (request) {
	case SECURITY_GET_INFO:
		error = security_get_info(security, file, argument);
		break;
	case SECURITY_CLAIM:
		error = security_claim_request(security, file, argument);
		break;
	case SECURITY_RELEASE:
		error = security_release(security, file);
		break;
	case SECURITY_TRANSMIT:
		/* Not implemented yet. */
		error = ENOSYS;
		break;
	default:
		/* Anything else is not a chip's request. */
		return ENOTTY;
	}

	/* Reports why the request failed. */
	if (error != 0)
		return error;

	/* Succeeded: the request is answered. */
	return 0;
}

/* Gives out what the chip is, its state and whether this open holds it, without touching the chip. */
static int
security_get_info(
	struct drv_security *security,
	struct file *file,
	uintptr_t argument)
{
	struct security_info info;
	unsigned long irq;
	int error;

	/* Samples the fixed values with the state, the generation and the claim. */
	irq = spin_lock_irqsave(&security->lock);

	info = security->info;
	info.state = security_visible_state(security);
	info.generation = security->generation;
	info.flags = 0U;
	if (security->claim == file)
		info.flags = SECURITY_INFO_CLAIMED;

	spin_unlock_irqrestore(&security->lock, irq);

	/* Hands them to the caller. */
	error = copyout(&info, argument, sizeof(info));
	if (error != 0)
		return error;

	/* Succeeded: the caller has the information. */
	return 0;
}

/*
 * Gives the chip to this open: only root may ask; the chip is brought back if
 * it is stuck and whatever was left in it is unloaded before the open holds
 * it.
 */
static int
security_claim_request(
	struct drv_security *security,
	struct file *file,
	uintptr_t argument)
{
	struct security_claim request;
	unsigned long irq;
	int superuser;
	int error;

	/* Only root claims the chip, whatever the node's mode became. */
	superuser = kern_caller_is_superuser();
	if (!superuser)
		return EPERM;

	/* Reads the request; its reserved words are zero. */
	error = copyin(argument, &request, sizeof(request));
	if (error != 0)
		return error;
	if (request.reserved[0] != 0U ||
	    request.reserved[1] != 0U ||
	    request.reserved[2] != 0U)
		return EINVAL;

	/* Takes the chip for this open, before anything waits. */
	error = security_claim_take(security, file);
	if (error != 0)
		return error;

	/* Brings the chip to a clean state, then either gives it to the open or takes it back. */
	mutex_lock(&security->ops_lock);

	error = security_claim_prepare(security);
	security_claim_settle(security, file, error);

	mutex_unlock(&security->ops_lock);

	/* Reports why the chip was not given. */
	if (error != 0)
		return error;

	/* The generation this claim's commands carry. */
	irq = spin_lock_irqsave(&security->lock);

	request.generation = security->generation;

	spin_unlock_irqrestore(&security->lock, irq);

	/* Hands it to the caller; an open that cannot learn of the claim does not keep it. */
	error = copyout(&request, argument, sizeof(request));
	if (error != 0) {
		(void)security_release(security, file);
		return error;
	}

	/* Succeeded: the open holds the chip. */
	return 0;
}

/*
 * Reserves the chip for this open.  EALREADY when this open has it, EBUSY
 * when another one does, or the state's refusal.
 */
static int
security_claim_take(
	struct drv_security *security,
	struct file *file)
{
	unsigned long irq;
	uint32_t state;
	int error;

	/* One claim at a time, and only in a state that takes commands or can be brought back. */
	irq = spin_lock_irqsave(&security->lock);

	state = security_visible_state(security);
	if (security->claim == file || security->claiming == file) {
		error = EALREADY;
	} else if (security->claim != NULL || security->claiming != NULL) {
		error = EBUSY;
	} else {
		error = security_state_refusal(state);
		if (error == 0)
			security->claiming = file;
	}

	spin_unlock_irqrestore(&security->lock, irq);

	/* Reports why the chip was not reserved. */
	if (error != 0)
		return error;

	/* Succeeded: no other open can claim. */
	return 0;
}

/*
 * Frees a stuck chip and unloads what was left in it.  The operations' mutex
 * is held.
 */
static int
security_claim_prepare(
	struct drv_security *security)
{
	unsigned long irq;
	uint32_t state;
	uint64_t deadline;
	int error;

	/* The sleep, the shutdown or a failure may have come while the mutex was waited for. */
	state = security_state(security);
	error = security_state_refusal(state);
	if (error != 0)
		return error;

	/* A chip that did not answer is brought back first. */
	if (state == SECURITY_STATE_STUCK) {
		deadline = clock_ticks() + kern_ms_to_ticks(SECURITY_RECOVER_MS);
		error = security->ops->recover(security->context, deadline);
		if (error != 0) {
			error = security_operation_error(security);
			return error;
		}

		/* It forgot its keys and sessions: READY again with a new generation. */
		irq = spin_lock_irqsave(&security->lock);

		if (security->condition != SECURITY_STATE_FAILED)
			security->condition = SECURITY_STATE_READY;
		security->generation++;

		spin_unlock_irqrestore(&security->lock, irq);
	}

	/* No program finds another's keys or sessions. */
	deadline = clock_ticks() + kern_ms_to_ticks(DRV_SECURITY_FLUSH_MS);
	error = security->ops->flush(security->context, deadline);
	if (error != 0) {
		error = security_operation_error(security);
		return error;
	}

	/* Succeeded: the chip holds nothing of anyone. */
	return 0;
}

/* Ends the reservation of an open: the claim is its own when the chip was prepared (error 0). */
static void
security_claim_settle(
	struct drv_security *security,
	struct file *file,
	int error)
{
	unsigned long irq;

	/* The reservation goes, and becomes the claim on success. */
	irq = spin_lock_irqsave(&security->lock);

	security->claiming = NULL;
	if (error == 0)
		security->claim = file;

	spin_unlock_irqrestore(&security->lock, irq);
}

/*
 * Ends the claim of this open, unloading the chip first.  EPERM when the open
 * does not hold it.
 */
static int
security_release(
	struct drv_security *security,
	struct file *file)
{
	unsigned long irq;
	uint64_t deadline;
	int claimed;

	/* Only the holder, and without waiting for a command of another. */
	claimed = security_claimed_by(security, file);
	if (!claimed)
		return EPERM;

	/* Ends the claim under the operations' mutex. */
	mutex_lock(&security->ops_lock);

	/* Another thread of this open may have released while the mutex was waited for. */
	claimed = security_claimed_by(security, file);
	if (!claimed) {
		mutex_unlock(&security->ops_lock);

		return EPERM;
	}

	/* Unloads while the claim is still held; one given up is done again by the next claim. */
	deadline = clock_ticks() + kern_ms_to_ticks(DRV_SECURITY_FLUSH_MS);
	(void)security->ops->flush(security->context, deadline);

	/* The chip is free. */
	irq = spin_lock_irqsave(&security->lock);

	security->claim = NULL;

	spin_unlock_irqrestore(&security->lock, irq);

	mutex_unlock(&security->ops_lock);

	/* Succeeded: the open holds nothing. */
	return 0;
}

/* Tells whether this open holds the claim. */
static int
security_claimed_by(
	struct drv_security *security,
	struct file *file)
{
	unsigned long irq;
	int claimed;

	/* Samples the claim. */
	irq = spin_lock_irqsave(&security->lock);

	claimed = 0;
	if (security->claim == file)
		claimed = 1;

	spin_unlock_irqrestore(&security->lock, irq);

	/* Reports whether it is this open's. */
	return claimed;
}

/* The state a program sees: DOWN, else SUSPENDED, else the chip's condition.  The spinlock is held. */
static uint32_t
security_visible_state(
	const struct drv_security *security)
{
	/* The shutdown wins over the sleep, and the sleep over the chip's condition. */
	if (security->down)
		return SECURITY_STATE_DOWN;
	if (security->suspended)
		return SECURITY_STATE_SUSPENDED;

	/* Succeeded: the chip's own condition. */
	return security->condition;
}

/* Samples the state a program sees. */
static uint32_t
security_state(
	struct drv_security *security)
{
	unsigned long irq;
	uint32_t state;

	/* Reads it under the spinlock. */
	irq = spin_lock_irqsave(&security->lock);

	state = security_visible_state(security);

	spin_unlock_irqrestore(&security->lock, irq);

	/* Succeeded: the state. */
	return state;
}

/* The errno a state refuses a claim with; 0 for READY and STUCK. */
static int
security_state_refusal(
	uint32_t state)
{
	/* The sleep passes; a failure and the shutdown do not. */
	if (state == SECURITY_STATE_SUSPENDED)
		return EAGAIN;
	if (state == SECURITY_STATE_FAILED || state == SECURITY_STATE_DOWN)
		return ENXIO;

	/* Succeeded: the state lets a claim go on. */
	return 0;
}

/* The errno of a claim whose operation of the driver failed: the state's, else EIO. */
static int
security_operation_error(
	struct drv_security *security)
{
	uint32_t state;
	int error;

	/* A sleep, shutdown or failure that came meanwhile explains it. */
	state = security_state(security);
	error = security_state_refusal(state);
	if (error != 0)
		return error;

	/* The chip did not do what it was asked. */
	return EIO;
}

/* Gives a chip the lowest free number; returns 0 or ENOSPC. */
static int
security_slot_claim(
	struct drv_security *security)
{
	unsigned long irq;
	unsigned number;
	int error;

	/* The first free number. */
	error = ENOSPC;
	irq = spin_lock_irqsave(&security_registry_lock);

	for (number = 0U; number < DRV_SECURITY_MAX; number++) {
		if (security_chips[number] == NULL) {
			security_chips[number] = security;
			security->number = number;
			error = 0;
			break;
		}
	}

	spin_unlock_irqrestore(&security_registry_lock, irq);

	/* Reports why no number was given. */
	if (error != 0)
		return error;

	/* Succeeded: the number is the chip's. */
	return 0;
}

/* Gives back the number of a chip whose node could not be published. */
static void
security_slot_release(
	struct drv_security *security)
{
	unsigned long irq;

	/* The number is free again. */
	irq = spin_lock_irqsave(&security_registry_lock);

	security_chips[security->number] = NULL;

	spin_unlock_irqrestore(&security_registry_lock, irq);
}
