/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for src/drivers/platform/rpi5/rpi5-mip.c.
 *
 * Includes rpi5-mip.c directly with stubs for kernel and FDT interfaces,
 * builds a single-line MIP instance, and checks that establish() and
 * disestablish() never overlap on a line while it is draining or being
 * unregistered, that a failed unregister restores the handler and unmasks
 * the line for retry, and that a failed establish or completed disestablish
 * frees the line for reuse.
 *
 * Build and run:
 *   sh tests/rpi5-mip-host-test.sh [WORKDIR]
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#include "../src/drivers/platform/rpi5/rpi5-mip.c"

#define CHECK(condition)						\
	do {								\
		checks++;						\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			       #condition);				\
			failures++;					\
		}							\
	} while (0)

/* Counts of executed and failed checks. */
static unsigned checks;
static unsigned failures;

/* Configurable status values and hooks for the IRQ and sleep stubs. */
static int reg_status;
static int unreg_status;
static void (*hook_reg)(void);
static void (*hook_unreg)(void);
static void (*hook_sleep)(void);

/* Observed unmask operations on the line. */
static unsigned unmask_count;
static int last_unmasked_irq;

/* Backing register window and shared MIP state used by the cases. */
static uint32_t mip_registers[MIP_REGISTER_BYTES / sizeof(uint32_t)];
static struct drv_rpi5_mip test_mip;

/* Distinct handler arguments for messages A and B. */
static int arg_a;
static int arg_b;

/* Results captured inside hooks. */
static int nested_error;

static void reset_mip(void);
static int run_a(void *argument);
static int run_b(void *argument);
static void hook_m1_establish_b(void);
static void hook_m2_drain_race(void);
static void test_m1_unreg_window(void);
static void test_m2_drain_timeout_window(void);
static void test_m3_unreg_failure_restores(void);
static void test_m4_reg_failure_releases(void);
static void test_m5_reuse_after_disestablish(void);

/* Stubs for FDT helpers referenced by drv_rpi5_mip_start(). */
uint64_t
drv_fdt_cells_value(
	const uint8_t *value,
	uint32_t cell_index,
	uint32_t cell_count)
{
	(void)value;
	(void)cell_index;
	(void)cell_count;

	/* Not exercised by the establish/disestablish cases. */
	return 0U;
}

int
drv_fdt_find_phandle(
	const struct drv_fdt *fdt,
	uint32_t phandle,
	uint32_t *node)
{
	(void)fdt;
	(void)phandle;
	(void)node;

	/* Not exercised by the establish/disestablish cases. */
	return ENOTSUP;
}

uint32_t
drv_fdt_node_cells(
	const struct drv_fdt *fdt,
	uint32_t node,
	const char *name,
	uint32_t fallback)
{
	(void)fdt;
	(void)node;
	(void)name;

	/* Returns the caller's fallback. */
	return fallback;
}

int
drv_fdt_parent(
	const struct drv_fdt *fdt,
	uint32_t node,
	uint32_t *parent)
{
	(void)fdt;
	(void)node;
	(void)parent;

	/* Not exercised by the establish/disestablish cases. */
	return ENOTSUP;
}

int
drv_fdt_property(
	const struct drv_fdt *fdt,
	uint32_t node,
	const char *name,
	const uint8_t **value,
	uint32_t *length)
{
	(void)fdt;
	(void)node;
	(void)name;
	(void)value;
	(void)length;

	/* Not exercised by the establish/disestablish cases. */
	return ENOENT;
}

int
drv_fdt_reg(
	const struct drv_fdt *fdt,
	uint32_t node,
	unsigned index,
	uint64_t *address,
	uint64_t *size)
{
	(void)fdt;
	(void)node;
	(void)index;
	(void)address;
	(void)size;

	/* Not exercised by the establish/disestablish cases. */
	return ENOENT;
}

int
drv_fdt_string_index(
	const struct drv_fdt *fdt,
	uint32_t node,
	const char *name,
	const char *wanted,
	unsigned *index)
{
	(void)fdt;
	(void)node;
	(void)name;
	(void)wanted;
	(void)index;

	/* Not exercised by the establish/disestablish cases. */
	return ENOENT;
}

