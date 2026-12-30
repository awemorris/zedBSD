/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the security chips' class, src/drivers/generic/security.c:
 * the node's publishing, its information, the claim and the state a program
 * sees.  The chip is a fake whose operations record when they run; the
 * kernel's calls the class makes are fakes too.  The source is included, so
 * that the test can set the states that nothing sets yet (sleep, shutdown).
 *
 * The devfs part cuts the node's name test and mode choice out of
 * src/kern/dev/devfs.c (see the .sh).
 *
 * Run by tests/security-node-host-test.sh.
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include SECURITY_SOURCE

/* The fixed clock of the fake kernel, and the ticks of a millisecond. */
#define FAKE_NOW		1000000U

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

void
kern_free(
	void *pointer)
{
	free(pointer);
}

void
kern_logf(
	const char *format,
	...)
{
	(void)format;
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
	fake_mutex_depth++;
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
	return FAKE_NOW;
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
	(void)context;
	(void)command;
	(void)size;
	return 0;
}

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
	(void)context;
	(void)command;
	(void)size;
	(void)response;
	(void)capacity;
	(void)response_size;
	(void)deadline;
	return EIO;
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
	(void)context;
	(void)deadline;
	return 0;
}

static int
fake_resume(
	void *context,
	int *lost,
	uint64_t deadline)
{
	(void)context;
	(void)deadline;
	*lost = 0;
	return 0;
}

static void
fake_shutdown(
	void *context,
	uint64_t deadline)
{
	(void)context;
	(void)deadline;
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

	/* Transmitting is not there yet, and nothing else is known. */
	CHECK(ioctl_on(&file, SECURITY_TRANSMIT, &info) == ENOSYS);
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
