/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi private Gen3 transport implementation.
 *
 * Owns the command ring, the receive rings and the MSI-X routing of one
 * firmware epoch.
 */

#include "intel-wifi-trans-gen2.h"
#include <drivers/kapi/kcrt.h>

#include <stddef.h>
#include <stdint.h>

/*
 * The sizes of the DMA areas the transport checks, and the command ring's
 * identity.
 *
 * The command ring is ring 0 of the device; its 256 TFDs of 256 bytes fill 64
 * KiB, and its byte-count table has 1024 16-bit entries (2 KiB) of which the
 * first 256 are used.  Each of the 256 command slots is 324 bytes (82944 bytes
 * in all), and a command too large for its slot goes through one 4 KiB
 * external buffer.  The receive transfer ring holds 512 descriptors of 16
 * bytes and the completion ring 512 entries, of 32 bytes on the AX210
 * register set and of 4 bytes on the BZ register set; the device's
 * completion index is one 16-bit word.  The first transfer buffer of a command
 * is always 20 bytes: the device copies it into its own memory before it reads
 * the rest.  The command families are the "group" byte of the wide header: 0
 * is the classic opcode space, and 1 is the same opcode space addressed
 * through the wide header.
 *
 * Values referenced: Linux v6.17 drivers/net/wireless/intel/iwlwifi/iwl-fh.h
 * (the descriptor and byte-count table sizes) and
 * drivers/net/wireless/intel/iwlwifi/fw/api/cmdhdr.h (the command families).
 */
#define IWIFI_COMMAND_TFD_SIZE 65536U
#define IWIFI_COMMAND_BYTE_COUNT_SIZE 2048U
#define IWIFI_COMMAND_SLOTS_SIZE 82944U
#define IWIFI_COMMAND_EXTERNAL_SIZE 4096U
#define IWIFI_RX_TRANSFER_SIZE 8192U
#define IWIFI_RX_COMPLETION_MEMORY_AX210 16384U
#define IWIFI_RX_COMPLETION_MEMORY_BZ 2048U
#define IWIFI_RX_STATUS_SIZE 2U
#define IWIFI_COMMAND_RING_ID 0U
#define IWIFI_COMMAND_FIRST_TRANSFER_SIZE 20U
#define IWIFI_COMMAND_FAMILY_CLASSIC 0U
#define IWIFI_COMMAND_FAMILY_CLASSIC_WIDE 1U

/*
 * The host-visible registers of the interrupt, doorbell and MSI-X logic.
 *
 * What the transport does with each:
 * - INTERRUPT_DELAY (0x004) is a byte written once, at ring setup, with the
 *   default 0x40; the unit is 32 us, so the device delays an interrupt by up
 *   to 2048 us to coalesce causes.
 * - INTERRUPT_CAUSE (0x008) is the legacy cause register.  The driver never
 *   uses legacy interrupts, but writes all ones to it to clear causes left
 *   from an earlier owner before the firmware is loaded.
 * - FIRMWARE_FLAGS_CLEAR (0x05c) clears the firmware's handshake flags; the
 *   driver clears the radio-off flag (bit 1) and the commands-held flag
 *   (bit 2), each with its own write, before it lets the firmware run.
 * - WRITE_SHADOWING (0x0a8) controls the device's shadow copies of its
 *   doorbell registers, which take host writes while the MAC sleeps; the
 *   driver sets bits 31 and 19:0 at ring setup.
 * - QUEUE_WRITE_INDEX (0x460) is the transmit doorbell: the ring number from
 *   bit 16 up and the new write index in bits 15:0.
 * - RX_FREE_INDEX (0x1c80) is the receive doorbell: the index up to which
 *   the device may fill receive buffers.  The activate-rx step writes 8
 *   after the firmware reported ALIVE; replenish then writes the
 *   index of the last returned buffer, rounded down to a multiple of eight,
 *   and only when it changed.  The BZ register set has no such register: it
 *   writes the same index to QUEUE_WRITE_INDEX with the receive queue number
 *   (queue 0 plus 512) from bit 16 up, which is a different value from a
 *   transmit write of the same register.
 * - The MSI-X block at 0x2800: QUEUE_CAUSES and EVENT_CAUSES hold the
 *   pending causes of the two cause registers and are cleared by writing
 *   back what was read; QUEUE_MASK and EVENT_MASK disable a cause when its
 *   bit is set; SELF_MASK_STATE (0x2810) re-enables a vector the device
 *   masked by itself when it raised it; RX_VECTOR_MAP (0x2880) and
 *   CAUSE_VECTOR_MAP (0x2890) are byte arrays that name the vector of each
 *   cause.
 *
 * Values referenced: Linux v6.17 drivers/net/wireless/intel/iwlwifi/iwl-csr.h
 * (the registers and the unit of the interrupt delay) and
 * drivers/net/wireless/intel/iwlwifi/iwl-fh.h (the receive free index).
 *
 * Value referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/rx.c
 * (iwl_pcie_rxq_inc_wr_ptr, the receive write pointer of the BZ family) and
 * drivers/net/wireless/intel/iwlwifi/iwl-csr.h (HBUS_TARG_WRPTR).
 *
 * Value referenced: OpenBSD 0f464d413c50 sys/dev/pci/if_iwx.c (iwx_nic_init,
 * the write shadowing value).
 */
#define IWIFI_CSR_INTERRUPT_DELAY 0x004U
#define IWIFI_CSR_INTERRUPT_CAUSE 0x008U
#define IWIFI_CSR_FIRMWARE_FLAGS_CLEAR 0x05cU
#define IWIFI_CSR_WRITE_SHADOWING 0x0a8U
#define IWIFI_CSR_QUEUE_WRITE_INDEX 0x460U
#define IWIFI_CSR_RX_FREE_INDEX 0x1c80U
#define IWIFI_CSR_RX_WRITE_INDEX_BZ IWIFI_CSR_QUEUE_WRITE_INDEX
#define IWIFI_CSR_MSIX_QUEUE_CAUSES 0x2800U
#define IWIFI_CSR_MSIX_QUEUE_MASK 0x2804U
#define IWIFI_CSR_MSIX_EVENT_CAUSES 0x2808U
#define IWIFI_CSR_MSIX_EVENT_MASK 0x280cU
#define IWIFI_CSR_MSIX_SELF_MASK_STATE 0x2810U
#define IWIFI_CSR_MSIX_RX_VECTOR_MAP 0x2880U
#define IWIFI_CSR_MSIX_CAUSE_VECTOR_MAP 0x2890U

/*
 * The values written to those registers.
 *
 * A vector map byte holds the vector number in bits 6:0; bit 7 set means the
 * device does not clear the cause by itself when it raises the vector, so the
 * driver sees every cause it acknowledges.  All causes go to vector 0, and
 * SELF_MASK_VECTOR0 is the bit of vector 0 in the self-mask state register.
 *
 * Values referenced: Linux v6.17 drivers/net/wireless/intel/iwlwifi/iwl-csr.h
 * (the values of the interrupt and MSI-X registers).
 */
#define IWIFI_INTERRUPT_DELAY_DEFAULT 0x40U
#define IWIFI_WRITE_SHADOWING_ENABLE 0x800fffffU
#define IWIFI_FIRMWARE_FLAG_RADIO_OFF 0x00000002U
#define IWIFI_FIRMWARE_FLAG_COMMANDS_HELD 0x00000004U
#define IWIFI_VECTOR_MAP_MANUAL_CLEAR 0x80U
#define IWIFI_VECTOR_MAP_TARGET 0U
#define IWIFI_SELF_MASK_VECTOR0 1U
#define IWIFI_RX_DOORBELL_QUEUE_BZ 512U
#define IWIFI_RX_DOORBELL_QUEUE_SHIFT_BZ 16U

/*
 * The queue causes: the first of the two MSI-X cause registers.
 *
 * Bits 15:0 are the receive queues, of which the transport routes queues 0 and
 * 1.  Bits 16 and 17 are the two device-to-host DMA channels, bit 19 the
 * host-to-device channel, and bit 21 a DMA engine fault.  QUEUE_CAUSES_ROUTED
 * are the causes the transport unmasks and routes; the fault cause is the one
 * shared with the boot and runtime code through intel-wifi-trans-gen2.h.
 *
 * Values referenced: Linux v6.17 drivers/net/wireless/intel/iwlwifi/iwl-csr.h
 * (enum msix_fh_int_causes).
 */
#define IWIFI_QUEUE_CAUSE_RX0 0x00000001U
#define IWIFI_QUEUE_CAUSE_RX1 0x00000002U
#define IWIFI_QUEUE_CAUSE_TO_HOST0 0x00010000U
#define IWIFI_QUEUE_CAUSE_TO_HOST1 0x00020000U
#define IWIFI_QUEUE_CAUSE_TO_DEVICE 0x00080000U
#define IWIFI_QUEUE_CAUSE_FAULT INTEL_WIFI_TRANSPORT_QUEUE_CAUSE_FAULT
#define IWIFI_QUEUE_CAUSES_ROUTED                                              \
	(IWIFI_QUEUE_CAUSE_RX0 | IWIFI_QUEUE_CAUSE_RX1 |                       \
	 IWIFI_QUEUE_CAUSE_TO_HOST0 | IWIFI_QUEUE_CAUSE_TO_HOST1 |             \
	 IWIFI_QUEUE_CAUSE_TO_DEVICE | IWIFI_QUEUE_CAUSE_FAULT)

/*
 * The event causes: the second of the two MSI-X cause registers.
 *
 * Bit 0 is raised when the firmware reports ALIVE, bit 1 is a wake-up, bit 2
 * the end of a reset, bit 6 a thermal stop, bit 7 the radio switch, bit 8 a
 * periodic timer, bit 26 the transmit scheduler, bit 27 the transmit DMA
 * engine and bit 30 a host wake.  Bits 25, 29 and 5 are faults: a firmware
 * fault, a hardware fault, and a second firmware-fault cause (bit 5 is named a
 * second software-error cause in one reference and the software error of the
 * later BZ family in the other).  The driver routes all three and treats each
 * as fatal (INTEL_WIFI_TRANSPORT_EVENT_FATAL_CAUSES).  While the firmware is
 * being loaded only ALIVE is unmasked; at runtime all of EVENT_CAUSES_ROUTED
 * are.
 *
 * Values referenced: Linux v6.17 drivers/net/wireless/intel/iwlwifi/iwl-csr.h
 * (enum msix_hw_int_causes) and OpenBSD 0f464d413c50 sys/dev/pci/if_iwxreg.h
 * (IWX_MSIX_HW_INT_CAUSES_*).
 */
#define IWIFI_EVENT_CAUSE_ALIVE INTEL_WIFI_TRANSPORT_EVENT_CAUSE_ALIVE
#define IWIFI_EVENT_CAUSE_WAKE 0x00000002U
#define IWIFI_EVENT_CAUSE_RESET_FINISHED                                      \
	INTEL_WIFI_TRANSPORT_EVENT_CAUSE_RESET_DONE
#define IWIFI_EVENT_CAUSE_FIRMWARE_FAULT_V2                                    \
	INTEL_WIFI_TRANSPORT_EVENT_CAUSE_FIRMWARE_FAULT_V2
#define IWIFI_EVENT_CAUSE_THERMAL_STOP 0x00000040U
#define IWIFI_EVENT_CAUSE_RADIO_SWITCH 0x00000080U
#define IWIFI_EVENT_CAUSE_TIMER 0x00000100U
#define IWIFI_EVENT_CAUSE_FIRMWARE_FAULT                                       \
	INTEL_WIFI_TRANSPORT_EVENT_CAUSE_FIRMWARE_FAULT
#define IWIFI_EVENT_CAUSE_SCHEDULER 0x04000000U
#define IWIFI_EVENT_CAUSE_TX_DMA 0x08000000U
#define IWIFI_EVENT_CAUSE_HARDWARE_FAULT                                       \
	INTEL_WIFI_TRANSPORT_EVENT_CAUSE_HARDWARE_FAULT
#define IWIFI_EVENT_CAUSE_HOST_WAKE 0x40000000U
#define IWIFI_EVENT_CAUSES_ROUTED                                              \
	(IWIFI_EVENT_CAUSE_ALIVE | IWIFI_EVENT_CAUSE_WAKE |                    \
	 IWIFI_EVENT_CAUSE_RESET_FINISHED |                                    \
	 IWIFI_EVENT_CAUSE_FIRMWARE_FAULT_V2 | IWIFI_EVENT_CAUSE_THERMAL_STOP | \
	 IWIFI_EVENT_CAUSE_RADIO_SWITCH | IWIFI_EVENT_CAUSE_TIMER |            \
	 IWIFI_EVENT_CAUSE_FIRMWARE_FAULT | IWIFI_EVENT_CAUSE_SCHEDULER |      \
	 IWIFI_EVENT_CAUSE_TX_DMA | IWIFI_EVENT_CAUSE_HARDWARE_FAULT |         \
	 IWIFI_EVENT_CAUSE_HOST_WAKE)

/*
 * The event causes of the BZ register set.
 *
 * The BZ set routes the same causes and one more, TOP_FATAL (bit 3), a fault
 * of the shared TOP block.  It unmasks the same causes except RESET_DONE
 * (bit 2), which is mapped to vector 0 but stays masked: the end of a reset
 * is waited for only by polling with the interrupts disabled, and a reset the
 * Bluetooth side leads while the firmware runs is not taken as an interrupt.
 * Bit 25 is no fault cause on this set; the fatal causes are bits 5, 29 and 3
 * (INTEL_WIFI_TRANSPORT_EVENT_FATAL_CAUSES_BZ).
 *
 * Values referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/iwl-csr.h (enum msix_hw_int_causes) and
 * pcie/gen1_2/trans.c (causes_list_common and causes_list_bz).
 */
#define IWIFI_EVENT_CAUSE_TOP_FATAL INTEL_WIFI_TRANSPORT_EVENT_CAUSE_TOP_FATAL
#define IWIFI_EVENT_CAUSES_ROUTED_BZ                                           \
	(IWIFI_EVENT_CAUSES_ROUTED | IWIFI_EVENT_CAUSE_TOP_FATAL)
#define IWIFI_EVENT_CAUSES_UNMASKED_BZ                                         \
	((IWIFI_EVENT_CAUSES_ROUTED & ~IWIFI_EVENT_CAUSE_RESET_FINISHED) |     \
	 IWIFI_EVENT_CAUSE_TOP_FATAL)

/*
 * The reset handshake of the BZ register set.
 *
 * The driver asks the device to finish its reset by writing 3 (the handshake
 * request in bit 0 and bit 1) to the doorbell vector register (0x130), then
 * waits for RESET_DONE in the event-cause register, polling every 1000 us.
 * On the Sc family the IPC state register (INTEL_WIFI_TRANSPORT_CSR_IPC_STATE)
 * tells which reset the device reached.
 *
 * Values referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/iwl-csr.h (CSR_DOORBELL_VECTOR),
 * iwl-prph.h (UREG_DOORBELL_TO_ISR6_RESET_HANDSHAKE) and
 * pcie/gen1_2/trans-gen2.c (the handshake request and its wait).
 */
#define IWIFI_CSR_DOORBELL_VECTOR 0x130U
#define IWIFI_DOORBELL_RESET_HANDSHAKE 0x00000003U
#define IWIFI_RESET_DONE_POLL_US 1000U

/*
 * The periphery registers the transport uses.
 *
 * All three are reached at the upper-CPU periphery base plus their offset,
 * while the device is held awake.  INTERRUPT_MODE_MSIX is set once, before the
 * vector map is programmed, to select MSI-X signalling.  When the transport is
 * quiesced, writing zero to RX_DMA_CONFIG stops receive DMA, and the transport
 * waits up to 10 ms, polling every 10 us, for the idle bit of RX_DMA_STATUS.
 *
 * Values referenced: Linux v6.17 drivers/net/wireless/intel/iwlwifi/iwl-prph.h
 * (the interrupt mode register of the upper CPU and its MSI-X bit) and
 * drivers/net/wireless/intel/iwlwifi/iwl-fh.h (the receive DMA configuration
 * and status registers of the AX210 family and the idle bit).
 */
#define IWIFI_PRPH_INTERRUPT_MODE 0xa05c00U
#define IWIFI_INTERRUPT_MODE_MSIX 0x02000000U
#define IWIFI_PRPH_RX_DMA_STATUS 0xa07824U
#define IWIFI_PRPH_RX_DMA_CONFIG 0xa07880U
#define IWIFI_RX_DMA_STATUS_IDLE 0x80000000U
#define IWIFI_RX_IDLE_TIMEOUT_US 10000U
#define IWIFI_RX_IDLE_POLL_US 10U

