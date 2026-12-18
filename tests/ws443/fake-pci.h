/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A fake of the PCI bus's driver binding and power calls.
 *
 * It records the driver a module registers and drives the driver's
 * entry points the way the kernel's PCI power code does: a suspend that
 * returns an error is not followed by a resume of that function; a resume
 * that returns ESTALE leads to a detach with flags 0 (the function is
 * reprobed), and this driver never returns ESTALE, so it is a failure; a
 * detach with flags other than the ones the kernel passes is a failure.
 *
 * The freeze model is the default: from the start of the suspend to the end
 * of the resume the test's user threads (the holders of /dev/dsp, the
 * callers of close and poll) are stopped at their checkpoints, while threads
 * inside the kernel (the worker, a caller waiting in prepare or start) run.
 * fake_pci_set_freeze(0) turns the freeze off for a test of the mode in which
 * devices are suspended without freezing the processes.
 */

#ifndef ACE_TEST_FAKE_PCI_H
#define ACE_TEST_FAKE_PCI_H

#include <stddef.h>
#include <stdint.h>

#include <drivers/pci/pci.h>

/*
 * Forgets the registered driver and thaws.
 */
void
fake_pci_reset(void);

/*
 * The driver the module registered, NULL when none.
 */
const struct drv_pci_driver *
fake_pci_driver(void);

/*
 * Attaches the registered driver to a function the test made, with an id of
 * the driver's table.  Returns the error of attach.
 */
int
fake_pci_attach(
	struct drv_pci_device *device,
	size_t id_index);

/*
 * Binds the registered driver to a function the way the PCI core does: picks
 * the first row of the driver's table that the function matches (vendor,
 * device, subsystem and class under the row's mask), asks the driver's match
 * about it and, when the score is above zero, attaches with that row.
 *
 * Returns the score: DRV_PCI_MATCH_NONE when no row matches or the driver's
 * match refuses.  *attach_error, when not NULL, gets the error of attach, or
 * 0 when attach was not called.  EINVAL in *attach_error means no driver is
 * registered.
 */
int
fake_pci_probe(
	struct drv_pci_device *device,
	int *attach_error);

/*
 * Detaches the function with the flags the kernel's detach uses.
 */
int
fake_pci_detach(
	struct drv_pci_device *device,
	unsigned flags);

/*
 * Suspends and resumes the attached function the way the power code does.
 * suspend returns the error of the driver's suspend; resume returns the error
 * of the driver's resume, or 0 without calling it when the suspend failed.
 */
int
fake_pci_suspend(
	struct drv_pci_device *device);

int
fake_pci_resume(
	struct drv_pci_device *device);

/*
 * Turns the freeze model on (the default) or off.
 */
void
fake_pci_set_freeze(
	int enable);

/*
 * A checkpoint of a test's user thread: blocks while the freeze holds.
 */
void
fake_pci_user_checkpoint(void);

/*
 * Tells whether the freeze holds now.
 */
int
fake_pci_frozen(void);

/*
 * The PCI configuration space of the one function the tests use.
 *
 * It is 4096 bytes of plain memory behind drv_pci_device_config_read8,
 * read16, read32, write8, write16 and write32.  Every access is traced.  An
 * access that is misaligned for its width or ends beyond the space is a test
 * failure.  fake_pci_reset() clears the space and the trace.
 */
#define FAKE_PCI_CONFIG_SIZE 4096U

struct fake_pci_config_access {
	unsigned write;
	unsigned width;
	unsigned offset;
	uint32_t value;
};

void
fake_pci_config_reset(void);

void
fake_pci_config_set32(
	unsigned offset,
	uint32_t value);

uint32_t
fake_pci_config_get32(
	unsigned offset);

/*
 * Makes the nth next configuration access fail with the error (1 is the next
 * access).  An nth of 0 turns the injection off.
 */
void
fake_pci_config_fail_nth(
	unsigned nth,
	int error);

size_t
fake_pci_config_count(void);

const struct fake_pci_config_access *
fake_pci_config_at(
	size_t index);

/*
 * A fake PCI function with the calls the driver's attach and detach use.
 *
 * The test fills the identity and the BARs, and the fake keeps what the
 * driver acquired so a test can tell whether everything was given back.  The
 * mapped BAR0 is a block of memory whose accesses go to the handler the test
 * installs with fake_mmio_set (kern_mmio_read8 and the others dispatch to
 * it).  The fallible calls (save_enable_state, enable_memory, bar,
 * claim_bar, map_bar, set_bus_master, set_dma_bits, allocate_irqs and
 * establish_irq) are counted together; fake_pci_fail_nth makes the nth
 * counted call fail.
 */
#define FAKE_PCI_BARS 6U

struct drv_pci_device {
	uint16_t vendor;
	uint16_t product;
	uint16_t subvendor;
	uint16_t subproduct;
	uint32_t class_code;
	struct drv_pci_address address;
	struct drv_pci_bar bars[FAKE_PCI_BARS];
	void *driver_data;

	/* What the driver holds now. */
	unsigned enable_saved;
	unsigned memory_enabled;
	unsigned claimed[FAKE_PCI_BARS];
	unsigned mapped;
	unsigned bus_master;
	unsigned dma_bits;
	unsigned irq_allocated;
	unsigned irq_established;
	drv_pci_irq_handler_t irq_handler;
	void *irq_argument;
	void *map_base;
};

/*
 * Makes the function an Intel audio controller of Lunar Lake with a memory
 * BAR0 of the given size (BAR4 absent).
 */
void
fake_pci_device_init(
	struct drv_pci_device *device,
	uint64_t bar0_size);

/*
 * Counts what the driver still holds: the saved enable state, the memory
 * enable, claimed BARs, mappings, bus mastering, allocated and established
 * interrupts.  0 means everything was given back.
 */
unsigned
fake_pci_device_held(
	const struct drv_pci_device *device);

/*
 * Makes the nth next counted call fail with the error (1 is the next one);
 * an nth of 0 turns it off.  fake_pci_calls reports how many counted calls
 * have been made since the last fake_pci_reset.
 */
void
fake_pci_fail_nth(
	unsigned nth,
	int error);

unsigned
fake_pci_calls(void);

/*
 * Makes the next count calls of drv_pci_device_disestablish_irq_checked
 * return EBUSY without removing the handler.
 */
void
fake_pci_busy_disestablish(
	unsigned count);

/*
 * Installs a function called at the start of every
 * drv_pci_device_disestablish_irq_checked, so a test can look at the state of
 * the hardware and the threads at that moment.  NULL removes it.
 */
void
fake_pci_set_disestablish_hook(
	void (*hook)(void *context),
	void *context);

/*
 * Calls the established interrupt handler once, as the interrupt would.
 * Returns the handler's value, or 0 when none is established.
 */
int
fake_pci_irq_fire(
	struct drv_pci_device *device);

/*
 * The register access of the mapped BAR0.  The handler gets the width, the
 * offset from the start of the mapping and, for a write, the value; for a
 * read it returns the value.
 */
typedef uint32_t (*fake_mmio_handler_t)(
	void *context,
	int write,
	unsigned width,
	uint32_t offset,
	uint32_t value);

void
fake_mmio_set(
	fake_mmio_handler_t handler,
	void *context);

#endif
