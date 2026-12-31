/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for the kernel interrupt inspection table in src/kern/dev/irq.c.
 */

#include <stdint.h>

#include "../src/kern/dev/irq.c"

int printf(const char *, ...);
int fprintf(void *, const char *, ...);
extern void *stderr;
int strcmp(const char *, const char *);
size_t strlen(const char *);
size_t strnlen(const char *, size_t);
int snprintf(char *, size_t, const char *, ...);
void abort(void);
void *malloc(size_t);
void free(void *);
void *memset(void *, int, size_t);

void host_mutex_lock(void);
void host_mutex_unlock(void);
int host_thread_start(void *(*fn)(void *), void *arg);
void host_thread_join(void);

#define CHECK(cond)							\
	do {								\
		if (!(cond)) {						\
			fprintf(stderr, "FAIL %s:%d: %s\n",		\
				__FILE__, __LINE__, #cond);		\
			abort();					\
		}							\
	} while (0)

static hal_cpu_id_t test_cpu;
static bool test_irq_enabled = true;
static uint64_t test_ticks;
static uint64_t test_notifies;
static int test_affinity_ok;
static struct hal_cpu_mask test_affinity_mask;

#define HAL_SLOTS 128
struct test_hal_slot {
	int used;
	int irq;
	hal_irq_handler_t handler;
	void *argument;
};

static struct test_hal_slot test_hal_slots[HAL_SLOTS];

void
hal_fatal(
	const char *file,
	int line,
	const char *message)
{
	fprintf(stderr, "hal_fatal %s:%d: %s\n", file, line, message);
	abort();
}

hal_cpu_id_t
hal_cpu_current(void)
{
	return test_cpu;
}

bool
hal_irq_disable(void)
{
	bool was;

	was = test_irq_enabled;
	test_irq_enabled = false;
	return was;
}

void
hal_irq_enable(void)
{
	test_irq_enabled = true;
}

void *
kern_malloc(
	size_t size)
{
	return malloc(size);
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

unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	(void)lock;
	host_mutex_lock();
	return 0UL;
}

void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long flags)
{
	(void)lock;
	(void)flags;
	host_mutex_unlock();
}

void
kern_clock_local_irq_counts(
	uint64_t *tick_total,
	uint64_t *notify_total)
{
	if (tick_total != NULL)
		*tick_total = atomic_u64_load_acquire(&test_ticks);
	if (notify_total != NULL)
		*notify_total = atomic_u64_load_acquire(&test_notifies);
}

int
hal_irq_register(
	int irq,
	hal_irq_handler_t handler,
	void *argument)
{
	unsigned index;

	for (index = 0U; index < HAL_SLOTS; index++) {
		if (test_hal_slots[index].used == 0) {
			test_hal_slots[index].used = 1;
			test_hal_slots[index].irq = irq;
			test_hal_slots[index].handler = handler;
			test_hal_slots[index].argument = argument;
			return HAL_OK;
		}
	}
	return HAL_ERR_NOMEM;
}

int
hal_irq_unregister(
	int irq,
	hal_irq_handler_t handler,
	void *argument)
{
	unsigned index;

	for (index = 0U; index < HAL_SLOTS; index++) {
		if (test_hal_slots[index].used != 0 &&
		    test_hal_slots[index].irq == irq &&
		    test_hal_slots[index].handler == handler &&
		    test_hal_slots[index].argument == argument) {
			test_hal_slots[index].used = 0;
			return HAL_OK;
		}
	}
	return HAL_ERR_INVALID;
}

static int next_msi_irq = 64;

int
hal_irq_register_msi(
	const char *source,
	hal_irq_handler_t handler,
	void *argument,
	int *mapped_irq,
	hal_physaddr_t *mapped_address,
	uint32_t *mapped_event)
{
	int irq;

	(void)source;
	irq = next_msi_irq++;
	*mapped_irq = irq;
	*mapped_address = 0xfee00000ULL;
	*mapped_event = 1U;
	return hal_irq_register(irq, handler, argument);
}

