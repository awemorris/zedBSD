/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The TPM's command and response buffer interface (tpm2.h): the command and
 * the response lie in memory the chip and the processor share, and a few
 * control registers start, end and cancel a command.
 *
 * The registers are locality 0's page with the control area inside it; the two
 * buffers are where the control area says, inside that page or apart from it.
 * A chip started through a firmware method is asked to run or cancel a command
 * by the firmware after its registers are written (tpm_acpi_start()); one of
 * TPM_START_ACPI shows the control area alone, with no locality and no
 * CONTROL_REQUEST, so it takes a command whenever START reads 0.
 * Every wait looks at a register until its bits are there (tpm_pause()
 * between two looks).  It ends with ETIMEDOUT when its own time or the
 * command's deadline has passed, or when tpm_interrupted() says to give the
 * command up.  A register that reads all ones answers nothing, so no wait
 * takes it for the bits it looks for.
 */

#include "tpm2.h"

#include <drivers/kapi/clock.h>
#include <drivers/kapi/device-io.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/pmem.h>
#include <uapi/errno.h>

/*
 * The registers of a locality and the registers of its control area, the
 * latter counted from the area's start, with their bits.  All are 32 bits
 * wide.  COMMAND_LOW and COMMAND_HIGH are the two halves of the command
 * buffer's address, RESPONSE_LOW and RESPONSE_HIGH of the response buffer's.
 * The chip clears a bit of CONTROL_REQUEST when it has done it
 * (TPM_TIMEOUT_C_MS), and START when the response is there.  CANCEL is written
 * 1, and 0 when the command has ended.  The bits 17 to 19 of INTERFACE_ID
 * choose and lock the interface: the driver never writes there.  VENDOR_ID,
 * the upper half of the 64-bit INTERFACE_ID, has the vendor in its low 16 bits
 * and the device in its high ones; the FIFO's DID_VID at 0xf00 is a reserved
 * place here.
 *
 * Values referenced: PC Client Platform TPM Profile for TPM 2.0, version
 * 1.06, Tables 20 and 32 to 40.
 */
#define CRB_LOCALITY_STATE		0x000U
#define CRB_LOCALITY_CONTROL		0x008U
#define CRB_INTERFACE_ID		0x030U
#define CRB_VENDOR_ID			0x034U
#define CRB_DATA			0x080U
#define CRB_CONTROL_REQUEST		0x000U
#define CRB_CONTROL_STATUS		0x004U
#define CRB_CANCEL			0x008U
#define CRB_START			0x00cU
#define CRB_COMMAND_SIZE		0x018U
#define CRB_COMMAND_LOW			0x01cU
#define CRB_COMMAND_HIGH		0x020U
#define CRB_RESPONSE_SIZE		0x024U
#define CRB_RESPONSE_LOW		0x028U
#define CRB_RESPONSE_HIGH		0x02cU
#define CRB_LOCALITY_STATE_ASSIGNED	0x00000002U
#define CRB_LOCALITY_STATE_ACTIVE	0x0000001cU
#define CRB_LOCALITY_STATE_VALID	0x00000080U
#define CRB_LOCALITY_CONTROL_REQUEST	0x00000001U
#define CRB_LOCALITY_CONTROL_GIVE_BACK	0x00000002U
#define CRB_REQUEST_COMMAND_READY	0x00000001U
#define CRB_REQUEST_GO_IDLE		0x00000002U
#define CRB_STATUS_FATAL		0x00000001U
#define CRB_STATUS_IDLE			0x00000002U
#define CRB_INTERFACE_TYPE_MASK		0x0000000fU
#define CRB_INTERFACE_TYPE_CRB		0x00000001U

/* What a register that answers nothing reads. */
#define CRB_NOTHING			0xffffffffU

/* The most of a buffer the driver uses. */
#define CRB_BUFFER_MAX			4096U

