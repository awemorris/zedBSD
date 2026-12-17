/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The SoundWire bus: the single lock that protects the manager, the state of
 * every peripheral, enumeration, paged register access and the interrupt
 * path of the peripherals.
 *
 * The public functions here take the bus lock (sdw_mutex) inside and must be
 * called without it.  The functions that a caller holding the lock may use
 * are declared in sdw-bus-locked.h, which only the data port module may
 * include.  Long waits (enumeration, status waits) release the lock between
 * their reads and watch a cancel port.
 */

#ifndef SDW_BUS_H
#define SDW_BUS_H

#include <stdint.h>

#include <drivers/kapi/lock.h>

#include "ace-io.h"
#include "sdw-alloc.h"
#include "sdw-cdns.h"
#include "sdw-cmd.h"

/*
 * The states of one peripheral as the bus tracks them.
 *
 * ABSENT: not attached.  ATTACHED: attached and still at the default device
 * number.  NUMBERED: given a device number, not yet initialised.
 * INITIALIZED: initialised and usable.  ALERT: initialised and asking for
 * service.
 */
enum sdw_dev_state {
	SDW_DEV_ABSENT,
	SDW_DEV_ATTACHED,
	SDW_DEV_NUMBERED,
	SDW_DEV_INITIALIZED,
	SDW_DEV_ALERT
};

/*
 * The notifications the bus gives its owner.
 *
 * trouble is called, with the bus lock held, when three commands in a row to
 * the same peripheral timed out.  It must not sleep and may take irq_lock
 * only.  context is passed to it.
 */
struct sdw_bus_hooks {
	/* fields: begin */
	void (*trouble)(void *context, unsigned dev_num);
	void *context;
	/* fields: end */
};

/*
 * The SoundWire bus.
 *
 * One instance stands for the bus of the one link.  The lock guards every
 * other field and the manager.  It is initialised by sdw_bus_init and lives
 * as long as the controller.
 */
struct sdw_bus {
	/* fields: begin */
	struct mutex lock;
	struct sdw_cdns *cdns;
	const struct drv_ace_io *io;
	struct sdw_bus_hooks hooks;

	/* The number of the link the bus serves, for the log lines. */
	unsigned link;

	/* The frame the manager was started with, kept for the clock registers. */
	struct sdw_bus_shape shape;

	/* Nonzero from a successful start to the next stop. */
	int started;

	/* Counts the events that make a mirror of the data ports stale. */
	unsigned epoch;

	/*
	 * Changes seen while refreshing the table that no service pass has
	 * reported yet, one bit per device number.
	 */
	unsigned pending_attached;
	unsigned pending_detached;
	unsigned pending_alert;

	/*
	 * What the bus knows of each device number below the broadcast number:
	 * its state, how many times it was enumerated, the page registers it
	 * is known to hold (page_known is zero when they are unknown), and
	 * how many commands in a row timed out.
	 */
	struct {
		enum sdw_dev_state state;
		unsigned generation;
		int page_known;
		uint8_t page1;
		uint8_t page2;
		unsigned timeouts;

		/*
		 * The interrupt sources of the peripheral's control port the
		 * driver of the peripheral wants on besides the parity error
		 * and the bus clash.  Set by sdw_bus_dev_props and kept across
		 * a start.
		 */
		uint8_t int1_extra;
	} dev[SDW_DEV_BROADCAST];
	/* fields: end */
};

/*
 * The changes one service pass found.
 *
 * One instance is filled by sdw_bus_service and describes which peripherals
 * attached, detached or raised an alert.
 */
struct sdw_bus_changes {
	/* fields: begin */
	unsigned reserved;

	/*
	 * One bit per device number: attached at the default number or
	 * numbered, gone, or asking for service.
	 */
	unsigned attached;
	unsigned detached;
	unsigned alert;
	/* fields: end */
};

