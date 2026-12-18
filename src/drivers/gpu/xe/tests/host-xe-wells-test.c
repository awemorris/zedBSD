/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the first sleep on a machine whose firmware leaves the
 * power wells' requests in the driver's word: the display
 * engine's start (the takeover of the lit wells, then power well 1 taken
 * as the driver's, as xe_native_core_start() does), the core's power down
 * (both halves) and DC9 over a model of the four requesters' registers.
 * On the X9 the firmware's word is 0x5405 (states only), the driver's
 * word is 0xfc0f (power wells 1 and 2 and the pipes' wells A to C
 * requested and on), so the takeover records nothing; without power well
 * 1 taken the power down leaves its request and DC9 is refused with
 * EBUSY.  The model's wells follow the requests of all four requesters.
 *
 * Build and run from the top of the tree (tests/xe-wells-host-test.sh
 * builds it and tests/xe-wells-host-test-mutations.sh runs the mutations):
 *
 *   cc -std=gnu99 -O1 -g -Wall -Wextra -Werror -DHAL_ARCH_AMD64 \
 *       -I include -I src -I src/drivers/gpu/xe \
 *       src/drivers/gpu/xe/tests/host-xe-wells-test.c \
 *       src/drivers/gpu/xe/display/power-well.c \
 *       -o build/tmp/host-xe-wells-test
 *   build/tmp/host-xe-wells-test
 */

#include "mmio.h"
#include "display/de-regs.h"
#include "display/power-well.h"

#include <kern/klog.h>
#include <kern/lock.h>

#include <uapi/errno.h>

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The registers the model keeps: the wells' four words, the fuse status, the PUnit's power demand. */
#define MODEL_WELL_KVMR		0x45408U
#define MODEL_WELL_DEBUG	0x4540cU
#define MODEL_FUSE_STATUS	0x42000U
#define MODEL_DEMAND_SECOND	0x45234U
#define MODEL_REGISTERS		0x180000U

/* The request bits of a well word (the odd bits). */
#define MODEL_REQUESTS		0xaaaaaaaaU

/* How many checks ran and how many failed. */
static unsigned checks;
static unsigned failures;

/* The register file, and the lines the log took. */
static uint32_t model[MODEL_REGISTERS / 4U];
static unsigned log_lines;

static void
check(
	int condition,
	const char *what)
{
	checks++;
	if (!condition) {
		printf("FAIL %s\n", what);
		failures++;
	}
}

/* Stand-ins for what power-well.c calls outside the file. */
void
kern_logf(const char *format, ...)
{
	va_list list;

	log_lines++;
	va_start(list, format);
	vfprintf(stderr, format, list);
	va_end(list);
}

void
kern_logf_debug(enum kern_log_class log_class, const char *format, ...)
{
	va_list list;

	(void)log_class;
	log_lines++;
	va_start(list, format);
	vfprintf(stderr, format, list);
	va_end(list);
}

void
spin_init(struct spinlock *lock, enum lock_rank rank, const char *name)
{
	(void)lock;
	(void)rank;
	(void)name;
}

unsigned long
spin_lock_irqsave(struct spinlock *lock)
{
	(void)lock;
	return 1UL;
}

void
spin_unlock_irqrestore(struct spinlock *lock, unsigned long enabled)
{
	(void)lock;
	(void)enabled;
}

int
mutex_init(struct mutex *mutex, enum lock_rank rank, const char *name)
{
	(void)rank;
	(void)name;
	mutex->locked = 0U;
	return 0;
}

void
mutex_lock(struct mutex *mutex)
{
	mutex->locked = 1U;
}

void
mutex_unlock(struct mutex *mutex)
{
	mutex->locked = 0U;
}

int
mutex_owned(struct mutex *mutex)
{
	return (int)mutex->locked;
}

/* The wells' states follow the requests of the four requesters, and show in all four words. */
static void
model_settle(void)
{
	uint32_t requests;
	uint32_t state;
	unsigned index;

	requests = model[XE_DE_WELL_FIRMWARE / 4U] | model[XE_DE_WELL_DRIVER / 4U] | model[MODEL_WELL_KVMR / 4U] | model[MODEL_WELL_DEBUG / 4U];
	state = 0U;
	for (index = 0U; index < 16U; index++) {
		if ((requests & XE_DE_WELL_REQUEST(index)) != 0U)
			state |= XE_DE_WELL_STATE(index);
	}
	model[XE_DE_WELL_FIRMWARE / 4U] = (model[XE_DE_WELL_FIRMWARE / 4U] & MODEL_REQUESTS) | state;
	model[XE_DE_WELL_DRIVER / 4U] = (model[XE_DE_WELL_DRIVER / 4U] & MODEL_REQUESTS) | state;
	model[MODEL_WELL_KVMR / 4U] = (model[MODEL_WELL_KVMR / 4U] & MODEL_REQUESTS) | state;
	model[MODEL_WELL_DEBUG / 4U] = (model[MODEL_WELL_DEBUG / 4U] & MODEL_REQUESTS) | state;
}

uint32_t
drv_xe_mmio_read32(const struct xe_mmio *mmio, uint32_t offset)
{
	(void)mmio;
	if (offset >= MODEL_REGISTERS)
		return 0xffffffffU;
	return model[offset / 4U];
}