static int iwifi_ops_valid(const struct intel_wifi_transport_ops *ops);
static int iwifi_profile_valid(const struct intel_wifi_mmio_profile *profile);
static int iwifi_memory_valid(const struct intel_wifi_transport_ring_memory *memory, const struct intel_wifi_mmio_profile *profile);
static int iwifi_is_bz(const struct intel_wifi_transport *transport);
static size_t iwifi_rx_completion_bytes(const struct intel_wifi_transport *transport);
static int iwifi_rx_doorbell_write(struct intel_wifi_transport *transport, uint16_t index);
static uint32_t iwifi_event_causes_routed(const struct intel_wifi_transport *transport);
static uint32_t iwifi_event_causes_unmasked(const struct intel_wifi_transport *transport);
static uint32_t iwifi_fatal_event_causes(const struct intel_wifi_transport *transport);
static int iwifi_transport_valid(const struct intel_wifi_transport *transport);
static int iwifi_mask_all(struct intel_wifi_transport *transport);
static int iwifi_csr_write(struct intel_wifi_transport *transport, uint32_t offset, uint32_t value);
static int iwifi_configure_msix_routes(struct intel_wifi_transport *transport);
static int iwifi_csr_write8(struct intel_wifi_transport *transport, uint32_t offset, uint8_t value);
static void iwifi_mask_all_best_effort(struct intel_wifi_transport *transport);
static int iwifi_dma_sync(struct intel_wifi_transport *transport, enum intel_wifi_transport_dma_region region, size_t offset, size_t length, enum intel_wifi_transport_dma_direction direction);
static int iwifi_csr_read(struct intel_wifi_transport *transport, uint32_t offset, uint32_t *value);
static int iwifi_ack_raw(struct intel_wifi_transport *transport, uint32_t *queue_causes, uint32_t *hardware);
static int iwifi_rx_descriptor_valid(uint16_t index, uint64_t device_address);
static int iwifi_publish_rx_descriptor(struct intel_wifi_transport *transport, uint16_t index, uint64_t device_address);
static void iwifi_set_published(struct intel_wifi_transport *transport, uint16_t index, int published);
static int iwifi_all_rx_published(const struct intel_wifi_transport *transport);
static uint16_t iwifi_get_le16(const uint8_t *bytes);
static int iwifi_is_published(const struct intel_wifi_transport *transport, uint16_t index);
static void iwifi_command_rollback(struct intel_wifi_transport *transport);
static int iwifi_command_external_scrub(struct intel_wifi_transport *transport);
static int iwifi_command_external_matches(const struct intel_wifi_transport *transport, const struct intel_wifi_ring_token *token);
static int iwifi_poll_rx_idle(struct intel_wifi_transport *transport);


/*
 * Initializes one exact AX211 Gen3 transport without touching hardware.
 */
int
drv_intel_wifi_trans_gen2_init(
	struct intel_wifi_transport *transport,
	const struct intel_wifi_transport_ops *ops,
	void *argument,
	const struct intel_wifi_mmio_profile *profile,
	const struct intel_wifi_transport_ring_memory *memory)
{
	int valid;
	int result;

	/* Refuses a missing transport. */
	if (transport == NULL)
		return INTEL_WIFI_TRANSPORT_INVALID;

	/* Refuses incomplete controller operations. */
	valid = iwifi_ops_valid(ops);
	if (!valid)
		return INTEL_WIFI_TRANSPORT_INVALID;

	/* Refuses another device profile. */
	valid = iwifi_profile_valid(profile);
	if (!valid)
		return INTEL_WIFI_TRANSPORT_INVALID;

	/* Refuses ring memory of other sizes or alignments. */
	valid = iwifi_memory_valid(memory, profile);
	if (!valid)
		return INTEL_WIFI_TRANSPORT_INVALID;

	/* Initializes an unpublished and fail-closed transport state. */
	kern_memset(transport, 0, sizeof(*transport));
	transport->ops = ops;
	transport->argument = argument;
	transport->profile = *profile;
	transport->memory = *memory;

	/* Initializes the command ring's bookkeeping. */
	result = drv_intel_wifi_ring_init(&transport->command_ring,
					   IWIFI_COMMAND_RING_ID,
					   INTEL_WIFI_COMMAND_RING_SIZE);
	if (result != INTEL_WIFI_SUCCESS) {
		kern_memset(transport, 0, sizeof(*transport));
		return INTEL_WIFI_TRANSPORT_INVALID;
	}

	/* Succeeded: the transport is ready for MSI-X routing. */
	return INTEL_WIFI_TRANSPORT_OK;
}

/*
 * Routes every admitted AX211 cause to one non-auto-clearing MSI-X vector.
 */
int
drv_intel_wifi_trans_gen2_configure_msix(
	struct intel_wifi_transport *transport)
{
	int valid;
	int result;
	int unlock_result;

	/* Refuses an uninitialized transport. */
	valid = iwifi_transport_valid(transport);
	if (!valid)
		return INTEL_WIFI_TRANSPORT_INVALID;

	/* Refuses a stopped or failed transport. */
	if (transport->quiesced || transport->failed)
		return INTEL_WIFI_TRANSPORT_ORDER;

	/* Refuses a second routing. */
	if (transport->msix_configured)
		return INTEL_WIFI_TRANSPORT_ORDER;

	/* Selects MSI-X inside UMAC while NIC ownership is held. */
	result = transport->ops->wake_hold(transport->argument);
	if (result != 0)
		return INTEL_WIFI_TRANSPORT_IO;
	result = transport->ops->prph_write32(
		transport->argument,
		transport->profile.upper_cpu_prph_base + IWIFI_PRPH_INTERRUPT_MODE,
		IWIFI_INTERRUPT_MODE_MSIX);

	/* Releases the NIC; a failed write or release fails the transport. */
	unlock_result = transport->ops->wake_release(transport->argument);
	if (result != 0 || unlock_result != 0) {
		transport->failed = 1U;
		transport->quiesced = 1U;
		return INTEL_WIFI_TRANSPORT_IO;
	}

	/* Keeps every cause masked while the vector map is changed. */
	result = iwifi_mask_all(transport);
	if (result != INTEL_WIFI_TRANSPORT_OK) {
		transport->failed = 1U;
		transport->quiesced = 1U;
		return result;
	}

	/* Programs the single-vector routing table. */
	result = iwifi_configure_msix_routes(transport);
	if (result != INTEL_WIFI_TRANSPORT_OK) {
		iwifi_mask_all_best_effort(transport);
		transport->failed = 1U;
		transport->quiesced = 1U;
		return result;
	}

	/* Succeeded: every routed cause reaches vector 0. */
	transport->msix_configured = 1U;
	return INTEL_WIFI_TRANSPORT_OK;
}

/*
 * Initializes the preallocated command and RX Gen3 ring memory.
 */
int
drv_intel_wifi_trans_gen2_initialize_rings(
	struct intel_wifi_transport *transport)
{
	uint32_t shadow;
	int valid;
	int core_result;
	int result;

	/* Refuses an uninitialized transport. */
	valid = iwifi_transport_valid(transport);
	if (!valid)
		return INTEL_WIFI_TRANSPORT_INVALID;

	/* Refuses a stopped or failed transport and a second setup. */
	if (transport->quiesced ||
	    transport->failed ||
	    transport->rings_initialized) {
		return INTEL_WIFI_TRANSPORT_ORDER;
	}

	/* Clears every host-owned command and completion object. */
	kern_memset(transport->memory.command_tfd, 0,
	       transport->memory.command_tfd_size);
	kern_memset(transport->memory.command_byte_count, 0,
	       transport->memory.command_byte_count_size);
	kern_memset(transport->memory.command_slots, 0,
	       transport->memory.command_slots_size);
	kern_memset(transport->memory.command_external, 0,
	       transport->memory.command_external_size);
	kern_memset(transport->memory.rx_completion, 0,
	       transport->memory.rx_completion_size);
	kern_memset(transport->memory.rx_status, 0,
	       transport->memory.rx_status_size);
	kern_memset(transport->rx_published, 0, sizeof(transport->rx_published));

	/*
	 * Publishes the cleared command objects before any doorbell can ring.
	 */
	result =
		iwifi_dma_sync(transport, INTEL_WIFI_TRANSPORT_DMA_COMMAND_TFD,
			       0U, transport->memory.command_tfd_size,
			       INTEL_WIFI_TRANSPORT_DMA_PREWRITE);

	/* Publishes the byte-count table. */
	if (result == INTEL_WIFI_TRANSPORT_OK) {
		result = iwifi_dma_sync(
			transport, INTEL_WIFI_TRANSPORT_DMA_COMMAND_BYTE_COUNT,
			0U, transport->memory.command_byte_count_size,
			INTEL_WIFI_TRANSPORT_DMA_PREWRITE);
	}

	/* Publishes the command slots. */
	if (result == INTEL_WIFI_TRANSPORT_OK) {
		result = iwifi_dma_sync(
			transport, INTEL_WIFI_TRANSPORT_DMA_COMMAND_SLOTS, 0U,
			transport->memory.command_slots_size,
			INTEL_WIFI_TRANSPORT_DMA_PREWRITE);
	}

	/* Publishes the external command buffer. */
	if (result == INTEL_WIFI_TRANSPORT_OK) {
		result = iwifi_dma_sync(
			transport, INTEL_WIFI_TRANSPORT_DMA_COMMAND_EXTERNAL,
			0U, transport->memory.command_external_size,
			INTEL_WIFI_TRANSPORT_DMA_PREWRITE);
	}

	/* A failed publication fails the transport. */
	if (result != INTEL_WIFI_TRANSPORT_OK) {
		transport->failed = 1U;
		transport->quiesced = 1U;
		return result;
	}

	/* Arms device-write completion and status memory for DMA. */
	result = iwifi_dma_sync(transport,
				INTEL_WIFI_TRANSPORT_DMA_RX_COMPLETION, 0U,
				transport->memory.rx_completion_size,
				INTEL_WIFI_TRANSPORT_DMA_PREREAD);
	if (result == INTEL_WIFI_TRANSPORT_OK) {
		result = iwifi_dma_sync(transport,
					INTEL_WIFI_TRANSPORT_DMA_RX_STATUS, 0U,
					transport->memory.rx_status_size,
					INTEL_WIFI_TRANSPORT_DMA_PREREAD);
	}

	/* A failed synchronization fails the transport. */
	if (result != INTEL_WIFI_TRANSPORT_OK) {
		transport->failed = 1U;
		transport->quiesced = 1U;
		return result;
	}

	/* Resets host bookkeeping to command queue zero and RX index zero. */
	core_result = drv_intel_wifi_ring_init(&transport->command_ring,
						IWIFI_COMMAND_RING_ID,
						INTEL_WIFI_COMMAND_RING_SIZE);
	if (core_result != INTEL_WIFI_SUCCESS) {
		transport->failed = 1U;
		transport->quiesced = 1U;
		return INTEL_WIFI_TRANSPORT_FAILED;
	}

	/* Starts the newly initialized hardware command queue at zero. */
	transport->command_write_sequence = 0U;

	/* Initializes RX consumers and the unpublished credit marker. */
	transport->rx_head = 0U;
	transport->rx_tail = 0U;
	transport->rx_pending = 0U;
	transport->rx_active = 0U;
	transport->rx_last_credit = 0xffffU;

	/* Applies the proven interrupt-coalescing and shadow-register setup. */
	result = iwifi_csr_write8(transport, IWIFI_CSR_INTERRUPT_DELAY,
				  IWIFI_INTERRUPT_DELAY_DEFAULT);
	if (result != INTEL_WIFI_TRANSPORT_OK) {
		transport->failed = 1U;
		transport->quiesced = 1U;
		return result;
	}

	/* Reads the shadowing register. */
	result = iwifi_csr_read(transport, IWIFI_CSR_WRITE_SHADOWING,
				&shadow);
	if (result != INTEL_WIFI_TRANSPORT_OK) {
		transport->failed = 1U;
		transport->quiesced = 1U;
		return result;
	}

	/* Enables the shadow registers. */
	shadow |= IWIFI_WRITE_SHADOWING_ENABLE;
	result = iwifi_csr_write(transport, IWIFI_CSR_WRITE_SHADOWING,
				 shadow);
	if (result != INTEL_WIFI_TRANSPORT_OK) {
		transport->failed = 1U;
		transport->quiesced = 1U;
		return result;
	}

	/* Succeeded: the rings are ready for their descriptors. */
	transport->rings_initialized = 1U;
	transport->rx_dma_idle = 0U;
	return INTEL_WIFI_TRANSPORT_OK;
}

/*
 * Clears stale startup state and enables only firmware-load causes.
 */
int
drv_intel_wifi_trans_gen2_enable_firmware_interrupts(
	struct intel_wifi_transport *transport)
{
	uint32_t queue_causes;
	uint32_t hardware;
	int valid;
	int result;

	/* Refuses an uninitialized transport. */
	valid = iwifi_transport_valid(transport);
	if (!valid)
		return INTEL_WIFI_TRANSPORT_INVALID;

	/* Requires routing and rings, and refuses a stopped transport. */
	if (!transport->msix_configured ||
	    !transport->rings_initialized ||
	    transport->quiesced ||
	    transport->failed) {
		return INTEL_WIFI_TRANSPORT_ORDER;
	}

	/* Clears legacy and MSI-X stale state before clearing handshakes. */
	result = iwifi_csr_write(transport, IWIFI_CSR_INTERRUPT_CAUSE, UINT32_MAX);
	if (result == INTEL_WIFI_TRANSPORT_OK)
		result = iwifi_mask_all(transport);
	if (result == INTEL_WIFI_TRANSPORT_OK)
		result = iwifi_ack_raw(transport, &queue_causes, &hardware);
	if (result != INTEL_WIFI_TRANSPORT_OK) {
		iwifi_mask_all_best_effort(transport);
		transport->failed = 1U;
		transport->quiesced = 1U;
		return result;
	}

	/* Clears firmware RF-kill and blocked-command handshake bits. */
	result = iwifi_csr_write(transport, IWIFI_CSR_FIRMWARE_FLAGS_CLEAR,
				 IWIFI_FIRMWARE_FLAG_RADIO_OFF);
	if (result == INTEL_WIFI_TRANSPORT_OK) {
		result = iwifi_csr_write(transport, IWIFI_CSR_FIRMWARE_FLAGS_CLEAR,
					 IWIFI_FIRMWARE_FLAG_COMMANDS_HELD);
	}

	/* Clears the legacy causes again; a failure fails the transport. */
	if (result == INTEL_WIFI_TRANSPORT_OK)
		result = iwifi_csr_write(transport, IWIFI_CSR_INTERRUPT_CAUSE, UINT32_MAX);
	if (result != INTEL_WIFI_TRANSPORT_OK) {
		iwifi_mask_all_best_effort(transport);
		transport->failed = 1U;
		transport->quiesced = 1U;
		return result;
	}

	/* Re-acknowledges before exposing ALIVE and flow-handler delivery. */
	result = iwifi_ack_raw(transport, &queue_causes, &hardware);
	if (result != INTEL_WIFI_TRANSPORT_OK) {
		iwifi_mask_all_best_effort(transport);
		transport->failed = 1U;
		transport->quiesced = 1U;
		return result;
	}

	/* Unmasks ALIVE and the routed queue causes. */
	result = iwifi_csr_write(transport, IWIFI_CSR_MSIX_EVENT_MASK,
				 ~IWIFI_EVENT_CAUSE_ALIVE);
	if (result == INTEL_WIFI_TRANSPORT_OK) {
		result = iwifi_csr_write(transport,
					 IWIFI_CSR_MSIX_QUEUE_MASK,
					 ~IWIFI_QUEUE_CAUSES_ROUTED);
	}

	/* A failed unmask fails the transport. */
	if (result != INTEL_WIFI_TRANSPORT_OK) {
		iwifi_mask_all_best_effort(transport);
		transport->failed = 1U;
		transport->quiesced = 1U;
		return result;
	}

	/* Succeeded: the firmware-load causes are enabled. */
	transport->enabled_event_causes = IWIFI_EVENT_CAUSE_ALIVE;
	transport->enabled_queue_causes = IWIFI_QUEUE_CAUSES_ROUTED;
	transport->interrupts_enabled = 1U;
	transport->firmware_load_mode = 1U;
	return INTEL_WIFI_TRANSPORT_OK;
}