/*
 * Initialises the bus and binds its manager.
 *
 * Input: bus and cdns are not NULL; io is not NULL and outlives the bus;
 * cdns_base is the offset of the manager's window; hooks is not NULL.
 * Output: the bus lock is initialised and the manager is bound to it.
 * Precondition: called once from attach, before any other function.
 * Errors: EINVAL for a NULL argument.
 * Spec: none.
 * Untrusted input: not applicable.
 * Locks: none; called without any lock.
 */
int
sdw_bus_init(
	struct sdw_bus *bus,
	struct sdw_cdns *cdns,
	const struct drv_ace_io *io,
	uint32_t cdns_base,
	const struct sdw_bus_hooks *hooks);

/*
 * Starts the manager and resets the bus's view of the peripherals.
 *
 * Input: bus is initialised; shape describes the frame.
 * Output: on success the manager runs, every peripheral's page cache is
 * unknown, the data port mirror is idle, and the bank is 0 or the active
 * bank the manager reports.  The epoch is incremented.
 * Precondition: the link is powered.
 * Errors: those of sdw_cdns_setup.
 * Spec: none.
 * Untrusted input: not applicable.
 * Locks: takes sdw_mutex; the caller holds none of sdw_mutex or irq_lock.
 */
int
sdw_bus_start(
	struct sdw_bus *bus,
	const struct sdw_bus_shape *shape);

/*
 * Stops the manager.
 *
 * Input: bus is initialised.
 * Output: the manager's interrupts are masked.
 * Precondition: none.
 * Errors: none.
 * Spec: none.
 * Untrusted input: not applicable.
 * Locks: takes sdw_mutex.
 */
void
sdw_bus_stop(
	struct sdw_bus *bus);

/*
 * Services the manager and updates the table of peripheral states.
 *
 * Input: bus is started; changes is not NULL.
 * Output: on success the manager's pending causes are served and the peripheral
 * state table is updated from the current status (even when no interrupt
 * cause is pending); changes describes what changed.
 * Precondition: called only from the worker.
 * Errors: EINVAL for a NULL argument, and those of the manager's service.
 * Spec: none.
 * Untrusted input: not applicable.
 * Locks: takes sdw_mutex.
 */
int
sdw_bus_service(
	struct sdw_bus *bus,
	struct sdw_bus_changes *changes);

/*
 * Waits for a peripheral to reach a state.
 *
 * Input: bus is started; dev_num is the device number; want is the state;
 * timeout_ms is the deadline; cancel may be NULL.
 * Output: returns 0 when the peripheral's state matches want.  The lock is
 * held only for each single read.
 * Precondition: the caller may sleep.
 * Errors: ETIMEDOUT when the state is not reached, ECANCELED when a stop is
 * requested (checked at least every 100 ms), EINVAL for a bad argument.
 * Spec: none.
 * Untrusted input: the wait is bounded by the deadline.
 * Locks: takes sdw_mutex for each read; the caller holds none.
 */
int
sdw_bus_wait_status(
	struct sdw_bus *bus,
	unsigned dev_num,
	enum sdw_dev_state want,
	unsigned timeout_ms,
	const struct ace_cancel *cancel);

/*
 * Enumerates the peripheral that has attached at the default device number.
 *
 * Input: bus is started; expected is the identity the firmware describes and
 * is not NULL; timeout_ms is how long to wait for the attach; cancel may be
 * NULL; dev_num is not NULL.
 * Output: on success the peripheral has been given a device number, has had
 * its initial bus clash cleared, its interrupt mask and bus clock registers
 * set, and is INITIALIZED; *dev_num is the number; the generation of the
 * peripheral has been incremented.
 * Precondition: called only from the worker.
 * Errors: ETIMEDOUT when nothing attached, ENODEV when the attached identity
 * differs from expected, ECANCELED on a stop request, EIO or ENODATA when a
 * register access fails.
 * Spec: MIPI SoundWire 1.2 enumeration, device identification and the
 * device number register.
 * Untrusted input: identity bytes are arbitrary and are only compared.
 * Locks: takes sdw_mutex for each access; the caller holds none.
 */
