/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the security chips' class, src/drivers/generic/security.c:
 * the node's publishing, its information, the claim, the state a program
 * sees, the sending of a command, and the stops for the sleep, the wake and
 * the shutdown.  The chip is a fake whose operations record when they run;
 * the kernel's calls the class makes are fakes too, with a clock that moves
 * only when the class sleeps.  The source is included, so that the test can
 * set states and look at the class's records.
 *
 * The devfs part cuts the node's name test and mode choice out of
 * src/kern/dev/devfs.c (see the .sh).
 *
 * Run by tests/security-node-host-test.sh.
 */

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * The kernel's thread header does not build beside the host's headers; the
 * one call the class makes of it is declared here in its place.
 */
#define KERN_DRIVERS_KAPI_THREAD_H
void kern_thread_sleep_until(uint64_t deadline);

#include SECURITY_SOURCE

/* Where the fake kernel's clock begins; a tick is a millisecond. */
#define FAKE_NOW		1000000U

/* The sizes of the commands and responses the tests send. */
#define TEST_COMMAND_SIZE	32U
#define TEST_RESPONSE_ROOM	64U

/* The fake chip's doings and the results it is told to give. */
struct fake_chip {
	unsigned flushes;
	unsigned recovers;
	int flush_error;
	int recover_error;
	uint32_t flush_condition;
	uint32_t recover_condition;
	int flush_suspends;
	uint64_t flush_deadline;
	uint64_t recover_deadline;
	struct drv_security *node;

	/* What check and transmit do and have seen. */
	unsigned checks;
	int check_error;
	unsigned transmits;
	int transmit_error;
	size_t transmit_response_size;
	size_t transmit_size;
	size_t transmit_capacity;
	uint64_t transmit_deadline;
	uint8_t transmit_command[SECURITY_MESSAGE_MAX];

	/* What suspend, resume and shutdown do and have seen. */
	unsigned suspends;
	unsigned resumes;
	unsigned shutdowns;
	int suspend_error;
	int resume_error;
	int resume_lost;
	uint64_t suspend_deadline;
	uint64_t resume_deadline;
	uint64_t shutdown_deadline;
	uint32_t state_at_stop;
	unsigned order;
};

/* The one open file a test passes to the operations. */
struct file {
	void *node_data;
};

/* What the fake kernel has seen. */
static unsigned test_failures;
static unsigned test_checks;
static unsigned fake_spin_depth;
static unsigned fake_mutex_depth;
static int fake_superuser = 1;
static int fake_copyout_fails;
static int fake_cdev_error;
static struct drv_security **fake_register_slot;
static int fake_published_with_slot;
static char fake_names[8][32];
static dev_t fake_numbers[8];
static const struct cdev_ops *fake_cdev_ops;
static unsigned fake_published;
static uint64_t fake_now = FAKE_NOW;
static unsigned fake_logs;
static unsigned fake_order;

/* Another thread of the same open that releases while the mutex is waited for. */
static struct drv_security *fake_release_on_lock;

/* A command under way holds the mutex until this time, and then only if it sees the stop; 0 for none. */
static uint64_t fake_held_until;
static struct drv_security *fake_held_node;
static int fake_held_saw;

/* The buffers of the last command, to see that they are wiped before they are freed. */
static const uint8_t *fake_watch[2];
static size_t fake_watch_size[2];
static unsigned fake_wiped;
static unsigned fake_unwiped;

#define CHECK(condition) check((condition), #condition, __LINE__)

/* Counts a check and says which failed. */
static void
check(
	int passed,
	const char *text,
	int line)
{
	test_checks++;
	if (!passed) {
		test_failures++;
		printf("FAIL line %d: %s\n", line, text);
	}
}

/* The fake kernel. */
void *
kern_calloc(
	size_t count,
	size_t size)
{
	return calloc(count, size);
}

void *
kern_malloc(
	size_t size)
{
	void *pointer;

	/* Fills with a pattern, so that a part nobody wrote is not zero by chance. */
	pointer = malloc(size);
	if (pointer != NULL)
		memset(pointer, 0x5a, size);
	return pointer;
}

void
kern_free(
	void *pointer)
{
	unsigned index;
	size_t at;
	int zero;

	/* A watched buffer is all zero when it goes. */
	for (index = 0; index < 2; index++) {
		if (pointer == NULL || pointer != fake_watch[index])
			continue;
		zero = 1;
		for (at = 0; at < fake_watch_size[index]; at++) {
			if (fake_watch[index][at] != 0)
				zero = 0;
		}

		if (zero)
			fake_wiped++;
		else
			fake_unwiped++;
		fake_watch[index] = NULL;
	}

	free(pointer);
}

void
kern_logf(
	const char *format,
	...)
{
	(void)format;
	fake_logs++;
}

void
spin_init(
	struct spinlock *lock,
	enum lock_rank rank,
	const char *name)
{
	(void)lock;
	(void)rank;
	(void)name;
}

unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	(void)lock;
	fake_spin_depth++;
	return 0;
}

void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long enabled)
{
	(void)lock;
	(void)enabled;
	CHECK(fake_spin_depth != 0);
	fake_spin_depth--;
}

int
mutex_init(
	struct mutex *mutex,
	enum lock_rank rank,
	const char *name)
{
	(void)mutex;
	(void)rank;
	(void)name;
	return 0;
}

void
mutex_lock(
	struct mutex *mutex)
{
	(void)mutex;
	CHECK(fake_spin_depth == 0);
	CHECK(fake_mutex_depth == 0);
	if (fake_release_on_lock != NULL) {
		fake_release_on_lock->claim = NULL;
		fake_release_on_lock = NULL;
	}
	fake_mutex_depth++;
}

int
mutex_trylock(
	struct mutex *mutex)
{
	(void)mutex;
	CHECK(fake_spin_depth == 0);
	if (fake_mutex_depth != 0)
		return 0;
	fake_mutex_depth++;
	return 1;
}

/* Time passes; the command under way ends once it has seen the stop and its own time is up. */
void
kern_thread_sleep_until(
	uint64_t deadline)
{
	int stopping;

	CHECK(fake_spin_depth == 0);
	CHECK(deadline > fake_now);
	fake_now = deadline;
	if (fake_held_node == NULL)
		return;
	stopping = drv_security_stopping(fake_held_node);
	if (stopping != 0)
		fake_held_saw = stopping;
	if (stopping != 0 && fake_now >= fake_held_until) {
		fake_mutex_depth = 0;
		fake_held_node = NULL;
	}
}