/*
 * Enables the complete proven AX211 runtime cause set.
 */
int
drv_intel_wifi_trans_gen2_enable_runtime_interrupts(
	struct intel_wifi_transport *transport)
{
	int valid;
	int result;

	/* Refuses an uninitialized transport. */
	valid = iwifi_transport_valid(transport);
	if (!valid)
		return INTEL_WIFI_TRANSPORT_INVALID;

	/* Requires routing and rings, and refuses a stopped transport. */
	if (!transport->msix_configured ||
	    !transport->rings_initialized ||
	    transport->quiesced ||
	    transport->failed) {
		return INTEL_WIFI_TRANSPORT_ORDER;
	}

	/* Publishes both unmasked-cause sets before recording runtime mode. */
	result = iwifi_csr_write(transport, IWIFI_CSR_MSIX_QUEUE_MASK,
				 ~IWIFI_QUEUE_CAUSES_ROUTED);
	if (result == INTEL_WIFI_TRANSPORT_OK) {
		result = iwifi_csr_write(transport,
					 IWIFI_CSR_MSIX_EVENT_MASK,
					 ~iwifi_event_causes_unmasked(transport));
	}

	/* A failed unmask fails the transport. */
	if (result != INTEL_WIFI_TRANSPORT_OK) {
		iwifi_mask_all_best_effort(transport);
		transport->failed = 1U;
		transport->quiesced = 1U;
		return result;
	}

	/* Succeeded: every routed cause is enabled. */
	transport->enabled_queue_causes = IWIFI_QUEUE_CAUSES_ROUTED;
	transport->enabled_event_causes = iwifi_event_causes_unmasked(transport);
	transport->interrupts_enabled = 1U;
	transport->firmware_load_mode = 0U;
	return INTEL_WIFI_TRANSPORT_OK;
}

/*
 * Masks every MSI-X cause before later device or DMA shutdown.
 */
int
drv_intel_wifi_trans_gen2_disable_interrupts(
	struct intel_wifi_transport *transport)
{
	int valid;
	int result;

	/* Refuses an uninitialized transport. */
	valid = iwifi_transport_valid(transport);
	if (!valid)
		return INTEL_WIFI_TRANSPORT_INVALID;

	/* Refuses a transport without routing. */
	if (!transport->msix_configured)
		return INTEL_WIFI_TRANSPORT_ORDER;

	/* Masks flow-handler causes before hardware causes. */
	result = iwifi_mask_all(transport);
	transport->enabled_queue_causes = 0U;
	transport->enabled_event_causes = 0U;
	transport->interrupts_enabled = 0U;
	transport->firmware_load_mode = 0U;
	if (result != INTEL_WIFI_TRANSPORT_OK) {
		transport->failed = 1U;
		return result;
	}

	/* Succeeded: every cause is masked. */
	return INTEL_WIFI_TRANSPORT_OK;
}

/*
 * Acknowledges one MSI-X snapshot and returns only currently admitted causes.
 */
int
drv_intel_wifi_trans_gen2_interrupt_claim(
	struct intel_wifi_transport *transport,
	struct intel_wifi_transport_causes *causes)
{
	uint32_t queue_causes;
	uint32_t hardware;
	int valid;
	int result;

	/* Refuses an uninitialized transport. */
	valid = iwifi_transport_valid(transport);
	if (!valid)
		return INTEL_WIFI_TRANSPORT_INVALID;

	/* Refuses a missing output. */
	if (causes == NULL)
		return INTEL_WIFI_TRANSPORT_INVALID;

	/* Requires enabled interrupts, and refuses a stopped transport. */
	if (!transport->msix_configured ||
	    !transport->interrupts_enabled ||
	    transport->quiesced ||
	    transport->failed) {
		return INTEL_WIFI_TRANSPORT_ORDER;
	}

	/* Captures and W1C-acknowledges both cause banks before dispatch. */
	result = iwifi_ack_raw(transport, &queue_causes, &hardware);
	if (result != INTEL_WIFI_TRANSPORT_OK) {
		transport->failed = 1U;
		return result;
	}

	/* Succeeded: reports the admitted and the raw causes. */
	causes->queue_causes = queue_causes & transport->enabled_queue_causes;
	causes->hardware = hardware & transport->enabled_event_causes;
	causes->raw_queue_causes = queue_causes;
	causes->raw_hardware = hardware;
	return INTEL_WIFI_TRANSPORT_OK;
}

/*
 * Rearms the single non-auto-clearing MSI-X vector after dispatch.
 */
int
drv_intel_wifi_trans_gen2_interrupt_rearm(
	struct intel_wifi_transport *transport)
{
	int valid;
	int result;

	/* Refuses an uninitialized transport. */
	valid = iwifi_transport_valid(transport);
	if (!valid)
		return INTEL_WIFI_TRANSPORT_INVALID;

	/* Requires enabled interrupts, and refuses a stopped transport. */
	if (!transport->msix_configured ||
	    !transport->interrupts_enabled ||
	    transport->quiesced ||
	    transport->failed) {
		return INTEL_WIFI_TRANSPORT_ORDER;
	}

	/* Unmasks vector 0; a failed write fails the transport. */
	result = iwifi_csr_write(transport, IWIFI_CSR_MSIX_SELF_MASK_STATE,
				 IWIFI_SELF_MASK_VECTOR0);
	if (result != INTEL_WIFI_TRANSPORT_OK) {
		transport->failed = 1U;
		transport->quiesced = 1U;
		return result;
	}

	/* Succeeded: the vector can be raised again. */
	return INTEL_WIFI_TRANSPORT_OK;
}

/*
 * Encodes and DMA-publishes one exact Gen3 RX transfer descriptor.
 */
int
drv_intel_wifi_trans_gen2_publish_rx_descriptor(
	struct intel_wifi_transport *transport,
	uint16_t index,
	uint64_t device_address)
{
	int valid;
	int result;

	/* Refuses an uninitialized transport. */
	valid = iwifi_transport_valid(transport);
	if (!valid)
		return INTEL_WIFI_TRANSPORT_INVALID;

	/* Requires rings not yet active, and refuses a stopped transport. */
	if (!transport->rings_initialized ||
	    transport->rx_active ||
	    transport->quiesced ||
	    transport->failed) {
		return INTEL_WIFI_TRANSPORT_ORDER;
	}

	/* Refuses an index or a buffer address the ring cannot take. */
	valid = iwifi_rx_descriptor_valid(index, device_address);
	if (!valid)
		return INTEL_WIFI_TRANSPORT_INVALID;

	/* Publishes the descriptor. */
	result =
		iwifi_publish_rx_descriptor(transport, index, device_address);
	if (result != INTEL_WIFI_TRANSPORT_OK)
		return result;

	/* Succeeded: the descriptor is published. */
	return INTEL_WIFI_TRANSPORT_OK;
}

/*
 * Gives firmware its first RX credit after hardware ALIVE configured RFH.
 */
int
drv_intel_wifi_trans_gen2_activate_rx(
	struct intel_wifi_transport *transport)
{
	int valid;
	int result;

	/* Refuses an uninitialized transport. */
	valid = iwifi_transport_valid(transport);
	if (!valid)
		return INTEL_WIFI_TRANSPORT_INVALID;

	/* Requires rings not yet active, and refuses a stopped transport. */
	if (!transport->rings_initialized ||
	    transport->rx_active ||
	    transport->quiesced ||
	    transport->failed) {
		return INTEL_WIFI_TRANSPORT_ORDER;
	}

	/* Requires every receive descriptor. */
	valid = iwifi_all_rx_published(transport);
	if (!valid)
		return INTEL_WIFI_TRANSPORT_ORDER;

	/* Republishes the complete ring after firmware has configured RFH. */
	result =
		iwifi_dma_sync(transport, INTEL_WIFI_TRANSPORT_DMA_RX_TRANSFER,
			       0U, transport->memory.rx_transfer_size,
			       INTEL_WIFI_TRANSPORT_DMA_PREWRITE);

	/* Gives the first eight buffers to the device. */
	if (result == INTEL_WIFI_TRANSPORT_OK) {
		result = iwifi_rx_doorbell_write(transport, 8U);
	}

	/* A failed publication or credit fails the transport. */
	if (result != INTEL_WIFI_TRANSPORT_OK) {
		transport->failed = 1U;
		transport->quiesced = 1U;
		return result;
	}

	/* Succeeded: receiving is active. */
	transport->rx_last_credit = 8U;
	transport->rx_active = 1U;
	return INTEL_WIFI_TRANSPORT_OK;
}

/*
 * Refreshes the bounded Gen3 RX completion head from DMA status memory.
 */
int
drv_intel_wifi_trans_gen2_rx_refresh(
	struct intel_wifi_transport *transport)
{
	uint16_t hardware_head;
	int valid;
	int result;

	/* Refuses an uninitialized transport. */
	valid = iwifi_transport_valid(transport);
	if (!valid)
		return INTEL_WIFI_TRANSPORT_INVALID;

	/* Requires active receiving, and refuses a stopped transport. */
	if (!transport->rx_active || transport->quiesced || transport->failed)
		return INTEL_WIFI_TRANSPORT_ORDER;

	/* Acquires the device-written status word before decoding its head. */
	result = iwifi_dma_sync(transport, INTEL_WIFI_TRANSPORT_DMA_RX_STATUS,
				0U, IWIFI_RX_STATUS_SIZE,
				INTEL_WIFI_TRANSPORT_DMA_POSTREAD);
	if (result != INTEL_WIFI_TRANSPORT_OK) {
		transport->failed = 1U;
		transport->quiesced = 1U;
		return result;
	}

	/* Reads the head and hands the word back to the device. */
	hardware_head = iwifi_get_le16(transport->memory.rx_status);
	result = iwifi_dma_sync(transport, INTEL_WIFI_TRANSPORT_DMA_RX_STATUS,
				0U, IWIFI_RX_STATUS_SIZE,
				INTEL_WIFI_TRANSPORT_DMA_PREREAD);
	if (result != INTEL_WIFI_TRANSPORT_OK) {
		transport->failed = 1U;
		transport->quiesced = 1U;
		return result;
	}

	/* Succeeded: records the head within the ring. */
	hardware_head &= 0x0fffU;
	hardware_head &= INTEL_WIFI_TRANSPORT_RX_DESCRIPTOR_COUNT - 1U;
	transport->rx_head = hardware_head;
	return INTEL_WIFI_TRANSPORT_OK;
}

/*
 * Acquires one device-written RX completion without advancing host credit.
 */
int
drv_intel_wifi_trans_gen2_rx_next(
	struct intel_wifi_transport *transport,
	struct intel_wifi_transport_rx_completion *completion)
{
	const uint8_t *descriptor;
	size_t completion_bytes;
	size_t offset;
	uint16_t buffer_id;
	uint8_t flags;
	int valid;
	int published;
	int core_result;
	int result;

	/* Refuses an uninitialized transport. */
	valid = iwifi_transport_valid(transport);
	if (!valid)
		return INTEL_WIFI_TRANSPORT_INVALID;

	/* Refuses a missing output. */
	if (completion == NULL)
		return INTEL_WIFI_TRANSPORT_INVALID;

	/* Refuses a second completion before the first is replenished. */
	if (transport->rx_pending)
		return INTEL_WIFI_TRANSPORT_ORDER;

	/* Refreshes the device head before testing for one available entry. */
	result = drv_intel_wifi_trans_gen2_rx_refresh(transport);
	if (result != INTEL_WIFI_TRANSPORT_OK)
		return result;

	/* Nothing new has arrived. */
	if (transport->rx_tail == transport->rx_head)
		return INTEL_WIFI_TRANSPORT_STALE;

	/* Acquires and decodes exactly one completion descriptor. */
	completion_bytes = iwifi_rx_completion_bytes(transport);
	offset = (size_t)transport->rx_tail * completion_bytes;
	result = iwifi_dma_sync(transport,
				INTEL_WIFI_TRANSPORT_DMA_RX_COMPLETION, offset,
				completion_bytes,
				INTEL_WIFI_TRANSPORT_DMA_POSTREAD);
	if (result != INTEL_WIFI_TRANSPORT_OK)
		return result;

	/* Refuses an undecodable descriptor and a buffer out of range. */
	descriptor = transport->memory.rx_completion + offset;
	if (iwifi_is_bz(transport)) {
		core_result = drv_intel_wifi_rx_completion_descriptor_decode_bz(
			descriptor, &buffer_id, &flags);
		if (core_result == INTEL_WIFI_TRANSPORT_OK)
			core_result = INTEL_WIFI_SUCCESS;
	} else {
		core_result = drv_intel_wifi_rx_completion_descriptor_decode(
			descriptor, &buffer_id, &flags);
	}
	if (core_result != INTEL_WIFI_SUCCESS ||
	    buffer_id >= INTEL_WIFI_TRANSPORT_RX_DESCRIPTOR_COUNT) {
		return INTEL_WIFI_TRANSPORT_INVALID;
	}

	/* Refuses a buffer the device does not own. */
	published = iwifi_is_published(transport, buffer_id);
	if (!published)
		return INTEL_WIFI_TRANSPORT_STALE;

	/* Succeeded: lends the buffer to the caller until it is replenished. */
	iwifi_set_published(transport, buffer_id, 0);
	transport->rx_pending = 1U;
	transport->rx_pending_index = transport->rx_tail;
	transport->rx_pending_buffer = buffer_id;
	completion->completion_index = transport->rx_tail;
	completion->buffer_id = buffer_id;
	completion->flags = flags;
	return INTEL_WIFI_TRANSPORT_OK;
}

/*
 * Replenishes the pending RX buffer and advances aligned firmware credit.
 */
int
drv_intel_wifi_trans_gen2_rx_replenish(
	struct intel_wifi_transport *transport,
	uint64_t device_address)
{
	size_t completion_bytes;
	size_t completion_offset;
	uint16_t credit;
	uint16_t previous;
	int valid;
	int result;

	/* Refuses an uninitialized transport. */
	valid = iwifi_transport_valid(transport);
	if (!valid)
		return INTEL_WIFI_TRANSPORT_INVALID;

	/* Requires a pending completion, and refuses a stopped transport. */
	if (!transport->rx_pending || transport->quiesced || transport->failed)
		return INTEL_WIFI_TRANSPORT_ORDER;

	/* Refuses a completion that is no longer the oldest. */
	if (transport->rx_pending_index != transport->rx_tail)
		return INTEL_WIFI_TRANSPORT_STALE;

	/* Refuses a buffer address the ring cannot take. */
	valid = iwifi_rx_descriptor_valid(transport->rx_pending_buffer,
					  device_address);
	if (!valid)
		return INTEL_WIFI_TRANSPORT_INVALID;

	/* Re-encodes only the buffer owned by the pending completion. */
	result = iwifi_publish_rx_descriptor(
		transport, transport->rx_pending_buffer, device_address);
	if (result != INTEL_WIFI_TRANSPORT_OK) {
		transport->failed = 1U;
		transport->quiesced = 1U;
		return result;
	}

	/* Hands the completion entry back to the device. */
	completion_bytes = iwifi_rx_completion_bytes(transport);
	completion_offset = (size_t)transport->rx_pending_index *
			    completion_bytes;
	result = iwifi_dma_sync(
		transport, INTEL_WIFI_TRANSPORT_DMA_RX_COMPLETION,
		completion_offset, completion_bytes,
		INTEL_WIFI_TRANSPORT_DMA_PREREAD);
	if (result != INTEL_WIFI_TRANSPORT_OK) {
		transport->failed = 1U;
		transport->quiesced = 1U;
		return result;
	}

	/* Advances the host tail only after both DMA slots are device-owned. */
	previous = transport->rx_tail;
	transport->rx_tail =
		(uint16_t)((transport->rx_tail + 1U) &
			   (INTEL_WIFI_TRANSPORT_RX_DESCRIPTOR_COUNT - 1U));
	transport->rx_pending = 0U;

	/* Credits up to the entry before the tail, in groups of eight. */
	if (transport->rx_tail == 0U)
		credit = INTEL_WIFI_TRANSPORT_RX_DESCRIPTOR_COUNT - 1U;
	else
		credit = transport->rx_tail - 1U;
	credit &= (uint16_t)~7U;

	/* The device already has this credit. */
	if (credit == transport->rx_last_credit)
		return INTEL_WIFI_TRANSPORT_OK;

	/* Reports only a complete group of eight replenished descriptors. */
	result = iwifi_rx_doorbell_write(transport, credit);
	if (result != INTEL_WIFI_TRANSPORT_OK) {
		transport->rx_tail = previous;
		transport->rx_pending = 1U;
		transport->failed = 1U;
		transport->quiesced = 1U;
		return result;
	}

	/* Succeeded: the device has the new credit. */
	transport->rx_last_credit = credit;
	return INTEL_WIFI_TRANSPORT_OK;
}

