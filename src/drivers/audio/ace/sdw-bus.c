/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The SoundWire bus of the Intel ACE audio driver.
 *
 * The bus lock (sdw_mutex) guards the manager, the table of peripheral
 * states and the page caches.  Every public function takes it inside and
 * runs the work in the static functions below, which all expect the lock to
 * be held.  The functions of sdw-bus-locked.h are the same operations for a
 * caller that already holds the lock.
 */

#include <stddef.h>

#include <uapi/errno.h>

#include "ace-internal.h"
#include "ace-regs.h"
#include "sdw-bus-locked.h"
#include "sdw-bus-set.h"

/*
 * The highest device number a peripheral can be given.
 *
 * Number 0 is the default number of a peripheral that has not been
 * enumerated.  The table of the bus has room for every number below the
 * broadcast number.  A peripheral the firmware does not list is given the
 * highest number that is free, so it never takes a number the listed
 * peripherals will get.
 */
#define SDW_BUS_DEV_LAST		11U

/*
 * The most attaches one enumeration serves: every number twice, so a
 * peripheral that attaches again after it was numbered cannot keep the
 * enumeration going for ever.
 */
#define SDW_BUS_ENUM_ROUNDS		(2U * SDW_BUS_DEV_LAST)

/*
 * How the status waits are paced.
 *
 * A wait reads the status, then sleeps this long (or until the deadline,
 * when that is sooner), so a stop request is seen within one step, far
 * inside the 100 ms the callers are promised.
 */
#define SDW_BUS_POLL_STEP_US		10000U

/*
 * How long a numbered peripheral may take to show up at its new number.
 */
#define SDW_BUS_NUMBER_WAIT_MS		100U

/*
 * How many timeouts in a row on one peripheral are reported as trouble.
 */
#define SDW_BUS_TROUBLE_LIMIT		3U

/*
 * The interrupt sources of the peripheral's control port the driver always
 * enables: the parity error and the bus clash.  The driver of a peripheral may
 * ask for more.
 */
#define SDW_BUS_INT1_ENABLE		(SDW_PR_INT1_PARITY | SDW_PR_INT1_BUS_CLASH)

/*
 * The longest busy wait one step of an uninterrupted sequence may ask for.
 */
#define SDW_BUS_SEQ_DELAY_MAX_US	50U

/*
 * The most bytes one register access moves.
 *
 * It is the batch size of the manager; a 32-bit register needs four.
 */
#define SDW_BUS_ACCESS_MAX		SDW_CDNS_BATCH_MAX

/*
 * The 32 KiB window one pair of page registers selects.
 */
#define SDW_BUS_PAGE_SHIFT		15U

/* Forward declarations of the static functions. */
static int bus_started(struct sdw_bus *bus);
static void bus_forget_everything(struct sdw_bus *bus);
static int bus_batch(struct sdw_bus *bus, const uint32_t *words, unsigned count, uint8_t *data);
static void bus_note_result(struct sdw_bus *bus, unsigned dev_num, int error, int strict);
static int bus_page_set(struct sdw_bus *bus, unsigned dev_num, uint8_t page1, uint8_t page2, int strict);
static int bus_access(struct sdw_bus *bus, unsigned dev_num, uint32_t address, int is_write, uint8_t *bytes, unsigned count, int strict);
static int bus_read_word(struct sdw_bus *bus, unsigned dev_num, uint32_t address, uint32_t *value);
static int bus_write_word(struct sdw_bus *bus, unsigned dev_num, uint32_t address, uint32_t value, int strict);
static int bus_read_register(struct sdw_bus *bus, unsigned dev_num, uint32_t address, uint8_t *value);
static int bus_write_register(struct sdw_bus *bus, unsigned dev_num, uint32_t address, uint8_t value);
static void bus_refresh(struct sdw_bus *bus, uint32_t status);
static int bus_status_field(struct sdw_bus *bus, unsigned dev_num, unsigned *field);
static int bus_wait_present(struct sdw_bus *bus, unsigned dev_num, unsigned timeout_ms, const struct ace_cancel *cancel);
static int bus_wait_step(struct sdw_bus *bus, uint64_t started, unsigned timeout_ms, const struct ace_cancel *cancel);
static int bus_clock_registers(const struct sdw_bus *bus, uint8_t *base, uint8_t *scale);
static int bus_initialize(struct sdw_bus *bus, unsigned dev_num, unsigned class_code);
static unsigned bus_unique_matters(const struct sdw_adr *expected, unsigned count, unsigned index);
static unsigned bus_number_free(unsigned count, unsigned taken);
static void bus_numbered(struct sdw_bus *bus, unsigned device);

/*
 * Initialises the bus and binds its manager.
 */
int
sdw_bus_init(
	struct sdw_bus *bus,
	struct sdw_cdns *cdns,
	const struct drv_ace_io *io,
	uint32_t cdns_base,
	const struct sdw_bus_hooks *hooks)
{
	unsigned index;
	int error;

	/* Refuses a missing argument. */
	if (bus == NULL || cdns == NULL || io == NULL || hooks == NULL)
		return EINVAL;

	/* Remembers the collaborators and the notification hook. */
	bus->cdns = cdns;
	bus->io = io;
	bus->hooks = *hooks;
	bus->link = 0;

	/* Starts with nothing started and nothing known about any peripheral. */
	bus->started = 0;
	bus->epoch = 0;
	bus->pending_attached = 0;
	bus->pending_detached = 0;
	bus->pending_alert = 0;
	bus->shape.reserved = 0;
	bus->shape.rows = 0;
	bus->shape.columns = 0;
	bus->shape.frame_rate_hz = 0;
	bus->shape.mclk_hz = 0;
	bus->shape.clock_hz = 0;

	/* Clears the record of every device number, including the counts. */
	for (index = 0;
	     index < SDW_DEV_BROADCAST;
	     index++) {
		bus->dev[index].state = SDW_DEV_ABSENT;
		bus->dev[index].generation = 0;
		bus->dev[index].page_known = 0;
		bus->dev[index].page1 = 0;
		bus->dev[index].page2 = 0;
		bus->dev[index].timeouts = 0;
		bus->dev[index].int1_extra = 0;
	}

	/* Creates the bus lock that the whole bus layer and the manager share. */
	error = mutex_init(&bus->lock, LOCK_RANK_DEVICE, "sdw_mutex");
	if (error != 0)
		return error;

	/* Binds the manager to the registers and to the lock that guards it. */
	sdw_cdns_bind(cdns, io, cdns_base, &bus->lock);

	/* Succeeded: the bus is ready to be started. */
	return 0;
}

/*
 * Starts the manager and resets the bus's view of the peripherals.
 */
int
sdw_bus_start(
	struct sdw_bus *bus,
	const struct sdw_bus_shape *shape)
{
	int error;

	/* Refuses a missing argument. */
	if (bus == NULL || shape == NULL)
		return EINVAL;

	/*
	 * Starts the manager and forgets what was known, under the bus lock.
	 * The manager is reset by the start, so whatever the bus knew of the
	 * peripherals and of the port registers is stale whether or not the
	 * start succeeds.  The epoch tells the port layer to drop its mirror.
	 */
	mutex_lock(&bus->lock);

	bus->started = 0;
	bus_forget_everything(bus);
	bus->epoch++;
	bus->shape = *shape;

	error = sdw_cdns_setup(bus->cdns, shape);
	if (error == 0)
		bus->started = 1;

	mutex_unlock(&bus->lock);

	/* Reports why the manager did not start. */
	if (error != 0)
		return error;

	/* Succeeded: the manager runs and commands can be sent. */
	return 0;
}

/*
 * Stops the manager.
 */