static int tpm_crb_request(struct tpm_chip *chip);
static int tpm_crb_send(struct tpm_chip *chip, const uint8_t *command, size_t size);
static int tpm_crb_done(struct tpm_chip *chip, int *finished);
static int tpm_crb_receive(struct tpm_chip *chip, uint8_t *response, size_t capacity, size_t *size);
static int tpm_crb_cancel(struct tpm_chip *chip);
static void tpm_crb_idle(struct tpm_chip *chip);
static int tpm_crb_uses_firmware(const struct tpm_chip *chip);
static int tpm_crb_take_locality(struct tpm_chip *chip);
static void tpm_crb_give_locality(struct tpm_chip *chip);
static int tpm_crb_wait(struct tpm_chip *chip, const volatile uint8_t *at, uint32_t mask, uint32_t wanted, uint32_t timeout_ms);
static int tpm_crb_status(struct tpm_chip *chip, uint32_t *status);
static int tpm_crb_make_ready(struct tpm_chip *chip);
static int tpm_crb_map_buffers(struct tpm_chip *chip, uint64_t page);
static int tpm_crb_map_buffer(struct tpm_chip *chip, uint64_t page, uint64_t address, uint32_t size, volatile uint8_t **window, size_t *window_size);
static void tpm_crb_unmap_buffer(struct tpm_chip *chip, volatile uint8_t **window, size_t *window_size);

/* The command and response buffer interface. */
const struct tpm_interface_ops tpm_crb_interface = {
	.request = tpm_crb_request,
	.send = tpm_crb_send,
	.done = tpm_crb_done,
	.receive = tpm_crb_receive,
	.cancel = tpm_crb_cancel,
	.idle = tpm_crb_idle
};

/*
 * Tells whether a chip with this interface is there, reads where its two
 * buffers are and maps them.
 */
int
tpm_crb_probe(
	struct tpm_chip *chip,
	uint64_t page)
{
	uint32_t identity;
	uint32_t status;
	uint32_t type;
	int error;

	/* Looks at the identification registers, where the chip shows them. */
	if (chip->registers != NULL) {
		identity = kern_mmio_read32(chip->registers + CRB_VENDOR_ID);
		if (identity == 0U)
			return ENODEV;
		if (identity == CRB_NOTHING)
			return ENODEV;

		/* Reads which interface the registers speak, without writing the selection bits. */
		type = kern_mmio_read32(chip->registers + CRB_INTERFACE_ID) & CRB_INTERFACE_TYPE_MASK;
		if (type != CRB_INTERFACE_TYPE_CRB)
			return EOPNOTSUPP;
	} else {
		/* A control area alone shows only that it answers. */
		status = kern_mmio_read32(chip->control + CRB_CONTROL_STATUS);
		if (status == CRB_NOTHING)
			return ENODEV;
	}

	/* Gives the waits a time: the record's is 0, which would end every one at once. */
	chip->deadline = clock_ticks() + kern_ms_to_ticks(TPM_TIMEOUT_A_MS);
	chip->wait = TPM_WAIT_POWER;

	/* Takes locality 0 for the reading. */
	error = tpm_crb_take_locality(chip);
	if (error != 0)
		return error;

	/*
	 * An idle chip need not show its buffers' places, so it is made ready
	 * first.  One that does not answer is read all the same: the first
	 * command finds it.
	 */
	chip->deadline = clock_ticks() + kern_ms_to_ticks(2U * TPM_TIMEOUT_C_MS);
	(void)tpm_crb_make_ready(chip);

	/* Reads and maps the buffers, then makes the chip idle and gives the locality back, however that went. */
	error = tpm_crb_map_buffers(chip, page);
	tpm_crb_idle(chip);
	if (error != 0)
		return error;

	/* Succeeded: the chip's buffers are mapped. */
	return 0;
}

/*
 * Unmaps the two buffers and forgets them.
 */
void
tpm_crb_release(
	struct tpm_chip *chip)
{
	/* Each one that is mapped apart is given back; one in the registers' page has nothing to give. */
	tpm_crb_unmap_buffer(chip, &chip->command_window, &chip->command_window_size);
	tpm_crb_unmap_buffer(chip, &chip->response_window, &chip->response_window_size);
}

/*
 * Takes locality 0 (TPM_TIMEOUT_A_MS) and makes the chip ready for a
 * command (TPM_TIMEOUT_B_MS, TPM_TIMEOUT_C_MS).
 */