void
mutex_unlock(
	struct mutex *mutex)
{
	(void)mutex;
	CHECK(fake_mutex_depth == 1);
	fake_mutex_depth--;
}

uint64_t
clock_ticks(void)
{
	return fake_now;
}

uint64_t
kern_ms_to_ticks(
	uint64_t milliseconds)
{
	return milliseconds;
}

int
kern_caller_is_superuser(void)
{
	return fake_superuser;
}

int
copyin(
	uintptr_t source,
	void *destination,
	size_t size)
{
	CHECK(fake_spin_depth == 0);
	if (source == 0)
		return EFAULT;
	memcpy(destination, (const void *)source, size);
	return 0;
}

int
copyout(
	const void *source,
	uintptr_t destination,
	size_t size)
{
	CHECK(fake_spin_depth == 0);
	if (destination == 0 || fake_copyout_fails)
		return EFAULT;
	memcpy((void *)destination, source, size);
	return 0;
}

int
cdev_register(
	const char *name,
	dev_t rdev,
	const struct cdev_ops *ops,
	void *data)
{
	/* The driver must hold the node before a program can reach it. */
	if (fake_register_slot != NULL && *fake_register_slot == data)
		fake_published_with_slot = 1;
	if (fake_cdev_error != 0)
		return fake_cdev_error;
	snprintf(fake_names[fake_published % 8], sizeof(fake_names[0]), "%s", name);
	fake_numbers[fake_published % 8] = rdev;
	fake_cdev_ops = ops;
	fake_published++;
	return 0;
}

void *
cdev_file_node_data(
	const struct file *file)
{
	return file->node_data;
}

/* The fake chip. */
static int
fake_check(
	void *context,
	const uint8_t *command,
	size_t size)
{
	struct fake_chip *chip = context;

	(void)command;
	(void)size;
	CHECK(fake_mutex_depth == 1);
	CHECK(fake_spin_depth == 0);
	chip->checks++;
	return chip->check_error;
}

/* Answers with bytes counting down from 0xf0, as many as it was told to report. */
static int
fake_transmit(
	void *context,
	const uint8_t *command,
	size_t size,
	uint8_t *response,
	size_t capacity,
	size_t *response_size,
	uint64_t deadline)
{
	struct fake_chip *chip = context;
	size_t at;

	CHECK(fake_mutex_depth == 1);
	CHECK(fake_spin_depth == 0);
	chip->transmits++;
	chip->transmit_size = size;
	chip->transmit_capacity = capacity;
	chip->transmit_deadline = deadline;
	memcpy(chip->transmit_command, command, size);
	fake_watch[0] = command;
	fake_watch_size[0] = size;
	fake_watch[1] = response;
	fake_watch_size[1] = capacity;
	for (at = 0; at < capacity; at++)
		response[at] = (uint8_t)(0xf0 - at);
	*response_size = chip->transmit_response_size;
	return chip->transmit_error;
}

static int
fake_flush(
	void *context,
	uint64_t deadline)
{
	struct fake_chip *chip = context;

	/* The class holds the operations' mutex and no spinlock. */
	CHECK(fake_mutex_depth == 1);
	CHECK(fake_spin_depth == 0);
	chip->flushes++;
	chip->flush_deadline = deadline;
	if (chip->flush_suspends)
		chip->node->suspended = 1;
	if (chip->flush_condition != 0)
		drv_security_condition(chip->node, chip->flush_condition);
	return chip->flush_error;
}

static int
fake_recover(
	void *context,
	uint64_t deadline)
{
	struct fake_chip *chip = context;

	CHECK(fake_mutex_depth == 1);
	CHECK(fake_spin_depth == 0);
	chip->recovers++;
	chip->recover_deadline = deadline;
	if (chip->recover_condition != 0)
		drv_security_condition(chip->node, chip->recover_condition);
	return chip->recover_error;
}

static int
fake_suspend(
	void *context,
	uint64_t deadline)
{
	struct fake_chip *chip = context;

	CHECK(fake_mutex_depth == 1);
	CHECK(fake_spin_depth == 0);
	chip->suspends++;
	chip->suspend_deadline = deadline;
	chip->state_at_stop = security_state(chip->node);
	chip->order = ++fake_order;
	return chip->suspend_error;
}

static int
fake_resume(
	void *context,
	int *lost,
	uint64_t deadline)
{
	struct fake_chip *chip = context;

	CHECK(fake_mutex_depth == 1);
	CHECK(fake_spin_depth == 0);
	chip->resumes++;
	chip->resume_deadline = deadline;
	chip->state_at_stop = security_state(chip->node);
	chip->order = ++fake_order;
	*lost = chip->resume_lost;
	return chip->resume_error;
}

static void
fake_shutdown(
	void *context,
	uint64_t deadline)
{
	struct fake_chip *chip = context;

	CHECK(fake_mutex_depth == 1);
	CHECK(fake_spin_depth == 0);
	chip->shutdowns++;
	chip->shutdown_deadline = deadline;
	chip->state_at_stop = security_state(chip->node);
	chip->order = ++fake_order;
}

static const struct drv_security_ops fake_ops = {
	.check = fake_check,
	.transmit = fake_transmit,
	.flush = fake_flush,
	.recover = fake_recover,
	.suspend = fake_suspend,
	.resume = fake_resume,
	.shutdown = fake_shutdown
};

/* What the fake chip says of itself at the registration. */
static struct security_info
fake_info(void)
{
	struct security_info info;

	memset(&info, 0, sizeof(info));
	info.kind = SECURITY_KIND_TPM2;
	info.link = SECURITY_LINK_FIFO;
	info.start_method = 6;
	info.state = SECURITY_STATE_READY;
	info.flags = 0xffffffffU;
	info.generation = 99;
	info.manufacturer = 0x49465800U;
	info.firmware[0] = 7;
	info.firmware[1] = 8;
	info.max_command = 8192;
	info.max_response = 2048;
	info.reserved[2] = 5;
	return info;
}

/* Sends a request on a file. */
static int
ioctl_on(
	struct file *file,
	unsigned long request,
	void *argument)
{
	return fake_cdev_ops->ioctl(file, request, (uintptr_t)argument);
}