void
sdw_bus_stop(
	struct sdw_bus *bus)
{
	/* Refuses a missing bus. */
	if (bus == NULL)
		return;

	/*
	 * Masks the manager's interrupts even when the start did not finish,
	 * and forgets the peripherals: with the link stopped nothing is
	 * known about them until the next start.
	 */
	mutex_lock(&bus->lock);

	sdw_cdns_stop(bus->cdns);
	bus->started = 0;
	bus_forget_everything(bus);

	mutex_unlock(&bus->lock);
}

/*
 * Services the manager and updates the table of peripheral states.
 *
 * Procedure referenced: Linux 7.1 drivers/soundwire/cadence_master.c
 * (cdns_update_slave_status_work).  The state of every peripheral is taken
 * from the status register as it is now, not from the events, so a
 * peripheral that left and came back between two passes is seen as it is.
 */
int
sdw_bus_service(
	struct sdw_bus *bus,
	struct sdw_bus_changes *changes)
{
	struct sdw_cdns_events events;
	uint32_t status;
	int error;

	/* Refuses a missing argument. */
	if (bus == NULL || changes == NULL)
		return EINVAL;

	/* Serves the manager and reads the status under the bus lock. */
	mutex_lock(&bus->lock);

	/* Refuses to touch a manager that is not running. */
	error = bus_started(bus);
	if (error != 0) {
		mutex_unlock(&bus->lock);
		return error;
	}

	/* Clears the manager's interrupt causes and counts its error causes. */
	error = sdw_cdns_service(bus->cdns, &events);
	if (error != 0) {
		mutex_unlock(&bus->lock);
		return error;
	}

	/*
	 * Reads the status even when no cause was pending, so an attach that
	 * raised no interrupt (the first one after start-up) is still seen.
	 */
	status = sdw_cdns_slave_status(bus->cdns);
	bus_refresh(bus, status);

	/* Hands over every change not reported yet and clears the record. */
	changes->reserved = 0;
	changes->attached = bus->pending_attached;
	changes->detached = bus->pending_detached;
	changes->alert = bus->pending_alert;
	bus->pending_attached = 0;
	bus->pending_detached = 0;
	bus->pending_alert = 0;

	mutex_unlock(&bus->lock);

	/* Succeeded: the table is current and the changes are reported. */
	return 0;
}

/*
 * Waits for a peripheral to reach a state.
 */
int
sdw_bus_wait_status(
	struct sdw_bus *bus,
	unsigned dev_num,
	enum sdw_dev_state want,
	unsigned timeout_ms,
	const struct ace_cancel *cancel)
{
	enum sdw_dev_state state;
	uint64_t started;
	uint32_t status;
	int error;

	/* Refuses a missing bus and a device number outside the table. */
	if (bus == NULL || dev_num > SDW_BUS_DEV_LAST)
		return EINVAL;

	/* Refuses a value that is not one of the states. */
	if (want != SDW_DEV_ABSENT && want != SDW_DEV_ATTACHED &&
	    want != SDW_DEV_NUMBERED && want != SDW_DEV_INITIALIZED &&
	    want != SDW_DEV_ALERT)
		return EINVAL;

	/* Remembers when the wait began. */
	started = bus->io->now_us(bus->io->context);

	/* Reads the status until the wanted state shows, a stop comes or time runs out. */
	for (;;) {
		/* Takes the lock for this one read only. */
		mutex_lock(&bus->lock);

		error = bus_started(bus);
		if (error != 0) {
			mutex_unlock(&bus->lock);
			return error;
		}

		status = sdw_cdns_slave_status(bus->cdns);
		bus_refresh(bus, status);
		state = bus->dev[dev_num].state;

		mutex_unlock(&bus->lock);

		/* The state the caller waited for has been reached. */
		if (state == want)
			return 0;

		/* Sleeps one step, unless a stop was requested or the time is up. */
		error = bus_wait_step(bus, started, timeout_ms, cancel);
		if (error != 0)
			return error;
	}
}

/*
 * Enumerates the peripheral that has attached at the default device number.
 *
 * The one peripheral is the only entry of a set of one, so it is given the
 * number 1 and initialised, and one that does not match is left alone.
 */
int
sdw_bus_enumerate(
	struct sdw_bus *bus,
	const struct sdw_adr *expected,
	unsigned timeout_ms,
	const struct ace_cancel *cancel,
	unsigned *dev_num)
{
	unsigned found;
	int error;

	/* Refuses a missing argument. */
	if (bus == NULL || expected == NULL || dev_num == NULL)
		return EINVAL;

	/* The peripheral is the codec of the driver, which wants its own interrupt source. */
	error = sdw_bus_dev_props(bus, 1, SDW_PR_INT1_IMPL_DEF);
	if (error != 0)
		return error;

	/* A set of one entry, waited for, with no number for strangers. */
	error = sdw_bus_enumerate_set(bus, expected, 1, 0, 0x2U, timeout_ms, cancel, dev_num, &found);
	if (error != 0)
		return error;

	/* Succeeded: the peripheral is numbered and initialised. */
	return 0;
}

/*
 * Compares the identity a peripheral reports with the one the firmware lists.
 *
 * Procedure referenced: Linux 7.1 drivers/soundwire/bus.c
 * (sdw_compare_devid).
 */
int
sdw_devid_match(
	const struct sdw_adr *expected,
	const struct sdw_devid *id,
	unsigned unique_matters)
{
	/* Refuses a missing argument. */
	if (expected == NULL || id == NULL)
		return EINVAL;

	/* A different manufacturer is a different peripheral. */
	if (id->manufacturer != expected->manufacturer)
		return ENODEV;

	/* So is a different part. */
	if (id->part != expected->part)
		return ENODEV;

	/* So is a different class. */
	if (id->class_code != expected->class_code)
		return ENODEV;

	/*
	 * The unique number tells two of the same part apart, and only then is
	 * it compared.  The version is not compared: a newer revision of the
	 * part is the same part.
	 */
	if (unique_matters != 0U && id->unique != expected->unique)
		return ENODEV;

	/* Succeeded: the identities match. */
	return 0;
}

/*
 * Records the interrupt sources the driver of a peripheral wants on.
 */
int
sdw_bus_dev_props(
	struct sdw_bus *bus,
	unsigned dev_num,
	uint8_t int1_extra)
{
	/* Refuses a missing bus and a number a peripheral cannot have. */
	if (bus == NULL || dev_num == 0U || dev_num > SDW_BUS_DEV_LAST)
		return EINVAL;

	mutex_lock(&bus->lock);

	bus->dev[dev_num].int1_extra = int1_extra;

	mutex_unlock(&bus->lock);

	/* Succeeded: the next initialisation enables the sources. */
	return 0;
}

/*
 * Enumerates the peripherals that attach at the default device number,
 * against the set the firmware lists.
 *
 * Procedure referenced: Linux 7.1 drivers/soundwire/bus.c
 * (sdw_assign_device_num, sdw_program_device_num, sdw_initialize_slave,
 * sdw_slave_set_frequency).
 */
