/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The SPI master inside the CS42L43 codec, through which the two speaker
 * amplifiers are reached.
 *
 * The master has one bus: spi_mutex serialises each transfer, and a caller
 * may hold it across several transfers where no other transfer may intervene.
 * The module does not take the codec lock.
 */

#ifndef CS42L43_SPI_H
#define CS42L43_SPI_H

#include <stddef.h>
#include <stdint.h>

#include "cs42l43.h"

/*
 * Sets up the SPI master.
 *
 * Input: codec is bound and READY.
 * Output: on success the master's block is enabled, its clock divider, FIFO
 * level and the first chip select are set up.  It may be called again after
 * the codec chip was reset.
 * Precondition: the caller holds neither codec_mutex nor sdw_mutex.
 * Errors: the errors of a bus access.
 * Spec: none; the registers are the vendor's.
 * Untrusted input: not applicable.
 * Locks: takes spi_mutex then sdw_mutex; the caller may hold ctl_mutex and
 * amp_mutex but not codec_mutex.
 */
int
cs42l43_spi_init(
	struct cs42l43 *codec);

/*
 * Takes the SPI bus.
 *
 * Input: codec is bound.
 * Output: the caller holds spi_mutex.
 * Precondition: the caller holds no lock that comes after spi_mutex.
 * Errors: none.
 * Spec: none.
 * Untrusted input: not applicable.
 * Locks: takes spi_mutex; the caller may hold ctl_mutex and amp_mutex.
 */
void
cs42l43_spi_lock(
	struct cs42l43 *codec);

/*
 * Releases the SPI bus.
 *
 * Input: codec is bound.
 * Output: the caller no longer holds spi_mutex.
 * Precondition: the caller holds spi_mutex.
 * Errors: none.
 * Spec: none.
 * Untrusted input: not applicable.
 * Locks: releases spi_mutex.
 */
void
cs42l43_spi_unlock(
	struct cs42l43 *codec);

/*
 * Tries to take the SPI bus without waiting.
 *
 * Input: codec is bound.
 * Output: on success the caller holds spi_mutex.
 * Precondition: none.
 * Errors: EBUSY when another thread holds spi_mutex.
 * Spec: none.
 * Untrusted input: not applicable.
 * Locks: takes spi_mutex without sleeping; callable from a shutdown path.
 */
int
cs42l43_spi_trylock(
	struct cs42l43 *codec);

/*
 * Performs one half-duplex SPI transfer: it sends tx, then receives rx.
 *
 * Input: codec is bound; cs is 0 or 1; tx is tx_len bytes, which may be 0 for
 * a receive-only transfer; rx is rx_len bytes, which may be 0 for a
 * send-only transfer; tx_len plus rx_len is 1 to 65532.
 * Output: on success the chip select was raised for the whole transfer and
 * rx holds the received bytes.
 * Precondition: the caller holds spi_mutex.
 * Errors: EINVAL for a bad chip select or length, ETIMEDOUT when the master
 * does not finish a FIFO fill within 5 ms, and the errors of a bus access.
 * Spec: none; the registers are the vendor's.
 * Untrusted input: lengths are range checked before any register is written.
 * Locks: spi_mutex held by the caller; takes sdw_mutex.
 */
int
cs42l43_spi_transfer(
	struct cs42l43 *codec,
	unsigned cs,
	const uint8_t *tx,
	size_t tx_len,
	uint8_t *rx,
	size_t rx_len);

#endif