static int
tpm_crb_request(
	struct tpm_chip *chip)
{
	int error;

	/* Takes locality 0. */
	error = tpm_crb_take_locality(chip);
	if (error != 0)
		return error;

	/* Makes the chip ready, giving the locality back when that fails. */
	error = tpm_crb_make_ready(chip);
	if (error != 0) {
		tpm_crb_give_locality(chip);
		return error;
	}

	/* Succeeded: the chip takes a command. */
	return 0;
}

/*
 * Copies the command into its buffer and starts it, asking the firmware too
 * where the chip needs it; EIO when the firmware says no.
 */
static int
tpm_crb_send(
	struct tpm_chip *chip,
	const uint8_t *command,
	size_t size)
{
	size_t offset;
	int error;

	/* Refuses a command the buffer has no room for. */
	if (size > chip->command_window_size)
		return EINVAL;

	/* Copies the command a byte at a time, from the buffer's start. */
	for (offset = 0U; offset < size; offset++)
		kern_mmio_write8(chip->command_window + offset, command[offset]);

	/* Starts it. */
	kern_mmio_write32(chip->control + CRB_START, 1U);

	/* Some chips run it only once the firmware was asked; a refusal takes START back. */
	if (tpm_crb_uses_firmware(chip)) {
		error = tpm_acpi_start(chip);
		if (error != 0) {
			kern_mmio_write32(chip->control + CRB_START, 0U);
			return error;
		}
	}

	/* Succeeded: the command runs. */
	return 0;
}

/*
 * Tells whether the chip has finished; ENXIO when it reports a fatal error.
 */
static int
tpm_crb_done(
	struct tpm_chip *chip,
	int *finished)
{
	uint32_t status;
	uint32_t start;
	int error;

	/* Not finished, until START says so. */
	*finished = 0;

	/* A chip that says it is broken ends the wait. */
	error = tpm_crb_status(chip, &status);
	if (error != 0)
		return error;

	/* The chip clears START when the response is there; all ones is not yet. */
	start = kern_mmio_read32(chip->control + CRB_START);
	if (start == 0U)
		*finished = 1;

	/* Succeeded: the look was taken. */
	return 0;
}

/*
 * Copies the header, and then the rest of the response, out of its buffer.
 */
static int
tpm_crb_receive(
	struct tpm_chip *chip,
	uint8_t *response,
	size_t capacity,
	size_t *size)
{
	uint32_t declared;
	size_t offset;

	/* Refuses a buffer that has no room for a header. */
	if (capacity < TPM_HEADER_SIZE)
		return EMSGSIZE;

	/* Reads the header. */
	for (offset = 0U; offset < TPM_HEADER_SIZE; offset++)
		response[offset] = kern_mmio_read8(chip->response_window + offset);

	/* The whole size is the header's second field, big endian. */
	declared = (uint32_t)response[2] << 24;
	declared |= (uint32_t)response[3] << 16;
	declared |= (uint32_t)response[4] << 8;
	declared |= (uint32_t)response[5];

	/* Refuses a size below a header's or past the chip's buffer, and one past the caller's room. */
	if (declared < TPM_HEADER_SIZE)
		return EIO;
	if (declared > chip->response_window_size)
		return EIO;
	if (declared > capacity)
		return EMSGSIZE;

	/* Reads the rest of the response. */
	for (offset = TPM_HEADER_SIZE; offset < declared; offset++)
		response[offset] = kern_mmio_read8(chip->response_window + offset);

	/* Succeeded: reports the size of the whole response. */
	*size = declared;
	return 0;
}

/*
 * Asks the chip to give the command up.  The chip ends it with a response, or
 * not; done() shows which.
 */
static int
tpm_crb_cancel(
	struct tpm_chip *chip)
{
	/* Sets CANCEL; idle() takes it back once the command has ended. */
	kern_mmio_write32(chip->control + CRB_CANCEL, 1U);

	/* Where the firmware starts commands it cancels them too; the wait shows whether it did. */
	if (tpm_crb_uses_firmware(chip))
		(void)tpm_acpi_start(chip);