/*
 * Reserves and DMA-publishes one command without ringing its doorbell.
 */
int
drv_intel_wifi_trans_gen2_command_prepare_inline(
	struct intel_wifi_transport *transport,
	const struct intel_wifi_command_id *command,
	const void *payload,
	size_t payload_length,
	struct intel_wifi_ring_token *token)
{
	struct intel_wifi_command_id wire_command;
	struct intel_wifi_ring_token reserved;
	struct intel_wifi_tfd_buffer buffer[2];
	uint8_t *slot;
	uint8_t *tfd;
	uint64_t slot_address;
	size_t header_size;
	size_t slot_offset;
	size_t tfd_offset;
	size_t total_length;
	size_t buffer_count;
	int valid;
	int core_result;
	int result;

	/* Refuses an uninitialized transport. */
	valid = iwifi_transport_valid(transport);
	if (!valid)
		return INTEL_WIFI_TRANSPORT_INVALID;

	/* Refuses a missing command and a missing output. */
	if (command == NULL || token == NULL)
		return INTEL_WIFI_TRANSPORT_INVALID;

	/*
	 * Requires rings and interrupts, and refuses a stopped transport, a
	 * prepared command, and a pending reset.
	 */
	if (!transport->rings_initialized ||
	    !transport->interrupts_enabled ||
	    transport->quiesced ||
	    transport->failed ||
	    transport->command_prepared ||
	    transport->command_reset_required) {
		return INTEL_WIFI_TRANSPORT_ORDER;
	}

	/* Refuses a missing payload and one larger than a slot. */
	if ((payload == NULL && payload_length != 0U) ||
	    payload_length > INTEL_WIFI_TRANSPORT_COMMAND_INLINE_PAYLOAD_MAX) {
		return INTEL_WIFI_TRANSPORT_INVALID;
	}

	/* Reserves a stable queue token before selecting its DMA slots. */
	core_result = drv_intel_wifi_ring_reserve(&transport->command_ring,
						   &reserved);
	if (core_result == INTEL_WIFI_FULL)
		return INTEL_WIFI_TRANSPORT_FULL;
	if (core_result != INTEL_WIFI_SUCCESS)
		return INTEL_WIFI_TRANSPORT_INVALID;

	/* Locates the token's slot and TFD. */
	slot_offset = (size_t)reserved.index *
		      INTEL_WIFI_TRANSPORT_COMMAND_SLOT_SIZE;
	tfd_offset = (size_t)reserved.index * INTEL_WIFI_TRANSFER_DESCRIPTOR_SIZE;
	slot = transport->memory.command_slots + slot_offset;
	tfd = transport->memory.command_tfd + tfd_offset;

	/*
	 * API 89 rejects the original four-byte group-zero command form.
	 * Legacy logical commands are therefore carried by LONG_GROUP on the
	 * wire, as they are for every firmware API from 50 on.
	 *
	 * Procedure referenced: OpenBSD 0f464d413c50 sys/dev/pci/if_iwx.c
	 * (iwx_send_cmd).
	 */
	kern_memset(slot, 0, INTEL_WIFI_TRANSPORT_COMMAND_SLOT_SIZE);
	header_size = INTEL_WIFI_WIDE_COMMAND_HEADER_SIZE;
	if (command->group == IWIFI_COMMAND_FAMILY_CLASSIC) {
		wire_command = *command;
		wire_command.group = IWIFI_COMMAND_FAMILY_CLASSIC_WIDE;
		wire_command.version = 0U;
		core_result = drv_intel_wifi_wide_command_encode(
			slot, &wire_command, (uint16_t)payload_length,
			&reserved);
	} else {
		core_result = drv_intel_wifi_wide_command_encode(
			slot, command, (uint16_t)payload_length, &reserved);
	}

	/* A failed encoding releases the token. */
	if (core_result != INTEL_WIFI_SUCCESS) {
		iwifi_command_rollback(transport);
		return INTEL_WIFI_TRANSPORT_INVALID;
	}

	/* Copies the payload after the header. */
	if (payload_length != 0U)
		kern_memcpy(slot + header_size, payload, payload_length);

	/* Encodes one TFD pointing at the stable command slot. */
	if (slot_offset >
	    UINT64_MAX - transport->memory.command_slots_device_address) {
		kern_memset(slot, 0, INTEL_WIFI_TRANSPORT_COMMAND_SLOT_SIZE);
		iwifi_command_rollback(transport);
		return INTEL_WIFI_TRANSPORT_INVALID;
	}

	/* Describes the command as one or two transfer buffers. */
	slot_address = transport->memory.command_slots_device_address +
		       (uint64_t)slot_offset;
	total_length = header_size + payload_length;
	buffer[0].address = slot_address;
	buffer[0].length = (uint16_t)total_length;
	buffer_count = 1U;

	/* Splits a command longer than the first transfer buffer. */
	if (total_length > IWIFI_COMMAND_FIRST_TRANSFER_SIZE) {
		buffer[0].length = IWIFI_COMMAND_FIRST_TRANSFER_SIZE;
		buffer[1].address =
			slot_address + IWIFI_COMMAND_FIRST_TRANSFER_SIZE;
		buffer[1].length =
			(uint16_t)(total_length -
				   IWIFI_COMMAND_FIRST_TRANSFER_SIZE);
		buffer_count = 2U;
	}

	/* Encodes the TFD; a failure releases the token. */
	core_result = drv_intel_wifi_tfd_encode(tfd, buffer, buffer_count);
	if (core_result != INTEL_WIFI_SUCCESS) {
		kern_memset(slot, 0, INTEL_WIFI_TRANSPORT_COMMAND_SLOT_SIZE);
		iwifi_command_rollback(transport);
		return INTEL_WIFI_TRANSPORT_INVALID;
	}

	/* Publishes command bytes before the TFD which references them. */
	result = iwifi_dma_sync(transport,
				INTEL_WIFI_TRANSPORT_DMA_COMMAND_SLOTS,
				slot_offset, header_size + payload_length,
				INTEL_WIFI_TRANSPORT_DMA_PREWRITE);
	if (result == INTEL_WIFI_TRANSPORT_OK) {
		result = iwifi_dma_sync(transport,
					INTEL_WIFI_TRANSPORT_DMA_COMMAND_TFD,
					tfd_offset, INTEL_WIFI_TRANSFER_DESCRIPTOR_SIZE,
					INTEL_WIFI_TRANSPORT_DMA_PREWRITE);
	}

	/* A failed publication clears both objects and releases the token. */
	if (result != INTEL_WIFI_TRANSPORT_OK) {
		kern_memset(slot, 0, INTEL_WIFI_TRANSPORT_COMMAND_SLOT_SIZE);
		kern_memset(tfd, 0, INTEL_WIFI_TRANSFER_DESCRIPTOR_SIZE);
		iwifi_command_rollback(transport);
		return result;
	}

	/*
	 * Succeeded: exposes the token only after both DMA objects are fully
	 * visible.
	 */
	transport->command_prepared_token = reserved;
	transport->command_prepared = 1U;
	*token = reserved;
	return INTEL_WIFI_TRANSPORT_OK;
}

/*
 * Reserves one command and publishes a complete wide command from the
 * controller-owned 4 KiB external DMA buffer.  The single buffer remains owned
 * by this token until completion, an un-rung abort, or proven reset.
 */
int
drv_intel_wifi_trans_gen2_command_prepare_external(
	struct intel_wifi_transport *transport,
	const struct intel_wifi_command_id *command,
	const void *payload,
	size_t payload_length,
	struct intel_wifi_ring_token *token)
{
	struct intel_wifi_command_id wire_command;
	struct intel_wifi_ring_token reserved;
	struct intel_wifi_tfd_buffer buffer[2];
	uint8_t *external;
	uint8_t *tfd;
	size_t header_size;
	size_t tfd_offset;
	size_t total_length;
	int valid;
	int core_result;
	int result;
	int scrub_result;

	/* Refuses an uninitialized transport. */
	valid = iwifi_transport_valid(transport);
	if (!valid)
		return INTEL_WIFI_TRANSPORT_INVALID;

	/* Refuses a missing command and a missing output. */
	if (command == NULL || token == NULL)
		return INTEL_WIFI_TRANSPORT_INVALID;

	/*
	 * Requires rings and interrupts, and refuses a stopped transport, a
	 * prepared command, and a pending reset.
	 */
	if (!transport->rings_initialized ||
	    !transport->interrupts_enabled ||
	    transport->quiesced ||
	    transport->failed ||
	    transport->command_prepared ||
	    transport->command_reset_required) {
		return INTEL_WIFI_TRANSPORT_ORDER;
	}

	/* The one external buffer is in use. */
	if (transport->command_external_active)
		return INTEL_WIFI_TRANSPORT_FULL;

	/* Refuses a payload that fits a slot or exceeds the buffer. */
	if (payload == NULL ||
	    payload_length <=
		    INTEL_WIFI_TRANSPORT_COMMAND_INLINE_PAYLOAD_MAX ||
	    payload_length > INTEL_WIFI_TRANSPORT_COMMAND_EXTERNAL_PAYLOAD_MAX) {
		return INTEL_WIFI_TRANSPORT_INVALID;
	}

	/* Reserves a stable queue token. */
	core_result = drv_intel_wifi_ring_reserve(&transport->command_ring,
						   &reserved);
	if (core_result == INTEL_WIFI_FULL)
		return INTEL_WIFI_TRANSPORT_FULL;
	if (core_result != INTEL_WIFI_SUCCESS)
		return INTEL_WIFI_TRANSPORT_INVALID;

	/* Locates the token's TFD and the external buffer. */
	tfd_offset = (size_t)reserved.index * INTEL_WIFI_TRANSFER_DESCRIPTOR_SIZE;
	external = transport->memory.command_external;
	tfd = transport->memory.command_tfd + tfd_offset;

	/* Encodes the header, carrying a classic command in the wide form. */
	kern_memset(external, 0, transport->memory.command_external_size);
	header_size = INTEL_WIFI_WIDE_COMMAND_HEADER_SIZE;
	if (command->group == IWIFI_COMMAND_FAMILY_CLASSIC) {
		wire_command = *command;
		wire_command.group = IWIFI_COMMAND_FAMILY_CLASSIC_WIDE;
		wire_command.version = 0U;
		core_result = drv_intel_wifi_wide_command_encode(
			external, &wire_command, (uint16_t)payload_length,
			&reserved);
	} else {
		core_result = drv_intel_wifi_wide_command_encode(
			external, command, (uint16_t)payload_length, &reserved);
	}

	/* A failed encoding releases the token. */
	if (core_result != INTEL_WIFI_SUCCESS) {
		iwifi_command_rollback(transport);
		return INTEL_WIFI_TRANSPORT_INVALID;
	}

	/* Copies the payload and describes the command as two buffers. */
	kern_memcpy(external + header_size, payload, payload_length);
	total_length = header_size + payload_length;
	buffer[0].address = transport->memory.command_external_device_address;
	buffer[0].length = IWIFI_COMMAND_FIRST_TRANSFER_SIZE;
	buffer[1].address = transport->memory.command_external_device_address +
			    IWIFI_COMMAND_FIRST_TRANSFER_SIZE;
	buffer[1].length =
		(uint16_t)(total_length - IWIFI_COMMAND_FIRST_TRANSFER_SIZE);

	/* Encodes the TFD; a failure releases the token. */
	core_result = drv_intel_wifi_tfd_encode(tfd, buffer, 2U);
	if (core_result != INTEL_WIFI_SUCCESS) {
		kern_memset(external, 0, transport->memory.command_external_size);
		iwifi_command_rollback(transport);
		return INTEL_WIFI_TRANSPORT_INVALID;
	}

	/* Publishes the command bytes before the TFD which references them. */
	result = iwifi_dma_sync(
		transport, INTEL_WIFI_TRANSPORT_DMA_COMMAND_EXTERNAL, 0U,
		total_length, INTEL_WIFI_TRANSPORT_DMA_PREWRITE);
	if (result == INTEL_WIFI_TRANSPORT_OK) {
		result = iwifi_dma_sync(transport,
					INTEL_WIFI_TRANSPORT_DMA_COMMAND_TFD,
					tfd_offset, INTEL_WIFI_TRANSFER_DESCRIPTOR_SIZE,
					INTEL_WIFI_TRANSPORT_DMA_PREWRITE);
	}

	/* A failed publication scrubs both objects and releases the token. */
	if (result != INTEL_WIFI_TRANSPORT_OK) {
		kern_memset(external, 0, transport->memory.command_external_size);
		kern_memset(tfd, 0, INTEL_WIFI_TRANSFER_DESCRIPTOR_SIZE);

		/* Publishes the scrub of both objects. */
		scrub_result = iwifi_command_external_scrub(transport);
		if (scrub_result == INTEL_WIFI_TRANSPORT_OK) {
			scrub_result = iwifi_dma_sync(
				transport,
				INTEL_WIFI_TRANSPORT_DMA_COMMAND_TFD,
				tfd_offset, INTEL_WIFI_TRANSFER_DESCRIPTOR_SIZE,
				INTEL_WIFI_TRANSPORT_DMA_PREWRITE);
		}

		/* Releases the token. */
		iwifi_command_rollback(transport);

		/* A failed scrub fails the transport. */
		if (scrub_result != INTEL_WIFI_TRANSPORT_OK) {
			transport->failed = 1U;
			transport->quiesced = 1U;
			return scrub_result;
		}

		/* Reports the failed publication. */
		return result;
	}

	/* Succeeded: the token owns the external buffer. */
	transport->command_external_token = reserved;
	transport->command_external_active = 1U;
	transport->command_prepared_token = reserved;
	transport->command_prepared = 1U;
	*token = reserved;
	return INTEL_WIFI_TRANSPORT_OK;
}

/*
 * Rings one previously prepared command after logical metadata is installed.
 */
int
drv_intel_wifi_trans_gen2_command_publish(
	struct intel_wifi_transport *transport,
	const struct intel_wifi_ring_token *token)
{
	uint32_t write_pointer;
	int valid;
	int result;

	/* Refuses an uninitialized transport or a missing prepared token. */
	valid = iwifi_transport_valid(transport);
	if (!valid || token == NULL)
		return INTEL_WIFI_TRANSPORT_INVALID;

	/* Requires an active queue and the DMA publication made by prepare. */
	if (!transport->rings_initialized ||
	    !transport->interrupts_enabled ||
	    transport->quiesced ||
	    transport->failed ||
	    !transport->command_prepared) {
		return INTEL_WIFI_TRANSPORT_ORDER;
	}

	/* Rejects a token that does not own the prepared DMA command. */
	if (token->queue != transport->command_prepared_token.queue ||
	    token->index != transport->command_prepared_token.index) {
		return INTEL_WIFI_TRANSPORT_STALE;
	}

	/*
	 * Advances the hardware pointer modulo 65536 independently of the
	 * 256 DMA slots. A failed write may already have reached hardware,
	 * so only a proven device reset may discard this sequence.
	 */
	transport->command_write_sequence =
		(uint16_t)(transport->command_write_sequence + 1U);
	write_pointer = ((uint32_t)token->queue << 16) |
			transport->command_write_sequence;
	result = iwifi_csr_write(transport, IWIFI_CSR_QUEUE_WRITE_INDEX,
				 write_pointer);
	transport->command_prepared = 0U;
	if (result != INTEL_WIFI_TRANSPORT_OK) {
		/*
		 * Prevents reuse until reset resolves the ambiguous doorbell.
		 */
		transport->command_reset_required = 1U;
		return INTEL_WIFI_TRANSPORT_AMBIGUOUS;
	}

	/* Succeeded: firmware can consume the prepared command once. */
	return INTEL_WIFI_TRANSPORT_OK;
}

/*
 * Aborts only a DMA-visible command whose doorbell was never attempted.
 */