int
hal_irq_unregister_msi(
	int mapped_irq)
{
	unsigned index;
	int found;

	found = 0;
	for (index = 0U; index < HAL_SLOTS; index++) {
		if (test_hal_slots[index].used != 0 &&
		    test_hal_slots[index].irq == mapped_irq) {
			test_hal_slots[index].used = 0;
			found = 1;
		}
	}
	return found ? HAL_OK : HAL_ERR_INVALID;
}

int
hal_irq_alloc_msi(
	const char *source,
	int *mapped_irq,
	hal_physaddr_t *mapped_address,
	uint32_t *mapped_event)
{
	(void)source;
	*mapped_irq = next_msi_irq++;
	*mapped_address = 0xfee01000ULL;
	*mapped_event = 2U;
	return HAL_OK;
}

int
hal_irq_attach_msi(
	int mapped_irq,
	hal_irq_handler_t handler,
	void *argument)
{
	return hal_irq_register(mapped_irq, handler, argument);
}

int
hal_irq_detach_msi_sync(
	int mapped_irq,
	hal_irq_handler_t handler,
	void *argument)
{
	return hal_irq_unregister(mapped_irq, handler, argument);
}

int
hal_irq_free_msi(
	int mapped_irq)
{
	(void)mapped_irq;
	return HAL_OK;
}

int
hal_irq_set_mode(
	int irq,
	int trigger,
	int polarity)
{
	(void)irq;
	(void)trigger;
	(void)polarity;
	return HAL_OK;
}

int
hal_irq_set_wake(
	int irq,
	bool armed)
{
	(void)irq;
	(void)armed;
	return HAL_OK;
}

void
hal_irq_mask(
	int irq)
{
	(void)irq;
}

void
hal_irq_unmask(
	int irq)
{
	(void)irq;
}

void
hal_irq_send_eoi(
	hal_irq_ack_t acknowledge)
{
	(void)acknowledge;
}

int
hal_irq_get_affinity(
	int irq,
	struct hal_cpu_mask *requested,
	struct hal_cpu_mask *effective)
{
	if (test_affinity_ok == 0 || irq < 0)
		return HAL_ERR_UNSUPPORTED;
	if (requested != NULL)
		*requested = test_affinity_mask;
	if (effective != NULL)
		*effective = test_affinity_mask;
	return HAL_OK;
}

static void
deliver_irq(
	int irq)
{
	unsigned index;

	for (index = 0U; index < HAL_SLOTS; index++) {
		if (test_hal_slots[index].used != 0 &&
		    test_hal_slots[index].irq == irq) {
			test_hal_slots[index].handler(
			    irq, (hal_irq_ack_t)1,
			    test_hal_slots[index].argument);
		}
	}
}

static int dummy_calls;

static void
dummy_handler(
	int irq,
	kern_irq_ack_t ack,
	void *arg)
{
	(void)irq;
	(void)arg;
	dummy_calls++;
	kern_irq_send_eoi(ack);
}

static void
check_zero_tail(
	const char *buf,
	size_t size)
{
	size_t len;
	size_t index;

	len = strnlen(buf, size);
	CHECK(len < size);
	for (index = len; index < size; index++)
		CHECK(buf[index] == '\0');
}

static void
check_row_clean(
	const struct system_interrupt_info *info)
{
	CHECK(info->version == KERN_SYSTEM_INTERRUPT_VERSION);
	CHECK(info->struct_size == sizeof(*info));
	CHECK(info->reserved[0] == 0U);
	CHECK(info->reserved[1] == 0U);
	CHECK(info->reserved[2] == 0U);
	check_zero_tail(info->controller, sizeof(info->controller));
	check_zero_tail(info->device, sizeof(info->device));
	check_zero_tail(info->name, sizeof(info->name));
}

static int
find_row(
	unsigned kind,
	int32_t irq,
	uint32_t vector,
	struct system_interrupt_info *out)
{
	struct system_interrupt_info row;
	uint32_t index;

