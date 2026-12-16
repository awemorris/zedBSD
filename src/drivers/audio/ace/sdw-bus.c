/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The SoundWire bus of the Intel ACE audio driver.
 */

#include <stddef.h>

#include <uapi/errno.h>

#include "sdw-bus.h"
#include "sdw-bus-locked.h"

/*
 * Initialises the bus and binds its manager.
 *
 * The function has no implementation yet and does nothing.
 */
int
sdw_bus_init(
	struct sdw_bus *bus,
	struct sdw_cdns *cdns,
	const struct drv_ace_io *io,
	uint32_t cdns_base,
	const struct sdw_bus_hooks *hooks)
{
	(void)bus;
	(void)cdns;
	(void)io;
	(void)cdns_base;
	(void)hooks;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Starts the manager and resets the bus's view of the peripherals.
 *
 * The function has no implementation yet and does nothing.
 */
int
sdw_bus_start(
	struct sdw_bus *bus,
	const struct sdw_bus_shape *shape)
{
	(void)bus;
	(void)shape;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Stops the manager.
 *
 * The function has no implementation yet and does nothing.
 */
void
sdw_bus_stop(
	struct sdw_bus *bus)
{
	(void)bus;
}

/*
 * Services the manager and updates the table of peripheral states.
 *
 * The function has no implementation yet and does nothing.
 */
int
sdw_bus_service(
	struct sdw_bus *bus,
	struct sdw_bus_changes *changes)
{
	(void)bus;
	(void)changes;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Waits for a peripheral to reach a state.
 *
 * The function has no implementation yet and does nothing.
 */
int
sdw_bus_wait_status(
	struct sdw_bus *bus,
	unsigned dev_num,
	enum sdw_dev_state want,
	unsigned timeout_ms,
	const struct ace_cancel *cancel)
{
	(void)bus;
	(void)dev_num;
	(void)want;
	(void)timeout_ms;
	(void)cancel;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Enumerates the peripheral that has attached at the default device number.
 *
 * The function has no implementation yet and does nothing.
 */
int
sdw_bus_enumerate(
	struct sdw_bus *bus,
	const struct sdw_adr *expected,
	unsigned timeout_ms,
	const struct ace_cancel *cancel,
	unsigned *dev_num)
{
	(void)bus;
	(void)expected;
	(void)timeout_ms;
	(void)cancel;
	(void)dev_num;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Reads one byte of a peripheral register.
 *
 * The function has no implementation yet and does nothing.
 */
int
sdw_bus_read8(
	struct sdw_bus *bus,
	unsigned dev_num,
	uint32_t address,
	uint8_t *value)
{
	(void)bus;
	(void)dev_num;
	(void)address;
	(void)value;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Writes one byte of a peripheral register.
 *
 * The function has no implementation yet and does nothing.
 */
int
sdw_bus_write8(
	struct sdw_bus *bus,
	unsigned dev_num,
	uint32_t address,
	uint8_t value)
{
	(void)bus;
	(void)dev_num;
	(void)address;
	(void)value;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Reads a 32-bit peripheral register.
 *
 * The function has no implementation yet and does nothing.
 */
int
sdw_bus_read32(
	struct sdw_bus *bus,
	unsigned dev_num,
	uint32_t address,
	uint32_t *value)
{
	(void)bus;
	(void)dev_num;
	(void)address;
	(void)value;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Writes a 32-bit peripheral register.
 *
 * The function has no implementation yet and does nothing.
 */
int
sdw_bus_write32(
	struct sdw_bus *bus,
	unsigned dev_num,
	uint32_t address,
	uint32_t value)
{
	(void)bus;
	(void)dev_num;
	(void)address;
	(void)value;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Writes a 32-bit register without looking at the answer.
 *
 * The function has no implementation yet and does nothing.
 */
void
sdw_bus_write32_unchecked(
	struct sdw_bus *bus,
	unsigned dev_num,
	uint32_t address,
	uint32_t value)
{
	(void)bus;
	(void)dev_num;
	(void)address;
	(void)value;
}

/*
 * Writes a sequence of registers back to back.
 *
 * The function has no implementation yet and does nothing.
 */
int
sdw_bus_write_seq(
	struct sdw_bus *bus,
	unsigned dev_num,
	const struct sdw_seq_step *steps,
	unsigned count)
{
	(void)bus;
	(void)dev_num;
	(void)steps;
	(void)count;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Marks a peripheral's page cache unknown.
 *
 * The function has no implementation yet and does nothing.
 */
void
sdw_bus_forget_page(
	struct sdw_bus *bus,
	unsigned dev_num)
{
	(void)bus;
	(void)dev_num;
}

/*
 * Configures a manager data interface.
 *
 * The function has no implementation yet and does nothing.
 */
int
sdw_bus_pdi_config(
	struct sdw_bus *bus,
	unsigned pdi,
	unsigned channels,
	int capture)
{
	(void)bus;
	(void)pdi;
	(void)channels;
	(void)capture;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Reads the pending interrupt bits of a peripheral that asked for service.
 *
 * The function has no implementation yet and does nothing.
 */
int
sdw_bus_alert_read(
	struct sdw_bus *bus,
	unsigned dev_num,
	uint8_t *int1)
{
	(void)bus;
	(void)dev_num;
	(void)int1;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Acknowledges interrupt bits of a peripheral.
 *
 * The function has no implementation yet and does nothing.
 */
int
sdw_bus_alert_ack(
	struct sdw_bus *bus,
	unsigned dev_num,
	uint8_t bits,
	int *still)
{
	(void)bus;
	(void)dev_num;
	(void)bits;
	(void)still;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Reads how many times a peripheral has been enumerated.
 *
 * The function has no implementation yet and does nothing.
 */
unsigned
sdw_bus_generation(
	struct sdw_bus *bus,
	unsigned dev_num)
{
	(void)bus;
	(void)dev_num;

	/* Reports that the operation is not available. */
	return 0;
}

/*
 * Takes the bus lock.
 *
 * The function has no implementation yet and does nothing.
 */
void
sdw_bus_lock(
	struct sdw_bus *bus)
{
	(void)bus;
}

/*
 * Releases the bus lock.
 *
 * The function has no implementation yet and does nothing.
 */
void
sdw_bus_unlock(
	struct sdw_bus *bus)
{
	(void)bus;
}

/*
 * Reads one byte of a peripheral register that needs no paging.
 *
 * The function has no implementation yet and does nothing.
 */
int
sdw_bus_read8_locked(
	struct sdw_bus *bus,
	unsigned dev_num,
	uint32_t address,
	uint8_t *value)
{
	(void)bus;
	(void)dev_num;
	(void)address;
	(void)value;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Writes one byte of a peripheral register that needs no paging.
 *
 * The function has no implementation yet and does nothing.
 */
int
sdw_bus_write8_locked(
	struct sdw_bus *bus,
	unsigned dev_num,
	uint32_t address,
	uint8_t value)
{
	(void)bus;
	(void)dev_num;
	(void)address;
	(void)value;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Writes a byte to every peripheral at once.
 *
 * The function has no implementation yet and does nothing.
 */
int
sdw_bus_broadcast_locked(
	struct sdw_bus *bus,
	uint32_t address,
	uint8_t value,
	int ssp)
{
	(void)bus;
	(void)address;
	(void)value;
	(void)ssp;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Reads the state of a peripheral.
 *
 * The function has no implementation yet and does nothing.
 */
enum sdw_dev_state
sdw_bus_dev_state_locked(
	struct sdw_bus *bus,
	unsigned dev_num)
{
	(void)bus;
	(void)dev_num;

	/* Reports that the operation is not available. */
	return (enum sdw_dev_state)0;
}

/*
 * Reads the epoch of the bus.
 *
 * The function has no implementation yet and does nothing.
 */
unsigned
sdw_bus_epoch_locked(
	struct sdw_bus *bus)
{
	(void)bus;

	/* Reports that the operation is not available. */
	return 0;
}

/*
 * Borrows the manager so the data port layer can write its port registers.
 *
 * The function has no implementation yet and does nothing.
 */
struct sdw_cdns *
sdw_bus_cdns_locked(
	struct sdw_bus *bus)
{
	(void)bus;

	/* Reports that the operation is not available. */
	return NULL;
}