int
sdw_bus_enumerate_set(
	struct sdw_bus *bus,
	const struct sdw_adr *expected,
	unsigned count,
	unsigned flags,
	unsigned wait_mask,
	unsigned timeout_ms,
	const struct ace_cancel *cancel,
	unsigned *dev_num,
	unsigned *found_mask)
{
	uint8_t id_bytes[SDW_PR_DEVID_BYTES];
	struct sdw_devid id;
	unsigned listed_mask;
	unsigned found;
	unsigned taken;
	unsigned matched;
	unsigned device;
	unsigned generation;
	unsigned round;
	unsigned index;
	int error;

	/* Refuses a missing argument. */
	if (bus == NULL || expected == NULL || dev_num == NULL || found_mask == NULL)
		return EINVAL;

	/* Refuses a set that is empty or longer than the numbers before the strangers' range. */
	if (count == 0U || count > SDW_ENUM_LISTED_MAX)
		return EINVAL;

	/* The numbers waited for are the numbers of listed entries, and at least one. */
	listed_mask = ((1U << (count + 1U)) - 1U) & ~1U;
	if (wait_mask == 0U || (wait_mask & ~listed_mask) != 0U)
		return EINVAL;

	found = 0;
	taken = 0;

	for (round = 0;
	     round < SDW_BUS_ENUM_ROUNDS;
	     round++) {
		/* Every peripheral that is waited for has its number: done. */
		if ((found & wait_mask) == wait_mask)
			break;

		/*
		 * Waits for a peripheral to show up at the default number.  When
		 * the time runs out after some peripheral was found, the others
		 * did not come, which the caller sees in found_mask.
		 */
		error = bus_wait_present(bus, 0, timeout_ms, cancel);
		if (error == ETIMEDOUT && (found & wait_mask) != 0U)
			break;

		if (error == ETIMEDOUT)
			kern_logf("sdw: no peripheral on link %u\n", bus->link);

		if (error != 0)
			return error;

		/* Reads the identity and gives the peripheral its number, under the lock. */
		mutex_lock(&bus->lock);

		/* Refuses to touch a manager that is not running. */
		error = bus_started(bus);
		if (error != 0) {
			mutex_unlock(&bus->lock);
			return error;
		}

		/* The peripheral at the default number is now known to be there. */
		bus->dev[0].state = SDW_DEV_ATTACHED;

		/* Reads the six identification bytes of the peripheral at number 0. */
		error = bus_access(bus, 0, SDW_PR_DEVID_0, 0, id_bytes,
				   SDW_PR_DEVID_BYTES, 1);
		if (error != 0) {
			mutex_unlock(&bus->lock);
			return error;
		}

		/* Decodes the identity. */
		error = sdw_devid_decode(id_bytes, &id);
		if (error != 0) {
			mutex_unlock(&bus->lock);
			return error;
		}

		/* Looks for the entry the identity belongs to, among those not numbered yet. */
		matched = count;
		for (index = 0;
		     index < count;
		     index++) {
			if ((found & (1U << (index + 1U))) != 0U)
				continue;

			error = sdw_devid_match(&expected[index], &id,
						bus_unique_matters(expected, count, index));
			if (error == 0) {
				matched = index;
				break;
			}
		}

		/*
		 * A peripheral the firmware does not list is left at the default
		 * number, with nothing written to it, unless the caller allows
		 * a number from the top of the range.
		 */
		if (matched == count && (flags & SDW_ENUM_NUMBER_UNKNOWN) == 0U) {
			kern_logf("sdw: dev0 id %04x:%04x version %u unique %u class %u does not match\n",
				  id.manufacturer, id.part, id.version, id.unique,
				  id.class_code);
			mutex_unlock(&bus->lock);
			return ENODEV;
		}

		if (matched == count) {
			device = bus_number_free(count, taken);

			/* No number is left: the enumeration ends with what it has. */
			if (device == 0U) {
				kern_logf("sdw: link %u: no device number left for peripheral %04x:%04x\n",
					  bus->link, id.manufacturer, id.part);
				mutex_unlock(&bus->lock);
				break;
			}

			/* Numbers the stranger and leaves it uninitialised. */
			error = bus_write_register(bus, 0, SDW_PR_DEVNUMBER, device);
			if (error != 0) {
				mutex_unlock(&bus->lock);
				return error;
			}

			bus_numbered(bus, device);
			taken |= 1U << device;

			kern_logf("sdw: link %u: peripheral %04x:%04x not in the firmware tables, numbered %u\n",
				  bus->link, id.manufacturer, id.part, device);
			mutex_unlock(&bus->lock);

			continue;
		}

		/* Writes the device number; the peripheral moves to it at once. */
		device = matched + 1U;
		error = bus_write_register(bus, 0, SDW_PR_DEVNUMBER, device);
		if (error != 0) {
			mutex_unlock(&bus->lock);
			return error;
		}

		/*
		 * The peripheral is numbered: it is no longer at the default
		 * number, it counts as enumerated once more, it starts from page
		 * registers that no one has written, and a mirror of the data
		 * ports must be dropped.  The attach this enumeration answered
		 * is not reported again by the next service pass.
		 */
		bus_numbered(bus, device);

		/* A peripheral nobody waits for is numbered and not initialised. */
		if ((wait_mask & (1U << device)) == 0U) {
			kern_logf("sdw: link %u: peripheral %04x:%04x has no driver, numbered %u\n",
				  bus->link, id.manufacturer, id.part, device);
			mutex_unlock(&bus->lock);

			found |= 1U << device;
			dev_num[matched] = device;

			continue;
		}

		mutex_unlock(&bus->lock);

		/* Waits for the peripheral to show up at its new number. */
		error = bus_wait_present(bus, device, SDW_BUS_NUMBER_WAIT_MS, cancel);
		if (error != 0)
			return error;

		/* Programs the clock, clears the first clash and enables the interrupts. */
		mutex_lock(&bus->lock);

		error = bus_started(bus);
		if (error == 0)
			error = bus_initialize(bus, device, expected[matched].class_code);
		if (error == 0)
			bus->dev[device].state = SDW_DEV_INITIALIZED;
		generation = bus->dev[device].generation;

		mutex_unlock(&bus->lock);

		/* Reports why the peripheral could not be initialised. */
		if (error != 0)
			return error;

		/* Reports the enumeration and hands the device number to the caller. */
		kern_logf_debug(KERN_LOG_CLASS_AUDIO,
			"sdw: dev%u attached id %04x:%04x version %u unique %u class %u gen %u\n",
			device, id.manufacturer, id.part, id.version, id.unique,
			id.class_code, generation);
		found |= 1U << device;
		dev_num[matched] = device;
	}

	/* Succeeded: the peripherals that attached are numbered, and found_mask says which. */
	*found_mask = found;
	return 0;
}

/*
 * Reads one byte of a peripheral register.
 */
int
sdw_bus_read8(
	struct sdw_bus *bus,
	unsigned dev_num,
	uint32_t address,
	uint8_t *value)
{
	int error;

	/* Refuses a missing argument. */
	if (bus == NULL || value == NULL)
		return EINVAL;

	/* Reads the register under the bus lock. */
	mutex_lock(&bus->lock);

	error = bus_started(bus);
	if (error == 0)
		error = bus_read_register(bus, dev_num, address, value);

	mutex_unlock(&bus->lock);

	/* Reports why the register could not be read. */
	if (error != 0)
		return error;

	/* Succeeded: *value holds the byte. */
	return 0;
}

/*
 * Writes one byte of a peripheral register.
 */
int
sdw_bus_write8(
	struct sdw_bus *bus,
	unsigned dev_num,
	uint32_t address,
	uint8_t value)
{
	int error;

	/* Refuses a missing bus. */
	if (bus == NULL)
		return EINVAL;

	/* Writes the register under the bus lock. */
	mutex_lock(&bus->lock);

	error = bus_started(bus);
	if (error == 0)
		error = bus_write_register(bus, dev_num, address, value);

	mutex_unlock(&bus->lock);

	/* Reports why the register could not be written. */
	if (error != 0)
		return error;

	/* Succeeded: the byte was acknowledged. */
	return 0;
}

/*
 * Reads a 32-bit peripheral register.
 */
