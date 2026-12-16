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
	fake_pci_config_reset();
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

/*
 * The configuration space.
 */
#define CONFIG_TRACE_MAX 256U

static uint8_t config_space[FAKE_PCI_CONFIG_SIZE];
static struct fake_pci_config_access config_trace[CONFIG_TRACE_MAX];
static size_t config_trace_count;
static unsigned config_fail_nth;
static int config_fail_error;
static pthread_mutex_t config_mutex = PTHREAD_MUTEX_INITIALIZER;

void
fake_pci_config_reset(void)
{
	pthread_mutex_lock(&config_mutex);
	memset(config_space, 0, sizeof(config_space));
	config_trace_count = 0;
	config_fail_nth = 0;
	config_fail_error = 0;
	pthread_mutex_unlock(&config_mutex);
}

void
fake_pci_config_set32(
	unsigned offset,
	uint32_t value)
{
	if (offset + 4U > FAKE_PCI_CONFIG_SIZE)
		return;
	memcpy(config_space + offset, &value, 4);
}

uint32_t
fake_pci_config_get32(
	unsigned offset)
{
	uint32_t value;

	value = 0;
	if (offset + 4U <= FAKE_PCI_CONFIG_SIZE)
		memcpy(&value, config_space + offset, 4);
	return value;
}

void
fake_pci_config_fail_nth(
	unsigned nth,
	int error)
{
	pthread_mutex_lock(&config_mutex);
	config_fail_nth = nth;
	config_fail_error = error;
	pthread_mutex_unlock(&config_mutex);
}

size_t
fake_pci_config_count(void)
{
	return config_trace_count;
}

const struct fake_pci_config_access *
fake_pci_config_at(
	size_t index)
{
	return index < config_trace_count ? &config_trace[index] : NULL;
}

/*
 * One configuration access: the common part of the six calls.
 */
static int
config_access(
	struct drv_pci_device *device,
	unsigned write,
	unsigned width,
	unsigned offset,
	uint32_t *value)
{
	struct fake_pci_config_access *entry;
	int error;

	if (device == NULL || value == NULL)
		return EINVAL;
	if (offset % width != 0 || offset + width > FAKE_PCI_CONFIG_SIZE) {
		fake_fail(__FILE__, __LINE__, "bad configuration access: "
			  "offset 0x%x width %u", offset, width);
		return EINVAL;
	}
	pthread_mutex_lock(&config_mutex);
	error = 0;
	if (config_fail_nth != 0 && --config_fail_nth == 0)
		error = config_fail_error;
	if (error == 0) {
		if (write)
			memcpy(config_space + offset, value, width);
		else {
			*value = 0;
			memcpy(value, config_space + offset, width);
		}
		if (config_trace_count < CONFIG_TRACE_MAX) {
			entry = &config_trace[config_trace_count++];
			entry->write = write;
			entry->width = width;
			entry->offset = offset;
			entry->value = *value;
		}
	}
	pthread_mutex_unlock(&config_mutex);
	return error;
}

int
drv_pci_device_config_read8(
	struct drv_pci_device *d,
	unsigned o,
	uint8_t *v)
{
	uint32_t value;
	int error;

	if (v == NULL)
		return EINVAL;
	value = 0;
	error = config_access(d, 0, 1, o, &value);
	if (error == 0)
		*v = (uint8_t)value;
	return error;
}

int
drv_pci_device_config_read16(
	struct drv_pci_device *d,
	unsigned o,
	uint16_t *v)
{
	uint32_t value;
	int error;

	if (v == NULL)
		return EINVAL;
	value = 0;
	error = config_access(d, 0, 2, o, &value);
	if (error == 0)
		*v = (uint16_t)value;
	return error;
}

int
drv_pci_device_config_read32(
	struct drv_pci_device *d,
	unsigned o,
	uint32_t *v)
{
	if (v == NULL)
		return EINVAL;
	return config_access(d, 0, 4, o, v);
}

int
drv_pci_device_config_write8(
	struct drv_pci_device *d,
	unsigned o,
	uint8_t v)
{
	uint32_t value;

	value = v;
	return config_access(d, 1, 1, o, &value);
}

int
drv_pci_device_config_write16(
	struct drv_pci_device *d,
	unsigned o,
	uint16_t v)
{
	uint32_t value;

	value = v;
	return config_access(d, 1, 2, o, &value);
}

int
drv_pci_device_config_write32(
	struct drv_pci_device *d,
	unsigned o,
	uint32_t v)
{
	return config_access(d, 1, 4, o, &v);
}