	for (index = 0U; ; index++) {
		int error;

		error = kern_irq_get_interrupt(index, &row);
		if (error == ENOENT)
			return 0;
		CHECK(error == 0);
		check_row_clean(&row);
		if (row.kind == kind && row.irq == irq && row.vector == vector) {
			if (out != NULL)
				*out = row;
			return 1;
		}
	}
}

static void
test_register_reuse_and_describe(void)
{
	struct system_interrupt_info row;
	int arg;
	uint32_t gen0;
	uint32_t gen1;
	uint32_t gen2;

	/* Before registration, describe reports ENOENT. */
	CHECK(kern_irq_describe(10, dummy_handler, &arg,
				KERN_SYSTEM_INTERRUPT_LINE, 0U,
				"dev", "drv") == ENOENT);

	/* Register, deliver 3 times, describe with long strings. */
	CHECK(kern_irq_register(10, dummy_handler, &arg) == 0);
	deliver_irq(10);
	deliver_irq(10);
	deliver_irq(10);
	CHECK(kern_irq_describe(10, dummy_handler, &arg,
				KERN_SYSTEM_INTERRUPT_LINE, 0U,
				"0123456789abcdef0123456789abcdefEXTRA",
				"driver-name-that-is-longer-than-31-bytes") == 0);

	CHECK(find_row(KERN_SYSTEM_INTERRUPT_LINE, 10, 0U, &row));
	CHECK(row.count == 3ULL);
	CHECK(strlen(row.device) == 31U);
	CHECK(strlen(row.name) == 31U);
	CHECK(strcmp(row.device, "0123456789abcdef0123456789abcde") == 0);
	CHECK(strcmp(row.name, "driver-name-that-is-longer-than") == 0);
	gen0 = row.generation;

	/* Unregister hides the row and bumps generation. */
	CHECK(kern_irq_unregister(10, dummy_handler, &arg) == 0);
	CHECK(!find_row(KERN_SYSTEM_INTERRUPT_LINE, 10, 0U, NULL));
	CHECK(kern_irq_describe(10, dummy_handler, &arg,
				KERN_SYSTEM_INTERRUPT_LINE, 0U,
				"dev", "drv") == ENOENT);
	CHECK(kern_irq_get_interrupt(0U, &row) == 0);
	gen1 = row.generation;
	CHECK(gen1 != gen0);

	/* Re-registering the same handler resets count and name to 0. */
	CHECK(kern_irq_register(10, dummy_handler, &arg) == 0);
	CHECK(find_row(KERN_SYSTEM_INTERRUPT_LINE, 10, 0U, &row));
	CHECK(row.count == 0ULL);
	CHECK(row.name[0] == '\0');
	CHECK(row.device[0] == '\0');
	gen2 = row.generation;
	CHECK(gen2 != gen1);
	deliver_irq(10);
	CHECK(find_row(KERN_SYSTEM_INTERRUPT_LINE, 10, 0U, &row));
	CHECK(row.count == 1ULL);

	CHECK(kern_irq_unregister(10, dummy_handler, &arg) == 0);
}

static void
test_name_one_call(void)
{
	struct system_interrupt_info row;
	int arg;
	int other;

	/* Naming a number nobody registered does nothing. */
	kern_irq_name(12, dummy_handler, &arg, "ghost");
	CHECK(!find_row(KERN_SYSTEM_INTERRUPT_LINE, 12, 0U, NULL));

	/* A named registration shows the name and no device. */
	CHECK(kern_irq_register(12, dummy_handler, &arg) == 0);
	deliver_irq(12);
	kern_irq_name(12, dummy_handler, &arg, "uart");
	CHECK(find_row(KERN_SYSTEM_INTERRUPT_LINE, 12, 0U, &row));
	CHECK(strcmp(row.name, "uart") == 0);
	CHECK(row.device[0] == '\0');
	CHECK(row.count == 1ULL);

	/* Naming with another argument leaves the name alone. */
	kern_irq_name(12, dummy_handler, &other, "ghost");
	CHECK(find_row(KERN_SYSTEM_INTERRUPT_LINE, 12, 0U, &row));
	CHECK(strcmp(row.name, "uart") == 0);

	/* A removed and taken again registration has no old name. */
	CHECK(kern_irq_unregister(12, dummy_handler, &arg) == 0);
	kern_irq_name(12, dummy_handler, &arg, "ghost");
	CHECK(kern_irq_register(12, dummy_handler, &arg) == 0);
	CHECK(find_row(KERN_SYSTEM_INTERRUPT_LINE, 12, 0U, &row));
	CHECK(row.name[0] == '\0');
	CHECK(kern_irq_unregister(12, dummy_handler, &arg) == 0);
}

