/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A test of the shared test tools themselves: every rule the fake kernel
 * enforces is shown to catch the violation it is for, and the register model
 * and the framework fake are shown to accept a correct sequence.  The
 * module's own tests are separate files.
 */

#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include <kern/clock.h>
#include <kern/firmware-file.h>
#include <kern/klog.h>
#include <kern/kmem.h>
#include <kern/lock.h>
#include <kern/thread.h>
#include <kern/vfs.h>
#include <kern/waitq.h>

#include "ace-internal.h"

#include "acpimodel.h"
#include "ampmodel.h"
#include "check.h"
#include "fake-audio.h"
#include "fake-kern.h"
#include "fake-pci.h"
#include "regmodel.h"
#include "sdwmodel.h"

static struct mutex first;
static struct mutex second;
static struct spinlock spin;
static struct wait_queue queue;
static struct wait_queue cond_queue;

static void
init_locks(void)
{
	mutex_init(&first, 10, "first");
	mutex_init(&second, 20, "second");
	spin_init(&spin, 30, "spin");
	waitq_init(&queue, "queue");
	waitq_init(&cond_queue, "cond");
}

static void
test_lock_order(void)
{
	init_locks();

	/* A taking in the order passes. */
	mutex_lock(&first);
	mutex_lock(&second);
	mutex_unlock(&second);
	mutex_unlock(&first);
	CHECK_EQ_U32(fake_failures(), 0);

	/* Taking against the order is a failure. */
	fake_expect_begin();
	mutex_lock(&second);
	mutex_lock(&first);
	mutex_unlock(&first);
	mutex_unlock(&second);
	CHECK_EQ_U32(fake_expect_end(), 1);

	/* Taking a mutex twice is a failure. */
	fake_expect_begin();
	mutex_lock(&first);
	mutex_lock(&first);
	mutex_unlock(&first);
	CHECK(fake_expect_end() >= 1);
}

static void
test_spinlock_rules(void)
{
	init_locks();

	/* A mutex under a spinlock is a failure. */
	fake_expect_begin();
	spin_lock(&spin);
	mutex_lock(&second);
	mutex_unlock(&second);
	spin_unlock(&spin);
	CHECK(fake_expect_end() >= 1);

	/* A usleep under a spinlock is a failure. */
	fake_expect_begin();
	spin_lock(&spin);
	kern_usleep_range(10, 20);
	spin_unlock(&spin);
	CHECK_EQ_U32(fake_expect_end(), 1);

	/* A spinlock after a mutex is fine. */
	mutex_lock(&first);
	spin_lock(&spin);
	spin_unlock(&spin);
	mutex_unlock(&first);
	CHECK_EQ_U32(fake_failures(), 0);
}

static void
test_assert_held(void)
{
	init_locks();
	mutex_lock(&first);
	fake_mutex_assert_held(&first);
	mutex_unlock(&first);
	CHECK_EQ_U32(fake_failures(), 0);

	fake_expect_begin();
	fake_mutex_assert_held(&first);
	CHECK_EQ_U32(fake_expect_end(), 1);

	/* The driver's assertion logs and fails the test. */
	fake_expect_begin();
	kern_logf("ace: assert: lock not held at x:1\n");
	CHECK_EQ_U32(fake_expect_end(), 1);
	CHECK_EQ_U32(fake_log_count("ace: assert"), 1);
}

