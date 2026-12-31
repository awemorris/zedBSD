/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The TPM's FIFO interface (tpm2.h): locality 0's registers, one data
 * register the command goes into and the response comes out of, and a status
 * register with the count of bytes the chip takes at a time.
 *
 * Every wait looks at a register until its bits are there (tpm_pause()
 * between two looks).  It ends with ETIMEDOUT when its own time or the
 * command's deadline has passed, or when tpm_interrupted() says to give the
 * command up.  A send or a receive that fails gives the locality back itself;
 * the caller's idle() after it does no harm, since a locality that is not
 * active writes nothing.
 *
 * Procedure referenced: PC Client Platform TPM Profile for TPM 2.0, version
 * 1.06, sections 6.5.2.1, 6.5.2.2, 6.5.2.4 and 6.5.2.5.
 */

#include "tpm2.h"

#include <drivers/kapi/clock.h>
#include <drivers/kapi/device-io.h>
#include <uapi/errno.h>

/*
 * The registers of a locality and their bits.  ACCESS is 8 bits wide, STATUS
 * and INTERFACE_ID and DID_VID 32, DATA_FIFO is used one byte at a time.
 * Writing 1 to ACCESS_ACTIVE gives the locality back.  The bits 17 to 19 of
 * INTERFACE_ID choose and lock the interface: the driver never writes there.
 *
 * Values referenced: PC Client Platform TPM Profile for TPM 2.0, version
 * 1.06, Tables 17, 19 and 26 to 29.
 */
#define TIS_ACCESS			0x000U
#define TIS_STATUS			0x018U
#define TIS_DATA_FIFO			0x024U
#define TIS_INTERFACE_ID		0x030U
#define TIS_DID_VID			0xf00U
#define TIS_ACCESS_REQUEST_USE		0x02U
#define TIS_ACCESS_ACTIVE		0x20U
#define TIS_ACCESS_VALID		0x80U
#define TIS_STATUS_EXPECT		0x00000008U
#define TIS_STATUS_DATA_AVAILABLE	0x00000010U
#define TIS_STATUS_GO			0x00000020U
#define TIS_STATUS_COMMAND_READY	0x00000040U
#define TIS_STATUS_VALID		0x00000080U
#define TIS_STATUS_BURST_SHIFT		8U
#define TIS_STATUS_BURST_MASK		0xffffU
#define TIS_STATUS_COMMAND_CANCEL	0x01000000U
#define TIS_INTERFACE_TYPE_MASK		0x0000000fU
#define TIS_INTERFACE_TYPE_FIFO		0x00000000U
#define TIS_INTERFACE_TYPE_FIFO_OLD	0x0000000fU

static int tpm_tis_request(struct tpm_chip *chip);
static int tpm_tis_send(struct tpm_chip *chip, const uint8_t *command, size_t size);
static int tpm_tis_done(struct tpm_chip *chip, int *finished);
static int tpm_tis_receive(struct tpm_chip *chip, uint8_t *response, size_t capacity, size_t *size);
static int tpm_tis_cancel(struct tpm_chip *chip);
static void tpm_tis_idle(struct tpm_chip *chip);
static int tpm_tis_wait_access(struct tpm_chip *chip, uint8_t wanted, uint32_t timeout_ms);
static int tpm_tis_wait_status(struct tpm_chip *chip, uint32_t wanted, int need_burst, uint32_t timeout_ms, uint32_t *status);
static int tpm_tis_wait_burst(struct tpm_chip *chip, uint32_t wanted, uint32_t *burst);
static int tpm_tis_write_command(struct tpm_chip *chip, const uint8_t *command, size_t size);
static int tpm_tis_read_bytes(struct tpm_chip *chip, uint8_t *response, size_t count);
static int tpm_tis_read_response(struct tpm_chip *chip, uint8_t *response, size_t capacity, size_t *size);

/* The FIFO interface. */
const struct tpm_interface_ops tpm_tis_interface = {
	.request = tpm_tis_request,
	.send = tpm_tis_send,
	.done = tpm_tis_done,
	.receive = tpm_tis_receive,
	.cancel = tpm_tis_cancel,
	.idle = tpm_tis_idle
};

/*
 * Tells whether the registers belong to a chip with the FIFO interface.
 */
int
tpm_tis_probe(
	struct tpm_chip *chip)
{
	uint32_t identity;
	uint32_t type;