void
drv_xe_mmio_write32(const struct xe_mmio *mmio, uint32_t offset, uint32_t value)
{
	(void)mmio;
	if (offset >= MODEL_REGISTERS)
		return;
	model[offset / 4U] = value;
	if (offset == XE_DE_WELL_FIRMWARE || offset == XE_DE_WELL_DRIVER || offset == MODEL_WELL_KVMR || offset == MODEL_WELL_DEBUG)
		model_settle();

	/* The PUnit answers the power demand at once: its request bit goes. */
	if (offset == MODEL_DEMAND_SECOND)
		model[offset / 4U] &= ~0x80000000U;
}

int
drv_xe_mmio_wait32(const struct xe_mmio *mmio, uint32_t offset, uint32_t mask, uint32_t expected, unsigned timeout_us, int may_sleep, uint32_t *last)
{
	uint32_t value;

	(void)timeout_us;
	(void)may_sleep;
	value = drv_xe_mmio_read32(mmio, offset);
	if (last != NULL)
		*last = value;
	if ((value & mask) == expected)
		return 0;
	return ETIMEDOUT;
}

void
drv_xe_mmio_init(struct xe_mmio *mmio, volatile uint8_t *base, size_t size, uint32_t window_base, uint32_t window_length)
{
	mmio->base = base;
	mmio->size = size;
	mmio->window_base = window_base;
	mmio->window_length = window_length;
}

/*
 * What the firmware left on the X9: the firmware's word shows states
 * only; the driver's word has the requests and the states of power wells
 * 1 and 2 and the pipes' wells A to C; both power gates' fuses are
 * distributed.
 */
#define X9_FIRMWARE	0x00005405U
#define X9_DRIVER	0x0000fc0fU

/*
 * The device's start as xe_native_core_start() runs it (the DC states
 * held off, the takeover, power well 1 as the driver's), then the DC
 * states' hold let go.  with_pw1 is 0 for the start without the fix.
 */
static void
device_start(
	struct xe_mmio *mmio,
	struct xe_de_power *power,
	struct xe_de *de,
	unsigned with_pw1,
	uint32_t firmware,
	uint32_t driver,
	uint32_t *taken)
{
	memset(model, 0, sizeof(model));
	model[MODEL_FUSE_STATUS / 4U] = (1U << 27) | (1U << 26);
	model[XE_DE_WELL_FIRMWARE / 4U] = firmware;
	model[XE_DE_WELL_DRIVER / 4U] = driver;
	log_lines = 0U;

	drv_xe_mmio_init(mmio, NULL, 0U, 0U, 0U);
	drv_xe_de_power_init(power, mmio, 0U);
	drv_xe_de_init(de, mmio, power);
	drv_xe_de_dc_off_get(de, XE_DC_START);
	check(drv_xe_de_wells_take(de, taken) == 0, "start: the takeover");
	if (with_pw1)
		check(drv_xe_de_well_on(de, XE_DE_WELL_1) == 0, "start: power well 1 taken");
	drv_xe_de_dc_off_put(de, XE_DC_START);
}

/* The first sleep: the sleep's hold, the core's power down in both halves, then DC9. */
static int
sleep_first(
	struct xe_de *de)
{
	drv_xe_de_dc_off_get(de, XE_DC_SLEEP);
	check(drv_xe_de_core_down_a(de) == 0, "sleep: the first half of the power down");
	check(drv_xe_de_core_down_b(de) == 0, "sleep: the second half of the power down");
	return drv_xe_de_enter_dc9(de);
}

int
main(void)
{
	struct xe_mmio mmio;
	struct xe_de_power power;
	struct xe_de de;
	uint32_t taken;
	int error;

	memset(&mmio, 0, sizeof(mmio));

	/* The X9: the firmware's request is in the driver's word; with power well 1 taken the first sleep enters DC9. */
	device_start(&mmio, &power, &de, 1U, X9_FIRMWARE, X9_DRIVER, &taken);
	check(taken == 0U, "x9: the takeover finds no request in the firmware's word");
	check((power.wells_taken & (1U << XE_DE_WELL_1)) != 0U, "x9: power well 1 is the driver's");
	error = sleep_first(&de);
	check(error == 0, "x9: DC9 is entered by the first sleep");
	check((model[XE_DE_WELL_DRIVER / 4U] & MODEL_REQUESTS) == 0U, "x9: no request is left in the driver's word");
	check(power.dc9 == 1U, "x9: DC9 is marked entered");
	check(log_lines == 0U, "x9: nothing logged by the first sleep");

	/* The same device without the fix: power well 1's request stays and DC9 is refused. */
	device_start(&mmio, &power, &de, 0U, X9_FIRMWARE, X9_DRIVER, &taken);
	error = sleep_first(&de);
	check(error == EBUSY, "without the fix: DC9 is refused");
	check((model[XE_DE_WELL_DRIVER / 4U] & XE_DE_WELL_REQUEST(XE_DE_WELL_1)) != 0U, "without the fix: power well 1's request is left");

	/* The firmware's request in its own word: the takeover moves it and the sleep works with or without the call. */
	device_start(&mmio, &power, &de, 1U, X9_FIRMWARE | XE_DE_WELL_REQUEST(0U) | XE_DE_WELL_REQUEST(1U), 0U, &taken);
	check((taken & (1U << XE_DE_WELL_1)) != 0U, "bios: the takeover records power well 1");
	check(sleep_first(&de) == 0, "bios: DC9 is entered");
	check((model[XE_DE_WELL_DRIVER / 4U] & MODEL_REQUESTS) == 0U, "bios: no request is left in the driver's word");

	printf("%u checks, %u failures\n", checks, failures);
	if (failures != 0U) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}
