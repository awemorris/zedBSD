/* -*- mode: c; tab-width: 8; indent-tabs-mode: t; c-basic-offset: 8 -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi private Gen3 transport contract.
 */

#ifndef KERN_DRIVERS_INTEL_WIFI_TRANS_GEN2_H
#define KERN_DRIVERS_INTEL_WIFI_TRANS_GEN2_H

#include "intel-wifi-internal.h"
#include "intel-wifi-mmio.h"
#include "intel-wifi-trans.h"

#include <stddef.h>
#include <stdint.h>

/*
 * The command slots and receive descriptors shared with the boot code.
 *
 * A command slot of 324 bytes holds the 8-byte wide header and up to 316
 * payload bytes inline; a longer command uses the one 4 KiB external buffer,
 * which holds the header and up to 4088 payload bytes.  The receive ring has
 * 512 descriptors.  The slot sizes are zedBSD's.
 *
 * Values referenced: Linux v6.17 drivers/net/wireless/intel/iwlwifi/iwl-fh.h
 * (the 16-byte receive transfer descriptor and 32-byte completion
 * descriptor).
 */
#define INTEL_WIFI_TRANSPORT_COMMAND_SLOT_SIZE 324U
#define INTEL_WIFI_TRANSPORT_COMMAND_INLINE_PAYLOAD_MAX 316U
#define INTEL_WIFI_TRANSPORT_COMMAND_EXTERNAL_SIZE 4096U
#define INTEL_WIFI_TRANSPORT_COMMAND_EXTERNAL_PAYLOAD_MAX 4088U
#define INTEL_WIFI_TRANSPORT_RX_DESCRIPTOR_COUNT 512U
#define INTEL_WIFI_TRANSPORT_RX_DESCRIPTOR_SIZE 16U
#define INTEL_WIFI_TRANSPORT_RX_COMPLETION_SIZE 32U

/*
 * The receive completion descriptor of the BZ register set: 4 bytes, the
 * buffer id as a little-endian 16-bit word at byte 0 and the flags at byte 2
 * (bit 0: fragmented).  The ring keeps its 512 descriptors, so the ring is
 * INTEL_WIFI_TRANSPORT_RX_DESCRIPTOR_COUNT x 4 = 2048 bytes.
 *
 * Value referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/internal.h (struct
 * iwl_rx_completion_desc_bz).
 */
#define INTEL_WIFI_TRANSPORT_RX_COMPLETION_SIZE_BZ 4U

/*
 * The MSI-X causes that the boot and runtime code test for themselves.
 *
 * ALIVE is bit 0 of the event-cause register; the firmware faults are bits 5
 * and 25 and the hardware fault bit 29 of the same register; the DMA engine
 * fault is bit 21 of the queue-cause register.  A command that fails while one
 * of the fatal causes is pending makes the driver read the firmware error
 * tables (intel-wifi.c).
 *
 * Values referenced: Linux v6.17 drivers/net/wireless/intel/iwlwifi/iwl-csr.h
 * (enum msix_hw_int_causes and enum msix_fh_int_causes).
 */
#define INTEL_WIFI_TRANSPORT_EVENT_CAUSE_ALIVE 0x00000001U
#define INTEL_WIFI_TRANSPORT_QUEUE_CAUSE_FAULT 0x00200000U
#define INTEL_WIFI_TRANSPORT_EVENT_CAUSE_FIRMWARE_FAULT_V2 0x00000020U
#define INTEL_WIFI_TRANSPORT_EVENT_CAUSE_FIRMWARE_FAULT 0x02000000U
#define INTEL_WIFI_TRANSPORT_EVENT_CAUSE_HARDWARE_FAULT 0x20000000U
#define INTEL_WIFI_TRANSPORT_EVENT_FATAL_CAUSES                               \
	(INTEL_WIFI_TRANSPORT_EVENT_CAUSE_FIRMWARE_FAULT_V2 |                 \
	 INTEL_WIFI_TRANSPORT_EVENT_CAUSE_FIRMWARE_FAULT |                    \
	 INTEL_WIFI_TRANSPORT_EVENT_CAUSE_HARDWARE_FAULT)