/* Takes the claim; the generation comes back. */
static int
claim_on(
	struct file *file,
	uint32_t *generation)
{
	struct security_claim claim;
	int error;

	memset(&claim, 0, sizeof(claim));
	error = ioctl_on(file, SECURITY_CLAIM, &claim);
	if (error == 0 && generation != NULL)
		*generation = claim.generation;
	return error;
}

/* Reads what the chip is, through a file. */
static struct security_info
info_on(
	struct file *file)
{
	struct security_info info;
	int error;

	memset(&info, 0xaa, sizeof(info));
	error = ioctl_on(file, SECURITY_GET_INFO, &info);
	CHECK(error == 0);
	return info;
}

/* Publishes a fake chip with a given first state. */
static struct drv_security *
publish(
	struct fake_chip *chip,
	uint32_t state)
{
	struct drv_security *node;
	struct security_info info;
	int error;

	memset(chip, 0, sizeof(*chip));
	info = fake_info();
	info.state = state;
	node = NULL;
	fake_register_slot = &node;
	error = drv_security_register(&fake_ops, chip, &info, &node);
	fake_register_slot = NULL;
	CHECK(error == 0);
	CHECK(node != NULL);
	chip->node = node;
	return node;
}

/* Gives back the numbers of every published chip, for the next group of tests. */
static void
forget_all(void)
{
	unsigned number;

	for (number = 0; number < DRV_SECURITY_MAX; number++) {
		free(security_chips[number]);
		security_chips[number] = NULL;
	}

	fake_published = 0;
	fake_now = FAKE_NOW;
	fake_order = 0;
	fake_logs = 0;
	fake_mutex_depth = 0;
	fake_held_node = NULL;
	fake_held_saw = 0;
	fake_release_on_lock = NULL;
	fake_watch[0] = NULL;
	fake_watch[1] = NULL;
}

/* Registration: the missing parts, the numbers, the node's name, the failures. */
static void
test_register(void)
{
	struct fake_chip chips[DRV_SECURITY_MAX + 1];
	struct drv_security_ops ops;
	struct security_info info;
	struct drv_security *node;
	unsigned index;
	int error;

	info = fake_info();
	node = NULL;
	CHECK(drv_security_register(NULL, chips, &info, &node) == EINVAL);
	CHECK(drv_security_register(&fake_ops, chips, NULL, &node) == EINVAL);
	CHECK(drv_security_register(&fake_ops, chips, &info, NULL) == EINVAL);

	/* Each operation is needed. */
	ops = fake_ops;
	ops.check = NULL;
	CHECK(drv_security_register(&ops, chips, &info, &node) == EINVAL);
	ops = fake_ops;
	ops.transmit = NULL;
	CHECK(drv_security_register(&ops, chips, &info, &node) == EINVAL);
	ops = fake_ops;
	ops.flush = NULL;
	CHECK(drv_security_register(&ops, chips, &info, &node) == EINVAL);
	ops = fake_ops;
	ops.recover = NULL;
	CHECK(drv_security_register(&ops, chips, &info, &node) == EINVAL);
	ops = fake_ops;
	ops.suspend = NULL;
	CHECK(drv_security_register(&ops, chips, &info, &node) == EINVAL);
	ops = fake_ops;
	ops.resume = NULL;
	CHECK(drv_security_register(&ops, chips, &info, &node) == EINVAL);
	ops = fake_ops;
	ops.shutdown = NULL;
	CHECK(drv_security_register(&ops, chips, &info, &node) == EINVAL);

	/* A chip begins READY, STUCK or FAILED only. */
	info.state = SECURITY_STATE_SUSPENDED;
	CHECK(drv_security_register(&fake_ops, chips, &info, &node) == EINVAL);
	info.state = 0;
	CHECK(drv_security_register(&fake_ops, chips, &info, &node) == EINVAL);
	CHECK(fake_published == 0);

	/* A publishing that fails gives back the number and leaves no node. */
	info = fake_info();
	fake_cdev_error = EEXIST;
	node = (struct drv_security *)&info;
	CHECK(drv_security_register(&fake_ops, chips, &info, &node) == EEXIST);
	CHECK(node == NULL);
	fake_cdev_error = 0;

	/* The lowest numbers, up to the most there can be. */
	for (index = 0; index < DRV_SECURITY_MAX; index++) {
		fake_published_with_slot = 0;
		(void)publish(&chips[index], SECURITY_STATE_READY);
		CHECK(fake_published_with_slot == 1);
	}

	CHECK(strcmp(fake_names[0], "security0") == 0);
	CHECK(strcmp(fake_names[3], "security3") == 0);
	CHECK(fake_numbers[1] == fake_numbers[0] + 1);
	error = drv_security_register(&fake_ops, &chips[DRV_SECURITY_MAX], &info, &node);
	CHECK(error == ENOSPC);
	forget_all();
}

/* The information of a node: fixed values, the state and this open's claim. */
static void
test_info(void)
{
	struct fake_chip chip;
	struct drv_security *node;
	struct file file;
	struct file other;
	struct security_info info;

	node = publish(&chip, SECURITY_STATE_READY);
	file.node_data = node;
	other.node_data = node;

	info = info_on(&file);
	CHECK(info.kind == SECURITY_KIND_TPM2);
	CHECK(info.link == SECURITY_LINK_FIFO);
	CHECK(info.start_method == 6);
	CHECK(info.state == SECURITY_STATE_READY);
	CHECK(info.flags == 0);
	CHECK(info.generation == 1);
	CHECK(info.manufacturer == 0x49465800U);
	CHECK(info.firmware[0] == 7 && info.firmware[1] == 8);
	CHECK(info.max_command == SECURITY_MESSAGE_MAX);
	CHECK(info.max_response == 2048);
	CHECK(info.reserved[0] == 0 && info.reserved[2] == 0 && info.reserved[4] == 0);
	CHECK(ioctl_on(&file, SECURITY_GET_INFO, NULL) == EFAULT);
	CHECK(chip.flushes == 0);

	/* Only a holder sends, and nothing else is known. */
	CHECK(ioctl_on(&file, SECURITY_TRANSMIT, &info) == EPERM);
	CHECK(ioctl_on(&file, _IO('K', 9), NULL) == ENOTTY);

	/* A file with no node. */
	other.node_data = NULL;
	CHECK(ioctl_on(&other, SECURITY_GET_INFO, &info) == ENODEV);
	forget_all();
}

