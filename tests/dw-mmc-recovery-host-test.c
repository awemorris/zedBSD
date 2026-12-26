/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for dw-mmc transfer recovery when CMD12 overwrites last_status
 * after a data signal error.
 */

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/drivers/mmc/dw-mmc.c"

static uint8_t fake_regs[0x400];
static uint32_t fake_raw_status;
static uint32_t fake_response0;
static unsigned fake_crc_errors;
static unsigned fake_cmd12_timeouts;
static unsigned fake_cmd12_count;
static unsigned fake_read_count;
static uint64_t fake_ticks;
static unsigned failures;

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			fprintf(stderr, "FAIL %s:%d: %s\n",		\
			    __FILE__, __LINE__, #condition);		\
			failures++;					\
		}							\
	} while (0)

static void
reg_put32(
	size_t offset,
	uint32_t value)
{
	memcpy(fake_regs + offset, &value, sizeof(value));
}

static uint32_t
reg_get32(
	size_t offset)
{
	uint32_t value;

	memcpy(&value, fake_regs + offset, sizeof(value));
	return value;
}

uint32_t
kern_mmio_read32(
	const volatile void *address)
{
	size_t offset;

	offset = (size_t)((const uint8_t *)address - fake_regs);
	if (offset == DW_MMC_RAW_STATUS)
		return fake_raw_status;
	if (offset == DW_MMC_RESPONSE0)
		return fake_response0;
	if (offset == DW_MMC_STATUS)
		return 1U << DW_MMC_STATUS_FIFO_COUNT_SHIFT;
	if (offset == DW_MMC_COMMAND)
		return reg_get32(offset) & ~DW_MMC_COMMAND_START;
	if (offset == DW_MMC_CONTROL)
		return 0U;
	return reg_get32(offset);
}

void
kern_mmio_write32(
	volatile void *address,
	uint32_t value)
{
	size_t offset;
	uint32_t index;

	offset = (size_t)((uint8_t *)address - fake_regs);
	if (offset == DW_MMC_RAW_STATUS) {
		fake_raw_status &= ~value;
		return;
	}
	reg_put32(offset, value);

	if (offset != DW_MMC_COMMAND || (value & DW_MMC_COMMAND_START) == 0U)
		return;

	if ((value & DW_MMC_COMMAND_CLOCK_ONLY) != 0U) {
		reg_put32(DW_MMC_COMMAND, value & ~DW_MMC_COMMAND_START);
		return;
	}

	index = value & 0x3fU;
	if (index == SD_READ_SINGLE || index == SD_READ_MULTIPLE) {
		fake_read_count++;
		if (fake_crc_errors > 0U) {
			fake_crc_errors--;
			fake_response0 = SD_CARD_READY_FOR_DATA;
			fake_raw_status = DW_MMC_STATUS_COMMAND_DONE | DW_MMC_STATUS_DATA_CRC;
		} else {
			fake_response0 = SD_CARD_READY_FOR_DATA;
			fake_raw_status = DW_MMC_STATUS_COMMAND_DONE | DW_MMC_STATUS_DATA_OVER;
		}
	} else if (index == SD_STOP_TRANSMISSION) {
		fake_cmd12_count++;
		if (fake_cmd12_timeouts > 0U) {
			fake_cmd12_timeouts--;
			fake_response0 = 0U;
			fake_raw_status = DW_MMC_STATUS_RESPONSE_TIMEOUT;
		} else {
			fake_response0 = SD_CARD_READY_FOR_DATA;
			fake_raw_status = DW_MMC_STATUS_COMMAND_DONE;
		}
	} else if (index == SD_SEND_STATUS) {
		fake_response0 = SD_CARD_READY_FOR_DATA | (4U << 9);
		fake_raw_status = DW_MMC_STATUS_COMMAND_DONE;
	} else {
		fake_response0 = SD_CARD_READY_FOR_DATA;
		fake_raw_status = DW_MMC_STATUS_COMMAND_DONE;
	}

	reg_put32(DW_MMC_COMMAND, value & ~DW_MMC_COMMAND_START);
}

uint64_t
kern_mmio_read64(
	const volatile void *address)
{
	(void)address;
	return 0ULL;
}

void
kern_mmio_write64(
	volatile void *address,
	uint64_t value)
{
	(void)address;
	(void)value;
}

void
kern_mmio_barrier(
	void)
{
}

void
kern_mmio_read_barrier(
	void)
{
}

void
kern_mmio_write_barrier(
	void)
{
}

uint64_t
kern_clock_ticks(
	void)
{
	fake_ticks++;
	return fake_ticks;
}

uint64_t
kern_ms_to_ticks(
	uint64_t ms)
{
	return ms == 0ULL ? 1ULL : ms;
}

void
kern_delay_us(
	uint64_t us)
{
	(void)us;
}

void
kern_thread_sleep_ticks(
	uint64_t ticks)
{
	fake_ticks += ticks;
}

bool
kern_rtc_read_counter(
	uint64_t *value,
	uint64_t *frequency)
{
	*value = ++fake_ticks;
	*frequency = 1000000ULL;
	return true;
}

void
kern_preempt_disable(
	void)
{
}

void
kern_preempt_enable(
	void)
{
}