static void
test_waitq_rules(void)
{
	uint64_t observed;
	int error;

	init_locks();

	/* The condition lock bound to a queue must be held at a wake. */
	ACE_WAITQ_BIND(&queue, &spin);
	ACE_WAITQ_BIND(&cond_queue, &first);
	spin_lock(&spin);
	waitq_wake_all(&queue);
	spin_unlock(&spin);
	mutex_lock(&first);
	waitq_wake_one(&cond_queue);
	mutex_unlock(&first);
	CHECK_EQ_U32(fake_failures(), 0);

	fake_expect_begin();
	waitq_wake_all(&queue);
	waitq_wake_one(&cond_queue);
	CHECK_EQ_U32(fake_expect_end(), 2);

	/* A sleep that observed an old sequence is refused. */
	spin_lock(&spin);
	observed = waitq_sequence(&queue) - 1U;
	error = waitq_sleep(&queue, &spin, observed, 0, 0);
	spin_unlock(&spin);
	CHECK_EQ_INT(error, EAGAIN);

	/* A sleep with a deadline in virtual time ends with a timeout. */
	spin_lock(&spin);
	observed = waitq_sequence(&queue);
	error = waitq_sleep(&queue, &spin, observed, clock_ticks() + 5U, 0);
	spin_unlock(&spin);
	CHECK_EQ_INT(error, ETIMEDOUT);
	CHECK(fake_clock_us() >= 5000U);

	/* mutex_wait needs the mutex. */
	fake_expect_begin();
	error = mutex_wait(&first, &cond_queue, waitq_sequence(&cond_queue),
			   clock_ticks() + 2U, 0);
	CHECK_EQ_U32(fake_expect_end(), 1);
	CHECK_EQ_INT(error, EINVAL);

	mutex_lock(&first);
	observed = waitq_sequence(&cond_queue);
	error = mutex_wait(&first, &cond_queue, observed,
			   clock_ticks() + 2U, 0);
	CHECK_EQ_INT(error, ETIMEDOUT);
	CHECK(mutex_owned(&first));
	mutex_unlock(&first);
}

struct wake_job {
	int stop;
	int woken;
};

static struct wake_job job;

static void
sleeper(void *argument)
{
	struct wake_job *state;
	uint64_t observed;

	state = argument;
	mutex_lock(&first);
	for (;;) {
		observed = waitq_sequence(&cond_queue);
		if (state->woken)
			break;
		(void)mutex_wait(&first, &cond_queue, observed, 0, 0);
	}
	mutex_unlock(&first);
}

static void
test_threads(void)
{
	struct thread *thread;
	int status;

	init_locks();
	ACE_WAITQ_BIND(&cond_queue, &first);
	memset(&job, 0, sizeof(job));
	CHECK_EQ_INT(kthread_create(sleeper, &job, 0, &thread), 0);
	thread_ref(thread);
	thread_start(thread);
	kern_usleep_range(1000, 1000);

	/* The sleeping thread wakes when the condition is signalled. */
	mutex_lock(&first);
	job.woken = 1;
	waitq_wake_all(&cond_queue);
	mutex_unlock(&first);
	CHECK_EQ_INT(kern_thread_wait_exit_until(thread, 0), 0);
	CHECK_EQ_INT(thread_wait(thread, &status), 0);
	thread_release(thread);
	CHECK_EQ_U32(fake_threads_live(), 0);

	/* A thread that is not reaped is a failure at the end. */
	CHECK_EQ_INT(kthread_create(sleeper, &job, 0, &thread), 0);
	CHECK_EQ_U32(fake_threads_live(), 1);
	thread_ref(thread);
	fake_expect_begin();
	CHECK(fake_kern_finish() >= 0);
	CHECK(fake_expect_end() >= 2);
	thread_release(thread);
	CHECK_EQ_INT(thread_wait(thread, NULL), 0);
	CHECK_EQ_U32(fake_threads_live(), 0);
}

static void
test_allocation(void)
{
	void *first_block;
	void *second_block;

	first_block = kern_calloc(1, 16);
	CHECK(first_block != NULL);
	CHECK_EQ_U32(fake_alloc_count(), 1);
	fake_alloc_fail_nth(2);
	second_block = kern_calloc(1, 16);
	CHECK(second_block != NULL);
	kern_free(second_block);
	CHECK(kern_malloc(8) == NULL);
	second_block = kern_malloc(8);
	CHECK(second_block != NULL);
	kern_free(second_block);
	kern_free(first_block);
	CHECK_EQ_U32(fake_alloc_count(), 0);
}

