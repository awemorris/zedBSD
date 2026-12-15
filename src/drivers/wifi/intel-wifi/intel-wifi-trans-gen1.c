/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi first-generation PCIe transport: power, stop, firmware load
 * and interrupts.
 *
 * The firmware load starts the NIC as the running firmware expects it (the
 * NIC configuration from the image's PHY SKU, the receive queue, the TFD ring
 * bases and the shadow registers), then copies each section, chunk by chunk,
 * through the bounce buffer and the service DMA channel, telling the firmware
 * in the load status register which sections of each CPU arrived.  Once the
 * firmware reports ALIVE, the scheduler gets its memory and the command queue
 * starts.  The interrupt causes are read from the cause register directly (no
 * interrupt cause table).
 */

#include "intel-wifi-trans-gen1.h"
#include <drivers/kapi/kcrt.h>

#include <stddef.h>
#include <stdint.h>

/*
 * The waits of the stop, and their poll interval.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/tx.c
 * (iwl_pcie_tx_stop_fh: 5 ms) and pcie/gen1_2/rx.c (iwl_pcie_rx_stop:
 * 1 ms).
 */
#define IWIFI_GEN1_TX_IDLE_TIMEOUT_US	5000U
#define IWIFI_GEN1_RX_IDLE_TIMEOUT_US	1000U
#define IWIFI_GEN1_POLL_US		10U

/*
 * The transmit channels the stop turns off.
 *
 * Value referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-fh.h
 * (FH_TCSR_CHNL_NUM).
 */
#define IWIFI_GEN1_TX_CHANNELS		8U

/*
 * The wait of one firmware chunk, and its poll interval.
 *
 * Value referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/trans.c
 * (iwl_pcie_load_section: the 5 s wait of a chunk).
 */
#define IWIFI_GEN1_CHUNK_TIMEOUT_US	5000000U
#define IWIFI_GEN1_CHUNK_POLL_US	50U

/*
 * The queues whose TFD ring base the scheduler may read.
 *
 * Value referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/cfg/8000.c and
 * cfg/9000.c (num_of_queues).
 */
#define IWIFI_GEN1_SCHEDULER_QUEUES	31U

/*
 * The service channel's buffer status: one TFD, index 1, buffer valid.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-fh.h
 * (FH_TCSR_CHNL_TX_BUF_STS_REG_POS_TB_NUM, _POS_TB_IDX and
 * FH_TCSR_CHNL_TX_BUF_STS_REG_VAL_TFDB_VALID).
 */
#define IWIFI_GEN1_SERVICE_BUFFER_STATUS	0x00101003U

/*
 * The load status of each CPU's sections, and the value that ends them.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/trans.c
 * (iwl_pcie_load_cpu_sections_8000: the CPU2 shift and the end values).
 */
#define IWIFI_GEN1_LOAD_STATUS_CPU2_SHIFT	16U
#define IWIFI_GEN1_LOAD_STATUS_CPU1_DONE	0x0000ffffU
#define IWIFI_GEN1_LOAD_STATUS_CPU2_DONE	0xffffffffU

/*
 * The radio fields of PHY SKU: type bits 1:0, step 3:2, dash 5:4.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/file.h
 * (FW_PHY_CFG_RADIO_TYPE, FW_PHY_CFG_RADIO_STEP and FW_PHY_CFG_RADIO_DASH).
 */
#define IWIFI_GEN1_PHY_FIELD_MASK	0x3U
#define IWIFI_GEN1_PHY_STEP_SHIFT	2U
#define IWIFI_GEN1_PHY_DASH_SHIFT	4U

/* The interrupt causes the claim sorts the others into. */
#define IWIFI_GEN1_CAUSES_RX							\
	(INTEL_WIFI_GEN1_INT_FH_RX | INTEL_WIFI_GEN1_INT_SW_RX |		\
	 INTEL_WIFI_GEN1_INT_RX_PERIODIC)
#define IWIFI_GEN1_CAUSES_FATAL							\
	(INTEL_WIFI_GEN1_INT_HW_ERR | INTEL_WIFI_GEN1_INT_SW_ERR)

/*
 * The periodic receive interrupt byte within its dword.
 *
 * Value referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-csr.h
 * (CSR_INT_PERIODIC_REG, one byte above CSR_INT_COALESCING).
 */
#define IWIFI_GEN1_PERIODIC_SHIFT	8U
#define IWIFI_GEN1_PERIODIC_BYTE	0x0000ff00U

static int iwifi_gen1_poll(struct intel_wifi_trans_gen1 *gen1, int prph, uint32_t address, uint32_t mask, uint32_t timeout_us, uint32_t wait);
static int iwifi_gen1_clear_persistence(struct intel_wifi_trans_gen1 *gen1);
static int iwifi_gen1_enable_msi(struct intel_wifi_trans_gen1 *gen1);
static int iwifi_gen1_stop_tx(struct intel_wifi_trans_gen1 *gen1);
static int iwifi_gen1_stop_rx(struct intel_wifi_trans_gen1 *gen1);
static void iwifi_gen1_stop_dma(struct intel_wifi_trans_gen1 *gen1, int *first, int *idle_first);
static void iwifi_gen1_remember(int *first, int result);
static int iwifi_gen1_nic_config(struct intel_wifi_trans_gen1 *gen1, uint32_t phy_config);
static int iwifi_gen1_tx_registers(struct intel_wifi_trans_gen1 *gen1);
static uint32_t iwifi_gen1_cbbc(unsigned queue);
static int iwifi_gen1_prph_write_held(struct intel_wifi_trans_gen1 *gen1, uint32_t address, uint32_t value);
static int iwifi_gen1_prph_update_held(struct intel_wifi_trans_gen1 *gen1, uint32_t address, uint32_t set, uint32_t clear);
static int iwifi_gen1_csr_update_held(struct intel_wifi_trans_gen1 *gen1, uint32_t offset, uint32_t set, uint32_t clear);
static int iwifi_gen1_load_cpu(struct intel_wifi_trans_gen1 *gen1, const struct intel_wifi_gen1_image *image, size_t *next, unsigned shift);
static int iwifi_gen1_load_section(struct intel_wifi_trans_gen1 *gen1, const struct intel_wifi_gen1_image *image, const struct intel_wifi_section *section);
static int iwifi_gen1_load_chunk(struct intel_wifi_trans_gen1 *gen1, uint32_t destination, size_t length);
static int iwifi_gen1_image_valid(const struct intel_wifi_gen1_image *image);
static int iwifi_gen1_section_is_mark(const struct intel_wifi_section *section);
static void iwifi_gen1_trace_end(struct intel_wifi_trans_gen1 *gen1, int result);
static void iwifi_gen1_trace_registers(struct intel_wifi_trans_gen1 *gen1);
static int iwifi_gen1_periodic(struct intel_wifi_trans_gen1 *gen1, uint32_t value);
static int iwifi_gen1_scheduler_start(struct intel_wifi_trans_gen1 *gen1);
static int iwifi_gen1_command_queue_start(struct intel_wifi_trans_gen1 *gen1);
static int iwifi_gen1_tx_channels_start(struct intel_wifi_trans_gen1 *gen1);
static int iwifi_gen1_sram_write(struct intel_wifi_trans_gen1 *gen1, uint32_t address, uint32_t value);
static struct intel_wifi_trans_gen1 *iwifi_gen1_impl(struct intel_wifi_trans *trans);
static const struct intel_wifi_trans_gen1 *iwifi_gen1_const_impl(const struct intel_wifi_trans *trans);
static int iwifi_gen1_op_enable_interrupts(struct intel_wifi_trans *trans, int runtime);
static int iwifi_gen1_op_disable_interrupts(struct intel_wifi_trans *trans);
static int iwifi_gen1_op_interrupt_claim(struct intel_wifi_trans *trans, struct intel_wifi_trans_causes *causes);
static int iwifi_gen1_op_interrupt_rearm(struct intel_wifi_trans *trans);
static int iwifi_gen1_op_rx_next_packet(struct intel_wifi_trans *trans, uint8_t *bytes, size_t capacity, size_t *length);
static int iwifi_gen1_op_command_ring_ready(const struct intel_wifi_trans *trans);
static int iwifi_gen1_op_command_prepare(struct intel_wifi_trans *trans, const struct intel_wifi_command_id *command, const void *payload, size_t payload_length, struct intel_wifi_ring_token *token);
static int iwifi_gen1_op_command_publish(struct intel_wifi_trans *trans, const struct intel_wifi_ring_token *token);
static int iwifi_gen1_op_command_abort_prepared(struct intel_wifi_trans *trans, const struct intel_wifi_ring_token *token);
static int iwifi_gen1_op_command_complete(struct intel_wifi_trans *trans, const struct intel_wifi_ring_token *token);
static size_t iwifi_gen1_op_command_pending_count(const struct intel_wifi_trans *trans);
static int iwifi_gen1_op_command_oldest(const struct intel_wifi_trans *trans, struct intel_wifi_ring_token *token);
static int iwifi_gen1_op_command_after_device_reset(struct intel_wifi_trans *trans);
static int iwifi_gen1_op_command_reset_take(struct intel_wifi_trans *trans);
static int iwifi_gen1_op_quiesce(struct intel_wifi_trans *trans);