	/* Succeeded: the chip was asked. */
	return 0;
}

/*
 * Ends the cancelling, makes the chip idle and gives the locality back.
 *
 * Procedure referenced: PC Client Platform TPM Profile for TPM 2.0, version
 * 1.06, sections 6.5.3.3 and 6.5.3.5, and Table 41.
 */
static void
tpm_crb_idle(
	struct tpm_chip *chip)
{
	uint32_t start;

	/* A command that still runs keeps its cancel: taking it back would let it go on. */
	start = kern_mmio_read32(chip->control + CRB_START);
	if (start == 0U) {
		kern_mmio_write32(chip->control + CRB_CANCEL, 0U);

		/* A chip that shows its locality is made idle, which drops its response. */
		if (chip->registers != NULL) {
			kern_mmio_write32(chip->control + CRB_CONTROL_REQUEST, CRB_REQUEST_GO_IDLE);
			(void)tpm_crb_wait(chip, chip->control + CRB_CONTROL_REQUEST, CRB_REQUEST_GO_IDLE, 0U, TPM_TIMEOUT_C_MS);
		}
	}

	/* Gives locality 0 back, whatever became of the command. */
	tpm_crb_give_locality(chip);
}

/* Tells whether the chip's commands are started through a firmware method. */
static int
tpm_crb_uses_firmware(
	const struct tpm_chip *chip)
{
	if (chip->start_method == TPM_START_ACPI)
		return 1;
	if (chip->start_method == TPM_START_CRB_ACPI)
		return 1;

	return 0;
}

/* Asks for locality 0 and waits until it is the active one (TPM_TIMEOUT_A_MS); a chip without the registers has none. */
static int
tpm_crb_take_locality(
	struct tpm_chip *chip)
{
	uint32_t mask;
	uint32_t wanted;
	int error;

	/* A control area alone has no locality to take. */
	if (chip->registers == NULL)
		return 0;

	/* The chip says it is valid, the locality is assigned, and the active one is 0. */
	mask = CRB_LOCALITY_STATE_VALID | CRB_LOCALITY_STATE_ASSIGNED | CRB_LOCALITY_STATE_ACTIVE;
	wanted = CRB_LOCALITY_STATE_VALID | CRB_LOCALITY_STATE_ASSIGNED;

	/* Asks and waits for the grant. */
	kern_mmio_write32(chip->registers + CRB_LOCALITY_CONTROL, CRB_LOCALITY_CONTROL_REQUEST);
	error = tpm_crb_wait(chip, chip->registers + CRB_LOCALITY_STATE, mask, wanted, TPM_TIMEOUT_A_MS);
	if (error != 0) {
		/* Takes the request back, or gives a late grant back. */
		tpm_crb_give_locality(chip);
		return error;
	}

	/* Succeeded: the locality is the driver's. */
	return 0;
}

/* Gives locality 0 back, or takes a pending request back. */
static void
tpm_crb_give_locality(
	struct tpm_chip *chip)
{
	/* A control area alone has no locality to give. */
	if (chip->registers == NULL)
		return;

	/* One bit at a time: this one only. */
	kern_mmio_write32(chip->registers + CRB_LOCALITY_CONTROL, CRB_LOCALITY_CONTROL_GIVE_BACK);
}

/*
 * Waits until the bits of mask in the register at at read wanted, for
 * timeout_ms at most and no longer than the command's deadline.
 */
