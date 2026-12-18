/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the xe driver's suspend entry: a device that is starting,
 * held after its bring-up or published is refused with EBUSY, one that was
 * not touched, was held before its start, or was stopped may sleep, and so
 * may a function the driver holds no state for.  The driver's source is
 * included so its static entry is called as PCI would call it.
 *
 * Build and run from the top of the tree:
 *
 *   cc -std=gnu99 -Wall -Wextra -Werror -I include -I src/drivers/gpu/xe \
 *       src/drivers/gpu/xe/tests/host-xe-suspend-test.c \
 *       -o build/tmp/host-xe-suspend-test
 *   build/tmp/host-xe-suspend-test
 */

#include "../xe.c"

#include <stdio.h>
#include <string.h>

/* The device the stub PCI function hands back, and the count of log lines. */
static struct xe_device *stub_device;
static unsigned log_lines;

/* The stubs the driver's source calls; the test reaches none of them but the first two. */
void *
drv_pci_device_driver_data(const struct drv_pci_device *pci)
{
	(void)pci;
	return stub_device;
}

void
kern_logf(const char *format, ...)
{
	(void)format;
	log_lines++;
}

void
kern_logf_debug(enum kern_log_class log_class, const char *format, ...)
{
	(void)log_class;
	(void)format;
	log_lines++;
}

size_t drv_xe_platform_products(uint16_t *products, size_t max) { (void)products; (void)max; return 0U; }
enum xe_family drv_xe_platform_family(uint16_t product) { (void)product; return XE_FAMILY_NONE; }
const struct xe_family_info *drv_xe_platform_family_info(enum xe_family family) { (void)family; return NULL; }
void drv_xe_device_start_ops_install(void) { }
int drv_pci_driver_register(struct drv_pci_driver *driver) { (void)driver; return 0; }
uint16_t drv_pci_device_product(const struct drv_pci_device *pci) { (void)pci; return 0U; }
uint8_t drv_pci_device_revision(const struct drv_pci_device *pci) { (void)pci; return 0U; }
int drv_pci_device_set_driver_data(struct drv_pci_device *pci, void *data) { (void)pci; (void)data; return 0; }
void drv_xe_device_schedule_start(struct xe_device *device) { (void)device; }
int drv_xe_device_stop(struct xe_device *device) { (void)device; return 0; }
void drv_xe_recovery_fini(struct xe_device *device) { (void)device; }
void drv_xe_guc_halt(struct xe_gt *gt) { (void)gt; }
void drv_xe_irq_reset(struct xe_device *device) { (void)device; }
void drv_xe_device_flr(struct xe_device *device) { (void)device; }
void spin_init(struct spinlock *lock, enum lock_rank rank, const char *name) { (void)lock; (void)rank; (void)name; }
int mutex_init(struct mutex *mutex, enum lock_rank rank, const char *name) { (void)mutex; (void)rank; (void)name; return 0; }
void *kern_calloc(size_t count, size_t size) { (void)count; (void)size; return NULL; }
void kern_free(void *memory) { (void)memory; }

/* The expected answer of each state, from the design: the three that hold state refuse. */
static const struct {
	enum xe_device_state state;
	int expected;
	unsigned lines;
} cases[] = {
	{ XE_DEVICE_PENDING, 0, 0U },
	{ XE_DEVICE_HELD_BEFORE, 0, 0U },
	{ XE_DEVICE_STARTING, EBUSY, 1U },
	{ XE_DEVICE_HELD_AFTER, EBUSY, 1U },
	{ XE_DEVICE_PUBLISHED, EBUSY, 1U },
	{ XE_DEVICE_STOPPED, 0, 0U }
};

int
main(void)
{
	static struct xe_device device;
	unsigned failures = 0U;
	unsigned index;
	int result;

	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		memset(&device, 0, sizeof(device));
		device.state = cases[index].state;
		stub_device = &device;
		log_lines = 0U;
		result = xe_suspend(NULL);
		if (result != cases[index].expected || log_lines != cases[index].lines) {
			printf("FAIL state %d: result %d (want %d), log lines %u (want %u)\n",
			    (int)cases[index].state, result, cases[index].expected,
			    log_lines, cases[index].lines);
			failures++;
		}
	}

	/* A function with no driver data sleeps. */
	stub_device = NULL;
	log_lines = 0U;
	result = xe_suspend(NULL);
	if (result != 0 || log_lines != 0U) {
		printf("FAIL no driver data: result %d, log lines %u\n", result, log_lines);
		failures++;
	}

	/* The resume entry is unchanged: it always succeeds. */
	if (xe_resume(NULL) != 0) {
		printf("FAIL resume\n");
		failures++;
	}

	if (failures != 0U) {
		printf("FAIL %u\n", failures);
		return 1;
	}
	printf("PASS xe suspend entry (%u states + no data + resume)\n",
	    (unsigned)(sizeof(cases) / sizeof(cases[0])));
	return 0;
}