static void
test_shared_line_and_mode_wake(void)
{
	struct system_interrupt_info row;
	int arg1;
	int arg2;
	int arg3;

	/* Mode set BEFORE register must still apply. */
	CHECK(kern_irq_set_mode(11, KERN_IRQ_TRIGGER_LEVEL,
				KERN_IRQ_POLARITY_LOW) == 0);
	CHECK(kern_irq_set_wake(11, 1) == 0);

	CHECK(kern_irq_register(11, dummy_handler, &arg1) == 0);
	CHECK(kern_irq_describe(11, dummy_handler, &arg1,
				KERN_SYSTEM_INTERRUPT_LINE, 0U,
				"PCI 0000:00:1d.0", "uhci") == 0);
	deliver_irq(11);
	deliver_irq(11);

	/* Share IRQ 11 with a second handler. */
	CHECK(kern_irq_register(11, dummy_handler, &arg2) == 0);
	CHECK(kern_irq_describe(11, dummy_handler, &arg2,
				KERN_SYSTEM_INTERRUPT_LINE, 0U,
				"PCI 0000:00:1d.7", "ehci") == 0);
	deliver_irq(11);
	deliver_irq(11);
	deliver_irq(11);

	/* Both share 1 row with SHARED, joined name, and count == 5 (not 8 or 3). */
	CHECK(find_row(KERN_SYSTEM_INTERRUPT_LINE, 11, 0U, &row));
	CHECK(row.count == 5ULL);
	CHECK((row.flags & KERN_SYSTEM_INTERRUPT_SHARED) != 0U);
	CHECK((row.flags & KERN_SYSTEM_INTERRUPT_WAKE) != 0U);
	CHECK(row.trigger == KERN_SYSTEM_INTERRUPT_TRIGGER_LEVEL);
	CHECK(row.polarity == KERN_SYSTEM_INTERRUPT_POLARITY_LOW);
	CHECK(strcmp(row.name, "ehci,uhci") == 0 ||
	      strcmp(row.name, "uhci,ehci") == 0);

	/* Unregister the primary handler: count must stay 5 and keep counting. */
	CHECK(kern_irq_unregister(11, dummy_handler, &arg1) == 0);
	CHECK(find_row(KERN_SYSTEM_INTERRUPT_LINE, 11, 0U, &row));
	CHECK(row.count == 5ULL);
	CHECK((row.flags & KERN_SYSTEM_INTERRUPT_SHARED) == 0U);
	deliver_irq(11);
	CHECK(find_row(KERN_SYSTEM_INTERRUPT_LINE, 11, 0U, &row));
	CHECK(row.count == 6ULL);

	/* Add a third handler with a long name to test truncation on join. */
	CHECK(kern_irq_register(11, dummy_handler, &arg3) == 0);
	CHECK(kern_irq_describe(11, dummy_handler, &arg3,
				KERN_SYSTEM_INTERRUPT_LINE, 0U,
				"PCI 0000:00:1d.1",
				"very-long-second-driver-name-here") == 0);
	CHECK(find_row(KERN_SYSTEM_INTERRUPT_LINE, 11, 0U, &row));
	CHECK(strlen(row.name) <= 31U);
	check_zero_tail(row.name, sizeof(row.name));

	/* Wake cleared after register. */
	CHECK(kern_irq_set_wake(11, 0) == 0);
	CHECK(find_row(KERN_SYSTEM_INTERRUPT_LINE, 11, 0U, &row));
	CHECK((row.flags & KERN_SYSTEM_INTERRUPT_WAKE) == 0U);

	CHECK(kern_irq_unregister(11, dummy_handler, &arg2) == 0);
	CHECK(kern_irq_unregister(11, dummy_handler, &arg3) == 0);

	/* After all removed, re-registering starts from 0. */
	CHECK(kern_irq_register(11, dummy_handler, &arg1) == 0);
	CHECK(find_row(KERN_SYSTEM_INTERRUPT_LINE, 11, 0U, &row));
	CHECK(row.count == 0ULL);
	CHECK(kern_irq_unregister(11, dummy_handler, &arg1) == 0);
}