int
sdw_bus_read32(
	struct sdw_bus *bus,
	unsigned dev_num,
	uint32_t address,
	uint32_t *value)
{
	int error;

	/* Refuses a missing argument. */
	if (bus == NULL || value == NULL)
		return EINVAL;

	/* Reads the four bytes as one batch under the bus lock. */
	mutex_lock(&bus->lock);

	error = bus_started(bus);
	if (error == 0)
		error = bus_read_word(bus, dev_num, address, value);

	mutex_unlock(&bus->lock);

	/* Reports why the register could not be read. */
	if (error != 0)
		return error;

	/* Succeeded: *value holds the register. */
	return 0;
}

/*
 * Writes a 32-bit peripheral register.
 */
int
sdw_bus_write32(
	struct sdw_bus *bus,
	unsigned dev_num,
	uint32_t address,
	uint32_t value)
{
	int error;

	/* Refuses a missing bus. */
	if (bus == NULL)
		return EINVAL;

	/* Writes the four bytes as one batch under the bus lock. */
	mutex_lock(&bus->lock);

	error = bus_started(bus);
	if (error == 0)
		error = bus_write_word(bus, dev_num, address, value, 1);

	mutex_unlock(&bus->lock);

	/* Reports why the register could not be written. */
	if (error != 0)
		return error;

	/* Succeeded: the four bytes were acknowledged. */
	return 0;
}

/*
 * Writes a 32-bit register without looking at the answer.
 *
 * Procedure referenced: Linux 7.1 drivers/mfd/cs42l43.c
 * (cs42l43_soft_reset), which also throws away the result of the write that
 * resets the codec.
 */
void
sdw_bus_write32_unchecked(
	struct sdw_bus *bus,
	unsigned dev_num,
	uint32_t address,
	uint32_t value)
{
	int error;

	/* Refuses a missing bus. */
	if (bus == NULL)
		return;

	/*
	 * Sends the write and ignores its fate: the peripheral resets in the
	 * middle of it, so no answer and a timeout are both expected.  A bad
	 * argument is ignored too.
	 */
	mutex_lock(&bus->lock);

	error = bus_started(bus);
	if (error == 0)
		error = bus_write_word(bus, dev_num, address, value, 0);

	mutex_unlock(&bus->lock);

	/* The result is deliberately not looked at. */
	(void)error;
}

/*
 * Writes a sequence of registers back to back.
 */
int
sdw_bus_write_seq(
	struct sdw_bus *bus,
	unsigned dev_num,
	const struct sdw_seq_step *steps,
	unsigned count)
{
	unsigned index;
	uint32_t last_byte;
	int error;

	/* Refuses a missing argument, an empty sequence and a bad device number. */
	if (bus == NULL || steps == NULL || count == 0U)
		return EINVAL;
	if (dev_num == 0U || dev_num > SDW_BUS_DEV_LAST)
		return EINVAL;

	/*
	 * Checks every step before the first one is written, so a bad step
	 * never leaves the sequence half done.
	 */
	for (index = 0;
	     index < count;
	     index++) {
		if (steps[index].address > SDW_PR_ADDRESS_END - 4U)
			return EINVAL;
		last_byte = steps[index].address + 3U;
		if ((steps[index].address >> SDW_BUS_PAGE_SHIFT) !=
		    (last_byte >> SDW_BUS_PAGE_SHIFT))
			return EINVAL;
		if (steps[index].delay_us > SDW_BUS_SEQ_DELAY_MAX_US)
			return EINVAL;
	}

	/* Writes the steps with the bus lock held across all of them. */
	mutex_lock(&bus->lock);

	error = bus_started(bus);
	if (error == 0) {
		for (index = 0;
		     index < count;
		     index++) {
			error = bus_write_word(bus, dev_num, steps[index].address,
					       steps[index].value, 1);
			if (error != 0)
				break;

			/* Waits the step's busy time; the lock stays held. */
			if (steps[index].delay_us != 0U)
				bus->io->spin_us(bus->io->context, steps[index].delay_us);
		}
	}

	mutex_unlock(&bus->lock);

	/* Reports the first step that failed. */
	if (error != 0)
		return error;

	/* Succeeded: every step was written in order. */
	return 0;
}

/*
 * Marks a peripheral's page cache unknown.
 */
void
sdw_bus_forget_page(
	struct sdw_bus *bus,
	unsigned dev_num)
{
	/* Refuses a missing bus and ignores a number outside the table. */
	if (bus == NULL || dev_num > SDW_BUS_DEV_LAST)
		return;

	/* The next access writes the page registers again. */
	mutex_lock(&bus->lock);

	bus->dev[dev_num].page_known = 0;

	mutex_unlock(&bus->lock);
}

/*
 * Configures a manager data interface.
 */
int
sdw_bus_pdi_config(
	struct sdw_bus *bus,
	unsigned pdi,
	unsigned channels,
	int capture)
{
	int error;

	/* Refuses a missing bus. */
	if (bus == NULL)
		return EINVAL;

	/* Configures the interface under the bus lock. */
	mutex_lock(&bus->lock);

	error = bus_started(bus);
	if (error == 0)
		error = sdw_cdns_pdi_config(bus->cdns, pdi, channels, capture);

	mutex_unlock(&bus->lock);

	/* Reports why the interface could not be configured. */
	if (error != 0)
		return error;

	/* Succeeded: the interface is configured. */
	return 0;
}

/*
 * Reads the pending interrupt bits of a peripheral that asked for service.
 *
 * Procedure referenced: Linux 7.1 drivers/soundwire/bus.c
 * (sdw_handle_slave_alerts), which also ignores a peripheral that is not
 * attached and initialised.
 */
int
sdw_bus_alert_read(
	struct sdw_bus *bus,
	unsigned dev_num,
	uint8_t *int1)
{
	int error;

	/* Refuses a missing argument and a number that is not a peripheral's. */
	if (bus == NULL || int1 == NULL)
		return EINVAL;
	if (dev_num == 0U || dev_num > SDW_BUS_DEV_LAST)
		return EINVAL;

	/* Reads the register under the bus lock. */
	mutex_lock(&bus->lock);

	error = bus_started(bus);

	/*
	 * Only a peripheral that is initialised and asking for service is
	 * read.  One that was just numbered, or that is rebooting and so no
	 * longer attached, is not: its alert is picked up by a later pass.
	 */
	if (error == 0 && bus->dev[dev_num].state != SDW_DEV_ALERT)
		error = ENOENT;
	if (error == 0)
		error = bus_read_register(bus, dev_num, SDW_PR_INT1, int1);

	/* An empty status ends the request, so the next one is a new one. */
	if (error == 0 && *int1 == 0U)
		bus->dev[dev_num].state = SDW_DEV_INITIALIZED;

	mutex_unlock(&bus->lock);

	/* Reports why the status could not be read. */
	if (error != 0)
		return error;

	/* Succeeded: *int1 holds the peripheral's interrupt status. */
	return 0;
}

/*
 * Acknowledges interrupt bits of a peripheral.
 */
int
sdw_bus_alert_ack(
	struct sdw_bus *bus,
	unsigned dev_num,
	uint8_t bits,
	int *still)
{
	uint8_t after;
	int error;

	/* Refuses a missing argument and a number that is not a peripheral's. */
	if (bus == NULL || still == NULL)
		return EINVAL;
	if (dev_num == 0U || dev_num > SDW_BUS_DEV_LAST)
		return EINVAL;

	/* Writes the bits back and reads the status again, under the bus lock. */
	mutex_lock(&bus->lock);

	error = bus_started(bus);
	if (error == 0)
		error = bus_write_register(bus, dev_num, SDW_PR_INT1, bits);
	if (error == 0)
		error = bus_read_register(bus, dev_num, SDW_PR_INT1, &after);

	/*
	 * With every source quiet the request is over.  The peripheral may ask
	 * again before a service pass sees it quiet, and that request would
	 * be lost if it were still taken for this one.
	 */
	if (error == 0 && after == 0U && bus->dev[dev_num].state == SDW_DEV_ALERT)
		bus->dev[dev_num].state = SDW_DEV_INITIALIZED;

	mutex_unlock(&bus->lock);

	/* Reports why the bits could not be acknowledged. */
	if (error != 0)
		return error;

	/* Tells the caller whether any source is still asking. */
	*still = 0;
	if (after != 0U)
		*still = 1;

	/* Succeeded: the bits were written and the status read again. */
	return 0;
}