/* The claim: who may, who has it, and what is unloaded. */
static void
test_claim(void)
{
	struct fake_chip chip;
	struct drv_security *node;
	struct security_claim claim;
	struct file file;
	struct file other;
	uint32_t generation;
	unsigned index;

	node = publish(&chip, SECURITY_STATE_READY);
	file.node_data = node;
	other.node_data = node;

	/* Only root, whatever the node's mode became. */
	fake_superuser = 0;
	CHECK(claim_on(&file, NULL) == EPERM);
	fake_superuser = 1;
	CHECK((info_on(&file).flags & SECURITY_INFO_CLAIMED) == 0);
	CHECK(chip.flushes == 0);

	/* The reserved words are zero. */
	for (index = 0; index < 3; index++) {
		memset(&claim, 0, sizeof(claim));
		claim.reserved[index] = 1;
		CHECK(ioctl_on(&file, SECURITY_CLAIM, &claim) == EINVAL);
	}

	CHECK(ioctl_on(&file, SECURITY_CLAIM, NULL) == EFAULT);
	CHECK(chip.flushes == 0);

	/* The claim unloads what was left, and gives the generation. */
	generation = 0;
	CHECK(claim_on(&file, &generation) == 0);
	CHECK(generation == 1);
	CHECK(chip.flushes == 1);
	CHECK(chip.recovers == 0);
	CHECK(chip.flush_deadline == FAKE_NOW + DRV_SECURITY_FLUSH_MS);
	CHECK(info_on(&file).flags == SECURITY_INFO_CLAIMED);
	CHECK(info_on(&other).flags == 0);

	/* One holder at a time. */
	CHECK(claim_on(&other, NULL) == EBUSY);
	CHECK(claim_on(&file, NULL) == EALREADY);
	CHECK(chip.flushes == 1);

	/* Only the holder releases, and the release unloads. */
	CHECK(ioctl_on(&other, SECURITY_RELEASE, NULL) == EPERM);
	CHECK(chip.flushes == 1);
	CHECK(ioctl_on(&file, SECURITY_RELEASE, NULL) == 0);
	CHECK(chip.flushes == 2);
	CHECK(info_on(&file).flags == 0);
	CHECK(ioctl_on(&file, SECURITY_RELEASE, NULL) == EPERM);
	CHECK(chip.flushes == 2);

	/* The release does not ask who is root. */
	CHECK(claim_on(&file, NULL) == 0);
	fake_superuser = 0;
	CHECK(ioctl_on(&file, SECURITY_RELEASE, NULL) == 0);
	fake_superuser = 1;
	CHECK(chip.flushes == 4);

	/* A release is done even when the unloading fails. */
	CHECK(claim_on(&file, NULL) == 0);
	chip.flush_error = EIO;
	CHECK(ioctl_on(&file, SECURITY_RELEASE, NULL) == 0);
	chip.flush_error = 0;
	CHECK(claim_on(&other, NULL) == 0);

	/* The close of one without the claim does nothing. */
	chip.flushes = 0;
	CHECK(fake_cdev_ops->close(&file) == 0);
	CHECK(chip.flushes == 0);
	CHECK(claim_on(&file, NULL) == EBUSY);

	/* The close of the holder releases, root or not. */
	fake_superuser = 0;
	CHECK(fake_cdev_ops->close(&other) == 0);
	fake_superuser = 1;
	CHECK(chip.flushes == 1);
	CHECK(claim_on(&file, NULL) == 0);
	CHECK(ioctl_on(&file, SECURITY_RELEASE, NULL) == 0);

	/* A claim whose answer cannot be given is not held. */
	chip.flushes = 0;
	fake_copyout_fails = 1;
	CHECK(claim_on(&file, NULL) == EFAULT);
	fake_copyout_fails = 0;
	CHECK(chip.flushes == 2);
	CHECK(claim_on(&other, NULL) == 0);
	CHECK(ioctl_on(&other, SECURITY_RELEASE, NULL) == 0);

	/* A claim whose unloading fails is not held. */
	chip.flush_error = ETIMEDOUT;
	CHECK(claim_on(&file, NULL) == EIO);
	chip.flush_error = 0;
	CHECK((info_on(&file).flags & SECURITY_INFO_CLAIMED) == 0);
	CHECK(claim_on(&other, NULL) == 0);
	forget_all();
}

/* What a program sees: the shutdown, else the sleep, else the chip's condition. */
static void
test_state(void)
{
	struct fake_chip chip;
	struct drv_security *node;
	struct file file;

	node = publish(&chip, SECURITY_STATE_READY);
	file.node_data = node;
	CHECK(drv_security_stopping(node) == 0);

	drv_security_condition(node, SECURITY_STATE_STUCK);
	CHECK(info_on(&file).state == SECURITY_STATE_STUCK);
	node->suspended = 1;
	CHECK(info_on(&file).state == SECURITY_STATE_SUSPENDED);
	CHECK(drv_security_stopping(node) == EAGAIN);
	node->down = 1;
	CHECK(info_on(&file).state == SECURITY_STATE_DOWN);
	CHECK(drv_security_stopping(node) == ENXIO);
	node->suspended = 0;
	CHECK(info_on(&file).state == SECURITY_STATE_DOWN);
	CHECK(drv_security_stopping(node) == ENXIO);
	node->down = 0;
	CHECK(info_on(&file).state == SECURITY_STATE_STUCK);
	CHECK(drv_security_stopping(node) == 0);

	/* Only a condition of the chip is taken. */
	drv_security_condition(node, SECURITY_STATE_SUSPENDED);
	drv_security_condition(node, SECURITY_STATE_DOWN);
	drv_security_condition(node, 0);
	CHECK(info_on(&file).state == SECURITY_STATE_STUCK);
	drv_security_condition(node, SECURITY_STATE_READY);
	CHECK(info_on(&file).state == SECURITY_STATE_READY);

	/* A failure stays until a restart. */
	drv_security_condition(node, SECURITY_STATE_FAILED);
	drv_security_condition(node, SECURITY_STATE_READY);
	drv_security_condition(node, SECURITY_STATE_STUCK);
	CHECK(info_on(&file).state == SECURITY_STATE_FAILED);
	forget_all();
}