/*
 * The event causes of the BZ register set.
 *
 * RESET_DONE (bit 2) reports the end of a reset handshake or of a TOP reset;
 * it is mapped to vector 0 like the other causes but stays masked: the
 * driver waits for it only by polling with the interrupts disabled.
 * TOP_FATAL (bit 3) reports a fault of the shared TOP block; it is routed
 * and unmasked on the BZ set.  The fatal causes of the BZ set are the
 * firmware fault of bit 5, the hardware fault of bit 29 and TOP_FATAL; bit
 * 25 is not a fault cause there.  The AX210 set keeps
 * INTEL_WIFI_TRANSPORT_EVENT_FATAL_CAUSES and its routing.
 *
 * Values referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/iwl-csr.h (enum msix_hw_int_causes),
 * pcie/gen1_2/rx.c (the firmware error read from bit 5 only on the Bz
 * family) and pcie/gen1_2/trans.c (causes_list_common and causes_list_bz).
 */
#define INTEL_WIFI_TRANSPORT_EVENT_CAUSE_RESET_DONE 0x00000004U
#define INTEL_WIFI_TRANSPORT_EVENT_CAUSE_TOP_FATAL 0x00000008U
#define INTEL_WIFI_TRANSPORT_EVENT_FATAL_CAUSES_BZ                            \
	(INTEL_WIFI_TRANSPORT_EVENT_CAUSE_FIRMWARE_FAULT_V2 |                 \
	 INTEL_WIFI_TRANSPORT_EVENT_CAUSE_HARDWARE_FAULT |                    \
	 INTEL_WIFI_TRANSPORT_EVENT_CAUSE_TOP_FATAL)

/*
 * The IPC state register of the Sc family (CSR 0x110).
 *
 * Bits 5:4 are the reset state the device reached: NONE (0), SW_READY (1,
 * the driver's reset is done), TOP_READY (2, a TOP reset is done) and
 * TOP_FOLLOWER (3, a TOP reset led by the Bluetooth side).  Bit 6 is set
 * when the firmware asks for a TOP reset.
 *
 * Values referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/iwl-csr.h (CSR_IPC_STATE,
 * CSR_IPC_STATE_RESET, CSR_IPC_STATE_RESET_NONE, _SW_READY, _TOP_READY,
 * _TOP_FOLLOWER and CSR_IPC_STATE_TOP_RESET_REQ).
 */
#define INTEL_WIFI_TRANSPORT_CSR_IPC_STATE 0x110U
#define INTEL_WIFI_TRANSPORT_IPC_RESET_MASK 0x30U
#define INTEL_WIFI_TRANSPORT_IPC_RESET_SHIFT 4U
#define INTEL_WIFI_TRANSPORT_IPC_RESET_NONE 0U
#define INTEL_WIFI_TRANSPORT_IPC_RESET_SW_READY 1U
#define INTEL_WIFI_TRANSPORT_IPC_RESET_TOP_READY 2U
#define INTEL_WIFI_TRANSPORT_IPC_RESET_TOP_FOLLOWER 3U
#define INTEL_WIFI_TRANSPORT_IPC_TOP_RESET_REQUEST 0x40U

/* The results of the transport: the numbers every transport generation uses. */
enum intel_wifi_transport_result {
	INTEL_WIFI_TRANSPORT_OK = INTEL_WIFI_TRANS_OK,
	INTEL_WIFI_TRANSPORT_INVALID = INTEL_WIFI_TRANS_INVALID,
	INTEL_WIFI_TRANSPORT_IO = INTEL_WIFI_TRANS_IO,
	INTEL_WIFI_TRANSPORT_ORDER = INTEL_WIFI_TRANS_ORDER,
	INTEL_WIFI_TRANSPORT_FULL = INTEL_WIFI_TRANS_FULL,
	INTEL_WIFI_TRANSPORT_STALE = INTEL_WIFI_TRANS_STALE,
	INTEL_WIFI_TRANSPORT_TIMEOUT = INTEL_WIFI_TRANS_TIMEOUT,
	INTEL_WIFI_TRANSPORT_CLOCK = INTEL_WIFI_TRANS_CLOCK,
	INTEL_WIFI_TRANSPORT_FAILED = INTEL_WIFI_TRANS_FAILED,
	INTEL_WIFI_TRANSPORT_AMBIGUOUS = INTEL_WIFI_TRANS_AMBIGUOUS,
	INTEL_WIFI_TRANSPORT_UNSUPPORTED = INTEL_WIFI_TRANS_UNSUPPORTED
};