/*
 * The generation-independent operations of this transport.
 *
 * Each operation finds the first-generation transport behind its trans and
 * runs the function of the same name; the results already use the shared
 * numbers.  The table lives as long as the kernel and is never modified, so
 * a trans bound to it is recognized by its address.
 */
static const struct intel_wifi_trans_ops iwifi_gen1_trans_ops = {
	iwifi_gen1_op_enable_interrupts,
	iwifi_gen1_op_disable_interrupts,
	iwifi_gen1_op_interrupt_claim,
	iwifi_gen1_op_interrupt_rearm,
	iwifi_gen1_op_rx_next_packet,
	iwifi_gen1_op_command_ring_ready,
	iwifi_gen1_op_command_prepare,
	iwifi_gen1_op_command_publish,
	iwifi_gen1_op_command_abort_prepared,
	iwifi_gen1_op_command_complete,
	iwifi_gen1_op_command_pending_count,
	iwifi_gen1_op_command_oldest,
	iwifi_gen1_op_command_after_device_reset,
	iwifi_gen1_op_command_reset_take,
	iwifi_gen1_op_quiesce
};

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
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/trans.c
 * (_iwl_trans_pcie_start_hw, iwl_pcie_prepare_card_hw and
 * iwl_trans_pcie_clear_persistence_bit).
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
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/trans.c
 * (_iwl_trans_pcie_stop_device: the transmit and receive stops report
 * nothing to it, and the reset follows them), pcie/gen1_2/tx.c
 * (iwl_pcie_tx_stop_fh: a channel that does not idle is logged only, and a
 * device that cannot be held awake has its channels left to the reset) and
 * pcie/gen1_2/rx.c (iwl_pcie_rx_stop).
 */
int
drv_intel_wifi_trans_gen1_stop_device(
	struct intel_wifi_trans_gen1 *gen1)
{
	int idle_first;
	int first;
	int result;

	/* Refuses an unprepared transport. */
	if (gen1 == NULL || gen1->mmio == NULL || gen1->device == NULL)
		return INTEL_WIFI_TRANS_INVALID;
	first = INTEL_WIFI_TRANS_OK;
	idle_first = INTEL_WIFI_TRANS_OK;
	gen1->last_wait = INTEL_WIFI_GEN1_WAIT_NONE;
	gen1->stop_idle_timeouts = 0U;
	gen1->stop_idle_register = 0U;
	gen1->stop_dma_skipped = 0U;

	/*
	 * Stops the transmit side, then the receive side, with the device
	 * awake.  A device an earlier stop reset has no clock to hold it awake
	 * by and no DMA running: the stage is skipped, not failed, so that a
	 * stop retried after a failure can still finish.
	 */
	if (!gen1->mmio->apm_ready) {
		gen1->stop_dma_skipped = 1U;
	} else {
		result = drv_intel_wifi_mmio_wake_hold(gen1->mmio);
		if (result == INTEL_WIFI_MMIO_OK) {
			iwifi_gen1_stop_dma(gen1, &first, &idle_first);
			result = drv_intel_wifi_mmio_wake_release(gen1->mmio);
		}
		iwifi_gen1_remember(&first, drv_intel_wifi_trans_gen1_from_mmio(result));
	}

	/* Interrupts off and acknowledged. */
	iwifi_gen1_remember(&first,
			    drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_INT_MASK, 0U));
	iwifi_gen1_remember(&first,
			    drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_INT, 0xffffffffU));
	iwifi_gen1_remember(&first,
			    drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_FH_INT, 0xffffffffU));

	/* The shared stop: bus master off, power down, reset. */
	result = drv_intel_wifi_mmio_stop(gen1->mmio);
	result = drv_intel_wifi_trans_gen1_from_mmio(result);

	/*
	 * A DMA that did not report idle counts as a failure only when the
	 * reset that would have halted it failed too.
	 */
	if (result != INTEL_WIFI_TRANS_OK)
		iwifi_gen1_remember(&first, idle_first);
	iwifi_gen1_remember(&first, result);

	/* Reports the first failure; the receive side starts again with the device. */
	gen1->hardware_started = 0U;
	gen1->rx_started = 0U;
	gen1->alive_done = 0U;
	return first;
}

/*
 * Loads a firmware image on a powered device whose boot memory is prepared.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/trans.c
 * (iwl_trans_pcie_start_fw, iwl_pcie_nic_init and
 * iwl_pcie_load_given_ucode_8000).
 */
int
drv_intel_wifi_trans_gen1_load_firmware(
	struct intel_wifi_trans_gen1 *gen1,
	const struct intel_wifi_gen1_image *image)
{
	size_t next;
	int valid;
	int result;

	/* Refuses missing objects and an image whose sections leave the file. */
	if (gen1 == NULL || gen1->mmio == NULL || gen1->device == NULL || image == NULL)
		return INTEL_WIFI_TRANS_INVALID;
	valid = iwifi_gen1_image_valid(image);
	if (!valid)
		return INTEL_WIFI_TRANS_INVALID;

	/* Requires a powered device and the memory of a boot. */
	if (!gen1->hardware_started || !gen1->mmio->apm_ready ||
	    gen1->dma == NULL || !gen1->dma->prepared) {
		return INTEL_WIFI_TRANS_ORDER;
	}
	gen1->last_wait = INTEL_WIFI_GEN1_WAIT_NONE;
	kern_memset(&gen1->load_trace, 0, sizeof(gen1->load_trace));

	/* Nothing pending; the NIC configuration, receive and transmit sides. */
	gen1->load_trace.step = INTEL_WIFI_GEN1_LOAD_SETUP;
	result = drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_INT, 0xffffffffU);
	if (result == INTEL_WIFI_TRANS_OK && gen1->device->nic_config)
		result = iwifi_gen1_nic_config(gen1, image->phy_config);
	if (result == INTEL_WIFI_TRANS_OK)
		result = drv_intel_wifi_trans_gen1_rx_init(gen1);
	if (result == INTEL_WIFI_TRANS_OK)
		result = iwifi_gen1_tx_registers(gen1);
	if (result == INTEL_WIFI_TRANS_OK)
		result = iwifi_gen1_csr_update_held(gen1, INTEL_WIFI_GEN1_SHADOW_CONTROL,
						    INTEL_WIFI_GEN1_SHADOW_CONTROL_ALL, 0U);
	if (result != INTEL_WIFI_TRANS_OK) {
		iwifi_gen1_trace_end(gen1, result);
		return result;
	}

	/* Clears the radio and command handshakes; only the chunk interrupt. */
	gen1->load_trace.step = INTEL_WIFI_GEN1_LOAD_HANDSHAKE;
	result = drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_DRIVER_FLAGS_CLEAR,
						     INTEL_WIFI_GEN1_DRIVER_FLAG_SW_RF_KILL);
	if (result == INTEL_WIFI_TRANS_OK)
		result = drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_DRIVER_FLAGS_CLEAR,
							     INTEL_WIFI_GEN1_DRIVER_FLAG_CMD_BLOCKED);
	if (result == INTEL_WIFI_TRANS_OK)
		result = drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_INT, 0xffffffffU);
	if (result == INTEL_WIFI_TRANS_OK)
		result = drv_intel_wifi_trans_gen1_enable_interrupts(gen1, 0);
	if (result == INTEL_WIFI_TRANS_OK)
		result = drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_DRIVER_FLAGS_CLEAR,
							     INTEL_WIFI_GEN1_DRIVER_FLAG_SW_RF_KILL);
	if (result == INTEL_WIFI_TRANS_OK)
		result = drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_DRIVER_FLAGS_CLEAR,
							     INTEL_WIFI_GEN1_DRIVER_FLAG_SW_RF_KILL);
	if (result != INTEL_WIFI_TRANS_OK) {
		iwifi_gen1_trace_end(gen1, result);
		return result;
	}

	/* Takes the bounce buffer for the load. */
	gen1->load_trace.step = INTEL_WIFI_GEN1_LOAD_BOUNCE;
	result = drv_intel_wifi_gen1_dma_bounce_allocate(gen1->dma);
	if (result != INTEL_WIFI_TRANS_OK) {
		iwifi_gen1_trace_end(gen1, result);
		return result;
	}
	gen1->load_trace.bounce_address = gen1->dma->bounce.device_address;

	/* Marks the power state for debugging and releases the CPU from reset. */
	gen1->load_trace.step = INTEL_WIFI_GEN1_LOAD_CPU_RESET;
	result = iwifi_gen1_prph_write_held(gen1, INTEL_WIFI_GEN1_PRPH_WFPM_GP2,
					    INTEL_WIFI_GEN1_PRPH_WFPM_GP2_VALUE);
	if (result == INTEL_WIFI_TRANS_OK)
		result = iwifi_gen1_prph_write_held(gen1, INTEL_WIFI_GEN1_PRPH_CPU_RESET,
						    INTEL_WIFI_GEN1_PRPH_CPU_RESET_RELEASE);

	/* The first CPU's sections, then the second CPU's after the mark. */
	next = 0U;
	if (result == INTEL_WIFI_TRANS_OK)
		result = iwifi_gen1_load_cpu(gen1, image, &next, 0U);
	if (result == INTEL_WIFI_TRANS_OK) {
		next++;
		result = iwifi_gen1_load_cpu(gen1, image, &next,
					     IWIFI_GEN1_LOAD_STATUS_CPU2_SHIFT);
	}

	/* Records where the load ended, with the registers of a failure. */
	iwifi_gen1_trace_end(gen1, result);

	/* The bounce buffer goes once the device no longer reads it. */
	if (result == INTEL_WIFI_TRANS_OK || gen1->last_wait != INTEL_WIFI_GEN1_WAIT_FW_CHUNK)
		drv_intel_wifi_gen1_dma_bounce_release(gen1->dma);
	return result;
}