int
kern_device_map(
	uint64_t address,
	size_t size,
	unsigned attributes,
	void **mapped)
{
	(void)address;
	(void)size;
	(void)attributes;
	(void)mapped;

	/* Not exercised by the establish/disestablish cases. */
	return ENOTSUP;
}

int
kern_device_unmap(
	void *mapped,
	size_t size)
{
	(void)mapped;
	(void)size;

	/* Succeeded: no mapping exists in the host stub. */
	return 0;
}

void *
kern_malloc(
	size_t size)
{
	void *pointer;

	/* Allocates from the host heap. */
	pointer = malloc(size);

	/* Reports the allocated block or NULL. */
	return pointer;
}

void
kern_free(
	void *pointer)
{
	/* Frees a host heap block. */
	free(pointer);
}

void
kern_irq_mask(
	int irq)
{
	(void)irq;
}

void
kern_irq_unmask(
	int irq)
{
	/* Counts unmask calls and records the line. */
	unmask_count++;
	last_unmasked_irq = irq;
}

/* A line's name is only for listing, so there is nothing to record. */
void
kern_irq_name(
	int irq,
	kern_irq_handler_t function,
	void *argument,
	const char *name)
{
	(void)irq;
	(void)function;
	(void)argument;
	(void)name;
}

int
kern_irq_register(
	int irq,
	kern_irq_handler_t handler,
	void *argument)
{
	void (*hook)(void);

	(void)irq;
	(void)handler;
	(void)argument;

	/* Runs a one-shot test hook if armed. */
	if (hook_reg != NULL) {
		hook = hook_reg;
		hook_reg = NULL;
		hook();
	}

	/* Reports a configured failure. */
	if (reg_status != 0)
		return reg_status;

	/* Succeeded: registration accepted. */
	return 0;
}

int
kern_irq_unregister(
	int irq,
	kern_irq_handler_t handler,
	void *argument)
{
	void (*hook)(void);
	int status;

	(void)irq;
	(void)handler;
	(void)argument;

	/* Runs a one-shot test hook if armed. */
	if (hook_unreg != NULL) {
		hook = hook_unreg;
		hook_unreg = NULL;
		hook();
	}

	/* Returns a configured one-shot failure and clears it for retry. */
	status = unreg_status;
	unreg_status = 0;
	if (status != 0)
		return status;

	/* Succeeded: unregistration accepted. */
	return 0;
}

void
kern_irq_send_eoi(
	kern_irq_ack_t acknowledge)
{
	(void)acknowledge;
}

int
kern_irq_set_mode(
	int irq,
	unsigned trigger,
	unsigned polarity)
{
	(void)irq;
	(void)trigger;
	(void)polarity;

	/* Succeeded: mode accepted. */
	return 0;
}

void
kern_logf(
	const char *format,
	...)
{
	va_list arguments;

	va_start(arguments, format);
	va_end(arguments);
	(void)format;
}

uint32_t
kern_mmio_read32(
	const volatile void *address)
{
	const volatile uint32_t *word;

	/* Reads the simulated register word. */
	word = address;
	return *word;
}

void
kern_mmio_write32(
	volatile void *address,
	uint32_t value)
{
	volatile uint32_t *word;

	/* Writes the simulated register word. */
	word = address;
	*word = value;
}

void
kern_usleep_range(
	unsigned min_us,
	unsigned max_us)
{
	void (*hook)(void);

	(void)min_us;
	(void)max_us;

	/* Runs a one-shot test hook if armed. */
	if (hook_sleep != NULL) {
		hook = hook_sleep;
		hook_sleep = NULL;
		hook();
	}
}

void
spin_init(
	struct spinlock *lock,
	enum lock_rank rank,
	const char *name)
{
	/* Initializes lock metadata. */
	memset(lock, 0, sizeof(*lock));
	lock->rank = rank;
	lock->name = name;
}

unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	(void)lock;

	/* Single-threaded host stub. */
	return 0UL;
}

void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long enabled)
{
	(void)lock;
	(void)enabled;
}

/*
 * Runs all BCM2712 MIP host checks.
 */