int
sdw_bus_enumerate(
	struct sdw_bus *bus,
	const struct sdw_adr *expected,
	unsigned timeout_ms,
	const struct ace_cancel *cancel,
	unsigned *dev_num);

/*
 * Reads one byte of a peripheral register.
 *
 * Input: bus is started; dev_num is a numbered peripheral; address is the
 * 32-bit logical address, below 0x48000000; value is not NULL.
 * Output: on success *value is the byte.  The page registers are written first
 * when the address needs them and the page is not the cached one.
 * Precondition: none.
 * Errors: EINVAL for a bad address, a paged address on device 0 or the
 * broadcast number; EIO when the peripheral answers with an error; ENODATA
 * when it does not answer; ETIMEDOUT when the manager times out.  After EIO,
 * ENODATA or ETIMEDOUT the peripheral's page cache is unknown.
 * Spec: MIPI SoundWire 1.2 register access and address paging.
 * Untrusted input: the address is range checked.
 * Locks: takes sdw_mutex; the caller may hold ctl_mutex, amp_mutex,
 * codec_mutex and spi_mutex, and holds no sdw_mutex or irq_lock.
 */
int
sdw_bus_read8(
	struct sdw_bus *bus,
	unsigned dev_num,
	uint32_t address,
	uint8_t *value);

/*
 * Writes one byte of a peripheral register.
 *
 * Input and output as sdw_bus_read8, with value the byte to write.
 * Precondition: none.
 * Errors: as sdw_bus_read8.
 * Spec: as sdw_bus_read8.
 * Untrusted input: the address is range checked.
 * Locks: as sdw_bus_read8.
 */
int
sdw_bus_write8(
	struct sdw_bus *bus,
	unsigned dev_num,
	uint32_t address,
	uint8_t value);

/*
 * Reads a 32-bit peripheral register.
 *
 * Input: as sdw_bus_read8; value is not NULL.
 * Output: on success *value is the four bytes at address, least significant
 * byte first, read as one batch.
 * Precondition: none.
 * Errors: as sdw_bus_read8.
 * Spec: as sdw_bus_read8.
 * Untrusted input: the address is range checked, and the four bytes lie in
 * one page.
 * Locks: as sdw_bus_read8.
 */
int
sdw_bus_read32(
	struct sdw_bus *bus,
	unsigned dev_num,
	uint32_t address,
	uint32_t *value);

/*
 * Writes a 32-bit peripheral register.
 *
 * Input: as sdw_bus_read8, with value the word to write.
 * Output: on success the four bytes at address are written, least significant
 * byte first, as one batch.
 * Precondition: none.
 * Errors: as sdw_bus_read8.
 * Spec: as sdw_bus_read8.
 * Untrusted input: the address is range checked.
 * Locks: as sdw_bus_read8.
 */
int
sdw_bus_write32(
	struct sdw_bus *bus,
	unsigned dev_num,
	uint32_t address,
	uint32_t value);

/*
 * Writes a 32-bit register without looking at the answer.
 *
 * Input: as sdw_bus_write32.
 * Output: always returns after the write was sent; the peripheral's page
 * cache becomes unknown; the three-timeouts-in-a-row count is neither
 * increased nor cleared.  It is meant for the soft reset write, after which
 * the peripheral cannot be expected to answer.
 * Precondition: none.
 * Errors: none; a bad argument is ignored.
 * Spec: as sdw_bus_read8.
 * Untrusted input: the address is range checked.
 * Locks: as sdw_bus_read8.
 */
void
sdw_bus_write32_unchecked(
	struct sdw_bus *bus,
	unsigned dev_num,
	uint32_t address,
	uint32_t value);