/* What a claim answers in each state. */
static void
test_claim_state(void)
{
	struct fake_chip chip;
	struct drv_security *node;
	struct file file;
	struct file other;
	uint32_t generation;

	node = publish(&chip, SECURITY_STATE_READY);
	file.node_data = node;
	other.node_data = node;

	node->suspended = 1;
	CHECK(claim_on(&file, NULL) == EAGAIN);
	node->down = 1;
	CHECK(claim_on(&file, NULL) == ENXIO);
	node->suspended = 0;
	node->down = 0;
	drv_security_condition(node, SECURITY_STATE_FAILED);
	CHECK(claim_on(&file, NULL) == ENXIO);
	CHECK(chip.flushes == 0 && chip.recovers == 0);
	forget_all();

	/* A stuck chip that comes back is READY with a new generation, and unloaded. */
	node = publish(&chip, SECURITY_STATE_STUCK);
	file.node_data = node;
	CHECK(info_on(&file).state == SECURITY_STATE_STUCK);
	generation = 0;
	CHECK(claim_on(&file, &generation) == 0);
	CHECK(chip.recovers == 1 && chip.flushes == 1);
	CHECK(chip.recover_deadline > FAKE_NOW);
	CHECK(generation == 2);
	CHECK(info_on(&file).generation == 2);
	CHECK(info_on(&file).state == SECURITY_STATE_READY);
	forget_all();

	/* A stuck chip that does not come back. */
	node = publish(&chip, SECURITY_STATE_STUCK);
	file.node_data = node;
	other.node_data = node;
	chip.recover_error = ETIMEDOUT;
	CHECK(claim_on(&file, NULL) == EIO);
	CHECK(chip.recovers == 1 && chip.flushes == 0);
	CHECK(info_on(&file).generation == 1);
	CHECK(info_on(&file).state == SECURITY_STATE_STUCK);
	CHECK(claim_on(&other, NULL) == EIO);
	CHECK(chip.recovers == 2);

	/* One that says it is broken while it is brought back. */
	chip.recover_error = EIO;
	chip.recover_condition = SECURITY_STATE_FAILED;
	CHECK(claim_on(&file, NULL) == ENXIO);
	forget_all();

	/* The sleep comes while the unloading runs. */
	node = publish(&chip, SECURITY_STATE_READY);
	file.node_data = node;
	chip.flush_error = EAGAIN;
	chip.flush_suspends = 1;
	CHECK(claim_on(&file, NULL) == EAGAIN);
	node->suspended = 0;
	CHECK((info_on(&file).flags & SECURITY_INFO_CLAIMED) == 0);
	forget_all();
}

/* One command and its room, filled for a claim's generation. */
struct exchange {
	struct security_transmit transmit;
	uint8_t command[SECURITY_MESSAGE_MAX];
	uint8_t response[SECURITY_MESSAGE_MAX + 16];
};

/* Fills an exchange with a command of TEST_COMMAND_SIZE bytes. */
static void
prepare(
	struct exchange *exchange,
	uint32_t generation)
{
	unsigned at;

	memset(exchange, 0, sizeof(*exchange));
	for (at = 0; at < sizeof(exchange->command); at++)
		exchange->command[at] = (uint8_t)(at + 1);
	exchange->transmit.command = (uint64_t)(uintptr_t)exchange->command;
	exchange->transmit.response = (uint64_t)(uintptr_t)exchange->response;
	exchange->transmit.command_size = TEST_COMMAND_SIZE;
	exchange->transmit.response_capacity = TEST_RESPONSE_ROOM;
	exchange->transmit.generation = generation;
}

/* Sends an exchange on a file. */
static int
send_on(
	struct file *file,
	struct exchange *exchange)
{
	return ioctl_on(file, SECURITY_TRANSMIT, &exchange->transmit);
}

/* A claimed chip with a response of 20 bytes, for the tests of the sending. */
static struct drv_security *
publish_claimed(
	struct fake_chip *chip,
	struct file *file,
	uint32_t *generation)
{
	struct drv_security *node;

	node = publish(chip, SECURITY_STATE_READY);
	file->node_data = node;
	CHECK(claim_on(file, generation) == 0);
	chip->transmit_response_size = 20;
	return node;
}

/* A command goes to the chip and its response comes back; the buffers are wiped. */
static void
test_transmit(void)
{
	static struct exchange exchange;
	struct fake_chip chip;
	struct drv_security *node;
	struct file file;
	uint32_t generation;

	node = publish_claimed(&chip, &file, &generation);
	prepare(&exchange, generation);
	fake_wiped = 0;
	fake_unwiped = 0;
	CHECK(send_on(&file, &exchange) == 0);
	CHECK(chip.checks == 1 && chip.transmits == 1);
	CHECK(chip.transmit_size == TEST_COMMAND_SIZE);
	CHECK(memcmp(chip.transmit_command, exchange.command, TEST_COMMAND_SIZE) == 0);
	CHECK(chip.transmit_capacity == TEST_RESPONSE_ROOM);
	CHECK(chip.transmit_deadline == FAKE_NOW + SECURITY_TRANSMIT_DEFAULT_MS);
	CHECK(exchange.transmit.response_size == 20);
	CHECK(exchange.response[0] == 0xf0 && exchange.response[19] == 0xf0 - 19);
	CHECK(exchange.response[20] == 0);
	CHECK(fake_wiped == 2 && fake_unwiped == 0);
	CHECK(fake_mutex_depth == 0);

	/* The wait is the caller's, and never longer than the longest. */
	exchange.transmit.timeout_ms = 700;
	CHECK(send_on(&file, &exchange) == 0);
	CHECK(chip.transmit_deadline == FAKE_NOW + 700);
	exchange.transmit.timeout_ms = SECURITY_TRANSMIT_MAX_MS;
	CHECK(send_on(&file, &exchange) == 0);
	CHECK(chip.transmit_deadline == FAKE_NOW + SECURITY_TRANSMIT_MAX_MS);
	exchange.transmit.timeout_ms = SECURITY_TRANSMIT_MAX_MS + 1U;
	CHECK(send_on(&file, &exchange) == 0);
	CHECK(chip.transmit_deadline == FAKE_NOW + SECURITY_TRANSMIT_MAX_MS);

	/* The room given to the chip is never more than it can answer (2048 here). */
	prepare(&exchange, generation);
	exchange.transmit.response_capacity = 0xffffffffU;
	CHECK(send_on(&file, &exchange) == 0);
	CHECK(chip.transmit_capacity == 2048);
	(void)node;
	forget_all();
}