/*
 * Starts the transmit side once the firmware reported ALIVE.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/tx.c
 * (iwl_pcie_tx_start).
 */
int
drv_intel_wifi_trans_gen1_after_alive(
	struct intel_wifi_trans_gen1 *gen1,
	uint32_t scheduler_base)
{
	uint8_t reset_completed;
	int release_result;
	int result;

	/* Refuses an unprepared transport. */
	if (gen1 == NULL || gen1->mmio == NULL || gen1->device == NULL)
		return INTEL_WIFI_TRANS_INVALID;

	/*
	 * Requires a loaded firmware (a powered device whose receive side runs)
	 * and no command an earlier boot left without a device reset.
	 */
	if (!gen1->hardware_started || !gen1->rx_started ||
	    gen1->dma == NULL || !gen1->dma->prepared ||
	    gen1->command.used != 0U || gen1->command_prepared ||
	    gen1->command_reset_required) {
		return INTEL_WIFI_TRANS_ORDER;
	}
	gen1->alive_done = 0U;
	gen1->scheduler_base_alive = scheduler_base;

	/*
	 * Empties the data queues, then the command queue, keeping the note of a
	 * device reset the command layer has not taken yet.
	 */
	reset_completed = gen1->command_reset_completed;
	result = drv_intel_wifi_trans_gen1_tx_init(gen1);
	if (result == INTEL_WIFI_TRANS_OK)
		result = drv_intel_wifi_trans_gen1_command_init(gen1);
	gen1->command_reset_completed = reset_completed;
	if (result != INTEL_WIFI_TRANS_OK) {
		gen1->failed = 1U;
		return result;
	}

	/* The scheduler, the command queue and the channels, the device awake. */
	result = drv_intel_wifi_mmio_wake_hold(gen1->mmio);
	if (result != INTEL_WIFI_MMIO_OK) {
		gen1->failed = 1U;
		return drv_intel_wifi_trans_gen1_from_mmio(result);
	}
	result = iwifi_gen1_scheduler_start(gen1);
	if (result == INTEL_WIFI_TRANS_OK)
		result = iwifi_gen1_command_queue_start(gen1);
	if (result == INTEL_WIFI_TRANS_OK)
		result = iwifi_gen1_tx_channels_start(gen1);
	release_result = drv_intel_wifi_mmio_wake_release(gen1->mmio);
	if (result == INTEL_WIFI_TRANS_OK)
		result = drv_intel_wifi_trans_gen1_from_mmio(release_result);

	/* A failure leaves the transport failed. */
	if (result != INTEL_WIFI_TRANS_OK) {
		gen1->failed = 1U;
		return result;
	}

	/* Succeeded: commands may go out. */
	gen1->failed = 0U;
	gen1->alive_done = 1U;
	return INTEL_WIFI_TRANS_OK;
}

/*
 * Stops taking work before the device is reset.
 */
int
drv_intel_wifi_trans_gen1_quiesce(
	struct intel_wifi_trans_gen1 *gen1)
{
	int commands_outstanding;
	int release_result;
	int result;

	/* Refuses an unprepared transport. */
	if (gen1 == NULL || gen1->mmio == NULL || gen1->device == NULL)
		return INTEL_WIFI_TRANS_INVALID;

	/* Nothing to do once stopped with the receive DMA idle. */
	if (gen1->quiesced && !gen1->rx_started)
		return INTEL_WIFI_TRANS_OK;

	/* No new command or frame from here on. */
	gen1->quiesced = 1U;
	gen1->alive_done = 0U;
	commands_outstanding = gen1->command.used != 0U;

	/* Interrupts masked and acknowledged; a failure fails the transport. */
	result = drv_intel_wifi_trans_gen1_disable_interrupts(gen1);
	if (result != INTEL_WIFI_TRANS_OK) {
		gen1->failed = 1U;
		return result;
	}

	/* A receive side never started has no DMA to stop. */
	if (!gen1->rx_started)
		return INTEL_WIFI_TRANS_OK;

	/* Stops the receive DMA and waits for it to idle, the device awake. */
	result = drv_intel_wifi_mmio_wake_hold(gen1->mmio);
	if (result != INTEL_WIFI_MMIO_OK) {
		gen1->failed = 1U;
		return drv_intel_wifi_trans_gen1_from_mmio(result);
	}
	result = iwifi_gen1_stop_rx(gen1);
	release_result = drv_intel_wifi_mmio_wake_release(gen1->mmio);
	if (result == INTEL_WIFI_TRANS_OK)
		result = drv_intel_wifi_trans_gen1_from_mmio(release_result);
	if (result != INTEL_WIFI_TRANS_OK) {
		gen1->failed = 1U;
		return result;
	}
	gen1->rx_started = 0U;

	/* An outstanding command fails the transport; the reset retires it. */
	if (commands_outstanding) {
		gen1->failed = 1U;
		return INTEL_WIFI_TRANS_FAILED;
	}

	/* Succeeded: the transport is stopped and the receive DMA idle. */
	return INTEL_WIFI_TRANS_OK;
}

/*
 * Enables the interrupts of the firmware load or of the running firmware.
 */
int
drv_intel_wifi_trans_gen1_enable_interrupts(
	struct intel_wifi_trans_gen1 *gen1,
	int runtime)
{
	uint32_t mask;
	int result;

	/* Refuses a missing transport. */
	if (gen1 == NULL || gen1->mmio == NULL)
		return INTEL_WIFI_TRANS_INVALID;

	/* The mask of the phase. */
	mask = INTEL_WIFI_GEN1_INT_MASK_LOAD;
	if (runtime)
		mask = INTEL_WIFI_GEN1_INT_MASK_RUNNING;
	result = drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_INT_MASK, mask);
	if (result != INTEL_WIFI_TRANS_OK)
		return result;

	/* Succeeded: the claim acknowledges against this mask. */
	gen1->interrupt_mask = mask;
	return INTEL_WIFI_TRANS_OK;
}

/*
 * Masks and acknowledges every interrupt cause.
 */
int
drv_intel_wifi_trans_gen1_disable_interrupts(
	struct intel_wifi_trans_gen1 *gen1)
{
	int first;

	/* Refuses a missing transport. */
	if (gen1 == NULL || gen1->mmio == NULL)
		return INTEL_WIFI_TRANS_INVALID;

	/* Every step runs; the first failure is reported. */
	gen1->interrupt_mask = 0U;
	first = drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_INT_MASK, 0U);
	iwifi_gen1_remember(&first,
			    drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_INT, 0xffffffffU));
	iwifi_gen1_remember(&first,
			    drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_FH_INT, 0xffffffffU));
	return first;
}

/*
 * Masks the interrupt, then reads, acknowledges and reports its causes.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/rx.c
 * (iwl_pcie_irq_handler: the mask cleared first, the acknowledgement of
 * the causes and the periodic receive interrupt).
 */
int
drv_intel_wifi_trans_gen1_interrupt_claim(
	struct intel_wifi_trans_gen1 *gen1,
	struct intel_wifi_trans_causes *causes)
{
	uint32_t inta;
	uint32_t fh;
	int result;