/* The DMA objects the transport asks the controller to synchronize. */
enum intel_wifi_transport_dma_region {
	INTEL_WIFI_TRANSPORT_DMA_COMMAND_TFD = 1,
	INTEL_WIFI_TRANSPORT_DMA_COMMAND_BYTE_COUNT = 2,
	INTEL_WIFI_TRANSPORT_DMA_COMMAND_SLOTS = 3,
	INTEL_WIFI_TRANSPORT_DMA_RX_TRANSFER = 4,
	INTEL_WIFI_TRANSPORT_DMA_RX_COMPLETION = 5,
	INTEL_WIFI_TRANSPORT_DMA_RX_STATUS = 6,
	INTEL_WIFI_TRANSPORT_DMA_COMMAND_EXTERNAL = 7
};

/*
 * The direction of a synchronization: before the device reads, before it
 * writes, and after it wrote.
 */
enum intel_wifi_transport_dma_direction {
	INTEL_WIFI_TRANSPORT_DMA_PREWRITE = 1,
	INTEL_WIFI_TRANSPORT_DMA_PREREAD = 2,
	INTEL_WIFI_TRANSPORT_DMA_POSTREAD = 3
};

/* The bounded waits the transport reports to a tracer. */
enum intel_wifi_transport_wait {
	INTEL_WIFI_TRANSPORT_WAIT_RX_IDLE = 1
};

/*
 * What the transport needs from the PCI controller: register and periphery
 * access, NIC ownership, DMA synchronization, time, an optional tracer, and
 * the receive buffers.
 *
 * rx_buffer describes receive buffer buffer_id (its host bytes, its size and
 * its device address) after ordering the reads of what the device wrote into
 * it; it fails for a buffer the controller does not hold.
 */
struct intel_wifi_transport_ops {
	int (*csr_read32)(void *argument, uint32_t offset, uint32_t *value);
	int (*csr_write32)(void *argument, uint32_t offset, uint32_t value);
	int (*csr_write8)(void *argument, uint32_t offset, uint8_t value);
	int (*wake_hold)(void *argument);
	int (*wake_release)(void *argument);
	int (*prph_read32)(void *argument, uint32_t address, uint32_t *value);
	int (*prph_write32)(void *argument, uint32_t address, uint32_t value);
	int (*dma_sync)(void *argument,
			enum intel_wifi_transport_dma_region region,
			size_t offset, size_t length,
			enum intel_wifi_transport_dma_direction direction);
	int (*delay_us)(void *argument, uint32_t duration_us);
	int (*clock_us)(void *argument, uint64_t *time_us);
	void (*trace_deadline)(void *argument,
			       enum intel_wifi_transport_wait wait,
			       uint64_t start_us, uint64_t deadline_us);
	int (*rx_buffer)(void *argument, uint16_t buffer_id,
			 const uint8_t **bytes, size_t *size,
			 uint64_t *device_address);
};

/*
 * The controller-allocated ring memory: each object's host address and size,
 * and the device addresses of the command slots and the external buffer.
 */
struct intel_wifi_transport_ring_memory {
	uint8_t *command_tfd;
	size_t command_tfd_size;
	uint8_t *command_byte_count;
	size_t command_byte_count_size;
	uint8_t *command_slots;
	size_t command_slots_size;
	uint64_t command_slots_device_address;
	uint8_t *command_external;
	size_t command_external_size;
	uint64_t command_external_device_address;
	uint8_t *rx_transfer;
	size_t rx_transfer_size;
	uint8_t *rx_completion;
	size_t rx_completion_size;
	uint8_t *rx_status;
	size_t rx_status_size;
};

/*
 * One claimed interrupt: the admitted queue and event causes, and the raw
 * causes that were acknowledged.
 */