/*
 * Reads how many times a peripheral has been enumerated.
 */
unsigned
sdw_bus_generation(
	struct sdw_bus *bus,
	unsigned dev_num)
{
	unsigned generation;

	/* A missing bus or a number outside the table was never numbered. */
	if (bus == NULL || dev_num > SDW_BUS_DEV_LAST)
		return 0;

	/* Reads the count under the bus lock. */
	mutex_lock(&bus->lock);

	generation = bus->dev[dev_num].generation;

	mutex_unlock(&bus->lock);

	/* Reports the count. */
	return generation;
}

/*
 * Takes the bus lock.
 */
void
sdw_bus_lock(
	struct sdw_bus *bus)
{
	/* Refuses a missing bus. */
	if (bus == NULL)
		return;

	/* The caller holds the lock until it calls sdw_bus_unlock. */
	mutex_lock(&bus->lock);
}

/*
 * Releases the bus lock.
 */
void
sdw_bus_unlock(
	struct sdw_bus *bus)
{
	/* Refuses a missing bus. */
	if (bus == NULL)
		return;

	/* Lets the other threads in. */
	mutex_unlock(&bus->lock);
}

/*
 * Reads one byte of a peripheral register that needs no paging.
 */
int
sdw_bus_read8_locked(
	struct sdw_bus *bus,
	unsigned dev_num,
	uint32_t address,
	uint8_t *value)
{
	int error;

	/* Refuses a missing argument and an address that needs a page. */
	if (bus == NULL || value == NULL)
		return EINVAL;
	if (address >= SDW_PR_ADDRESS_UNPAGED_END)
		return EINVAL;

	/* The caller must hold the bus lock. */
	ACE_ASSERT_HELD(&bus->lock);

	/* Reads the register. */
	error = bus_started(bus);
	if (error == 0)
		error = bus_read_register(bus, dev_num, address, value);

	/* Reports why the register could not be read. */
	if (error != 0)
		return error;

	/* Succeeded: *value holds the byte. */
	return 0;
}

/*
 * Writes one byte of a peripheral register that needs no paging.
 */
int
sdw_bus_write8_locked(
	struct sdw_bus *bus,
	unsigned dev_num,
	uint32_t address,
	uint8_t value)
{
	int error;

	/* Refuses a missing bus and an address that needs a page. */
	if (bus == NULL)
		return EINVAL;
	if (address >= SDW_PR_ADDRESS_UNPAGED_END)
		return EINVAL;

	/* The caller must hold the bus lock. */
	ACE_ASSERT_HELD(&bus->lock);

	/* Writes the register. */
	error = bus_started(bus);
	if (error == 0)
		error = bus_write_register(bus, dev_num, address, value);

	/* Reports why the register could not be written. */
	if (error != 0)
		return error;

	/* Succeeded: the byte was acknowledged. */
	return 0;
}

/*
 * Writes a byte to every peripheral at once.
 */
int
sdw_bus_broadcast_locked(
	struct sdw_bus *bus,
	uint32_t address,
	uint8_t value,
	int ssp)
{
	uint32_t word;
	int error;

	/* Refuses a missing bus and an address that needs a page. */
	if (bus == NULL)
		return EINVAL;
	if (address >= SDW_PR_ADDRESS_UNPAGED_END)
		return EINVAL;

	/* The caller must hold the bus lock. */
	ACE_ASSERT_HELD(&bus->lock);

	/* Refuses to touch a manager that is not running. */
	error = bus_started(bus);
	if (error != 0)
		return error;

	/* Builds the command that every peripheral listens to. */
	error = sdw_cmd_build(SDW_CMD_OP_WRITE, SDW_DEV_BROADCAST, address, value,
			      ssp, &word);
	if (error != 0)
		return error;

	/*
	 * Sends it.  Nobody acknowledges a broadcast, so ENODATA is the
	 * ordinary outcome and is handed to the caller to judge.
	 */
	error = bus_batch(bus, &word, 1, NULL);
	if (error != 0)
		return error;

	/* Succeeded: someone acknowledged the broadcast. */
	return 0;
}

/*
 * Reads the state of a peripheral.
 */
enum sdw_dev_state
sdw_bus_dev_state_locked(
	struct sdw_bus *bus,
	unsigned dev_num)
{
	int owned;

	/* A missing bus or a number outside the table is not attached. */
	if (bus == NULL || dev_num > SDW_BUS_DEV_LAST)
		return SDW_DEV_ABSENT;

	/* The caller must hold the bus lock. */
	owned = mutex_owned(&bus->lock);
	if (owned == 0) {
		kern_logf("ace: assert: lock not held at %s:%d\n", __FILE__, __LINE__);
		return SDW_DEV_ABSENT;
	}

	/* Reports the state. */
	return bus->dev[dev_num].state;
}

/*
 * Reads the epoch of the bus.
 */
unsigned
sdw_bus_epoch_locked(
	struct sdw_bus *bus)
{
	int owned;

	/* A missing bus has had no event. */
	if (bus == NULL)
		return 0;

	/* The caller must hold the bus lock. */
	owned = mutex_owned(&bus->lock);
	if (owned == 0) {
		kern_logf("ace: assert: lock not held at %s:%d\n", __FILE__, __LINE__);
		return 0;
	}

	/* Reports the count. */
	return bus->epoch;
}

/*
 * Borrows the manager so the data port layer can write its port registers.
 */
struct sdw_cdns *
sdw_bus_cdns_locked(
	struct sdw_bus *bus)
{
	int owned;

	/* A missing bus has no manager. */
	if (bus == NULL)
		return NULL;

	/* The caller must hold the bus lock. */
	owned = mutex_owned(&bus->lock);
	if (owned == 0) {
		kern_logf("ace: assert: lock not held at %s:%d\n", __FILE__, __LINE__);
		return NULL;
	}

	/* Hands out the manager. */
	return bus->cdns;
}

/*
 * Refuses a command while the manager is not running.
 *
 * Touching a manager that was never started, or whose link is down, can
 * hang the bus, so every path that would talk to it asks first.
 */
static int
bus_started(
	struct sdw_bus *bus)
{
	/* A stopped manager is not talked to. */
	if (bus->started == 0)
		return EINVAL;

	/* Succeeded: the manager runs. */
	return 0;
}

/*
 * Forgets what is known of every peripheral.
 *
 * The page caches, the timeout counts and the states are reset; the
 * enumeration counts are kept, because they only ever increase.
 */
static void
bus_forget_everything(
	struct sdw_bus *bus)
{
	unsigned index;

	/* Marks every device number absent with nothing cached. */
	for (index = 0;
	     index < SDW_DEV_BROADCAST;
	     index++) {
		bus->dev[index].state = SDW_DEV_ABSENT;
		bus->dev[index].page_known = 0;
		bus->dev[index].timeouts = 0;
	}

	/* Nothing is waiting to be reported either. */
	bus->pending_attached = 0;
	bus->pending_detached = 0;
	bus->pending_alert = 0;
}

/*
 * Sends one batch of commands and judges the answers.
 *
 * Returns the manager's error (a timeout) or the judgement of the answers:
 * EIO for a negative acknowledge, ENODATA for no acknowledge.
 */