	/* Refuses missing arguments. */
	if (gen1 == NULL || gen1->mmio == NULL || causes == NULL)
		return INTEL_WIFI_TRANS_INVALID;
	kern_memset(causes, 0, sizeof(*causes));

	/* No new interrupt from the device until the rearm. */
	result = drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_INT_MASK, 0U);
	if (result != INTEL_WIFI_TRANS_OK)
		return result;

	/* Reads the causes; all ones means the device is gone. */
	result = drv_intel_wifi_trans_gen1_csr_read(gen1, INTEL_WIFI_GEN1_INT, &inta);
	if (result == INTEL_WIFI_TRANS_OK)
		result = drv_intel_wifi_trans_gen1_csr_read(gen1, INTEL_WIFI_GEN1_FH_INT, &fh);
	if (result != INTEL_WIFI_TRANS_OK)
		return result;
	causes->raw[0] = inta;
	causes->raw[1] = fh;
	if (inta == 0xffffffffU)
		return INTEL_WIFI_TRANS_IO;

	/* Acknowledges them, and every cause the mask does not enable. */
	result = drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_INT,
						     inta | ~gen1->interrupt_mask);
	if (result == INTEL_WIFI_TRANS_OK)
		result = drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_FH_INT, fh);
	if (result != INTEL_WIFI_TRANS_OK)
		return result;
	inta &= gen1->interrupt_mask;

	/*
	 * The periodic receive interrupt catches a buffer whose status the device
	 * writes after its interrupt: armed once when the receive side signalled,
	 * disarmed when the periodic one fired alone.
	 */
	if ((inta & IWIFI_GEN1_CAUSES_RX) != 0U) {
		result = iwifi_gen1_periodic(gen1, INTEL_WIFI_GEN1_INT_PERIODIC_DISARM);
		if (result == INTEL_WIFI_TRANS_OK &&
		    (inta & (INTEL_WIFI_GEN1_INT_FH_RX | INTEL_WIFI_GEN1_INT_SW_RX)) != 0U) {
			result = iwifi_gen1_periodic(gen1, INTEL_WIFI_GEN1_INT_PERIODIC_ARM);
		}
		if (result != INTEL_WIFI_TRANS_OK)
			return result;
	}

	/* Succeeded: the causes, sorted. */
	causes->rx = inta & IWIFI_GEN1_CAUSES_RX;
	causes->alive = inta & INTEL_WIFI_GEN1_INT_ALIVE;
	causes->fatal = inta & IWIFI_GEN1_CAUSES_FATAL;
	causes->event = inta & ~(IWIFI_GEN1_CAUSES_RX | IWIFI_GEN1_CAUSES_FATAL |
				 INTEL_WIFI_GEN1_INT_ALIVE);
	return INTEL_WIFI_TRANS_OK;
}

/*
 * Restores the enabled interrupt mask after a claim.
 */
int
drv_intel_wifi_trans_gen1_interrupt_rearm(
	struct intel_wifi_trans_gen1 *gen1)
{
	/* Refuses a missing transport. */
	if (gen1 == NULL || gen1->mmio == NULL)
		return INTEL_WIFI_TRANS_INVALID;

	/* A cause still pending raises a new interrupt now. */
	return drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_INT_MASK,
						   gen1->interrupt_mask);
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


/*
 * Makes trans the generation-independent face of a first-generation
 * transport.
 *
 * gen1 must outlive trans; a missing object leaves trans as it was.
 */
void
drv_intel_wifi_trans_gen1_bind(
	struct intel_wifi_trans *trans,
	struct intel_wifi_trans_gen1 *gen1,
	const struct intel_wifi_device *device)
{
	/* Refuses missing objects. */
	if (trans == NULL || gen1 == NULL)
		return;

	/* Points at this generation's table and transport. */
	kern_memset(trans, 0, sizeof(*trans));
	trans->ops = &iwifi_gen1_trans_ops;
	trans->impl = gen1;
	trans->device = device;
}

/*
 * Finds the first-generation transport behind trans, NULL for another
 * generation.
 */
struct intel_wifi_trans_gen1 *
drv_intel_wifi_trans_gen1_of(
	struct intel_wifi_trans *trans)
{
	/* Only a transport bound to this generation's table. */
	if (trans == NULL || trans->ops != &iwifi_gen1_trans_ops)
		return NULL;
	return trans->impl;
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

/*
 * Makes the 9000 family raise MSI.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/trans.c
 * (iwl_pcie_conf_msix_hw: the MSI fallback of a device without MSI-X).
 */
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

/*
 * Turns the transmit FIFOs and channels off and waits for them to idle.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/tx.c
 * (iwl_pcie_tx_stop_fh).
 */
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

/*
 * Turns the receive DMA off and waits for it to idle.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/rx.c
 * (iwl_pcie_rx_stop).
 */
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
 * Stops the transmit and the receive DMA of a device held awake.  A wait for
 * idle that runs out goes to idle_first and is recorded in
 * stop_idle_timeouts; any other failure goes to first.
 */
static void
iwifi_gen1_stop_dma(
	struct intel_wifi_trans_gen1 *gen1,
	int *first,
	int *idle_first)
{
	int result;

	/* Stops the transmit channels; a channel still busy is noted. */
	result = iwifi_gen1_stop_tx(gen1);
	if (result == INTEL_WIFI_TRANS_TIMEOUT) {
		gen1->stop_idle_timeouts |= INTEL_WIFI_GEN1_STOP_IDLE_TX;
		gen1->stop_idle_register = gen1->last_register;
		iwifi_gen1_remember(idle_first, result);
	} else {
		iwifi_gen1_remember(first, result);
	}

	/* Stops the receive DMA; a DMA still busy is noted. */
	result = iwifi_gen1_stop_rx(gen1);
	if (result == INTEL_WIFI_TRANS_TIMEOUT) {
		/* The transmit side's register is kept when both ran out. */
		if (gen1->stop_idle_timeouts == 0U)
			gen1->stop_idle_register = gen1->last_register;
		gen1->stop_idle_timeouts |= INTEL_WIFI_GEN1_STOP_IDLE_RX;
		iwifi_gen1_remember(idle_first, result);
	} else {
		iwifi_gen1_remember(first, result);
	}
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

/*
 * Writes the NIC configuration: the MAC step of the revision register and the
 * radio type, step and dash of the image's PHY SKU.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/ops.c
 * (iwl_mvm_nic_config) and pcie/gen1_2/trans.c (iwl_trans_pcie_alloc: the
 * 8000 family's step moved to bits 3:2).
 */
static int
iwifi_gen1_nic_config(
	struct intel_wifi_trans_gen1 *gen1,
	uint32_t phy_config)
{
	uint32_t revision;
	uint32_t value;
	uint32_t bits;
	int result;

	/*
	 * The 8000 family moved the revision step into bits 1:0 and has no dash;
	 * the register wants it in the old place, bits 3:2.
	 */
	result = drv_intel_wifi_trans_gen1_csr_read(gen1, INTEL_WIFI_GEN1_HW_REVISION, &revision);
	if (result != INTEL_WIFI_TRANS_OK)
		return result;
	bits = (revision & IWIFI_GEN1_PHY_FIELD_MASK) << IWIFI_GEN1_PHY_STEP_SHIFT;

	/* The radio fields of the image. */
	bits |= (phy_config & IWIFI_GEN1_PHY_FIELD_MASK) <<
		INTEL_WIFI_GEN1_HW_CONFIG_PHY_TYPE_SHIFT;
	bits |= ((phy_config >> IWIFI_GEN1_PHY_STEP_SHIFT) & IWIFI_GEN1_PHY_FIELD_MASK) <<
		INTEL_WIFI_GEN1_HW_CONFIG_PHY_STEP_SHIFT;
	bits |= ((phy_config >> IWIFI_GEN1_PHY_DASH_SHIFT) & IWIFI_GEN1_PHY_FIELD_MASK) <<
		INTEL_WIFI_GEN1_HW_CONFIG_PHY_DASH_SHIFT;

	/* Replaces the configuration bits, keeping the others. */
	result = drv_intel_wifi_trans_gen1_csr_read(gen1, INTEL_WIFI_GEN1_HW_CONFIG, &value);
	if (result != INTEL_WIFI_TRANS_OK)
		return result;
	value = (value & ~INTEL_WIFI_GEN1_HW_CONFIG_NIC_MASK) | bits;
	return drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_HW_CONFIG, value);
}

/*
 * Points the scheduler at the transmit memory, the device held awake: no FIFO
 * yet, the keep-warm page, the TFD ring base of each queue the driver uses (0
 * for the others), and 31 queues in automatic active mode.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/tx.c
 * (iwl_pcie_tx_init).
 */
static int
iwifi_gen1_tx_registers(
	struct intel_wifi_trans_gen1 *gen1)
{
	struct intel_wifi_gen1_dma *dma;
	uint32_t control;
	uint32_t base;
	unsigned queue;
	int index;
	int release_result;
	int result;