void
kern_usleep_range(
	unsigned min_us,
	unsigned max_us)
{
	(void)min_us;
	(void)max_us;
}

int
drv_dma_device_create(
	const struct drv_dma_constraints *constraints,
	struct drv_dma_device **device)
{
	(void)constraints;
	*device = NULL;
	return ENOMEM;
}

int
drv_dma_device_destroy(
	struct drv_dma_device *device)
{
	(void)device;
	return 0;
}

struct disk *
disk_alloc(
	void)
{
	return NULL;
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
	return 0;
}

int
disk_destroy(
	struct disk *disk)
{
	(void)disk;
	return 0;
}

void
kern_logf(
	const char *format,
	...)
{
	(void)format;
}

int
mutex_init(
	struct mutex *lock,
	enum lock_rank rank,
	const char *name)
{
	(void)lock;
	(void)rank;
	(void)name;
	return 0;
}

void
mutex_lock(
	struct mutex *lock)
{
	(void)lock;
}

void
mutex_unlock(
	struct mutex *lock)
{
	(void)lock;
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
	return 0UL;
}

void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long irq)
{
	(void)lock;
	(void)irq;
}

void
waitq_init(
	struct wait_queue *queue,
	const char *name)
{
	(void)queue;
	(void)name;
}

void
waitq_wake_all(
	struct wait_queue *queue)
{
	(void)queue;
}

int
waitq_sleep_timeout(
	struct wait_queue *queue,
	struct spinlock *lock,
	unsigned long irq,
	uint64_t ticks)
{
	(void)queue;
	(void)lock;
	(void)irq;
	(void)ticks;
	return 0;
}

int
drv_dma_alloc_coherent(
	struct drv_dma_device *device,
	size_t size,
	size_t align,
	struct drv_dma_buffer *buffer)
{
	(void)device;
	(void)size;
	(void)align;
	(void)buffer;
	return ENOMEM;
}

void
drv_dma_free_coherent(
	struct drv_dma_device *device,
	struct drv_dma_buffer *buffer)
{
	(void)device;
	(void)buffer;
}

void
drv_dma_sync_for_device(
	struct drv_dma_device *device,
	struct drv_dma_mapping *mapping)
{
	(void)device;
	(void)mapping;
}

void
drv_dma_sync_for_cpu(
	struct drv_dma_device *device,
	struct drv_dma_mapping *mapping)
{
	(void)device;
	(void)mapping;
}

int
disk_register_driver(
	const char *name,
	uint32_t block_size,
	uint64_t block_count,
	uint32_t flags,
	const struct disk_ops *ops,
	void *private_data,
	struct disk **disk_out)
{
	(void)name;
	(void)block_size;
	(void)block_count;
	(void)flags;
	(void)ops;
	(void)private_data;
	(void)disk_out;
	return 0;
}

void
disk_set_max_transfer_blocks(
	struct disk *disk,
	uint32_t blocks)
{
	(void)disk;
	(void)blocks;
}

void
disk_media_gone(
	struct disk *disk)
{
	(void)disk;
}

void
bio_complete(
	struct bio *bio,
	int error,
	uint64_t bytes)
{
	(void)bio;
	(void)error;
	(void)bytes;
}

static void
init_unit(
	struct dw_mmc_unit *unit)
{
	memset(unit, 0, sizeof(*unit));
	memset(fake_regs, 0, sizeof(fake_regs));
	fake_raw_status = 0U;
	fake_response0 = 0U;
	fake_crc_errors = 0U;
	fake_cmd12_timeouts = 0U;
	fake_cmd12_count = 0U;
	fake_read_count = 0U;

	unit->registers = fake_regs;
	unit->fifo_offset = DW_MMC_FIFO_NEW;
	unit->fifo_depth = 32U;
	unit->fifo_width = 4U;
	unit->clock_rate = 50000000ULL;
	unit->max_frequency = 50000000ULL;
	unit->slot_bus_width = 4U;
	unit->high_speed_allowed = 1;
	unit->data_path = DW_MMC_DATA_PIO;
	unit->bus_step = DW_MMC_BUS_AS_SET;
	unit->card.card_clock = 50000000ULL;
	unit->card.rca = 0x1234U;
	unit->card.high_capacity = 1;
	unit->card.block_count = 1024ULL;
	unit->card.bus_width = 4U;
	unit->card.high_speed = 1;
}

int
main(
	void)
{
	struct dw_mmc_unit unit;
	uint8_t data[512];
	int error;

	/* Data CRC error followed by CMD12 response timeout still adapts the bus. */
	init_unit(&unit);
	fake_crc_errors = 1U;
	fake_cmd12_timeouts = 1U;
	memset(data, 0, sizeof(data));

	error = transfer_run_tries(&unit, 0, 10ULL, 1U, data);
	CHECK(error == 0);
	CHECK(fake_read_count == 2U);
	CHECK(fake_cmd12_count == 1U);
	CHECK(unit.bus_step == DW_MMC_BUS_SLOWED);
	CHECK(unit.card.slowed == 1);
	CHECK(unit.card.card_clock == DW_MMC_DEFAULT_HZ);

	if (failures != 0U) {
		printf("dw-mmc-recovery-host-test: FAIL (%u)\n", failures);
		return 1;
	}

	printf("dw-mmc-recovery-host-test: PASS\n");
	return 0;
}
