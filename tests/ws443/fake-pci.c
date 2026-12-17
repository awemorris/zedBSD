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
#include <stdlib.h>
#include <string.h>

#include <kern/device-io.h>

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
	fake_pci_fail_nth(0, 0);
	fake_pci_busy_disestablish(0);
	fake_mmio_set(NULL, NULL);
	fake_pci_set_disestablish_hook(NULL, NULL);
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
fake_pci_probe(
	struct drv_pci_device *device,
	int *attach_error)
{
	const struct drv_pci_id *row;
	size_t index;
	int score;

	if (attach_error != NULL)
		*attach_error = 0;
	if (registered == NULL || registered->match == NULL ||
	    registered->attach == NULL) {
		if (attach_error != NULL)
			*attach_error = EINVAL;
		return DRV_PCI_MATCH_NONE;
	}

	/* The first row that matches, by the core's rule. */
	row = NULL;
	for (index = 0; index < registered->id_count; index++) {
		const struct drv_pci_id *i = &registered->ids[index];

		if ((i->vendor == DRV_PCI_ANY_ID || i->vendor == device->vendor) &&
		    (i->device == DRV_PCI_ANY_ID || i->device == device->product) &&
		    (i->subvendor == DRV_PCI_ANY_ID || i->subvendor == device->subvendor) &&
		    (i->subdevice == DRV_PCI_ANY_ID || i->subdevice == device->subproduct) &&
		    ((device->class_code & i->class_mask) == (i->class_code & i->class_mask))) {
			row = i;
			break;
		}
	}
	if (row == NULL)
		return DRV_PCI_MATCH_NONE;

	score = registered->match(device, row);
	if (score <= 0)
		return DRV_PCI_MATCH_NONE;
	if (attach_error != NULL)
		*attach_error = registered->attach(device, row);
	else
		(void)registered->attach(device, row);
	return score;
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

/*
 * The fake function and its resources.
 */
static unsigned call_count;
static unsigned call_fail_nth;
static int call_fail_error;
static unsigned busy_disestablish;
static void (*disestablish_hook)(void *context);
static void *disestablish_context;
static const volatile uint8_t *mmio_base;
static fake_mmio_handler_t mmio_handler;
static void *mmio_context;

/* Counts a fallible call and returns the injected error when it is the nth. */
static int
call_inject(void)
{
	int error;

	error = 0;
	pthread_mutex_lock(&config_mutex);
	call_count++;
	if (call_fail_nth != 0 && --call_fail_nth == 0)
		error = call_fail_error;
	pthread_mutex_unlock(&config_mutex);
	return error;
}

void
fake_pci_fail_nth(
	unsigned nth,
	int error)
{
	pthread_mutex_lock(&config_mutex);
	call_fail_nth = nth;
	call_fail_error = error;
	pthread_mutex_unlock(&config_mutex);
}

unsigned
fake_pci_calls(void)
{
	return call_count;
}

void
fake_pci_busy_disestablish(
	unsigned count)
{
	busy_disestablish = count;
}

void
fake_pci_set_disestablish_hook(
	void (*hook)(void *context),
	void *context)
{
	disestablish_hook = hook;
	disestablish_context = context;
}

void
fake_mmio_set(
	fake_mmio_handler_t handler,
	void *context)
{
	mmio_handler = handler;
	mmio_context = context;
}

void
fake_pci_device_init(
	struct drv_pci_device *device,
	uint64_t bar0_size)
{
	memset(device, 0, sizeof(*device));
	device->vendor = 0x8086;
	device->product = 0xA828;
	device->subvendor = 0x17AA;
	device->subproduct = 0x233B;
	device->class_code = 0x040100;
	device->address.segment = 0;
	device->address.bus = 0;
	device->address.device = 0x1F;
	device->address.function = 3;
	device->bars[0].index = 0;
	device->bars[0].type = DRV_PCI_BAR_MEMORY64;
	device->bars[0].bus_address = 0x6000000000ULL;
	device->bars[0].size = bar0_size;
	device->bars[4].index = 4;
	device->bars[4].type = DRV_PCI_BAR_NONE;
	call_count = 0;
	call_fail_nth = 0;
	busy_disestablish = 0;
}

unsigned
fake_pci_device_held(
	const struct drv_pci_device *device)
{
	unsigned held;
	unsigned index;

	held = device->enable_saved + device->memory_enabled +
	    device->mapped + device->bus_master + device->irq_allocated +
	    device->irq_established;
	for (index = 0; index < FAKE_PCI_BARS; index++)
		held += device->claimed[index];
	return held;
}

int
drv_pci_device_save_enable_state(
	struct drv_pci_device *d,
	struct drv_pci_enable_state *state)
{
	int error;

	error = call_inject();
	if (error != 0)
		return error;
	state->private_data[0] = 1;
	d->enable_saved = 1;
	return 0;
}

int
drv_pci_device_restore_enable_state(
	struct drv_pci_device *d,
	struct drv_pci_enable_state *state)
{
	(void)state;
	d->enable_saved = 0;
	d->memory_enabled = 0;
	return 0;
}

int
drv_pci_device_enable_memory(
	struct drv_pci_device *d)
{
	int error;

	error = call_inject();
	if (error != 0)
		return error;
	d->memory_enabled = 1;
	return 0;
}

int
drv_pci_device_bar(
	const struct drv_pci_device *d,
	unsigned i,
	struct drv_pci_bar *b)
{
	int error;

	error = call_inject();
	if (error != 0)
		return error;
	if (i >= FAKE_PCI_BARS)
		return EINVAL;
	*b = d->bars[i];
	return 0;
}

int
drv_pci_device_claim_bar(
	struct drv_pci_device *d,
	unsigned i)
{
	int error;

	error = call_inject();
	if (error != 0)
		return error;
	if (i >= FAKE_PCI_BARS || d->claimed[i] != 0) {
		fake_fail(__FILE__, __LINE__, "claim of BAR %u", i);
		return EBUSY;
	}
	d->claimed[i] = 1;
	return 0;
}

void
drv_pci_device_release_bar(
	struct drv_pci_device *d,
	unsigned i)
{
	if (i >= FAKE_PCI_BARS || d->claimed[i] == 0) {
		fake_fail(__FILE__, __LINE__, "release of BAR %u not "
			  "claimed", i);
		return;
	}
	d->claimed[i] = 0;
}

int
drv_pci_device_map_bar(
	struct drv_pci_device *d,
	unsigned i,
	unsigned f,
	struct drv_pci_mapping *m)
{
	int error;

	(void)f;
	error = call_inject();
	if (error != 0)
		return error;
	if (i >= FAKE_PCI_BARS || d->mapped != 0 || d->claimed[i] == 0) {
		fake_fail(__FILE__, __LINE__, "map of BAR %u", i);
		return EINVAL;
	}
	d->map_base = calloc(1, (size_t)d->bars[i].size);
	if (d->map_base == NULL)
		return ENOMEM;
	memset(m, 0, sizeof(*m));
	m->address = d->map_base;
	m->physical_address = d->bars[i].bus_address;
	m->size = (size_t)d->bars[i].size;
	m->type = d->bars[i].type;
	mmio_base = d->map_base;
	d->mapped = 1;
	return 0;
}

void
drv_pci_device_unmap_bar(
	struct drv_pci_device *d,
	struct drv_pci_mapping *m)
{
	if (d->mapped == 0 || m->address != d->map_base) {
		fake_fail(__FILE__, __LINE__, "unmap of a mapping not held");
		return;
	}
	free(d->map_base);
	d->map_base = NULL;
	mmio_base = NULL;
	d->mapped = 0;
	m->address = NULL;
}

#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc99-extensions"
#endif
int
drv_pci_device_set_bus_master(
	struct drv_pci_device *d,
	bool on)
{
	int error;

	if (on) {
		error = call_inject();
		if (error != 0)
			return error;
	}
	d->bus_master = on ? 1U : 0U;
	return 0;
}
#ifdef __clang__
#pragma clang diagnostic pop
#endif

int
drv_pci_device_set_dma_bits(
	struct drv_pci_device *d,
	unsigned bits)
{
	int error;

	error = call_inject();
	if (error != 0)
		return error;
	d->dma_bits = bits;
	return 0;
}

int
drv_pci_device_allocate_irqs(
	struct drv_pci_device *d,
	unsigned flags,
	unsigned min,
	unsigned max,
	struct drv_pci_irq *i,
	unsigned *n)
{
	int error;

	(void)flags;
	(void)min;
	(void)max;
	error = call_inject();
	if (error != 0)
		return error;
	memset(i, 0, sizeof(*i));
	i->type = DRV_PCI_IRQ_MSI;
	*n = 1;
	d->irq_allocated = 1;
	return 0;
}

void
drv_pci_device_free_irqs(
	struct drv_pci_device *d,
	struct drv_pci_irq *i,
	unsigned n)
{
	(void)i;
	(void)n;
	if (d->irq_established != 0)
		fake_fail(__FILE__, __LINE__, "interrupts freed while the "
			  "handler is established");
	d->irq_allocated = 0;
}

int
drv_pci_device_establish_irq(
	struct drv_pci_device *d,
	const struct drv_pci_irq *i,
	drv_pci_irq_handler_t h,
	void *a,
	const char *n,
	void **result)
{
	int error;

	(void)i;
	(void)n;
	error = call_inject();
	if (error != 0)
		return error;
	d->irq_handler = h;
	d->irq_argument = a;
	d->irq_established = 1;
	*result = d;
	return 0;
}

int
drv_pci_device_disestablish_irq_checked(
	struct drv_pci_device *d,
	void *cookie)
{
	if (cookie != d)
		return EINVAL;
	if (disestablish_hook != NULL)
		disestablish_hook(disestablish_context);
	if (busy_disestablish != 0) {
		busy_disestablish--;
		return EBUSY;
	}
	d->irq_established = 0;
	d->irq_handler = NULL;
	return 0;
}

int
fake_pci_irq_fire(
	struct drv_pci_device *device)
{
	if (device->irq_established == 0 || device->irq_handler == NULL)
		return 0;
	return device->irq_handler(device->irq_argument);
}

int
drv_pci_device_set_driver_data(
	struct drv_pci_device *d,
	void *p)
{
	d->driver_data = p;
	return 0;
}

void *
drv_pci_device_driver_data(
	const struct drv_pci_device *d)
{
	return d->driver_data;
}

/*
 * The DMA owner of the function.  The fake allocator never looks at it, so a
 * static object stands in for it; every function has the same one.
 */
static char fake_dma_owner;

struct drv_dma_device *
drv_pci_device_dma(
	struct drv_pci_device *d)
{
	(void)d;
	return (struct drv_dma_device *)&fake_dma_owner;
}

void
drv_pci_device_address(
	const struct drv_pci_device *d,
	struct drv_pci_address *a)
{
	*a = d->address;
}

uint16_t
drv_pci_device_vendor(
	const struct drv_pci_device *d)
{
	return d->vendor;
}

uint16_t
drv_pci_device_product(
	const struct drv_pci_device *d)
{
	return d->product;
}

uint16_t
drv_pci_device_subvendor(
	const struct drv_pci_device *d)
{
	return d->subvendor;
}

uint16_t
drv_pci_device_subproduct(
	const struct drv_pci_device *d)
{
	return d->subproduct;
}

uint32_t
drv_pci_device_class(
	const struct drv_pci_device *d)
{
	return d->class_code;
}

/*
 * The register access of the mapped window: the address is turned into an
 * offset from the start of the mapping and handed to the test's handler.
 */
static uint32_t
mmio_access(
	const volatile void *address,
	int write,
	unsigned width,
	uint32_t value)
{
	const volatile uint8_t *base;

	base = mmio_base;
	if (base == NULL || mmio_handler == NULL ||
	    (const volatile uint8_t *)address < base) {
		fake_fail(__FILE__, __LINE__, "register access outside the "
			  "mapping");
		return 0xFFFFFFFFU;
	}
	return mmio_handler(mmio_context, write, width,
			    (uint32_t)((const volatile uint8_t *)address - base),
			    value);
}

uint8_t
kern_mmio_read8(const volatile void *address)
{
	return (uint8_t)mmio_access(address, 0, 1, 0);
}

uint16_t
kern_mmio_read16(const volatile void *address)
{
	return (uint16_t)mmio_access(address, 0, 2, 0);
}

uint32_t
kern_mmio_read32(const volatile void *address)
{
	return mmio_access(address, 0, 4, 0);
}

void
kern_mmio_write8(volatile void *address, uint8_t value)
{
	(void)mmio_access(address, 1, 1, value);
}

void
kern_mmio_write16(volatile void *address, uint16_t value)
{
	(void)mmio_access(address, 1, 2, value);
}

void
kern_mmio_write32(volatile void *address, uint32_t value)
{
	(void)mmio_access(address, 1, 4, value);
}