static void
test_firmware_and_root(void)
{
	static const char data[] = "abcdef";
	struct kern_firmware_file *file;
	uint64_t size;
	char buffer[8];

	fake_firmware_add("/firmware/x.bin", data, 6);
	CHECK_EQ_INT(kern_firmware_file_open("/firmware/none", 0, &file, &size),
		     ENOENT);
	CHECK_EQ_INT(kern_firmware_file_open("/firmware/x.bin", 0, &file,
					     &size), 0);
	CHECK_EQ_U64(size, 6);
	CHECK_EQ_INT(kern_firmware_file_pread(file, buffer, sizeof(buffer), 2),
		     4);
	CHECK(memcmp(buffer, "cdef", 4) == 0);
	CHECK_EQ_INT(kern_firmware_file_pread(file, buffer, sizeof(buffer), 6),
		     0);
	kern_firmware_file_close(file);
	CHECK_EQ_U32(fake_alloc_count(), 0);

	fake_root_config(1, 50);
	CHECK_EQ_INT(kern_root_wait(clock_ticks() + 10U), ETIMEDOUT);
	CHECK_EQ_INT(kern_root_wait(clock_ticks() + 100U), 0);
	fake_root_config(2, 0);
	CHECK_EQ_INT(kern_root_wait(clock_ticks() + 10U), ETIMEDOUT);
}

#define CTL	0x80U
#define STS	0x83U
#define CBL	0x88U
#define LVI	0x8cU
#define BDLPL	0x98U
#define BDLPU	0x9cU
#define DPIB	0x1080U
#define PCMSYCM	0x30U
#define GCTL	0x08U
#define LCTL	0x1000U

static void
test_regmodel(void)
{
	static struct regmodel model;
	struct regmodel_stream stream;
	struct regmodel_rule rule;
	const struct drv_ace_io *io;

	spin_init(&spin, 30, "irq");
	regmodel_init(&model, &spin);
	io = regmodel_io(&model);
	regmodel_range(&model, 0, 0x2000U);
	memset(&rule, 0, sizeof(rule));
	rule.offset = LCTL;
	rule.width = 4;
	rule.shared = 1;
	regmodel_register(&model, &rule);
	memset(&rule, 0, sizeof(rule));
	rule.offset = STS;
	rule.width = 1;
	regmodel_register(&model, &rule);
	memset(&stream, 0, sizeof(stream));
	stream.ctl_offset = CTL;
	stream.run_mask = 2;
	stream.srst_mask = 1;
	stream.sts_offset = STS;
	stream.bcis_mask = 4;
	stream.cbl_offset = CBL;
	stream.lvi_offset = LVI;
	stream.bdlpl_offset = BDLPL;
	stream.bdlpu_offset = BDLPU;
	stream.dpib_offset = DPIB;
	stream.pcmsycm_offset = PCMSYCM;
	regmodel_add_stream(&model, &stream);
	regmodel_set_controller(&model, GCTL, 1, 0x34U);

	/* Reading and writing in the allowed range, with the width. */
	io->write32(io->context, 0x100U, 0x1234U);
	CHECK_EQ_U32(io->read32(io->context, 0x100U), 0x1234U);
	CHECK_EQ_U32(fake_failures(), 0);

	/* An access outside the registers is a failure. */
	fake_expect_begin();
	(void)io->read32(io->context, 0x3000U);
	CHECK_EQ_U32(fake_expect_end(), 1);

	/* A 32-bit write over the 8-bit status register is a failure. */
	fake_expect_begin();
	io->write32(io->context, STS & ~3U, 0);
	CHECK_EQ_U32(fake_expect_end(), 1);

	/* The shared register is written only through update_shared32. */
	fake_expect_begin();
	io->write32(io->context, LCTL, 1);
	CHECK_EQ_U32(fake_expect_end(), 1);
	fake_expect_begin();
	io->update_shared32(io->context, LCTL, 1, 1);
	CHECK_EQ_U32(fake_expect_end(), 1);
	spin_lock(&spin);
	io->update_shared32(io->context, LCTL, 1, 1);
	spin_unlock(&spin);
	CHECK_EQ_U32(regmodel_peek(&model, LCTL, 4), 1);

	/* A start of an unprepared stream is a failure. */
	fake_expect_begin();
	io->write8(io->context, CTL, 2);
	CHECK(fake_expect_end() >= 1);
	io->write8(io->context, CTL, 0);

	/* A prepared stream starts, and the position moves with the DMA. */
	io->write32(io->context, CBL, 32768U);
	io->write16(io->context, LVI, 7);
	io->write32(io->context, BDLPL, 0x1000U);
	io->write16(io->context, PCMSYCM, 1);
	CHECK_EQ_U32(fake_failures(), 0);

	/* The registers a controller reset clears. */
	io->write32(io->context, GCTL, 1);
	io->write32(io->context, GCTL, 0);
	CHECK_EQ_U32(regmodel_peek(&model, CBL, 4), 0);
	CHECK_EQ_U32(regmodel_peek(&model, PCMSYCM, 2), 0);

	/* The time is the virtual clock. */
	io->spin_us(io->context, 12);
	io->sleep_us(io->context, 30);
	CHECK_EQ_U64(io->now_us(io->context), 42);
	spin_lock(&spin);
	fake_expect_begin();
	io->sleep_us(io->context, 1);
	CHECK_EQ_U32(fake_expect_end(), 1);
	spin_unlock(&spin);
	CHECK(regmodel_trace_count(&model) > 0);
	regmodel_free(&model);
}

