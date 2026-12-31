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
 * The bytes of a command and its response pass through buffers of the node
 * that are wiped before they are freed.  The stops for the sleep and the
 * shutdown say what a program sees first, so that no new command begins and
 * the one under way gives up, and only then wait for the mutex.
 */

#include <drivers/generic/security.h>

#include "drivers/kapi/cdev.h"
#include "drivers/kapi/clock.h"
#include "drivers/kapi/cred.h"
#include "drivers/kapi/klog.h"
#include "drivers/kapi/kmem.h"
#include "drivers/kapi/lock.h"
#include "drivers/kapi/thread.h"
#include "drivers/kapi/uaccess.h"
#include <drivers/kapi/kcrt.h>
#include <uapi/errno.h>

/* The device numbers of the class: one major, the minor is N. */
#define SECURITY_DEVICE_BASE	0x001d0000U

/* The size of a command's or a response's header: no command or room for a response is smaller. */
#define SECURITY_HEADER_SIZE	10U

/* How long a claim gives a stuck chip to come back, in milliseconds. */
#define SECURITY_RECOVER_MS	2000U

/* One published chip. */
struct drv_security {
	/*
	 * Guards claim, claiming, claim_generation, generation, condition,
	 * suspended and down.  Never held while an operation of the driver runs.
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

	/* The generation the claim was given; a command of another one is stale. */
	uint32_t claim_generation;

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
static int security_transmit_request(struct drv_security *security, struct file *file, uintptr_t argument);
static int security_transmit_read(struct drv_security *security, uintptr_t argument, struct security_transmit *request, size_t *capacity);
static int security_transmit_run(struct drv_security *security, struct file *file, const struct security_transmit *request, const uint8_t *command, uint8_t *response, size_t capacity, size_t *response_size);
static int security_transmit_admit(struct drv_security *security, struct file *file, uint32_t generation);
static int security_transmit_reply(uintptr_t argument, struct security_transmit *request, const uint8_t *response, size_t response_size);
static struct drv_security *security_chip_at(unsigned number);
static void security_suspend_chip(struct drv_security *security);
static void security_resume_chip(struct drv_security *security);
static void security_shutdown_chip(struct drv_security *security);
static int security_stop_wait(struct drv_security *security, uint64_t deadline);
static void security_leave_stuck(struct drv_security *security);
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
	struct drv_security *security;
	unsigned number;

	/* One chip after the other, in the order of their numbers. */
	for (number = 0U; number < DRV_SECURITY_MAX; number++) {
		security = security_chip_at(number);
		if (security != NULL)
			security_suspend_chip(security);
	}
}

/*
 * Starts every chip again after the system woke.
 */
void
drv_security_resume_all(void)
{
	struct drv_security *security;
	unsigned number;

	/* One chip after the other; one that did not sleep is left alone. */
	for (number = 0U; number < DRV_SECURITY_MAX; number++) {
		security = security_chip_at(number);
		if (security != NULL)
			security_resume_chip(security);
	}
}

/*
 * Stops every chip and tells it that the power goes away.
 */