	/* Reads the vendor and device word; nothing answers with all zeros or all ones. */
	identity = kern_mmio_read32(chip->registers + TIS_DID_VID);
	if (identity == 0U)
		return ENODEV;
	if (identity == 0xffffffffU)
		return ENODEV;

	/* Reads which interface the registers speak, without writing the selection bits. */
	type = kern_mmio_read32(chip->registers + TIS_INTERFACE_ID) & TIS_INTERFACE_TYPE_MASK;

	/* Accepts the FIFO, with the identifier register or the older one without it. */
	if (type == TIS_INTERFACE_TYPE_FIFO)
		return 0;
	if (type == TIS_INTERFACE_TYPE_FIFO_OLD)
		return 0;

	/* Refuses another interface. */
	return EOPNOTSUPP;
}

/*
 * Takes locality 0 (TPM_TIMEOUT_A_MS) and makes the chip ready for a
 * command (TPM_TIMEOUT_B_MS).
 */
static int
tpm_tis_request(
	struct tpm_chip *chip)
{
	uint32_t status;
	int error;

	/* Asks for locality 0 and waits until it is the active one. */
	kern_mmio_write8(chip->registers + TIS_ACCESS, TIS_ACCESS_REQUEST_USE);
	error = tpm_tis_wait_access(chip, TIS_ACCESS_VALID | TIS_ACCESS_ACTIVE, TPM_TIMEOUT_A_MS);
	if (error != 0) {
		/* Takes the pending request back, or gives a late grant back. */
		kern_mmio_write8(chip->registers + TIS_ACCESS, TIS_ACCESS_ACTIVE);
		return error;
	}

	/*
	 * Asks the chip to become ready.  A chip left with a response in it
	 * may only drop it on the first write, so a second one follows when the
	 * first did not make it ready; a ready chip ignores it.
	 */
	kern_mmio_write32(chip->registers + TIS_STATUS, TIS_STATUS_COMMAND_READY);
	status = kern_mmio_read32(chip->registers + TIS_STATUS);
	if ((status & TIS_STATUS_COMMAND_READY) == 0U)
		kern_mmio_write32(chip->registers + TIS_STATUS, TIS_STATUS_COMMAND_READY);

	error = tpm_tis_wait_status(chip, TIS_STATUS_COMMAND_READY, 0, TPM_TIMEOUT_B_MS, &status);
	if (error != 0) {
		tpm_tis_idle(chip);
		return error;
	}

	/* Succeeded: the chip takes a command. */
	return 0;
}

/*
 * Writes the command, as many bytes at a time as the burst count says, and
 * starts it.  EXPECT is 1 before the last byte and 0 after it, else EIO.
 */
static int
tpm_tis_send(
	struct tpm_chip *chip,
	const uint8_t *command,
	size_t size)
{
	int error;

	/* Writes the command and starts it, giving the locality back when that fails. */
	error = tpm_tis_write_command(chip, command, size);
	if (error != 0) {
		tpm_tis_idle(chip);
		return error;
	}

	/* Succeeded: the chip carries the command out. */
	return 0;
}

/*
 * Tells whether the response waits in the FIFO.
 */
static int
tpm_tis_done(
	struct tpm_chip *chip,
	int *finished)
{
	uint32_t status;
	uint32_t wanted;

	/* Looks once: the response is there when dataAvail is set and stsValid says it holds. */
	wanted = TIS_STATUS_VALID | TIS_STATUS_DATA_AVAILABLE;
	status = kern_mmio_read32(chip->registers + TIS_STATUS);

	*finished = 0;
	if ((status & wanted) == wanted)
		*finished = 1;

	/* Succeeded: the look was taken. */
	return 0;
}

/*
 * Reads the header, and then the rest of the response.
 */
static int
tpm_tis_receive(
	struct tpm_chip *chip,
	uint8_t *response,
	size_t capacity,
	size_t *size)
{
	int error;

	/* Reads the response, giving the locality back when that fails. */
	error = tpm_tis_read_response(chip, response, capacity, size);
	if (error != 0) {
		tpm_tis_idle(chip);
		return error;
	}

	/* Succeeded: the whole response is in the buffer. */
	return 0;
}

/*
 * Asks the chip to give the command up.  The chip ends it with a response, or
 * not; done() shows which.
 */
