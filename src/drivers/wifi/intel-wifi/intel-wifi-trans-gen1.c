/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi first-generation PCIe transport: power and stop.
 *
 * Values referenced: Linux v6.17 drivers/net/wireless/intel/iwlwifi/pcie/
 * trans.c (iwl_trans_pcie_start_hw, the persistence check of
 * iwl_pcie_gen1_2_prepare_card_hw and iwl_trans_pcie_stop_device),
 * pcie/tx.c (iwl_pcie_tx_stop_fh) and pcie/rx.c (iwl_pcie_rx_stop): the
 * order of the steps and the waits (5 ms for the transmit channels, 1 ms for
 * the receive DMA).
 */

#include "intel-wifi-trans-gen1.h"
#include <kern/kcrt.h>

#include <stddef.h>
#include <stdint.h>

/* The waits of the stop, and their poll interval. */
#define IWIFI_GEN1_TX_IDLE_TIMEOUT_US	5000U
#define IWIFI_GEN1_RX_IDLE_TIMEOUT_US	1000U
#define IWIFI_GEN1_POLL_US		10U

/* The transmit channels the stop turns off. */
#define IWIFI_GEN1_TX_CHANNELS		8U

static int iwifi_gen1_poll(struct intel_wifi_trans_gen1 *gen1, int prph, uint32_t address, uint32_t mask, uint32_t timeout_us, uint32_t wait);
static int iwifi_gen1_clear_persistence(struct intel_wifi_trans_gen1 *gen1);
static int iwifi_gen1_enable_msi(struct intel_wifi_trans_gen1 *gen1);
static int iwifi_gen1_stop_tx(struct intel_wifi_trans_gen1 *gen1);
static int iwifi_gen1_stop_rx(struct intel_wifi_trans_gen1 *gen1);
static void iwifi_gen1_remember(int *first, int result);

/*
 * Prepares the transport of a device on its MMIO layer.
 */
int
drv_intel_wifi_trans_gen1_init(
	struct intel_wifi_trans_gen1 *gen1,
	struct intel_wifi_mmio *mmio,
	const struct intel_wifi_device *device)
{
	/* Refuses missing objects and a device of another transport. */
	if (gen1 == NULL ||
	    mmio == NULL ||
	    device == NULL ||
	    device->transport != INTEL_WIFI_TRANS_GEN1) {
		return INTEL_WIFI_TRANS_INVALID;
	}

	/* Succeeded: a stopped transport. */
	kern_memset(gen1, 0, sizeof(*gen1));
	gen1->mmio = mmio;
	gen1->device = device;
	return INTEL_WIFI_TRANS_OK;
}

/*
 * Powers the device up.
 */
int
drv_intel_wifi_trans_gen1_start_hw(
	struct intel_wifi_trans_gen1 *gen1)
{
	uint32_t control;
	int result;

	/* Refuses an unprepared transport. */
	if (gen1 == NULL || gen1->mmio == NULL || gen1->device == NULL)
		return INTEL_WIFI_TRANS_INVALID;
	gen1->hardware_started = 0U;
	gen1->rf_disabled = 0U;

	/* Takes ownership of the device. */
	result = drv_intel_wifi_mmio_take_ownership(gen1->mmio);
	if (result != INTEL_WIFI_MMIO_OK)
		return drv_intel_wifi_trans_gen1_from_mmio(result);

	/* The 9000 family: a persistence bit left set would survive the reset. */
	if (gen1->device->clear_persistence) {
		result = iwifi_gen1_clear_persistence(gen1);
		if (result != INTEL_WIFI_TRANS_OK)
			return result;
	}

	/* Resets the device and takes ownership again. */
	result = drv_intel_wifi_mmio_sw_reset(gen1->mmio);
	if (result == INTEL_WIFI_MMIO_OK)
		result = drv_intel_wifi_mmio_retake_ownership(gen1->mmio);
	if (result != INTEL_WIFI_MMIO_OK)
		return drv_intel_wifi_trans_gen1_from_mmio(result);

	/* Powers the MAC up. */
	result = drv_intel_wifi_mmio_apm_init(gen1->mmio);
	if (result != INTEL_WIFI_MMIO_OK)
		return drv_intel_wifi_trans_gen1_from_mmio(result);