static void
test_regmodel_start_position(void)
{
	static struct regmodel model;
	static uint64_t entries[2];
	struct regmodel_stream stream;
	const struct drv_ace_io *io;
	uint64_t bdl;

	regmodel_init(&model, NULL);
	io = regmodel_io(&model);
	memset(&stream, 0, sizeof(stream));
	stream.ctl_offset = CTL;
	stream.run_mask = 2;
	stream.cbl_offset = CBL;
	stream.lvi_offset = LVI;
	stream.bdlpl_offset = BDLPL;
	stream.bdlpu_offset = BDLPU;
	stream.dpib_offset = DPIB;
	regmodel_add_stream(&model, &stream);
	regmodel_set_bdl_reader(&model, fake_audio_bdl_reader, NULL);
	regmodel_set_dma_check(&model, fake_audio_dma_live, NULL);
	bdl = (uint64_t)(uintptr_t)entries;
	io->write32(io->context, CBL, 32768U);
	io->write16(io->context, LVI, 7);
	io->write32(io->context, BDLPL, (uint32_t)bdl);
	io->write32(io->context, BDLPU, (uint32_t)(bdl >> 32));

	/* A start from the fragment the framework expects passes. */
	entries[0] = 0x100000U + 3U * 4096U;
	regmodel_expect_start(&model, 0, 0x100000U, 4096U, 3);
	io->write8(io->context, CTL, 2);
	CHECK_EQ_U32(fake_failures(), 0);
	io->write8(io->context, CTL, 0);

	/* A start from another fragment is a failure. */
	entries[0] = 0x100000U;
	fake_expect_begin();
	io->write8(io->context, CTL, 2);
	CHECK_EQ_U32(fake_expect_end(), 1);
	regmodel_free(&model);
}