static int
tpm_tis_cancel(
	struct tpm_chip *chip)
{
	/* Writes commandCancel, which the chip takes while it carries a command out. */
	kern_mmio_write32(chip->registers + TIS_STATUS, TIS_STATUS_COMMAND_CANCEL);

	/* Succeeded: the chip was asked. */
	return 0;
}

/*
 * Makes the chip idle and gives the locality back.
 */
static void
tpm_tis_idle(
	struct tpm_chip *chip)
{
	/* Empties the chip's buffers and ends the command, whatever became of it. */
	kern_mmio_write32(chip->registers + TIS_STATUS, TIS_STATUS_COMMAND_READY);

	/* Gives locality 0 back. */
	kern_mmio_write8(chip->registers + TIS_ACCESS, TIS_ACCESS_ACTIVE);
}

/*
 * Waits until the bits wanted of ACCESS are all set, for timeout_ms at most
 * and no longer than the command's deadline.
 */
static int
tpm_tis_wait_access(
	struct tpm_chip *chip,
	uint8_t wanted,
	uint32_t timeout_ms)
{
	uint64_t started;
	uint64_t deadline;
	uint64_t now;
	uint8_t access;
	int ended;

	/* The wait ends with its own time or with the command's, whichever comes first. */
	started = clock_ticks();
	deadline = started + kern_ms_to_ticks(timeout_ms);
	if (chip->deadline < deadline)
		deadline = chip->deadline;

	/* Looks until the bits are there or the time has passed; the time is read before the last look. */
	for (;;) {
		now = clock_ticks();
		access = kern_mmio_read8(chip->registers + TIS_ACCESS);
		if ((access & wanted) == wanted)
			break;

		/* Past the end of the wait, or the command is to be given up. */
		if (now > deadline)
			return ETIMEDOUT;
		ended = tpm_interrupted(chip);
		if (ended != 0)
			return ETIMEDOUT;

		tpm_pause(started);
	}

	/* Succeeded: the bits are set. */
	return 0;
}

/*
 * Waits until the bits wanted of STATUS are all set, and with need_burst
 * until the burst count is not 0 too, for timeout_ms at most and no longer
 * than the command's deadline, and gives the status that had them.
 */
static int
tpm_tis_wait_status(
	struct tpm_chip *chip,
	uint32_t wanted,
	int need_burst,
	uint32_t timeout_ms,
	uint32_t *status)
{
	uint64_t started;
	uint64_t deadline;
	uint64_t now;
	uint32_t seen;
	uint32_t count;
	int ended;

	/* The wait ends with its own time or with the command's, whichever comes first. */
	started = clock_ticks();
	deadline = started + kern_ms_to_ticks(timeout_ms);
	if (chip->deadline < deadline)
		deadline = chip->deadline;

	/* Looks until the bits are there or the time has passed; the time is read before the last look. */
	for (;;) {
		now = clock_ticks();
		seen = kern_mmio_read32(chip->registers + TIS_STATUS);
		count = (seen >> TIS_STATUS_BURST_SHIFT) & TIS_STATUS_BURST_MASK;
		if ((seen & wanted) == wanted) {
			if (!need_burst || count != 0U)
				break;
		}

		/* Past the end of the wait, or the command is to be given up. */
		if (now > deadline)
			return ETIMEDOUT;
		ended = tpm_interrupted(chip);
		if (ended != 0)
			return ETIMEDOUT;

		tpm_pause(started);
	}

	/* Succeeded: reports the status that had the bits. */
	*status = seen;
	return 0;
}

/*
 * Waits, for TIMEOUT_A at most, until the chip has the bits wanted set and
 * takes or gives at least one byte, and gives that burst count.
 */
static int
tpm_tis_wait_burst(
	struct tpm_chip *chip,
	uint32_t wanted,
	uint32_t *burst)
{
	uint32_t status;
	int error;

	/* Waits for the bits and a count above 0. */
	error = tpm_tis_wait_status(chip, wanted, 1, TPM_TIMEOUT_A_MS, &status);
	if (error != 0)
		return error;

	/* Succeeded: reports how many bytes may be moved without a wait. */
	*burst = (status >> TIS_STATUS_BURST_SHIFT) & TIS_STATUS_BURST_MASK;
	return 0;
}

/*
 * Writes every byte of the command into the FIFO, checking Expect around the
 * last one, and starts it.
 */