	/* The 9000 family raises MSI, not its MSI-X vectors. */
	if (gen1->device->family == INTEL_WIFI_FAMILY_9000) {
		result = iwifi_gen1_enable_msi(gen1);
		if (result != INTEL_WIFI_TRANS_OK)
			return result;
	}

	/* No interrupt until the transport enables one; nothing left pending. */
	result = drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_INT_MASK, 0U);
	if (result == INTEL_WIFI_TRANS_OK)
		result = drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_INT, 0xffffffffU);
	if (result == INTEL_WIFI_TRANS_OK)
		result = drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_FH_INT, 0xffffffffU);
	if (result != INTEL_WIFI_TRANS_OK)
		return result;

	/* The radio switch: the firmware does not run with the radio off. */
	result = drv_intel_wifi_trans_gen1_csr_read(gen1, INTEL_WIFI_GEN1_GP_CONTROL, &control);
	if (result != INTEL_WIFI_TRANS_OK)
		return result;
	if ((control & INTEL_WIFI_GEN1_GP_CONTROL_RF_ENABLED) == 0U) {
		gen1->rf_disabled = 1U;
		return INTEL_WIFI_TRANS_FAILED;
	}

	/* Succeeded: the device is powered and quiet. */
	gen1->hardware_started = 1U;
	return INTEL_WIFI_TRANS_OK;
}

/*
 * Stops the device.
 */
int
drv_intel_wifi_trans_gen1_stop_device(
	struct intel_wifi_trans_gen1 *gen1)
{
	int first;
	int result;

	/* Refuses an unprepared transport. */
	if (gen1 == NULL || gen1->mmio == NULL || gen1->device == NULL)
		return INTEL_WIFI_TRANS_INVALID;
	first = INTEL_WIFI_TRANS_OK;
	gen1->last_wait = INTEL_WIFI_GEN1_WAIT_NONE;

	/* The transmit side, then the receive side, with the device awake. */
	result = drv_intel_wifi_mmio_wake_hold(gen1->mmio);
	if (result == INTEL_WIFI_MMIO_OK) {
		iwifi_gen1_remember(&first, iwifi_gen1_stop_tx(gen1));
		iwifi_gen1_remember(&first, iwifi_gen1_stop_rx(gen1));
		result = drv_intel_wifi_mmio_wake_release(gen1->mmio);
	}
	iwifi_gen1_remember(&first, drv_intel_wifi_trans_gen1_from_mmio(result));

	/* Interrupts off and acknowledged. */
	iwifi_gen1_remember(&first,
			    drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_INT_MASK, 0U));
	iwifi_gen1_remember(&first,
			    drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_INT, 0xffffffffU));
	iwifi_gen1_remember(&first,
			    drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_FH_INT, 0xffffffffU));

	/* The shared stop: bus master off, power down, reset. */
	result = drv_intel_wifi_mmio_stop(gen1->mmio);
	iwifi_gen1_remember(&first, drv_intel_wifi_trans_gen1_from_mmio(result));

	/* Reports the first failure; the receive side starts again with the device. */
	gen1->hardware_started = 0U;
	gen1->rx_started = 0U;
	return first;
}

/*
 * Reads one CSR through the MMIO layer's backend.
 */
int
drv_intel_wifi_trans_gen1_csr_read(
	struct intel_wifi_trans_gen1 *gen1,
	uint32_t offset,
	uint32_t *value)
{
	int error;

	/* Reads the register. */
	error = gen1->mmio->ops->csr_read32(gen1->mmio->argument, offset, value);
	if (error != 0)
		return INTEL_WIFI_TRANS_IO;
	return INTEL_WIFI_TRANS_OK;
}

/*
 * Writes one CSR through the MMIO layer's backend.
 */
int
drv_intel_wifi_trans_gen1_csr_write(
	struct intel_wifi_trans_gen1 *gen1,
	uint32_t offset,
	uint32_t value)
{
	int error;

	/* Writes the register. */
	error = gen1->mmio->ops->csr_write32(gen1->mmio->argument, offset, value);
	if (error != 0)
		return INTEL_WIFI_TRANS_IO;
	return INTEL_WIFI_TRANS_OK;
}