int
drv_intel_wifi_trans_gen2_command_abort_prepared(
	struct intel_wifi_transport *transport,
	const struct intel_wifi_ring_token *token)
{
	size_t slot_offset;
	size_t tfd_offset;
	uint16_t newest;
	int valid;
	int external;
	int result;

	/* Refuses an uninitialized transport. */
	valid = iwifi_transport_valid(transport);
	if (!valid)
		return INTEL_WIFI_TRANSPORT_INVALID;

	/* Refuses a missing token. */
	if (token == NULL)
		return INTEL_WIFI_TRANSPORT_INVALID;

	/* Requires a prepared command, and refuses a failed transport. */
	if (!transport->command_prepared || transport->failed)
		return INTEL_WIFI_TRANSPORT_ORDER;

	/* Refuses a token that does not own the prepared command. */
	if (token->queue != transport->command_prepared_token.queue ||
	    token->index != transport->command_prepared_token.index) {
		return INTEL_WIFI_TRANSPORT_STALE;
	}

	/* Refuses a token that is not the newest reservation. */
	newest = (uint16_t)((transport->command_ring.head - 1U) &
			    (transport->command_ring.capacity - 1U));
	if (newest != token->index)
		return INTEL_WIFI_TRANSPORT_STALE;
	external = iwifi_command_external_matches(transport, token);

	/* Scrubs and republishes the un-rung slot before making it reusable. */
	slot_offset =
		(size_t)token->index * INTEL_WIFI_TRANSPORT_COMMAND_SLOT_SIZE;
	tfd_offset = (size_t)token->index * INTEL_WIFI_TRANSFER_DESCRIPTOR_SIZE;
	kern_memset(transport->memory.command_slots + slot_offset, 0,
	       INTEL_WIFI_TRANSPORT_COMMAND_SLOT_SIZE);
	kern_memset(transport->memory.command_tfd + tfd_offset, 0,
	       INTEL_WIFI_TRANSFER_DESCRIPTOR_SIZE);

	/* Scrubs the external buffer the token owns, then the slot. */
	result = INTEL_WIFI_TRANSPORT_OK;
	if (external)
		result = iwifi_command_external_scrub(transport);
	if (result == INTEL_WIFI_TRANSPORT_OK) {
		result = iwifi_dma_sync(
			transport, INTEL_WIFI_TRANSPORT_DMA_COMMAND_SLOTS,
			slot_offset, INTEL_WIFI_TRANSPORT_COMMAND_SLOT_SIZE,
			INTEL_WIFI_TRANSPORT_DMA_PREWRITE);
	}

	/* Publishes the cleared TFD. */
	if (result == INTEL_WIFI_TRANSPORT_OK) {
		result = iwifi_dma_sync(transport,
					INTEL_WIFI_TRANSPORT_DMA_COMMAND_TFD,
					tfd_offset, INTEL_WIFI_TRANSFER_DESCRIPTOR_SIZE,
					INTEL_WIFI_TRANSPORT_DMA_PREWRITE);
	}

	/* A failed scrub fails the transport. */
	if (result != INTEL_WIFI_TRANSPORT_OK) {
		transport->failed = 1U;
		transport->quiesced = 1U;
		return result;
	}

	/* Releases the token and the external buffer it owned. */
	iwifi_command_rollback(transport);
	if (external) {
		kern_memset(&transport->command_external_token, 0,
		       sizeof(transport->command_external_token));
		transport->command_external_active = 0U;
	}

	/* Succeeded: no command is prepared. */
	kern_memset(&transport->command_prepared_token, 0,
	       sizeof(transport->command_prepared_token));
	transport->command_prepared = 0U;
	transport->command_reset_required = 0U;
	return INTEL_WIFI_TRANSPORT_OK;
}

/*
 * Convenience wrapper for callers which need no pre-doorbell metadata step.
 */
int
drv_intel_wifi_trans_gen2_command_submit_inline(
	struct intel_wifi_transport *transport,
	const struct intel_wifi_command_id *command,
	const void *payload,
	size_t payload_length,
	struct intel_wifi_ring_token *token)
{
	int result;

	/* Prepares the command. */
	result = drv_intel_wifi_trans_gen2_command_prepare_inline(
		transport, command, payload, payload_length, token);
	if (result != INTEL_WIFI_TRANSPORT_OK)
		return result;

	/* Rings its doorbell. */
	result =
		drv_intel_wifi_trans_gen2_command_publish(transport, token);
	if (result != INTEL_WIFI_TRANSPORT_OK)
		return result;

	/* Succeeded: the command is submitted. */
	return INTEL_WIFI_TRANSPORT_OK;
}

/*
 * Retires one in-order command token and scrubs its reusable DMA slots.
 */
int
drv_intel_wifi_trans_gen2_command_complete(
	struct intel_wifi_transport *transport,
	const struct intel_wifi_ring_token *token)
{
	size_t slot_offset;
	size_t tfd_offset;
	int valid;
	int external;
	int core_result;
	int result;

	/* Refuses an uninitialized transport. */
	valid = iwifi_transport_valid(transport);
	if (!valid)
		return INTEL_WIFI_TRANSPORT_INVALID;

	/* Refuses a missing token. */
	if (token == NULL)
		return INTEL_WIFI_TRANSPORT_INVALID;

	/* Refuses a stopped or failed transport. */
	if (transport->quiesced || transport->failed)
		return INTEL_WIFI_TRANSPORT_ORDER;

	/* Refuses the prepared command, whose doorbell has not rung. */
	if (transport->command_prepared &&
	    token->queue == transport->command_prepared_token.queue &&
	    token->index == transport->command_prepared_token.index) {
		return INTEL_WIFI_TRANSPORT_ORDER;
	}

	/* Validates the oldest token before touching its reusable DMA slot. */
	if (transport->command_ring.used == 0U ||
	    token->queue != transport->command_ring.queue ||
	    token->index != (uint8_t)transport->command_ring.tail) {
		return INTEL_WIFI_TRANSPORT_STALE;
	}

	/* Locates the token's slot and TFD. */
	slot_offset =
		(size_t)token->index * INTEL_WIFI_TRANSPORT_COMMAND_SLOT_SIZE;
	tfd_offset = (size_t)token->index * INTEL_WIFI_TRANSFER_DESCRIPTOR_SIZE;
	external = iwifi_command_external_matches(transport, token);

	/* Scrubs retired host-command bytes before the slot can be reused. */
	kern_memset(transport->memory.command_slots + slot_offset, 0,
	       INTEL_WIFI_TRANSPORT_COMMAND_SLOT_SIZE);
	kern_memset(transport->memory.command_tfd + tfd_offset, 0,
	       INTEL_WIFI_TRANSFER_DESCRIPTOR_SIZE);

	/* Scrubs the external buffer the token owns, then the slot. */
	result = INTEL_WIFI_TRANSPORT_OK;
	if (external)
		result = iwifi_command_external_scrub(transport);
	if (result == INTEL_WIFI_TRANSPORT_OK) {
		result = iwifi_dma_sync(
			transport, INTEL_WIFI_TRANSPORT_DMA_COMMAND_SLOTS,
			slot_offset, INTEL_WIFI_TRANSPORT_COMMAND_SLOT_SIZE,
			INTEL_WIFI_TRANSPORT_DMA_PREWRITE);
	}

	/* Publishes the cleared TFD. */
	if (result == INTEL_WIFI_TRANSPORT_OK) {
		result = iwifi_dma_sync(transport,
					INTEL_WIFI_TRANSPORT_DMA_COMMAND_TFD,
					tfd_offset, INTEL_WIFI_TRANSFER_DESCRIPTOR_SIZE,
					INTEL_WIFI_TRANSPORT_DMA_PREWRITE);
	}

	/* A failed scrub fails the transport. */
	if (result != INTEL_WIFI_TRANSPORT_OK) {
		transport->failed = 1U;
		transport->quiesced = 1U;
		return result;
	}

	/* Retires the slot only after its scrub is DMA-visible. */
	core_result =
		drv_intel_wifi_ring_complete(&transport->command_ring, token);
	if (core_result != INTEL_WIFI_SUCCESS) {
		transport->failed = 1U;
		transport->quiesced = 1U;
		return INTEL_WIFI_TRANSPORT_FAILED;
	}

	/* Releases the external buffer the token owned. */
	if (external) {
		kern_memset(&transport->command_external_token, 0,
		       sizeof(transport->command_external_token));
		transport->command_external_active = 0U;
	}

	/* Succeeded: the command is retired. */
	return INTEL_WIFI_TRANSPORT_OK;
}

/*
 * Returns the exact number of reserved, not-yet-retired hardware slots.
 */
size_t
drv_intel_wifi_trans_gen2_command_pending_count(
	const struct intel_wifi_transport *transport)
{
	int valid;

	/* An uninitialized transport has no commands. */
	valid = iwifi_transport_valid(transport);
	if (!valid)
		return 0U;

	/* Reports the number of outstanding commands. */
	return transport->command_ring.used;
}

/*
 * Returns the oldest hardware-owned command token without retiring it.
 */
int
drv_intel_wifi_trans_gen2_command_oldest(
	const struct intel_wifi_transport *transport,
	struct intel_wifi_ring_token *token)
{
	int valid;

	/* Refuses an uninitialized transport. */
	valid = iwifi_transport_valid(transport);
	if (!valid)
		return INTEL_WIFI_TRANSPORT_INVALID;

	/* Refuses a missing output. */
	if (token == NULL)
		return INTEL_WIFI_TRANSPORT_INVALID;

	/* No command is outstanding. */
	if (transport->command_ring.used == 0U)
		return INTEL_WIFI_TRANSPORT_STALE;

	/* Succeeded: reports the oldest token. */
	token->queue = transport->command_ring.queue;
	token->index = transport->command_ring.tail;
	return INTEL_WIFI_TRANSPORT_OK;
}

/*
 * Scrubs and resets command DMA only after the controller reset boundary.
 */
int
drv_intel_wifi_trans_gen2_command_after_device_reset(
	struct intel_wifi_transport *transport)
{
	int valid;
	int core_result;
	int result;

	/* Refuses an uninitialized transport. */
	valid = iwifi_transport_valid(transport);
	if (!valid)
		return INTEL_WIFI_TRANSPORT_INVALID;

	/* Requires a stopped or failed transport. */
	if (!transport->quiesced && !transport->failed)
		return INTEL_WIFI_TRANSPORT_ORDER;

	/*
	 * The caller's reset guarantee makes every prior doorbell unobservable.
	 */
	kern_memset(transport->memory.command_slots, 0,
	       transport->memory.command_slots_size);
	kern_memset(transport->memory.command_tfd, 0,
	       transport->memory.command_tfd_size);
	kern_memset(transport->memory.command_byte_count, 0,
	       transport->memory.command_byte_count_size);
	kern_memset(transport->memory.command_external, 0,
	       transport->memory.command_external_size);

	/* Publishes the cleared slots and TFDs. */
	result = iwifi_dma_sync(transport,
				INTEL_WIFI_TRANSPORT_DMA_COMMAND_SLOTS, 0U,
				transport->memory.command_slots_size,
				INTEL_WIFI_TRANSPORT_DMA_PREWRITE);
	if (result == INTEL_WIFI_TRANSPORT_OK) {
		result = iwifi_dma_sync(transport,
					INTEL_WIFI_TRANSPORT_DMA_COMMAND_TFD,
					0U, transport->memory.command_tfd_size,
					INTEL_WIFI_TRANSPORT_DMA_PREWRITE);
	}

	/* Publishes the cleared byte-count table. */
	if (result == INTEL_WIFI_TRANSPORT_OK) {
		result = iwifi_dma_sync(
			transport, INTEL_WIFI_TRANSPORT_DMA_COMMAND_BYTE_COUNT,
			0U, transport->memory.command_byte_count_size,
			INTEL_WIFI_TRANSPORT_DMA_PREWRITE);
	}

	/*
	 * Publishes the cleared external buffer; a failure fails the transport.
	 */
	if (result == INTEL_WIFI_TRANSPORT_OK)
		result = iwifi_command_external_scrub(transport);
	if (result != INTEL_WIFI_TRANSPORT_OK) {
		transport->failed = 1U;
		return result;
	}

	/* Resets the command ring's bookkeeping. */
	core_result = drv_intel_wifi_ring_init(&transport->command_ring,
						IWIFI_COMMAND_RING_ID,
						INTEL_WIFI_COMMAND_RING_SIZE);
	if (core_result != INTEL_WIFI_SUCCESS) {
		transport->failed = 1U;
		return INTEL_WIFI_TRANSPORT_FAILED;
	}

	/* Discards prior doorbells only after the proven hardware reset. */
	transport->command_write_sequence = 0U;

	/*
	 * Succeeded: releases prepared and external ownership after the DMA
	 * scrub.
	 */
	kern_memset(&transport->command_prepared_token, 0,
	       sizeof(transport->command_prepared_token));
	kern_memset(&transport->command_external_token, 0,
	       sizeof(transport->command_external_token));
	transport->command_prepared = 0U;
	transport->command_external_active = 0U;
	transport->command_reset_required = 0U;
	transport->command_reset_completed = 1U;
	return INTEL_WIFI_TRANSPORT_OK;
}

/*
 * Masks and acknowledges interrupts, then waits finitely for RX DMA idle.
 */
int
drv_intel_wifi_trans_gen2_quiesce(
	struct intel_wifi_transport *transport)
{
	uint32_t queue_causes;
	uint32_t hardware;
	int valid;
	int commands_outstanding;
	int result;
	int unlock_result;

	/* Refuses an uninitialized transport. */
	valid = iwifi_transport_valid(transport);
	if (!valid)
		return INTEL_WIFI_TRANSPORT_INVALID;

	/* A transport already stopped with idle RX DMA has nothing to do. */
	if (transport->quiesced && transport->rx_dma_idle)
		return INTEL_WIFI_TRANSPORT_OK;

	/* Stops all new host submissions before changing device ownership. */
	transport->quiesced = 1U;
	commands_outstanding = 0;
	if (transport->command_ring.used != 0U)
		commands_outstanding = 1;

	/* Masks and acknowledges every cause when routing exists. */
	if (transport->msix_configured) {
		/* Masks every cause; a failure fails the transport. */
		result = iwifi_mask_all(transport);
		transport->interrupts_enabled = 0U;
		transport->enabled_queue_causes = 0U;
		transport->enabled_event_causes = 0U;
		if (result != INTEL_WIFI_TRANSPORT_OK) {
			transport->failed = 1U;
			return result;
		}

		/*
		 * Acknowledges what is pending; a failure fails the transport.
		 */
		result = iwifi_ack_raw(transport, &queue_causes, &hardware);
		if (result != INTEL_WIFI_TRANSPORT_OK) {
			transport->failed = 1U;
			return result;
		}
	}

	/* A state which never published rings has no device DMA to stop. */
	if (!transport->rings_initialized) {
		transport->rx_dma_idle = 1U;
		return INTEL_WIFI_TRANSPORT_OK;
	}

	/* Disables Gen3 RX DMA only inside one checked NIC ownership scope. */
	result = transport->ops->wake_hold(transport->argument);
	if (result != 0) {
		transport->failed = 1U;
		return INTEL_WIFI_TRANSPORT_IO;
	}

	/* Stops receive DMA and waits for it to go idle. */
	result = transport->ops->prph_write32(
		transport->argument,
		transport->profile.upper_cpu_prph_base +
			IWIFI_PRPH_RX_DMA_CONFIG,
		0U);
	if (result == 0)
		result = iwifi_poll_rx_idle(transport);
	else
		result = INTEL_WIFI_TRANSPORT_IO;

	/* Releases the NIC; a failure here fails the transport. */
	unlock_result = transport->ops->wake_release(transport->argument);
	if (result != INTEL_WIFI_TRANSPORT_OK || unlock_result != 0) {
		transport->failed = 1U;
		transport->rx_dma_idle = 0U;

		/* Reports the failed stop first. */
		if (result != INTEL_WIFI_TRANSPORT_OK)
			return result;

		/* Reports the failed release. */
		return INTEL_WIFI_TRANSPORT_IO;
	}

	/* An outstanding command fails the transport; it awaits a reset. */
	transport->rx_dma_idle = 1U;
	if (commands_outstanding) {
		transport->failed = 1U;
		return INTEL_WIFI_TRANSPORT_FAILED;
	}

	/* Succeeded: the transport is stopped and RX DMA is idle. */
	return INTEL_WIFI_TRANSPORT_OK;
}

/*
 * Reports whether every operation the transport calls is present: 1 when it
 * is, 0 when not.
 */