int
main(
	void)
{
	/* Executes the five establish/disestablish concurrency and error cases. */
	test_m1_unreg_window();
	test_m2_drain_timeout_window();
	test_m3_unreg_failure_restores();
	test_m4_reg_failure_releases();
	test_m5_reuse_after_disestablish();

	/* Reports the summary and exits nonzero on any failure. */
	printf("rpi5-mip-host-test: %u checks, %u failed\n", checks, failures);
	if (failures != 0U) {
		printf("rpi5-mip-host-test: FAIL\n");
		return 1;
	}

	/* Succeeded: all checks passed. */
	printf("rpi5-mip-host-test: PASS\n");
	return 0;
}

/* Resets the synthetic single-line MIP and all stub controls. */
static void
reset_mip(
	void)
{
	/* Clears the MIP record and configures one line. */
	memset(&test_mip, 0, sizeof(test_mip));
	memset(mip_registers, 0, sizeof(mip_registers));
	test_mip.registers = (volatile uint8_t *)mip_registers;
	test_mip.doorbell = 0x10000000ULL;
	test_mip.first_line = 128U;
	test_mip.message_offset = 0U;
	test_mip.line_count = 1U;
	spin_init(&test_mip.lock, LOCK_RANK_DEVICE, "test MIP");
	test_mip.lines[0].mip = &test_mip;
	test_mip.lines[0].index = 0U;
	test_mip.lines[0].irq = (int)(GIC_SPI_BASE + test_mip.first_line);

	/* Resets stub status and observation counters. */
	reg_status = 0;
	unreg_status = 0;
	hook_reg = NULL;
	hook_unreg = NULL;
	hook_sleep = NULL;
	unmask_count = 0U;
	last_unmasked_irq = -1;
	nested_error = -1;
}

/* Dummy PCI MSI handler A. */
static int
run_a(
	void *argument)
{
	(void)argument;
	return 1;
}

/* Dummy PCI MSI handler B. */
static int
run_b(
	void *argument)
{
	(void)argument;
	return 1;
}

/* Attempts to establish message B while A is being unregistered. */
static void
hook_m1_establish_b(
	void)
{
	unsigned handle_b;
	uint64_t address_b;
	uint32_t data_b;

	/* Attempts to take the single line during the unregister window. */
	nested_error = drv_rpi5_mip_establish(&test_mip,
					      run_b,
					      &arg_b,
					      &handle_b,
					      &address_b,
					      &data_b);
}

/* Simulates a momentarily zero in_flight count during disestablish drain. */
static void
hook_m2_drain_race(
	void)
{
	unsigned handle_b;
	uint64_t address_b;
	uint32_t data_b;

	/* Drops in_flight briefly so only taken protects the line from establish. */
	test_mip.lines[0].in_flight = 0U;
	nested_error = drv_rpi5_mip_establish(&test_mip,
					      run_b,
					      &arg_b,
					      &handle_b,
					      &address_b,
					      &data_b);
	test_mip.lines[0].in_flight = 1U;
}

/* M1: establish(B) during disestablish(A)'s kern_irq_unregister() gets ENOSPC. */
static void
test_m1_unreg_window(
	void)
{
	unsigned handle;
	uint64_t address;
	uint32_t data;
	int error;

	/* Establishes message A on line 0. */
	reset_mip();
	error = drv_rpi5_mip_establish(&test_mip, run_a, &arg_a, &handle, &address, &data);
	CHECK(error == 0);
	CHECK(handle == 0U);
	CHECK(test_mip.lines[0].taken);

	/* Races establish(B) inside kern_irq_unregister() during disestablish(A). */
	hook_unreg = hook_m1_establish_b;
	error = drv_rpi5_mip_disestablish(&test_mip, handle);
	CHECK(nested_error == ENOSPC);
	CHECK(error == 0);
	CHECK(!test_mip.lines[0].taken);
	CHECK(test_mip.lines[0].run == NULL);
}

