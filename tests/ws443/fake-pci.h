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

#endif