static int
iwifi_ops_valid(
	const struct intel_wifi_transport_ops *ops)
{
	/* Rejects missing operations. */
	if (ops == NULL)
		return 0;

	/* Rejects operations without register access. */
	if (ops->csr_read32 == NULL ||
	    ops->csr_write32 == NULL ||
	    ops->csr_write8 == NULL) {
		return 0;
	}

	/* Rejects operations without NIC ownership or periphery access. */
	if (ops->wake_hold == NULL ||
	    ops->wake_release == NULL ||
	    ops->prph_read32 == NULL ||
	    ops->prph_write32 == NULL) {
		return 0;
	}

	/* Rejects operations without DMA synchronization or time. */
	if (ops->dma_sync == NULL ||
	    ops->delay_us == NULL ||
	    ops->clock_us == NULL) {
		return 0;
	}

	/* The operations are complete. */
	return 1;
}

/*
 * Reports whether profile is a profile this transport runs: 1 when it is, 0
 * when not.
 *
 * The AX210 register set takes the So, SoF, Ty and Ma MACs with a Garfield
 * Peak, HR1 or HR2 radio, not integrated; the BZ register set takes the Bz
 * and Sc families with the MACs of those generations and a GF, FM, WH, HR1 or
 * HR2 radio.  The radio must be known: unlike the MMIO layer, the transport
 * refuses INTEL_WIFI_ANY, because the radio is bound before a transport is
 * made.
 */
static int
iwifi_profile_valid(
	const struct intel_wifi_mmio_profile *profile)
{
	/* Rejects a missing profile. */
	if (profile == NULL)
		return 0;

	/* Rejects concurrent bands and another periphery base. */
	if (profile->concurrent_bands != 0U ||
	    profile->upper_cpu_prph_base != INTEL_WIFI_MMIO_UPPER_CPU_PRPH_BASE) {
		return 0;
	}

	/* The BZ set: the families Bz and Sc and a known radio. */
	if (profile->register_set == INTEL_WIFI_REGISTERS_BZ) {
		/* Rejects a family that does not run this set. */
		if (profile->family != INTEL_WIFI_FAMILY_BZ &&
		    profile->family != INTEL_WIFI_FAMILY_SC) {
			return 0;
		}

		/* Rejects a MAC that is not of these generations. */
		if (profile->mac_type != INTEL_WIFI_MMIO_MAC_BZ &&
		    profile->mac_type != INTEL_WIFI_MMIO_MAC_BZ_W &&
		    profile->mac_type != INTEL_WIFI_MMIO_MAC_GL &&
		    profile->mac_type != INTEL_WIFI_MMIO_MAC_SC &&
		    profile->mac_type != INTEL_WIFI_MMIO_MAC_SC2 &&
		    profile->mac_type != INTEL_WIFI_MMIO_MAC_SC2F) {
			return 0;
		}

		/* Rejects another radio and a radio not yet bound. */
		if (profile->rf_type != INTEL_WIFI_MMIO_RF_GF &&
		    profile->rf_type != INTEL_WIFI_MMIO_RF_FM &&
		    profile->rf_type != INTEL_WIFI_MMIO_RF_WH &&
		    profile->rf_type != INTEL_WIFI_MMIO_RF_HR1 &&
		    profile->rf_type != INTEL_WIFI_MMIO_RF_HR2) {
			return 0;
		}

		/* The profile is a BZ one. */
		return 1;
	}

	/* Rejects a register set other than the AX210 one. */
	if (profile->register_set != INTEL_WIFI_REGISTERS_AX210)
		return 0;

	/* Rejects another family. */
	if (profile->family != 0U && profile->family != INTEL_WIFI_FAMILY_AX210)
		return 0;

	/* Rejects another MAC. */
	if (profile->mac_type != INTEL_WIFI_MMIO_MAC_SO &&
	    profile->mac_type != INTEL_WIFI_MMIO_MAC_SOF &&
	    profile->mac_type != INTEL_WIFI_MMIO_MAC_TY &&
	    profile->mac_type != INTEL_WIFI_MMIO_MAC_MA) {
		return 0;
	}

	/* Rejects another radio and an integrated device. */
	if ((profile->rf_type != INTEL_WIFI_MMIO_RF_GF &&
	     profile->rf_type != INTEL_WIFI_MMIO_RF_HR1 &&
	     profile->rf_type != INTEL_WIFI_MMIO_RF_HR2) ||
	    profile->integrated != 0U) {
		return 0;
	}

	/* The profile is an AX210 one. */
	return 1;
}

/* Reports whether transport runs the BZ register set: 1 when it does. */
static int
iwifi_is_bz(
	const struct intel_wifi_transport *transport)
{
	/* The register set decides. */
	if (transport->profile.register_set == INTEL_WIFI_REGISTERS_BZ)
		return 1;
	return 0;
}

/* Gives the size of one receive completion descriptor of transport. */
static size_t
iwifi_rx_completion_bytes(
	const struct intel_wifi_transport *transport)
{
	/* The BZ set writes 4 bytes, the AX210 set 32. */
	if (iwifi_is_bz(transport))
		return INTEL_WIFI_TRANSPORT_RX_COMPLETION_SIZE_BZ;
	return INTEL_WIFI_TRANSPORT_RX_COMPLETION_SIZE;
}

/*
 * Tells the device how far it may fill receive buffers.
 *
 * The AX210 set writes the index to its receive free register.  The BZ set
 * writes the index with the receive queue (512 for queue 0) in bits 31:16 to
 * the write-pointer register it shares with the transmit queues.
 */
static int
iwifi_rx_doorbell_write(
	struct intel_wifi_transport *transport,
	uint16_t index)
{
	uint32_t value;

	/* Writes the plain index on the AX210 set. */
	if (!iwifi_is_bz(transport)) {
		return iwifi_csr_write(transport, IWIFI_CSR_RX_FREE_INDEX,
				       index);
	}

	/* Adds the receive queue number on the BZ set. */
	value = (uint32_t)index |
		(IWIFI_RX_DOORBELL_QUEUE_BZ << IWIFI_RX_DOORBELL_QUEUE_SHIFT_BZ);
	return iwifi_csr_write(transport, IWIFI_CSR_RX_WRITE_INDEX_BZ, value);
}

/* Gives the event causes of transport that have a vector. */
static uint32_t
iwifi_event_causes_routed(
	const struct intel_wifi_transport *transport)
{
	/* The BZ set adds the TOP fault. */
	if (iwifi_is_bz(transport))
		return IWIFI_EVENT_CAUSES_ROUTED_BZ;
	return IWIFI_EVENT_CAUSES_ROUTED;
}

/* Gives the event causes transport unmasks at runtime. */
static uint32_t
iwifi_event_causes_unmasked(
	const struct intel_wifi_transport *transport)
{
	/* The BZ set adds the TOP fault and keeps RESET_DONE masked. */
	if (iwifi_is_bz(transport))
		return IWIFI_EVENT_CAUSES_UNMASKED_BZ;
	return IWIFI_EVENT_CAUSES_ROUTED;
}

/* Gives the event causes that make an interrupt fatal on transport. */
static uint32_t
iwifi_fatal_event_causes(
	const struct intel_wifi_transport *transport)
{
	/* The BZ set reads bits 5, 29 and 3; the AX210 set 5, 25 and 29. */
	if (iwifi_is_bz(transport))
		return INTEL_WIFI_TRANSPORT_EVENT_FATAL_CAUSES_BZ;
	return INTEL_WIFI_TRANSPORT_EVENT_FATAL_CAUSES;
}

/*
 * Reports whether every fixed Gen3 ring allocation and command-slot address
 * is valid: 1 when it is, 0 when not.
 */
static int
iwifi_memory_valid(
	const struct intel_wifi_transport_ring_memory *memory,
	const struct intel_wifi_mmio_profile *profile)
{
	size_t completion_memory;

	/* Rejects missing memory. */
	if (memory == NULL)
		return 0;

	/* The completion ring holds 512 completions of the set's size. */
	completion_memory = IWIFI_RX_COMPLETION_MEMORY_AX210;
	if (profile->register_set == INTEL_WIFI_REGISTERS_BZ)
		completion_memory = IWIFI_RX_COMPLETION_MEMORY_BZ;

	/* Rejects a missing or other-sized TFD array. */
	if (memory->command_tfd == NULL ||
	    memory->command_tfd_size != IWIFI_COMMAND_TFD_SIZE) {
		return 0;
	}

	/* Rejects a missing or other-sized byte-count table. */
	if (memory->command_byte_count == NULL ||
	    memory->command_byte_count_size != IWIFI_COMMAND_BYTE_COUNT_SIZE) {
		return 0;
	}

	/* Rejects command slots that are missing, misaligned or too high. */
	if (memory->command_slots == NULL ||
	    memory->command_slots_size != IWIFI_COMMAND_SLOTS_SIZE ||
	    memory->command_slots_device_address == 0U ||
	    (memory->command_slots_device_address & 63U) != 0U ||
	    memory->command_slots_device_address >
		    UINT64_MAX - IWIFI_COMMAND_SLOTS_SIZE) {
		return 0;
	}

	/*
	 * Rejects an external buffer that is missing, misaligned or too high.
	 */
	if (memory->command_external == NULL ||
	    memory->command_external_size != IWIFI_COMMAND_EXTERNAL_SIZE ||
	    memory->command_external_device_address == 0U ||
	    (memory->command_external_device_address & 63U) != 0U ||
	    memory->command_external_device_address >
		    UINT64_MAX - IWIFI_COMMAND_EXTERNAL_SIZE) {
		return 0;
	}

	/* Rejects a missing or other-sized receive transfer ring. */
	if (memory->rx_transfer == NULL ||
	    memory->rx_transfer_size != IWIFI_RX_TRANSFER_SIZE) {
		return 0;
	}

	/* Rejects a missing or other-sized completion ring. */
	if (memory->rx_completion == NULL ||
	    memory->rx_completion_size != completion_memory) {
		return 0;
	}

	/* Rejects a missing or other-sized status word. */
	if (memory->rx_status == NULL ||
	    memory->rx_status_size != IWIFI_RX_STATUS_SIZE) {
		return 0;
	}

	/* The memory is valid. */
	return 1;
}

/*
 * Reports whether transport is one initialized private transport state: 1 when
 * it is, 0 when not.
 */
static int
iwifi_transport_valid(
	const struct intel_wifi_transport *transport)
{
	int valid;

	/* Rejects a missing transport. */
	if (transport == NULL)
		return 0;

	/* Rejects incomplete operations. */
	valid = iwifi_ops_valid(transport->ops);
	if (!valid)
		return 0;

	/* Rejects another profile. */
	valid = iwifi_profile_valid(&transport->profile);
	if (!valid)
		return 0;

	/* Rejects invalid memory. */
	valid = iwifi_memory_valid(&transport->memory, &transport->profile);
	if (!valid)
		return 0;

	/* The transport is initialized. */
	return 1;
}

/* Masks both MSI-X cause banks in safe shutdown order. */
static int
iwifi_mask_all(
	struct intel_wifi_transport *transport)
{
	int first_result;
	int second_result;

	/* Masks both banks, attempting the second even if the first failed. */
	first_result = iwifi_csr_write(transport, IWIFI_CSR_MSIX_QUEUE_MASK,
				       UINT32_MAX);
	second_result = iwifi_csr_write(
		transport, IWIFI_CSR_MSIX_EVENT_MASK, UINT32_MAX);

	/* Reports the first failure. */
	if (first_result != INTEL_WIFI_TRANSPORT_OK)
		return first_result;
	if (second_result != INTEL_WIFI_TRANSPORT_OK)
		return second_result;

	/* Succeeded: every cause is masked. */
	return INTEL_WIFI_TRANSPORT_OK;
}

/* Writes one checked 32-bit transport CSR. */
static int
iwifi_csr_write(
	struct intel_wifi_transport *transport,
	uint32_t offset,
	uint32_t value)
{
	int result;

	/* Writes the register. */
	result = transport->ops->csr_write32(transport->argument, offset,
					     value);
	if (result != 0)
		return INTEL_WIFI_TRANSPORT_IO;

	/* Succeeded. */
	return INTEL_WIFI_TRANSPORT_OK;
}

/*
 * Sends every routed cause to MSI-X vector 0.
 *
 * Each cause owns one byte of a vector map, at the position of its bit in
 * its cause register: bits 15:0 of the queue-cause register (the receive
 * queues) own bytes 0 to 15 of the receive vector map, bits 31:16 of that
 * register own bytes 0 to 15 of the cause vector map, and bit n of the
 * event-cause register owns byte 16 + n of the cause vector map.  The map is
 * derived from the routed cause sets, so a cause that is unmasked always has
 * a route.  The caller masks every cause first, so the order in which the
 * bytes are written does not matter.
 */
static int
iwifi_configure_msix_routes(
	struct intel_wifi_transport *transport)
{
	uint32_t cause_bit;
	uint32_t cause_mask;
	uint32_t map_offset;
	int result;

	/* Routes the queue causes in ascending bit order. */
	for (cause_bit = 0U; cause_bit < 32U; cause_bit++) {
		cause_mask = UINT32_C(1) << cause_bit;

		/* Leaves a cause that is never unmasked without a route. */
		if ((IWIFI_QUEUE_CAUSES_ROUTED & cause_mask) == 0U)
			continue;

		/*
		 * Selects the receive map for a queue and the cause map above.
		 */
		if (cause_bit < 16U) {
			map_offset = IWIFI_CSR_MSIX_RX_VECTOR_MAP + cause_bit;
		} else {
			map_offset = IWIFI_CSR_MSIX_CAUSE_VECTOR_MAP +
				     (cause_bit - 16U);
		}

		/* Sends the cause to vector 0 and leaves its clearing to us. */
		result = iwifi_csr_write8(
			transport,
			map_offset,
			IWIFI_VECTOR_MAP_TARGET | IWIFI_VECTOR_MAP_MANUAL_CLEAR);

		/* Stops at the first byte the device did not take. */
		if (result != INTEL_WIFI_TRANSPORT_OK)
			return result;
	}

	/* Routes the event causes in ascending bit order. */
	for (cause_bit = 0U; cause_bit < 32U; cause_bit++) {
		cause_mask = UINT32_C(1) << cause_bit;

		/* Leaves a cause that is never unmasked without a route. */
		if ((iwifi_event_causes_routed(transport) & cause_mask) == 0U)
			continue;

		/* Places the event causes after the sixteen DMA cause bytes. */
		map_offset = IWIFI_CSR_MSIX_CAUSE_VECTOR_MAP + 16U + cause_bit;

		/* Sends the cause to vector 0 and leaves its clearing to us. */
		result = iwifi_csr_write8(
			transport,
			map_offset,
			IWIFI_VECTOR_MAP_TARGET | IWIFI_VECTOR_MAP_MANUAL_CLEAR);

		/* Stops at the first byte the device did not take. */
		if (result != INTEL_WIFI_TRANSPORT_OK)
			return result;
	}

	/* Reports that every routed cause now reaches vector 0. */
	return INTEL_WIFI_TRANSPORT_OK;
}

/* Writes one checked vector-map or interrupt-delay byte. */
static int
iwifi_csr_write8(
	struct intel_wifi_transport *transport,
	uint32_t offset,
	uint8_t value)
{
	int result;

	/* Writes the byte. */
	result = transport->ops->csr_write8(transport->argument, offset, value);
	if (result != 0)
		return INTEL_WIFI_TRANSPORT_IO;

	/* Succeeded. */
	return INTEL_WIFI_TRANSPORT_OK;
}

/* Makes a best-effort mask after a partly written vector map. */
static void
iwifi_mask_all_best_effort(
	struct intel_wifi_transport *transport)
{
	(void)iwifi_csr_write(transport, IWIFI_CSR_MSIX_QUEUE_MASK,
			      UINT32_MAX);
	(void)iwifi_csr_write(transport, IWIFI_CSR_MSIX_EVENT_MASK,
			      UINT32_MAX);
}

/* Synchronizes one checked subrange of a fixed DMA object. */
static int
iwifi_dma_sync(
	struct intel_wifi_transport *transport,
	enum intel_wifi_transport_dma_region region,
	size_t offset,
	size_t length,
	enum intel_wifi_transport_dma_direction direction)
{
	int result;

	/* Synchronizes the range. */
	result = transport->ops->dma_sync(transport->argument, region, offset,
					  length, direction);
	if (result != 0)
		return INTEL_WIFI_TRANSPORT_IO;

	/* Succeeded. */
	return INTEL_WIFI_TRANSPORT_OK;
}

