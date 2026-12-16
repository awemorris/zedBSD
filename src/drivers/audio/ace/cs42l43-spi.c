/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The CS42L43 SPI master of the Intel ACE audio driver.
 */

#include <stddef.h>

#include <uapi/errno.h>

#include "cs42l43-spi.h"

/*
 * Sets up the SPI master.
 *
 * The function has no implementation yet and does nothing.
 */
int
cs42l43_spi_init(
	struct cs42l43 *codec)
{
	(void)codec;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Takes the SPI bus.
 *
 * The function has no implementation yet and does nothing.
 */
void
cs42l43_spi_lock(
	struct cs42l43 *codec)
{
	(void)codec;
}

/*
 * Releases the SPI bus.
 *
 * The function has no implementation yet and does nothing.
 */
void
cs42l43_spi_unlock(
	struct cs42l43 *codec)
{
	(void)codec;
}

/*
 * Tries to take the SPI bus without waiting.
 *
 * The function has no implementation yet and does nothing.
 */
int
cs42l43_spi_trylock(
	struct cs42l43 *codec)
{
	(void)codec;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Performs one half-duplex SPI transfer: it sends tx, then receives rx.
 *
 * The function has no implementation yet and does nothing.
 */
int
cs42l43_spi_transfer(
	struct cs42l43 *codec,
	unsigned cs,
	const uint8_t *tx,
	size_t tx_len,
	uint8_t *rx,
	size_t rx_len)
{
	(void)codec;
	(void)cs;
	(void)tx;
	(void)tx_len;
	(void)rx;
	(void)rx_len;

	/* Reports that the operation is not available. */
	return ENOSYS;
}
