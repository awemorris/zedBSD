/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the NVMe driver does with a controller that stops answering.
 *
 * src/drivers/pci/pci-nvme.c is included as it is and driven through its
 * block requests.  The controller is a small model in this file: it reads
 * the queues from memory and answers the commands, but only while it is
 * enabled and may master the bus.  One request can be left unanswered, and
 * from then on the controller can be sound, hung or gone.
 *
 * A request that carries the caller's own pages must not end before the
 * controller can no longer write to them, and a disk whose driver has given
 * its controller up must be told as gone, or its mounts never let go.
 *
 * Without an argument the scenarios are listed:
 *
 *   one-timeout    one command is lost and the reset brings the queue back
 *   hung           the controller never leaves its ready state
 *   gone           registers and configuration space read as all ones
 *   gone-and-back  the same, and later the controller answers again
 *   busy-handler   a hung controller whose interrupt handler ends late
 *   resume-failed  the controller does not start after a suspend
 *   unpublished    the controller is given up while its disk is published
 *
 * Build and run it with tests/nvme-lost-controller-host-test.sh.  The last
 * line of a scenario that passes is "NAME: PASS".
 */

#include "../src/drivers/pci/pci-nvme.c"
#include <stdio.h>

void abort(void);
void _Exit(int);
void *aligned_alloc(size_t, size_t);
void *calloc(size_t, size_t);
int strcmp(const char *, const char *);
char *strstr(const char *, const char *);

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			fflush(NULL);					\
			abort();					\
		}							\
	} while (0)

/* The time limits, in ticks, and when a scenario that still waits is looked at. */
#define TEST_COMMAND_TICKS	300U
#define TEST_READY_TICKS	50U
#define TEST_LIMIT_TICKS	6000U

/* The place of the message capability in the configuration space. */
#define TEST_CAPABILITY		0x50U

/* The register window of the model, in bytes. */
#define TEST_WINDOW		0x2000U

/* What happens to the controller when it leaves a command unanswered. */
enum fate {
	FATE_SOUND,
	FATE_HUNG,
	FATE_GONE
};

/* One queue pair as the model walks it. */
struct model_queue {
	struct drv_nvme_command *submission;
	struct drv_nvme_completion *completion;
	unsigned depth;
	unsigned head;
	unsigned tail;
	unsigned phase;
};

/* The controller behind the registers. */
struct model {
	enum fate state;
	enum fate fate;
	unsigned drop;
	int enabled;
	struct model_queue admin;
	struct model_queue io;
};

/* One name a scenario is asked for by, and the function that runs it. */
struct scenario {
	const char *name;
	void (*run)(void);
};

/* The controller's model, its register window, and the two words of its configuration space the driver uses. */
static struct model model;
static uint32_t registers[TEST_WINDOW / sizeof(uint32_t)];
static uint16_t command_word;
static uint16_t message_control;

/* The driver's state of the controller, its disk, and the page a request moves. */
static struct nvme_controller controller_state;
static struct disk medium;
static uint8_t request_page[4096] __attribute__((aligned(4096)));

/* The time, which passes whenever it is read, and whether the model runs right now. */
static uint64_t ticks;
static int model_running;

/* How many spinlocks are held. */
static int held;

/* What a scenario does when the limit passes with a request that has not ended; NULL when it must end. */
static void (*at_limit)(void);

/* When the interrupt handler that is still running ends, 0 without one. */
static uint64_t handler_ends;

/* Whether the controller is given up inside disk_create(). */
static int give_up_in_create;

/* How the last request ended, and what was true at that moment. */
static unsigned request_ended;
static int request_error;
static int master_at_end;
static int revoked_at_end;

/* How often the disk was told as gone, the bus master was turned off, and a failed recovery was logged. */
static unsigned gone_told;
static unsigned master_offs;
static unsigned failures_logged;

/* When the unanswered command was sent, from which the waits are counted. */
static uint64_t dropped_at;

static void scenario_one_timeout(void);
static void scenario_hung(void);
static void scenario_gone(void);
static void scenario_gone_and_back(void);
static void scenario_busy_handler(void);
static void scenario_resume_failed(void);
static void scenario_unpublished(void);
static void still_gone(void);
static void setup(void);
static int request(void);
static void expect_refused(void);
static void expect_patient(void);
static void time_passes(unsigned amount);
static void model_step(void);
static void model_reset(void);
static void model_admin(struct drv_nvme_command *command);
static void model_identify(struct drv_nvme_command *command);
static void model_answer(struct model_queue *queue, unsigned queue_id, uint16_t command_id);
static uint32_t *model_register(size_t offset);

