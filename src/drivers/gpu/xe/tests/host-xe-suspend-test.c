/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the xe driver's system sleep entries: PCI's suspend and
 * resume hand a device the driver holds to the power management (pm.c) and
 * pass its answer back, and a function the driver holds no state for may
 * sleep and wake with nothing done.  Which device states may sleep is the
 * power management's to decide and is not tested here.  The driver's source
 * is included so its static entries are called as PCI would call them.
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

/* The device the stub PCI function hands back. */
static struct xe_device *stub_device;

/* What the stubbed power management answers, how often it was asked and with which device. */
static int pm_answer;
static unsigned suspend_calls;
static unsigned resume_calls;
static struct xe_device *pm_device;

/* The stubs the driver's source calls; the test reaches only the data lookup and the power management. */
void *
drv_pci_device_driver_data(const struct drv_pci_device *pci)
{
	(void)pci;
	return stub_device;
}

int
drv_xe_device_suspend(struct xe_device *device)
{
	suspend_calls++;
	pm_device = device;
	return pm_answer;
}

int
drv_xe_device_resume(struct xe_device *device)
{
	resume_calls++;
	pm_device = device;
	return pm_answer;
}

void
kern_logf(const char *format, ...)
{
	(void)format;
}

void
kern_logf_debug(enum kern_log_class log_class, const char *format, ...)
{
	(void)log_class;
	(void)format;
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
void drv_xe_rpm_init(struct xe_rpm *rpm, const struct xe_rpm_ops *ops, void *context, unsigned delay_ms) { (void)rpm; (void)ops; (void)context; (void)delay_ms; }
int drv_xe_rpm_disable(struct xe_rpm *rpm) { (void)rpm; return 0; }
int drv_xe_device_runtime_suspend(struct xe_device *device) { (void)device; return 0; }
int drv_xe_device_runtime_resume(struct xe_device *device) { (void)device; return 0; }
void spin_init(struct spinlock *lock, enum lock_rank rank, const char *name) { (void)lock; (void)rank; (void)name; }
int mutex_init(struct mutex *mutex, enum lock_rank rank, const char *name) { (void)mutex; (void)rank; (void)name; return 0; }
void *kern_calloc(size_t count, size_t size) { (void)count; (void)size; return NULL; }
void kern_free(void *memory) { (void)memory; }

/* The answers the power management gives, each passed back as it is. */
static const int answers[] = { 0, EBUSY, EIO };

int
main(void)
{
	static struct xe_device device;
	unsigned failures = 0U;
	unsigned index;
	int result;

	for (index = 0U; index < sizeof(answers) / sizeof(answers[0]); index++) {
		stub_device = &device;
		pm_answer = answers[index];

		suspend_calls = 0U;
		pm_device = NULL;
		result = xe_suspend(NULL);
		if (result != answers[index] || suspend_calls != 1U || pm_device != &device) {
			printf("FAIL suspend: result %d (want %d), calls %u\n", result, answers[index], suspend_calls);
			failures++;
		}

		resume_calls = 0U;
		pm_device = NULL;
		result = xe_resume(NULL);
		if (result != answers[index] || resume_calls != 1U || pm_device != &device) {
			printf("FAIL resume: result %d (want %d), calls %u\n", result, answers[index], resume_calls);
			failures++;
		}
	}

	/* A function with no driver data sleeps and wakes without asking the power management. */
	stub_device = NULL;
	pm_answer = EIO;
	suspend_calls = 0U;
	resume_calls = 0U;
	result = xe_suspend(NULL);
	if (result != 0 || suspend_calls != 0U) {
		printf("FAIL suspend without driver data: result %d, calls %u\n", result, suspend_calls);
		failures++;
	}
	result = xe_resume(NULL);
	if (result != 0 || resume_calls != 0U) {
		printf("FAIL resume without driver data: result %d, calls %u\n", result, resume_calls);
		failures++;
	}

	if (failures != 0U) {
		printf("FAIL %u\n", failures);
		return 1;
	}
	printf("PASS xe suspend and resume entries (%u answers + no data)\n",
	    (unsigned)(sizeof(answers) / sizeof(answers[0])));
	return 0;
}