static void
test_msi_source_local_and_order(void)
{
	struct system_interrupt_info rows[16];
	struct kern_irq_source src;
	uint64_t addr;
	uint32_t event;
	uint32_t index;
	uint32_t count;
	int msi_irq;
	int alloc_irq;
	int arg_msi;
	int arg_alloc;
	int arg_line;

	/* Enable affinity reporting for this test. */
	test_affinity_ok = 1;
	hal_cpu_mask_zero(&test_affinity_mask);
	hal_cpu_mask_set(&test_affinity_mask, 3);
	hal_cpu_mask_set(&test_affinity_mask, 65);

	CHECK(kern_irq_register(2, dummy_handler, &arg_line) == 0);
	CHECK(kern_irq_register_msi("PCI 0000:00:17.0", dummy_handler,
				    &arg_msi, &msi_irq, &addr, &event) == 0);
	CHECK(find_row(KERN_SYSTEM_INTERRUPT_MESSAGE, msi_irq, 0U, &rows[0]));
	CHECK(strcmp(rows[0].device, "PCI 0000:00:17.0") == 0);
	CHECK(kern_irq_describe(msi_irq, dummy_handler, &arg_msi,
				KERN_SYSTEM_INTERRUPT_MSI, 0U,
				"PCI 0000:00:17.0", "ahci") == 0);

	CHECK(kern_irq_alloc_msi("PCI 0000:01:00.0", &alloc_irq,
				 &addr, &event) == 0);
	CHECK(kern_irq_attach_msi(alloc_irq, dummy_handler, &arg_alloc) == 0);
	CHECK(find_row(KERN_SYSTEM_INTERRUPT_MESSAGE, alloc_irq, 0U, &rows[0]));
	CHECK(strcmp(rows[0].device, "PCI 0000:01:00.0") == 0);
	CHECK(kern_irq_describe(alloc_irq, dummy_handler, &arg_alloc,
				KERN_SYSTEM_INTERRUPT_MSIX, 2U,
				"PCI 0000:01:00.0", "nvme") == 0);

	/* Host-owned source. */
	memset(&src, 0, sizeof(src));
	src.parent_irq = 56;
	src.vector = 3U;
	src.kind = KERN_SYSTEM_INTERRUPT_MSI;
	snprintf(src.controller, sizeof(src.controller), "%s", "plda-controller-long");
	snprintf(src.device, sizeof(src.device), "%s", "PCI 0000:02:00.0");
	snprintf(src.name, sizeof(src.name), "%s", "xhci");
	CHECK(kern_irq_source_add(&src) == 0);
	kern_irq_source_count(&src);
	kern_irq_source_count(&src);

	test_ticks = 42ULL;
	test_notifies = 7ULL;

	/* Walks the table and checks sorting (kind -> irq -> vector) and affinity. */
	count = 0U;
	for (index = 0U; index < 16U; index++) {
		int error;

		error = kern_irq_get_interrupt(index, &rows[count]);
		if (error == ENOENT)
			break;
		CHECK(error == 0);
		check_row_clean(&rows[count]);
		if (count > 0U) {
			CHECK(rows[count - 1U].kind <= rows[count].kind);
			if (rows[count - 1U].kind == rows[count].kind) {
				CHECK(rows[count - 1U].irq <= rows[count].irq);
				if (rows[count - 1U].irq == rows[count].irq)
					CHECK(rows[count - 1U].vector <=
					      rows[count].vector);
			}
		}
		count++;
	}
	CHECK(count == 6U);

	/* Verify HOST row. */
	CHECK(rows[1].kind == KERN_SYSTEM_INTERRUPT_MSI);
	CHECK(rows[1].irq == -1);
	CHECK(rows[1].parent_irq == 56);
	CHECK(rows[1].vector == 3U);
	CHECK((rows[1].flags & KERN_SYSTEM_INTERRUPT_HOST) != 0U);
	CHECK(rows[1].count == 2ULL);
	CHECK(strcmp(rows[1].controller, "plda-controller") == 0);
	CHECK(rows[1].affinity[0] == 0ULL);

	/* Verify affinity on numbered IRQ. */
	CHECK(rows[0].kind == KERN_SYSTEM_INTERRUPT_LINE);
	CHECK(rows[0].affinity[0] == (1ULL << 3));
	CHECK(rows[0].affinity[1] == (1ULL << 1));

	/* Verify LOCAL rows at the end. */
	CHECK(rows[4].kind == KERN_SYSTEM_INTERRUPT_LOCAL);
	CHECK(rows[4].vector == 0U);
	CHECK(rows[4].count == 42ULL);
	CHECK(strcmp(rows[4].name, "tick") == 0);
	CHECK(rows[5].kind == KERN_SYSTEM_INTERRUPT_LOCAL);
	CHECK(rows[5].vector == 1U);
	CHECK(rows[5].count == 7ULL);
	CHECK(strcmp(rows[5].name, "notify") == 0);

	/* Walk still finishes cleanly if an entry is added/removed mid-walk. */
	CHECK(kern_irq_get_interrupt(0U, &rows[0]) == 0);
	CHECK(kern_irq_source_remove(&src) == 0);
	for (index = 1U; ; index++) {
		int error;

		error = kern_irq_get_interrupt(index, &rows[1]);
		if (error == ENOENT)
			break;
		CHECK(error == 0);
		CHECK(index < 16U);
	}

	CHECK(kern_irq_detach_msi_sync(alloc_irq, dummy_handler, &arg_alloc) == 0);
	CHECK(kern_irq_free_msi(alloc_irq) == 0);
	CHECK(kern_irq_unregister_msi(msi_irq) == 0);
	CHECK(kern_irq_unregister(2, dummy_handler, &arg_line) == 0);
	test_affinity_ok = 0;
}