/* The scenarios by name. */
static const struct scenario scenarios[] = {
	{ "one-timeout", scenario_one_timeout },
	{ "hung", scenario_hung },
	{ "gone", scenario_gone },
	{ "gone-and-back", scenario_gone_and_back },
	{ "busy-handler", scenario_busy_handler },
	{ "resume-failed", scenario_resume_failed },
	{ "unpublished", scenario_unpublished }
};

/* The name of the scenario that runs, for the line that says it passed. */
static const char *scenario_name;

/*
 * Runs the scenario named by the argument, or lists them.
 */
int
main(
	int argc,
	char **argv)
{
	size_t index;

	/* Finds the scenario, or prints every name without an argument. */
	for (index = 0; index < sizeof(scenarios) / sizeof(scenarios[0]); index++) {
		if (argc < 2) {
			printf("%s\n", scenarios[index].name);
		} else if (strcmp(argv[1], scenarios[index].name) == 0) {
			scenario_name = argv[1];
			scenarios[index].run();
			printf("%s: PASS\n", scenario_name);
			return 0;
		}
	}

	/* Refuses a name that is not in the list. */
	if (argc >= 2)
		return 2;

	/* Succeeded: the names were listed. */
	return 0;
}

/* One lost command costs a reset and nothing else: the disk stays. */
static void
scenario_one_timeout(void)
{
	int error;

	setup();

	/* The request is run again after the reset and succeeds. */
	model.drop = 1;
	error = request();
	CHECK(error == 0);
	CHECK(request_ended == 1);
	CHECK(request_error == 0);

	/* The disk was not given up, and works on. */
	CHECK(gone_told == 0);
	CHECK(failures_logged == 0);
	CHECK(controller_state.quarantined == 0);
	error = request();
	CHECK(error == 0);
	CHECK(request_error == 0);
}

/* A hung controller is cut off the bus, which ends the request, and its disk is told as gone. */
static void
scenario_hung(void)
{
	int error;

	setup();

	/* The request ends with its own timeout. */
	model.drop = 1;
	model.fate = FATE_HUNG;
	error = request();
	CHECK(error == 0);
	CHECK(request_ended == 1);
	CHECK(request_error == ETIMEDOUT);

	/* Its pages came back only once the controller could not write to them, and the disk was gone by then. */
	CHECK(master_at_end == 0);
	CHECK(revoked_at_end == 1);

	/* The rest is refused, and nothing is told twice. */
	expect_refused();
	expect_patient();
	CHECK(gone_told == 1);
	CHECK(failures_logged == 1);
}

/* A controller that is gone proves nothing, so the request waits, asleep; the disk is told as gone. */
static void
scenario_gone(void)
{
	setup();

	/* The request is still waiting when the limit passes. */
	model.drop = 1;
	model.fate = FATE_GONE;
	at_limit = still_gone;
	(void)request();
	CHECK(!"a request ended without a proof that its pages are safe");
}

/* Looks at the request that waits for a controller that is gone, and ends the scenario. */
static void
still_gone(void)
{
	CHECK(request_ended == 0);
	CHECK(gone_told == 1);
	CHECK(medium.d_media_revoked == 1);

	/* The recovery is tried again, once a timeout, and logged once. */
	CHECK(master_offs >= 3U);
	expect_patient();
	CHECK(failures_logged == 1);

	/* The request's thread never comes back, so the program ends here. */
	printf("%s: PASS\n", scenario_name);
	fflush(NULL);
	_Exit(0);
}

/* A controller that answers again later lets the waiting request go, and its disk stays gone. */
static void
scenario_gone_and_back(void)
{
	int error;

	setup();

	/* The request ends after the controller came back, half way to the limit. */
	model.drop = 1;
	model.fate = FATE_GONE;
	at_limit = model_reset;
	error = request();
	CHECK(error == 0);
	CHECK(request_ended == 1);
	CHECK(request_error == ETIMEDOUT);
	CHECK(ticks - dropped_at >= TEST_LIMIT_TICKS);

	/* The medium cannot be trusted any more. */
	expect_refused();
	CHECK(gone_told == 1);
	CHECK(failures_logged == 1);
}