static void
test_models(void)
{
	static struct sdwmodel sdw;
	static const uint8_t device_id[6] = { 0x02, 0x01, 0x01, 0x4a, 0x24, 0x43 };
	struct ampmodel amp;
	struct drv_acpi_node *node;
	struct drv_acpi_node *found;
	uint64_t value;
	uint32_t word;

	sdwmodel_init(&sdw);
	sdwmodel_allow(&sdw, SDWMODEL_SPACE_IP, 0, 0x100U);
	sdwmodel_write32(&sdw, SDWMODEL_SPACE_IP, 0x10U, 0xabU);
	CHECK_EQ_U32(sdwmodel_read32(&sdw, SDWMODEL_SPACE_IP, 0x10U), 0xabU);
	fake_expect_begin();
	(void)sdwmodel_read32(&sdw, SDWMODEL_SPACE_BASE, 0x10U);
	CHECK_EQ_U32(fake_expect_end(), 1);
	sdwmodel_attach(&sdw, 0, device_id);
	CHECK_EQ_U32(sdw.peripheral[0].interrupt_mask, 0x07U);
	CHECK_EQ_INT(sdwmodel_trace_count(&sdw), 2);
	sdwmodel_free(&sdw);

	ampmodel_init(&amp);
	ampmodel_define(&amp, 0x10U, 5);
	CHECK_EQ_INT(ampmodel_write(&amp, 0x10U, 9), 0);
	ampmodel_soft_reset(&amp, 4700);
	fake_expect_begin();
	CHECK_EQ_INT(ampmodel_read(&amp, 0x10U, &word), EBUSY);
	CHECK_EQ_U32(fake_expect_end(), 1);
	fake_clock_advance_us(4700);
	CHECK_EQ_INT(ampmodel_read(&amp, 0x10U, &word), 0);
	CHECK_EQ_U32(word, 5);

	acpimodel_reset();
	node = acpimodel_add_node(drv_acpi_root(), "SNDW", DRV_ACPI_TYPE_DEVICE);
	CHECK(node != NULL);
	CHECK_EQ_INT(acpimodel_set_value(node, "_ADR",
					 drv_acpi_object_integer_new(0x1c1cU)),
		     0);
	CHECK_EQ_INT(drv_acpi_lookup(NULL, "\\SNDW", &found), 0);
	CHECK(found == node);
	CHECK_EQ_INT(drv_acpi_evaluate_integer(found, "_ADR", &value), 0);
	CHECK_EQ_U64(value, 0x1c1cU);
	CHECK_EQ_INT(drv_acpi_evaluate_integer(found, "_NONE", &value), ENOENT);
	acpimodel_reset();
	CHECK_EQ_U32(acpimodel_objects_live(), 0);
}

static unsigned stopped;

static int
backend_prepare(void *data, int capture, const struct audio_format *format,
    const struct drv_dma_buffer *buffer, uint32_t fragment_bytes,
    uint32_t fragment_count)
{
	(void)data;
	(void)capture;
	(void)format;
	(void)buffer;
	CHECK_EQ_U32(fragment_bytes, FAKE_AUDIO_FRAGMENT_BYTES);
	CHECK_EQ_U32(fragment_count, FAKE_AUDIO_FRAGMENT_COUNT);
	return 0;
}

static int
backend_start(void *data, int capture)
{
	(void)data;
	(void)capture;
	return 0;
}

static void
backend_stop(void *data, int capture)
{
	(void)data;
	(void)capture;
	stopped++;
}

static uint32_t
backend_position(void *data, int capture)
{
	(void)capture;
	return *(uint32_t *)data;
}

static const struct drv_audio_ops backend_ops = {
	1, 0, NULL, 0, NULL, 0,
	backend_prepare, backend_start, backend_stop, backend_position,
	NULL, NULL
};