static int
bus_batch(
	struct sdw_bus *bus,
	const uint32_t *words,
	unsigned count,
	uint8_t *data)
{
	uint32_t responses[SDW_CDNS_BATCH_MAX];
	int error;

	/* Sends the commands and collects one response word for each. */
	error = sdw_cdns_xfer(bus->cdns, words, count, responses);
	if (error != 0)
		return error;

	/* Judges the responses and extracts the bytes that were read. */
	error = sdw_cmd_result(responses, count, data);
	if (error != 0)
		return error;

	/* Succeeded: every command was acknowledged. */
	return 0;
}

/*
 * Records what happened to a command sent to one peripheral.
 *
 * The page cache of the peripheral becomes unknown after any failure,
 * because a failed command may or may not have been taken.  A strict
 * access also feeds the count of timeouts in a row: a success clears it and
 * the third timeout calls the trouble hook, which starts again at zero.
 */
static void
bus_note_result(
	struct sdw_bus *bus,
	unsigned dev_num,
	int error,
	int strict)
{
	/* A number that has no record is not tracked. */
	if (dev_num == 0U || dev_num > SDW_BUS_DEV_LAST)
		return;

	/* A failed command leaves the page registers in doubt. */
	if (error != 0)
		bus->dev[dev_num].page_known = 0;

	/* An access whose answer is not looked at does not count. */
	if (strict == 0)
		return;

	/* An answer of success clears the run of timeouts. */
	if (error == 0) {
		bus->dev[dev_num].timeouts = 0;
		return;
	}

	/* Only a timeout counts as the peripheral not being reachable. */
	if (error != ETIMEDOUT)
		return;

	/*
	 * Three timeouts in a row tell the owner that the peripheral needs
	 * recovery.  The hook only requests work; it runs with the bus lock
	 * held.
	 */
	bus->dev[dev_num].timeouts++;
	if (bus->dev[dev_num].timeouts < SDW_BUS_TROUBLE_LIMIT)
		return;
	bus->dev[dev_num].timeouts = 0;
	if (bus->hooks.trouble != NULL)
		bus->hooks.trouble(bus->hooks.context, dev_num);
}

/*
 * Makes the peripheral's page registers hold the wanted pages.
 *
 * Nothing is sent when the cache says they already do.  The two registers
 * go out as one batch and the cache is only updated when both were
 * acknowledged.
 */
static int
bus_page_set(
	struct sdw_bus *bus,
	unsigned dev_num,
	uint8_t page1,
	uint8_t page2,
	int strict)
{
	uint32_t words[2];
	int error;

	/* The cache already holds these pages. */
	if (bus->dev[dev_num].page_known != 0 &&
	    bus->dev[dev_num].page1 == page1 &&
	    bus->dev[dev_num].page2 == page2)
		return 0;

	/* Builds the writes of the two page registers. */
	error = sdw_cmd_build(SDW_CMD_OP_WRITE, dev_num, SDW_PR_ADDRPAGE1, page1, 0,
			      &words[0]);
	if (error != 0)
		return error;
	error = sdw_cmd_build(SDW_CMD_OP_WRITE, dev_num, SDW_PR_ADDRPAGE2, page2, 0,
			      &words[1]);
	if (error != 0)
		return error;

	/* Sends them and waits for both answers before anything else goes out. */
	error = bus_batch(bus, words, 2, NULL);
	if (error != 0) {
		bus_note_result(bus, dev_num, error, strict);
		return error;
	}

	/* Remembers the pages the peripheral now holds. */
	bus->dev[dev_num].page_known = 1;
	bus->dev[dev_num].page1 = page1;
	bus->dev[dev_num].page2 = page2;

	/* Succeeded: the pages are set. */
	return 0;
}

/*
 * Reads or writes up to one batch of consecutive bytes of a peripheral.
 *
 * The bytes lie in one 32 KiB window.  A paged address first sets the page
 * registers (one batch of two writes); the bytes then go out as a batch of
 * their own, so a refused page is seen before any byte is sent to the wrong
 * place.  A strict access judges the answer, keeps the count of timeouts and
 * forgets the page cache on failure.  A non-strict write (the one that
 * resets the peripheral) sends the bytes, ignores what comes back and forgets
 * the page cache whatever happened.
 *
 * Procedure referenced: Linux 7.1 drivers/soundwire/bus.c (sdw_fill_msg) and
 * drivers/soundwire/cadence_master.c (cdns_program_scp_addr), which split an
 * address and send the page registers before the message.
 */
static int
bus_access(
	struct sdw_bus *bus,
	unsigned dev_num,
	uint32_t address,
	int is_write,
	uint8_t *bytes,
	unsigned count,
	int strict)
{
	uint32_t words[SDW_BUS_ACCESS_MAX];
	uint32_t last_byte;
	uint8_t page1;
	uint8_t page2;
	uint8_t data;
	uint16_t wire_address;
	int paged;
	enum sdw_cmd_op op;
	unsigned index;
	int error;

	/* Refuses a number that is not a peripheral's and a size that is not a batch. */
	if (dev_num > SDW_BUS_DEV_LAST)
		return EINVAL;
	if (count == 0U || count > SDW_BUS_ACCESS_MAX)
		return EINVAL;

	/* Refuses bytes that leave the address space or cross a page window. */
	if (address >= SDW_PR_ADDRESS_END || count > SDW_PR_ADDRESS_END - address)
		return EINVAL;
	last_byte = address + count - 1U;
	if ((address >> SDW_BUS_PAGE_SHIFT) != (last_byte >> SDW_BUS_PAGE_SHIFT))
		return EINVAL;

	/* Splits the address into the page registers and the address on the wire. */
	error = sdw_cmd_page_split(address, &page1, &page2, &wire_address, &paged);
	if (error != 0)
		return error;

	/* A peripheral that has not been numbered has no page registers to use. */
	if (paged != 0 && dev_num == 0U)
		return EINVAL;

	/* Builds one command for every byte. */
	op = SDW_CMD_OP_READ;
	if (is_write != 0)
		op = SDW_CMD_OP_WRITE;
	for (index = 0;
	     index < count;
	     index++) {
		data = 0;
		if (is_write != 0)
			data = bytes[index];
		error = sdw_cmd_build(op, dev_num, (unsigned)wire_address + index,
				      data, 0, &words[index]);
		if (error != 0)
			return error;
	}

	/* Sets the page registers first when the address needs them. */
	if (paged != 0) {
		error = bus_page_set(bus, dev_num, page1, page2, strict);
		if (error != 0)
			return error;
	}

	/* Sends the commands for the bytes; a read collects what came back. */
	if (is_write != 0)
		error = bus_batch(bus, words, count, NULL);
	else
		error = bus_batch(bus, words, count, bytes);

	/*
	 * A write to one of the page registers themselves changes what the
	 * cache says, whatever the answer, so the cache is dropped.
	 */
	if (is_write != 0 && paged == 0 && dev_num != 0U &&
	    address <= SDW_PR_ADDRPAGE2 &&
	    last_byte >= SDW_PR_ADDRPAGE1)
		bus->dev[dev_num].page_known = 0;

	/* A write whose answer is not looked at leaves the page registers in doubt. */
	if (strict == 0) {
		if (dev_num != 0U)
			bus->dev[dev_num].page_known = 0;
		return 0;
	}

	/* Records the outcome and reports a failure to the caller. */
	bus_note_result(bus, dev_num, error, 1);
	if (error != 0)
		return error;

	/* Succeeded: the bytes were read or acknowledged. */
	return 0;
}

/*
 * Reads a 32-bit register as four bytes, least significant first.
 */