/* The proof takes the end of the interrupt handler as well as the bus master. */
static void
scenario_busy_handler(void)
{
	int error;

	setup();

	/* The handler ends long after the first recovery failed. */
	model.drop = 1;
	model.fate = FATE_HUNG;
	handler_ends = ticks + 5U * TEST_COMMAND_TICKS;
	controller_state.irq_busy = 1;
	error = request();
	CHECK(error == 0);
	CHECK(request_ended == 1);
	CHECK(handler_ends == 0);
	CHECK(master_at_end == 0);

	/* The waits between the tries were slept through. */
	expect_refused();
	expect_patient();
	CHECK(gone_told == 1);
	CHECK(failures_logged == 1);
}

/* A controller that does not start after a suspend is given up like any other. */
static void
scenario_resume_failed(void)
{
	int error;

	setup();

	/* The controller hangs in the suspend. */
	model.state = FATE_HUNG;
	error = nvme_resume_start(&controller_state);
	CHECK(error != 0);

	/* Its disk is told as gone. */
	expect_refused();
	CHECK(gone_told == 1);
}

/* A controller given up before the driver knows its disk still tells that the disk is gone. */
static void
scenario_unpublished(void)
{
	give_up_in_create = 1;
	setup();
	CHECK(controller_state.namespace_disk == &medium);
	CHECK(gone_told == 1);
	expect_refused();
}

/* Brings the controller and its disk up through the driver's own probe. */
static void
setup(void)
{
	struct nvme_controller *controller;
	unsigned type;
	int error;

	/* Describes the controller the attach found. */
	controller = &controller_state;
	controller->registers = (volatile uint8_t *)registers;
	controller->capability = 63U;
	controller->page_size = 4096U;
	controller->queue_depth = 8U;
	controller->submission_doorbell = DRV_NVME_REG_DOORBELL_BASE;
	controller->completion_doorbell = DRV_NVME_REG_DOORBELL_BASE + 4U;
	controller->io_submission_doorbell = DRV_NVME_REG_DOORBELL_BASE + 8U;
	controller->io_completion_doorbell = DRV_NVME_REG_DOORBELL_BASE + 12U;
	controller->ready_timeout_ms = TEST_READY_TICKS;
	controller->ready_timeout_ticks = TEST_READY_TICKS;
	controller->command_timeout_ticks = TEST_COMMAND_TICKS;
	controller->irq_allocated = 1;
	type = DRV_PCI_IRQ_MSI;
	controller->irq.type = type;
	message_control = NVME_PCI_MSI_ENABLE;

	/* Takes the queues and starts the controller. */
	error = nvme_dma_allocate(controller);
	CHECK(error == 0);
	error = nvme_admin_queue_memory_reset(controller);
	CHECK(error == 0);
	error = nvme_controller_enable(controller);
	CHECK(error == 0);

	/* Reads the namespace and publishes its disk. */
	error = nvme_probe_namespace(controller);
	CHECK(error == 0);

	/* A sound disk takes a request. */
	if (!give_up_in_create) {
		error = request();
		CHECK(error == 0);
		CHECK(request_error == 0);
		CHECK(gone_told == 0);
		master_offs = 0;
	}
}

/* Writes one page of the caller's own memory to the disk and reports what the submission answered. */
static int
request(void)
{
	static uint64_t pages[1];
	struct bio bio;
	int error;

	/* Describes a write whose data is a page the controller reads itself. */
	pages[0] = (uint64_t)(uintptr_t)request_page;
	kern_memset(&bio, 0, sizeof(bio));
	bio.b_op = BIO_WRITE;
	bio.b_disk = &medium;
	bio.b_mapped_block = 8U;
	bio.b_block_count = 8U;
	bio.b_pages = pages;
	bio.b_page_count = 1U;

	/* Runs it to its end. */
	request_ended = 0;
	request_error = 0;
	error = nvme_disk_submit(&medium, &bio);
	CHECK(held == 0);
	return error;
}

/* Checks that the disk refuses every later request at once. */
static void
expect_refused(void)
{
	unsigned index;
	int error;

	/* None of them gets as far as the controller. */
	for (index = 0; index < 3U; index++) {
		error = request();
		CHECK(error == ENXIO);
		CHECK(request_ended == 0);
	}
}

/* Checks that the recovery was not tried more than once in a command's timeout. */
static void
expect_patient(void)
{
	uint64_t timeouts;

	timeouts = (ticks - dropped_at) / TEST_COMMAND_TICKS;
	CHECK(master_offs <= timeouts + 1U);
}

/*
 * The controller's model.
 */