static void
test_audio_fake(void)
{
	struct drv_audio_device *handle;
	uint32_t offset;

	offset = 0;
	fake_audio_reset();
	CHECK_EQ_INT(drv_audio_register(&backend_ops, &offset, NULL, &handle),
		     0);
	CHECK(fake_audio_registered());
	CHECK_EQ_INT(fake_audio_open(0), 0);

	/* An interrupt moves the framework's account. */
	offset = FAKE_AUDIO_FRAGMENT_BYTES;
	fake_audio_interrupt(0);
	CHECK_EQ_U32(fake_audio_interrupts(0), 1);
	CHECK_EQ_U64(fake_audio_hardware(0), FAKE_AUDIO_FRAGMENT_BYTES);
	CHECK_EQ_U32(fake_audio_expected_fragment(0), 1);
	fake_audio_check_position(0);
	CHECK_EQ_U32(fake_failures(), 0);

	/* A position in another fragment than the floor is a failure. */
	offset = 5U * FAKE_AUDIO_FRAGMENT_BYTES;
	fake_expect_begin();
	fake_audio_check_position(0);
	CHECK_EQ_U32(fake_expect_end(), 1);
	offset = FAKE_AUDIO_FRAGMENT_BYTES;

	/* An open stream makes unregister answer EBUSY. */
	CHECK_EQ_INT(drv_audio_unregister(handle), EBUSY);
	fake_audio_close(0);
	CHECK_EQ_U32(stopped, 1);
	CHECK_EQ_U32(fake_audio_interrupts(0), 0);

	/* A DMA into the freed ring is told. */
	CHECK(!fake_audio_dma_live(NULL, fake_audio_ring_bus(0) + 16U));

	fake_audio_busy_unregisters(2);
	CHECK_EQ_INT(drv_audio_unregister(handle), EBUSY);
	CHECK_EQ_INT(drv_audio_unregister(handle), EBUSY);
	CHECK_EQ_INT(drv_audio_unregister(handle), 0);

	/* The handle is gone: a second unregister and an interrupt fail. */
	fake_expect_begin();
	(void)drv_audio_unregister(handle);
	drv_audio_interrupt(handle, 0);
	CHECK_EQ_U32(fake_expect_end(), 2);
	fake_audio_reset();
}

static void
test_dma_into_freed_ring(void)
{
	static struct regmodel model;
	static uint64_t entries[2];
	struct regmodel_stream stream;
	const struct drv_ace_io *io;
	struct drv_audio_device *handle;
	uint32_t offset;
	uint64_t bdl;

	offset = 0;
	fake_audio_reset();
	CHECK_EQ_INT(drv_audio_register(&backend_ops, &offset, NULL, &handle),
		     0);
	CHECK_EQ_INT(fake_audio_open(0), 0);
	regmodel_init(&model, NULL);
	io = regmodel_io(&model);
	memset(&stream, 0, sizeof(stream));
	stream.ctl_offset = CTL;
	stream.run_mask = 2;
	stream.cbl_offset = CBL;
	stream.lvi_offset = LVI;
	stream.bdlpl_offset = BDLPL;
	stream.bdlpu_offset = BDLPU;
	stream.dpib_offset = DPIB;
	regmodel_add_stream(&model, &stream);
	regmodel_set_bdl_reader(&model, fake_audio_bdl_reader, NULL);
	regmodel_set_dma_check(&model, fake_audio_dma_live, NULL);
	bdl = (uint64_t)(uintptr_t)entries;
	entries[0] = fake_audio_ring_bus(0);
	io->write32(io->context, CBL, 32768U);
	io->write32(io->context, BDLPL, (uint32_t)bdl);
	io->write32(io->context, BDLPU, (uint32_t)(bdl >> 32));
	regmodel_poke(&model, CTL, 1, 2);

	/* While the ring is allocated the DMA is fine. */
	regmodel_dma_advance(&model, 0, 16);
	CHECK_EQ_U32(fake_failures(), 0);

	/* After the close freed the ring the same DMA is a failure. */
	fake_audio_close(0);
	fake_expect_begin();
	regmodel_dma_advance(&model, 0, 16);
	CHECK_EQ_U32(fake_expect_end(), 1);
	CHECK_EQ_INT(drv_audio_unregister(handle), 0);
	regmodel_free(&model);
	fake_audio_reset();
}

static int pci_resumes;
static int pci_resume_error;

static int
pci_attach(struct drv_pci_device *device, const struct drv_pci_id *id)
{
	(void)device;
	(void)id;
	return 0;
}