	/* Holds the device awake. */
	result = drv_intel_wifi_mmio_wake_hold(gen1->mmio);
	if (result != INTEL_WIFI_MMIO_OK)
		return drv_intel_wifi_trans_gen1_from_mmio(result);
	dma = gen1->dma;

	/* No FIFO feeds a channel; the keep-warm page. */
	result = drv_intel_wifi_mmio_prph_write32(gen1->mmio,
						  INTEL_WIFI_GEN1_PRPH_SCD_TX_FIFOS, 0U);
	result = drv_intel_wifi_trans_gen1_from_mmio(result);
	if (result == INTEL_WIFI_TRANS_OK)
		result = drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_KEEP_WARM,
							     (uint32_t)(dma->keep_warm.device_address >> 4));

	/* The ring base of every queue the scheduler may read. */
	for (queue = 0U; queue < IWIFI_GEN1_SCHEDULER_QUEUES && result == INTEL_WIFI_TRANS_OK; queue++) {
		index = drv_intel_wifi_gen1_dma_queue_index(queue);
		base = 0U;
		if (index >= 0)
			base = (uint32_t)(dma->tfd[index].device_address >> 8);
		result = drv_intel_wifi_trans_gen1_csr_write(gen1, iwifi_gen1_cbbc(queue), base);
	}

	/* 31 queues, each active once it has frames. */
	if (result == INTEL_WIFI_TRANS_OK) {
		result = drv_intel_wifi_mmio_prph_read32(gen1->mmio,
							 INTEL_WIFI_GEN1_PRPH_SCD_CONTROL,
							 &control);
		if (result == INTEL_WIFI_MMIO_OK) {
			control |= INTEL_WIFI_GEN1_PRPH_SCD_CONTROL_AUTO_ACTIVE |
				   INTEL_WIFI_GEN1_PRPH_SCD_CONTROL_31_QUEUES;
			result = drv_intel_wifi_mmio_prph_write32(gen1->mmio,
								  INTEL_WIFI_GEN1_PRPH_SCD_CONTROL,
								  control);
		}
		result = drv_intel_wifi_trans_gen1_from_mmio(result);
	}

	/* Lets the device sleep again; reports the first failure. */
	release_result = drv_intel_wifi_mmio_wake_release(gen1->mmio);
	if (result != INTEL_WIFI_TRANS_OK)
		return result;
	return drv_intel_wifi_trans_gen1_from_mmio(release_result);
}

/* The TFD ring base register of a queue. */
static uint32_t
iwifi_gen1_cbbc(
	unsigned queue)
{
	/* Three banks: 0 to 15, 16 to 19, 20 and up. */
	if (queue < 16U)
		return INTEL_WIFI_GEN1_CBBC_LOW + 4U * queue;
	if (queue < 20U)
		return INTEL_WIFI_GEN1_CBBC_MIDDLE + 4U * (queue - 16U);
	return INTEL_WIFI_GEN1_CBBC_HIGH + 4U * (queue - 20U);
}

/* Writes one periphery register with the device held awake. */
static int
iwifi_gen1_prph_write_held(
	struct intel_wifi_trans_gen1 *gen1,
	uint32_t address,
	uint32_t value)
{
	return iwifi_gen1_prph_update_held(gen1, address, value, 0xffffffffU);
}

/*
 * Clears then sets bits of a periphery register with the device held awake;
 * clearing every bit writes set without reading.
 */
static int
iwifi_gen1_prph_update_held(
	struct intel_wifi_trans_gen1 *gen1,
	uint32_t address,
	uint32_t set,
	uint32_t clear)
{
	uint32_t value;
	int release_result;
	int result;

	/* Holds the device awake. */
	result = drv_intel_wifi_mmio_wake_hold(gen1->mmio);
	if (result != INTEL_WIFI_MMIO_OK)
		return drv_intel_wifi_trans_gen1_from_mmio(result);

	/* Reads unless every bit is replaced, then writes. */
	value = 0U;
	result = INTEL_WIFI_MMIO_OK;
	if (clear != 0xffffffffU)
		result = drv_intel_wifi_mmio_prph_read32(gen1->mmio, address, &value);
	if (result == INTEL_WIFI_MMIO_OK) {
		value = (value & ~clear) | set;
		result = drv_intel_wifi_mmio_prph_write32(gen1->mmio, address, value);
	}

	/* Lets the device sleep again; reports the first failure. */
	release_result = drv_intel_wifi_mmio_wake_release(gen1->mmio);
	if (result != INTEL_WIFI_MMIO_OK)
		return drv_intel_wifi_trans_gen1_from_mmio(result);
	return drv_intel_wifi_trans_gen1_from_mmio(release_result);
}

/*
 * Clears then sets bits of a CSR with the device held awake; clearing every
 * bit writes set without reading.
 */
static int
iwifi_gen1_csr_update_held(
	struct intel_wifi_trans_gen1 *gen1,
	uint32_t offset,
	uint32_t set,
	uint32_t clear)
{
	uint32_t value;
	int release_result;
	int result;

	/* Holds the device awake. */
	result = drv_intel_wifi_mmio_wake_hold(gen1->mmio);
	if (result != INTEL_WIFI_MMIO_OK)
		return drv_intel_wifi_trans_gen1_from_mmio(result);

	/* Reads unless every bit is replaced, then writes. */
	value = 0U;
	result = INTEL_WIFI_TRANS_OK;
	if (clear != 0xffffffffU)
		result = drv_intel_wifi_trans_gen1_csr_read(gen1, offset, &value);
	if (result == INTEL_WIFI_TRANS_OK)
		result = drv_intel_wifi_trans_gen1_csr_write(gen1, offset, (value & ~clear) | set);

	/* Lets the device sleep again; reports the first failure. */
	release_result = drv_intel_wifi_mmio_wake_release(gen1->mmio);
	if (result != INTEL_WIFI_TRANS_OK)
		return result;
	return drv_intel_wifi_trans_gen1_from_mmio(release_result);
}

/*
 * Loads the sections of one CPU from *next up to the next mark or the end of
 * the list, telling the firmware each section's arrival in the load status
 * (bit k of the CPU's half once section k is in), then ends the CPU's load.
 * *next is left at the mark (or the end).
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/trans.c
 * (iwl_pcie_load_cpu_sections_8000).
 */
static int
iwifi_gen1_load_cpu(
	struct intel_wifi_trans_gen1 *gen1,
	const struct intel_wifi_gen1_image *image,
	size_t *next,
	unsigned shift)
{
	const struct intel_wifi_section *section;
	uint32_t number;
	uint32_t done;
	int mark;
	int result;

	/* Loads section by section. */
	number = 1U;
	while (*next < image->section_count) {
		/* A mark or an empty section ends the CPU's list. */
		section = &image->sections[*next];
		mark = iwifi_gen1_section_is_mark(section);
		if (mark || section->length == 0U)
			break;

		/* Copies the section. */
		gen1->load_trace.section = (uint32_t)*next;
		result = iwifi_gen1_load_section(gen1, image, section);
		if (result != INTEL_WIFI_TRANS_OK)
			return result;

		/* Tells the firmware the section arrived. */
		gen1->load_trace.step = INTEL_WIFI_GEN1_LOAD_SECTION_STATUS;
		result = iwifi_gen1_csr_update_held(gen1, INTEL_WIFI_GEN1_LOAD_STATUS,
						    number << shift, 0U);
		if (result != INTEL_WIFI_TRANS_OK)
			return result;
		number = (number << 1) | 1U;
		(*next)++;
	}

	/* The interrupts of the running firmware, and the end of the CPU's load. */
	gen1->load_trace.step = INTEL_WIFI_GEN1_LOAD_CPU_DONE;
	result = drv_intel_wifi_trans_gen1_enable_interrupts(gen1, 1);
	if (result != INTEL_WIFI_TRANS_OK)
		return result;
	done = IWIFI_GEN1_LOAD_STATUS_CPU1_DONE;
	if (shift != 0U)
		done = IWIFI_GEN1_LOAD_STATUS_CPU2_DONE;
	return iwifi_gen1_csr_update_held(gen1, INTEL_WIFI_GEN1_LOAD_STATUS, done,
					  0xffffffffU);
}

/*
 * Copies one section through the bounce buffer, one chunk of at most 128 KiB
 * at a time; a chunk bound for the extended address range needs the extended
 * address bit while it loads.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/trans.c
 * (iwl_pcie_load_section: the 128 KiB chunks and the extended address
 * range).
 */