void
drv_security_shutdown_all(void)
{
	struct drv_security *security;
	unsigned number;

	/* One chip after the other, in the order of their numbers. */
	for (number = 0U; number < DRV_SECURITY_MAX; number++) {
		security = security_chip_at(number);
		if (security != NULL)
			security_shutdown_chip(security);
	}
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
		error = security_transmit_request(security, file, argument);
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

	request.generation = security->claim_generation;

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
	if (error == 0) {
		security->claim = file;
		security->claim_generation = security->generation;
	}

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

/*
 * Sends one command of the holder and gives its response back.  The chip is
 * not touched until everything the caller gave is checked.
 */
static int
security_transmit_request(
	struct drv_security *security,
	struct file *file,
	uintptr_t argument)
{
	struct security_transmit request;
	uint8_t *command;
	uint8_t *response;
	size_t capacity;
	size_t response_size;
	int claimed;
	int error;

	/* Only the holder sends, and without waiting for a command of another. */
	claimed = security_claimed_by(security, file);
	if (!claimed)
		return EPERM;

	/* Reads the request and sizes the response's buffer. */
	capacity = 0U;
	error = security_transmit_read(security, argument, &request, &capacity);
	if (error != 0)
		return error;

	/* The command and the response have buffers of their own. */
	command = kern_malloc(request.command_size);
	if (command == NULL)
		return ENOMEM;

	response = kern_calloc(1U, capacity);
	if (response == NULL) {
		kern_free(command);
		return ENOMEM;
	}

	/* Takes the command, has the chip carry it out and gives the answer out. */
	response_size = 0U;
	error = copyin((uintptr_t)request.command, command, request.command_size);
	if (error == 0)
		error = security_transmit_run(security, file, &request, command, response, capacity, &response_size);
	if (error == 0)
		error = security_transmit_reply(argument, &request, response, response_size);

	/* Neither of them stays in freed memory. */
	(void)kern_memset_explicit(command, 0, request.command_size);
	(void)kern_memset_explicit(response, 0, capacity);
	kern_free(command);
	kern_free(response);

	/* Reports why there is no response. */
	if (error != 0)
		return error;

	/* Succeeded: the caller has the response. */
	return 0;
}

/*
 * Copies in a transmit request and checks its sizes and reserved words.
 * *capacity gets the room the chip may fill: the caller's, but never more
 * than the chip answers.
 */
static int
security_transmit_read(
	struct drv_security *security,
	uintptr_t argument,
	struct security_transmit *request,
	size_t *capacity)
{
	size_t room;
	int error;

	/* The request. */
	error = copyin(argument, request, sizeof(*request));
	if (error != 0)
		return error;

	/* Its reserved words are zero. */
	if (request->reserved[0] != 0U ||
	    request->reserved[1] != 0U ||
	    request->reserved[2] != 0U)
		return EINVAL;

	/* A command holds a header and is no longer than the chip takes. */
	if (request->command_size < SECURITY_HEADER_SIZE)
		return EINVAL;
	if (request->command_size > security->info.max_command)
		return EINVAL;

	/* The room for the response holds a header. */
	room = request->response_capacity;
	if (room > security->info.max_response)
		room = security->info.max_response;
	if (room < SECURITY_HEADER_SIZE)
		return EINVAL;

	/* A pointer that does not fit this kernel's addresses is no user memory. */
	if ((uint64_t)(uintptr_t)request->command != request->command)
		return EFAULT;
	if ((uint64_t)(uintptr_t)request->response != request->response)
		return EFAULT;

	/* Succeeded: the request can be carried out. */
	*capacity = room;
	return 0;
}

/*
 * Has the chip carry out one command under the operations' mutex, after
 * looking again at the claim, the state and the generation: all may have
 * changed while the mutex was waited for.
 */
static int
security_transmit_run(
	struct drv_security *security,
	struct file *file,
	const struct security_transmit *request,
	const uint8_t *command,
	uint8_t *response,
	size_t capacity,
	size_t *response_size)
{
	uint32_t wait_ms;
	uint64_t deadline;
	int error;

	/* The driver sees one call at a time. */
	mutex_lock(&security->ops_lock);

	/* The chip gets the command only when it may, and the driver allows it. */
	error = security_transmit_admit(security, file, request->generation);
	if (error == 0)
		error = security->ops->check(security->context, command, request->command_size);

	/* The caller's wait, the default one or the longest there is. */
	if (error == 0) {
		wait_ms = request->timeout_ms;
		if (wait_ms == 0U)
			wait_ms = SECURITY_TRANSMIT_DEFAULT_MS;
		if (wait_ms > SECURITY_TRANSMIT_MAX_MS)
			wait_ms = SECURITY_TRANSMIT_MAX_MS;

		deadline = clock_ticks() + kern_ms_to_ticks(wait_ms);
		error = security->ops->transmit(security->context,
		    command,
		    request->command_size,
		    response,
		    capacity,
		    response_size,
		    deadline);
	}

	mutex_unlock(&security->ops_lock);

	/* Reports why the command has no response. */
	if (error != 0)
		return error;

	/* A response larger than its room would be a fault of the driver. */
	if (*response_size > capacity)
		return EIO;

	/* Succeeded: the response is in the buffer. */
	return 0;
}

/* Tells whether this open's command of the given generation may go to the chip. */
static int
security_transmit_admit(
	struct drv_security *security,
	struct file *file,
	uint32_t generation)
{
	unsigned long irq;
	uint32_t state;
	int error;

	/* The claim, the state and the generation are looked at together. */
	irq = spin_lock_irqsave(&security->lock);

	state = security_visible_state(security);
	if (security->claim != file) {
		error = EPERM;
	} else if (state == SECURITY_STATE_STUCK) {
		error = EIO;
	} else {
		error = security_state_refusal(state);
		if (error == 0 &&
		    (generation != security->claim_generation ||
		     security->generation != security->claim_generation))
			error = ESTALE;
	}

	spin_unlock_irqrestore(&security->lock, irq);

	/* Reports why nothing is sent. */
	if (error != 0)
		return error;

	/* Succeeded: the command may be sent. */
	return 0;
}

/* Gives the response and its size to the caller. */
static int
security_transmit_reply(
	uintptr_t argument,
	struct security_transmit *request,
	const uint8_t *response,
	size_t response_size)
{
	int error;

	/* The response's bytes. */
	error = copyout(response, (uintptr_t)request->response, response_size);
	if (error != 0)
		return error;

	/* How many there are. */
	request->response_size = (uint32_t)response_size;
	error = copyout(request, argument, sizeof(*request));
	if (error != 0)
		return error;

	/* Succeeded: the caller has all of it. */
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

/* The chip holding a number, NULL for a free one. */
static struct drv_security *
security_chip_at(
	unsigned number)
{
	struct drv_security *security;
	unsigned long irq;

	/* Reads it under the registry's lock. */
	irq = spin_lock_irqsave(&security_registry_lock);

	security = security_chips[number];

	spin_unlock_irqrestore(&security_registry_lock, irq);

	/* Succeeded: the chip, which lives as long as the system. */
	return security;
}

/*
 * Stops one chip for the sleep: SUSPENDED first, then the command under way
 * has DRV_SECURITY_STOP_MS to give up, then the chip saves its state.
 */
static void
security_suspend_chip(
	struct drv_security *security)
{
	unsigned long irq;
	uint64_t begun;
	int taken;
	int error;

	/* No new command begins, and the one under way sees the sleep. */
	begun = clock_ticks();
	irq = spin_lock_irqsave(&security->lock);

	security->suspended = 1U;

	spin_unlock_irqrestore(&security->lock, irq);

	/* A chip that does not stop is left alone and the sleep goes on. */
	taken = security_stop_wait(security, begun + kern_ms_to_ticks(DRV_SECURITY_STOP_MS));
	if (!taken) {
		security_leave_stuck(security);
		return;
	}

	/* The rest of the whole time is the driver's. */
	error = security->ops->suspend(security->context, begun + kern_ms_to_ticks(DRV_SECURITY_SUSPEND_MS));

	mutex_unlock(&security->ops_lock);

	/* A chip that fails never holds up the sleep. */
	if (error != 0)
		kern_logf("security: security%u: not stopped for the sleep (error %d)\n", security->number, error);
}

/*
 * Starts one chip after the sleep and ends SUSPENDED.  A chip that cannot be
 * started is STUCK, and its state counts as lost.
 */
static void
security_resume_chip(
	struct drv_security *security)
{
	unsigned long irq;
	uint64_t deadline;
	unsigned suspended;
	int lost;
	int taken;
	int error;

	/* A node that did not sleep is left as it is. */
	irq = spin_lock_irqsave(&security->lock);

	suspended = security->suspended;

	spin_unlock_irqrestore(&security->lock, irq);

	if (!suspended)
		return;

	/* The driver starts the chip, once no command holds it any more. */
	deadline = clock_ticks() + kern_ms_to_ticks(DRV_SECURITY_RESUME_MS);
	lost = 0;
	error = ETIMEDOUT;
	taken = security_stop_wait(security, deadline);
	if (taken)
		error = security->ops->resume(security->context, &lost, deadline);

	/*
	 * The condition and the generation change before SUSPENDED ends.  A
	 * chip that was STUCK and answered is READY; a failure stays.
	 */
	irq = spin_lock_irqsave(&security->lock);

	if (error != 0) {
		if (security->condition != SECURITY_STATE_FAILED)
			security->condition = SECURITY_STATE_STUCK;
		security->generation++;
	} else {
		if (security->condition == SECURITY_STATE_STUCK)
			security->condition = SECURITY_STATE_READY;
		if (lost)
			security->generation++;
	}
	security->suspended = 0U;

	spin_unlock_irqrestore(&security->lock, irq);

	/* The mutex goes back only when this thread took it. */
	if (taken)
		mutex_unlock(&security->ops_lock);

	/* A chip that fails never holds up the wake. */
	if (error != 0)
		kern_logf("security: security%u: not started after the sleep (error %d)\n", security->number, error);
}

/*
 * Stops one chip for the shutdown: DOWN first, then the command under way has
 * DRV_SECURITY_STOP_MS to give up, then the chip is told.
 */
static void
security_shutdown_chip(
	struct drv_security *security)
{
	unsigned long irq;
	uint64_t begun;
	int taken;

	/* No new command begins, and the one under way sees the shutdown. */
	begun = clock_ticks();
	irq = spin_lock_irqsave(&security->lock);

	security->down = 1U;

	spin_unlock_irqrestore(&security->lock, irq);

	/* A chip that does not stop is told nothing and the shutdown goes on. */
	taken = security_stop_wait(security, begun + kern_ms_to_ticks(DRV_SECURITY_STOP_MS));
	if (!taken) {
		security_leave_stuck(security);
		return;
	}

	/* What is left of the whole time is the driver's. */
	security->ops->shutdown(security->context, begun + kern_ms_to_ticks(DRV_SECURITY_SHUTDOWN_MS));

	mutex_unlock(&security->ops_lock);
}

/*
 * Takes the operations' mutex for a stop, looking once a tick until the
 * deadline.  Tells whether it was taken.
 */
static int
security_stop_wait(
	struct drv_security *security,
	uint64_t deadline)
{
	uint64_t now;
	int taken;

	/* The command that holds it sees the stop and lets go. */
	for (;;) {
		taken = mutex_trylock(&security->ops_lock);
		if (taken)
			break;

		now = clock_ticks();
		if (now >= deadline)
			break;

		kern_thread_sleep_until(now + 1U);
	}

	/* Reports whether the mutex is this thread's. */
	return taken;
}

/* Records that a chip did not give up its command in time. */
static void
security_leave_stuck(
	struct drv_security *security)
{
	/* The next claim after a wake tries to free it. */
	drv_security_condition(security, SECURITY_STATE_STUCK);

	kern_logf("security: security%u: a command did not stop; the chip is left as it is\n", security->number);
}