/* Reads one checked transport CSR. */
static int
iwifi_csr_read(
	struct intel_wifi_transport *transport,
	uint32_t offset,
	uint32_t *value)
{
	int result;

	/* Reads the register. */
	result = transport->ops->csr_read32(transport->argument, offset, value);
	if (result != 0)
		return INTEL_WIFI_TRANSPORT_IO;

	/* Succeeded. */
	return INTEL_WIFI_TRANSPORT_OK;
}

/* Captures and W1C-acknowledges both raw MSI-X cause registers. */
static int
iwifi_ack_raw(
	struct intel_wifi_transport *transport,
	uint32_t *queue_causes,
	uint32_t *hardware)
{
	int result;

	/* Reads the queue causes. */
	result = iwifi_csr_read(transport, IWIFI_CSR_MSIX_QUEUE_CAUSES,
				queue_causes);
	if (result != INTEL_WIFI_TRANSPORT_OK)
		return result;

	/* Reads the event causes. */
	result = iwifi_csr_read(transport, IWIFI_CSR_MSIX_EVENT_CAUSES,
				hardware);
	if (result != INTEL_WIFI_TRANSPORT_OK)
		return result;

	/* Clears the queue causes it read. */
	result = iwifi_csr_write(transport, IWIFI_CSR_MSIX_QUEUE_CAUSES,
				 *queue_causes);
	if (result != INTEL_WIFI_TRANSPORT_OK)
		return result;

	/* Clears the event causes it read. */
	result = iwifi_csr_write(
		transport, IWIFI_CSR_MSIX_EVENT_CAUSES, *hardware);
	if (result != INTEL_WIFI_TRANSPORT_OK)
		return result;

	/* Succeeded: *queue_causes and *hardware hold what was pending. */
	return INTEL_WIFI_TRANSPORT_OK;
}

/*
 * Reports whether one fixed-size RX buffer mapping can be published: 1 when it
 * can, 0 when not.
 */
static int
iwifi_rx_descriptor_valid(
	uint16_t index,
	uint64_t device_address)
{
	/* Rejects an index out of range and an unset or misaligned address. */
	if (index >= INTEL_WIFI_TRANSPORT_RX_DESCRIPTOR_COUNT ||
	    device_address == 0U ||
	    (device_address & 0xfffU) != 0U ||
	    device_address > UINT64_MAX - 4095U) {
		return 0;
	}

	/* The mapping is valid. */
	return 1;
}

/* Encodes and synchronizes one caller-validated RX transfer descriptor. */
static int
iwifi_publish_rx_descriptor(
	struct intel_wifi_transport *transport,
	uint16_t index,
	uint64_t device_address)
{
	uint8_t *descriptor;
	size_t offset;
	int valid;
	int core_result;
	int result;

	/*
	 * Keeps the private boundary safe if an internal caller is added later.
	 */
	valid = iwifi_rx_descriptor_valid(index, device_address);
	if (!valid)
		return INTEL_WIFI_TRANSPORT_INVALID;

	/* Encodes the device address into its stable ring slot. */
	offset = (size_t)index * INTEL_WIFI_TRANSPORT_RX_DESCRIPTOR_SIZE;
	descriptor = transport->memory.rx_transfer + offset;
	core_result = drv_intel_wifi_rx_transfer_descriptor_encode(
		descriptor, index, device_address);
	if (core_result != INTEL_WIFI_SUCCESS)
		return INTEL_WIFI_TRANSPORT_INVALID;

	/* Makes the complete descriptor visible before marking it published. */
	result =
		iwifi_dma_sync(transport, INTEL_WIFI_TRANSPORT_DMA_RX_TRANSFER,
			       offset, INTEL_WIFI_TRANSPORT_RX_DESCRIPTOR_SIZE,
			       INTEL_WIFI_TRANSPORT_DMA_PREWRITE);
	if (result != INTEL_WIFI_TRANSPORT_OK) {
		kern_memset(descriptor, 0, INTEL_WIFI_TRANSPORT_RX_DESCRIPTOR_SIZE);
		iwifi_set_published(transport, index, 0);
		return result;
	}

	/* Succeeded: the device owns the buffer. */
	iwifi_set_published(transport, index, 1);
	return INTEL_WIFI_TRANSPORT_OK;
}

/* Updates one host-owned RX descriptor publication bit. */
static void
iwifi_set_published(
	struct intel_wifi_transport *transport,
	uint16_t index,
	int published)
{
	uint8_t bit;
	uint8_t *byte;

	/* Sets or clears the descriptor's bit. */
	bit = (uint8_t)(1U << (index & 7U));
	byte = &transport->rx_published[index >> 3];
	if (published)
		*byte |= bit;
	else
		*byte &= (uint8_t)~bit;
}

/*
 * Reports whether every exact Gen3 RX descriptor is published: 1 when it is,
 * 0 when not.
 */
static int
iwifi_all_rx_published(
	const struct intel_wifi_transport *transport)
{
	size_t index;

	/* Verifies every full publication byte. */
	for (index = 0U; index < sizeof(transport->rx_published); index++) {
		/* Rejects a byte with an unpublished descriptor. */
		if (transport->rx_published[index] != 0xffU)
			return 0;
	}

	/* Every descriptor is published. */
	return 1;
}

/* Decodes one little-endian status word without alignment assumptions. */
static uint16_t
iwifi_get_le16(
	const uint8_t *bytes)
{
	/* Assembles the word from its two bytes, least significant first. */
	return (uint16_t)((uint16_t)bytes[0] | ((uint16_t)bytes[1] << 8));
}

/*
 * Reports whether one RX descriptor is published: 1 when it is, 0 when not.
 */
static int
iwifi_is_published(
	const struct intel_wifi_transport *transport,
	uint16_t index)
{
	uint8_t bit;

	/* Tests the descriptor's bit. */
	bit = (uint8_t)(1U << (index & 7U));
	if ((transport->rx_published[index >> 3] & bit) == 0U)
		return 0;

	/* The descriptor is published. */
	return 1;
}

/* Rolls back only the newest command reservation before its doorbell. */
static void
iwifi_command_rollback(
	struct intel_wifi_transport *transport)
{
	/* Nothing is reserved. */
	if (transport->command_ring.used == 0U)
		return;

	/* Releases the newest reservation. */
	transport->command_ring.head =
		(uint16_t)((transport->command_ring.head - 1U) &
			   (transport->command_ring.capacity - 1U));
	transport->command_ring.used--;
}

/* Scrubs the full external command object and publishes the scrub to DMA. */
static int
iwifi_command_external_scrub(
	struct intel_wifi_transport *transport)
{
	int result;

	/* Clears and publishes the buffer. */
	kern_memset(transport->memory.command_external, 0,
	       transport->memory.command_external_size);
	result = iwifi_dma_sync(
		transport, INTEL_WIFI_TRANSPORT_DMA_COMMAND_EXTERNAL, 0U,
		transport->memory.command_external_size,
		INTEL_WIFI_TRANSPORT_DMA_PREWRITE);
	if (result != INTEL_WIFI_TRANSPORT_OK)
		return result;

	/* Succeeded: the scrub is visible to the device. */
	return INTEL_WIFI_TRANSPORT_OK;
}

/*
 * Reports whether the one external DMA buffer still belongs to token: 1 when
 * it does, 0 when not.
 */
static int
iwifi_command_external_matches(
	const struct intel_wifi_transport *transport,
	const struct intel_wifi_ring_token *token)
{
	/* The buffer belongs to no token. */
	if (!transport->command_external_active)
		return 0;

	/* The buffer belongs to another token. */
	if (token->queue != transport->command_external_token.queue ||
	    token->index != transport->command_external_token.index) {
		return 0;
	}

	/* The buffer belongs to token. */
	return 1;
}

/* Polls Gen3 RX-DMA idle through one observable 10-ms deadline. */
static int
iwifi_poll_rx_idle(
	struct intel_wifi_transport *transport)
{
	uint64_t start;
	uint64_t deadline;
	uint64_t previous;
	uint64_t current;
	uint32_t status;
	uint32_t iteration;
	int result;

	/* Creates a checked absolute RX-idle deadline. */
	result = transport->ops->clock_us(transport->argument, &start);
	if (result != 0)
		return INTEL_WIFI_TRANSPORT_CLOCK;

	/* Refuses a deadline beyond the clock. */
	if (start > UINT64_MAX - IWIFI_RX_IDLE_TIMEOUT_US)
		return INTEL_WIFI_TRANSPORT_CLOCK;

	/* Reports the deadline to a tracer, when one is attached. */
	deadline = start + IWIFI_RX_IDLE_TIMEOUT_US;
	if (transport->ops->trace_deadline != NULL) {
		transport->ops->trace_deadline(
			transport->argument, INTEL_WIFI_TRANSPORT_WAIT_RX_IDLE,
			start, deadline);
	}

	/* Polls with independent elapsed-time and iteration bounds. */
	previous = start;
	for (iteration = 0U;
	     iteration < IWIFI_RX_IDLE_TIMEOUT_US / IWIFI_RX_IDLE_POLL_US + 2U;
	     iteration++) {
		/* Reads the receive DMA status. */
		result = transport->ops->prph_read32(
			transport->argument,
			transport->profile.upper_cpu_prph_base +
				IWIFI_PRPH_RX_DMA_STATUS,
			&status);
		if (result != 0)
			return INTEL_WIFI_TRANSPORT_IO;

		/* Succeeded: receive DMA is idle. */
		if ((status & IWIFI_RX_DMA_STATUS_IDLE) != 0U)
			return INTEL_WIFI_TRANSPORT_OK;

		/* Reads the clock. */
		result = transport->ops->clock_us(transport->argument,
						  &current);
		if (result != 0)
			return INTEL_WIFI_TRANSPORT_CLOCK;

		/* Refuses a clock that went backwards. */
		if (current < previous)
			return INTEL_WIFI_TRANSPORT_CLOCK;

		/* The deadline passed. */
		if (current >= deadline)
			return INTEL_WIFI_TRANSPORT_TIMEOUT;

		/* Waits one poll interval. */
		result = transport->ops->delay_us(transport->argument,
						  IWIFI_RX_IDLE_POLL_US);
		if (result != 0)
			return INTEL_WIFI_TRANSPORT_IO;

		/* Reads the clock again. */
		result = transport->ops->clock_us(transport->argument,
						  &current);
		if (result != 0)
			return INTEL_WIFI_TRANSPORT_CLOCK;

		/* Refuses a clock that did not advance. */
		if (current <= previous)
			return INTEL_WIFI_TRANSPORT_CLOCK;
		previous = current;
	}

	/* The iteration bound ran out. */
	return INTEL_WIFI_TRANSPORT_TIMEOUT;
}

/*
 * The generation-independent operations of this transport.
 *
 * Each operation finds the transport behind trans and runs the function of
 * the same name above; the results already use the shared numbers.
 */

/* The transport behind trans (bound by drv_intel_wifi_trans_gen2_bind). */
static struct intel_wifi_transport *
iwifi_gen2_impl(
	struct intel_wifi_trans *trans)
{
	return trans->impl;
}

/* The transport behind a read-only trans. */
static const struct intel_wifi_transport *
iwifi_gen2_impl_const(
	const struct intel_wifi_trans *trans)
{
	return trans->impl;
}

/* Enables the firmware-load or the runtime causes. */
static int
iwifi_gen2_enable_interrupts(
	struct intel_wifi_trans *trans,
	int runtime)
{
	struct intel_wifi_transport *transport;

	/* The runtime causes once the firmware runs, else the load causes. */
	transport = iwifi_gen2_impl(trans);
	if (runtime)
		return drv_intel_wifi_trans_gen2_enable_runtime_interrupts(transport);
	return drv_intel_wifi_trans_gen2_enable_firmware_interrupts(transport);
}

/* Disables every cause. */
static int
iwifi_gen2_disable_interrupts(
	struct intel_wifi_trans *trans)
{
	return drv_intel_wifi_trans_gen2_disable_interrupts(iwifi_gen2_impl(trans));
}

/*
 * Claims the pending causes and describes them in the shared form.
 *
 * The receive ring of this generation starts only once the firmware set up
 * its receive hardware, which it reports with the hardware-ALIVE cause; the
 * claim activates the ring at that cause, before any receive is attempted.
 */
static int
iwifi_gen2_interrupt_claim(
	struct intel_wifi_trans *trans,
	struct intel_wifi_trans_causes *causes)
{
	struct intel_wifi_transport *transport;
	struct intel_wifi_transport_causes claimed;
	int result;

	/* Refuses a missing description. */
	transport = iwifi_gen2_impl(trans);
	if (causes == NULL)
		return INTEL_WIFI_TRANSPORT_INVALID;

	/* Claims the causes. */
	kern_memset(&claimed, 0, sizeof(claimed));
	result = drv_intel_wifi_trans_gen2_interrupt_claim(transport, &claimed);
	if (result != INTEL_WIFI_TRANSPORT_OK)
		return result;

	/* Describes them. */
	kern_memset(causes, 0, sizeof(*causes));
	causes->rx = claimed.queue_causes;
	causes->event = claimed.hardware;
	causes->raw[0] = claimed.raw_queue_causes;
	causes->raw[1] = claimed.raw_hardware;
	if ((claimed.hardware & INTEL_WIFI_TRANSPORT_EVENT_CAUSE_ALIVE) != 0U)
		causes->alive = 1U;
	if ((claimed.queue_causes & INTEL_WIFI_TRANSPORT_QUEUE_CAUSE_FAULT) != 0U ||
	    (claimed.hardware & iwifi_fatal_event_causes(transport)) != 0U) {
		causes->fatal = 1U;
	}

	/* Starts the receive ring at the firmware's ALIVE, once. */
	if (causes->fatal == 0U &&
	    causes->alive != 0U &&
	    !transport->rx_active) {
		result = drv_intel_wifi_trans_gen2_activate_rx(transport);
		if (result != INTEL_WIFI_TRANSPORT_OK)
			return result;
	}

	/* Succeeded: *causes describes the claimed interrupt. */
	return INTEL_WIFI_TRANSPORT_OK;
}

/* Lets the vector fire again. */
static int
iwifi_gen2_interrupt_rearm(
	struct intel_wifi_trans *trans)
{
	return drv_intel_wifi_trans_gen2_interrupt_rearm(iwifi_gen2_impl(trans));
}

/*
 * Copies the next received packet and hands its buffer back.
 *
 * A buffer of this generation holds one packet: a 32-bit little-endian word
 * whose low 14 bits are the length of what follows, then that many bytes.
 * The vector is rearmed whether or not a packet arrived.  A packet that does
 * not fit is dropped (FULL) after its buffer was handed back.
 */
static int
iwifi_gen2_rx_next_packet(
	struct intel_wifi_trans *trans,
	uint8_t *bytes,
	size_t capacity,
	size_t *length)
{
	struct intel_wifi_transport *transport;
	struct intel_wifi_transport_rx_completion completion;
	const uint8_t *buffer;
	uint64_t device_address;
	uint32_t frame_length;
	size_t buffer_size;
	size_t total_length;
	int replenish_result;
	int rearm_result;
	int result;
	int fits;

	/* Refuses missing outputs. */
	transport = iwifi_gen2_impl(trans);
	if (bytes == NULL || capacity == 0U || length == NULL)
		return INTEL_WIFI_TRANSPORT_INVALID;
	*length = 0U;

	/* Takes the next completion of an active receive ring. */
	kern_memset(&completion, 0, sizeof(completion));
	result = INTEL_WIFI_TRANSPORT_STALE;
	if (transport->rx_active)
		result = drv_intel_wifi_trans_gen2_rx_next(transport, &completion);

	/* Nothing arrived, or the ring failed: rearms and reports it. */
	if (result != INTEL_WIFI_TRANSPORT_OK) {
		rearm_result = drv_intel_wifi_trans_gen2_interrupt_rearm(transport);
		if (rearm_result != INTEL_WIFI_TRANSPORT_OK)
			return rearm_result;
		return result;
	}

	/* Finds the buffer the completion names. */
	if (transport->ops->rx_buffer == NULL)
		return INTEL_WIFI_TRANSPORT_IO;
	result = transport->ops->rx_buffer(transport->argument,
					   completion.buffer_id, &buffer,
					   &buffer_size, &device_address);
	if (result != 0)
		return INTEL_WIFI_TRANSPORT_IO;

	/* Reads the length the buffer starts with. */
	frame_length = 0U;
	if (buffer_size >= 4U) {
		frame_length = ((uint32_t)buffer[0] |
				((uint32_t)buffer[1] << 8) |
				((uint32_t)buffer[2] << 16) |
				((uint32_t)buffer[3] << 24)) &
			       0x3fffU;
	}

	/* Copies a packet that fits the buffer and the caller's room. */
	total_length = (size_t)frame_length + 4U;
	fits = 0;
	if (frame_length >= 4U &&
	    total_length <= buffer_size &&
	    total_length <= capacity) {
		kern_memcpy(bytes, buffer, total_length);
		fits = 1;
	}

	/* Hands the buffer back and rearms the vector. */
	replenish_result = drv_intel_wifi_trans_gen2_rx_replenish(
		transport, device_address);
	rearm_result = drv_intel_wifi_trans_gen2_interrupt_rearm(transport);
	if (replenish_result != INTEL_WIFI_TRANSPORT_OK ||
	    rearm_result != INTEL_WIFI_TRANSPORT_OK) {
		return INTEL_WIFI_TRANSPORT_IO;
	}

	/* Reports a packet that did not fit. */
	if (!fits)
		return INTEL_WIFI_TRANSPORT_FULL;

	/* Succeeded: bytes holds the packet. */
	*length = total_length;
	return INTEL_WIFI_TRANSPORT_OK;
}