static int
iwifi_gen1_load_section(
	struct intel_wifi_trans_gen1 *gen1,
	const struct intel_wifi_gen1_image *image,
	const struct intel_wifi_section *section)
{
	uint32_t destination;
	size_t offset;
	size_t length;
	int extended;
	int result;

	/* Chunk by chunk. */
	for (offset = 0U; offset < section->length; offset += length) {
		/* The chunk and where it goes. */
		length = section->length - offset;
		if (length > INTEL_WIFI_GEN1_CHUNK_MAX)
			length = INTEL_WIFI_GEN1_CHUNK_MAX;
		destination = section->destination + (uint32_t)offset;
		extended = destination >= INTEL_WIFI_GEN1_EXTENDED_FIRST &&
			   destination <= INTEL_WIFI_GEN1_EXTENDED_LAST;
		gen1->load_trace.offset = (uint32_t)offset;
		gen1->load_trace.destination = destination;
		gen1->load_trace.length = (uint32_t)length;

		/* Opens the extended address range. */
		if (extended) {
			gen1->load_trace.step = INTEL_WIFI_GEN1_LOAD_EXTENDED;
			result = iwifi_gen1_prph_update_held(gen1, INTEL_WIFI_GEN1_PRPH_LMPM_CHICK,
							     INTEL_WIFI_GEN1_PRPH_EXTENDED_ADDRESS, 0U);
			if (result != INTEL_WIFI_TRANS_OK)
				return result;
		}

		/* Copies the chunk into the bounce buffer and sends it. */
		kern_memcpy(gen1->dma->bounce.address,
			    image->file + section->file_offset + offset, length);
		result = iwifi_gen1_load_chunk(gen1, destination, length);

		/* Closes the range again, even after a failed chunk. */
		if (extended && result == INTEL_WIFI_TRANS_OK)
			gen1->load_trace.step = INTEL_WIFI_GEN1_LOAD_EXTENDED;
		if (extended) {
			iwifi_gen1_remember(&result,
					    iwifi_gen1_prph_update_held(gen1,
									INTEL_WIFI_GEN1_PRPH_LMPM_CHICK, 0U,
									INTEL_WIFI_GEN1_PRPH_EXTENDED_ADDRESS));
		}
		if (result != INTEL_WIFI_TRANS_OK)
			return result;
	}

	/* Succeeded. */
	return INTEL_WIFI_TRANS_OK;
}

/*
 * Sends the bounce buffer's first length bytes to a device address through
 * the service channel, then waits for the channel's interrupt cause and
 * acknowledges it.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/trans.c
 * (iwl_pcie_load_firmware_chunk_fh).
 */
static int
iwifi_gen1_load_chunk(
	struct intel_wifi_trans_gen1 *gen1,
	uint32_t destination,
	size_t length)
{
	uint64_t address;
	uint32_t waited;
	uint32_t cause;
	int release_result;
	int result;

	/* Programs the channel with the device held awake. */
	gen1->load_trace.step = INTEL_WIFI_GEN1_LOAD_CHUNK_PROGRAM;
	gen1->load_trace.waited_us = 0U;
	result = drv_intel_wifi_mmio_wake_hold(gen1->mmio);
	if (result != INTEL_WIFI_MMIO_OK)
		return drv_intel_wifi_trans_gen1_from_mmio(result);
	address = gen1->dma->bounce.device_address;
	result = drv_intel_wifi_trans_gen1_csr_write(
		gen1, INTEL_WIFI_GEN1_TX_CONFIG(INTEL_WIFI_GEN1_SERVICE_CHANNEL), 0U);
	if (result == INTEL_WIFI_TRANS_OK)
		result = drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_SERVICE_DESTINATION,
							     destination);
	if (result == INTEL_WIFI_TRANS_OK)
		result = drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_SERVICE_ADDRESS_LOW,
							     (uint32_t)address);
	if (result == INTEL_WIFI_TRANS_OK)
		result = drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_SERVICE_ADDRESS_HIGH,
							     (uint32_t)(((address >> 32) & 0xfU) << 28) |
							     (uint32_t)length);
	if (result == INTEL_WIFI_TRANS_OK)
		result = drv_intel_wifi_trans_gen1_csr_write(
			gen1, INTEL_WIFI_GEN1_TX_BUFFER_STATUS(INTEL_WIFI_GEN1_SERVICE_CHANNEL),
			IWIFI_GEN1_SERVICE_BUFFER_STATUS);
	if (result == INTEL_WIFI_TRANS_OK)
		result = drv_intel_wifi_trans_gen1_csr_write(
			gen1, INTEL_WIFI_GEN1_TX_CONFIG(INTEL_WIFI_GEN1_SERVICE_CHANNEL),
			INTEL_WIFI_GEN1_TX_CONFIG_ENABLE | INTEL_WIFI_GEN1_TX_CONFIG_HOST_IRQ);
	release_result = drv_intel_wifi_mmio_wake_release(gen1->mmio);
	if (result != INTEL_WIFI_TRANS_OK)
		return result;
	release_result = drv_intel_wifi_trans_gen1_from_mmio(release_result);
	if (release_result != INTEL_WIFI_TRANS_OK)
		return release_result;

	/* Waits for the channel's interrupt cause. */
	gen1->load_trace.step = INTEL_WIFI_GEN1_LOAD_CHUNK_WAIT;
	waited = 0U;
	for (;;) {
		gen1->load_trace.waited_us = waited;
		result = drv_intel_wifi_trans_gen1_csr_read(gen1, INTEL_WIFI_GEN1_INT, &cause);
		if (result != INTEL_WIFI_TRANS_OK)
			return result;
		if ((cause & INTEL_WIFI_GEN1_INT_FH_TX) != 0U)
			break;
		if (waited >= IWIFI_GEN1_CHUNK_TIMEOUT_US) {
			gen1->last_wait = INTEL_WIFI_GEN1_WAIT_FW_CHUNK;
			gen1->last_register = cause;
			return INTEL_WIFI_TRANS_TIMEOUT;
		}
		result = gen1->mmio->ops->delay_us(gen1->mmio->argument,
						   IWIFI_GEN1_CHUNK_POLL_US);
		if (result != 0)
			return INTEL_WIFI_TRANS_IO;
		waited += IWIFI_GEN1_CHUNK_POLL_US;
	}

	/* Acknowledges the channel and the cause. */
	gen1->load_trace.step = INTEL_WIFI_GEN1_LOAD_CHUNK_ACK;
	result = drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_FH_INT,
						     INTEL_WIFI_GEN1_FH_INT_TX_CHANNELS);
	if (result == INTEL_WIFI_TRANS_OK)
		result = drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_INT,
							     INTEL_WIFI_GEN1_INT_FH_TX);
	if (result != INTEL_WIFI_TRANS_OK)
		return result;

	/* Succeeded: the device took the chunk. */
	gen1->load_trace.chunks++;
	return INTEL_WIFI_TRANS_OK;
}

/* Tells whether every section of an image lies within its file. */
static int
iwifi_gen1_image_valid(
	const struct intel_wifi_gen1_image *image)
{
	const struct intel_wifi_section *section;
	size_t index;

	/* An image has a file and a section list. */
	if (image->file == NULL || image->sections == NULL || image->section_count == 0U)
		return 0;

	/* Each section within the file. */
	for (index = 0U; index < image->section_count; index++) {
		section = &image->sections[index];
		if (section->file_offset > image->file_length ||
		    section->length > image->file_length - section->file_offset) {
			return 0;
		}
	}
	return 1;
}

/* Tells whether a section is a CPU or paging mark. */
static int
iwifi_gen1_section_is_mark(
	const struct intel_wifi_section *section)
{
	return section->destination == INTEL_WIFI_UPPER_CPU_IMAGE_MARK ||
	       section->destination == INTEL_WIFI_PAGED_IMAGE_MARK;
}

/*
 * Records the end of a firmware load: the result, and after a failure the
 * wait that ran out and the registers read right then, before a stop changes
 * them.
 */
static void
iwifi_gen1_trace_end(
	struct intel_wifi_trans_gen1 *gen1,
	int result)
{
	struct intel_wifi_gen1_load_trace *trace;

	/* A load that ended well. */
	trace = &gen1->load_trace;
	trace->result = (int32_t)result;
	if (result == INTEL_WIFI_TRANS_OK) {
		trace->step = INTEL_WIFI_GEN1_LOAD_COMPLETE;
		return;
	}

	/* The wait that ran out, and the registers. */
	trace->wait = gen1->last_wait;
	trace->wait_register = gen1->last_register;
	iwifi_gen1_trace_registers(gen1);
}

/*
 * Reads the registers of a failed load for the log: the CSRs directly, the FH
 * and periphery registers with the device held awake.  A register that cannot
 * be read is left 0 and its group unmarked.
 */