/* Lets time pass, runs the model, and ends the scenario that waits too long. */
static void
time_passes(
	unsigned amount)
{
	void (*look)(void);

	ticks += amount;

	/* The late interrupt handler ends. */
	if (handler_ends != 0 && ticks >= handler_ends) {
		handler_ends = 0;
		controller_state.irq_busy = 0;
	}

	/* The model runs where an interrupt could be taken. */
	if (held != 0 || model_running)
		return;
	model_running = 1;
	model_step();
	model_running = 0;

	/* A request that waits past the limit is the scenario's to judge, once. */
	if (dropped_at != 0 && ticks - dropped_at >= TEST_LIMIT_TICKS) {
		look = at_limit;
		at_limit = NULL;
		if (look != NULL)
			look();

		/* One that nobody expects to wait still, a second limit later, is stuck. */
		CHECK(ticks - dropped_at < 2U * TEST_LIMIT_TICKS || request_ended != 0);
	}
}

/* Does what the controller would have done since the last step. */
static void
model_step(void)
{
	struct drv_nvme_command *command;
	unsigned index;
	int answered;

	/* A controller that is gone answers every read with all ones. */
	if (model.state == FATE_GONE) {
		for (index = 0; index < sizeof(registers) / sizeof(registers[0]); index++)
			registers[index] = UINT32_MAX;
		return;
	}

	/* A hung one does nothing. */
	if (model.state == FATE_HUNG)
		return;

	/* The enable bit off resets it. */
	if ((*model_register(DRV_NVME_REG_CC) & DRV_NVME_CC_ENABLE) == 0) {
		model_reset();
		return;
	}

	/* The enable bit on starts it with the admin queue the registers name. */
	if (!model.enabled) {
		model.enabled = 1;
		model.admin.submission = (void *)(uintptr_t)*(uint64_t *)(void *)model_register(DRV_NVME_REG_ASQ);
		model.admin.completion = (void *)(uintptr_t)*(uint64_t *)(void *)model_register(DRV_NVME_REG_ACQ);
		model.admin.depth = (*model_register(DRV_NVME_REG_AQA) & 0xfffU) + 1U;
		model.admin.phase = 1;
		*model_register(DRV_NVME_REG_CSTS) = DRV_NVME_CSTS_READY;
	}

	/* It reaches the queues only while it may master the bus. */
	if ((command_word & NVME_PCI_COMMAND_MASTER) == 0)
		return;

	/* Runs the admin commands. */
	answered = 0;
	while (model.admin.head != *model_register(DRV_NVME_REG_DOORBELL_BASE)) {
		command = &model.admin.submission[model.admin.head];
		model.admin.head = (model.admin.head + 1U) % model.admin.depth;
		model_admin(command);
		model_answer(&model.admin, 0, (uint16_t)(command->cdw0 >> 16));
		answered = 1;
	}

	/* Runs the I/O commands, and meets its fate at the one it leaves unanswered. */
	while (model.io.depth != 0 && model.io.head != *model_register(DRV_NVME_REG_DOORBELL_BASE + 8U)) {
		command = &model.io.submission[model.io.head];
		model.io.head = (model.io.head + 1U) % model.io.depth;
		if (model.drop != 0) {
			model.drop--;
			model.state = model.fate;
			dropped_at = ticks;
			break;
		}

		/* The write moves the caller's page. */
		CHECK(command->prp1 == (uint64_t)(uintptr_t)request_page);
		model_answer(&model.io, NVME_IO_QUEUE_ID, (uint16_t)(command->cdw0 >> 16));
		answered = 1;
	}

	/* Raises its interrupt for the answers. */
	if (answered && (message_control & NVME_PCI_MSI_ENABLE) != 0)
		(void)nvme_irq(&controller_state);
}

/* Puts the controller back to the state after a reset, answering again whatever it was before. */
static void
model_reset(void)
{
	/* One that was gone also lost its configuration. */
	if (model.state == FATE_GONE) {
		command_word = 0;
		message_control = 0;
		*model_register(DRV_NVME_REG_CC) = 0;
	}

	/* The queues and the status start over. */
	model.state = FATE_SOUND;
	model.enabled = 0;
	kern_memset(&model.admin, 0, sizeof(model.admin));
	kern_memset(&model.io, 0, sizeof(model.io));
	*model_register(DRV_NVME_REG_CSTS) = 0;
	*model_register(DRV_NVME_REG_DOORBELL_BASE) = 0;
	*model_register(DRV_NVME_REG_DOORBELL_BASE + 8U) = 0;
}