/* Who may send, and the sizes and reserved words of a request. */
static void
test_transmit_refusals(void)
{
	static struct exchange exchange;
	struct fake_chip chip;
	struct drv_security *node;
	struct file file;
	struct file other;
	uint32_t generation;
	unsigned index;

	node = publish_claimed(&chip, &file, &generation);
	other.node_data = node;

	/* An open without the claim, even with nothing to read. */
	prepare(&exchange, generation);
	CHECK(send_on(&other, &exchange) == EPERM);
	CHECK(ioctl_on(&other, SECURITY_TRANSMIT, NULL) == EPERM);
	CHECK(ioctl_on(&file, SECURITY_TRANSMIT, NULL) == EFAULT);

	/* Each reserved word. */
	for (index = 0; index < 3; index++) {
		prepare(&exchange, generation);
		exchange.transmit.reserved[index] = 1;
		CHECK(send_on(&file, &exchange) == EINVAL);
	}

	/* A command shorter than a header or longer than the chip takes (4096 here). */
	prepare(&exchange, generation);
	exchange.transmit.command_size = 0;
	CHECK(send_on(&file, &exchange) == EINVAL);
	exchange.transmit.command_size = 9;
	CHECK(send_on(&file, &exchange) == EINVAL);
	exchange.transmit.command_size = SECURITY_MESSAGE_MAX + 1U;
	CHECK(send_on(&file, &exchange) == EINVAL);
	exchange.transmit.command_size = 0xffffffffU;
	CHECK(send_on(&file, &exchange) == EINVAL);

	/* Less than a header's room for the response. */
	prepare(&exchange, generation);
	exchange.transmit.response_capacity = 9;
	CHECK(send_on(&file, &exchange) == EINVAL);
	exchange.transmit.response_capacity = 0;
	CHECK(send_on(&file, &exchange) == EINVAL);
	CHECK(chip.checks == 0 && chip.transmits == 0);

	/* The bounds themselves are taken. */
	prepare(&exchange, generation);
	exchange.transmit.command_size = 10;
	exchange.transmit.response_capacity = 10;
	chip.transmit_response_size = 10;
	CHECK(send_on(&file, &exchange) == 0);
	CHECK(chip.transmit_size == 10 && chip.transmit_capacity == 10);
	exchange.transmit.command_size = SECURITY_MESSAGE_MAX;
	CHECK(send_on(&file, &exchange) == 0);
	CHECK(chip.transmit_size == SECURITY_MESSAGE_MAX);

	/* A command that cannot be read, and what the driver does not allow. */
	chip.transmits = 0;
	prepare(&exchange, generation);
	exchange.transmit.command = 0;
	CHECK(send_on(&file, &exchange) == EFAULT);
	prepare(&exchange, generation);
	chip.check_error = EPERM;
	CHECK(send_on(&file, &exchange) == EPERM);
	chip.check_error = EINVAL;
	CHECK(send_on(&file, &exchange) == EINVAL);
	chip.check_error = 0;
	CHECK(chip.transmits == 0);
	CHECK(fake_mutex_depth == 0);

	/* Another thread of this open released while the mutex was waited for. */
	chip.checks = 0;
	fake_release_on_lock = node;
	CHECK(send_on(&file, &exchange) == EPERM);
	CHECK(chip.checks == 0 && chip.transmits == 0);
	forget_all();
}

/* The generation of the claim, and the states. */
static void
test_transmit_state(void)
{
	static struct exchange exchange;
	struct fake_chip chip;
	struct drv_security *node;
	struct file file;
	uint32_t generation;

	node = publish_claimed(&chip, &file, &generation);

	/* A generation other than the claim's. */
	prepare(&exchange, generation + 1U);
	CHECK(send_on(&file, &exchange) == ESTALE);
	prepare(&exchange, 0);
	CHECK(send_on(&file, &exchange) == ESTALE);

	/* The chip lost its state since the claim: stale with either generation. */
	node->generation++;
	prepare(&exchange, generation);
	CHECK(send_on(&file, &exchange) == ESTALE);
	prepare(&exchange, generation + 1U);
	CHECK(send_on(&file, &exchange) == ESTALE);
	CHECK(chip.transmits == 0 && chip.checks == 0);

	/* A new claim has the new generation. */
	CHECK(ioctl_on(&file, SECURITY_RELEASE, NULL) == 0);
	CHECK(claim_on(&file, &generation) == 0);
	CHECK(generation == 2);
	prepare(&exchange, generation);
	CHECK(send_on(&file, &exchange) == 0);

	/* Nothing is sent to a chip that cannot take it. */
	chip.transmits = 0;
	node->suspended = 1;
	CHECK(send_on(&file, &exchange) == EAGAIN);
	node->down = 1;
	CHECK(send_on(&file, &exchange) == ENXIO);
	node->suspended = 0;
	node->down = 0;
	drv_security_condition(node, SECURITY_STATE_STUCK);
	CHECK(send_on(&file, &exchange) == EIO);
	drv_security_condition(node, SECURITY_STATE_FAILED);
	CHECK(send_on(&file, &exchange) == ENXIO);
	CHECK(chip.transmits == 0);
	CHECK(fake_mutex_depth == 0);
	forget_all();
}

/* What the chip's transmit reports, and the copies out. */
static void
test_transmit_results(void)
{
	static struct exchange exchange;
	static const int errors[] = { EINTR, ETIMEDOUT, EMSGSIZE, EIO, EAGAIN, ENXIO };
	struct fake_chip chip;
	struct drv_security *node;
	struct file file;
	uint32_t generation;
	unsigned index;

	node = publish_claimed(&chip, &file, &generation);
	(void)node;

	/* A cancelled command, a late one, a response too large: nothing comes out. */
	for (index = 0; index < sizeof(errors) / sizeof(errors[0]); index++) {
		prepare(&exchange, generation);
		chip.transmit_error = errors[index];
		fake_wiped = 0;
		CHECK(send_on(&file, &exchange) == errors[index]);
		CHECK(exchange.response[0] == 0);
		CHECK(exchange.transmit.response_size == 0);
		CHECK(fake_wiped == 2 && fake_unwiped == 0);
		CHECK(fake_mutex_depth == 0);
	}

	chip.transmit_error = 0;

	/* A driver that says it wrote more than it had room for. */
	prepare(&exchange, generation);
	chip.transmit_response_size = TEST_RESPONSE_ROOM + 1U;
	CHECK(send_on(&file, &exchange) == EIO);
	CHECK(exchange.response[0] == 0);
	chip.transmit_response_size = TEST_RESPONSE_ROOM;
	CHECK(send_on(&file, &exchange) == 0);
	CHECK(exchange.transmit.response_size == TEST_RESPONSE_ROOM);

	/* The response cannot be given out, then the request cannot: the command was carried out. */
	chip.transmit_response_size = 20;
	chip.transmits = 0;
	fake_wiped = 0;
	prepare(&exchange, generation);
	exchange.transmit.response = 0;
	CHECK(send_on(&file, &exchange) == EFAULT);
	prepare(&exchange, generation);
	fake_copyout_fails = 1;
	CHECK(send_on(&file, &exchange) == EFAULT);
	fake_copyout_fails = 0;
	CHECK(chip.transmits == 2);
	CHECK(fake_wiped == 4 && fake_unwiped == 0);
	CHECK(fake_mutex_depth == 0);
	forget_all();
}