static int
bus_read_word(
	struct sdw_bus *bus,
	unsigned dev_num,
	uint32_t address,
	uint32_t *value)
{
	uint8_t bytes[4];
	int error;

	/* Broadcasts and the default number have no 32-bit registers. */
	if (dev_num == 0U || dev_num > SDW_BUS_DEV_LAST)
		return EINVAL;

	/* Reads the four bytes as one batch. */
	error = bus_access(bus, dev_num, address, 0, bytes, 4, 1);
	if (error != 0)
		return error;

	/* Assembles the register from its bytes. */
	*value = (uint32_t)bytes[0] |
		 ((uint32_t)bytes[1] << 8) |
		 ((uint32_t)bytes[2] << 16) |
		 ((uint32_t)bytes[3] << 24);

	/* Succeeded: *value holds the register. */
	return 0;
}

/*
 * Writes a 32-bit register as four bytes, least significant first.
 */
static int
bus_write_word(
	struct sdw_bus *bus,
	unsigned dev_num,
	uint32_t address,
	uint32_t value,
	int strict)
{
	uint8_t bytes[4];
	int error;

	/* Broadcasts and the default number have no 32-bit registers. */
	if (dev_num == 0U || dev_num > SDW_BUS_DEV_LAST)
		return EINVAL;

	/* Splits the register into its bytes. */
	bytes[0] = (uint8_t)(value & 0xFFU);
	bytes[1] = (uint8_t)((value >> 8) & 0xFFU);
	bytes[2] = (uint8_t)((value >> 16) & 0xFFU);
	bytes[3] = (uint8_t)((value >> 24) & 0xFFU);

	/* Writes the four bytes as one batch. */
	error = bus_access(bus, dev_num, address, 1, bytes, 4, strict);
	if (error != 0)
		return error;

	/* Succeeded: the four bytes were written. */
	return 0;
}

/*
 * Reads one byte register.
 */
static int
bus_read_register(
	struct sdw_bus *bus,
	unsigned dev_num,
	uint32_t address,
	uint8_t *value)
{
	int error;

	/* Reads one byte, strictly. */
	error = bus_access(bus, dev_num, address, 0, value, 1, 1);
	if (error != 0)
		return error;

	/* Succeeded: *value holds the byte. */
	return 0;
}

/*
 * Writes one byte register.
 */
static int
bus_write_register(
	struct sdw_bus *bus,
	unsigned dev_num,
	uint32_t address,
	uint8_t value)
{
	uint8_t byte;
	int error;

	/* Writes one byte, strictly. */
	byte = value;
	error = bus_access(bus, dev_num, address, 1, &byte, 1, 1);
	if (error != 0)
		return error;

	/* Succeeded: the byte was acknowledged. */
	return 0;
}

/*
 * Brings the table of peripheral states up to date with the status word.
 *
 * Procedure referenced: Linux 7.1 drivers/soundwire/bus.c
 * (sdw_handle_slave_status).  The default number only tells whether a
 * peripheral waits to be numbered.  A numbered peripheral that left is
 * forgotten (its page cache, and the mirror of the data ports through the
 * epoch); one that appears without having been numbered by this bus is taken
 * as numbered but not initialised; a numbered one is only asked for service
 * once it was initialised.  Every change is also remembered for the next
 * service pass.
 */
static void
bus_refresh(
	struct sdw_bus *bus,
	uint32_t status)
{
	unsigned dev_num;
	unsigned field;
	unsigned bit;

	/* Looks at every device number the status word describes. */
	for (dev_num = 0;
	     dev_num <= SDW_BUS_DEV_LAST;
	     dev_num++) {
		field = (unsigned)((status >> (2U * dev_num)) & SDW_CDNS_SLAVE_STAT_MASK);
		bit = 1U << dev_num;

		/* The default number: only an attach is reported. */
		if (dev_num == 0U) {
			if (field == 0U) {
				bus->dev[0].state = SDW_DEV_ABSENT;
			} else if (bus->dev[0].state == SDW_DEV_ABSENT) {
				bus->dev[0].state = SDW_DEV_ATTACHED;
				bus->pending_attached |= bit;
			}
			continue;
		}

		/* Not attached: a numbered peripheral that was there has left. */
		if (field == 0U) {
			if (bus->dev[dev_num].state != SDW_DEV_ABSENT) {
				bus->dev[dev_num].state = SDW_DEV_ABSENT;
				bus->dev[dev_num].page_known = 0;
				bus->dev[dev_num].timeouts = 0;
				bus->epoch++;
				bus->pending_detached |= bit;
			}
			continue;
		}

		/* The reserved value says nothing about the peripheral. */
		if (field == 3U)
			continue;

		/* Attached or asking for service, but never seen before. */
		if (bus->dev[dev_num].state == SDW_DEV_ABSENT) {
			bus->dev[dev_num].state = SDW_DEV_NUMBERED;
			bus->dev[dev_num].page_known = 0;
			bus->dev[dev_num].timeouts = 0;
			bus->epoch++;
			bus->pending_attached |= bit;
			continue;
		}

		/* Attached and no longer asking for service. */
		if (field == 1U) {
			if (bus->dev[dev_num].state == SDW_DEV_ALERT)
				bus->dev[dev_num].state = SDW_DEV_INITIALIZED;
			continue;
		}

		/* Asking for service: only an initialised peripheral is taken at its word. */
		if (bus->dev[dev_num].state == SDW_DEV_INITIALIZED) {
			bus->dev[dev_num].state = SDW_DEV_ALERT;
			bus->pending_alert |= bit;
		}
	}
}

/*
 * Reads the two status bits of one device number.
 */
static int
bus_status_field(
	struct sdw_bus *bus,
	unsigned dev_num,
	unsigned *field)
{
	uint32_t status;
	int error;

	/* The caller holds the lock; a stopped manager is not read. */
	error = bus_started(bus);
	if (error != 0)
		return error;

	/* Reads the status word and picks the device's bits. */
	status = sdw_cdns_slave_status(bus->cdns);
	*field = (unsigned)((status >> (2U * dev_num)) & SDW_CDNS_SLAVE_STAT_MASK);

	/* Succeeded: *field holds the status of the device number. */
	return 0;
}

/*
 * Waits until a device number shows as attached.
 *
 * It reads the raw status, so it neither depends on nor changes the table;
 * the enumeration that calls it has its own record to keep.  The lock is
 * held for each read and released while sleeping.
 */
static int
bus_wait_present(
	struct sdw_bus *bus,
	unsigned dev_num,
	unsigned timeout_ms,
	const struct ace_cancel *cancel)
{
	uint64_t started;
	unsigned field;
	int error;

	/* Remembers when the wait began. */
	started = bus->io->now_us(bus->io->context);

	/* Reads the status until the peripheral shows, a stop comes or time runs out. */
	for (;;) {
		/* Takes the lock for this one read only. */
		mutex_lock(&bus->lock);

		error = bus_status_field(bus, dev_num, &field);

		mutex_unlock(&bus->lock);

		/* A manager that is not running cannot be waited on. */
		if (error != 0)
			return error;

		/* The peripheral is there, attached or asking for service. */
		if (field == 1U || field == 2U)
			return 0;

		/* Sleeps one step, unless a stop was requested or the time is up. */
		error = bus_wait_step(bus, started, timeout_ms, cancel);
		if (error != 0)
			return error;
	}
}

/*
 * Decides whether a wait goes on and sleeps one step of it.
 *
 * It is called after a read that did not satisfy the wait, so the read after
 * the deadline has already happened by the time it reports a timeout.  A stop
 * request wins over the deadline.
 */