/* Does what one admin command asks. */
static void
model_admin(
	struct drv_nvme_command *command)
{
	/* The opcode says which. */
	switch (command->cdw0 & 0xffU) {
	case DRV_NVME_ADMIN_IDENTIFY:
		model_identify(command);
		break;
	case DRV_NVME_ADMIN_SET_FEATURES:
		break;
	case DRV_NVME_ADMIN_CREATE_IO_CQ:
		model.io.completion = (void *)(uintptr_t)command->prp1;
		model.io.phase = 1;
		break;
	case DRV_NVME_ADMIN_CREATE_IO_SQ:
		model.io.submission = (void *)(uintptr_t)command->prp1;
		model.io.depth = (command->cdw10 >> 16) + 1U;
		break;
	default:
		CHECK(!"an admin command the model does not know");
		break;
	}
}

/* Describes the controller, its one namespace, or that namespace's size. */
static void
model_identify(
	struct drv_nvme_command *command)
{
	uint8_t *page;

	page = (uint8_t *)(uintptr_t)command->prp1;

	/* The selector says which page. */
	switch (command->cdw10 & 0xffU) {
	case DRV_NVME_IDENTIFY_CONTROLLER:
		/* Queue entries of 64 and 16 bytes, one namespace. */
		page[512] = 0x66U;
		page[513] = 0x44U;
		page[516] = 1U;
		break;
	case DRV_NVME_IDENTIFY_ACTIVE_LIST:
		page[0] = 1U;
		break;
	case DRV_NVME_IDENTIFY_NAMESPACE:
		/* 65536 blocks of 512 bytes, all of them usable. */
		page[2] = 1U;
		page[10] = 1U;
		page[130] = 9U;
		break;
	default:
		CHECK(!"an identify page the model does not know");
		break;
	}
}

/* Writes the successful completion of one command. */
static void
model_answer(
	struct model_queue *queue,
	unsigned queue_id,
	uint16_t command_id)
{
	struct drv_nvme_completion *entry;

	/* The phase bit, written last, makes the entry new. */
	entry = &queue->completion[queue->tail];
	entry->result = 0;
	entry->reserved = 0;
	entry->submission_head = (uint16_t)queue->head;
	entry->submission_id = (uint16_t)queue_id;
	entry->command_id = command_id;
	entry->status = (uint16_t)queue->phase;

	/* The phase turns over at the end of the queue. */
	queue->tail++;
	if (queue->tail == queue->depth) {
		queue->tail = 0;
		queue->phase ^= 1U;
	}
}

/* Finds one register of the window. */
static uint32_t *
model_register(
	size_t offset)
{
	return &registers[offset / sizeof(uint32_t)];
}

/*
 * The PCI bus: a controller that is gone reads as all ones and takes no write.
 */

int
drv_pci_device_config_read16(
	struct drv_pci_device *device,
	unsigned offset,
	uint16_t *value)
{
	(void)device;
	if (model.state == FATE_GONE)
		*value = UINT16_MAX;
	else if (offset == NVME_PCI_COMMAND)
		*value = command_word;
	else
		*value = message_control;

	return 0;
}

int
drv_pci_device_config_write16(
	struct drv_pci_device *device,
	unsigned offset,
	uint16_t value)
{
	(void)device;
	CHECK(offset == TEST_CAPABILITY + NVME_PCI_MESSAGE_CONTROL);
	if (model.state != FATE_GONE)
		message_control = value;

	return 0;
}

int
drv_pci_device_find_capability(
	struct drv_pci_device *device,
	uint8_t id,
	unsigned *offset)
{
	(void)device;
	CHECK(id == NVME_PCI_MSI_CAPABILITY);
	*offset = TEST_CAPABILITY;
	return model.state == FATE_GONE ? ENOENT : 0;
}

int
drv_pci_device_set_bus_master(
	struct drv_pci_device *device,
	bool on)
{
	(void)device;
	if (!on)
		master_offs++;

	/* A write to a controller that is gone is lost. */
	if (model.state == FATE_GONE)
		return 0;
	command_word &= (uint16_t)~NVME_PCI_COMMAND_MASTER;
	if (on)
		command_word |= NVME_PCI_COMMAND_MASTER;

	return 0;
}

struct drv_dma_device *
drv_pci_device_dma(
	struct drv_pci_device *device)
{
	(void)device;
	return (void *)&model;
}

/*
 * DMA memory: a bus address is the pointer.
 */