struct intel_wifi_transport_causes {
	uint32_t queue_causes;
	uint32_t hardware;
	uint32_t raw_queue_causes;
	uint32_t raw_hardware;
};

/*
 * One received completion: its ring index, the buffer it filled, and its
 * flags.
 */
struct intel_wifi_transport_rx_completion {
	uint16_t completion_index;
	uint16_t buffer_id;
	uint8_t flags;
};

/*
 * One firmware epoch's transport: the command ring, the receive rings, the
 * MSI-X routing, and the ownership state of each.
 */
struct intel_wifi_transport {
	const struct intel_wifi_transport_ops *ops;
	void *argument;
	struct intel_wifi_mmio_profile profile;
	struct intel_wifi_transport_ring_memory memory;
	struct intel_wifi_ring command_ring;
	struct intel_wifi_ring_token command_prepared_token;
	struct intel_wifi_ring_token command_external_token;
	uint32_t enabled_queue_causes;
	uint32_t enabled_event_causes;

	/* Counts published commands modulo 65536; reset starts at zero. */
	uint16_t command_write_sequence;
	uint16_t rx_head;
	uint16_t rx_tail;
	uint16_t rx_pending_buffer;
	uint16_t rx_pending_index;
	uint16_t rx_last_credit;
	uint8_t rx_published[INTEL_WIFI_TRANSPORT_RX_DESCRIPTOR_COUNT / 8U];
	uint8_t msix_configured;
	uint8_t rings_initialized;
	uint8_t interrupts_enabled;
	uint8_t firmware_load_mode;
	uint8_t command_prepared;
	uint8_t command_external_active;
	uint8_t command_reset_required;
	uint8_t command_reset_completed;
	uint8_t rx_active;
	uint8_t rx_pending;
	uint8_t quiesced;
	uint8_t failed;
	uint8_t rx_dma_idle;
};

/*
 * Binds a transport to its controller, its MMIO profile and its ring memory.
 *
 * The transport chooses by profile->register_set: the completion size (32
 * bytes on the AX210 set, 4 on the BZ set; the ring memory must hold
 * INTEL_WIFI_TRANSPORT_RX_DESCRIPTOR_COUNT completions of that size), the
 * receive doorbell (AX210: CSR 0x1c80; BZ: CSR 0x460 with index | ((queue +
 * 512) << 16)), the fatal causes and the routing.  It accepts what the MMIO
 * layer accepts (radio GF, HR1 or HR2 on the AX210 set; GF, FM, WH, HR1 or
 * HR2 on the BZ set), except the radio INTEL_WIFI_ANY: the radio must be
 * bound before.
 */
int drv_intel_wifi_trans_gen2_init(
	struct intel_wifi_transport *transport,
	const struct intel_wifi_transport_ops *ops, void *argument,
	const struct intel_wifi_mmio_profile *profile,
	const struct intel_wifi_transport_ring_memory *memory);
int drv_intel_wifi_trans_gen2_configure_msix(
	struct intel_wifi_transport *transport);
int drv_intel_wifi_trans_gen2_initialize_rings(
	struct intel_wifi_transport *transport);
int drv_intel_wifi_trans_gen2_enable_firmware_interrupts(
	struct intel_wifi_transport *transport);
int drv_intel_wifi_trans_gen2_enable_runtime_interrupts(
	struct intel_wifi_transport *transport);
int drv_intel_wifi_trans_gen2_disable_interrupts(
	struct intel_wifi_transport *transport);
int drv_intel_wifi_trans_gen2_interrupt_claim(
	struct intel_wifi_transport *transport,
	struct intel_wifi_transport_causes *causes);
int drv_intel_wifi_trans_gen2_interrupt_rearm(
	struct intel_wifi_transport *transport);
int drv_intel_wifi_trans_gen2_publish_rx_descriptor(
	struct intel_wifi_transport *transport, uint16_t index,
	uint64_t device_address);
/*
 * Call only after the Gen3 hardware-ALIVE cause says firmware configured RFH.
 */
int drv_intel_wifi_trans_gen2_activate_rx(
	struct intel_wifi_transport *transport);
int drv_intel_wifi_trans_gen2_rx_refresh(
	struct intel_wifi_transport *transport);