static int
bus_wait_step(
	struct sdw_bus *bus,
	uint64_t started,
	unsigned timeout_ms,
	const struct ace_cancel *cancel)
{
	uint64_t elapsed;
	uint64_t limit;
	uint64_t remaining;
	unsigned step;
	int stop;

	/* A stop request ends the wait at once. */
	stop = ace_cancel_requested(cancel);
	if (stop != 0)
		return ECANCELED;

	/* Works out how much of the time is left. */
	elapsed = bus->io->now_us(bus->io->context) - started;
	limit = (uint64_t)timeout_ms * 1000U;
	if (elapsed >= limit)
		return ETIMEDOUT;
	remaining = limit - elapsed;

	/* Sleeps one step, or what is left of the time when that is less. */
	step = SDW_BUS_POLL_STEP_US;
	if (remaining < (uint64_t)step)
		step = (unsigned)remaining;
	bus->io->sleep_us(bus->io->context, step);

	/* Succeeded: the wait goes on. */
	return 0;
}

/*
 * Works out the clock base and scale registers of a peripheral.
 *
 * Value(s) referenced: Linux 7.1 drivers/soundwire/bus.c
 * (sdw_slave_get_scale_index): the base is the first of the standard source
 * clocks that the controller's clock divides, and the scale is the power of
 * two (up to 64) between that source and the bus clock, written as its
 * exponent plus one.  The bus clock is half the bit rate of the frame.
 */
static int
bus_clock_registers(
	const struct sdw_bus *bus,
	uint8_t *base,
	uint8_t *scale)
{
	uint32_t source;
	uint32_t clock;
	uint32_t ratio;
	unsigned index;

	/* A controller clock of zero has no base. */
	if (bus->shape.mclk_hz == 0U)
		return EINVAL;

	/* Picks the standard source clock that the controller's clock divides. */
	if ((19200000U % bus->shape.mclk_hz) == 0U) {
		source = 19200000U;
		*base = SDW_PR_CLOCK_BASE_19200K;
	} else if ((22579200U % bus->shape.mclk_hz) == 0U) {
		source = 22579200U;
		*base = SDW_PR_CLOCK_BASE_22579K;
	} else if ((24576000U % bus->shape.mclk_hz) == 0U) {
		source = 24576000U;
		*base = SDW_PR_CLOCK_BASE_24576K;
	} else if ((32000000U % bus->shape.mclk_hz) == 0U) {
		source = 32000000U;
		*base = SDW_PR_CLOCK_BASE_32000K;
	} else if ((96000000U % bus->shape.mclk_hz) == 0U) {
		source = 24000000U;
		*base = SDW_PR_CLOCK_BASE_24000K;
	} else {
		return EINVAL;
	}

	/*
	 * The controller's clock is what the manager divides.  The clock on
	 * the wire is half the bit rate of the frame.
	 */
	clock = bus->shape.clock_hz / 2U;
	if (clock == 0U)
		return EINVAL;

	/* The source must be a whole number of bus clocks. */
	if ((source % clock) != 0U)
		return EINVAL;
	ratio = source / clock;

	/* The scale is a power of two up to 64; its register holds the exponent plus one. */
	for (index = 0;
	     index <= SDW_PR_SCALE_INDEX_MAX;
	     index++) {
		if (ratio == (1U << index)) {
			*scale = (uint8_t)(index + 1U);
			return 0;
		}
	}

	/* A ratio that is not a power of two up to 64 has no register value. */
	return EINVAL;
}

/*
 * Initialises a peripheral that has just been numbered.
 *
 * Procedure referenced: Linux 7.1 drivers/soundwire/bus.c
 * (sdw_initialize_slave): the clock registers first, then the clearing of the
 * bus clash that the peripheral may hold from before the interrupts were
 * enabled, then the interrupt mask.  The mask is changed by read-modify-write
 * so a bit the peripheral sets on its own survives.  The parity error is not
 * cleared beforehand, because the CS42L43 reports an invalid parity at start
 * which the driver does not act on.
 */
static int
bus_initialize(
	struct sdw_bus *bus,
	unsigned dev_num,
	unsigned class_code)
{
	uint8_t base;
	uint8_t scale;
	uint8_t int1;
	uint8_t mask;
	int error;

	/* A peripheral with a class has the clock registers; one without has not. */
	if (class_code != 0U) {
		error = bus_clock_registers(bus, &base, &scale);
		if (error != 0)
			return error;

		/* Writes the clock base and the scale of both banks. */
		error = bus_write_register(bus, dev_num, SDW_PR_CLOCK_BASE, base);
		if (error != 0)
			return error;
		error = bus_write_register(bus, dev_num, SDW_PR_CLOCK_SCALE_B0, scale);
		if (error != 0)
			return error;
		error = bus_write_register(bus, dev_num, SDW_PR_CLOCK_SCALE_B1, scale);
		if (error != 0)
			return error;
	}

	/* Reads the interrupt status to see whether a bus clash is already latched. */
	error = bus_read_register(bus, dev_num, SDW_PR_INT1, &int1);
	if (error != 0)
		return error;

	/* Clears a latched bus clash, and only that bit, before the interrupts are enabled. */
	if ((int1 & SDW_PR_INT1_BUS_CLASH) != 0U) {
		kern_logf("sdw: dev%u bus clash before the interrupt mask was set\n",
			  dev_num);
		error = bus_write_register(bus, dev_num, SDW_PR_INT1,
					   SDW_PR_INT1_BUS_CLASH);
		if (error != 0)
			return error;
	}

	/* Enables the interrupt sources the driver handles, keeping every other bit. */
	error = bus_read_register(bus, dev_num, SDW_PR_INTMASK1, &mask);
	if (error != 0)
		return error;
	mask = (uint8_t)(mask | SDW_BUS_INT1_ENABLE | bus->dev[dev_num].int1_extra);
	error = bus_write_register(bus, dev_num, SDW_PR_INTMASK1, mask);
	if (error != 0)
		return error;

	/* Succeeded: the peripheral is ready to be used. */
	return 0;
}

/*
 * Tells whether the unique number is what separates entry index from the
 * others: another entry of the same manufacturer and part is listed.
 *
 * Procedure referenced: Linux 7.1 drivers/soundwire/slave.c
 * (sdw_acpi_find_one).
 */
static unsigned
bus_unique_matters(
	const struct sdw_adr *expected,
	unsigned count,
	unsigned index)
{
	unsigned other;

	for (other = 0;
	     other < count;
	     other++) {
		if (other == index)
			continue;

		if (expected[other].manufacturer != expected[index].manufacturer)
			continue;

		if (expected[other].part != expected[index].part)
			continue;

		/* A second entry of the same part: the unique number decides. */
		return 1;
	}

	/* The part is listed once: its unique number is not compared. */
	return 0;
}

/*
 * Finds the highest device number that neither a listed peripheral nor a
 * stranger already has, or 0 when none is left.
 *
 * The numbers 1 to count belong to the listed peripherals.
 */
static unsigned
bus_number_free(
	unsigned count,
	unsigned taken)
{
	unsigned number;

	for (number = SDW_BUS_DEV_LAST;
	     number > count;
	     number--) {
		if ((taken & (1U << number)) == 0U)
			return number;
	}

	/* Every number above the listed ones is taken. */
	return 0;
}

/*
 * Records that a peripheral at the default number was given a device number:
 * the bus's view of both numbers and of the data ports changes.
 *
 * The caller holds the bus lock.
 */
static void
bus_numbered(
	struct sdw_bus *bus,
	unsigned device)
{
	bus->dev[0].state = SDW_DEV_ABSENT;
	bus->dev[device].state = SDW_DEV_NUMBERED;
	bus->dev[device].generation++;
	bus->dev[device].page_known = 0;
	bus->dev[device].timeouts = 0;
	bus->epoch++;
	bus->pending_attached &= ~(1U | (1U << device));
	bus->pending_detached &= ~(1U << device);
}