/*
 * Maps a result of the MMIO layer to the transport's.
 */
int
drv_intel_wifi_trans_gen1_from_mmio(
	int result)
{
	/* The MMIO layer's results, one by one. */
	switch (result) {
	case INTEL_WIFI_MMIO_OK:
		return INTEL_WIFI_TRANS_OK;
	case INTEL_WIFI_MMIO_INVALID:
		return INTEL_WIFI_TRANS_INVALID;
	case INTEL_WIFI_MMIO_TIMEOUT:
		return INTEL_WIFI_TRANS_TIMEOUT;
	case INTEL_WIFI_MMIO_CLOCK:
		return INTEL_WIFI_TRANS_CLOCK;
	case INTEL_WIFI_MMIO_ORDER:
	case INTEL_WIFI_MMIO_NOT_OWNER:
		return INTEL_WIFI_TRANS_ORDER;
	default:
		return INTEL_WIFI_TRANS_IO;
	}
}

/* Clears the 9000 family's persistence bit unless it is write-protected. */
static int
iwifi_gen1_clear_persistence(
	struct intel_wifi_trans_gen1 *gen1)
{
	uint32_t debug;
	uint32_t protect;
	int result;

	/* Nothing to do when the bit is clear. */
	result = drv_intel_wifi_mmio_prph_read32_unheld(
		gen1->mmio, INTEL_WIFI_GEN1_PRPH_HPM_DEBUG, &debug);
	if (result != INTEL_WIFI_MMIO_OK)
		return drv_intel_wifi_trans_gen1_from_mmio(result);
	if ((debug & INTEL_WIFI_GEN1_PRPH_PERSISTENCE) == 0U)
		return INTEL_WIFI_TRANS_OK;

	/* A write-protected bit cannot be cleared: the device is refused. */
	result = drv_intel_wifi_mmio_prph_read32_unheld(
		gen1->mmio, INTEL_WIFI_GEN1_PRPH_WRITE_PROTECT, &protect);
	if (result != INTEL_WIFI_MMIO_OK)
		return drv_intel_wifi_trans_gen1_from_mmio(result);
	if ((protect & INTEL_WIFI_GEN1_PRPH_PERSISTENCE) != 0U)
		return INTEL_WIFI_TRANS_FAILED;

	/* Clears it. */
	result = drv_intel_wifi_mmio_prph_write32_unheld(
		gen1->mmio, INTEL_WIFI_GEN1_PRPH_HPM_DEBUG,
		debug & ~INTEL_WIFI_GEN1_PRPH_PERSISTENCE);
	return drv_intel_wifi_trans_gen1_from_mmio(result);
}

/* Makes the 9000 family raise MSI. */
static int
iwifi_gen1_enable_msi(
	struct intel_wifi_trans_gen1 *gen1)
{
	int write_result;
	int result;

	/* Writes the MSI enable with the device awake. */
	result = drv_intel_wifi_mmio_wake_hold(gen1->mmio);
	if (result != INTEL_WIFI_MMIO_OK)
		return drv_intel_wifi_trans_gen1_from_mmio(result);
	write_result = drv_intel_wifi_mmio_prph_write32(
		gen1->mmio, INTEL_WIFI_GEN1_PRPH_UREG_CHICK,
		INTEL_WIFI_GEN1_PRPH_UREG_CHICK_MSI);
	result = drv_intel_wifi_mmio_wake_release(gen1->mmio);

	/* Reports the first failure. */
	if (write_result != INTEL_WIFI_MMIO_OK)
		return drv_intel_wifi_trans_gen1_from_mmio(write_result);
	return drv_intel_wifi_trans_gen1_from_mmio(result);
}

/* Turns the transmit FIFOs and channels off and waits for them to idle. */
static int
iwifi_gen1_stop_tx(
	struct intel_wifi_trans_gen1 *gen1)
{
	unsigned channel;
	int first;
	int result;

	/* No FIFO feeds a channel any more. */
	first = INTEL_WIFI_TRANS_OK;
	result = drv_intel_wifi_mmio_prph_write32(
		gen1->mmio, INTEL_WIFI_GEN1_PRPH_SCD_TX_FIFOS, 0U);
	iwifi_gen1_remember(&first, drv_intel_wifi_trans_gen1_from_mmio(result));