/*
 * Writes a sequence of registers back to back.
 *
 * Input: bus is started; dev_num is a numbered peripheral; steps is an array
 * of count steps, each with a busy wait of at most 50 microseconds.
 * Output: on success every step was written in order with the bus lock held
 * throughout, so no other command, including a transfer on the peripheral's
 * SPI path, interleaves.
 * Precondition: none.
 * Errors: EINVAL for a bad step; otherwise as sdw_bus_write32 for the first
 * failing step, after which the sequence stops.
 * Spec: as sdw_bus_read8.
 * Untrusted input: step addresses and delays are range checked.
 * Locks: as sdw_bus_read8; the bus lock is held across the sequence and the
 * delays are busy waits only.
 */
int
sdw_bus_write_seq(
	struct sdw_bus *bus,
	unsigned dev_num,
	const struct sdw_seq_step *steps,
	unsigned count);

/*
 * Marks a peripheral's page cache unknown.
 *
 * Input: bus is initialised; dev_num is a peripheral number.
 * Output: the next access to the peripheral writes the page registers.
 * Precondition: none.
 * Errors: none.
 * Spec: none.
 * Untrusted input: an out-of-range number is ignored.
 * Locks: takes sdw_mutex.
 */
void
sdw_bus_forget_page(
	struct sdw_bus *bus,
	unsigned dev_num);

/*
 * Configures a manager data interface.
 *
 * Input: bus is started; pdi, channels and capture as sdw_cdns_pdi_config.
 * Output: as sdw_cdns_pdi_config.
 * Precondition: none.
 * Errors: as sdw_cdns_pdi_config.
 * Spec: none.
 * Untrusted input: as sdw_cdns_pdi_config.
 * Locks: takes sdw_mutex.
 */
int
sdw_bus_pdi_config(
	struct sdw_bus *bus,
	unsigned pdi,
	unsigned channels,
	int capture);

/*
 * Reads the pending interrupt bits of a peripheral that asked for service.
 *
 * Input: bus is started; dev_num is a peripheral number; int1 is not NULL.
 * Output: on success *int1 holds the peripheral's interrupt status register.
 * Precondition: called only from the worker.
 * Errors: ENOENT when the peripheral is not initialised, is not in ALERT, or
 * its codec is still rebooting; EIO, ENODATA or ETIMEDOUT as for a read.
 * Spec: MIPI SoundWire 1.2 interrupt status registers.
 * Untrusted input: the byte is only returned.
 * Locks: takes sdw_mutex; the caller holds none.
 */
int
sdw_bus_alert_read(
	struct sdw_bus *bus,
	unsigned dev_num,
	uint8_t *int1);

/*
 * Acknowledges interrupt bits of a peripheral.
 *
 * Input: bus is started; dev_num is a peripheral number; bits are the bits
 * to write back; still is not NULL.
 * Output: on success the bits were written to the status register and *still
 * is nonzero when the register still shows a bit set afterwards.
 * Precondition: called only from the worker.
 * Errors: EIO, ENODATA or ETIMEDOUT as for a write.
 * Spec: MIPI SoundWire 1.2 interrupt status registers.
 * Untrusted input: the byte is only returned.
 * Locks: takes sdw_mutex; the caller holds none.
 */
int
sdw_bus_alert_ack(
	struct sdw_bus *bus,
	unsigned dev_num,
	uint8_t bits,
	int *still);

/*
 * Reads how many times a peripheral has been enumerated.
 *
 * Input: bus is initialised; dev_num is a peripheral number.
 * Output: returns the generation, 0 when the peripheral was never numbered
 * or the number is out of range.  A holder of an older value must rebuild
 * what it learned from the peripheral.
 * Precondition: none.
 * Errors: none.
 * Spec: none.
 * Untrusted input: an out-of-range number returns 0.
 * Locks: takes sdw_mutex.
 */
unsigned
sdw_bus_generation(
	struct sdw_bus *bus,
	unsigned dev_num);

#endif