/* Tells whether the command ring takes a new transaction. */
static int
iwifi_gen2_command_ring_ready(
	const struct intel_wifi_trans *trans)
{
	const struct intel_wifi_transport *transport;

	/* Set up, with nothing prepared and no reset cleanup owed. */
	transport = iwifi_gen2_impl_const(trans);
	if (!transport->rings_initialized ||
	    transport->command_prepared ||
	    transport->command_reset_required) {
		return 0;
	}
	return 1;
}

/* Prepares a command inline in its slot, or through the external buffer. */
static int
iwifi_gen2_command_prepare(
	struct intel_wifi_trans *trans,
	const struct intel_wifi_command_id *command,
	const void *payload,
	size_t payload_length,
	struct intel_wifi_ring_token *token)
{
	struct intel_wifi_transport *transport;

	/* A payload that fits the slot stays inline. */
	transport = iwifi_gen2_impl(trans);
	if (payload_length <= INTEL_WIFI_TRANSPORT_COMMAND_INLINE_PAYLOAD_MAX) {
		return drv_intel_wifi_trans_gen2_command_prepare_inline(
			transport, command, payload, payload_length, token);
	}

	/* A longer one goes through the external buffer. */
	return drv_intel_wifi_trans_gen2_command_prepare_external(
		transport, command, payload, payload_length, token);
}

/* Rings the doorbell of the prepared command. */
static int
iwifi_gen2_command_publish(
	struct intel_wifi_trans *trans,
	const struct intel_wifi_ring_token *token)
{
	return drv_intel_wifi_trans_gen2_command_publish(iwifi_gen2_impl(trans), token);
}

/* Gives back the prepared command. */
static int
iwifi_gen2_command_abort_prepared(
	struct intel_wifi_trans *trans,
	const struct intel_wifi_ring_token *token)
{
	return drv_intel_wifi_trans_gen2_command_abort_prepared(iwifi_gen2_impl(trans), token);
}

/* Retires the oldest command. */
static int
iwifi_gen2_command_complete(
	struct intel_wifi_trans *trans,
	const struct intel_wifi_ring_token *token)
{
	return drv_intel_wifi_trans_gen2_command_complete(iwifi_gen2_impl(trans), token);
}

/* Counts the commands on the ring. */
static size_t
iwifi_gen2_command_pending_count(
	const struct intel_wifi_trans *trans)
{
	return drv_intel_wifi_trans_gen2_command_pending_count(iwifi_gen2_impl_const(trans));
}

/* Names the oldest command on the ring. */
static int
iwifi_gen2_command_oldest(
	const struct intel_wifi_trans *trans,
	struct intel_wifi_ring_token *token)
{
	return drv_intel_wifi_trans_gen2_command_oldest(iwifi_gen2_impl_const(trans), token);
}

/* Empties the command ring after a device reset. */
static int
iwifi_gen2_command_after_device_reset(
	struct intel_wifi_trans *trans)
{
	return drv_intel_wifi_trans_gen2_command_after_device_reset(iwifi_gen2_impl(trans));
}

/* Takes the note that a reset cleaned the command ring. */
static int
iwifi_gen2_command_reset_take(
	struct intel_wifi_trans *trans)
{
	struct intel_wifi_transport *transport;

	/* Requires an empty, clean ring whose reset completed. */
	transport = iwifi_gen2_impl(trans);
	if (drv_intel_wifi_trans_gen2_command_pending_count(transport) != 0U ||
	    transport->command_prepared ||
	    transport->command_reset_required ||
	    !transport->command_reset_completed) {
		return INTEL_WIFI_TRANSPORT_FAILED;
	}

	/* Forgets the completed reset. */
	transport->command_reset_completed = 0U;
	return INTEL_WIFI_TRANSPORT_OK;
}

/* Stops touching the device. */
static int
iwifi_gen2_quiesce(
	struct intel_wifi_trans *trans)
{
	return drv_intel_wifi_trans_gen2_quiesce(iwifi_gen2_impl(trans));
}

/* The table of this generation. */
static const struct intel_wifi_trans_ops iwifi_gen2_trans_ops = {
	iwifi_gen2_enable_interrupts,
	iwifi_gen2_disable_interrupts,
	iwifi_gen2_interrupt_claim,
	iwifi_gen2_interrupt_rearm,
	iwifi_gen2_rx_next_packet,
	iwifi_gen2_command_ring_ready,
	iwifi_gen2_command_prepare,
	iwifi_gen2_command_publish,
	iwifi_gen2_command_abort_prepared,
	iwifi_gen2_command_complete,
	iwifi_gen2_command_pending_count,
	iwifi_gen2_command_oldest,
	iwifi_gen2_command_after_device_reset,
	iwifi_gen2_command_reset_take,
	iwifi_gen2_quiesce
};

/*
 * Makes trans the generation-independent face of transport.
 */
void
drv_intel_wifi_trans_gen2_bind(
	struct intel_wifi_trans *trans,
	struct intel_wifi_transport *transport,
	const struct intel_wifi_device *device)
{
	/* Refuses missing objects. */
	if (trans == NULL || transport == NULL)
		return;

	/* Points at this generation's table and transport. */
	kern_memset(trans, 0, sizeof(*trans));
	trans->ops = &iwifi_gen2_trans_ops;
	trans->impl = transport;
	trans->device = device;
}

/*
 * The AX210 generation's transport behind trans, NULL for another generation.
 */
struct intel_wifi_transport *
drv_intel_wifi_trans_gen2_of(
	struct intel_wifi_trans *trans)
{
	/* Only a transport bound to this generation's table. */
	if (trans == NULL || trans->ops != &iwifi_gen2_trans_ops)
		return NULL;
	return trans->impl;
}

/*
 * The same for a read-only trans.
 */
const struct intel_wifi_transport *
drv_intel_wifi_trans_gen2_of_const(
	const struct intel_wifi_trans *trans)
{
	/* Only a transport bound to this generation's table. */
	if (trans == NULL || trans->ops != &iwifi_gen2_trans_ops)
		return NULL;
	return trans->impl;
}

/*
 * Waits for the end of a reset on the BZ register set.
 *
 * Polls the event-cause register for RESET_DONE every 1000 us until
 * timeout_us has passed on the clock, acknowledges the cause by writing its
 * bit back, and reports the reset state the device reached: bits 5:4 of the
 * IPC state register on the Sc family, the driver's own reset (SW_READY) on
 * the Bz family.  Touches only registers, so it runs in every transport state.
 *
 * Procedure referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/rx.c
 * (iwl_trans_pcie_handle_reset_interrupt, the reset-done cause and the IPC
 * state read) and iwl-csr.h (CSR_IPC_STATE, CSR_IPC_STATE_RESET).
 */
int
drv_intel_wifi_trans_gen2_wait_reset_done(
	struct intel_wifi_transport *transport,
	uint32_t timeout_us,
	uint8_t *ipc_reset_state)
{
	uint64_t start;
	uint64_t deadline;
	uint64_t previous;
	uint64_t current;
	uint32_t cause = 0U;
	uint32_t ipc;
	uint32_t iteration;
	int valid;
	int result;

	/* Refuses a missing output; the state is "no reset" until a reset. */
	if (ipc_reset_state == NULL)
		return INTEL_WIFI_TRANSPORT_INVALID;
	*ipc_reset_state = INTEL_WIFI_TRANSPORT_IPC_RESET_NONE;

	/* Refuses an uninitialized transport. */
	valid = iwifi_transport_valid(transport);
	if (!valid)
		return INTEL_WIFI_TRANSPORT_INVALID;

	/* Touches nothing on another register set. */
	if (!iwifi_is_bz(transport))
		return INTEL_WIFI_TRANSPORT_UNSUPPORTED;

	/* Creates a checked absolute deadline. */
	result = transport->ops->clock_us(transport->argument, &start);
	if (result != 0)
		return INTEL_WIFI_TRANSPORT_CLOCK;
	if (start > UINT64_MAX - timeout_us)
		return INTEL_WIFI_TRANSPORT_CLOCK;
	deadline = start + timeout_us;

	/* Polls with independent elapsed-time and iteration bounds. */
	previous = start;
	for (iteration = 0U;
	     iteration < timeout_us / IWIFI_RESET_DONE_POLL_US + 2U;
	     iteration++) {
		/* Reads the pending event causes. */
		result = iwifi_csr_read(transport, IWIFI_CSR_MSIX_EVENT_CAUSES,
				       &cause);
		if (result != INTEL_WIFI_TRANSPORT_OK)
			return result;

		/* Sees the end of the reset. */
		if ((cause & INTEL_WIFI_TRANSPORT_EVENT_CAUSE_RESET_DONE) != 0U)
			break;

		/* Waits one poll interval. */
		result = transport->ops->delay_us(transport->argument,
						  IWIFI_RESET_DONE_POLL_US);
		if (result != 0)
			return INTEL_WIFI_TRANSPORT_IO;

		/* Refuses a clock that went backwards or did not advance. */
		result = transport->ops->clock_us(transport->argument,
						  &current);
		if (result != 0)
			return INTEL_WIFI_TRANSPORT_CLOCK;
		if (current <= previous)
			return INTEL_WIFI_TRANSPORT_CLOCK;
		previous = current;

		/* The deadline passed. */
		if (current >= deadline)
			return INTEL_WIFI_TRANSPORT_TIMEOUT;
	}

	/* The iteration bound ran out. */
	if ((cause & INTEL_WIFI_TRANSPORT_EVENT_CAUSE_RESET_DONE) == 0U)
		return INTEL_WIFI_TRANSPORT_TIMEOUT;

	/* Acknowledges the cause by writing its bit back. */
	result = iwifi_csr_write(transport, IWIFI_CSR_MSIX_EVENT_CAUSES,
				 INTEL_WIFI_TRANSPORT_EVENT_CAUSE_RESET_DONE);
	if (result != INTEL_WIFI_TRANSPORT_OK)
		return result;

	/* The Bz family has no IPC state: its reset is the driver's own. */
	if (transport->profile.family != INTEL_WIFI_FAMILY_SC) {
		*ipc_reset_state = INTEL_WIFI_TRANSPORT_IPC_RESET_SW_READY;
		return INTEL_WIFI_TRANSPORT_OK;
	}

	/* The Sc family reports the state in bits 5:4 of its IPC register. */
	result = iwifi_csr_read(transport, INTEL_WIFI_TRANSPORT_CSR_IPC_STATE,
				&ipc);
	if (result != INTEL_WIFI_TRANSPORT_OK)
		return result;

	/* Succeeded: reports the state the device reached. */
	*ipc_reset_state = (uint8_t)((ipc & INTEL_WIFI_TRANSPORT_IPC_RESET_MASK) >>
				     INTEL_WIFI_TRANSPORT_IPC_RESET_SHIFT);
	return INTEL_WIFI_TRANSPORT_OK;
}

/*
 * Runs the reset handshake of the BZ register set.
 *
 * Asks the device to finish its reset, waits for RESET_DONE, and takes the
 * driver's own reset and a reset the Bluetooth side led as done.
 *
 * Procedure referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/trans-gen2.c
 * (_iwl_trans_pcie_fw_reset_handshake) and pcie/gen1_2/rx.c
 * (iwl_trans_pcie_handle_reset_interrupt, the states taken as done).
 */
int
drv_intel_wifi_trans_gen2_reset_handshake(
	struct intel_wifi_transport *transport,
	uint32_t timeout_us)
{
	uint8_t state;
	int valid;
	int result;

	/* Refuses an uninitialized transport. */
	valid = iwifi_transport_valid(transport);
	if (!valid)
		return INTEL_WIFI_TRANSPORT_INVALID;

	/* Writes nothing on another register set. */
	if (!iwifi_is_bz(transport))
		return INTEL_WIFI_TRANSPORT_UNSUPPORTED;

	/* Asks the device to finish its reset. */
	result = iwifi_csr_write(transport, IWIFI_CSR_DOORBELL_VECTOR,
				 IWIFI_DOORBELL_RESET_HANDSHAKE);
	if (result != INTEL_WIFI_TRANSPORT_OK)
		return result;

	/* Waits for the end of the reset. */
	result = drv_intel_wifi_trans_gen2_wait_reset_done(transport,
							    timeout_us, &state);
	if (result != INTEL_WIFI_TRANSPORT_OK)
		return result;

	/* Takes the driver's reset and the Bluetooth side's as done. */
	if (state == INTEL_WIFI_TRANSPORT_IPC_RESET_SW_READY ||
	    state == INTEL_WIFI_TRANSPORT_IPC_RESET_TOP_FOLLOWER) {
		return INTEL_WIFI_TRANSPORT_OK;
	}

	/* Any other state is no completed reset. */
	return INTEL_WIFI_TRANSPORT_TIMEOUT;
}

/*
 * Reports whether the firmware asks for a TOP reset.
 *
 * Only the Sc family keeps the request, in bit 6 of the IPC state register.
 *
 * Value referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/rx.c
 * (iwl_pcie_irq_handle_error, the TOP reset request) and iwl-csr.h
 * (CSR_IPC_STATE_TOP_RESET_REQ).
 */
int
drv_intel_wifi_trans_gen2_top_reset_requested(
	struct intel_wifi_transport *transport,
	int *requested)
{
	uint32_t ipc;
	int valid;
	int result;

	/* Refuses a missing output; no request is reported after an error. */
	if (requested == NULL)
		return INTEL_WIFI_TRANSPORT_INVALID;
	*requested = 0;

	/* Refuses an uninitialized transport. */
	valid = iwifi_transport_valid(transport);
	if (!valid)
		return INTEL_WIFI_TRANSPORT_INVALID;

	/* Touches nothing on another register set. */
	if (!iwifi_is_bz(transport))
		return INTEL_WIFI_TRANSPORT_UNSUPPORTED;

	/* The Bz family never asks. */
	if (transport->profile.family != INTEL_WIFI_FAMILY_SC)
		return INTEL_WIFI_TRANSPORT_OK;

	/* Reads the IPC state of the Sc family. */
	result = iwifi_csr_read(transport, INTEL_WIFI_TRANSPORT_CSR_IPC_STATE,
				&ipc);
	if (result != INTEL_WIFI_TRANSPORT_OK)
		return result;

	/* Succeeded: reports bit 6. */
	if ((ipc & INTEL_WIFI_TRANSPORT_IPC_TOP_RESET_REQUEST) != 0U)
		*requested = 1;
	return INTEL_WIFI_TRANSPORT_OK;
}

/*
 * Decodes one receive completion descriptor of the BZ register set: the
 * little-endian buffer id at byte 0 and the flags at byte 2.
 *
 * Value referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/internal.h
 * (struct iwl_rx_completion_desc_bz).
 */
int
drv_intel_wifi_rx_completion_descriptor_decode_bz(
	const uint8_t input[4],
	uint16_t *buffer_id,
	uint8_t *flags)
{
	/* Refuses missing arguments. */
	if (input == NULL || buffer_id == NULL || flags == NULL)
		return INTEL_WIFI_TRANSPORT_INVALID;

	/* Succeeded: reads the id and the flags. */
	*buffer_id = iwifi_get_le16(input);
	*flags = input[2];
	return INTEL_WIFI_TRANSPORT_OK;
}