static int
tpm_crb_wait(
	struct tpm_chip *chip,
	const volatile uint8_t *at,
	uint32_t mask,
	uint32_t wanted,
	uint32_t timeout_ms)
{
	uint64_t started;
	uint64_t deadline;
	uint64_t now;
	uint32_t value;
	int ended;

	/* The wait ends with its own time or with the command's, whichever comes first. */
	started = clock_ticks();
	deadline = started + kern_ms_to_ticks(timeout_ms);
	if (chip->deadline < deadline)
		deadline = chip->deadline;

	/* Looks until the bits are there or the time has passed; the time is read before the last look. */
	for (;;) {
		now = clock_ticks();
		value = kern_mmio_read32(at);
		if (value != CRB_NOTHING) {
			/* A register that answers is the only one whose bits count. */
			if ((value & mask) == wanted)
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

	/* Succeeded: the register reads as wanted. */
	return 0;
}

/* Reads the control area's status, ENXIO when the chip reports a fatal error. */
static int
tpm_crb_status(
	struct tpm_chip *chip,
	uint32_t *status)
{
	uint32_t value;

	/* Reports the status as it reads. */
	value = kern_mmio_read32(chip->control + CRB_CONTROL_STATUS);
	*status = value;

	/* All ones is a chip that does not answer, not one that reports. */
	if (value != CRB_NOTHING) {
		if ((value & CRB_STATUS_FATAL) != 0U)
			return ENXIO;
	}

	/* Succeeded: the status is read. */
	return 0;
}

/*
 * Brings a chip whose locality is taken to where it takes a command.
 *
 * Procedure referenced: PC Client Platform TPM Profile for TPM 2.0, version
 * 1.06, sections 6.5.3.3 and 6.5.3.5, and Table 41.
 */
static int
tpm_crb_make_ready(
	struct tpm_chip *chip)
{
	uint32_t status;
	uint32_t cancel;
	int error;

	/* A chip that says it is broken is left alone. */
	error = tpm_crb_status(chip, &status);
	if (error != 0)
		return error;

	/*
	 * Waits out a command that still runs.  Such a chip ignores
	 * CONTROL_REQUEST, which reads 0, so it would seem ready and its old
	 * response would be taken for the next command's.
	 */
	error = tpm_crb_wait(chip, chip->control + CRB_START, 0xffffffffU, 0U, TPM_TIMEOUT_B_MS);
	if (error != 0)
		return error;

	/* Takes back a cancel left set, only now that no command runs. */
	cancel = kern_mmio_read32(chip->control + CRB_CANCEL);
	if (cancel != 0U)
		kern_mmio_write32(chip->control + CRB_CANCEL, 0U);

	/* A control area alone has no CONTROL_REQUEST: with START 0 it takes a command. */
	if (chip->registers == NULL)
		return 0;

	/* A chip that holds a response ignores cmdReady, so it goes idle first. */
	if ((status & CRB_STATUS_IDLE) == 0U) {
		kern_mmio_write32(chip->control + CRB_CONTROL_REQUEST, CRB_REQUEST_GO_IDLE);
		error = tpm_crb_wait(chip, chip->control + CRB_CONTROL_REQUEST, CRB_REQUEST_GO_IDLE, 0U, TPM_TIMEOUT_C_MS);
		if (error != 0)
			return error;
	}

	/* Asks it to become ready, and waits until the request is taken and the chip is not idle. */
	kern_mmio_write32(chip->control + CRB_CONTROL_REQUEST, CRB_REQUEST_COMMAND_READY);
	error = tpm_crb_wait(chip, chip->control + CRB_CONTROL_REQUEST, CRB_REQUEST_COMMAND_READY, 0U, TPM_TIMEOUT_C_MS);
	if (error != 0)
		return error;
	error = tpm_crb_wait(chip, chip->control + CRB_CONTROL_STATUS, CRB_STATUS_IDLE, 0U, TPM_TIMEOUT_C_MS);
	if (error != 0)
		return error;

	/* Succeeded: the chip takes a command. */
	return 0;
}

/* Reads the places and sizes of the two buffers, once, and maps them. */
static int
tpm_crb_map_buffers(
	struct tpm_chip *chip,
	uint64_t page)
{
	uint32_t command_size;
	uint32_t command_low;
	uint32_t command_high;
	uint32_t response_size;
	uint32_t response_low;
	uint32_t response_high;
	uint64_t command_address;
	uint64_t response_address;
	int error;

	/* Reads the command buffer's place and size. */
	command_size = kern_mmio_read32(chip->control + CRB_COMMAND_SIZE);
	command_low = kern_mmio_read32(chip->control + CRB_COMMAND_LOW);
	command_high = kern_mmio_read32(chip->control + CRB_COMMAND_HIGH);
	command_address = (uint64_t)command_low | ((uint64_t)command_high << 32);

	/* Reads the response buffer's place and size. */
	response_size = kern_mmio_read32(chip->control + CRB_RESPONSE_SIZE);
	response_low = kern_mmio_read32(chip->control + CRB_RESPONSE_LOW);
	response_high = kern_mmio_read32(chip->control + CRB_RESPONSE_HIGH);
	response_address = (uint64_t)response_low | ((uint64_t)response_high << 32);

	/* Says what the chip names, as it read. */
	kern_logf("tpm: command buffer 0x%llx+%u, response buffer 0x%llx+%u\n",
		  (unsigned long long)command_address,
		  command_size,
		  (unsigned long long)response_address,
		  response_size);

	/* Maps the command buffer. */
	error = tpm_crb_map_buffer(chip, page, command_address, command_size, &chip->command_window, &chip->command_window_size);
	if (error != 0)
		return error;

	/* Maps the response buffer, giving the command's back when that fails. */
	error = tpm_crb_map_buffer(chip, page, response_address, response_size, &chip->response_window, &chip->response_window_size);
	if (error != 0) {
		tpm_crb_release(chip);
		return error;
	}

	/* Succeeded: both buffers have a window. */
	return 0;
}

/*
 * Gives the window of one buffer: the bytes in the registers' page, which are
 * mapped already, or a mapping of their own.  EIO for what cannot be a buffer.
 */
static int
tpm_crb_map_buffer(
	struct tpm_chip *chip,
	uint64_t page,
	uint64_t address,
	uint32_t size,
	volatile uint8_t **window,
	size_t *window_size)
{
	uint64_t offset;
	uint32_t room;
	void *mapped;
	int inside;
	int error;

	/* Refuses a size that is no answer or has no room for a header. */
	if (size == CRB_NOTHING)
		return EIO;
	if (size < TPM_HEADER_SIZE)
		return EIO;

	/* Refuses a place that is none. */
	if (address == 0U)
		return EIO;
	if (address == UINT64_MAX)
		return EIO;

	/* A buffer is never used past the largest message. */
	if (size > CRB_BUFFER_MAX)
		size = CRB_BUFFER_MAX;

	/* Refuses one that would run past the end of the address space. */
	if (address > UINT64_MAX - size)
		return EIO;

	/* Tells whether the buffer lies in the registers' page. */
	inside = 0;
	if (chip->registers != NULL && address >= page) {
		if (address - page < TPM_REGISTERS_SIZE)
			inside = 1;
	}

	/* One in the page is behind the registers, and ends where the page does. */
	if (inside) {
		offset = address - page;
		if (offset < CRB_DATA)
			return EIO;

		room = TPM_REGISTERS_SIZE - (uint32_t)offset;
		if (size > room)
			size = room;
		if (size < TPM_HEADER_SIZE)
			return EIO;

		/* Succeeded: the window is part of the page. */
		*window = chip->registers + offset;
		*window_size = size;
		return 0;
	}

	/* One outside gets a mapping of its own. */
	error = kern_device_map(address, size, KERN_DEVICE_UNCACHED, &mapped);
	if (error != 0)
		return error;

	/* Hands the mapping to the caller. */
	*window = mapped;
	*window_size = size;

	/* Succeeded: the buffer has a window. */
	return 0;
}

/* Forgets a buffer's window, and unmaps it when it has a mapping of its own. */
static void
tpm_crb_unmap_buffer(
	struct tpm_chip *chip,
	volatile uint8_t **window,
	size_t *window_size)
{
	volatile uint8_t *at;
	int inside;

	/* Nothing to forget. */
	at = *window;
	if (at == NULL)
		return;

	/* Tells whether the window is part of the registers' page. */
	inside = 0;
	if (chip->registers != NULL && at >= chip->registers) {
		if (at < chip->registers + TPM_REGISTERS_SIZE)
			inside = 1;
	}

	/* A mapping of its own goes back with the size it was made with. */
	if (!inside)
		(void)kern_device_unmap((void *)at, *window_size);

	/* Forgets the window. */
	*window = NULL;
	*window_size = 0U;
}