/* M2: establish(B) during drain wait gets ENOSPC, and timeout restores A. */
static void
test_m2_drain_timeout_window(
	void)
{
	unsigned handle;
	uint64_t address;
	uint32_t data;
	int error;

	/* Establishes A and simulates an in-flight interrupt. */
	reset_mip();
	error = drv_rpi5_mip_establish(&test_mip, run_a, &arg_a, &handle, &address, &data);
	CHECK(error == 0);
	test_mip.lines[0].in_flight = 1U;

	/* Races establish(B) during the drain poll and lets drain time out. */
	hook_sleep = hook_m2_drain_race;
	error = drv_rpi5_mip_disestablish(&test_mip, handle);
	CHECK(nested_error == ENOSPC);
	CHECK(error == EBUSY);
	CHECK(test_mip.lines[0].taken);
	CHECK(test_mip.lines[0].run == run_a);
	CHECK(test_mip.lines[0].argument == &arg_a);

	/* Clears in_flight and verifies disestablish now succeeds. */
	test_mip.lines[0].in_flight = 0U;
	error = drv_rpi5_mip_disestablish(&test_mip, handle);
	CHECK(error == 0);
	CHECK(!test_mip.lines[0].taken);
}

/* M3: kern_irq_unregister() failure restores A, unmasks, keeps taken, and allows retry. */
static void
test_m3_unreg_failure_restores(
	void)
{
	unsigned handle;
	uint64_t address;
	uint32_t data;
	unsigned unmasks_before;
	int error;

	/* Establishes A on line 0. */
	reset_mip();
	error = drv_rpi5_mip_establish(&test_mip, run_a, &arg_a, &handle, &address, &data);
	CHECK(error == 0);

	/* Fails kern_irq_unregister() once and checks state restoration. */
	unmasks_before = unmask_count;
	unreg_status = EBUSY;
	error = drv_rpi5_mip_disestablish(&test_mip, handle);
	CHECK(error == EBUSY);
	CHECK(test_mip.lines[0].run == run_a);
	CHECK(test_mip.lines[0].argument == &arg_a);
	CHECK(test_mip.lines[0].taken);
	CHECK(unmask_count == unmasks_before + 1U);
	CHECK(last_unmasked_irq == test_mip.lines[0].irq);

	/* Retries disestablish() now that unregister succeeds. */
	error = drv_rpi5_mip_disestablish(&test_mip, handle);
	CHECK(error == 0);
	CHECK(!test_mip.lines[0].taken);
	CHECK(test_mip.lines[0].run == NULL);
}

/* M4: kern_irq_register() failure releases taken so a later establish gets handle 0. */
static void
test_m4_reg_failure_releases(
	void)
{
	unsigned handle;
	uint64_t address;
	uint32_t data;
	int error;

	/* Fails the first establish through kern_irq_register(). */
	reset_mip();
	reg_status = EBUSY;
	error = drv_rpi5_mip_establish(&test_mip, run_a, &arg_a, &handle, &address, &data);
	CHECK(error == EBUSY);
	CHECK(!test_mip.lines[0].taken);
	CHECK(test_mip.lines[0].run == NULL);

	/* Succeeds on the next establish with the same line. */
	reg_status = 0;
	error = drv_rpi5_mip_establish(&test_mip, run_a, &arg_a, &handle, &address, &data);
	CHECK(error == 0);
	CHECK(handle == 0U);
	CHECK(test_mip.lines[0].taken);

	/* Cleans up the established line. */
	error = drv_rpi5_mip_disestablish(&test_mip, handle);
	CHECK(error == 0);
}

/* M5: establish, disestablish, establish reuses handle 0 cleanly. */
static void
test_m5_reuse_after_disestablish(
	void)
{
	unsigned handle1;
	unsigned handle2;
	uint64_t address;
	uint32_t data;
	int error;

	/* Establishes A, frees it, and establishes B on the same handle. */
	reset_mip();
	error = drv_rpi5_mip_establish(&test_mip, run_a, &arg_a, &handle1, &address, &data);
	CHECK(error == 0);
	error = drv_rpi5_mip_disestablish(&test_mip, handle1);
	CHECK(error == 0);
	error = drv_rpi5_mip_establish(&test_mip, run_b, &arg_b, &handle2, &address, &data);
	CHECK(error == 0);
	CHECK(handle1 == 0U);
	CHECK(handle2 == 0U);
	CHECK(test_mip.lines[0].run == run_b);
	CHECK(test_mip.lines[0].argument == &arg_b);

	/* Cleans up the second establishment. */
	error = drv_rpi5_mip_disestablish(&test_mip, handle2);
	CHECK(error == 0);
}