	/* Every channel off. */
	for (channel = 0U; channel < IWIFI_GEN1_TX_CHANNELS; channel++) {
		result = drv_intel_wifi_trans_gen1_csr_write(gen1,
					      INTEL_WIFI_GEN1_TX_CONFIG(channel), 0U);
		iwifi_gen1_remember(&first, result);
	}

	/* Waits for all eight to idle. */
	result = iwifi_gen1_poll(gen1, 0, INTEL_WIFI_GEN1_TX_STATUS,
				 INTEL_WIFI_GEN1_TX_CHANNELS_IDLE,
				 IWIFI_GEN1_TX_IDLE_TIMEOUT_US,
				 INTEL_WIFI_GEN1_WAIT_TX_IDLE);
	iwifi_gen1_remember(&first, result);
	return first;
}

/* Turns the receive DMA off and waits for it to idle. */
static int
iwifi_gen1_stop_rx(
	struct intel_wifi_trans_gen1 *gen1)
{
	int result;

	/* The 9000 family's receive FIFO. */
	if (gen1->device->rx_format == INTEL_WIFI_RX_MULTI_QUEUE) {
		result = drv_intel_wifi_mmio_prph_write32(
			gen1->mmio, INTEL_WIFI_GEN1_PRPH_RX_DMA, 0U);
		if (result != INTEL_WIFI_MMIO_OK)
			return drv_intel_wifi_trans_gen1_from_mmio(result);
		return iwifi_gen1_poll(gen1, 1, INTEL_WIFI_GEN1_PRPH_RX_GENERAL_STATUS,
				       INTEL_WIFI_GEN1_PRPH_RX_GENERAL_IDLE,
				       IWIFI_GEN1_RX_IDLE_TIMEOUT_US,
				       INTEL_WIFI_GEN1_WAIT_RX_IDLE);
	}

	/* The 8000 family's single receive channel. */
	result = drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_RX_CONFIG, 0U);
	if (result != INTEL_WIFI_TRANS_OK)
		return result;
	return iwifi_gen1_poll(gen1, 0, INTEL_WIFI_GEN1_RX_IDLE_STATUS,
			       INTEL_WIFI_GEN1_RX_IDLE,
			       IWIFI_GEN1_RX_IDLE_TIMEOUT_US,
			       INTEL_WIFI_GEN1_WAIT_RX_IDLE);
}

/*
 * Polls a CSR (prph 0) or a periphery register (prph 1, the device held
 * awake) until every bit of mask is set, or the time runs out.
 */
static int
iwifi_gen1_poll(
	struct intel_wifi_trans_gen1 *gen1,
	int prph,
	uint32_t address,
	uint32_t mask,
	uint32_t timeout_us,
	uint32_t wait)
{
	uint32_t value;
	uint32_t waited;
	int result;

	/* Reads until the bits are set or the time is spent. */
	waited = 0U;
	for (;;) {
		/* Reads the register. */
		if (prph) {
			result = drv_intel_wifi_mmio_prph_read32(gen1->mmio,
								 address, &value);
			result = drv_intel_wifi_trans_gen1_from_mmio(result);
		} else {
			result = drv_intel_wifi_trans_gen1_csr_read(gen1, address, &value);
		}
		if (result != INTEL_WIFI_TRANS_OK)
			return result;
		gen1->last_register = value;

		/* The bits are set. */
		if ((value & mask) == mask)
			return INTEL_WIFI_TRANS_OK;

		/* The time ran out. */
		if (waited >= timeout_us) {
			gen1->last_wait = wait;
			return INTEL_WIFI_TRANS_TIMEOUT;
		}

		/* Waits one interval. */
		result = gen1->mmio->ops->delay_us(gen1->mmio->argument,
						   IWIFI_GEN1_POLL_US);
		if (result != 0)
			return INTEL_WIFI_TRANS_IO;
		waited += IWIFI_GEN1_POLL_US;
	}
}

/* Keeps the first failure of a sequence. */
static void
iwifi_gen1_remember(
	int *first,
	int result)
{
	if (*first == INTEL_WIFI_TRANS_OK && result != INTEL_WIFI_TRANS_OK)
		*first = result;
}