static void
iwifi_gen1_trace_registers(
	struct intel_wifi_trans_gen1 *gen1)
{
	static const uint32_t csr[] = {
		INTEL_WIFI_GEN1_INT,
		INTEL_WIFI_GEN1_INT_MASK,
		INTEL_WIFI_GEN1_FH_INT,
		INTEL_WIFI_GEN1_GP_CONTROL,
		INTEL_WIFI_GEN1_RESET
	};
	static const uint32_t fh[] = {
		INTEL_WIFI_GEN1_LOAD_STATUS,
		INTEL_WIFI_GEN1_TX_CONFIG(INTEL_WIFI_GEN1_SERVICE_CHANNEL),
		INTEL_WIFI_GEN1_TX_BUFFER_STATUS(INTEL_WIFI_GEN1_SERVICE_CHANNEL),
		INTEL_WIFI_GEN1_TX_STATUS,
		INTEL_WIFI_GEN1_TX_ERROR
	};
	struct intel_wifi_gen1_load_trace *trace;
	uint32_t *value;
	unsigned index;
	int release_result;
	int result;

	/* The CSRs answer without a hold. */
	trace = &gen1->load_trace;
	result = INTEL_WIFI_TRANS_OK;
	for (index = 0U; index < sizeof(csr) / sizeof(csr[0]); index++) {
		value = &trace->registers[INTEL_WIFI_GEN1_TRACE_INT + index];
		iwifi_gen1_remember(&result, drv_intel_wifi_trans_gen1_csr_read(gen1, csr[index], value));
	}
	if (result == INTEL_WIFI_TRANS_OK)
		trace->registers_read = 1U;

	/* The FH and periphery registers need the device awake. */
	result = drv_intel_wifi_mmio_wake_hold(gen1->mmio);
	if (result != INTEL_WIFI_MMIO_OK)
		return;
	result = INTEL_WIFI_TRANS_OK;
	for (index = 0U; index < sizeof(fh) / sizeof(fh[0]); index++) {
		value = &trace->registers[INTEL_WIFI_GEN1_TRACE_LOAD_STATUS + index];
		iwifi_gen1_remember(&result, drv_intel_wifi_trans_gen1_csr_read(gen1, fh[index], value));
	}
	value = &trace->registers[INTEL_WIFI_GEN1_TRACE_LMPM_CHICK];
	iwifi_gen1_remember(&result,
			    drv_intel_wifi_trans_gen1_from_mmio(drv_intel_wifi_mmio_prph_read32(gen1->mmio, INTEL_WIFI_GEN1_PRPH_LMPM_CHICK, value)));
	value = &trace->registers[INTEL_WIFI_GEN1_TRACE_CPU_RESET];
	iwifi_gen1_remember(&result,
			    drv_intel_wifi_trans_gen1_from_mmio(drv_intel_wifi_mmio_prph_read32(gen1->mmio, INTEL_WIFI_GEN1_PRPH_CPU_RESET, value)));

	/* Lets the device sleep again. */
	release_result = drv_intel_wifi_mmio_wake_release(gen1->mmio);
	iwifi_gen1_remember(&result, drv_intel_wifi_trans_gen1_from_mmio(release_result));
	if (result == INTEL_WIFI_TRANS_OK)
		trace->held_read = 1U;
}

/*
 * Writes the periodic receive interrupt byte; the MMIO layer writes whole
 * dwords, so the other bytes of its dword are written back as read.
 */
static int
iwifi_gen1_periodic(
	struct intel_wifi_trans_gen1 *gen1,
	uint32_t value)
{
	uint32_t word;
	uint32_t offset;
	int result;

	/* The dword that holds the byte. */
	offset = INTEL_WIFI_GEN1_INT_PERIODIC & ~3U;
	result = drv_intel_wifi_trans_gen1_csr_read(gen1, offset, &word);
	if (result != INTEL_WIFI_TRANS_OK)
		return result;

	/* Replaces the byte. */
	word = (word & ~IWIFI_GEN1_PERIODIC_BYTE) | (value << IWIFI_GEN1_PERIODIC_SHIFT);
	return drv_intel_wifi_trans_gen1_csr_write(gen1, offset, word);
}

/*
 * Points the scheduler at its memory, the device held awake: reads the SRAM
 * base the device uses, clears the queue contexts, the TX status and the
 * translation table there (one address, then the words; the address moves
 * on by itself), and gives the byte-count table's base.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/tx.c
 * (iwl_pcie_tx_start) and iwl-trans.c (iwl_trans_write_mem).
 */
static int
iwifi_gen1_scheduler_start(
	struct intel_wifi_trans_gen1 *gen1)
{
	uint32_t base;
	unsigned word;
	int result;

	/* The device's own SRAM base; ALIVE's is only compared. */
	result = drv_intel_wifi_mmio_prph_read32(gen1->mmio,
						 INTEL_WIFI_GEN1_PRPH_SCD_SRAM_BASE,
						 &base);
	if (result != INTEL_WIFI_MMIO_OK)
		return drv_intel_wifi_trans_gen1_from_mmio(result);
	gen1->scheduler_base = base;

	/* Clears 135 words from the queue contexts on. */
	result = drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_MEMORY_WRITE_ADDRESS,
						     base + INTEL_WIFI_GEN1_SCD_CONTEXT);
	for (word = 0U; word < INTEL_WIFI_GEN1_SCD_CLEAR_WORDS && result == INTEL_WIFI_TRANS_OK; word++)
		result = drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_MEMORY_WRITE_DATA, 0U);
	if (result != INTEL_WIFI_TRANS_OK)
		return result;

	/* The byte-count table, in 1 KiB units. */
	result = drv_intel_wifi_mmio_prph_write32(gen1->mmio, INTEL_WIFI_GEN1_PRPH_SCD_DRAM_BASE,
						  (uint32_t)(gen1->dma->byte_count.device_address >> 10));
	return drv_intel_wifi_trans_gen1_from_mmio(result);
}

/*
 * Enables the command queue on its FIFO at index 0, the device held awake:
 * the scheduler off, the queue stopped and not aggregating, both indices 0,
 * the context's window and frame limit, the queue active on the FIFO, then
 * the scheduler on for this queue only.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/tx.c
 * (iwl_trans_pcie_txq_enable for the command queue) and iwl-scd.h
 * (iwl_scd_txq_set_inactive and iwl_scd_txq_disable_agg).
 */
static int
iwifi_gen1_command_queue_start(
	struct intel_wifi_trans_gen1 *gen1)
{
	struct intel_wifi_mmio *mmio;
	uint32_t context;
	uint32_t status;
	uint32_t queue;
	int result;

	/* The scheduler off, then the queue stopped. */
	mmio = gen1->mmio;
	queue = INTEL_WIFI_GEN1_COMMAND_QUEUE;
	result = drv_intel_wifi_mmio_prph_write32(mmio, INTEL_WIFI_GEN1_PRPH_SCD_ENABLE, 0U);
	if (result == INTEL_WIFI_MMIO_OK)
		result = drv_intel_wifi_mmio_prph_write32(mmio, INTEL_WIFI_GEN1_PRPH_SCD_STATUS(queue),
							  INTEL_WIFI_GEN1_SCD_STATUS_ACT_EN);
	if (result != INTEL_WIFI_MMIO_OK)
		return drv_intel_wifi_trans_gen1_from_mmio(result);

	/* Not a chain-building queue (left alone), and not aggregating. */
	result = drv_intel_wifi_mmio_prph_read32(mmio, INTEL_WIFI_GEN1_PRPH_SCD_AGGREGATION, &status);
	if (result == INTEL_WIFI_MMIO_OK)
		result = drv_intel_wifi_mmio_prph_write32(mmio, INTEL_WIFI_GEN1_PRPH_SCD_AGGREGATION,
							  status & ~(1U << queue));
	if (result != INTEL_WIFI_MMIO_OK)
		return drv_intel_wifi_trans_gen1_from_mmio(result);