int
drv_dma_alloc_coherent(
	struct drv_dma_device *device,
	size_t size,
	size_t alignment,
	struct drv_dma_buffer *buffer)
{
	(void)device;
	size = (size + alignment - 1U) & ~(alignment - 1U);
	buffer->address = aligned_alloc(alignment, size);
	CHECK(buffer->address != NULL);
	buffer->device_address = (uint64_t)(uintptr_t)buffer->address;
	buffer->size = size;
	return 0;
}

int
drv_dma_physical_address(
	struct drv_dma_device *device,
	uint64_t paddr,
	size_t size,
	unsigned device_address_bits,
	uint64_t *bus_address)
{
	(void)device;
	(void)size;
	(void)device_address_bits;
	*bus_address = paddr;
	return 0;
}

int
drv_dma_device_is_coherent(
	const struct drv_dma_device *device)
{
	(void)device;
	return 1;
}

void *
kern_calloc(
	size_t count,
	size_t size)
{
	return calloc(count, size);
}

/*
 * The disk layer.
 */

struct disk *
disk_alloc(void)
{
	return &medium;
}

int
disk_alloc_nvme_name(
	struct disk *disk,
	unsigned controller,
	uint32_t namespace_id)
{
	(void)disk;
	(void)controller;
	(void)namespace_id;
	return 0;
}

void
disk_set_stats_kind(
	struct disk *disk,
	uint32_t kind)
{
	(void)disk;
	(void)kind;
}

int
disk_create(
	struct disk *disk)
{
	(void)disk;

	/* A request of the new disk may already meet a failure that lasts. */
	if (give_up_in_create)
		nvme_io_quarantine(&controller_state, EIO, 0);

	return 0;
}

void
disk_media_gone(
	struct disk *disk)
{
	/* It takes locks of its own and posts events, so no spinlock may be held. */
	CHECK(held == 0);

	/* Without a disk there is nothing to do. */
	if (disk == NULL)
		return;
	CHECK(disk == &medium);
	disk->d_media_revoked = 1;
	gone_told++;
}

void
bio_complete(
	struct bio *bio,
	int error,
	size_t transferred)
{
	(void)bio;
	(void)transferred;
	request_ended++;
	request_error = error;
	master_at_end = (command_word & NVME_PCI_COMMAND_MASTER) != 0;
	revoked_at_end = medium.d_media_revoked != 0;
}

/*
 * The rest of the kernel, for the one thread that runs here.
 */

unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	(void)lock;
	held++;
	return 0;
}

void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long enabled)
{
	(void)lock;
	(void)enabled;
	CHECK(held > 0);
	held--;
}

void
waitq_init(
	struct wait_queue *queue,
	const char *name)
{
	queue->name = name;
}

uint64_t
waitq_sequence(
	const struct wait_queue *queue)
{
	return queue->sequence;
}

/* Sleeps until a wake or the deadline, with the condition lock let go. */
int
waitq_sleep(
	struct wait_queue *queue,
	struct spinlock *condition_lock,
	uint64_t observed,
	uint64_t deadline,
	unsigned flags)
{
	int error;

	(void)condition_lock;
	(void)flags;
	CHECK(held == 1);
	held--;

	/* Time passes until something ends the sleep. */
	error = 0;
	while (queue->sequence == observed) {
		if (deadline != 0 && ticks >= deadline) {
			error = ETIMEDOUT;
			break;
		}

		time_passes(1);
	}

	held++;
	return error;
}

void
waitq_wake_all(
	struct wait_queue *queue)
{
	queue->sequence++;
}

int
kern_thread_in_idle(void)
{
	return 0;
}

void
kern_thread_yield(void)
{
	time_passes(1);
}

uint64_t
clock_ticks(void)
{
	time_passes(1);
	return ticks;
}

/* A tick is a millisecond here. */
uint64_t
kern_ms_to_ticks(
	uint64_t milliseconds)
{
	return milliseconds;
}

uint64_t
kern_ticks_to_ms(
	uint64_t amount)
{
	return amount;
}

bool
kern_rtc_read_counter(
	uint64_t *counter,
	uint64_t *frequency_hz)
{
	(void)counter;
	(void)frequency_hz;
	return false;
}

void *
kern_boot_handoff(
	const char *name)
{
	(void)name;
	return NULL;
}

void
kern_compiler_barrier(void)
{
}

void
kern_io_barrier(void)
{
}

void
kern_io_read_barrier(void)
{
}

void
kern_io_write_barrier(void)
{
}

void
kern_logf(
	const char *format,
	...)
{
	if (strstr(format, "I/O recovery failed") != NULL)
		failures_logged++;
}