int drv_intel_wifi_trans_gen2_rx_next(
	struct intel_wifi_transport *transport,
	struct intel_wifi_transport_rx_completion *completion);
int drv_intel_wifi_trans_gen2_rx_replenish(
	struct intel_wifi_transport *transport, uint64_t device_address);
int drv_intel_wifi_trans_gen2_command_prepare_inline(
	struct intel_wifi_transport *transport,
	const struct intel_wifi_command_id *command, const void *payload,
	size_t payload_length, struct intel_wifi_ring_token *token);
int drv_intel_wifi_trans_gen2_command_prepare_external(
	struct intel_wifi_transport *transport,
	const struct intel_wifi_command_id *command, const void *payload,
	size_t payload_length, struct intel_wifi_ring_token *token);
int drv_intel_wifi_trans_gen2_command_publish(
	struct intel_wifi_transport *transport,
	const struct intel_wifi_ring_token *token);
int drv_intel_wifi_trans_gen2_command_abort_prepared(
	struct intel_wifi_transport *transport,
	const struct intel_wifi_ring_token *token);
int drv_intel_wifi_trans_gen2_command_submit_inline(
	struct intel_wifi_transport *transport,
	const struct intel_wifi_command_id *command, const void *payload,
	size_t payload_length, struct intel_wifi_ring_token *token);
int drv_intel_wifi_trans_gen2_command_complete(
	struct intel_wifi_transport *transport,
	const struct intel_wifi_ring_token *token);
size_t drv_intel_wifi_trans_gen2_command_pending_count(
	const struct intel_wifi_transport *transport);
int drv_intel_wifi_trans_gen2_command_oldest(
	const struct intel_wifi_transport *transport,
	struct intel_wifi_ring_token *token);
int drv_intel_wifi_trans_gen2_command_after_device_reset(
	struct intel_wifi_transport *transport);
int drv_intel_wifi_trans_gen2_quiesce(struct intel_wifi_transport *transport);

/*
 * Makes trans the generation-independent face of transport, for device.
 * transport must outlive trans.
 */
void drv_intel_wifi_trans_gen2_bind(
	struct intel_wifi_trans *trans,
	struct intel_wifi_transport *transport,
	const struct intel_wifi_device *device);

/*
 * The AX210 generation's transport behind trans, for that generation's
 * coordinators; NULL when trans is of another generation.
 */
struct intel_wifi_transport *drv_intel_wifi_trans_gen2_of(
	struct intel_wifi_trans *trans);
const struct intel_wifi_transport *drv_intel_wifi_trans_gen2_of_const(
	const struct intel_wifi_trans *trans);

/*
 * Waits for the end of a reset on the BZ register set and reports the reset
 * state the device reached.
 *
 * Input: transport (must not be NULL, after drv_intel_wifi_trans_gen2_init());
 * timeout_us is the longest wait in microseconds; ipc_reset_state (must not
 * be NULL) receives an INTEL_WIFI_TRANSPORT_IPC_RESET_* value.
 * Output: polls the MSI-X event-cause register (CSR 0x2808) for RESET_DONE
 * (bit 2) every 1000 us up to timeout_us and acknowledges it by writing the
 * bit back.  OK when it was seen, with *ipc_reset_state = bits 5:4 of CSR
 * 0x110 read after it on family SC, or SW_READY on family BZ.  TIMEOUT with
 * *ipc_reset_state = NONE otherwise.
 * Preconditions: callable in every transport state after init, quiesced and
 * failed included, with the interrupts enabled or not; it accesses CSRs only
 * (no ring, no lock of the transport).  Where it is called is the callers'
 * rule.
 * Errors: INTEL_WIFI_TRANSPORT_INVALID for NULL arguments;
 * INTEL_WIFI_TRANSPORT_UNSUPPORTED for another register set (nothing
 * accessed); INTEL_WIFI_TRANSPORT_IO when a register access fails;
 * INTEL_WIFI_TRANSPORT_CLOCK when the clock cannot be read;
 * INTEL_WIFI_TRANSPORT_TIMEOUT as above.
 * Spec: Linux v7.3 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/rx.c (the
 * reset-done cause and the IPC state read) and iwl-csr.h (CSR_IPC_STATE).
 * Untrusted input: the register values are only masked; the wait is bounded
 * by timeout_us and the clock.
 */