/* The sleep: the state first, then the command under way, then the chip. */
static void
test_suspend(void)
{
	static struct exchange exchange;
	struct fake_chip chip;
	struct drv_security *node;
	struct file file;
	uint32_t generation;
	uint64_t begun;

	/* An idle chip. */
	node = publish_claimed(&chip, &file, &generation);
	drv_security_suspend_all();
	CHECK(chip.suspends == 1);
	CHECK(chip.state_at_stop == SECURITY_STATE_SUSPENDED);
	CHECK(chip.suspend_deadline == FAKE_NOW + DRV_SECURITY_SUSPEND_MS);
	CHECK(fake_mutex_depth == 0);
	CHECK(info_on(&file).state == SECURITY_STATE_SUSPENDED);
	prepare(&exchange, generation);
	CHECK(send_on(&file, &exchange) == EAGAIN);
	CHECK(chip.transmits == 0);
	forget_all();

	/* A command under way sees the sleep, ends after 1.5 s, and the chip gets what is left. */
	node = publish_claimed(&chip, &file, &generation);
	begun = fake_now;
	fake_mutex_depth = 1;
	fake_held_node = node;
	fake_held_until = begun + 1500U;
	drv_security_suspend_all();
	CHECK(fake_held_saw == EAGAIN);
	CHECK(chip.suspends == 1);
	CHECK(chip.suspend_deadline == begun + DRV_SECURITY_SUSPEND_MS);
	CHECK(fake_now >= begun + 1500U && fake_now < begun + DRV_SECURITY_STOP_MS);
	CHECK(fake_mutex_depth == 0);
	CHECK(fake_logs == 1);
	forget_all();

	/* One that does not stop: after 3 s the chip is STUCK and is told nothing. */
	node = publish_claimed(&chip, &file, &generation);
	begun = fake_now;
	fake_logs = 0;
	fake_mutex_depth = 1;
	fake_held_node = node;
	fake_held_until = begun + 100000U;
	drv_security_suspend_all();
	CHECK(chip.suspends == 0);
	CHECK(fake_now == begun + DRV_SECURITY_STOP_MS);
	CHECK(fake_logs == 1);
	CHECK(node->condition == SECURITY_STATE_STUCK);
	CHECK(info_on(&file).state == SECURITY_STATE_SUSPENDED);
	fake_mutex_depth = 0;
	forget_all();

	/* A chip that fails to stop is logged and the sleep goes on. */
	node = publish_claimed(&chip, &file, &generation);
	fake_logs = 0;
	chip.suspend_error = EIO;
	drv_security_suspend_all();
	CHECK(chip.suspends == 1 && fake_logs == 1);
	CHECK(fake_mutex_depth == 0);
	forget_all();
}

/* The wake: the chip is started, the generation grows when its state was lost. */
static void
test_resume(void)
{
	static struct exchange exchange;
	struct fake_chip chip;
	struct drv_security *node;
	struct file file;
	uint32_t generation;
	uint64_t begun;

	/* A node that did not sleep is left alone. */
	node = publish_claimed(&chip, &file, &generation);
	drv_security_resume_all();
	CHECK(chip.resumes == 0 && info_on(&file).generation == generation);

	/* Kept: the claim goes on. */
	drv_security_suspend_all();
	fake_now += 100;
	begun = fake_now;
	drv_security_resume_all();
	CHECK(chip.resumes == 1);
	CHECK(chip.state_at_stop == SECURITY_STATE_SUSPENDED);
	CHECK(chip.resume_deadline == begun + DRV_SECURITY_RESUME_MS);
	CHECK(info_on(&file).state == SECURITY_STATE_READY);
	CHECK(info_on(&file).generation == generation);
	CHECK(fake_mutex_depth == 0);
	prepare(&exchange, generation);
	CHECK(send_on(&file, &exchange) == 0);

	/* A second call does nothing. */
	drv_security_resume_all();
	CHECK(chip.resumes == 1);

	/* Lost: the claim's commands are stale. */
	drv_security_suspend_all();
	chip.resume_lost = 1;
	drv_security_resume_all();
	CHECK(info_on(&file).generation == generation + 1U);
	CHECK(send_on(&file, &exchange) == ESTALE);
	forget_all();

	/* A chip that went to sleep STUCK and answers is READY with a new generation. */
	node = publish(&chip, SECURITY_STATE_STUCK);
	file.node_data = node;
	drv_security_suspend_all();
	chip.resume_lost = 1;
	drv_security_resume_all();
	CHECK(info_on(&file).state == SECURITY_STATE_READY);
	CHECK(info_on(&file).generation == 2);
	forget_all();

	/* A failed chip stays failed. */
	node = publish(&chip, SECURITY_STATE_FAILED);
	file.node_data = node;
	drv_security_suspend_all();
	drv_security_resume_all();
	CHECK(info_on(&file).state == SECURITY_STATE_FAILED);
	forget_all();

	/* A chip that does not start: STUCK, with a new generation, and the wake goes on. */
	node = publish_claimed(&chip, &file, &generation);
	drv_security_suspend_all();
	fake_logs = 0;
	chip.resume_error = ETIMEDOUT;
	drv_security_resume_all();
	CHECK(info_on(&file).state == SECURITY_STATE_STUCK);
	CHECK(info_on(&file).generation == generation + 1U);
	CHECK(fake_logs == 1 && fake_mutex_depth == 0);
	forget_all();

	/* A command that still holds the chip after the wake: given up after 3 s. */
	node = publish_claimed(&chip, &file, &generation);
	drv_security_suspend_all();
	begun = fake_now;
	fake_logs = 0;
	fake_mutex_depth = 1;
	drv_security_resume_all();
	CHECK(chip.resumes == 0);
	CHECK(fake_now == begun + DRV_SECURITY_RESUME_MS);
	CHECK(info_on(&file).state == SECURITY_STATE_STUCK);
	CHECK(info_on(&file).generation == generation + 1U);
	CHECK(fake_logs == 1);
	fake_mutex_depth = 0;
	forget_all();
}