static volatile int concurrent_stop;

static void *
concurrent_writer(
	void *unused)
{
	int iter;
	int arg;

	(void)unused;
	for (iter = 0; iter < 5000; iter++) {
		CHECK(kern_irq_register(15, dummy_handler, &arg) == 0);
		CHECK(kern_irq_describe(15, dummy_handler, &arg,
					KERN_SYSTEM_INTERRUPT_LINE, 0U,
					"PCI 0000:00:01.0",
					(iter & 1) ? "alpha" : "beta") == 0);
		deliver_irq(15);
		CHECK(kern_irq_unregister(15, dummy_handler, &arg) == 0);
	}
	atomic_int_store_release(&concurrent_stop, 1);
	return NULL;
}

static void
test_concurrent_read_tsan(void)
{
	struct system_interrupt_info row;
	uint32_t index;

	atomic_int_store_release(&concurrent_stop, 0);
	CHECK(host_thread_start(concurrent_writer, NULL) == 0);
	while (atomic_int_load_acquire(&concurrent_stop) == 0) {
		for (index = 0U; index < 8U; index++) {
			int error;

			error = kern_irq_get_interrupt(index, &row);
			if (error == ENOENT)
				break;
			CHECK(error == 0);
			check_row_clean(&row);
		}
	}
	host_thread_join();
}

int
main(void)
{
	test_register_reuse_and_describe();
	test_name_one_call();
	test_shared_line_and_mode_wake();
	test_msi_source_local_and_order();
	test_concurrent_read_tsan();
	printf("kern-irq-table-host-test: PASS\n");
	return 0;
}
