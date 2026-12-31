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
 * Not implemented yet.
 */

#include "tpm2.h"

#include <uapi/errno.h>

/*
 * The registers of a locality and their bits.  All are 32 bits wide;
 * COMMAND_LOW and COMMAND_HIGH are the command buffer's address and
 * RESPONSE_ADDRESS, 64 bits, the response buffer's.  The chip clears a bit of
 * CONTROL_REQUEST when it has done it (TPM_TIMEOUT_C_MS), and START when the
 * response is there.  CANCEL is written 1, and 0 when the command has ended.
 * The bits 17 to 19 of INTERFACE_ID choose and lock the interface: the driver
 * never writes there.  VENDOR_ID, the upper half of the 64-bit INTERFACE_ID,
 * has the vendor in its low 16 bits and the device in its high ones; the
 * FIFO's DID_VID at 0xf00 is a reserved place here.
 *
 * Values referenced: PC Client Platform TPM Profile for TPM 2.0, version
 * 1.06, Tables 20 and 32 to 40.
 */
#define CRB_LOCALITY_STATE		0x000U
#define CRB_LOCALITY_CONTROL		0x008U
#define CRB_LOCALITY_STATUS		0x00cU
#define CRB_INTERFACE_ID		0x030U
#define CRB_VENDOR_ID			0x034U
#define CRB_CONTROL_REQUEST		0x040U
#define CRB_CONTROL_STATUS		0x044U
#define CRB_CANCEL			0x048U
#define CRB_START			0x04cU
#define CRB_COMMAND_SIZE		0x058U
#define CRB_COMMAND_LOW			0x05cU
#define CRB_COMMAND_HIGH		0x060U
#define CRB_RESPONSE_SIZE		0x064U
#define CRB_RESPONSE_ADDRESS		0x068U
#define CRB_DATA			0x080U
#define CRB_LOCALITY_STATE_ASSIGNED	0x00000002U
#define CRB_LOCALITY_STATE_VALID	0x00000080U
#define CRB_LOCALITY_CONTROL_REQUEST	0x00000001U
#define CRB_LOCALITY_CONTROL_GIVE_BACK	0x00000002U
#define CRB_LOCALITY_STATUS_GRANTED	0x00000001U
#define CRB_REQUEST_COMMAND_READY	0x00000001U
#define CRB_REQUEST_GO_IDLE		0x00000002U
#define CRB_STATUS_FATAL		0x00000001U
#define CRB_STATUS_IDLE			0x00000002U
#define CRB_INTERFACE_TYPE_MASK		0x0000000fU
#define CRB_INTERFACE_TYPE_CRB		0x00000001U

/* Marks a parameter an operation does not use. */
#define UNUSED_PARAMETER(parameter)	((void)(parameter))

static int tpm_crb_request(struct tpm_chip *chip);
static int tpm_crb_send(struct tpm_chip *chip, const uint8_t *command, size_t size);
static int tpm_crb_done(struct tpm_chip *chip, int *finished);
static int tpm_crb_receive(struct tpm_chip *chip, uint8_t *response, size_t capacity, size_t *size);
static int tpm_crb_cancel(struct tpm_chip *chip);
static void tpm_crb_idle(struct tpm_chip *chip);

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
 * Tells whether the registers belong to a chip with this interface, and
 * maps its two buffers.
 */
int
tpm_crb_probe(
	struct tpm_chip *chip,
	uint64_t page)
{
	UNUSED_PARAMETER(chip);
	UNUSED_PARAMETER(page);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Unmaps the two buffers.
 */
void
tpm_crb_release(
	struct tpm_chip *chip)
{
	UNUSED_PARAMETER(chip);
}

/*
 * Takes locality 0 (TPM_TIMEOUT_A_MS) and makes the chip ready for a
 * command (TPM_TIMEOUT_C_MS).
 */
static int
tpm_crb_request(
	struct tpm_chip *chip)
{
	UNUSED_PARAMETER(chip);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Copies the command into its buffer and starts it, through the firmware too
 * where the start method says so (tpm_acpi_start()).
 */
static int
tpm_crb_send(
	struct tpm_chip *chip,
	const uint8_t *command,
	size_t size)
{
	UNUSED_PARAMETER(chip);
	UNUSED_PARAMETER(command);
	UNUSED_PARAMETER(size);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Tells whether the chip has finished; ENXIO when it reports a fatal error.
 */
static int
tpm_crb_done(
	struct tpm_chip *chip,
	int *finished)
{
	UNUSED_PARAMETER(chip);
	UNUSED_PARAMETER(finished);

	/* Not implemented yet. */
	return ENOSYS;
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
	UNUSED_PARAMETER(chip);
	UNUSED_PARAMETER(response);
	UNUSED_PARAMETER(capacity);
	UNUSED_PARAMETER(size);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Asks the chip to give the command up.
 */
static int
tpm_crb_cancel(
	struct tpm_chip *chip)
{
	UNUSED_PARAMETER(chip);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Ends the cancelling, makes the chip idle and gives the locality back.
 */
static void
tpm_crb_idle(
	struct tpm_chip *chip)
{
	UNUSED_PARAMETER(chip);
}