/* The shutdown: DOWN first, the command under way, then the chip; chips one after the other. */
static void
test_shutdown(void)
{
	static struct exchange exchange;
	struct fake_chip chips[2];
	struct drv_security *first;
	struct drv_security *second;
	struct file file;
	uint32_t generation;
	uint64_t begun;

	first = publish_claimed(&chips[0], &file, &generation);
	second = publish(&chips[1], SECURITY_STATE_READY);
	drv_security_shutdown_all();
	CHECK(chips[0].shutdowns == 1 && chips[1].shutdowns == 1);
	CHECK(chips[0].order == 1 && chips[1].order == 2);
	CHECK(chips[0].state_at_stop == SECURITY_STATE_DOWN);
	CHECK(chips[0].shutdown_deadline == FAKE_NOW + DRV_SECURITY_SHUTDOWN_MS);
	CHECK(info_on(&file).state == SECURITY_STATE_DOWN);
	prepare(&exchange, generation);
	CHECK(send_on(&file, &exchange) == ENXIO);
	CHECK(chips[0].transmits == 0);
	drv_security_resume_all();
	CHECK(chips[0].resumes == 0);
	CHECK(info_on(&file).state == SECURITY_STATE_DOWN);
	(void)second;
	forget_all();

	/* A command under way sees the shutdown and the chip is told with what is left. */
	first = publish_claimed(&chips[0], &file, &generation);
	begun = fake_now;
	fake_mutex_depth = 1;
	fake_held_node = first;
	fake_held_until = begun + 2000U;
	drv_security_shutdown_all();
	CHECK(fake_held_saw == ENXIO);
	CHECK(chips[0].shutdowns == 1);
	CHECK(chips[0].shutdown_deadline == begun + DRV_SECURITY_SHUTDOWN_MS);
	forget_all();

	/* One that does not stop is told nothing, and the next chip still is. */
	first = publish_claimed(&chips[0], &file, &generation);
	second = publish(&chips[1], SECURITY_STATE_READY);
	begun = fake_now;
	fake_logs = 0;
	fake_mutex_depth = 1;
	fake_held_node = first;
	fake_held_until = begun + DRV_SECURITY_STOP_MS + 10U;
	drv_security_shutdown_all();
	CHECK(chips[0].shutdowns == 0);
	CHECK(first->condition == SECURITY_STATE_STUCK);
	CHECK(fake_logs == 1);
	CHECK(chips[1].shutdowns == 1);
	forget_all();
}

/* The devfs node: the names that are a security chip's and the mode of the node. */
#ifdef DEVFS_SOURCE
#include <kern/tty.h>
#include <uapi/gpu.h>
#include <uapi/stat.h>
#include <uapi/thermal.h>

/* The devfs's own constants and the kinds the cut code names. */
#define DEVFS_HIGH
#define DEVFS_CHAR_INO_BASE	0x300000000ULL
#define INODE_CHAR		2
#define INODE_DEAD		1U

/* What of an inode the mode choice writes. */
struct inode {
	void *i_mount;
	int i_type;
	const void *i_op;
	const void *i_fop;
	void *i_data;
	void *i_special;
	void (*i_special_destroy)(void *);
	unsigned i_linkcount;
	gid_t i_gid;
	mode_t i_mode;
	dev_t i_rdev;
	unsigned i_flags;
};

static const struct file_ops *const cdev_file_ops_address;
#define cdev_file_ops	(*cdev_file_ops_address)

uint64_t
cdev_generation(
	const struct cdev *device)
{
	(void)device;
	return 1;
}

static int
inode_alloc(
	void *mount,
	struct inode **result)
{
	(void)mount;
	*result = calloc(1, sizeof(**result));
	return 0;
}

static void
inode_set_number(
	struct inode *inode,
	uint64_t number)
{
	(void)inode;
	(void)number;
}

void
cdev_ref(
	struct cdev *device)
{
	(void)device;
}

static void
devfs_cdev_release(
	void *data)
{
	(void)data;
}

static void
devfs_cdev_attributes_apply(
	struct inode *inode)
{
	(void)inode;
}

int
cdev_is_published(
	const struct cdev *device)
{
	(void)device;
	return 1;
}

static void
devfs_release_inode(
	struct inode *inode)
{
	free(inode);
}

#include DEVFS_SOURCE

static void
test_devfs(void)
{
	struct inode directory;
	struct cdev device;
	struct inode *made;
	static const char *const names[] = { "security0", "security3" };
	unsigned index;

	CHECK(security_name("security0") == 1);
	CHECK(security_name("security12") == 1);
	CHECK(security_name("security") == 0);
	CHECK(security_name("securityfs") == 0);
	CHECK(security_name("smartcard0") == 0);

	/* The node is root's alone from the first inode. */
	for (index = 0; index < 2; index++) {
		memset(&directory, 0, sizeof(directory));
		memset(&device, 0, sizeof(device));
		snprintf(device.name, sizeof(device.name), "%s", names[index]);
		made = NULL;
		CHECK(devfs_cdev_inode(&directory, &device, &made) == 0);
		CHECK(made != NULL);
		CHECK((made->i_mode & 0777U) == 0600U);
		CHECK(made->i_gid == 0);
		free(made);
	}
}
#endif

int
main(void)
{
	test_register();
	test_info();
	test_claim();
	test_state();
	test_claim_state();
	test_transmit();
	test_transmit_refusals();
	test_transmit_state();
	test_transmit_results();
	test_suspend();
	test_resume();
	test_shutdown();
#ifdef DEVFS_SOURCE
	test_devfs();
#endif
	printf("%u checks, %u failures\n", test_checks, test_failures);
	if (test_failures != 0) {
		printf("FAIL\n");
		return 1;
	}

	printf("PASS\n");
	return 0;
}