static int
tpm_tis_write_command(
	struct tpm_chip *chip,
	const uint8_t *command,
	size_t size)
{
	size_t offset;
	uint32_t burst;
	uint32_t status;
	int error;

	/* Writes all but the last byte, as many at a time as the chip takes. */
	offset = 0;
	while (offset + 1U < size) {
		error = tpm_tis_wait_burst(chip, 0U, &burst);
		if (error != 0)
			return error;

		/* Writes what the chip takes now. */
		while (burst != 0U && offset + 1U < size) {
			kern_mmio_write8(chip->registers + TIS_DATA_FIFO, command[offset]);
			offset++;
			burst--;
		}
	}

	/* The chip still expects the last byte. */
	error = tpm_tis_wait_status(chip, TIS_STATUS_VALID, 0, TPM_TIMEOUT_A_MS, &status);
	if (error != 0)
		return error;
	if ((status & TIS_STATUS_EXPECT) == 0U)
		return EIO;

	/* Writes the last byte. */
	error = tpm_tis_wait_burst(chip, 0U, &burst);
	if (error != 0)
		return error;
	kern_mmio_write8(chip->registers + TIS_DATA_FIFO, command[offset]);

	/* The chip has the whole command. */
	error = tpm_tis_wait_status(chip, TIS_STATUS_VALID, 0, TPM_TIMEOUT_A_MS, &status);
	if (error != 0)
		return error;
	if ((status & TIS_STATUS_EXPECT) != 0U)
		return EIO;

	/* Starts the command. */
	kern_mmio_write32(chip->registers + TIS_STATUS, TIS_STATUS_GO);

	/* Succeeded: the command runs. */
	return 0;
}

/*
 * Reads count bytes of the response out of the FIFO, as many at a time as the
 * chip gives.
 */
static int
tpm_tis_read_bytes(
	struct tpm_chip *chip,
	uint8_t *response,
	size_t count)
{
	size_t offset;
	uint32_t wanted;
	uint32_t burst;
	int error;

	/* Reads while bytes are missing, waiting for dataAvail and the burst count before each run. */
	wanted = TIS_STATUS_VALID | TIS_STATUS_DATA_AVAILABLE;
	offset = 0;
	while (offset < count) {
		error = tpm_tis_wait_burst(chip, wanted, &burst);
		if (error != 0)
			return error;

		/* Reads what the chip gives now, never past what is asked for. */
		while (burst != 0U && offset < count) {
			response[offset] = kern_mmio_read8(chip->registers + TIS_DATA_FIFO);
			offset++;
			burst--;
		}
	}

	/* Succeeded: the bytes are read. */
	return 0;
}

/*
 * Reads the header of the response, checks its size, reads the rest and
 * checks that the chip has nothing left.
 */
static int
tpm_tis_read_response(
	struct tpm_chip *chip,
	uint8_t *response,
	size_t capacity,
	size_t *size)
{
	uint32_t declared;
	uint32_t status;
	int error;

	/* Refuses a buffer that has no room for a header. */
	if (capacity < TPM_HEADER_SIZE)
		return EMSGSIZE;

	/* Reads the header. */
	error = tpm_tis_read_bytes(chip, response, TPM_HEADER_SIZE);
	if (error != 0)
		return error;

	/* The whole size is the header's second field, big endian. */
	declared = (uint32_t)response[2] << 24;
	declared |= (uint32_t)response[3] << 16;
	declared |= (uint32_t)response[4] << 8;
	declared |= (uint32_t)response[5];

	/* Refuses a size below a header's, and one past the buffer, before reading more. */
	if (declared < TPM_HEADER_SIZE)
		return EIO;
	if (declared > capacity)
		return EMSGSIZE;

	/* Reads the rest of the response. */
	error = tpm_tis_read_bytes(chip, response + TPM_HEADER_SIZE, declared - TPM_HEADER_SIZE);
	if (error != 0)
		return error;

	/* A chip with more to give than the header said is out of step with the driver. */
	error = tpm_tis_wait_status(chip, TIS_STATUS_VALID, 0, TPM_TIMEOUT_A_MS, &status);
	if (error != 0)
		return error;
	if ((status & TIS_STATUS_DATA_AVAILABLE) != 0U)
		return EIO;

	/* Succeeded: reports the size of the whole response. */
	*size = declared;
	return 0;
}