	/* The first TFD at index 0, for the host and for the scheduler. */
	result = drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_TX_DOORBELL,
						     queue << INTEL_WIFI_GEN1_TX_DOORBELL_QUEUE_SHIFT);
	if (result != INTEL_WIFI_TRANS_OK)
		return result;
	result = drv_intel_wifi_mmio_prph_write32(mmio, INTEL_WIFI_GEN1_PRPH_SCD_READ(queue), 0U);
	if (result != INTEL_WIFI_MMIO_OK)
		return drv_intel_wifi_trans_gen1_from_mmio(result);

	/* The queue's context: window size and frame limit. */
	context = gen1->scheduler_base + INTEL_WIFI_GEN1_SCD_CONTEXT +
		  INTEL_WIFI_GEN1_SCD_CONTEXT_SIZE * queue;
	result = iwifi_gen1_sram_write(gen1, context, 0U);
	if (result == INTEL_WIFI_TRANS_OK)
		result = iwifi_gen1_sram_write(gen1, context + 4U,
					       INTEL_WIFI_GEN1_SCD_FRAME_LIMIT |
					       INTEL_WIFI_GEN1_SCD_FRAME_LIMIT <<
					       INTEL_WIFI_GEN1_SCD_LIMIT_SHIFT);
	if (result != INTEL_WIFI_TRANS_OK)
		return result;

	/* Active on the command FIFO, then the scheduler on for it alone. */
	status = INTEL_WIFI_GEN1_SCD_STATUS_ACTIVE |
		 INTEL_WIFI_GEN1_COMMAND_FIFO << INTEL_WIFI_GEN1_SCD_STATUS_FIFO_SHIFT |
		 INTEL_WIFI_GEN1_SCD_STATUS_WINDOW |
		 INTEL_WIFI_GEN1_SCD_STATUS_KEPT;
	result = drv_intel_wifi_mmio_prph_write32(mmio, INTEL_WIFI_GEN1_PRPH_SCD_STATUS(queue), status);
	if (result == INTEL_WIFI_MMIO_OK)
		result = drv_intel_wifi_mmio_prph_write32(mmio, INTEL_WIFI_GEN1_PRPH_SCD_ENABLE,
							  1U << queue);
	return drv_intel_wifi_trans_gen1_from_mmio(result);
}

/*
 * Turns every FIFO and the eight transmit channels on and lets the scheduler
 * retry automatically, the device held awake.
 */
static int
iwifi_gen1_tx_channels_start(
	struct intel_wifi_trans_gen1 *gen1)
{
	uint32_t chicken;
	unsigned channel;
	int result;

	/* Every FIFO feeds its channel. */
	result = drv_intel_wifi_mmio_prph_write32(gen1->mmio, INTEL_WIFI_GEN1_PRPH_SCD_TX_FIFOS,
						  INTEL_WIFI_GEN1_PRPH_SCD_TX_FIFOS_ALL);
	result = drv_intel_wifi_trans_gen1_from_mmio(result);

	/* Each channel on, with credits. */
	for (channel = 0U; channel < IWIFI_GEN1_TX_CHANNELS && result == INTEL_WIFI_TRANS_OK; channel++) {
		result = drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_TX_CONFIG(channel),
							     INTEL_WIFI_GEN1_TX_CONFIG_ENABLE |
							     INTEL_WIFI_GEN1_TX_CONFIG_CREDIT);
	}
	if (result != INTEL_WIFI_TRANS_OK)
		return result;

	/* The scheduler's automatic retry. */
	result = drv_intel_wifi_trans_gen1_csr_read(gen1, INTEL_WIFI_GEN1_TX_CHICKEN, &chicken);
	if (result != INTEL_WIFI_TRANS_OK)
		return result;
	return drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_TX_CHICKEN,
						   chicken | INTEL_WIFI_GEN1_TX_CHICKEN_AUTO_RETRY);
}

/* Writes one word of the device's SRAM, the device held awake. */
static int
iwifi_gen1_sram_write(
	struct intel_wifi_trans_gen1 *gen1,
	uint32_t address,
	uint32_t value)
{
	int result;

	/* The address, then the word. */
	result = drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_MEMORY_WRITE_ADDRESS, address);
	if (result != INTEL_WIFI_TRANS_OK)
		return result;
	return drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_MEMORY_WRITE_DATA, value);
}

/* The first-generation transport behind trans (bound by the bind above). */
static struct intel_wifi_trans_gen1 *
iwifi_gen1_impl(
	struct intel_wifi_trans *trans)
{
	return trans->impl;
}

/* The same for a read-only trans. */
static const struct intel_wifi_trans_gen1 *
iwifi_gen1_const_impl(
	const struct intel_wifi_trans *trans)
{
	return trans->impl;
}

/* Enables the firmware-load or the runtime causes. */
static int
iwifi_gen1_op_enable_interrupts(
	struct intel_wifi_trans *trans,
	int runtime)
{
	return drv_intel_wifi_trans_gen1_enable_interrupts(iwifi_gen1_impl(trans), runtime);;
}

/* Masks and acknowledges every cause. */
static int
iwifi_gen1_op_disable_interrupts(
	struct intel_wifi_trans *trans)
{
	return drv_intel_wifi_trans_gen1_disable_interrupts(iwifi_gen1_impl(trans));;
}

/* Claims the pending causes. */
static int
iwifi_gen1_op_interrupt_claim(
	struct intel_wifi_trans *trans,
	struct intel_wifi_trans_causes *causes)
{
	return drv_intel_wifi_trans_gen1_interrupt_claim(iwifi_gen1_impl(trans), causes);;
}

/* Lets the interrupt fire again. */
static int
iwifi_gen1_op_interrupt_rearm(
	struct intel_wifi_trans *trans)
{
	return drv_intel_wifi_trans_gen1_interrupt_rearm(iwifi_gen1_impl(trans));;
}

/*
 * Copies the next received packet, then restores the interrupt mask the
 * claim cleared, whether or not a packet arrived, so a cause still pending
 * raises a new interrupt (as the newer families' transport does).
 */
static int
iwifi_gen1_op_rx_next_packet(
	struct intel_wifi_trans *trans,
	uint8_t *bytes,
	size_t capacity,
	size_t *length)
{
	struct intel_wifi_trans_gen1 *gen1;
	int rearm_result;
	int result;

	/* Takes the packet and rearms; a failed rearm is reported first. */
	gen1 = iwifi_gen1_impl(trans);
	result = drv_intel_wifi_trans_gen1_rx_next_packet(gen1, bytes, capacity, length);
	rearm_result = drv_intel_wifi_trans_gen1_interrupt_rearm(gen1);
	if (rearm_result != INTEL_WIFI_TRANS_OK)
		return rearm_result;
	return result;
}

/* Tells whether the command queue takes a new transaction. */
static int
iwifi_gen1_op_command_ring_ready(
	const struct intel_wifi_trans *trans)
{
	return drv_intel_wifi_trans_gen1_command_ring_ready(iwifi_gen1_const_impl(trans));;
}

/* Prepares a command in its slot or the external buffer. */
static int
iwifi_gen1_op_command_prepare(
	struct intel_wifi_trans *trans,
	const struct intel_wifi_command_id *command,
	const void *payload,
	size_t payload_length,
	struct intel_wifi_ring_token *token)
{
	return drv_intel_wifi_trans_gen1_command_prepare(iwifi_gen1_impl(trans), command, payload, payload_length, token);;
}

/* Rings the doorbell of the prepared command. */
static int
iwifi_gen1_op_command_publish(
	struct intel_wifi_trans *trans,
	const struct intel_wifi_ring_token *token)
{
	return drv_intel_wifi_trans_gen1_command_publish(iwifi_gen1_impl(trans), token);;
}

/* Gives back the prepared command. */
static int
iwifi_gen1_op_command_abort_prepared(
	struct intel_wifi_trans *trans,
	const struct intel_wifi_ring_token *token)
{
	return drv_intel_wifi_trans_gen1_command_abort_prepared(iwifi_gen1_impl(trans), token);;
}

/* Retires the oldest command. */
static int
iwifi_gen1_op_command_complete(
	struct intel_wifi_trans *trans,
	const struct intel_wifi_ring_token *token)
{
	return drv_intel_wifi_trans_gen1_command_complete(iwifi_gen1_impl(trans), token);;
}

/* Counts the commands on the queue. */
static size_t
iwifi_gen1_op_command_pending_count(
	const struct intel_wifi_trans *trans)
{
	return drv_intel_wifi_trans_gen1_command_pending_count(iwifi_gen1_const_impl(trans));;
}

/* Names the oldest command on the queue. */
static int
iwifi_gen1_op_command_oldest(
	const struct intel_wifi_trans *trans,
	struct intel_wifi_ring_token *token)
{
	return drv_intel_wifi_trans_gen1_command_oldest(iwifi_gen1_const_impl(trans), token);;
}

/* Empties the command queue after a device reset. */
static int
iwifi_gen1_op_command_after_device_reset(
	struct intel_wifi_trans *trans)
{
	return drv_intel_wifi_trans_gen1_command_after_device_reset(iwifi_gen1_impl(trans));;
}

/* Takes the note that a reset cleaned the command queue. */
static int
iwifi_gen1_op_command_reset_take(
	struct intel_wifi_trans *trans)
{
	return drv_intel_wifi_trans_gen1_command_reset_take(iwifi_gen1_impl(trans));;
}

/* Stops taking work before the device is reset. */
static int
iwifi_gen1_op_quiesce(
	struct intel_wifi_trans *trans)
{
	return drv_intel_wifi_trans_gen1_quiesce(iwifi_gen1_impl(trans));;
}
