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
 * Not implemented yet.
 */

#include "tpm2.h"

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

/* Marks a parameter an operation does not use. */
#define UNUSED_PARAMETER(parameter)	((void)(parameter))

static int tpm_tis_request(struct tpm_chip *chip);
static int tpm_tis_send(struct tpm_chip *chip, const uint8_t *command, size_t size);
static int tpm_tis_done(struct tpm_chip *chip, int *finished);
static int tpm_tis_receive(struct tpm_chip *chip, uint8_t *response, size_t capacity, size_t *size);
static int tpm_tis_cancel(struct tpm_chip *chip);
static void tpm_tis_idle(struct tpm_chip *chip);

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
	UNUSED_PARAMETER(chip);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Takes locality 0 (TPM_TIMEOUT_A_MS) and makes the chip ready for a
 * command (TPM_TIMEOUT_B_MS).
 */
static int
tpm_tis_request(
	struct tpm_chip *chip)
{
	UNUSED_PARAMETER(chip);

	/* Not implemented yet. */
	return ENOSYS;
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
	UNUSED_PARAMETER(chip);
	UNUSED_PARAMETER(command);
	UNUSED_PARAMETER(size);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Tells whether the response waits in the FIFO.
 */
static int
tpm_tis_done(
	struct tpm_chip *chip,
	int *finished)
{
	UNUSED_PARAMETER(chip);
	UNUSED_PARAMETER(finished);

	/* Not implemented yet. */
	return ENOSYS;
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
tpm_tis_cancel(
	struct tpm_chip *chip)
{
	UNUSED_PARAMETER(chip);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Makes the chip idle and gives the locality back.
 */
static void
tpm_tis_idle(
	struct tpm_chip *chip)
{
	UNUSED_PARAMETER(chip);
}
