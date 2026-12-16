/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The fake PCI binding and power calls.  See fake-pci.h.
 */

#include <errno.h>
#include <pthread.h>
#include <string.h>

#include "fake-kern.h"
#include "fake-pci.h"

static const struct drv_pci_driver *registered;
static int freeze_enabled = 1;
static int frozen;
static int suspend_failed;
static int suspended;
static pthread_mutex_t freeze_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t freeze_cond = PTHREAD_COND_INITIALIZER;

void
fake_pci_reset(void)
{
	pthread_mutex_lock(&freeze_mutex);
	registered = NULL;
	freeze_enabled = 1;
	frozen = 0;
	suspend_failed = 0;
	suspended = 0;
	pthread_cond_broadcast(&freeze_cond);
	pthread_mutex_unlock(&freeze_mutex);
}

int
drv_pci_driver_register(
	struct drv_pci_driver *driver)
{
	if (driver == NULL)
		return EINVAL;
	if (registered != NULL) {
		fake_fail(__FILE__, __LINE__, "a second PCI driver "
			  "registered");
		return EBUSY;
	}
	registered = driver;
	return 0;
}

int
drv_pci_driver_unregister(
	struct drv_pci_driver *driver)
{
	if (driver == NULL || registered != driver)
		return EINVAL;
	registered = NULL;
	return 0;
}

const struct drv_pci_driver *
fake_pci_driver(void)
{
	return registered;
}

void
fake_pci_set_freeze(
	int enable)
{
	freeze_enabled = enable;
}

int
fake_pci_frozen(void)
{
	return frozen;
}

void
fake_pci_user_checkpoint(void)
{
	pthread_mutex_lock(&freeze_mutex);
	while (frozen)
		pthread_cond_wait(&freeze_cond, &freeze_mutex);
	pthread_mutex_unlock(&freeze_mutex);
}

int
fake_pci_attach(
	struct drv_pci_device *device,
	size_t id_index)
{
	if (registered == NULL || registered->attach == NULL ||
	    id_index >= registered->id_count)
		return EINVAL;
	return registered->attach(device, &registered->ids[id_index]);
}

int
fake_pci_detach(
	struct drv_pci_device *device,
	unsigned flags)
{
	if (registered == NULL || registered->detach == NULL)
		return EINVAL;
	if ((flags & ~(DRV_PCI_DETACH_FORCE | DRV_PCI_DETACH_QUIET)) != 0)
		fake_fail(__FILE__, __LINE__, "detach with unknown flags "
			  "0x%x", flags);
	return registered->detach(device, flags);
}

int
fake_pci_suspend(
	struct drv_pci_device *device)
{
	int error;

	if (registered == NULL || registered->suspend == NULL)
		return ENOTSUP;
	if (freeze_enabled) {
		pthread_mutex_lock(&freeze_mutex);
		frozen = 1;
		pthread_mutex_unlock(&freeze_mutex);
	}
	error = registered->suspend(device);
	suspend_failed = error != 0;
	suspended = error == 0;
	if (error != 0 && freeze_enabled) {
		/* A failed suspend ends the freeze: nothing is resumed. */
		pthread_mutex_lock(&freeze_mutex);
		frozen = 0;
		pthread_cond_broadcast(&freeze_cond);
		pthread_mutex_unlock(&freeze_mutex);
	}
	return error;
}

int
fake_pci_resume(
	struct drv_pci_device *device)
{
	int error;

	if (registered == NULL || registered->resume == NULL)
		return ENOTSUP;
	if (suspend_failed || !suspended) {
		suspend_failed = 0;
		return 0;
	}
	suspended = 0;
	error = registered->resume(device);
	if (error == ESTALE) {
		fake_fail(__FILE__, __LINE__, "resume returned ESTALE");
		error = registered->detach(device, 0);
	}
	if (freeze_enabled) {
		pthread_mutex_lock(&freeze_mutex);
		frozen = 0;
		pthread_cond_broadcast(&freeze_cond);
		pthread_mutex_unlock(&freeze_mutex);
	}
	return error;
}