int drv_intel_wifi_trans_gen2_wait_reset_done(
	struct intel_wifi_transport *transport, uint32_t timeout_us,
	uint8_t *ipc_reset_state);

/*
 * Runs the reset handshake of the BZ register set before the device is
 * stopped.
 *
 * Input: transport (must not be NULL, after drv_intel_wifi_trans_gen2_init());
 * timeout_us is the longest wait for RESET_DONE.
 * Output: writes 0x00000003 to the doorbell vector register (CSR 0x130), then
 * waits as drv_intel_wifi_trans_gen2_wait_reset_done().  OK when the state
 * reached is SW_READY or TOP_FOLLOWER (a reset led by the Bluetooth side is
 * taken as done); TIMEOUT otherwise (the caller logs and continues the stop).
 * Preconditions: as drv_intel_wifi_trans_gen2_wait_reset_done(); the callers
 * run it after quiesce and the interrupt drain and before
 * drv_intel_wifi_mmio_stop(), once per run that received ALIVE.
 * Errors: INTEL_WIFI_TRANSPORT_INVALID for a NULL transport;
 * INTEL_WIFI_TRANSPORT_UNSUPPORTED for another register set (nothing
 * written); INTEL_WIFI_TRANSPORT_IO, _CLOCK and
 * _TIMEOUT as drv_intel_wifi_trans_gen2_wait_reset_done().
 * Spec: Linux v7.3 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/trans-gen2.c
 * (_iwl_trans_pcie_fw_reset_handshake), pcie/gen1_2/rx.c (the states taken
 * as done), iwl-prph.h (UREG_DOORBELL_TO_ISR6_RESET_HANDSHAKE) and iwl-csr.h
 * (CSR_DOORBELL_VECTOR).
 * Untrusted input: as drv_intel_wifi_trans_gen2_wait_reset_done().
 */
int drv_intel_wifi_trans_gen2_reset_handshake(
	struct intel_wifi_transport *transport, uint32_t timeout_us);

/*
 * Reports whether the firmware asks for a TOP reset.
 *
 * Input: transport (must not be NULL, after drv_intel_wifi_trans_gen2_init());
 * requested (must not be NULL).
 * Output: OK with *requested = 1 when bit 6 of CSR 0x110 is set on family SC,
 * else 0; on family BZ *requested = 0 without a register access.  *requested
 * is 0 after any error.
 * Preconditions: as drv_intel_wifi_trans_gen2_wait_reset_done(); it is called
 * from the receive poll, with the interrupts enabled.
 * Errors: INTEL_WIFI_TRANSPORT_INVALID for NULL arguments;
 * INTEL_WIFI_TRANSPORT_UNSUPPORTED for another register set;
 * INTEL_WIFI_TRANSPORT_IO when the register read fails.
 * Spec: Linux v7.3 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/rx.c
 * (iwl_pcie_irq_handle_error, the TOP reset request).
 * Untrusted input: the register value is only masked.
 */
int drv_intel_wifi_trans_gen2_top_reset_requested(
	struct intel_wifi_transport *transport, int *requested);

/*
 * Decodes one receive completion descriptor of the BZ register set.
 *
 * Input: input is the 4-byte descriptor as the device wrote it (must not be
 * NULL); buffer_id and flags (must not be NULL) receive its fields.
 * Output: OK with *buffer_id = the little-endian 16-bit word at byte 0 and
 * *flags = byte 2.  The outputs are untouched on error.
 * Preconditions: none.  Pure.
 * Errors: INTEL_WIFI_TRANSPORT_INVALID for a NULL argument.
 * Spec: Linux v7.3 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/internal.h
 * (struct iwl_rx_completion_desc_bz).
 * Untrusted input: reads exactly 4 bytes; any content decodes, and the caller
 * checks the buffer id against the buffers it holds.
 */
int drv_intel_wifi_rx_completion_descriptor_decode_bz(const uint8_t input[4],
						       uint16_t *buffer_id,
						       uint8_t *flags);

#endif