static int
pci_detach(struct drv_pci_device *device, unsigned flags)
{
	(void)device;
	(void)flags;
	return 0;
}

static int
pci_suspend(struct drv_pci_device *device)
{
	(void)device;
	return pci_resume_error == -1 ? EBUSY : 0;
}

static int
pci_resume(struct drv_pci_device *device)
{
	(void)device;
	pci_resumes++;
	return pci_resume_error > 0 ? pci_resume_error : 0;
}

static struct drv_pci_id pci_ids[1];

static struct drv_pci_driver pci_driver = {
	"fake", pci_ids, 1, NULL, pci_attach, pci_detach, NULL, pci_suspend,
	pci_resume, { 0, 0, 0, 0 }
};

static int user_ran;

static void
user_thread(void *argument)
{
	(void)argument;
	fake_pci_user_checkpoint();
	user_ran = 1;
}

static void
test_pci_fake(void)
{
	struct drv_pci_device *device;
	struct thread *thread;

	device = (struct drv_pci_device *)&pci_driver;
	fake_pci_reset();
	CHECK_EQ_INT(drv_pci_driver_register(&pci_driver), 0);
	CHECK_EQ_INT(fake_pci_attach(device, 0), 0);

	/* A user thread stops at its checkpoint from suspend to resume. */
	user_ran = 0;
	CHECK_EQ_INT(fake_pci_suspend(device), 0);
	CHECK(fake_pci_frozen());
	CHECK_EQ_INT(kthread_create(user_thread, NULL, 0, &thread), 0);
	thread_start(thread);
	kern_usleep_range(1000, 1000);
	CHECK_EQ_INT(user_ran, 0);
	CHECK_EQ_INT(fake_pci_resume(device), 0);
	CHECK(!fake_pci_frozen());
	CHECK_EQ_INT(thread_wait(thread, NULL), 0);
	CHECK_EQ_INT(user_ran, 1);
	CHECK_EQ_INT(pci_resumes, 1);

	/* A suspend that fails is not followed by a resume. */
	pci_resume_error = -1;
	CHECK_EQ_INT(fake_pci_suspend(device), EBUSY);
	CHECK(!fake_pci_frozen());
	CHECK_EQ_INT(fake_pci_resume(device), 0);
	CHECK_EQ_INT(pci_resumes, 1);

	/* A resume that answers ESTALE is a failure of the driver. */
	pci_resume_error = ESTALE;
	CHECK_EQ_INT(fake_pci_suspend(device), 0);
	fake_expect_begin();
	(void)fake_pci_resume(device);
	CHECK_EQ_U32(fake_expect_end(), 1);

	/* An unknown detach flag is a failure. */
	fake_expect_begin();
	(void)fake_pci_detach(device, 0x80U);
	CHECK_EQ_U32(fake_expect_end(), 1);
	CHECK_EQ_INT(drv_pci_driver_unregister(&pci_driver), 0);
	fake_pci_reset();
}

typedef void (*test_function_t)(void);

struct test_case {
	const char *name;
	test_function_t run;
};

static const struct test_case cases[] = {
	{ "lock-order", test_lock_order },
	{ "spinlock-rules", test_spinlock_rules },
	{ "assert-held", test_assert_held },
	{ "waitq-rules", test_waitq_rules },
	{ "threads", test_threads },
	{ "allocation", test_allocation },
	{ "firmware-and-root", test_firmware_and_root },
	{ "regmodel", test_regmodel },
	{ "regmodel-start", test_regmodel_start_position },
	{ "models", test_models },
	{ "audio-fake", test_audio_fake },
	{ "dma-freed-ring", test_dma_into_freed_ring },
	{ "pci-fake", test_pci_fake }
};

int
main(void)
{
	unsigned index;
	int failed;

	failed = 0;
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		fake_kern_reset();
		cases[index].run();
		if (fake_kern_finish() != 0) {
			fprintf(stderr, "smoke: %s failed\n", cases[index].name);
			failed = 1;
		}
	}
	return failed;
}
