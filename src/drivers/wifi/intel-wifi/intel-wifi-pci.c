/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi PCI controller.
 *
 * Binds the PCI function, picks its row of the device table and the transport
 * the row names (the second generation of the AX211, with one image and its
 * PNVM, or the first generation of the 8265, with its initialization and
 * runtime images), runs the firmware epochs and connects the device to the
 * network interface and to the common WLAN layer.  The data ring refuses a
 * frame of WLAN_RADIO_TX_YIELD a few slots before it is full, so the frames
 * of senders that do not send again find room behind a busy TCP connection.
 * The scan trace switch below adds debug-level scan lines; it is off in the
 * product build.
 */

#include "intel-wifi-internal.h"
#include "intel-wifi-assoc.h"
#include "intel-wifi-assoc-legacy.h"
#include "intel-wifi-bss.h"
#include "intel-wifi-boot.h"
#include "intel-wifi-boot-split.h"
#include "intel-wifi-blockack.h"
#include "intel-wifi-caps.h"
#include "intel-wifi-cmdq.h"
#include "intel-wifi-devices.h"
#include "intel-wifi-key.h"
#include "intel-wifi-mmio.h"
#include "intel-wifi-pci-mmio.h"
#include "intel-wifi-ratectl.h"
#include "intel-wifi-ratefw.h"
#include "intel-wifi-ratetable.h"
#include "intel-wifi-rx.h"
#include "intel-wifi-runtime-start.h"
#include "intel-wifi-scan-session.h"
#include "intel-wifi-trans-gen1.h"
#include "intel-wifi-transport-backend.h"
#include "intel-wifi-tx-ring.h"

#include <drivers/wifi/intel-wifi/pci-intel-wifi.h>
#include <drivers/pci/pci.h>

#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/clock.h>
#include <drivers/kapi/lock.h>
#include <drivers/kapi/net/net-device.h>
#include <drivers/kapi/net/packet-buf.h>
#include <drivers/kapi/net/wlan.h>
#include <drivers/kapi/thread.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/kmem.h>
#include <drivers/kapi/device-io.h>
#include <drivers/kapi/net/wlan-link.h>

#include <uapi/errno.h>

#include <limits.h>
#include <stdint.h>

/*
 * The PCI configuration values the probe checks.
 *
 * The PCI identity itself comes from the device table.  The class code is
 * 0x0280 (other network controller) and the command register bits are memory
 * space 1 and bus master 2.
 *
 * BAR0 must cover every register the transport of the adapter uses.  The
 * AX210 generation needs 16 KiB: its MSI-X cause and vector registers lie up
 * to 0x2890.  The first generation (the 8000 family) decodes an 8 KiB BAR0
 * and uses MSI, so its highest register is the transmit DMA status at 0x1eb0;
 * the periphery space it reaches through the indirect window is not in BAR0.
 *
 * Values referenced: the PCI Local Bus Specification (the class code and the
 * command register bits); Linux v6.17 drivers/net/wireless/intel/iwlwifi
 * iwl-csr.h and iwl-fh.h (the register offsets above).
 */
#define IWIFI_PCI_CLASS 0x028000U
#define IWIFI_PCI_CLASS_MASK 0xffffffU
#define IWIFI_PCI_COMMAND 0x04U
#define IWIFI_PCI_COMMAND_MEMORY 0x0002U
#define IWIFI_PCI_COMMAND_MASTER 0x0004U
#define IWIFI_BAR0_MINIMUM_SIZE_GEN1 0x2000U
#define IWIFI_BAR0_MINIMUM_SIZE_GEN2 0x4000U

/* zedBSD's own limits and timings of the network interface and its events. */
#define IWIFI_MTU 1500U
#define IWIFI_MAC_ADDRESS_SIZE 6U
#define IWIFI_PASSIVE_CHANNEL_COUNT 11U
#define IWIFI_RECEIVE_POLL_DELAY_US 50U
#define IWIFI_DIRECT_EVENT_LIMIT 64U
#define IWIFI_DEFERRED_EVENT_LIMIT 16U
#define IWIFI_DIRECT_TIMEOUT_US 1000000U

/*
 * How long the rollback waits for the flushed transmit queues to empty.
 *
 * Value referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/trans.c
 * (IWL_FLUSH_WAIT_MS).
 */
#define IWIFI_TX_FLUSH_WAIT_US 2000000U

/* What the wait leaves of the flush command's time, for its answer. */
#define IWIFI_TX_FLUSH_WAIT_MARGIN_US 200000U
#define IWIFI_LIFECYCLE_JOIN_TICKS kern_ms_to_ticks(5000U)

/*
 * How long the head of a transmit ring may stay unretired before the ring is
 * taken as stuck and the firmware epoch is reset.
 *
 * The clock runs from the last time the ring advanced: a frame retired, or a
 * frame queued on an empty ring.  A deep queue at a low rate therefore does
 * not count against it, only a head that the firmware does not send.  The
 * first-generation transport keeps its deadline per frame.
 *
 * Value referenced: Linux 7.2
 * drivers/net/wireless/intel/iwlwifi/iwl-config.h (IWL_DEF_WD_TIMEOUT).
 */
#define IWIFI_TX_QUEUE_WATCHDOG_US 2500000U

/*
 * zedBSD's own limits of the commands sent without waiting: the answer of
 * one is due within a second, as that of a waited command; an answer of up
 * to 16 bytes is accepted (the rate configuration's answer carries at most a
 * status word) and copied into a buffer of 64; one rate change is logged per
 * second at most.
 */
#define IWIFI_CMDQ_ANSWER_MS 1000U
#define IWIFI_CMDQ_ANSWER_MAX 16U
#define IWIFI_CMDQ_ANSWER_CAPACITY 64U
#define IWIFI_RATEFW_LOG_INTERVAL_MS 1000U

/*
 * The host's rate control logs a changed best rate, or a table it could not
 * send, once a second at most; the text of one rate in that line is at most
 * this long.
 */
#define IWIFI_HOSTRATE_LOG_INTERVAL_MS 1000U
#define IWIFI_HOSTRATE_TEXT_MAX 80U

/*
 * The legacy rate bits of the CCK rates (1, 2, 5.5 and 11 Mbit/s), which a
 * 5 GHz link does not use, and of the rates every OFDM station supports
 * (6, 12 and 24 Mbit/s), offered when the access point's rates are unknown.
 *
 * Values referenced: IEEE Std 802.11-2020 (the mandatory OFDM rates of the
 * OFDM PHY; section number unverified).
 */
#define IWIFI_LEGACY_RATES_CCK 0x000fU
#define IWIFI_LEGACY_RATES_OFDM_MANDATORY 0x0150U

/*
 * The second-generation transmit rings of a connection, as indexes of the
 * controller's bookkeeping: the first carries management frames, EAPOL and
 * data that is not QoS data on the queue of TID 15, the second the QoS data
 * of TID 0 once a QoS link set its queue up.
 */
#define IWIFI_RING_MANAGEMENT 0U
#define IWIFI_RING_DATA 1U
#define IWIFI_RING_COUNT 2U

/* The TID whose queue carries the QoS data of a link. */
#define IWIFI_DATA_TID 0U

/*
 * The most queue entries of one block-ack notice the driver reads.  A
 * notice names one entry per queue it concerns, and a connection has two;
 * the bound leaves room for repeats.  zedBSD's own bound.
 */
#define IWIFI_BLOCKACK_RETIRE_MAX 32U

/* At most one log line a second about a block-ack notice the driver drops. */
#define IWIFI_BLOCKACK_LOG_INTERVAL_MS 1000U

/*
 * The states of the receive block-ack session of one TID in the firmware.
 *
 * IDLE: none.  OPENING: the open command is on the ring and its answer,
 * which names the session, has not arrived.  OPEN: the firmware keeps the
 * session under the number the answer named.  CLOSING: the session was
 * stopped before its answer arrived; the answer's session is closed as soon
 * as it is known, and the TID takes no new session until then.
 */
#define IWIFI_RX_SESSION_IDLE 0U
#define IWIFI_RX_SESSION_OPENING 1U
#define IWIFI_RX_SESSION_OPEN 2U
#define IWIFI_RX_SESSION_CLOSING 3U

/*
 * The receive block-ack session of one TID of the connection: its state,
 * the firmware's number of it while OPEN, whether a frame of it was handed
 * on yet, and its window.
 */
struct iwifi_pci_rx_session {
	uint8_t state;
	uint8_t session;
	uint8_t seen;
	uint8_t reserved;
	uint16_t window;
};

/* The largest receive window the driver offers, the HT one. */
#define IWIFI_RX_SESSION_WINDOW_MAX 64U

/*
 * What one connection carried, logged when it ends: the frames the driver
 * accepted with a completion to report, the completions it reported, and
 * the frames it dropped without one when a queue or the connection went
 * away (the common layer gives those back at the end of the generation);
 * the block-ack notices, the frames they retired and the notices dropped;
 * the receive sessions opened, the received frames handed on with the
 * firmware's reorder word, and the releases of the firmware's timer and of
 * a block-ack request.
 */
struct iwifi_pci_traffic_counts {
	uint64_t tx_accepted;
	uint64_t tx_completed;
	uint64_t tx_dropped;
	uint64_t notice_count;
	uint64_t notice_retired;
	uint64_t notice_dropped;
	uint64_t rx_reordered;
	uint32_t rx_sessions;
	uint32_t rx_releases;
	uint32_t rx_request_releases;
	uint32_t reserved;
};

/*
 * At most one log line a second about a queue position the driver refuses
 * to retire up to, and at most one about a TX response that names a frame
 * its position has not passed yet.
 */
#define IWIFI_TX_POSITION_LOG_INTERVAL_MS 1000U

/*
 * A queue position at least this far behind the oldest frame in flight,
 * counted around the 16-bit position space, is behind it; a smaller
 * distance past the frames in flight is ahead of the newest.
 */
#define IWIFI_TX_POSITION_BEHIND_MIN 0x8000U

/*
 * The antennas of a rate word of the firmware's rate control (bits 14-15
 * of the newer rate format).  The firmware alternates the antenna of a
 * single-stream rate on its own; a rate log line is written only when
 * something else in the word changed.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/intel/iwlwifi/fw/api/rs.h (RATE_MCS_ANT_POS and
 * RATE_MCS_ANT_AB_MSK of the rate_n_flags format version 2).
 */
#define IWIFI_RATE_WORD_ANTENNAS 0x0000c000U

/*
 * The widest channel of the AX210 family's adapters and of the others, in
 * MHz.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/intel/iwlwifi/iwl-nvm-parse.c (iwl_init_vht_hw_capab:
 * 160 MHz when the NVM supports it, which every AX210 family adapter does).
 */
#define IWIFI_MAX_WIDTH_AX210_MHZ 160U
#define IWIFI_MAX_WIDTH_OTHER_MHZ 80U

/*
 * The bit of the country answer's capability word that forbids 802.11ax in
 * the whole regulatory domain, in the layout of answer version 6 (the version
 * the driver decodes the word of).
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/intel/iwlwifi/iwl-nvm-parse.c (enum
 * iwl_reg_capa_flags_v2: REG_CAPA_V2_11AX_DISABLED, bit 10; iwl_get_reg_capa).
 */
#define IWIFI_REGULATORY_11AX_FORBIDDEN 0x0400U

/*
 * How many times in a row a recovery may restart the epoch by itself before
 * the interface is left down for the user to cycle.  A scan that
 * completes resets the count.
 */
#define IWIFI_REOPEN_ATTEMPTS_MAX 3U

/*
 * The station slot of the access point, and the rate and capability bits of
 * the link.
 *
 * The capability bits are short preamble at bit 5 and short slot time at bit
 * 10.  The CCK bitmap 0x0f is 1, 2, 5.5 and 11 Mbit/s and the OFDM bitmap 0x15
 * is 6, 12 and 24 Mbit/s, the mandatory rates.  On 5 GHz the CCK bitmap is
 * reduced to bit 0, because the link command keeps a non-empty CCK set even
 * where the firmware sends no CCK frame.  The access point always takes
 * station slot 0.
 *
 * Values referenced: IEEE Std 802.11-2020 9.4.1.4 (the capability bits and
 * the basic rates) and Linux v6.17
 * drivers/net/wireless/intel/iwlwifi/fw/api/mac.h (the firmware's rate
 * bitmaps).
 */
#define IWIFI_PEER_SLOT 0U

/*
 * The listen interval, in beacon intervals, that the common WLAN layer's
 * association request announces; the older images' interface command
 * carries the same value.
 */
#define IWIFI_LISTEN_INTERVAL 1U
#define IWIFI_ASSOC_CCK_ACK_RATES 0x0fU
#define IWIFI_ASSOC_OFDM_ACK_RATES 0x15U
#define IWIFI_CAPABILITY_SHORT_PREAMBLE 0x0020U
#define IWIFI_CAPABILITY_SHORT_SLOT 0x0400U

/*
 * The firmware's report that it rejected a command.
 *
 * The event arrives unsolicited (bit 7 of the ring byte of its header set);
 * the driver logs the error type at byte 0, the rejected opcode at byte 4, the
 * rejected sequence number at byte 6, which names the ring slot of the command
 * that failed, and the word at byte 8.
 *
 * Values referenced: Linux v6.17
 * drivers/net/wireless/intel/iwlwifi/fw/api/commands.h (opcode 2 of the
 * classic family) and drivers/net/wireless/intel/iwlwifi/fw/api/alive.h
 * (struct iwl_error_resp, 20 bytes).
 */
#define IWIFI_COMMAND_REJECTION_OPCODE 0x02U
#define IWIFI_COMMAND_REJECTION_SIZE 20U

/*
 * The doorbell that tells the firmware the PNVM sections are in place.
 *
 * The register is in the periphery space of the upper CPU, so it is written at
 * the upper-CPU base (0x300000 on this device) plus 0xa05c04, while the driver
 * holds the device awake.  The driver rings it after the PNVM sections and
 * their address table have been written to DMA memory and published in the
 * scratch area; the firmware answers with the PNVM-accepted notification.
 *
 * Values referenced: Linux v6.17 drivers/net/wireless/intel/iwlwifi/iwl-prph.h
 * (the doorbell register of the upper CPU and its PNVM bit).
 */
#define IWIFI_PRPH_FIRMWARE_DOORBELL 0xa05c04U
#define IWIFI_FIRMWARE_DOORBELL_PNVM_READY (1U << 20)

#if CONFIG_INTEL_WIFI_TEST_NMI
/*
 * The test kernel forces a firmware NMI this long after the keys become
 * active, at most this many times per boot, to exercise the recovery.
 *
 * Value referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-prph.h
 * (the upper-CPU doorbell to the interrupt-service register, whose bit 0
 * raises the NMI; for the families before 9000, DEVICE_SET_NMI_REG and its
 * driver bit DEVICE_SET_NMI_VAL_DRV) and iwl-io.c (iwl_force_nmi).
 */
#define IWIFI_TEST_NMI_DELAY_MS 30000U
#define IWIFI_TEST_NMI_LIMIT 12U
#define IWIFI_FIRMWARE_DOORBELL_NMI (1U << 0)
#define IWIFI_PRPH_LEGACY_SET_NMI 0xa01c30U
#define IWIFI_LEGACY_SET_NMI_DRIVER (1U << 7)
#endif

/*
 * The PCI Express latency tolerance (LTR) enable of the root port side.
 *
 * Device Control 2 is at offset 0x28 of the PCI Express capability and its
 * LTR mechanism enable is bit 10.  The driver reads it to decide whether the
 * firmware's latency tolerance command is sent at runtime.
 *
 * Values referenced: the PCI Express Base Specification (Device Control 2,
 * LTR Mechanism Enable).
 */
#define IWIFI_PCIE_CAPABILITY 0x10U
#define IWIFI_PCIE_DEVICE_CONTROL2 0x28U
#define IWIFI_PCIE_DEVICE_CONTROL2_LTR (1U << 10)

/*
 * The PCI status word of the configuration header, whose error bits (master
 * abort, target abort, parity) stay set until written back.
 *
 * Value referenced: the PCI Local Bus Specification (the Status register at
 * offset 0x06 of the configuration header).
 */
#define IWIFI_PCI_STATUS 0x06U

/*
 * What a failed first-generation load logs of the path to memory: the
 * function and each bridge above it, with the command word (bus mastering in
 * bit 2), the status word, a bridge's secondary status word (its master and
 * target abort bits) and the PCI Express device status (correctable,
 * non-fatal, fatal and unsupported request detected in bits 3:0).  A bridge
 * whose bus mastering is off does not pass the function's DMA upstream.
 *
 * Values referenced: the PCI Local Bus Specification and the PCI-to-PCI
 * Bridge Architecture Specification (Command 0x04, Status 0x06, Secondary
 * Status 0x1e) and the PCI Express Base Specification (Device Status at
 * offset 0x0a of the capability whose identifier is 0x10).
 */
#define IWIFI_PCI_SECONDARY_STATUS 0x1eU
#define IWIFI_PCIE_DEVICE_STATUS 0x0aU
#define IWIFI_PCI_PATH_DEPTH_MAX 4U

/*
 * The window through which the host reads the firmware's internal SRAM, and
 * the error tables found there.
 *
 * Writing an SRAM address to 0x40c and then reading 0x41c repeatedly returns
 * consecutive words; the address advances by four bytes after each read.  The
 * ALIVE notification gives the address of each table; the UMAC pointer carries
 * tag bits 31:30 that are not part of the address and are masked off.  The
 * driver refuses addresses below 0x400000 as a sanity bound, and reads the
 * tables only when a command failed while a fault cause was raised, to log the
 * error identifier, the data words, the interrupt status words and the last
 * host command.
 *
 * Values referenced: Linux v6.17 drivers/net/wireless/intel/iwlwifi/iwl-csr.h
 * (the target memory read address and data registers),
 * drivers/net/wireless/intel/iwlwifi/fw/img.h (the cache-control tag bits of
 * a firmware pointer) and drivers/net/wireless/intel/iwlwifi/fw/dump.c (the
 * LMAC error table of 30 words and the UMAC error table of 15 words).
 */
#define IWIFI_CSR_SRAM_READ_ADDRESS 0x40cU
#define IWIFI_CSR_SRAM_READ_DATA 0x41cU
#define IWIFI_SRAM_POINTER_TAG_BITS 0xc0000000U
#define IWIFI_LMAC_ERROR_WORD_COUNT 30U
#define IWIFI_UMAC_ERROR_WORD_COUNT 15U

/*
 * A key the common layer installed but has not activated: the request, and
 * whether it is valid and already programmed into the firmware.
 */
struct iwifi_pci_staged_key {
	struct intel_wifi_key_request request;
	uint8_t valid;
	uint8_t programmed;
	uint8_t reserved[6];
};

/*
 * One firmware event copied during a direct command, dispatched later from the
 * poll.
 */
struct iwifi_pci_deferred_event {
	struct intel_wifi_boot_received_event received;
	uint8_t bytes[INTEL_WIFI_BOOT_EVENT_CAPACITY];
};

/*
 * The silicon revision and radio identity registers, read at attach.
 *
 * The device table row says which MAC and radio types an adapter of the row
 * reports; the registers are read once BAR0 is mapped and checked against the
 * row before anything else is done with the hardware.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/intel/iwlwifi/iwl-csr.h (CSR_HW_REV and CSR_HW_RF_ID).
 */
#define IWIFI_CSR_SILICON_REVISION 0x028U
#define IWIFI_CSR_RADIO_IDENTITY 0x09cU

/*
 * The wait of an 8000-family device after the host requests the end of its
 * initialization, before it polls for the clock.
 *
 * Value referenced: Linux 7.2
 * drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/trans.c
 * (iwl_pcie_gen1_2_activate_nic: the 2 us delay of the 8000 family).
 */
#define IWIFI_8000_INIT_DONE_SETTLE_US 2U

/*
 * The check-sequence-good bit of the status word after an 8000 family
 * received frame, and the most BSSIDs whose dropped scan frames one scan
 * logs.
 *
 * Value referenced: Linux 7.2
 * drivers/net/wireless/intel/iwlwifi/fw/api/rx.h (RX_MPDU_RES_STATUS_CRC_OK).
 */
#define IWIFI_PCI_RX_CHECK_FCS_GOOD 0x00000001U
#define IWIFI_PCI_SCAN_DROP_BSSID_MAX 8U

/*
 * Debug-level scan tracing stays off in the product build.  Set it to 1 to
 * log, for each scan, the dwell and the frame counts of every 2.4 GHz channel,
 * and the first beacon or probe response of each BSSID in a firmware epoch
 * with its PHY rate word and flags.  The lines tell a frame the firmware never
 * passed from one the driver or the WLAN layer dropped.  User-level
 * diagnostics (refused frames, failed scans) stay on.
 */
#ifndef INTEL_WIFI_SCAN_TRACE
#define INTEL_WIFI_SCAN_TRACE 0
#endif

/*
 * The scan trace: the 2.4 GHz channels (1 to 14) whose dwell and frames each
 * scan counts, and the most BSSIDs whose first beacon or probe response one
 * firmware epoch names in the log.
 */
#define IWIFI_PCI_SCAN_HEARD_CHANNELS 14U
#define IWIFI_PCI_SCAN_HEARD_BSSID_MAX 128U

/*
 * One Intel Wi-Fi PCI function: its PCI lease, the MMIO and transport
 * layers, the firmware coordinators of the epoch, the scan, association and
 * key state of the connection, the network device and the WLAN station, and
 * the lifecycle flags that order them.
 *
 * The older (8000 and 9000) images take the pairwise key with every
 * encrypted frame's transmit command, so a two-image device keeps the key the
 * firmware holds in tx_key, with its generation in tx_key_generation (0 when
 * none is kept), from its installation until its removal, the connection's
 * end or the session's stop, which clear it.
 */
struct iwifi_pci_controller {
	const struct intel_wifi_device *model;
	struct mutex lifecycle_lock;
	struct spinlock interrupt_lock;
	struct drv_pci_device *device;
	struct drv_pci_mapping mapping;
	struct drv_pci_enable_state enable_state;
	struct drv_pci_bar original_bar;
	struct intel_wifi_pci_mmio_backend backend;
	struct intel_wifi_mmio mmio;
	struct intel_wifi_transport_backend transport_backend;
	struct intel_wifi_transport transport;
	struct intel_wifi_trans_gen1 trans_gen1;
	struct intel_wifi_trans trans;
	struct intel_wifi_boot boot;
	struct intel_wifi_boot_split boot_split;
	struct intel_wifi_runtime_start runtime_start;
	struct intel_wifi_scan_session scan_session;
	struct intel_wifi_bss_cache bss_staging_cache;
	struct intel_wifi_bss_cache bss_published_cache;
	struct intel_wifi_bss_entry selected_bss;
	struct drv_intel_wifi_bss_assoc_metadata selected_metadata;
	struct intel_wifi_assoc_state association;
	struct intel_wifi_key_state keys;
	struct iwifi_pci_staged_key staged_pairwise_key;
	struct iwifi_pci_staged_key staged_group_key[INTEL_WIFI_KEY_INDEX_LIMIT];
	uint8_t tx_key[INTEL_WIFI_KEY_BYTES];
	uint64_t tx_key_generation;
	struct iwifi_pci_deferred_event deferred_event[IWIFI_DEFERRED_EVENT_LIMIT];
	uint8_t deferred_dispatch_event[INTEL_WIFI_BOOT_EVENT_CAPACITY];
	uint64_t retired_pairwise_key_generation;
	uint64_t retired_group_key_generation[INTEL_WIFI_KEY_INDEX_LIMIT];
	uint8_t retired_group_key_remove[INTEL_WIFI_KEY_INDEX_LIMIT];
	struct intel_wifi_frame_ring frame_ring;
	struct intel_wifi_tx_path tx_path;
	struct intel_wifi_tx_queue_config tx_queue_config;
	struct intel_wifi_dma_resources *active_dma;
	struct drv_pci_irq irq;
	void *irq_cookie;
	unsigned irq_allow;
	unsigned irq_type;
	struct net_device *net_device;
	struct wlan_station *station;
	struct iwifi_pci_controller *next;
	uint32_t hardware_revision;
	uint32_t radio_identity;
	uint32_t hardware_epoch;
	uint8_t runtime_event[INTEL_WIFI_BOOT_EVENT_CAPACITY];
	uint8_t runtime_frame[INTEL_WIFI_RX_FRAME_BODY_MAX];
	struct intel_wifi_rx_phy rx_phy;
	/*
	 * The scan whose dropped frames are being logged, one bit per receive
	 * result already logged in it, and the BSSIDs of the 8000 family's
	 * dropped frames already logged in it.
	 */
	uint64_t scan_drop_generation;
	uint32_t scan_drop_logged;
	uint8_t scan_drop_bssid[IWIFI_PCI_SCAN_DROP_BSSID_MAX][6];
	unsigned scan_drop_bssid_count;
	/*
	 * What the scans heard, kept only for the scan trace.  For the scan
	 * being counted (scan_heard_generation) and each 2.4 GHz channel: the
	 * dwell from the acknowledgement of its request to its completion, the
	 * frame notifications that arrived meanwhile, those that decoded as a
	 * beacon or probe response, and those the decoder dropped; pending
	 * while a count is not yet logged.  The BSSIDs already named in the
	 * epoch scan_heard_epoch.
	 */
	uint64_t scan_heard_generation;
	uint64_t scan_heard_start_us;
	uint32_t scan_heard_dwell_us[IWIFI_PCI_SCAN_HEARD_CHANNELS];
	uint16_t scan_heard_frames[IWIFI_PCI_SCAN_HEARD_CHANNELS];
	uint16_t scan_heard_decoded[IWIFI_PCI_SCAN_HEARD_CHANNELS];
	uint16_t scan_heard_failed[IWIFI_PCI_SCAN_HEARD_CHANNELS];
	uint8_t scan_heard_started;
	uint8_t scan_heard_pending;
	uint32_t scan_heard_epoch;
	uint8_t scan_heard_bssid[IWIFI_PCI_SCAN_HEARD_BSSID_MAX][6];
	unsigned scan_heard_bssid_count;
	uint8_t last_receive_header[INTEL_WIFI_EVENT_HEADER_SIZE];
	size_t last_receive_length;
	uint8_t last_receive_version;
	uint32_t command_fh_causes;
	uint32_t command_hw_causes;
	uint32_t command_raw_fh_causes;
	uint32_t command_raw_hw_causes;
	uint8_t tx_report_completion[INTEL_WIFI_TX_PATH_SLOTS_MAX];
	uint32_t scan_step_index;
	uint64_t bss_staging_generation;
	uint64_t bss_published_generation;
	uint64_t connection_generation;
	uint64_t recovery_generation;
	uint64_t next_management_cookie;
	uint64_t control_deadline_ticks;
	int recovery_error;
	unsigned refresh_epoch;
	unsigned deferred_event_head;
	unsigned deferred_event_count;
	unsigned deferred_event_draining;
	unsigned operations_active;
	unsigned irq_count;
	unsigned irq_allocated;
	unsigned irq_established;
	unsigned receive_enabled;
	unsigned split_bound;
	uint16_t split_path_before[IWIFI_PCI_PATH_DEPTH_MAX];
	uint16_t split_path_after[IWIFI_PCI_PATH_DEPTH_MAX];
	unsigned irq_latched;
	unsigned boot_initialized;
	unsigned runtime_initialized;
	unsigned runtime_active;
	unsigned operation_admission_open;
	unsigned recovery_pending;
	unsigned recovery_running;
	unsigned poll_active;
	unsigned poll_reschedule;
	unsigned scan_initialized;
	unsigned bss_staging_initialized;
	unsigned bss_published_initialized;
	unsigned selected_bss_valid;
	unsigned association_initialized;
	unsigned keys_initialized;
	unsigned tx_ring_allocated;
	unsigned bar_claimed;
	unsigned bar_mapped;
	unsigned bar_may_have_moved;
	unsigned original_bar_valid;
	unsigned state_saved;
	unsigned driver_data_set;
	unsigned listed;
	unsigned refresh_busy;
	unsigned detaching;
	unsigned ready;
	unsigned quarantined;

	/* True only after every runtime/DMA owner passed the checked stop. */
	unsigned session_stopped;

	/*
	 * The epoch's firmware takes no more commands: a device reset follows.
	 * Set when a recovery is taken; cleared when a stop succeeds or a new
	 * epoch starts.
	 */
	unsigned firmware_halted;

	/*
	 * Set while a first-generation rollback runs: a transmit response that
	 * arrives is retired at once without a report, instead of waiting in
	 * the deferred queue, which the flush of a full queue would overflow.
	 * The connection's reports are forgotten by the rollback anyway.
	 */
	unsigned tx_retire_unreported;

#if CONFIG_INTEL_WIFI_TEST_NMI
	/* When the forced NMI is due (0: none armed) and how many fired. */
	uint64_t test_nmi_deadline;
	unsigned test_nmi_count;
#endif
	unsigned close_pending;
	uint64_t reject_log_deadline;
	unsigned net_live;
	unsigned station_attached;

	/*
	 * The net device is open: iwifi_net_open succeeded and no close
	 * followed.
	 */
	unsigned net_opened;

	/*
	 * A recovery stopped the epoch while the device stayed open and asked the
	 * WLAN retirement thread to restart it.  Cleared by the restart,
	 * by an explicit open or close, and by detach.
	 */
	unsigned reopen_pending;

	/*
	 * Restarts since the last scan that completed; bounded by
	 * IWIFI_REOPEN_ATTEMPTS_MAX.
	 */
	unsigned reopen_attempts;

	/*
	 * Set by a suspend that found the radio off, until its resume
	 *: an open is refused meanwhile.  Under lifecycle_lock.
	 */
	unsigned suspended;

	/*
	 * The commands of the epoch that are on the command ring without a
	 * caller waiting for them, and the buffer their answers are copied
	 * into.  Emptied at the start and at the end of every epoch; under
	 * lifecycle_lock.
	 */
	struct intel_wifi_cmdq cmdq;
	uint8_t cmdq_answer[IWIFI_CMDQ_ANSWER_CAPACITY];

	/*
	 * The epoch's image chose the firmware's rate control in the layouts
	 * the driver encodes: set when the epoch starts, cleared when it ends.
	 */
	unsigned ratefw_enabled;

	/*
	 * The connection whose rate configuration the firmware accepted, or 0.
	 * While it equals connection_generation, that connection's data frames
	 * go at the firmware's rate.  Cleared with the connection.
	 */
	uint64_t ratefw_generation;

	/*
	 * The epoch's two-image firmware takes the host's rate table through
	 * commands that are not waited for: set when the epoch starts, cleared
	 * when it ends.
	 */
	uint8_t hostrate_enabled;

	/*
	 * The connection whose rate table the firmware accepted, or 0.  While
	 * it equals connection_generation, that connection's data frames go
	 * from the station's rate table.  Cleared with the connection.
	 */
	uint64_t hostrate_generation;

	/*
	 * The host's rate control of the current connection on a two-image
	 * device, running while hostrate_running is 1; whether the link's full
	 * width was authorized to it; and the table commands it could not send
	 * at once.  A resend is wanted when the command ring or the table had
	 * no room (with the followup its answer runs); a held table waits in
	 * the command table for the unanswered one, and these are the followup
	 * its answer runs.  The last best rate logged and the clock tick before
	 * which no further change is logged.  Under lifecycle_lock; cleared
	 * with the connection.
	 */
	struct intel_wifi_ratectl ratectl;
	uint8_t hostrate_running;
	uint8_t hostrate_widened;
	uint8_t hostrate_resend;
	uint8_t hostrate_resend_followup;
	uint8_t hostrate_resend_step;
	uint8_t hostrate_held_followup;
	uint8_t hostrate_held_step;
	uint32_t hostrate_logged_word;
	uint64_t hostrate_log_ticks;

	/*
	 * The last rate word the firmware announced and the clock tick before
	 * which no further change is logged.  Cleared with the connection.
	 */
	uint32_t ratefw_logged_word;
	uint64_t ratefw_log_ticks;

	/*
	 * The device time at which the transmit ring last advanced (a frame
	 * retired, or a frame queued on an empty ring).  The second-generation
	 * ring is taken as stuck IWIFI_TX_QUEUE_WATCHDOG_US after it while
	 * frames are pending.  Under lifecycle_lock.
	 */
	uint64_t tx_progress_us;

	/*
	 * The second-generation ring of TID 0's QoS data, allocated with the
	 * first ring when the epoch opens and released with it; its queue
	 * setup command; whether it is allocated; and, as for the first ring,
	 * whether each slot's completion is reported and when the ring last
	 * advanced.  The queue exists in the firmware only while a QoS link
	 * is associated.  Under lifecycle_lock.
	 */
	struct intel_wifi_frame_ring data_ring;
	struct intel_wifi_tx_queue_config data_queue_config;
	unsigned data_ring_allocated;
	uint8_t data_report_completion[INTEL_WIFI_TX_RING_DESCRIPTOR_SLOTS];
	uint64_t data_progress_us;

	/*
	 * The station registered the radio's HT and VHT capabilities with the
	 * common layer.  Set once by an open; the registration lasts for the
	 * station's life.
	 */
	unsigned capabilities_registered;

	/*
	 * What the current connection agreed with the access point, narrowed
	 * to the regulatory width, while link_generation equals
	 * connection_generation; and whether the firmware's rate control was
	 * already told the link's full width after the keys were set.
	 * Cleared with the connection.
	 */
	struct wlan_link_capabilities link;
	uint64_t link_generation;
	unsigned ratefw_widened;

	/*
	 * The channel words of the 5 GHz channels in the NVM's order (the
	 * country answer's when the firmware decides the regulatory domain),
	 * copied when scanning is initialized; they say at which widths each
	 * channel may be used.
	 */
	uint32_t regulatory_5ghz[INTEL_WIFI_PROTOCOL_5GHZ_CHANNEL_LIMIT];

	/*
	 * The country code of the country answer, and its capability word
	 * with whether the word applies.  The capability word says which
	 * widths the whole regulatory domain allows; it applies only under the
	 * firmware's regulatory domain, from an answer of the version this
	 * driver decodes the word of.  Copied with the channel words; zero and
	 * not valid until then.
	 */
	uint16_t regulatory_country;
	uint16_t regulatory_capability;
	unsigned regulatory_capability_valid;

	/* The clock tick before which no dropped block-ack notice is logged. */
	uint64_t blockack_log_ticks;

	/*
	 * The epoch's image takes receive block-ack sessions in the layout
	 * the driver encodes.  Set when the epoch starts, cleared when it
	 * ends.
	 */
	unsigned rx_session_enabled;

	/*
	 * The receive block-ack session of each TID of the current
	 * connection, and the current connection's counts; whether its first
	 * block-ack notice was logged.  Cleared with the connection.
	 */
	struct iwifi_pci_rx_session rx_session[WLAN_TID_DATA_COUNT];
	struct iwifi_pci_traffic_counts counts;
	unsigned blockack_notice_logged;

	/* The clock tick before which no refused queue position is logged. */
	uint64_t tx_position_log_ticks;

	/*
	 * The clock tick before which no TX response that names a frame its
	 * position has not passed yet is logged.
	 */
	uint64_t tx_early_response_log_ticks;

	/*
	 * The board variant chosen for a row that chooses one (NULL for a row
	 * whose files the row itself names), the identity read from the
	 * device's registers before the choice, and whether the firmware asked
	 * for a top reset that the controller has not yet carried out.
	 */
	const struct intel_wifi_variant *variant;
	struct intel_wifi_mmio_identity identity;
	uint8_t top_reset_pending;
};

/*
 * The registry of controllers: the list, its lock, the epoch of the last
 * refresh, and whether the registry is set up.
 */
static struct iwifi_pci_controller *iwifi_controllers;
static struct spinlock iwifi_registry_lock;
static unsigned iwifi_refresh_epoch;
static unsigned iwifi_registry_initialized;

static int iwifi_pci_match(struct drv_pci_device *device, const struct drv_pci_id *identity);
static int iwifi_pci_attach(struct drv_pci_device *device, const struct drv_pci_id *identity);
static int iwifi_pci_detach(struct drv_pci_device *device, unsigned flags);
static int iwifi_pci_suspend(struct drv_pci_device *device);
static int iwifi_pci_resume(struct drv_pci_device *device);
static const struct intel_wifi_device *iwifi_pci_model(const struct drv_pci_device *device);
static size_t iwifi_pci_bar_minimum(const struct intel_wifi_device *model);
static int iwifi_pci_bar_validate(const struct drv_pci_bar *bar, size_t minimum);
static uint32_t iwifi_pci_read32(const struct iwifi_pci_controller *controller, unsigned offset);
static int iwifi_pci_hardware_validate(const struct intel_wifi_device *model, uint32_t hardware_revision, uint32_t radio_identity);
static int iwifi_pci_profile(struct iwifi_pci_controller *controller, struct intel_wifi_mmio_profile *profile);
static int iwifi_pci_acquire(struct iwifi_pci_controller *controller);
static int iwifi_pci_restore_bar(struct iwifi_pci_controller *controller);
static int iwifi_pci_release_resources(struct iwifi_pci_controller *controller, int result, int retain_on_failure);
static int iwifi_pci_quarantine(struct iwifi_pci_controller *controller, int failure);
static uint64_t iwifi_pci_lifecycle_deadline(void);
static int iwifi_pci_station_pin_locked(struct iwifi_pci_controller *controller, struct wlan_station **station);
static int iwifi_pci_operation_enter_locked(struct iwifi_pci_controller *controller, struct wlan_station **station);
static void iwifi_pci_operation_leave_locked(struct iwifi_pci_controller *controller);
static int iwifi_pci_operations_join_locked(struct iwifi_pci_controller *controller, uint64_t deadline);
static int iwifi_pci_station_close_wait(struct wlan_station *station, uint64_t deadline);
static int iwifi_pci_close_locked(struct iwifi_pci_controller *);
static int iwifi_pci_log_rejection(struct iwifi_pci_controller *);
static void iwifi_pci_recovery_latch_locked(struct iwifi_pci_controller *controller, int error);
static void iwifi_pci_stop_defer_locked(struct iwifi_pci_controller *controller, int error);
static int iwifi_pci_recovery_run_locked(struct iwifi_pci_controller *controller);
static void iwifi_pci_list_add(struct iwifi_pci_controller *controller);
static int iwifi_pci_list_remove(struct iwifi_pci_controller *controller);
static void iwifi_pci_list_forget(struct iwifi_pci_controller *controller);
static struct iwifi_pci_controller * iwifi_pci_list_find_device(struct drv_pci_device *device);
static struct iwifi_pci_controller *iwifi_pci_refresh_claim(unsigned epoch);
static void iwifi_pci_refresh_release(struct iwifi_pci_controller *controller);
static int iwifi_pci_refresh_one(struct iwifi_pci_controller *controller);
static int iwifi_pci_identify(struct iwifi_pci_controller *controller);
static int iwifi_pci_publish(struct iwifi_pci_controller *controller, const uint8_t mac_address[IWIFI_MAC_ADDRESS_SIZE]);
static void iwifi_pci_scan_profile(struct wlan_scan_profile *profile);
static int iwifi_pci_partial_discard(struct iwifi_pci_controller *controller);
static int iwifi_pci_graph_detach(struct iwifi_pci_controller *controller);
static int iwifi_pci_session_stop(struct iwifi_pci_controller *controller);
static int iwifi_pci_ltr_enabled(struct iwifi_pci_controller *controller, int *enabled);
static int iwifi_pci_irq(void *argument);
static int iwifi_pci_receive_epoch_begin(void *argument, uint32_t generation);
static int iwifi_pci_transport_bind(void *argument, struct intel_wifi_dma_resources *dma, struct intel_wifi_mmio *mmio, struct intel_wifi_trans *trans, uint32_t generation);
static int iwifi_pci_split_interrupt_bind(void *argument, uint32_t generation);
static int iwifi_pci_receive_event(void *argument, uint64_t deadline_us, uint8_t *bytes, size_t capacity, struct intel_wifi_boot_received_event *event);
static int iwifi_pci_publish_pnvm(void *argument, struct intel_wifi_dma_resources *dma);
static int iwifi_pci_after_alive(void *argument, const struct intel_wifi_protocol_alive *alive);
static int iwifi_pci_interrupt_drain(void *argument);
static int iwifi_pci_bus_master_disable(void *argument);
static int iwifi_pci_clock_us(void *argument, uint64_t *time_us);
static int iwifi_pci_wake_hold(void *argument);
static int iwifi_pci_wake_release(void *argument);
static int iwifi_pci_tx_event(const struct intel_wifi_event *event);
static uint8_t iwifi_pci_notification_version(const uint8_t *bytes, size_t length);
static int iwifi_pci_scan_initialize(struct iwifi_pci_controller *controller);
static uint32_t iwifi_pci_channel_frequency(uint8_t channel);
static int iwifi_pci_runtime_scan_profile(const struct iwifi_pci_controller *controller, struct wlan_scan_profile *profile);
static int iwifi_pci_scan_channel_present(const struct iwifi_pci_controller *controller, uint8_t channel);
static void iwifi_pci_scan_clear(struct iwifi_pci_controller *controller);
static void iwifi_pci_bss_staging_discard(struct iwifi_pci_controller *controller);
static int iwifi_pci_bss_staging_publish(struct iwifi_pci_controller *controller, uint64_t generation);
static int iwifi_pci_event_message(const uint8_t *bytes, size_t length, const struct intel_wifi_boot_received_event *received, struct intel_wifi_event *event, struct intel_wifi_protocol_message *message);
static int iwifi_pci_scan_command_dispatch(struct iwifi_pci_controller *controller, const uint8_t *bytes, size_t length, uint64_t now);
static int iwifi_pci_scan_notification_dispatch( struct iwifi_pci_controller *controller, const struct intel_wifi_protocol_message *message, uint64_t now);
static int iwifi_pci_rx_dispatch(struct iwifi_pci_controller *controller, const struct intel_wifi_protocol_message *message);
static void iwifi_pci_scan_report_error(struct iwifi_pci_controller *controller, int result);
static int iwifi_pci_scan_result_errno(int result);
static void iwifi_pci_scan_drop_log(struct iwifi_pci_controller *controller, const struct intel_wifi_protocol_message *message, int result);
static void iwifi_pci_scan_heard_flush(struct iwifi_pci_controller *controller);
static void iwifi_pci_scan_heard_start(struct iwifi_pci_controller *controller, uint64_t now);
static void iwifi_pci_scan_heard_complete(struct iwifi_pci_controller *controller, uint64_t now);
static void iwifi_pci_scan_heard_frame(struct iwifi_pci_controller *controller, int result, const struct intel_wifi_rx_delivery *mpdu);
static int iwifi_pci_runtime_event_dispatch( struct iwifi_pci_controller *controller, const uint8_t *bytes, size_t length, const struct intel_wifi_boot_received_event *event);
static int iwifi_pci_deferred_event_enqueue( struct iwifi_pci_controller *controller, const uint8_t *bytes, const struct intel_wifi_boot_received_event *received);
static int iwifi_pci_deferred_event_drain_one(struct iwifi_pci_controller *controller);
static void iwifi_pci_deferred_event_clear(struct iwifi_pci_controller *controller);
static uint32_t iwifi_pci_get_le32(const uint8_t bytes[4]);
static void iwifi_pci_scrub(void *memory, size_t length);
static int iwifi_pci_tx_sync_for_device(void *argument, const struct drv_dma_buffer *buffer, size_t offset, size_t length);
static int iwifi_pci_tx_write32(void *argument, uint32_t offset, uint32_t value);
static uint64_t iwifi_pci_assoc_clock_us(void *argument);
static int iwifi_pci_assoc_exchange(void *argument, const struct intel_wifi_assoc_command *command, struct intel_wifi_assoc_reply *reply);
static int iwifi_pci_assoc_queue_start(void *argument, uint8_t queue, uint16_t *ssn);
static int iwifi_pci_assoc_queue_stop(void *argument, uint8_t queue);
static int iwifi_pci_assoc_queues_wait_empty(struct iwifi_pci_controller *controller, uint64_t command_deadline_us);
static int iwifi_pci_assoc_rollback_run(struct iwifi_pci_controller *controller, uint64_t generation);
static int iwifi_pci_tx_retire_unreported(struct iwifi_pci_controller *controller, const uint8_t *bytes, const struct intel_wifi_boot_received_event *received);
static const struct intel_wifi_fw_api *iwifi_pci_running_api(const struct iwifi_pci_controller *controller);
static struct intel_wifi_command_transaction *iwifi_pci_running_commands(struct iwifi_pci_controller *controller);
static const struct intel_wifi_protocol_alive *iwifi_pci_running_alive(const struct iwifi_pci_controller *controller);
static int iwifi_pci_direct_command( struct iwifi_pci_controller *controller, const struct intel_wifi_command_request *request, uint64_t deadline_ticks, uint8_t *response, size_t response_capacity, size_t *response_length, struct intel_wifi_protocol_message *completed_message, struct intel_wifi_protocol_pending_command *completed_pending);
static int iwifi_pci_command_timeout(struct iwifi_pci_controller *controller, uint64_t deadline_ticks, uint64_t now_us, uint64_t *timeout_us, uint64_t *deadline_us);
static int iwifi_pci_sram_read_locked(struct iwifi_pci_controller *controller, uint32_t address, uint32_t *words, size_t count);
static void iwifi_pci_firmware_error_dump(struct iwifi_pci_controller *controller);
static int iwifi_pci_umac_error_pnvm_missing(uint32_t id);
static int iwifi_pci_assoc_result_errno(int result);
static int iwifi_pci_tx_ring_result_errno(int result);
static int iwifi_pci_key_result_errno(int result);
static int iwifi_pci_assoc_profile(struct iwifi_pci_controller *controller, const struct wlan_bss_record *bss, uint64_t connection_generation, struct intel_wifi_assoc_profile *profile);
static int iwifi_pci_assoc_rollback(struct iwifi_pci_controller *controller, uint64_t generation);
static int iwifi_pci_mcast_filter_configure(struct iwifi_pci_controller *controller, uint64_t deadline_ticks);
static int iwifi_pci_mac_power_configure(struct iwifi_pci_controller *controller, uint64_t deadline_ticks);
static int iwifi_pci_keys_remove_all(struct iwifi_pci_controller *controller, uint64_t deadline_ticks);
static void iwifi_pci_connection_clear(struct iwifi_pci_controller *controller);
static int iwifi_pci_key_command(struct iwifi_pci_controller *controller, const uint8_t *payload, size_t length, uint64_t deadline_ticks);
static int iwifi_pci_key_legacy(const struct iwifi_pci_controller *controller);
static int iwifi_pci_key_add_encode(const struct iwifi_pci_controller *controller, const struct intel_wifi_key_request *request, uint8_t command[INTEL_WIFI_KEY_COMMAND_SIZE], size_t *length);
static int iwifi_pci_key_remove_encode(const struct iwifi_pci_controller *controller, uint64_t key_generation, enum intel_wifi_key_kind kind, uint8_t key_index, uint8_t command[INTEL_WIFI_KEY_COMMAND_SIZE], size_t *length);
static void iwifi_pci_tx_key_clear(struct iwifi_pci_controller *controller);
static int iwifi_pci_staged_key_store(struct iwifi_pci_staged_key *staged, const struct intel_wifi_key_request *request);
static int iwifi_pci_staged_key_program(struct iwifi_pci_controller *controller, struct iwifi_pci_staged_key *staged, uint64_t deadline_ticks);
static void iwifi_pci_staged_key_clear(struct iwifi_pci_staged_key *staged);
static int iwifi_pci_keys_have_active(const struct iwifi_pci_controller *controller);
static int iwifi_pci_key_request_address_valid( const struct iwifi_pci_controller *controller, const struct wlan_radio_key_request *request);
static int iwifi_pci_key_fail_closed(struct iwifi_pci_controller *controller, int error);
static int iwifi_pci_tx_watched(const struct iwifi_pci_controller *controller);
static int iwifi_pci_data_queue_aggregate(struct iwifi_pci_controller *controller);
static int iwifi_pci_tx_submit(struct iwifi_pci_controller *controller, const struct intel_wifi_tx_request *request, uint64_t deadline_ticks, int report_completion, unsigned ring_index);
static int iwifi_pci_tx_dispatch(struct iwifi_pci_controller *controller, const struct intel_wifi_protocol_message *message);
static int iwifi_pci_tx_timeout_check(struct iwifi_pci_controller *controller, uint64_t now_us);
static void iwifi_pci_hostrate_epoch_start(struct iwifi_pci_controller *controller);
static void iwifi_pci_cmdq_epoch_start(struct iwifi_pci_controller *controller);
static void iwifi_pci_cmdq_epoch_end(struct iwifi_pci_controller *controller);
static int iwifi_pci_cmdq_submit(struct iwifi_pci_controller *controller, const struct intel_wifi_command_request *request, const struct intel_wifi_cmdq_entry *entry);
static int iwifi_pci_cmdq_dispatch(struct iwifi_pci_controller *controller, const uint8_t *bytes, size_t length, uint8_t queue, uint8_t index, int *handled);
static int iwifi_pci_cmdq_expiry_check(struct iwifi_pci_controller *controller);
static void iwifi_pci_ratefw_configure(struct iwifi_pci_controller *controller, int authorized);
static void iwifi_pci_ratefw_widen(struct iwifi_pci_controller *controller);
static void iwifi_pci_hostrate_start(struct iwifi_pci_controller *controller);
static void iwifi_pci_hostrate_stop(struct iwifi_pci_controller *controller);
static void iwifi_pci_hostrate_widen(struct iwifi_pci_controller *controller);
static void iwifi_pci_hostrate_poll(struct iwifi_pci_controller *controller, uint64_t now_ms);
static void iwifi_pci_hostrate_send(struct iwifi_pci_controller *controller, struct intel_wifi_ratetable *table, uint8_t followup, uint8_t step);
static void iwifi_pci_hostrate_held_send(struct iwifi_pci_controller *controller);
static void iwifi_pci_hostrate_answered(struct iwifi_pci_controller *controller, const struct intel_wifi_cmdq_entry *answered, int completed);
static void iwifi_pci_hostrate_log(struct iwifi_pci_controller *controller);
static int iwifi_radio_link_capabilities_set(void *context, uint64_t generation, const struct wlan_link_capabilities *link, uint64_t deadline);
static void iwifi_pci_capabilities_register(struct iwifi_pci_controller *controller);
static const struct wlan_link_capabilities *iwifi_pci_link(const struct iwifi_pci_controller *controller);
static const struct intel_wifi_protocol_nvm *iwifi_pci_link_nvm(const struct iwifi_pci_controller *controller);
static void iwifi_pci_link_narrow(const struct iwifi_pci_controller *controller, struct wlan_link_capabilities *link, struct intel_wifi_caps_regulatory_output *limit);
static void iwifi_pci_regulatory_log(const struct iwifi_pci_controller *controller);
static int iwifi_pci_link_update(struct iwifi_pci_controller *controller, struct intel_wifi_assoc_link *assoc_link);
static int iwifi_pci_tx_report(struct iwifi_pci_controller *controller, unsigned ring_index, const struct intel_wifi_tx_ring_retired *retired, int result);
static int iwifi_pci_ring_retire_before(struct iwifi_pci_controller *controller, unsigned ring_index, uint16_t position, uint32_t hardware_generation, uint64_t connection_generation, unsigned *count);
static void iwifi_pci_position_check(struct iwifi_pci_controller *controller, unsigned ring_index, const char *source, uint16_t position);
static int iwifi_pci_blockack_dispatch(struct iwifi_pci_controller *controller, const struct intel_wifi_protocol_message *message);
static int iwifi_pci_ring_timeout_check(struct iwifi_pci_controller *controller, unsigned ring_index, uint64_t now_us);
static uint8_t *iwifi_pci_ring_reports(struct iwifi_pci_controller *controller, unsigned ring_index);
static uint64_t *iwifi_pci_ring_progress(struct iwifi_pci_controller *controller, unsigned ring_index);
static int iwifi_pci_data_ring_idle(const struct iwifi_pci_controller *controller);
static void iwifi_pci_ratefw_notice(struct iwifi_pci_controller *controller, const struct intel_wifi_protocol_message *message);
static int iwifi_pci_connection_rx_dispatch(struct iwifi_pci_controller *controller, const struct intel_wifi_rx_delivery *mpdu, uint16_t frame_control);
static int iwifi_radio_rx_ba_start(void *context, uint64_t generation, uint8_t tid, uint16_t start_sequence, uint16_t window, uint64_t deadline_ticks);
static int iwifi_radio_rx_ba_stop(void *context, uint64_t generation, uint8_t tid);
static int iwifi_pci_rx_session_send(struct iwifi_pci_controller *controller, uint8_t tid, int open, uint8_t session, uint16_t start_sequence, uint16_t window);
static int iwifi_pci_rx_session_answer(struct iwifi_pci_controller *controller, const struct intel_wifi_cmdq_entry *answered, int completed, size_t answer_length);
static void iwifi_pci_rx_session_report(struct iwifi_pci_controller *controller, uint64_t generation, uint8_t tid, int error);
static void iwifi_pci_rx_sessions_close(struct iwifi_pci_controller *controller);
static int iwifi_pci_rx_session_tid(const struct iwifi_pci_controller *controller, uint8_t session, uint8_t *tid);
static void iwifi_pci_rx_reorder_describe(struct iwifi_pci_controller *controller, const struct intel_wifi_rx_delivery *mpdu, struct wlan_radio_rx_frame *report);
static int iwifi_pci_rx_release_dispatch(struct iwifi_pci_controller *controller, const struct intel_wifi_protocol_message *message);
static void iwifi_pci_reports_discard(struct iwifi_pci_controller *controller, uint8_t *reports, size_t size);
static void iwifi_pci_gen1_stop_log(struct iwifi_pci_controller *controller);
static void iwifi_pci_counts_log(struct iwifi_pci_controller *controller);
static int iwifi_net_open(struct net_device *device);
static int iwifi_pci_open_locked(struct iwifi_pci_controller *controller, int restarting);
static int iwifi_pci_transport_select(struct iwifi_pci_controller *controller);
static int iwifi_pci_firmware_start_unified(struct iwifi_pci_controller *controller, struct drv_dma_device *dma_device, struct intel_wifi_protocol_command_table *table, struct intel_wifi_protocol_nvm *nvm, const char **stage);
static int iwifi_pci_firmware_start_split(struct iwifi_pci_controller *controller, struct drv_dma_device *dma_device, const char **stage);
static void iwifi_pci_split_load_log(struct iwifi_pci_controller *controller, const char *image, const struct intel_wifi_gen1_load_trace *trace);
static void iwifi_pci_split_path_log(struct iwifi_pci_controller *controller);
static void iwifi_pci_split_nvm_log(const struct intel_wifi_boot_split *split);
static void iwifi_pci_split_calibration_log(const struct intel_wifi_boot_split *split);
static void iwifi_pci_split_runtime_log(const struct intel_wifi_boot_split *split);
static uint32_t iwifi_pci_split_smem_word(const struct intel_wifi_boot_split *split, size_t offset);
static int iwifi_pci_country_char(uint8_t value);
static void iwifi_pci_split_alive_log(const char *image, const struct intel_wifi_protocol_alive *alive);
static void iwifi_pci_split_path_commands(struct iwifi_pci_controller *controller, uint16_t *commands);
static void iwifi_pci_reopen_request_locked(struct iwifi_pci_controller *controller);
static void iwifi_net_close(struct net_device *device);
static int iwifi_net_transmit(struct net_device *device, struct packet_buf *packet);
static unsigned iwifi_net_poll_receive(struct net_device *device, unsigned budget);
static int iwifi_net_ioctl(struct net_device *device, unsigned long request, void *argument);
static void iwifi_net_release(void *driver_data);
static int iwifi_radio_scan_channel_start(void *context, uint64_t generation, uint32_t step_index, uint32_t channel, uint64_t deadline);
static int iwifi_radio_scan_stop(void *context, uint64_t generation);
static int iwifi_radio_connect_start(void *context, uint64_t generation, const struct wlan_bss_record *bss, uint64_t deadline);
static int iwifi_radio_disconnect(void *context, uint64_t generation);
static int iwifi_radio_management_transmit(void *context, uint64_t generation, const uint8_t *frame, size_t length, uint64_t deadline);
static int iwifi_radio_association_set(void *context, uint64_t generation, const uint8_t bssid[6], uint16_t aid, uint64_t deadline);
static int iwifi_radio_association_clear(void *context, uint64_t generation, uint64_t deadline);
static int iwifi_radio_frame_transmit(void *context, const struct wlan_radio_tx_request *request);
static int iwifi_radio_key_install(void *context, const struct wlan_radio_key_request *request);
static int iwifi_radio_key_delete(void *context, uint64_t generation, enum wlan_radio_key_kind kind, uint8_t key_index, uint64_t key_generation, uint64_t deadline);
static int iwifi_radio_keys_activate(void *context, uint64_t generation, uint64_t pairwise_key_generation, uint64_t group_key_generation, uint64_t deadline);
static int iwifi_radio_quiesce(void *context);
static int iwifi_radio_stop_retry(void *context);
static int iwifi_radio_restart(void *context);

/*
 * The PCI identities the driver binds, one entry for each adapter of the
 * device table.  The entries are written out by hand because a PCI driver
 * names its identities in a constant initializer; the table row stays the
 * authority, and the probe asks it again before it binds.  The device
 * numbers of the rows that choose a board variant take any subsystem here:
 * the row decides which subsystems it takes.
 *
 * Value(s) referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/pcie/drv.c (iwl_hw_card_ids, the
 * device numbers).
 */
static const struct drv_pci_id iwifi_pci_ids[] = {
	{
		.vendor = INTEL_WIFI_PCI_VENDOR_ID,
		.device = INTEL_WIFI_PCI_DEVICE_ID,
		.subvendor = INTEL_WIFI_PCI_SUBVENDOR_ID,
		.subdevice = INTEL_WIFI_PCI_SUBDEVICE_ID,
		.class_code = IWIFI_PCI_CLASS,
		.class_mask = IWIFI_PCI_CLASS_MASK,
	},
	{
		.vendor = INTEL_WIFI_PCI_VENDOR_ID,
		.device = INTEL_WIFI_PCI_DEVICE_ID_8265,
		.subvendor = DRV_PCI_ANY_ID,
		.subdevice = DRV_PCI_ANY_ID,
		.class_code = IWIFI_PCI_CLASS,
		.class_mask = IWIFI_PCI_CLASS_MASK,
	},
	{
		.vendor = INTEL_WIFI_PCI_VENDOR_ID,
		.device = 0xa840U,
		.subvendor = DRV_PCI_ANY_ID,
		.subdevice = DRV_PCI_ANY_ID,
		.class_code = IWIFI_PCI_CLASS,
		.class_mask = IWIFI_PCI_CLASS_MASK,
	},
	{
		.vendor = INTEL_WIFI_PCI_VENDOR_ID,
		.device = 0x7740U,
		.subvendor = DRV_PCI_ANY_ID,
		.subdevice = DRV_PCI_ANY_ID,
		.class_code = IWIFI_PCI_CLASS,
		.class_mask = IWIFI_PCI_CLASS_MASK,
	},
	{
		.vendor = INTEL_WIFI_PCI_VENDOR_ID,
		.device = 0x4d40U,
		.subvendor = DRV_PCI_ANY_ID,
		.subdevice = DRV_PCI_ANY_ID,
		.class_code = IWIFI_PCI_CLASS,
		.class_mask = IWIFI_PCI_CLASS_MASK,
	},
	{
		.vendor = INTEL_WIFI_PCI_VENDOR_ID,
		.device = 0x272bU,
		.subvendor = DRV_PCI_ANY_ID,
		.subdevice = DRV_PCI_ANY_ID,
		.class_code = IWIFI_PCI_CLASS,
		.class_mask = IWIFI_PCI_CLASS_MASK,
	},
	{
		.vendor = INTEL_WIFI_PCI_VENDOR_ID,
		.device = 0xe440U,
		.subvendor = DRV_PCI_ANY_ID,
		.subdevice = DRV_PCI_ANY_ID,
		.class_code = IWIFI_PCI_CLASS,
		.class_mask = IWIFI_PCI_CLASS_MASK,
	},
	{
		.vendor = INTEL_WIFI_PCI_VENDOR_ID,
		.device = 0xe340U,
		.subvendor = DRV_PCI_ANY_ID,
		.subdevice = DRV_PCI_ANY_ID,
		.class_code = IWIFI_PCI_CLASS,
		.class_mask = IWIFI_PCI_CLASS_MASK,
	},
	{
		.vendor = INTEL_WIFI_PCI_VENDOR_ID,
		.device = 0xd340U,
		.subvendor = DRV_PCI_ANY_ID,
		.subdevice = DRV_PCI_ANY_ID,
		.class_code = IWIFI_PCI_CLASS,
		.class_mask = IWIFI_PCI_CLASS_MASK,
	},
	{
		.vendor = INTEL_WIFI_PCI_VENDOR_ID,
		.device = 0x6e70U,
		.subvendor = DRV_PCI_ANY_ID,
		.subdevice = DRV_PCI_ANY_ID,
		.class_code = IWIFI_PCI_CLASS,
		.class_mask = IWIFI_PCI_CLASS_MASK,
	},
	{
		.vendor = INTEL_WIFI_PCI_VENDOR_ID,
		.device = 0xd240U,
		.subvendor = DRV_PCI_ANY_ID,
		.subdevice = DRV_PCI_ANY_ID,
		.class_code = IWIFI_PCI_CLASS,
		.class_mask = IWIFI_PCI_CLASS_MASK,
	},
	{
		.vendor = INTEL_WIFI_PCI_VENDOR_ID,
		.device = 0x9327U,
		.subvendor = DRV_PCI_ANY_ID,
		.subdevice = DRV_PCI_ANY_ID,
		.class_code = IWIFI_PCI_CLASS,
		.class_mask = IWIFI_PCI_CLASS_MASK,
	},
	{
		.vendor = INTEL_WIFI_PCI_VENDOR_ID,
		.device = 0x7e40U,
		.subvendor = DRV_PCI_ANY_ID,
		.subdevice = DRV_PCI_ANY_ID,
		.class_code = IWIFI_PCI_CLASS,
		.class_mask = IWIFI_PCI_CLASS_MASK,
	},
	{
		.vendor = INTEL_WIFI_PCI_VENDOR_ID,
		.device = 0x2729U,
		.subvendor = DRV_PCI_ANY_ID,
		.subdevice = DRV_PCI_ANY_ID,
		.class_code = IWIFI_PCI_CLASS,
		.class_mask = IWIFI_PCI_CLASS_MASK,
	},
};

/* The PCI driver of the Intel Wi-Fi adapters. */
static struct drv_pci_driver iwifi_pci_driver = {
	.name = "intel-wifi",
	.ids = iwifi_pci_ids,
	.id_count = sizeof(iwifi_pci_ids) / sizeof(iwifi_pci_ids[0]),
	.match = iwifi_pci_match,
	.attach = iwifi_pci_attach,
	.detach = iwifi_pci_detach,
	.suspend = iwifi_pci_suspend,
	.resume = iwifi_pci_resume,
};

/* This table is the permanent common-WLAN boundary for the AX211 backend. */
static const struct wlan_radio_ops iwifi_radio_ops = {
	.scan_channel_start = iwifi_radio_scan_channel_start,
	.scan_stop = iwifi_radio_scan_stop,
	.connect_start = iwifi_radio_connect_start,
	.disconnect = iwifi_radio_disconnect,
	.management_transmit = iwifi_radio_management_transmit,
	.association_set = iwifi_radio_association_set,
	.association_clear = iwifi_radio_association_clear,
	.frame_transmit = iwifi_radio_frame_transmit,
	.key_install = iwifi_radio_key_install,
	.key_delete = iwifi_radio_key_delete,
	.keys_activate = iwifi_radio_keys_activate,
	.quiesce = iwifi_radio_quiesce,
	.stop_retry = iwifi_radio_stop_retry,
	.restart = iwifi_radio_restart,
	.link_capabilities_set = iwifi_radio_link_capabilities_set,
	.rx_ba_start = iwifi_radio_rx_ba_start,
	.rx_ba_stop = iwifi_radio_rx_ba_stop};

/* The network device operations of the AX211 interface. */
static const struct net_device_ops iwifi_net_ops = {
	.open = iwifi_net_open,
	.close = iwifi_net_close,
	.transmit = iwifi_net_transmit,
	.poll_receive = iwifi_net_poll_receive,
	.ioctl = iwifi_net_ioctl,
	.release = iwifi_net_release};

/*
 * What the first-boot and operational coordinators call back into this
 * controller for.
 */
static const struct intel_wifi_runtime_start_ops iwifi_runtime_start_ops = {
	.boot = {.receive_epoch_begin = iwifi_pci_receive_epoch_begin,
		 .transport_bind = iwifi_pci_transport_bind,
		 .receive_event = iwifi_pci_receive_event,
		 .publish_pnvm = iwifi_pci_publish_pnvm,
		 .after_alive = iwifi_pci_after_alive,
		 .interrupt_drain = iwifi_pci_interrupt_drain,
		 .bus_master_disable = iwifi_pci_bus_master_disable,
		 .clock_us = iwifi_pci_clock_us},
	.wake_hold = iwifi_pci_wake_hold,
	.wake_release = iwifi_pci_wake_release};

/* What the two-image coordinator calls back into this controller for. */
static const struct intel_wifi_boot_split_ops iwifi_boot_split_ops = {
	.receive_epoch_begin = iwifi_pci_receive_epoch_begin,
	.interrupt_bind = iwifi_pci_split_interrupt_bind,
	.receive_event = iwifi_pci_receive_event,
	.interrupt_drain = iwifi_pci_interrupt_drain,
	.bus_master_disable = iwifi_pci_bus_master_disable,
	.clock_us = iwifi_pci_clock_us};

/* What the transmit ring calls back into this controller for. */
static const struct intel_wifi_tx_ring_ops iwifi_tx_ring_ops = {
	.sync_for_device = iwifi_pci_tx_sync_for_device,
	.write32 = iwifi_pci_tx_write32};

/* What the association session calls back into this controller for. */
static const struct intel_wifi_assoc_ops iwifi_assoc_ops = {
	.clock_us = iwifi_pci_assoc_clock_us,
	.exchange = iwifi_pci_assoc_exchange,
	.queue_start = iwifi_pci_assoc_queue_start,
	.queue_stop = iwifi_pci_assoc_queue_stop};

/*
 * Registers the exact Intel Wi-Fi PCI transport driver.
 */
int
drv_pci_intel_wifi_driver_register(
	void)
{
	int error;

	/* A second registration needs no registry setup. */
	if (iwifi_registry_initialized) {
		/* Reports a failed registration. */
		error = drv_pci_driver_register(&iwifi_pci_driver);
		if (error != 0)
			return error;

		/* Succeeded. */
		return 0;
	}

	/* Sets the registry up. */
	spin_init(&iwifi_registry_lock, LOCK_RANK_DEVICE,
		  "Intel Wi-Fi registry");
	iwifi_controllers = NULL;
	iwifi_refresh_epoch = 0U;

	/* Registers the driver; the registry stays set up after a success. */
	error = drv_pci_driver_register(&iwifi_pci_driver);
	if (error == 0)
		iwifi_registry_initialized = 1U;

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Publishes persistent controllers after platform interrupt bring-up.
 */
void
drv_pci_intel_wifi_devices_ready(
	void)
{
	struct iwifi_pci_controller *controller;
	unsigned long enabled;
	unsigned epoch;
	int error;

	/* Starts a new refresh epoch, skipping zero. */
	enabled = spin_lock_irqsave(&iwifi_registry_lock);

	iwifi_refresh_epoch++;
	if (iwifi_refresh_epoch == 0U)
		iwifi_refresh_epoch++;
	epoch = iwifi_refresh_epoch;

	spin_unlock_irqrestore(&iwifi_registry_lock, enabled);

	/* Publishes each controller once in the epoch. */
	for (;;) {
		/* Ends when no controller is left. */
		controller = iwifi_pci_refresh_claim(epoch);
		if (controller == NULL)
			return;

		/* Publishes the controller and logs a failure. */
		error = iwifi_pci_refresh_one(controller);
		iwifi_pci_refresh_release(controller);
		if (error != 0) {
			kern_logf("intel-wifi: deferred WLAN publication "
				   "failed (%d)\n",
				   error);
		}
	}
}

/* Matches only a PCI function the device table names. */
static int
iwifi_pci_match(
	struct drv_pci_device *device,
	const struct drv_pci_id *identity)
{
	const struct intel_wifi_device *model;

	/* The identity table is not consulted. */
	(void)identity;

	/* Rejects any other function. */
	model = iwifi_pci_model(device);
	if (model == NULL)
		return DRV_PCI_MATCH_NONE;

	/* The function is an adapter of the table. */
	return DRV_PCI_MATCH_EXACT;
}

/* Retains a validated, DMA-disabled controller without waiting or I/O. */
static int
iwifi_pci_attach(
	struct drv_pci_device *device,
	const struct drv_pci_id *identity)
{
	struct iwifi_pci_controller *controller;
	struct intel_wifi_mmio_profile profile;
	const struct intel_wifi_device *model;
	const char *stage;
	void *driver_data;
	int cleanup_error;
	int error;

	/* The identity table is not consulted. */
	(void)identity;

	/* Refuses any other function. */
	model = iwifi_pci_model(device);
	if (model == NULL)
		return ENODEV;

	/* Refuses a function another driver holds. */
	driver_data = drv_pci_device_driver_data(device);
	if (driver_data != NULL)
		return EBUSY;

	/* Allocates a cleared controller. */
	controller = kern_malloc(sizeof(*controller));
	if (controller == NULL)
		return ENOMEM;
	kern_memset(controller, 0, sizeof(*controller));
	kern_memset(&profile, 0, sizeof(profile));
	controller->device = device;
	controller->model = model;
	stage = "lifecycle-lock";

	/* Initializes the locks and the first epoch. */
	error = mutex_init(&controller->lifecycle_lock, LOCK_RANK_DEVICE,
			   "Intel Wi-Fi lifecycle");
	if (error == 0) {
		spin_init(&controller->interrupt_lock, LOCK_RANK_DEVICE,
			  "Intel Wi-Fi interrupt");
		controller->hardware_epoch = 1U;
	}

	/* Chooses the transport, the transmit path and the interrupt kind. */
	if (error == 0) {
		stage = "transport";
		error = iwifi_pci_transport_select(controller);
	}

	/* Acquires the PCI lease. */
	if (error == 0) {
		stage = "pci-acquire";
		error = iwifi_pci_acquire(controller);
	}

	/* Declares the device's DMA width before any of its DMA memory is made. */
	if (error == 0) {
		stage = "dma-width";
		error = drv_pci_device_set_dma_bits(device, model->dma_bits);
	}

	/* Initializes the MMIO backend on BAR0. */
	if (error == 0) {
		stage = "mmio-backend";
		error = drv_intel_wifi_pci_mmio_backend_init(
			&controller->backend, controller->mapping.address,
			controller->mapping.size);
	}

	/* The first generation's periphery window takes 20 address bits. */
	if (error == 0 && model->transport == INTEL_WIFI_TRANS_GEN1) {
		error = drv_intel_wifi_pci_mmio_backend_narrow_prph(
			&controller->backend);
	}

	/* Derives the MMIO profile. */
	if (error == 0) {
		stage = "mmio-profile";
		error = iwifi_pci_profile(controller, &profile);
	}

	/* Initializes the MMIO layer. */
	if (error == 0) {
		stage = "mmio-init";
		error = drv_intel_wifi_mmio_init(
			&controller->mmio, drv_intel_wifi_pci_mmio_ops(),
			&controller->backend, &profile);
	}

	/* Clears the profile. */
	iwifi_pci_scrub(&profile, sizeof(profile));

	/* Binds the controller to the function. */
	if (error == 0) {
		stage = "driver-data";

		/* Records a binding that succeeded. */
		error = drv_pci_device_set_driver_data(device, controller);
		if (error == 0)
			controller->driver_data_set = 1U;
	}

	/* Lists a ready controller; publication waits for devices_ready. */
	if (error == 0) {
		controller->ready = 1U;
		iwifi_pci_list_add(controller);
		kern_logf_debug(KERN_LOG_CLASS_NET,
			   "intel-wifi: controller retained; WLAN publication "
			   "deferred\n");

		/* Succeeded. */
		return 0;
	}

	/* Logs the failed stage. */
	kern_logf("intel-wifi: attach failed stage=%s error=%d "
		   "hw-rev=%08x rf-id=%08x\n",
		   stage, error, controller->hardware_revision,
		   controller->radio_identity);

	/* Quarantines a controller whose BAR could not be released. */
	cleanup_error = iwifi_pci_release_resources(controller, error, 1);
	if (controller->bar_claimed) {
		/* Binds the quarantined controller for a checked detach. */
		error = iwifi_pci_quarantine(controller, cleanup_error);
		if (error != 0)
			return error;

		/* Succeeded: the controller stays bound in quarantine. */
		return 0;
	}

	/* Unbinds and frees the controller. */
	if (controller->driver_data_set)
		(void)drv_pci_device_set_driver_data(device, NULL);
	iwifi_pci_scrub(controller, sizeof(*controller));
	kern_free(controller);

	/* Reports the failure. */
	return cleanup_error;
}

/* Checked detach retires publication before releasing the persistent BAR. */
static int
iwifi_pci_detach(
	struct drv_pci_device *device,
	unsigned flags)
{
	struct iwifi_pci_controller *controller;
	struct net_device *net_device;
	unsigned net_live;
	int error;

	/* No detach flag changes the order. */
	(void)flags;

	/* Finds the controller, also one whose binding failed. */
	controller = drv_pci_device_driver_data(device);
	if (controller == NULL)
		controller = iwifi_pci_list_find_device(device);

	/* Refuses a function without its controller. */
	if (controller == NULL || controller->device != device)
		return ENODEV;
	mutex_lock(&controller->lifecycle_lock);

	/* Refuses a controller a refresh still owns. */
	error = iwifi_pci_list_remove(controller);
	if (error != 0) {
		mutex_unlock(&controller->lifecycle_lock);

		/* Reports the failure. */
		return error;
	}

	/* Closes the controller and takes its net device. */
	controller->ready = 0U;
	controller->operation_admission_open = 0U;
	net_device = controller->net_device;
	net_live = controller->net_live;

	mutex_unlock(&controller->lifecycle_lock);

	/* Drops the carrier. */
	if (net_device != NULL)
		(void)net_device_set_carrier(net_device, 0);

	/* Takes a live net device away. */
	if (net_device != NULL && net_live) {
		/* Reports a device that could not be taken away. */
		error = net_device_gone(net_device);
		if (error != 0)
			return error;
	}

	/* Retakes the lifecycle lock. */
	mutex_lock(&controller->lifecycle_lock);

	/* The net device is no longer live. */
	if (net_live)
		controller->net_live = 0U;

	/* Detaches the station. */
	error = iwifi_pci_graph_detach(controller);
	if (error != 0) {
		mutex_unlock(&controller->lifecycle_lock);

		/* Reports the failure. */
		return error;
	}

	/* Stops the session; a failure quarantines the controller. */
	error = iwifi_pci_session_stop(controller);
	if (error != 0) {
		controller->quarantined = 1U;
		mutex_unlock(&controller->lifecycle_lock);

		/* Reports the failure. */
		return error;
	}

	/* Releases the PCI lease; a failure quarantines the controller. */
	error = iwifi_pci_release_resources(controller, 0, 1);
	if (error != 0) {
		controller->quarantined = 1U;
		mutex_unlock(&controller->lifecycle_lock);

		/* Reports the failure. */
		return error;
	}

	/* The controller is no longer quarantined. */
	controller->quarantined = 0U;

	/* Unbinds the controller from the function. */
	if (controller->driver_data_set)
		error = drv_pci_device_set_driver_data(device, NULL);
	else
		error = 0;
	if (error != 0) {
		mutex_unlock(&controller->lifecycle_lock);

		/* Reports the failure. */
		return error;
	}

	/* Forgets the controller. */
	controller->driver_data_set = 0U;
	iwifi_pci_list_forget(controller);
	controller->device = NULL;
	controller->net_device = NULL;

	mutex_unlock(&controller->lifecycle_lock);

	/*
	 * Destroys the net device, whose release frees the controller, or
	 * frees the controller itself.
	 */
	if (net_device != NULL) {
		net_device_destroy(net_device);
	} else {
		iwifi_pci_scrub(controller, sizeof(*controller));
		kern_free(controller);
	}

	/* Succeeded. */
	return 0;
}

/*
 * Finds the device table row of a PCI function.
 *
 * The row is chosen from the vendor, device, subsystem and revision; the class
 * must be the network controller class as well.  Returns NULL for any other
 * function.
 */
static const struct intel_wifi_device *
iwifi_pci_model(
	const struct drv_pci_device *device)
{
	const struct intel_wifi_device *model;
	uint32_t pci_class;
	uint16_t vendor;
	uint16_t product;
	uint16_t subvendor;
	uint16_t subproduct;
	uint8_t revision;

	/* Rejects a missing function. */
	if (device == NULL)
		return NULL;

	/* Looks the function's identity up in the device table. */
	vendor = drv_pci_device_vendor(device);
	product = drv_pci_device_product(device);
	subvendor = drv_pci_device_subvendor(device);
	subproduct = drv_pci_device_subproduct(device);
	revision = drv_pci_device_revision(device);
	model = drv_intel_wifi_device_match(vendor, product, subvendor,
					    subproduct, revision);
	if (model == NULL)
		return NULL;

	/* Rejects another class. */
	pci_class = drv_pci_device_class(device);
	if ((pci_class & IWIFI_PCI_CLASS_MASK) != IWIFI_PCI_CLASS)
		return NULL;

	/* The function is an adapter of the table. */
	return model;
}

/* Reports the smallest BAR0 that covers the registers of the transport. */
static size_t
iwifi_pci_bar_minimum(
	const struct intel_wifi_device *model)
{
	/* The first generation decodes 8 KiB and has no MSI-X registers. */
	if (model->transport == INTEL_WIFI_TRANS_GEN1)
		return IWIFI_BAR0_MINIMUM_SIZE_GEN1;

	/* The AX210 generation reaches its MSI-X registers past 8 KiB. */
	return IWIFI_BAR0_MINIMUM_SIZE_GEN2;
}

/* Validates BAR0 before PCI decode or MMIO is changed. */
static int
iwifi_pci_bar_validate(
	const struct drv_pci_bar *bar,
	size_t minimum)
{
	/* Refuses a missing BAR. */
	if (bar == NULL)
		return EINVAL;

	/* Refuses a BAR that is not memory. */
	if (bar->type != DRV_PCI_BAR_MEMORY32 &&
	    bar->type != DRV_PCI_BAR_MEMORY64) {
		return ENODEV;
	}

	/* Refuses a BAR smaller than the registers the driver uses. */
	if (bar->size < minimum)
		return ENODEV;

	/* Succeeded. */
	return 0;
}

/* Reads one naturally aligned identity CSR from retained BAR0. */
static uint32_t
iwifi_pci_read32(
	const struct iwifi_pci_controller *controller,
	unsigned offset)
{
	volatile uint8_t *registers;
	uint32_t value;

	/* Reads the register and orders later reads after it. */
	registers = controller->mapping.address;
	value = *(volatile uint32_t *)(registers + offset);
	kern_io_read_barrier();

	/* Reports the value. */
	return value;
}

/* Validates the MAC and radio identities against the adapter's table row. */
static int
iwifi_pci_hardware_validate(
	const struct intel_wifi_device *model,
	uint32_t hardware_revision,
	uint32_t radio_identity)
{
	int belongs;

	/* Refuses silicon or a radio the row does not describe. */
	belongs = drv_intel_wifi_device_hardware_check(
		model, hardware_revision, radio_identity);
	if (!belongs)
		return ENODEV;

	/* The registers belong to the row. */
	return 0;
}

/* Derives the already validated private MMIO profile. */
static int
iwifi_pci_profile(
	struct iwifi_pci_controller *controller,
	struct intel_wifi_mmio_profile *profile)
{

	/* Refuses missing arguments. */
	if (controller == NULL || profile == NULL)
		return EINVAL;

	/* Describes the MAC, the radio and the periphery base of the row. */
	kern_memset(profile, 0, sizeof(*profile));
	profile->mac_type = drv_intel_wifi_device_mac_type(
		controller->hardware_revision);
	profile->rf_type = INTEL_WIFI_MMIO_RF_GF;
	profile->upper_cpu_prph_base = controller->model->umac_prph_offset;

	/*
	 * Names the family of a first-generation device, its radio as read,
	 * and the 8000 family's wait after the init-done request.
	 */
	if (controller->model->transport == INTEL_WIFI_TRANS_GEN1) {
		profile->family = controller->model->family;
		profile->rf_type = drv_intel_wifi_device_radio_type(
			controller->radio_identity);
		if (controller->model->family == INTEL_WIFI_FAMILY_8000)
			profile->init_done_settle_us = IWIFI_8000_INIT_DONE_SETTLE_US;
	}

	/*
	 * A row that chooses its board variant gives its family, register
	 * set and station-address base; the radio stays open until the
	 * refresh has read it and bound the variant's radio.
	 */
	if (controller->model->chooses_variant != 0U) {
		profile->family = controller->model->family;
		profile->rf_type = INTEL_WIFI_ANY;
		profile->register_set = controller->model->register_set;
		profile->mac_address_csr = controller->model->mac_address_csr;
	}

	/* Succeeded. */
	return 0;
}

/* Acquires the persistent BAR/decode lease with bus mastering disabled. */
static int
iwifi_pci_acquire(
	struct iwifi_pci_controller *controller)
{
	struct drv_pci_bar bar;
	uint16_t command;
	size_t minimum;
	int error;

	/* Claims BAR0. */
	error = drv_pci_device_claim_bar(controller->device, 0U);
	if (error != 0)
		return error;
	controller->bar_claimed = 1U;

	/* Reads BAR0. */
	error = drv_pci_device_bar(controller->device, 0U, &bar);
	if (error != 0)
		return error;

	/* Validates BAR0 and remembers it. */
	minimum = iwifi_pci_bar_minimum(controller->model);
	error = iwifi_pci_bar_validate(&bar, minimum);
	if (error != 0) {
		/* Names the BAR the adapter offered. */
		kern_logf("intel-wifi: BAR0 refused type=%u size=%08x:%08x "
			  "minimum=%08x\n",
			  (unsigned)bar.type, (uint32_t)(bar.size >> 32),
			  (uint32_t)bar.size, (uint32_t)minimum);
		return error;
	}
	controller->original_bar = bar;
	controller->original_bar_valid = 1U;

	/* Saves the enable state for the release. */
	error = drv_pci_device_save_enable_state(controller->device,
						 &controller->enable_state);
	if (error != 0)
		return error;
	controller->state_saved = 1U;

	/* Turns bus mastering off; the mapper may move BAR0 from here on. */
	error = drv_pci_device_set_bus_master(controller->device, false);
	if (error != 0)
		return error;
	controller->bar_may_have_moved = 1U;

	/* Maps BAR0 uncached. */
	error = drv_pci_device_map_bar(controller->device, 0U,
				       DRV_PCI_MAP_READ | DRV_PCI_MAP_WRITE |
					       DRV_PCI_MAP_NOCACHE,
				       &controller->mapping);
	if (error != 0)
		return error;
	controller->bar_mapped = 1U;

	/* Refuses a mapping that is missing, not memory, or of a bad size. */
	if (controller->mapping.address == NULL ||
	    (controller->mapping.type != DRV_PCI_BAR_MEMORY32 &&
	     controller->mapping.type != DRV_PCI_BAR_MEMORY64) ||
	    controller->mapping.size < minimum ||
	    controller->mapping.size > bar.size) {
		return EIO;
	}

	/* Enables memory decode with bus mastering still off. */
	error = drv_pci_device_enable_memory(controller->device);
	if (error == 0) {
		error = drv_pci_device_set_bus_master(controller->device,
						      false);
	}

	/* Reads the command register back. */
	if (error == 0) {
		error = drv_pci_device_config_read16(
			controller->device, IWIFI_PCI_COMMAND, &command);
	}

	/* Reports a failed step. */
	if (error != 0)
		return error;

	/* Refuses decode that is off or bus mastering that is on. */
	if ((command & IWIFI_PCI_COMMAND_MEMORY) == 0U ||
	    (command & IWIFI_PCI_COMMAND_MASTER) != 0U) {
		return EIO;
	}

	/* Reads the identity registers and validates them. */
	controller->hardware_revision =
		iwifi_pci_read32(controller, IWIFI_CSR_SILICON_REVISION);
	controller->radio_identity =
		iwifi_pci_read32(controller, IWIFI_CSR_RADIO_IDENTITY);
	error = iwifi_pci_hardware_validate(
		controller->model, controller->hardware_revision,
		controller->radio_identity);
	if (error != 0)
		return error;

	/* Succeeded: the lease is held. */
	return 0;
}

/* Restores BAR0 if the host mapper assigned a temporary MMIO address. */
static int
iwifi_pci_restore_bar(
	struct iwifi_pci_controller *controller)
{
	struct drv_pci_bar current_bar;
	int error;

	/* Nothing to restore when BAR0 cannot have moved. */
	if (!controller->bar_may_have_moved)
		return 0;

	/* Refuses a restore without the original BAR. */
	if (!controller->original_bar_valid)
		return EIO;

	/* Reads BAR0. */
	error = drv_pci_device_bar(controller->device, 0U, &current_bar);
	if (error != 0)
		return error;

	/* Assigns the original address back to a moved BAR0. */
	if (current_bar.bus_address != controller->original_bar.bus_address) {
		/* Reports a failed assignment. */
		error = drv_pci_device_assign_bar(
			controller->device, 0U,
			controller->original_bar.bus_address);
		if (error != 0)
			return error;
	}

	/* Succeeded: BAR0 is where it was. */
	controller->bar_may_have_moved = 0U;
	controller->original_bar_valid = 0U;
	return 0;
}

/* Releases the PCI lease in reverse order, optionally retaining for retry. */
static int
iwifi_pci_release_resources(
	struct iwifi_pci_controller *controller,
	int result,
	int retain_on_failure)
{
	int bar_error;
	int quiesce_error;
	int restore_error;

	/* No restore has failed yet. */
	bar_error = 0;
	restore_error = 0;

	/* Unmaps BAR0. */
	if (controller->bar_mapped) {
		drv_pci_device_unmap_bar(controller->device,
					 &controller->mapping);
		controller->bar_mapped = 0U;
	}

	/* Restores BAR0 and then the enable state. */
	bar_error = iwifi_pci_restore_bar(controller);
	if (bar_error == 0 && controller->state_saved) {
		/* Forgets the saved state once it is restored. */
		restore_error = drv_pci_device_restore_enable_state(
			controller->device, &controller->enable_state);
		if (restore_error == 0)
			controller->state_saved = 0U;
	}

	/* A failed restore turns bus mastering off and may keep the lease. */
	if (bar_error != 0 || restore_error != 0) {
		/* A failed turn-off replaces a success. */
		quiesce_error = drv_pci_device_set_bus_master(
			controller->device, false);
		if (result == 0 && quiesce_error != 0)
			result = quiesce_error;

		/*
		 * Keeps BAR0 claimed for a retry, reporting the first failure.
		 */
		if (retain_on_failure) {
			/* Reports a failed BAR restore. */
			if (bar_error != 0)
				return bar_error;

			/* Reports a failed state restore. */
			return restore_error;
		}
	}

	/* Releases BAR0. */
	if (controller->bar_claimed) {
		drv_pci_device_release_bar(controller->device, 0U);
		controller->bar_claimed = 0U;
	}

	/* Reports a failed BAR restore. */
	if (bar_error != 0)
		return bar_error;

	/* Reports a failed state restore. */
	if (restore_error != 0)
		return restore_error;

	/* Reports the caller's result. */
	if (result != 0)
		return result;

	/* Succeeded. */
	return 0;
}

/* Keeps an incompletely restored controller bound for checked detach retry. */
static int
iwifi_pci_quarantine(
	struct iwifi_pci_controller *controller,
	int failure)
{
	uint16_t command;
	int error;

	/* The controller admits nothing from here on. */
	controller->ready = 0U;
	controller->quarantined = 1U;

	/* Turns bus mastering off and reads the command register back. */
	error = drv_pci_device_set_bus_master(controller->device, false);
	if (error == 0) {
		error = drv_pci_device_config_read16(
			controller->device, IWIFI_PCI_COMMAND, &command);
	}

	/* A master bit still set is an I/O failure; a failure is reported. */
	if (error == 0 && (command & IWIFI_PCI_COMMAND_MASTER) != 0U)
		error = EIO;
	if (error != 0)
		failure = error;

	/* Binds the controller to the function, if not yet. */
	if (!controller->driver_data_set) {
		/* Records a binding that succeeded. */
		error = drv_pci_device_set_driver_data(controller->device,
						       controller);
		if (error == 0)
			controller->driver_data_set = 1U;
	}

	/* Lists the controller so that detach finds it. */
	iwifi_pci_list_add(controller);
	kern_logf("intel-wifi: controller restoration quarantined (%d)\n",
		   failure);

	/* Returning success is intentional: the PCI core must bind detach. */
	return 0;
}

/* Publishes one persistent controller to the refresh registry. */
static void
iwifi_pci_list_add(
	struct iwifi_pci_controller *controller)
{
	unsigned long enabled;

	/* Links the controller at the head of the registry. */
	enabled = spin_lock_irqsave(&iwifi_registry_lock);

	controller->next = iwifi_controllers;
	iwifi_controllers = controller;
	controller->listed = 1U;

	spin_unlock_irqrestore(&iwifi_registry_lock, enabled);
}

/* Retires a controller from admission unless refresh still owns it. */
static int
iwifi_pci_list_remove(
	struct iwifi_pci_controller *controller)
{
	unsigned long enabled;

	/* Refuses a controller a refresh still owns. */
	enabled = spin_lock_irqsave(&iwifi_registry_lock);
	if (controller->refresh_busy) {
		spin_unlock_irqrestore(&iwifi_registry_lock, enabled);

		/* Reports the failure. */
		return EBUSY;
	}

	/* Marks the controller as detaching. */
	if (!controller->detaching)
		controller->detaching = 1U;

	spin_unlock_irqrestore(&iwifi_registry_lock, enabled);

	/* Succeeded. */
	return 0;
}

/* Forgets a fully restored controller immediately before final release. */
static void
iwifi_pci_list_forget(
	struct iwifi_pci_controller *controller)
{
	struct iwifi_pci_controller **link;
	unsigned long enabled;

	/* Walks the registry under its lock. */
	enabled = spin_lock_irqsave(&iwifi_registry_lock);

	/* Unlinks the controller. */
	for (link = &iwifi_controllers; *link != NULL; link = &(*link)->next) {
		/* Skips any other controller. */
		if (*link != controller)
			continue;

		/* Unlinks this one. */
		*link = controller->next;
		controller->next = NULL;
		controller->listed = 0U;
		break;
	}

	spin_unlock_irqrestore(&iwifi_registry_lock, enabled);
}

/* Recovers a quarantined controller whose PCI driver-data write failed. */
static struct iwifi_pci_controller *
iwifi_pci_list_find_device(
	struct drv_pci_device *device)
{
	struct iwifi_pci_controller *controller;
	unsigned long enabled;

	/* Walks the registry under its lock. */
	enabled = spin_lock_irqsave(&iwifi_registry_lock);

	/* Looks for the controller of the function. */
	for (controller = iwifi_controllers; controller != NULL;
	     controller = controller->next) {
		/* Stops at the controller of the function. */
		if (controller->device == device)
			break;
	}

	spin_unlock_irqrestore(&iwifi_registry_lock, enabled);

	/* Reports the controller, or NULL. */
	return controller;
}

/* Claims one unpublished controller exactly once in this refresh epoch. */
static struct iwifi_pci_controller *
iwifi_pci_refresh_claim(
	unsigned epoch)
{
	struct iwifi_pci_controller *controller;
	unsigned long enabled;

	/* Walks the registry under its lock. */
	enabled = spin_lock_irqsave(&iwifi_registry_lock);

	/* Looks for a ready, unpublished controller not yet seen. */
	for (controller = iwifi_controllers; controller != NULL;
	     controller = controller->next) {
		/* Skips a controller that cannot be published now. */
		if (controller->detaching ||
		    controller->refresh_busy ||
		    !controller->ready ||
		    controller->quarantined ||
		    controller->station_attached ||
		    controller->refresh_epoch == epoch) {
			continue;
		}

		/* Claims this one for the epoch. */
		controller->refresh_epoch = epoch;
		controller->refresh_busy = 1U;
		break;
	}

	spin_unlock_irqrestore(&iwifi_registry_lock, enabled);

	/* Reports the claimed controller, or NULL. */
	return controller;
}

/* Releases the registry lease after MMIO and publication have finished. */
static void
iwifi_pci_refresh_release(
	struct iwifi_pci_controller *controller)
{
	unsigned long enabled;

	/* Ends the refresh's ownership. */
	enabled = spin_lock_irqsave(&iwifi_registry_lock);

	controller->refresh_busy = 0U;

	spin_unlock_irqrestore(&iwifi_registry_lock, enabled);
}

/*
 * Reads the identity of a powered device whose row chooses a board variant,
 * logs it, and binds the variant and its radio to the controller.
 *
 * The caller holds the lifecycle lock and has powered the MAC.  A board no
 * variant takes gets a second log line and ENODEV, so that the caller stops
 * the device and publishes no station.
 *
 * Procedure referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/trans.c
 * (iwl_pci_gen1_2_probe: the order of the identity reads and of the firmware
 * name choice).
 */
static int
iwifi_pci_identify(
	struct iwifi_pci_controller *controller)
{
	char prefix[INTEL_WIFI_DEVICE_FIRMWARE_NAME_MAX];
	struct intel_wifi_mmio_identity identity;
	const struct intel_wifi_variant *variant;
	struct drv_pci_address address;
	const char *resource;
	const char *variant_name;
	uint16_t radio_type;
	uint16_t vendor;
	uint16_t product;
	uint16_t subvendor;
	uint16_t subproduct;
	uint8_t revision;
	uint8_t mac_step;
	int error;

	/* Reads the identity words under a wake hold. */
	error = drv_intel_wifi_mmio_read_identity(&controller->mmio,
						  &identity);
	if (error != INTEL_WIFI_MMIO_OK)
		return error;

	/* Normalises the MAC step and names the firmware Linux would look for. */
	mac_step = drv_intel_wifi_device_mac_step(identity.hardware_revision,
						  identity.cnv_id);
	error = drv_intel_wifi_device_firmware_prefix(
		identity.hardware_revision, mac_step, identity.radio_identity,
		prefix, sizeof(prefix));
	if (error != 0) {
		prefix[0] = '-';
		prefix[1] = '\0';
	}

	/*
	 * Looks the board up.  A radio type of zero is a radio that did not
	 * answer, so no variant takes it.
	 */
	variant = NULL;
	radio_type = drv_intel_wifi_device_radio_type(identity.radio_identity);
	if (radio_type != 0U) {
		variant = drv_intel_wifi_variant_find(
			controller->model, identity.hardware_revision,
			identity.cnv_id, identity.radio_identity);
	}

	/* Names the Sc resource wait; the other families have none. */
	resource = "-";
	if (controller->model->family == INTEL_WIFI_FAMILY_SC) {
		resource = "0";
		if (identity.resource_ready != 0U)
			resource = "1";
	}
	variant_name = "none";
	if (variant != NULL)
		variant_name = variant->name;

	/* Reads the PCI identity the log names the board by. */
	drv_pci_device_address(controller->device, &address);
	vendor = drv_pci_device_vendor(controller->device);
	product = drv_pci_device_product(controller->device);
	subvendor = drv_pci_device_subvendor(controller->device);
	subproduct = drv_pci_device_subproduct(controller->device);
	revision = drv_pci_device_revision(controller->device);

	/* Logs the identity, whether or not a variant was found. */
	kern_logf_debug(KERN_LOG_CLASS_NET,
		   "intel-wifi: %02x:%02x.%x id %04x:%04x sub %04x:%04x "
		   "rev %02x hw_rev %08x rf_id %08x cnv %08x crf %08x "
		   "wfpm %08x resource %s firmware %s variant %s\n",
		   (unsigned)address.bus, (unsigned)address.device,
		   (unsigned)address.function, (unsigned)vendor,
		   (unsigned)product, (unsigned)subvendor,
		   (unsigned)subproduct, (unsigned)revision,
		   (unsigned)identity.hardware_revision,
		   (unsigned)identity.radio_identity,
		   (unsigned)identity.cnv_id, (unsigned)identity.crf_id,
		   (unsigned)identity.wfpm_id, resource, prefix, variant_name);

	/* Refuses a board no variant takes; the station is not published. */
	if (variant == NULL) {
		kern_logf("intel-wifi: %02x:%02x.%x no firmware variant for "
			   "this board (%04x:%04x, hw_rev %08x, rf_id %08x); "
			   "not attached\n",
			   (unsigned)address.bus, (unsigned)address.device,
			   (unsigned)address.function, (unsigned)vendor,
			   (unsigned)product,
			   (unsigned)identity.hardware_revision,
			   (unsigned)identity.radio_identity);
		return ENODEV;
	}

	/* Binds the variant's radio to the MMIO profile. */
	error = drv_intel_wifi_mmio_bind_radio(&controller->mmio,
					       variant->rf_type);
	if (error != INTEL_WIFI_MMIO_OK)
		return EIO;

	/* Remembers the variant and the identity the boot paths use. */
	controller->variant = variant;
	controller->identity = identity;

	/* Succeeded: the controller knows its board variant. */
	return 0;
}

/* Reads identity under NIC ownership, stops again, then publishes once. */
static int
iwifi_pci_refresh_one(
	struct iwifi_pci_controller *controller)
{
	uint8_t mac_address[IWIFI_MAC_ADDRESS_SIZE];
	uint32_t raw_address[2];
	int hardware_attempted;
	int error;
	int stop_error;

	/* Starts from a cleared address under the lifecycle lock. */
	kern_memset(mac_address, 0, sizeof(mac_address));
	raw_address[0] = 0U;
	raw_address[1] = 0U;
	mutex_lock(&controller->lifecycle_lock);

	hardware_attempted = 0;

	/* Refuses an unusable controller; retires a partial shell first. */
	if (controller->detaching ||
	    !controller->ready ||
	    controller->quarantined) {
		error = ENODEV;
	} else {
		error = iwifi_pci_partial_discard(controller);
	}

	/* Takes ownership of the device. */
	if (error == 0) {
		hardware_attempted = 1;
		error = drv_intel_wifi_mmio_take_ownership(&controller->mmio);
	}

	/* Resets and powers the MAC, then reads its address. */
	if (error == INTEL_WIFI_MMIO_OK)
		error = drv_intel_wifi_mmio_sw_reset(&controller->mmio);
	if (error == INTEL_WIFI_MMIO_OK)
		error = drv_intel_wifi_mmio_apm_init(&controller->mmio);

	/* A row that chooses its board variant reads the identity first. */
	if (error == INTEL_WIFI_MMIO_OK &&
	    controller->model->chooses_variant != 0U) {
		error = iwifi_pci_identify(controller);
	}
	if (error == INTEL_WIFI_MMIO_OK &&
	    controller->model->transport == INTEL_WIFI_TRANS_GEN1) {
		/* The first generation keeps the fused address in the periphery. */
		error = drv_intel_wifi_mmio_read_mac_prph(&controller->mmio,
							  INTEL_WIFI_GEN1_PRPH_WFMP_MAC_0,
							  INTEL_WIFI_GEN1_PRPH_WFMP_MAC_1,
							  mac_address,
							  raw_address);
		if (error == INTEL_WIFI_MMIO_INVALID) {
			kern_logf("intel-wifi: no usable station address "
				   "wfmp=%08x %08x\n",
				   (unsigned)raw_address[0],
				   (unsigned)raw_address[1]);
		}
	} else if (error == INTEL_WIFI_MMIO_OK) {
		/* The newer families keep it in the CSR space. */
		error = drv_intel_wifi_mmio_read_mac(&controller->mmio,
						      mac_address);
	}

	/* Stops a touched device and publishes the station. */
	stop_error = INTEL_WIFI_MMIO_OK;
	if (hardware_attempted)
		stop_error = drv_intel_wifi_mmio_stop(&controller->mmio);
	if (error == INTEL_WIFI_MMIO_OK && stop_error != INTEL_WIFI_MMIO_OK)
		error = stop_error;
	if (error == INTEL_WIFI_MMIO_OK)
		error = iwifi_pci_publish(controller, mac_address);
	iwifi_pci_scrub(mac_address, sizeof(mac_address));

	mutex_unlock(&controller->lifecycle_lock);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Transactionally publishes an administratively-down WLAN station graph. */
static int
iwifi_pci_publish(
	struct iwifi_pci_controller *controller,
	const uint8_t mac_address[IWIFI_MAC_ADDRESS_SIZE])
{
	struct wlan_scan_profile profile;
	struct net_device *device;
	struct wlan_station *station;
	const char *adapter;
	unsigned index;
	int error;
	int gone_error;

	/* Describes the net device. */
	device = net_device_alloc();
	if (device == NULL)
		return ENOSPC;
	device->flags = NET_DEVICE_BROADCAST | NET_DEVICE_MULTICAST;
	device->mtu = IWIFI_MTU;
	kern_memcpy(device->hwaddr, mac_address, IWIFI_MAC_ADDRESS_SIZE);
	device->hwaddr_len = IWIFI_MAC_ADDRESS_SIZE;
	device->capabilities = NET_DEVICE_CAP_WLAN;
	device->ops = &iwifi_net_ops;
	device->driver_data = controller;
	error = ENOSPC;

	/* Creates it under the first free name wlan0, wlan1, and so on. */
	for (index = 0U; index < NET_DEVICE_MAX; index++) {
		kern_memcpy(device->name, "wlan", 4U);
		device->name[4] = (char)('0' + index);
		device->name[5] = '\0';

		/* Stops at any outcome but a name in use. */
		error = net_device_create(device);
		if (error != EEXIST)
			break;
	}

	/* Destroys a device that could not be created. */
	if (error != 0) {
		device->driver_data = NULL;
		net_device_destroy(device);

		/* Reports the failure. */
		return error;
	}

	/* Records the device. */
	controller->net_device = device;
	controller->net_live = 1U;
	station = NULL;

	/* Drops the carrier and attaches the station. */
	error = net_device_set_carrier(device, 0);
	if (error == 0) {
		iwifi_pci_scan_profile(&profile);
		error = wlan_station_attach(device, &iwifi_radio_ops,
					    controller, &profile, &station);
	} else {
		kern_memset(&profile, 0, sizeof(profile));
	}

	/* Clears the profile. */
	iwifi_pci_scrub(&profile, sizeof(profile));

	/* A missing station is an I/O failure; a failure retires the shell. */
	if (error == 0 && station == NULL)
		error = EIO;
	if (error != 0) {
		/* Reports a shell that could not be retired. */
		gone_error = iwifi_pci_partial_discard(controller);
		if (gone_error != 0)
			return gone_error;

		/* Reports the failure. */
		return error;
	}

	/* Records the published station. */
	controller->station = station;
	controller->station_attached = 1U;

	/* Says which adapter the interface is; a row without variants names itself. */
	adapter = controller->model->name;
	if (controller->variant != NULL)
		adapter = controller->variant->name;
	kern_logf("%s: %s\n", device->name, adapter);

	/* Succeeded: the station is published. */
	return 0;
}

/* Builds the deliberately passive, fixed 2.4-GHz channel 1--11 profile. */
static void
iwifi_pci_scan_profile(
	struct wlan_scan_profile *profile)
{
	unsigned channel;

	/* Starts from an empty profile of the passive channels. */
	kern_memset(profile, 0, sizeof(*profile));
	profile->channel_count = IWIFI_PASSIVE_CHANNEL_COUNT;

	/* Describes each channel and its center frequency. */
	for (channel = 1U; channel <= profile->channel_count; channel++) {
		profile->channels[channel - 1U].channel = channel;
		profile->channels[channel - 1U].center_frequency_mhz =
			2407U + channel * 5U;
	}
}

/* Retires an unpublished net-device shell before a publication retry. */
static int
iwifi_pci_partial_discard(
	struct iwifi_pci_controller *controller)
{
	struct net_device *device;
	unsigned net_live;
	int error;

	/* A published station is not a partial shell. */
	if (controller->station_attached || controller->station != NULL)
		return 0;

	/* Nothing to retire without a net device. */
	device = controller->net_device;
	if (device == NULL)
		return 0;
	net_live = controller->net_live;

	mutex_unlock(&controller->lifecycle_lock);

	/* Drops the carrier outside the lock. */
	(void)net_device_set_carrier(device, 0);

	/* Takes a live device away before retiring it. */
	if (net_live) {
		/* Reports a device that could not be taken away. */
		error = net_device_gone(device);
		mutex_lock(&controller->lifecycle_lock);
		if (error != 0)
			return error;
		controller->net_live = 0U;
	} else {
		mutex_lock(&controller->lifecycle_lock);
	}

	/* Detaches the device from the controller. */
	device->driver_data = NULL;
	controller->net_device = NULL;

	mutex_unlock(&controller->lifecycle_lock);

	/* Destroys the device outside the lock. */
	net_device_destroy(device);
	mutex_lock(&controller->lifecycle_lock);

	/* Succeeded. */
	return 0;
}

/* Returns the deadline of a lifecycle join, saturating the clock. */
static uint64_t
iwifi_pci_lifecycle_deadline(
	void)
{
	uint64_t now;

	/* Saturates a deadline beyond the clock. */
	now = clock_ticks();
	if (now > UINT64_MAX - IWIFI_LIFECYCLE_JOIN_TICKS)
		return UINT64_MAX;

	/* Reports the deadline. */
	return now + IWIFI_LIFECYCLE_JOIN_TICKS;
}

/* Pins the common station while the lifecycle lock excludes retirement. */
static int
iwifi_pci_station_pin_locked(
	struct iwifi_pci_controller *controller,
	struct wlan_station **station)
{
	/* Refuses missing arguments. */
	if (controller == NULL || station == NULL)
		return EINVAL;
	*station = NULL;

	/* Refuses a controller without a station. */
	if (!controller->station_attached || controller->station == NULL)
		return ENODEV;

	/* Refuses a count that would overflow. */
	if (controller->operations_active == UINT_MAX)
		return EOVERFLOW;

	/* Succeeded: counts the operation and reports the station. */
	controller->operations_active++;
	*station = controller->station;
	return 0;
}

/* Pins the common station across a deliberate lifecycle-lock drop. */
static int
iwifi_pci_operation_enter_locked(
	struct iwifi_pci_controller *controller,
	struct wlan_station **station)
{
	int result;

	/* Refuses missing arguments. */
	if (controller == NULL || station == NULL)
		return EINVAL;
	*station = NULL;

	/* Refuses a controller that does not admit operations. */
	if (!controller->operation_admission_open ||
	    !controller->station_attached ||
	    controller->station == NULL) {
		return ENODEV;
	}

	/* Pins the station. */
	result = iwifi_pci_station_pin_locked(controller, station);
	if (result != 0)
		return result;

	/* Succeeded: *station is pinned. */
	return 0;
}

/* Ends an operation entered with iwifi_pci_operation_enter_locked(). */
static void
iwifi_pci_operation_leave_locked(
	struct iwifi_pci_controller *controller)
{
	/* An unbalanced leave is a driver bug. */
	if (controller == NULL || controller->operations_active == 0U)
		__builtin_trap();

	/* Ends the operation. */
	controller->operations_active--;
}

/* Joins callers that already copied the station pointer before retirement. */
static int
iwifi_pci_operations_join_locked(
	struct iwifi_pci_controller *controller,
	uint64_t deadline)
{
	uint64_t now;

	/* Refuses missing arguments and an unset deadline. */
	if (controller == NULL || deadline == 0U)
		return EINVAL;

	/* Waits, with the lock dropped, until no operation is active. */
	while (controller->operations_active != 0U) {
		/* The deadline passed. */
		now = clock_ticks();
		if (now >= deadline)
			return ETIMEDOUT;

		/* Lets the operations run. */
		mutex_unlock(&controller->lifecycle_lock);
		kern_thread_yield();
		mutex_lock(&controller->lifecycle_lock);
	}

	/* Succeeded. */
	return 0;
}

/* Common close is a checked admission join and may need a bounded retry. */
static int
iwifi_pci_station_close_wait(
	struct wlan_station *station,
	uint64_t deadline)
{
	uint64_t now;
	int result;

	/* Refuses a missing station and an unset deadline. */
	if (station == NULL || deadline == 0U)
		return ENODEV;

	/* Retries a busy close until the deadline. */
	for (;;) {
		/* A closed station ends the wait. */
		result = wlan_station_close(station);
		if (result == 0)
			return 0;

		/* Reports any failure other than a busy station. */
		if (result != EBUSY)
			return result;

		/* The deadline passed. */
		now = clock_ticks();
		if (now >= deadline)
			return ETIMEDOUT;
		kern_thread_yield();
	}
}

/* Records one uncertain live-runtime failure for the poll recovery owner. */
static void
iwifi_pci_recovery_latch_locked(
	struct iwifi_pci_controller *controller,
	int error)
{
	/* Nothing to latch without a controller. */
	if (controller == NULL)
		return;

	/* Latches the first error, or EIO for none, and its connection. */
	if (!controller->recovery_pending && !controller->recovery_running) {
		/* Keeps a positive error; any other becomes EIO. */
		if (error > 0)
			controller->recovery_error = error;
		else
			controller->recovery_error = EIO;
		controller->recovery_generation =
			controller->connection_generation;
		controller->recovery_pending = 1U;
		kern_logf("intel-wifi: recovery latched error=%d "
			   "generation=%u\n",
			   controller->recovery_error,
			   (unsigned)controller->recovery_generation);
	}

	/* Closes admission until the recovery has run. */
	controller->operation_admission_open = 0U;

	/* Asks for a poll, which runs the recovery. */
	if (controller->net_device != NULL)
		net_device_schedule_poll(controller->net_device);
}

/*
 * Stops the device of an uncertain epoch, then hands the lost link to the
 * common layer.
 *
 * The firmware of the epoch may be dead, so no command is sent to it: the
 * device is reset first, and the key and association inverses that the link
 * loss then runs only forget host state.  Sending them first would wait out
 * a command timeout on a firmware that cannot answer and fail the stop that
 * follows.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/mac80211.c
 * (iwl_mvm_restart_cleanup): stops the device first and forgets the
 * interface, context and key state without sending a command.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-trans.c
 * (iwl_trans_send_cmd): refuses every host command at once while the
 * firmware is in error.
 */
static int
iwifi_pci_recovery_run_locked(
	struct iwifi_pci_controller *controller)
{
	struct net_device *device;
	struct wlan_station *station;
	uint64_t deadline;
	uint64_t generation;
	int carrier_error;
	int join_error;
	int link_error;
	int pin_error;
	int stop_error;
	int failure;

	/* Refuses a missing controller. */
	if (controller == NULL)
		return EINVAL;

	/* Takes the latched error, or EIO for none. */
	if (controller->recovery_error > 0)
		failure = controller->recovery_error;
	else
		failure = EIO;

	/* Takes the latched connection, or the current one. */
	if (controller->recovery_generation != 0U)
		generation = controller->recovery_generation;
	else
		generation = controller->connection_generation;

	/* Closes admission and joins the operations in flight. */
	controller->operation_admission_open = 0U;
	deadline = iwifi_pci_lifecycle_deadline();
	join_error = iwifi_pci_operations_join_locked(controller, deadline);
	device = controller->net_device;

	/* Retries later when an operation is still in flight. */
	if (join_error != 0) {
		/*
		 * The active lease may still be inside common->radio code. Keep
		 * every DMA owner intact and retry from a later poll rather
		 * than racing a reset or release against that caller.
		 */
		mutex_unlock(&controller->lifecycle_lock);
		carrier_error = 0;
		if (device != NULL)
			carrier_error = net_device_set_carrier(device, 0);
		mutex_lock(&controller->lifecycle_lock);

		/* Logs a carrier that could not be dropped. */
		if (carrier_error != 0 && carrier_error != ENODEV) {
			kern_logf("intel-wifi: recovery carrier-down failed "
				   "(%d)\n",
				   carrier_error);
		}

		/* Logs the join that failed. */
		kern_logf("intel-wifi: recovery operation join failed (%d)\n",
			   join_error);

		/* Failed: a later poll retries. */
		return join_error;
	}

	/* Takes the recovery; no command goes to this epoch's firmware now. */
	controller->recovery_pending = 0U;
	controller->recovery_error = 0;
	controller->recovery_generation = 0U;
	controller->recovery_running = 1U;
	controller->firmware_halted = 1U;

	/* Stops the device before anything is reported. */
	stop_error = iwifi_pci_session_stop(controller);
	if (stop_error != 0)
		controller->quarantined = 1U;
	else
		controller->quarantined = 0U;

	/* Defers a failed stop to the retirement owner. */
	if (stop_error != 0) {
		/*
		 * An inactive, quarantined runtime cannot drive another poll
		 * retry.
		 */
		iwifi_pci_stop_defer_locked(controller, stop_error);
		kern_logf("intel-wifi: fatal poll cleanup failed (%d)\n",
			   stop_error);
	}

	/* Pins the station of a connection. */
	station = NULL;
	pin_error = 0;
	if (generation != 0U)
		pin_error = iwifi_pci_station_pin_locked(controller, &station);

	mutex_unlock(&controller->lifecycle_lock);

	/* Drops the carrier and reports the link loss. */
	carrier_error = 0;
	if (device != NULL)
		carrier_error = net_device_set_carrier(device, 0);
	link_error = 0;
	if (station != NULL) {
		link_error = wlan_station_report_link_loss(station, generation,
							   failure);
	}

	/* Retakes the lifecycle lock. */
	mutex_lock(&controller->lifecycle_lock);

	/* Unpins the station. */
	if (station != NULL)
		iwifi_pci_operation_leave_locked(controller);
	controller->recovery_running = 0U;

	/* Logs a failed pin. */
	if (pin_error != 0 && pin_error != ENODEV) {
		kern_logf("intel-wifi: recovery station pin failed (%d)\n",
			   pin_error);
	}

	/* Logs a carrier that could not be dropped. */
	if (carrier_error != 0 && carrier_error != ENODEV) {
		kern_logf("intel-wifi: recovery carrier-down failed (%d)\n",
			   carrier_error);
	}

	/* Logs a link loss the station did not take. */
	if (link_error != 0 &&
	    link_error != ESTALE &&
	    link_error != ENODEV &&
	    link_error != ENOTCONN &&
	    link_error != EALREADY) {
		kern_logf(
			"intel-wifi: recovery link retirement failed (%d)\n",
			link_error);
	}

	/*
	 * The device is still up: the epoch is started again from the WLAN
	 * retirement thread, after a deferred stop when one is owed, so the
	 * interface does not stay down until the user cycles it.
	 */
	iwifi_pci_reopen_request_locked(controller);

	/* Reports a failed stop first. */
	if (stop_error != 0)
		return stop_error;

	/* Reports the failure that started the recovery. */
	return failure;
}

/* Retires the visible network graph through every checked common barrier. */
static int
iwifi_pci_graph_detach(
	struct iwifi_pci_controller *controller)
{
	struct wlan_station *station;
	uint64_t deadline;
	int error;

	/* Cancels a pending station stop. */
	error = wlan_station_stop_cancel(controller->station);
	if (error != 0)
		return error;
	controller->operation_admission_open = 0U;
	deadline = iwifi_pci_lifecycle_deadline();

	/* Joins the operations in flight. */
	error = iwifi_pci_operations_join_locked(controller, deadline);
	if (error != 0)
		return error;

	/* Nothing to detach without an attached station. */
	station = controller->station;
	if (station == NULL || !controller->station_attached)
		return 0;

	/*
	 * Both joins may synchronously invoke radio callbacks.  Admission is
	 * already closed; drop the hardware lifecycle lock across those edges.
	 */
	mutex_unlock(&controller->lifecycle_lock);

	/* Closes and detaches the station. */
	deadline = iwifi_pci_lifecycle_deadline();
	error = iwifi_pci_station_close_wait(station, deadline);
	if (error == 0 || error == ENODEV)
		error = wlan_station_detach(station);
	mutex_lock(&controller->lifecycle_lock);
	if (error != 0 && error != ENODEV)
		return error;

	/* Forgets the station. */
	if (controller->station == station) {
		controller->station = NULL;
		controller->station_attached = 0U;
	}

	/* Succeeded. */
	return 0;
}

/* Stops every open-generation owner while the lifecycle mutex is held. */
static int
iwifi_pci_session_stop(
	struct iwifi_pci_controller *controller)
{
	int association_result;
	int coordinator_result;
	int hardware_quiesced;
	int release_result;
	int result;
	unsigned long enabled;

	/* Refuses a missing controller. */
	if (controller == NULL)
		return EINVAL;

	/* Logs the stop of a live connection. */
	if (controller->runtime_active &&
	    controller->connection_generation != 0U) {
		kern_logf_debug(KERN_LOG_CLASS_NET,
			"intel-wifi: stopping connection generation=%u "
			"association-phase=%u step=%u\n",
			(unsigned)controller->connection_generation,
			controller->association.phase,
			controller->association.step);
	}

	/* Closes admission and forgets a pending recovery. */
	controller->operation_admission_open = 0U;
	controller->session_stopped = 0U;
	controller->recovery_pending = 0U;
	controller->recovery_error = 0;
	controller->recovery_generation = 0U;
	association_result = 0;
	hardware_quiesced = 0;

	/* Rolls back the association of a running runtime. */
	if (controller->association_initialized &&
	    controller->runtime_active &&
	    !controller->firmware_halted) {
		controller->control_deadline_ticks =
			iwifi_pci_lifecycle_deadline();
		association_result = iwifi_pci_assoc_rollback(
			controller, controller->connection_generation);
	}

	/* Marks the runtime inactive for the interrupt handler. */
	enabled = spin_lock_irqsave(&controller->interrupt_lock);

	controller->runtime_active = 0U;
	controller->poll_reschedule = 0U;

	spin_unlock_irqrestore(&controller->interrupt_lock, enabled);

	/* Forgets deferred events, the commands sent without waiting and the scan. */
	iwifi_pci_deferred_event_clear(controller);
	iwifi_pci_cmdq_epoch_end(controller);
	iwifi_pci_scan_clear(controller);
	result = 0;

	/* Stops the operational firmware, or retries its stop. */
	if (controller->runtime_initialized) {
		/* Stops a running session; retries a stop that was owed. */
		coordinator_result = INTEL_WIFI_RUNTIME_START_OK;
		if (controller->runtime_start.state ==
		    INTEL_WIFI_RUNTIME_START_STATE_RUNNING) {
			coordinator_result = drv_intel_wifi_runtime_start_stop(
				&controller->runtime_start);
		} else if (controller->runtime_start.state ==
				   INTEL_WIFI_RUNTIME_START_STATE_STOP_REQUIRED ||
			   controller->runtime_start.state ==
				   INTEL_WIFI_RUNTIME_START_STATE_STOP_REQUIRED_NO_DMA) {
			coordinator_result =
				drv_intel_wifi_runtime_start_cleanup(
					&controller->runtime_start);
		}

		/* A failed stop is an I/O failure; a stopped one quiesced. */
		if (coordinator_result != INTEL_WIFI_RUNTIME_START_OK) {
			result = EIO;
		} else {
			controller->runtime_initialized = 0U;
			hardware_quiesced = 1;
		}
	}

	/* Retries a first-boot stop that was owed. */
	if (result == 0 &&
	    controller->boot_initialized &&
	    (controller->boot.state == INTEL_WIFI_BOOT_STATE_STOP_REQUIRED ||
	     controller->boot.state ==
		     INTEL_WIFI_BOOT_STATE_STOP_REQUIRED_NO_DMA)) {
		coordinator_result =
			drv_intel_wifi_boot_cleanup(&controller->boot);

		/* A failed stop is an I/O failure. */
		if (coordinator_result != INTEL_WIFI_BOOT_OK)
			result = EIO;
	}

	/* Stops a running two-image firmware, or retries a stop that was owed. */
	if (result == 0 &&
	    (controller->boot_split.state ==
		     INTEL_WIFI_BOOT_SPLIT_STATE_RUNNING ||
	     controller->boot_split.state ==
		     INTEL_WIFI_BOOT_SPLIT_STATE_STOP_REQUIRED)) {
		coordinator_result =
			drv_intel_wifi_boot_split_stop(&controller->boot_split);

		/* A failed stop is an I/O failure; a stopped one quiesced. */
		if (coordinator_result != INTEL_WIFI_BOOT_SPLIT_OK)
			result = EIO;
		else
			hardware_quiesced = 1;

		/* Says what the device stop left to its reset. */
		iwifi_pci_gen1_stop_log(controller);
	}

	/*
	 * Drains an interrupt lifetime no coordinator owns any more.  No
	 * firmware runs in this case, so bus mastering is turned off with it,
	 * as the earlier drain did.
	 */
	if (result == 0 &&
	    (controller->irq_established || controller->irq_allocated)) {
		result = iwifi_pci_interrupt_drain(controller);

		/* Ends the DMA ownership once the handler is gone. */
		if (result == 0)
			result = iwifi_pci_bus_master_disable(controller);

		/* The tx ring may now be released as quiesced hardware. */
		if (result == 0)
			hardware_quiesced = 1;
	}

	/*
	 * A successful runtime stop includes interrupt drain, RX DMA quiesce,
	 * controller reset (STOP_MASTER and SW_RESET), and only then PCI
	 * bus-master disable, which is the global queue-1 DMA barrier.
	 */
	if (result == 0 && controller->tx_ring_allocated) {
		/* A failed release is an I/O failure. */
		release_result = drv_intel_wifi_tx_path_release(
			&controller->tx_path, hardware_quiesced);
		if (release_result != INTEL_WIFI_TX_RING_OK)
			result = EIO;
		else
			controller->tx_ring_allocated = 0U;
	}

	/* Releases the data ring under the same barrier. */
	if (result == 0 && controller->data_ring_allocated) {
		/* A failed release is an I/O failure. */
		release_result = drv_intel_wifi_tx_ring_release(
			&controller->data_ring, hardware_quiesced);
		if (release_result != INTEL_WIFI_TX_RING_OK)
			result = EIO;
		else
			controller->data_ring_allocated = 0U;
	}

	/*
	 * Forgets the connection of a stopped session, and a recovery that a
	 * fatal seen during the rollback latched: the stop has done what that
	 * recovery would do, and it must not run on the next epoch.
	 */
	if (result == 0) {
		iwifi_pci_connection_clear(controller);
		controller->session_stopped = 1U;
		controller->firmware_halted = 0U;
		controller->recovery_pending = 0U;
		controller->recovery_error = 0;
		controller->recovery_generation = 0U;

		/*
		 * A global reset is stronger than a failed per-resource
		 * rollback.
		 */
		association_result = 0;
	}

	/* The first boot's state is retired too. */
	if (result == 0 && controller->boot_initialized)
		controller->boot_initialized = 0U;

	/* Reports a rollback failure that the stop did not cover. */
	if (result == 0 && association_result != 0)
		result = association_result;

	/* Reports the failure. */
	if (result != 0)
		return result;

	/* Succeeded: the session is stopped. */
	return 0;
}

/*
 * Logs a first-generation device stop that left its DMA to the reset: the
 * DMA that did not report idle in time, or a device found already reset.
 */
static void
iwifi_pci_gen1_stop_log(
	struct iwifi_pci_controller *controller)
{
	struct intel_wifi_trans_gen1 *gen1;

	/* Only a first-generation transport records it. */
	gen1 = drv_intel_wifi_trans_gen1_of(&controller->trans);
	if (gen1 == NULL)
		return;

	/* A DMA that did not idle was halted by the reset. */
	if (gen1->stop_idle_timeouts != 0U) {
		kern_logf("intel-wifi: device stop: DMA not idle (tx=%u rx=%u "
			  "status=%08x); the reset halted it\n",
			  (unsigned)((gen1->stop_idle_timeouts &
				      INTEL_WIFI_GEN1_STOP_IDLE_TX) != 0U),
			  (unsigned)((gen1->stop_idle_timeouts &
				      INTEL_WIFI_GEN1_STOP_IDLE_RX) != 0U),
			  gen1->stop_idle_register);
	}

	/* A retried stop found the device already reset. */
	if (gen1->stop_dma_skipped)
		kern_logf_debug(KERN_LOG_CLASS_NET, "intel-wifi: device stop: already reset, DMA stop skipped\n");
}

/* Transfers an incomplete global stop to the independent retirement owner. */
static void
iwifi_pci_stop_defer_locked(
	struct iwifi_pci_controller *controller,
	int error)
{
	/* An existing close owner will publish its own checked result. */
	if (controller->close_pending)
		return;

	/*
	 * Keeps new operations out until the retained hardware epoch is
	 * retired.
	 */
	controller->close_pending = 1U;
	controller->operation_admission_open = 0U;

	/*
	 * Stops common timer callbacks and arms its bounded retirement retry.
	 */
	wlan_station_stop_request(controller->station);
	wlan_station_stop_complete(controller->station, error);

	/*
	 * Preserves the first failure without repeating firmware rollback logs.
	 */
	kern_logf("intel-wifi: global stop deferred error=%d runtime-state=%u "
		   "irq=%u/%u dma-retained=%u\n",
		   error, controller->runtime_start.state,
		   controller->irq_established, controller->irq_allocated,
		   controller->runtime_start.dma_prepared);
}

/*
 * Asks the WLAN retirement thread to start a new epoch after a recovery.
 *
 * Only an open device is restarted, at most IWIFI_REOPEN_ATTEMPTS_MAX times
 * in a row; past that the interface stays down until the user cycles it, as
 * before.
 */
static void
iwifi_pci_reopen_request_locked(
	struct iwifi_pci_controller *controller)
{
	/* A closed, detaching, or stationless device has nothing to restart. */
	if (!controller->net_opened ||
	    controller->detaching ||
	    !controller->station_attached ||
	    controller->station == NULL) {
		return;
	}

	/*
	 * A run of restarts that never completed a scan is not repeated
	 * forever.
	 */
	if (controller->reopen_attempts >= IWIFI_REOPEN_ATTEMPTS_MAX) {
		kern_logf("intel-wifi: recovery left the interface down after "
			   "%u restarts; cycle WiFi to retry\n",
			   controller->reopen_attempts);
		return;
	}

	/* The retirement thread runs the restart outside the network worker. */
	controller->reopen_pending = 1U;
	wlan_station_restart_request(controller->station);
}

/* Reads the PCIe LTR-enable policy without broadening the device match. */
static int
iwifi_pci_ltr_enabled(
	struct iwifi_pci_controller *controller,
	int *enabled)
{
	uint16_t control;
	unsigned capability;
	int error;

	/* Refuses missing arguments. */
	if (controller == NULL || enabled == NULL)
		return EINVAL;
	*enabled = 0;
	capability = 0U;

	/* A device without the PCIe capability has LTR off. */
	error = drv_pci_device_find_capability(
		controller->device, IWIFI_PCIE_CAPABILITY, &capability);
	if (error == ENOENT)
		return 0;

	/* Reports a failed search. */
	if (error != 0)
		return error;

	/* Refuses a capability whose register lies beyond the space. */
	if (capability > UINT32_MAX - IWIFI_PCIE_DEVICE_CONTROL2)
		return EIO;

	/* Reads the LTR enable bit. */
	error = drv_pci_device_config_read16(
		controller->device, capability + IWIFI_PCIE_DEVICE_CONTROL2,
		&control);
	if (error != 0)
		return error;

	/* Succeeded: reports the bit. */
	if ((control & IWIFI_PCIE_DEVICE_CONTROL2_LTR) != 0U)
		*enabled = 1;
	else
		*enabled = 0;
	return 0;
}

/* The exclusive MSI-X handler only latches work for a safe context. */
static int
iwifi_pci_irq(
	void *argument)
{
	struct iwifi_pci_controller *controller;
	struct net_device *device;
	unsigned long enabled;
	int schedule;

	/* An interrupt without a controller is not ours. */
	controller = argument;
	if (controller == NULL)
		return 0;

	/* Latches the interrupt and decides whether to poll. */
	enabled = spin_lock_irqsave(&controller->interrupt_lock);

	controller->irq_latched = 1U;
	device = controller->net_device;
	schedule = 0;
	if (controller->receive_enabled &&
	    controller->runtime_active &&
	    device != NULL) {
		schedule = 1;
	}

	spin_unlock_irqrestore(&controller->interrupt_lock, enabled);

	/* Schedules the poll. */
	if (schedule)
		net_device_schedule_poll(device);

	/* The interrupt was ours. */
	return 1;
}

/* Flushes the software latch before admitting one new nonzero epoch. */
static int
iwifi_pci_receive_epoch_begin(
	void *argument,
	uint32_t generation)
{
	struct iwifi_pci_controller *controller;
	unsigned long enabled;
	int result;

	/* Refuses a missing controller and an unset epoch. */
	controller = argument;
	if (controller == NULL || generation == 0U)
		return -1;

	/* Clears the receive state under the interrupt lock. */
	enabled = spin_lock_irqsave(&controller->interrupt_lock);

	controller->receive_enabled = 0U;
	controller->irq_latched = 0U;
	controller->active_dma = NULL;
	controller->split_bound = 0U;
	kern_memset(controller->last_receive_header, 0,
	       sizeof(controller->last_receive_header));
	controller->last_receive_length = 0U;
	controller->last_receive_version = 0U;

	/* Admits the epoch only while no vector is held. */
	result = 0;
	if (controller->irq_allocated || controller->irq_established)
		result = -1;
	if (result == 0) {
		controller->hardware_epoch = generation;
		controller->receive_enabled = 1U;
	}

	spin_unlock_irqrestore(&controller->interrupt_lock, enabled);

	/* Reports a held vector. */
	if (result != 0)
		return result;

	/* Succeeded: events of the epoch are admitted. */
	return 0;
}

/* Binds coherent rings and one exact MSI-X vector transactionally. */
static int
iwifi_pci_transport_bind(
	void *argument,
	struct intel_wifi_dma_resources *dma,
	struct intel_wifi_mmio *mmio,
	struct intel_wifi_trans *trans,
	uint32_t generation)
{
	struct iwifi_pci_controller *controller;
	struct intel_wifi_transport *transport;
	struct intel_wifi_transport_ring_memory memory;
	struct drv_dma_device *pci_dma;
	unsigned count;
	unsigned long enabled;
	int bus_master_enabled;
	int coherent;
	int disestablish_result;
	int master_result;
	int result;

	/*
	 * Refuses missing arguments, another controller's MMIO or transport, and
	 * an unset epoch.
	 */
	controller = argument;
	if (controller == NULL ||
	    dma == NULL ||
	    mmio != &controller->mmio ||
	    trans != &controller->trans ||
	    generation == 0U ||
	    dma->device == NULL) {
		return -1;
	}

	/* The controller's transport is of the AX210 generation. */
	transport = drv_intel_wifi_trans_gen2_of(trans);
	if (transport == NULL)
		return -1;

	/* Refuses DMA memory of another device. */
	pci_dma = drv_pci_device_dma(controller->device);
	if (dma->device != pci_dma)
		return -1;

	/* Requires the epoch to be admitted and no vector to be held. */
	enabled = spin_lock_irqsave(&controller->interrupt_lock);

	result = 0;
	if (!controller->receive_enabled ||
	    controller->hardware_epoch != generation ||
	    controller->irq_allocated ||
	    controller->irq_established) {
		result = -1;
	}

	spin_unlock_irqrestore(&controller->interrupt_lock, enabled);

	/* Reports an epoch that is not admitted. */
	if (result != 0)
		return -1;

	/* Refuses DMA memory that is not coherent. */
	coherent = drv_dma_device_is_coherent(dma->device);
	if (!coherent)
		return -1;

	/* Turns bus mastering on and initializes the transport backend. */
	kern_memset(&memory, 0, sizeof(memory));
	bus_master_enabled = 0;

	/* Turns bus mastering on and initializes the transport backend. */
	result = drv_pci_device_set_bus_master(controller->device, true);
	if (result == 0) {
		bus_master_enabled = 1;
		result = drv_intel_wifi_transport_backend_init(
			&controller->transport_backend, mmio,
			&controller->backend, dma);
	}

	/* Takes the backend's ring memory. */
	if (result == INTEL_WIFI_TRANSPORT_BACKEND_OK) {
		result = drv_intel_wifi_transport_backend_ring_memory(
			&controller->transport_backend, &memory);
	}

	/* Initializes the transport on the backend. */
	if (result == INTEL_WIFI_TRANSPORT_BACKEND_OK) {
		result = drv_intel_wifi_trans_gen2_init(
			transport, drv_intel_wifi_transport_backend_ops(),
			&controller->transport_backend, &mmio->profile,
			&memory);
	}

	/* Allocates exactly one vector of the kind the transport uses. */
	if (result == INTEL_WIFI_TRANSPORT_OK) {
		count = 0U;
		result = drv_pci_device_allocate_irqs(
			controller->device, controller->irq_allow, 1U, 1U,
			&controller->irq, &count);

		/* Records what was allocated, even after a failure. */
		if (count != 0U) {
			controller->irq_count = count;
			controller->irq_allocated = 1U;
		}

		/* Refuses anything but one vector of that kind. */
		if (result == 0 &&
		    (count != 1U || controller->irq.type != controller->irq_type)) {
			result = EIO;
		}
	}

	/* Establishes the handler. */
	if (result == 0) {
		/* Records the handler once it is established. */
		result = drv_pci_device_establish_irq(
			controller->device, &controller->irq, iwifi_pci_irq,
			controller, "intel-wifi", &controller->irq_cookie);
		if (result == 0)
			controller->irq_established = 1U;
	}

	/* Publishes the DMA memory to the interrupt path. */
	if (result == 0) {
		enabled = spin_lock_irqsave(&controller->interrupt_lock);
		controller->active_dma = dma;
		spin_unlock_irqrestore(&controller->interrupt_lock, enabled);

		/* Succeeded. */
		return 0;
	}

	/* Disestablishes a handler of the failed bind. */
	if (controller->irq_established) {
		/* Forgets the handler once it is gone. */
		disestablish_result = drv_pci_device_disestablish_irq_checked(
			controller->device, controller->irq_cookie);
		if (disestablish_result == 0) {
			controller->irq_cookie = NULL;
			controller->irq_established = 0U;
		}
	}

	/* Frees a vector no handler uses. */
	if (!controller->irq_established && controller->irq_allocated) {
		drv_pci_device_free_irqs(controller->device, &controller->irq,
					 controller->irq_count);
		controller->irq_count = 0U;
		controller->irq_allocated = 0U;
	}

	/* Turns bus mastering off again; a failure is an I/O failure. */
	if (bus_master_enabled) {
		/* Reports a failed turn-off. */
		master_result = drv_pci_device_set_bus_master(controller->device,
							      false);
		if (master_result != 0)
			result = EIO;
	}

	/* Closes the epoch's receive path. */
	enabled = spin_lock_irqsave(&controller->interrupt_lock);

	controller->receive_enabled = 0U;
	controller->irq_latched = 0U;
	controller->active_dma = NULL;

	spin_unlock_irqrestore(&controller->interrupt_lock, enabled);

	/* Reports a failure without a reason as -1. */
	if (result == 0)
		return -1;

	/* Reports the failure. */
	return result;
}

/*
 * Binds one MSI vector to the handler for a first-generation boot, with bus
 * mastering on; a failure leaves no vector and bus mastering off.
 */
static int
iwifi_pci_split_interrupt_bind(
	void *argument,
	uint32_t generation)
{
	struct iwifi_pci_controller *controller;
	struct intel_wifi_trans_gen1 *gen1;
	unsigned count;
	unsigned long enabled;
	int disestablish_result;
	int master_result;
	int result;

	/* Refuses a missing controller and an unset epoch. */
	controller = argument;
	if (controller == NULL || generation == 0U)
		return -1;

	/* The controller's transport is of the first generation. */
	gen1 = drv_intel_wifi_trans_gen1_of(&controller->trans);
	if (gen1 == NULL)
		return -1;

	/* Requires the epoch to be admitted and no vector to be held. */
	enabled = spin_lock_irqsave(&controller->interrupt_lock);

	result = 0;
	if (!controller->receive_enabled ||
	    controller->hardware_epoch != generation ||
	    controller->irq_allocated ||
	    controller->irq_established) {
		result = -1;
	}

	spin_unlock_irqrestore(&controller->interrupt_lock, enabled);

	/* Reports an epoch that is not admitted. */
	if (result != 0)
		return -1;

	/* Turns bus mastering on, here and in the bridges above. */
	iwifi_pci_split_path_commands(controller, controller->split_path_before);
	result = drv_pci_device_set_bus_master(controller->device, true);
	iwifi_pci_split_path_commands(controller, controller->split_path_after);
	if (result != 0)
		return -1;

	/* Allocates exactly one vector of the kind the transport uses. */
	count = 0U;
	result = drv_pci_device_allocate_irqs(controller->device,
					      controller->irq_allow,
					      1U,
					      1U,
					      &controller->irq,
					      &count);

	/* Records what was allocated, even after a failure. */
	if (count != 0U) {
		controller->irq_count = count;
		controller->irq_allocated = 1U;
	}

	/* Refuses anything but one vector of that kind. */
	if (result == 0 &&
	    (count != 1U || controller->irq.type != controller->irq_type)) {
		result = EIO;
	}

	/* Establishes the handler. */
	if (result == 0) {
		/* Records the handler once it is established. */
		result = drv_pci_device_establish_irq(controller->device,
						      &controller->irq,
						      iwifi_pci_irq,
						      controller,
						      "intel-wifi",
						      &controller->irq_cookie);
		if (result == 0)
			controller->irq_established = 1U;
	}

	/* Opens the receive path of the epoch. */
	if (result == 0) {
		enabled = spin_lock_irqsave(&controller->interrupt_lock);
		controller->split_bound = 1U;
		spin_unlock_irqrestore(&controller->interrupt_lock, enabled);

		/* Succeeded: the vector reaches the handler. */
		return 0;
	}

	/* Disestablishes a handler of the failed bind. */
	if (controller->irq_established) {
		/* Forgets the handler once it is gone. */
		disestablish_result = drv_pci_device_disestablish_irq_checked(
			controller->device, controller->irq_cookie);
		if (disestablish_result == 0) {
			controller->irq_cookie = NULL;
			controller->irq_established = 0U;
		}
	}

	/* Frees a vector no handler uses. */
	if (!controller->irq_established && controller->irq_allocated) {
		drv_pci_device_free_irqs(controller->device, &controller->irq,
					 controller->irq_count);
		controller->irq_count = 0U;
		controller->irq_allocated = 0U;
	}

	/* Turns bus mastering off again. */
	master_result = drv_pci_device_set_bus_master(controller->device, false);
	if (master_result != 0)
		result = EIO;

	/* Closes the epoch's receive path. */
	enabled = spin_lock_irqsave(&controller->interrupt_lock);

	controller->receive_enabled = 0U;
	controller->irq_latched = 0U;
	controller->split_bound = 0U;

	spin_unlock_irqrestore(&controller->interrupt_lock, enabled);

	/* Reports the failure. */
	return -1;
}

/* Copies one exact event before returning its DMA buffer to firmware. */
static int
iwifi_pci_receive_event(
	void *argument,
	uint64_t deadline_us,
	uint8_t *bytes,
	size_t capacity,
	struct intel_wifi_boot_received_event *event)
{
	struct iwifi_pci_controller *controller;
	struct intel_wifi_trans_causes causes;
	uint64_t now;
	uint64_t remaining;
	uint32_t generation;
	uint32_t delay;
	size_t total_length;
	size_t room;
	unsigned long enabled;
	int delay_result;
	int requested;
	int result;

	/* Refuses missing arguments. */
	controller = argument;
	if (controller == NULL ||
	    bytes == NULL ||
	    capacity == 0U ||
	    event == NULL) {
		return INTEL_WIFI_BOOT_RECEIVE_IO;
	}

	/* Polls with no event received yet. */
	kern_memset(event, 0, sizeof(*event));

	/* Polls until an event arrives, the deadline passes or a step fails. */
	for (;;) {
		/* Requires an admitted epoch with DMA memory. */
		enabled = spin_lock_irqsave(&controller->interrupt_lock);
		generation = controller->hardware_epoch;
		result = -1;
		if (controller->receive_enabled &&
		    generation != 0U &&
		    (controller->active_dma != NULL ||
		     controller->split_bound)) {
			result = 0;
		}

		/* Clears the latch the poll consumes. */
		controller->irq_latched = 0U;
		spin_unlock_irqrestore(&controller->interrupt_lock, enabled);
		if (result != 0)
			return INTEL_WIFI_BOOT_RECEIVE_IO;
		kern_memset(&causes, 0, sizeof(causes));

		/*
		 * Claims the pending causes and records them.  The claim starts
		 * the receive ring when the firmware reports ALIVE.
		 */
		result = drv_intel_wifi_trans_interrupt_claim(&controller->trans,
							      &causes);
		if (result != INTEL_WIFI_TRANS_OK)
			return INTEL_WIFI_BOOT_RECEIVE_IO;
		controller->command_fh_causes |= causes.rx;
		controller->command_hw_causes |= causes.event;
		controller->command_raw_fh_causes |= causes.raw[0];
		controller->command_raw_hw_causes |= causes.raw[1];

		/* A fatal cause ends the receive. */
		if (causes.fatal) {
			kern_logf("intel-wifi: fatal firmware interrupt "
				   "fh=%08x hw=%08x raw-fh=%08x raw-hw=%08x\n",
				   causes.rx, causes.event, causes.raw[0],
				   causes.raw[1]);

			/* Logs the firmware's error tables, which name the cause. */
			iwifi_pci_firmware_error_dump(controller);

			/*
			 * Marks a firmware of the Sc family that asks for a TOP
			 * reset; the next boot takes it.
			 *
			 * Procedure referenced: Linux v7.3
			 * drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/rx.c
			 * (iwl_pcie_irq_handle_error, the TOP reset request in
			 * the IPC state).
			 */
			if (controller->model->family ==
			    INTEL_WIFI_FAMILY_SC) {
				requested = 0;
				result =
				    drv_intel_wifi_trans_gen2_top_reset_requested(
					drv_intel_wifi_trans_gen2_of(
						&controller->trans),
					&requested);
				if (result == INTEL_WIFI_TRANSPORT_OK &&
				    requested != 0) {
					controller->top_reset_pending = 1U;
					kern_logf("intel-wifi: firmware "
						   "requested a TOP reset\n");
				}
			}

			/*
			 * The operational firmware is dead, whichever path
			 * saw it: no command goes to it any more, and the
			 * poll's recovery stops the device and restarts it.
			 * A waited command that saw it would otherwise only
			 * fail, and the stop that follows would send the
			 * rollback's commands to a firmware that cannot
			 * answer them.  A boot's own failure is its
			 * coordinator's to handle.
			 *
			 * Procedure referenced: Linux 7.2
			 * drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/rx.c
			 * (iwl_pcie_irq_handle_error: the error is latched
			 * for the op mode, which schedules the restart) and
			 * iwl-trans.c (iwl_trans_send_cmd: every command is
			 * refused once the firmware is in error).
			 */
			if (controller->runtime_active) {
				controller->firmware_halted = 1U;
				iwifi_pci_recovery_latch_locked(controller, EIO);
			}

			/* Reports the failure. */
			return INTEL_WIFI_BOOT_RECEIVE_IO;
		}

		/*
		 * Takes the next packet; the transport hands its buffer back
		 * and rearms the vector whether or not one arrived.
		 */
		room = capacity;
		if (room > INTEL_WIFI_BOOT_EVENT_CAPACITY)
			room = INTEL_WIFI_BOOT_EVENT_CAPACITY;
		total_length = 0U;
		result = drv_intel_wifi_trans_rx_next_packet(
			&controller->trans, bytes, room, &total_length);

		/* Describes a copied event and remembers its header. */
		if (result == INTEL_WIFI_TRANS_OK) {
			event->length = total_length;
			event->generation = generation;
			event->notification_version =
				iwifi_pci_notification_version(bytes,
							       total_length);
			kern_memcpy(controller->last_receive_header, bytes,
			       sizeof(controller->last_receive_header));
			controller->last_receive_length = total_length;
			controller->last_receive_version =
				event->notification_version;

			/* Succeeded: *event describes the copied event. */
			return INTEL_WIFI_BOOT_RECEIVE_OK;
		}

		/* Anything but an empty ring ends the wait. */
		if (result != INTEL_WIFI_TRANS_STALE)
			return INTEL_WIFI_BOOT_RECEIVE_IO;

		/* Reads the clock. */
		result = iwifi_pci_clock_us(controller, &now);
		if (result != 0)
			return INTEL_WIFI_BOOT_RECEIVE_IO;

		/* The deadline passed. */
		if (now >= deadline_us)
			return INTEL_WIFI_BOOT_RECEIVE_TIMEOUT;
		remaining = deadline_us - now;

		/* Waits one poll interval, or what is left of the wait. */
		if (remaining < IWIFI_RECEIVE_POLL_DELAY_US)
			delay = (uint32_t)remaining;
		else
			delay = (uint32_t)IWIFI_RECEIVE_POLL_DELAY_US;
		delay_result = controller->mmio.ops->delay_us(
			controller->mmio.argument, delay);
		if (delay_result != 0)
			return INTEL_WIFI_BOOT_RECEIVE_IO;
	}
}

/* Publishes the prepared fragmented PNVM table under NIC ownership. */
static int
iwifi_pci_publish_pnvm(
	void *argument,
	struct intel_wifi_dma_resources *dma)
{
	struct iwifi_pci_controller *controller;
	int result;
	int unlock_result;

	/*
	 * Refuses DMA memory that is not the active one or holds no PNVM table.
	 */
	controller = argument;
	if (controller == NULL ||
	    dma == NULL ||
	    dma != controller->active_dma) {
		return -1;
	}

	/*
	 * A PNVM table is required unless the boot was prepared without PNVM
	 * sections, which still rings the doorbell.
	 */
	if (!dma->pnvm_empty &&
	    (!dma->pnvm_prepared ||
	     dma->pnvm_table.address == NULL ||
	     dma->pnvm_table.device_address == 0U ||
	     dma->pnvm_count == 0U)) {
		return -1;
	}

	/* Orders the table's writes before the doorbell. */
	kern_io_write_barrier();

	/* Rings the PNVM doorbell while the NIC is held awake. */
	result = drv_intel_wifi_mmio_wake_hold(&controller->mmio);
	if (result != INTEL_WIFI_MMIO_OK)
		return -1;
	result = drv_intel_wifi_mmio_prph_write32(
		&controller->mmio,
		controller->mmio.profile.upper_cpu_prph_base +
			IWIFI_PRPH_FIRMWARE_DOORBELL,
		IWIFI_FIRMWARE_DOORBELL_PNVM_READY);
	unlock_result = drv_intel_wifi_mmio_wake_release(&controller->mmio);

	/* Reports a failed write or release. */
	if (result != INTEL_WIFI_MMIO_OK ||
	    unlock_result != INTEL_WIFI_MMIO_OK) {
		return -1;
	}

	/* Succeeded: the firmware may read the table. */
	return 0;
}

/* The MSI-X path needs no ICT reset, but ownership must still be balanced. */
static int
iwifi_pci_after_alive(
	void *argument,
	const struct intel_wifi_protocol_alive *alive)
{
	struct iwifi_pci_controller *controller;
	int result;
	int unlock_result;

	/* Refuses a missing controller and an unhealthy ALIVE. */
	controller = argument;
	if (controller == NULL ||
	    alive == NULL ||
	    alive->status != INTEL_WIFI_PROTOCOL_ALIVE_HEALTHY) {
		return -1;
	}

	/* Holds and releases the NIC once. */
	result = drv_intel_wifi_mmio_wake_hold(&controller->mmio);
	if (result != INTEL_WIFI_MMIO_OK)
		return -1;
	unlock_result = drv_intel_wifi_mmio_wake_release(&controller->mmio);

	/* Reports a failed release. */
	if (unlock_result != INTEL_WIFI_MMIO_OK)
		return -1;

	/* Succeeded. */
	return 0;
}

/* Masks, disestablishes, and retires the sole MSI-X lifetime in order. */
static int
iwifi_pci_interrupt_drain(
	void *argument)
{
	struct iwifi_pci_controller *controller;
	unsigned long enabled;
	int disable_result;
	int result;

	/* Refuses a missing controller. */
	controller = argument;
	if (controller == NULL)
		return -1;

	/* Stops the interrupt handler from scheduling receives. */
	enabled = spin_lock_irqsave(&controller->interrupt_lock);

	controller->receive_enabled = 0U;
	controller->irq_latched = 0U;

	spin_unlock_irqrestore(&controller->interrupt_lock, enabled);

	/* Masks every cause of a routed vector. */
	disable_result = INTEL_WIFI_TRANS_OK;
	if ((controller->transport.msix_configured ||
	     controller->split_bound) &&
	    (controller->irq_established || controller->irq_allocated)) {
		disable_result = drv_intel_wifi_trans_disable_interrupts(
			&controller->trans);
	}

	/* Disestablishes the handler, which waits for a running one. */
	result = 0;
	if (controller->irq_established) {
		/* Forgets the handler once it is gone. */
		result = drv_pci_device_disestablish_irq_checked(
			controller->device, controller->irq_cookie);
		if (result == 0) {
			controller->irq_cookie = NULL;
			controller->irq_established = 0U;
		}
	}

	/* Frees the vector once no handler can run. */
	if (result == 0 && controller->irq_allocated) {
		drv_pci_device_free_irqs(controller->device, &controller->irq,
					 controller->irq_count);
		controller->irq_count = 0U;
		controller->irq_allocated = 0U;
	}

	/*
	 * Bus mastering stays on: the firmware may still be writing RX DMA, and
	 * turning it off under that DMA hangs the integrated CNVi platform.  The
	 * stop turns it off after the controller reset.
	 */
	if (result == 0) {
		enabled = spin_lock_irqsave(&controller->interrupt_lock);
		controller->active_dma = NULL;
		controller->split_bound = 0U;
		spin_unlock_irqrestore(&controller->interrupt_lock, enabled);
	}

	/* Reports a handler that could not be disestablished. */
	if (result != 0)
		return -1;

	/* Reports a mask that failed. */
	if (disable_result != INTEL_WIFI_TRANS_OK)
		return -1;

	/* Succeeded: no interrupt reaches the driver. */
	return 0;
}

/* Turns PCI bus mastering off once the controller reset stopped its DMA. */
static int
iwifi_pci_bus_master_disable(
	void *argument)
{
	struct iwifi_pci_controller *controller;
	int error;

	/* Refuses a stop without its controller. */
	controller = argument;
	if (controller == NULL)
		return -1;

	/* Clears Bus Master Enable in the PCI command register. */
	error = drv_pci_device_set_bus_master(controller->device, false);
	if (error != 0)
		return -1;

	/* Succeeded: the device can no longer reach host memory. */
	return 0;
}

/* Reads the device clock in microseconds. */
static int
iwifi_pci_clock_us(
	void *argument,
	uint64_t *time_us)
{
	struct iwifi_pci_controller *controller;
	int result;

	/* Refuses missing arguments and a missing clock. */
	controller = argument;
	if (controller == NULL ||
	    time_us == NULL ||
	    controller->mmio.ops == NULL ||
	    controller->mmio.ops->clock_us == NULL) {
		return -1;
	}

	/* Reads the clock. */
	result = controller->mmio.ops->clock_us(
		controller->mmio.argument, time_us);
	if (result != 0)
		return result;

	/* Succeeded: *time_us holds the time. */
	return 0;
}

/* Holds the NIC awake: 0 on success, -1 on failure. */
static int
iwifi_pci_wake_hold(
	void *argument)
{
	struct iwifi_pci_controller *controller;
	int result;

	/* Refuses a missing controller. */
	controller = argument;
	if (controller == NULL)
		return -1;

	/* Holds the NIC. */
	result = drv_intel_wifi_mmio_wake_hold(&controller->mmio);
	if (result != INTEL_WIFI_MMIO_OK)
		return -1;

	/* Succeeded. */
	return 0;
}

/* Releases the NIC: 0 on success, -1 on failure. */
static int
iwifi_pci_wake_release(
	void *argument)
{
	struct iwifi_pci_controller *controller;
	int result;

	/* Refuses a missing controller. */
	controller = argument;
	if (controller == NULL)
		return -1;

	/* Releases the NIC. */
	result = drv_intel_wifi_mmio_wake_release(&controller->mmio);
	if (result != INTEL_WIFI_MMIO_OK)
		return -1;

	/* Succeeded. */
	return 0;
}

/*
 * Reports whether an event is a transmit response: 1 when it is, 0 when not.
 * TX_CMD uses the narrow data-queue header, whose wire group is legacy.
 */
static int
iwifi_pci_tx_event(
	const struct intel_wifi_event *event)
{
	uint8_t group;

	/* Rejects a missing event and any other opcode. */
	if (event == NULL || event->command.opcode != INTEL_WIFI_TX_OPCODE)
		return 0;

	/* Rejects any other family. */
	group = event->flags &
		(uint8_t)~INTEL_WIFI_PROTOCOL_COMMAND_FAILED_MASK;
	if (group != INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC &&
	    group != INTEL_WIFI_TX_FAMILY) {
		return 0;
	}

	/* The event is a transmit response. */
	return 1;
}

/* Pins layouts absent from the RX wire header at the PCI boundary. */
static uint8_t
iwifi_pci_notification_version(
	const uint8_t *bytes,
	size_t length)
{
	uint8_t group;
	uint8_t opcode;
	uint8_t queue;

	/* An event without a header has no version. */
	if (bytes == NULL || length < INTEL_WIFI_EVENT_HEADER_SIZE)
		return 0U;

	/* Reads the opcode, the family and the queue. */
	opcode = bytes[4U];
	group = bytes[5U] & (uint8_t)~INTEL_WIFI_PROTOCOL_COMMAND_FAILED_MASK;
	queue = bytes[7U];

	/* A transmit response has the transmit layout. */
	if ((group == INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC ||
	     group == INTEL_WIFI_TX_FAMILY) &&
	    opcode == INTEL_WIFI_TX_OPCODE) {
		return INTEL_WIFI_TX_NOTIFICATION_VERSION;
	}

	/* Any other command answer has no pinned version. */
	if ((queue & 0x80U) == 0U)
		return 0U;

	/* ALIVE. */
	if (group == INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC &&
	    opcode == INTEL_WIFI_PROTOCOL_ALIVE_OPCODE) {
		return INTEL_WIFI_PROTOCOL_ALIVE_VERSION;
	}

	/* PNVM accepted. */
	if (group == INTEL_WIFI_PROTOCOL_FAMILY_REGULATORY_STORE &&
	    opcode == INTEL_WIFI_PROTOCOL_PNVM_ACCEPTED_OPCODE) {
		return INTEL_WIFI_PROTOCOL_PNVM_ACCEPTED_VERSION;
	}

	/* Init finished, whose version is not pinned. */
	if (group == INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC &&
	    opcode == INTEL_WIFI_PROTOCOL_INIT_FINISHED_OPCODE) {
		return INTEL_WIFI_PROTOCOL_UNKNOWN_VERSION;
	}

	/* Notification 0/0xc1 has layout version 5. */
	if (group == 0U && opcode == 0xc1U)
		return 5U;

	/* The time reservation notice. */
	if (group == INTEL_WIFI_ASSOC_FAMILY_LINK_SETUP &&
	    opcode == INTEL_WIFI_ASSOC_TIME_RESERVATION_NOTICE_OPCODE) {
		return INTEL_WIFI_ASSOC_TIME_RESERVATION_NOTICE_LAYOUT_VERSION;
	}

	/* Notification 1/0xc8 has layout version 6. */
	if (group == 1U && opcode == 0xc8U)
		return 6U;

	/* Notifications 0/0x0f and 0/0xb5 have layout version 1. */
	if (group == 0U && (opcode == 0x0fU || opcode == 0xb5U))
		return 1U;

	/* Any other notification's version is not pinned. */
	return INTEL_WIFI_PROTOCOL_UNKNOWN_VERSION;
}

/* Binds the live command owner to one firmware epoch and copied radio data. */
static int
iwifi_pci_scan_initialize(
	struct iwifi_pci_controller *controller)
{
	struct intel_wifi_command_transaction *commands;
	const struct intel_wifi_protocol_nvm *nvm;
	const struct intel_wifi_runtime_mcc *country;
	const struct intel_wifi_fw_api *api;
	struct intel_wifi_runtime_mcc mcc;
	struct wlan_scan_profile profile;
	size_t regulatory_index;
	size_t index;
	int validate_result;
	int result;

	/* Refuses a controller whose operational firmware is not running. */
	if (controller == NULL ||
	    controller->hardware_epoch == 0U ||
	    controller->net_device == NULL) {
		return EINVAL;
	}
	commands = iwifi_pci_running_commands(controller);
	api = iwifi_pci_running_api(controller);
	if (commands == NULL || api == NULL)
		return EINVAL;

	/* Clears the country answer. */
	kern_memset(&mcc, 0, sizeof(mcc));

	/*
	 * Takes the NVM and the country answer of the running image: the
	 * two-image coordinator's (no answer when the image decides no country)
	 * or the operational start's.
	 */
	if (controller->model->boot_flow == INTEL_WIFI_BOOT_SPLIT) {
		nvm = &controller->boot_split.nvm.nvm;
		country = NULL;
		if (controller->boot_split.mcc_valid)
			country = &controller->boot_split.mcc;
		result = INTEL_WIFI_RUNTIME_START_OK;
	} else {
		nvm = &controller->runtime_start.nvm;
		country = &mcc;
		result = drv_intel_wifi_runtime_start_mcc(
			&controller->runtime_start, &mcc);
	}

	/* Requires the receive command versions. */
	if (result == INTEL_WIFI_RUNTIME_START_OK) {
		validate_result = drv_intel_wifi_rx_validate(api);
		if (validate_result == INTEL_WIFI_RX_OK)
			result = INTEL_WIFI_SCAN_SESSION_OK;
		else
			result = INTEL_WIFI_SCAN_SESSION_UNSUPPORTED;
	} else {
		result = INTEL_WIFI_SCAN_SESSION_FAILED;
	}

	/* Initializes the scan session. */
	if (result == INTEL_WIFI_SCAN_SESSION_OK) {
		result = drv_intel_wifi_scan_session_init(
			&controller->scan_session, commands, api, nvm,
			country, controller->net_device->hwaddr,
			controller->hardware_epoch);
	}

	/*
	 * Keeps the 5 GHz channel words that say at which widths a link may
	 * run: the country answer's under a firmware regulatory domain (its
	 * 5 GHz entries follow the 14 of 2.4 GHz), else the NVM's own.
	 */
	kern_memset(controller->regulatory_5ghz, 0,
		    sizeof(controller->regulatory_5ghz));
	if (result == INTEL_WIFI_SCAN_SESSION_OK) {
		for (index = 0U; index < nvm->channel_5ghz_count; index++) {
			regulatory_index =
				INTEL_WIFI_PROTOCOL_24GHZ_CHANNEL_LIMIT + index;
			if (!nvm->firmware_regulatory) {
				controller->regulatory_5ghz[index] =
					nvm->channel_5ghz[index].flags;
			} else if (country != NULL &&
				   regulatory_index < country->channel_count) {
				controller->regulatory_5ghz[index] =
					country->channel[regulatory_index];
			}
		}
	}

	/*
	 * Keeps the country code and, under the firmware's regulatory domain
	 * of the unified image, the capability word of the answer: the word is
	 * read in the layout of the version that image answers with, which the
	 * two-image coordinator's older answer does not share.
	 */
	controller->regulatory_country = 0U;
	controller->regulatory_capability = 0U;
	controller->regulatory_capability_valid = 0U;
	if (result == INTEL_WIFI_SCAN_SESSION_OK && country != NULL) {
		controller->regulatory_country = country->mcc;
		if (nvm->firmware_regulatory &&
		    controller->model->boot_flow != INTEL_WIFI_BOOT_SPLIT) {
			controller->regulatory_capability = country->capabilities;
			controller->regulatory_capability_valid = 1U;
		}
	}

	/* Clears the country answer. */
	iwifi_pci_scrub(&mcc, sizeof(mcc));

	/* Reports a failed initialization. */
	if (result != INTEL_WIFI_SCAN_SESSION_OK) {
		result = iwifi_pci_scan_result_errno(result);
		return result;
	}

	/* Gives the station the channels the firmware scans. */
	kern_memset(&profile, 0, sizeof(profile));

	/* Gives the station the channels the firmware scans. */
	result = iwifi_pci_runtime_scan_profile(controller, &profile);
	if (result == 0) {
		/* A controller without a station has no device. */
		if (controller->station == NULL) {
			result = ENODEV;
		} else {
			result = wlan_station_scan_profile_update(
				controller->station, &profile);
		}
	}

	/* Clears the profile. */
	iwifi_pci_scrub(&profile, sizeof(profile));

	/* Reports a failed update. */
	if (result != 0)
		return result;

	/* Succeeded: scanning is initialized. */
	controller->scan_step_index = 0U;
	controller->scan_initialized = 1U;
	return 0;
}

/* Returns the center frequency in MHz of a channel, or 0 for none. */
static uint32_t
iwifi_pci_channel_frequency(
	uint8_t channel)
{
	/* Channels 1 to 13 of 2.4 GHz. */
	if (channel >= 1U && channel <= 13U)
		return 2407U + 5U * (uint32_t)channel;

	/* Channel 14. */
	if (channel == 14U)
		return 2484U;

	/* The 5 GHz channels. */
	if ((channel >= 36U && channel <= 144U && (channel - 36U) % 4U == 0U) ||
	    (channel >= 149U && channel <= 181U && (channel - 149U) % 4U == 0U)) {
		return 5000U + 5U * (uint32_t)channel;
	}

	/* Any other channel has no frequency. */
	return 0U;
}

/* Describes the scan session's channels as the station's scan profile. */
static int
iwifi_pci_runtime_scan_profile(
	const struct iwifi_pci_controller *controller,
	struct wlan_scan_profile *profile)
{
	uint32_t frequency;
	const struct intel_wifi_scan_profile *source;
	size_t index;

	/* Refuses missing arguments. */
	if (controller == NULL || profile == NULL)
		return EINVAL;

	/* Refuses an empty or oversized channel list. */
	source = &controller->scan_session.full_profile;
	if (source->channel_count == 0U ||
	    source->channel_count > WLAN_SCAN_CHANNEL_MAX) {
		return EINVAL;
	}

	/* Describes the channel count. */
	kern_memset(profile, 0, sizeof(*profile));
	profile->channel_count = (uint32_t)source->channel_count;

	/* Describes each channel. */
	for (index = 0U; index < source->channel_count; index++) {
		/* Refuses a channel without a frequency. */
		frequency = iwifi_pci_channel_frequency(source->channel[index]);
		if (frequency == 0U)
			return EINVAL;
		profile->channels[index].channel = source->channel[index];
		profile->channels[index].center_frequency_mhz = frequency;
		profile->channels[index].flags = WLAN_SCAN_CHANNEL_OFFLOADED_DWELL;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Reports whether the scan covers a channel: 1 when it does, 0 when not.
 */
static int
iwifi_pci_scan_channel_present(
	const struct iwifi_pci_controller *controller,
	uint8_t channel)
{
	size_t index;

	/* No channel is covered without a scan session. */
	if (controller == NULL || !controller->scan_initialized)
		return 0;

	/* Looks for the channel. */
	for (index = 0U;
	     index < controller->scan_session.full_profile.channel_count;
	     index++) {
		/* The channel is covered. */
		if (controller->scan_session.full_profile.channel[index] ==
		    channel) {
			return 1;
		}
	}

	/* The channel is not covered. */
	return 0;
}

/* Retires every common-generation reference before the hardware epoch stops. */
static void
iwifi_pci_scan_clear(
	struct iwifi_pci_controller *controller)
{
	/* Nothing to clear without a controller. */
	if (controller == NULL)
		return;

	/* Forgets the scan session and both BSS sets. */
	controller->scan_initialized = 0U;
	controller->scan_step_index = 0U;
	controller->bss_staging_generation = 0U;
	controller->bss_published_generation = 0U;
	controller->bss_staging_initialized = 0U;
	controller->bss_published_initialized = 0U;
	iwifi_pci_scrub(&controller->scan_session,
			sizeof(controller->scan_session));
	iwifi_pci_scrub(&controller->bss_staging_cache,
			sizeof(controller->bss_staging_cache));
	iwifi_pci_scrub(&controller->bss_published_cache,
			sizeof(controller->bss_published_cache));
	iwifi_pci_scrub(controller->runtime_frame,
			sizeof(controller->runtime_frame));
	iwifi_pci_scrub(&controller->rx_phy, sizeof(controller->rx_phy));
}

/* Drops an unpublished scan generation without touching the last snapshot. */
static void
iwifi_pci_bss_staging_discard(
	struct iwifi_pci_controller *controller)
{
	/* Nothing to drop without a controller. */
	if (controller == NULL)
		return;

	/* Forgets the staging set. */
	controller->bss_staging_generation = 0U;
	controller->bss_staging_initialized = 0U;
	iwifi_pci_scrub(&controller->bss_staging_cache,
			sizeof(controller->bss_staging_cache));
}

/* Atomically replaces the private snapshot after the complete scan succeeds. */
static int
iwifi_pci_bss_staging_publish(
	struct iwifi_pci_controller *controller,
	uint64_t generation)
{
	/* Refuses missing arguments and a missing staging set. */
	if (controller == NULL ||
	    generation == 0U ||
	    !controller->bss_staging_initialized) {
		return EINVAL;
	}

	/* Refuses another generation's set. */
	if (controller->bss_staging_generation != generation)
		return ESTALE;

	/* Succeeded: the staging set becomes the published one. */
	controller->bss_published_cache = controller->bss_staging_cache;
	controller->bss_published_generation = generation;
	controller->bss_published_initialized = 1U;
	iwifi_pci_bss_staging_discard(controller);
	return 0;
}

/* Decodes only the already copied, epoch-tagged event envelope. */
static int
iwifi_pci_event_message(
	const uint8_t *bytes,
	size_t length,
	const struct intel_wifi_boot_received_event *received,
	struct intel_wifi_event *event,
	struct intel_wifi_protocol_message *message)
{
	int tx_event;
	int result;

	/* Refuses missing arguments, an unset epoch and another length. */
	if (bytes == NULL ||
	    received == NULL ||
	    event == NULL ||
	    message == NULL ||
	    received->generation == 0U ||
	    received->length != length) {
		return EIO;
	}

	/* Refuses an envelope that does not decode. */
	result = drv_intel_wifi_event_decode(bytes, length, event);
	if (result != INTEL_WIFI_SUCCESS)
		return EIO;

	/* Refuses a payload that does not end where the event ends. */
	if (event->payload_offset > length ||
	    event->payload_length != length - event->payload_offset) {
		return EIO;
	}

	/* Builds the message the protocol layers validate. */
	kern_memset(message, 0, sizeof(*message));
	message->opcode = event->command.opcode;
	message->group = event->flags &
			 (uint8_t)~INTEL_WIFI_PROTOCOL_COMMAND_FAILED_MASK;
	message->version = received->notification_version;
	message->flags = event->flags;
	message->queue = event->queue;
	message->index = event->index;
	message->generation = received->generation;
	message->payload = bytes + event->payload_offset;
	message->payload_length = event->payload_length;

	/* A transmit event takes the transmit family and version. */
	tx_event = iwifi_pci_tx_event(event);
	if (tx_event) {
		message->group = INTEL_WIFI_TX_FAMILY;
		message->version = INTEL_WIFI_TX_NOTIFICATION_VERSION;
	}

	/* Succeeded: *message describes the event. */
	return 0;
}

/* Delivers the asynchronous request/abort acknowledgement in poll context. */
static int
iwifi_pci_scan_command_dispatch(
	struct iwifi_pci_controller *controller,
	const uint8_t *bytes,
	size_t length,
	uint64_t now)
{
	uint8_t phase;
	unsigned opcode;
	unsigned group;
	unsigned slot;
	unsigned queue;
	int report_result;
	int result;

	/* Nothing to deliver without a scan session. */
	if (!controller->scan_initialized)
		return 0;

	/* Delivers the acknowledgement the session waits for. */
	phase = controller->scan_session.phase;
	if (phase == INTEL_WIFI_SCAN_SESSION_WAIT_START_ACK) {
		/* Reports a started channel to the station. */
		result = drv_intel_wifi_scan_session_start_ack(
			&controller->scan_session, bytes, length,
			controller->hardware_epoch, now);
		if (result == INTEL_WIFI_SCAN_SESSION_OK) {
			/* Starts the channel's dwell for the scan trace. */
			iwifi_pci_scan_heard_start(controller, now);

			/*
			 * This report only latches under station->lock and
			 * wakes the worker; unlike TX completion, it cannot
			 * synchronously call a radio op.
			 */
			report_result = wlan_station_report_scan_channel_ready(
				controller->station,
				controller->scan_session.common_generation,
				controller->scan_step_index);
			if (report_result != 0 &&
			    report_result != ESTALE &&
			    report_result != ENODEV) {
				iwifi_pci_scan_report_error(
					controller,
					INTEL_WIFI_SCAN_SESSION_FAILED);
			}

			/* Succeeded: the channel scan runs. */
			return 0;
		}
	} else if (phase == INTEL_WIFI_SCAN_SESSION_WAIT_ABORT_ACK) {
		result = drv_intel_wifi_scan_session_abort_ack(
			&controller->scan_session, bytes, length,
			controller->hardware_epoch, now);
	} else {
		/* Nothing is awaited. */
		return 0;
	}

	/* An aborted scan discards its staging set. */
	if (result == INTEL_WIFI_SCAN_SESSION_ABORTED)
		iwifi_pci_bss_staging_discard(controller);

	/* An expected, repeated or stale acknowledgement is not a failure. */
	if (result == INTEL_WIFI_SCAN_SESSION_OK ||
	    result == INTEL_WIFI_SCAN_SESSION_ABORTED ||
	    result == INTEL_WIFI_SCAN_SESSION_DUPLICATE ||
	    result == INTEL_WIFI_SCAN_SESSION_STALE ||
	    result == INTEL_WIFI_SCAN_SESSION_OUT_OF_ORDER) {
		return 0;
	}

	/* Takes the header bytes that arrived, for the log. */
	opcode = 0U;
	group = 0U;
	slot = 0U;
	queue = 0U;
	if (length > 4U)
		opcode = bytes[4U];
	if (length > 5U)
		group = bytes[5U];
	if (length > 6U)
		slot = bytes[6U];
	if (length > 7U)
		queue = bytes[7U];

	/* Logs the failure and reports it to the station. */
	kern_logf("intel-wifi: scan command failed phase=%u result=%d "
		   "length=%u opcode=%02x group=%02x index=%02x queue=%02x\n",
		   phase, result, (unsigned)length, opcode, group, slot, queue);
	iwifi_pci_scan_report_error(controller, result);

	/* The failure is reported through the scan error latch. */
	return 0;
}

/* Accepts only scan notifications belonging to the current hardware epoch. */
static int
iwifi_pci_scan_notification_dispatch(
	struct iwifi_pci_controller *controller,
	const struct intel_wifi_protocol_message *message,
	uint64_t now)
{
	const uint8_t *payload;
	struct intel_wifi_scan_session_event reported;
	int result;
	int report_result;

	/* Nothing to accept without a scan session. */
	if (!controller->scan_initialized)
		return 0;
	kern_memset(&reported, 0, sizeof(reported));

	/* Logs a notification the session refuses. */
	result = drv_intel_wifi_scan_session_notification(
		&controller->scan_session, message, now, &reported);
	if (result == INTEL_WIFI_SCAN_SESSION_FAILED &&
	    message->payload != NULL &&
	    message->payload_length >= 16U) {
		payload = message->payload;

		/* Reports a notification this driver does not recognize. */
		kern_logf(
			"intel-wifi: unexpected scan notification opcode=%02x "
			"flags=%02x "
			"length=%u uid=%02x%02x%02x%02x schedule=%u "
			"iteration=%u "
			"status=%u ebs=%u "
			"tail=%02x%02x%02x%02x%02x%02x%02x%02x\n",
			message->opcode, message->flags,
			(unsigned)message->payload_length, payload[3U],
			payload[2U], payload[1U], payload[0U], payload[4U],
			payload[5U], payload[6U], payload[7U], payload[8U],
			payload[9U], payload[10U], payload[11U], payload[12U],
			payload[13U], payload[14U], payload[15U]);
	}

	/* An aborted scan discards its staging set. */
	if (result == INTEL_WIFI_SCAN_SESSION_ABORTED)
		iwifi_pci_bss_staging_discard(controller);

	/* Advances the common channel only after a validated firmware event. */
	if (result == INTEL_WIFI_SCAN_SESSION_COMPLETE) {
		/* Ends the channel's dwell for the scan trace. */
		iwifi_pci_scan_heard_complete(controller, now);

		/* A refused report is a scan failure. */
		report_result = wlan_station_report_scan_channel_complete(
			controller->station,
			reported.common_generation,
			controller->scan_step_index);
		if (report_result != 0 &&
		    report_result != ESTALE &&
		    report_result != ENODEV) {
			iwifi_pci_scan_report_error(controller,
			    INTEL_WIFI_SCAN_SESSION_FAILED);
		}
	}

	/* An expected, repeated or stale notification is not a failure. */
	if (result == INTEL_WIFI_SCAN_SESSION_OK ||
	    result == INTEL_WIFI_SCAN_SESSION_COMPLETE ||
	    result == INTEL_WIFI_SCAN_SESSION_ABORTED ||
	    result == INTEL_WIFI_SCAN_SESSION_DUPLICATE ||
	    result == INTEL_WIFI_SCAN_SESSION_STALE) {
		return 0;
	}

	/* Reports any other failure through the scan error latch. */
	iwifi_pci_scan_report_error(controller, result);

	/* The failure is reported through the scan error latch. */
	return 0;
}

/*
 * Logs the 2.4 GHz counts of the scan being counted, once: for each channel
 * scanned or heard, chN=dwell-ms/frames/decoded/dropped, where frames are the
 * frame notifications that arrived while the channel was scanned, decoded
 * those that gave a beacon or probe response, and dropped those the decoder
 * refused (a bad check sequence among them).
 */
static void
iwifi_pci_scan_heard_flush(
	struct iwifi_pci_controller *controller)
{
	char line[400];
	size_t used;
	unsigned index;
	int length;

	/* Nothing to log, or already logged, or the trace is off. */
	if (!INTEL_WIFI_SCAN_TRACE || !controller->scan_heard_pending)
		return;
	controller->scan_heard_pending = 0U;

	/* Adds one field per channel with a dwell or a frame, while the line has room. */
	used = 0U;
	line[0] = '\0';
	for (index = 0U; index < IWIFI_PCI_SCAN_HEARD_CHANNELS; index++) {
		/* A channel neither scanned nor heard has no field. */
		if (controller->scan_heard_dwell_us[index] == 0U &&
		    controller->scan_heard_frames[index] == 0U) {
			continue;
		}

		/* Formats the field after the ones before it. */
		length = kern_snprintf(line + used, sizeof(line) - used,
				       " ch%u=%u/%u/%u/%u", index + 1U,
				       (unsigned)(controller->scan_heard_dwell_us[index] / 1000U),
				       (unsigned)controller->scan_heard_frames[index],
				       (unsigned)controller->scan_heard_decoded[index],
				       (unsigned)controller->scan_heard_failed[index]);

		/* A field that does not fit ends the line. */
		if (length < 0 || (size_t)length >= sizeof(line) - used)
			break;
		used += (size_t)length;
	}

	/* Writes the line. */
	kern_logf("intel-wifi: scan 2.4GHz generation=%llu dwell-ms/frames/decoded/dropped:%s\n",
		  (unsigned long long)controller->scan_heard_generation, line);
}

/*
 * Notes the start of a channel's dwell (its request acknowledged at NOW).  A
 * new scan first logs the counts of the one before; a 5 GHz channel logs the
 * 2.4 GHz counts of its scan, which are complete by then.
 */
static void
iwifi_pci_scan_heard_start(
	struct iwifi_pci_controller *controller,
	uint64_t now)
{
	uint64_t generation;
	uint8_t channel;

	/* The counts are kept only for the trace. */
	if (!INTEL_WIFI_SCAN_TRACE)
		return;

	/* A new scan logs the last counts and starts its own. */
	generation = controller->scan_session.common_generation;
	if (controller->scan_heard_generation != generation) {
		/* Logs the counts of the scan before. */
		iwifi_pci_scan_heard_flush(controller);

		/* Clears the counts for the new scan. */
		kern_memset(controller->scan_heard_dwell_us, 0,
			    sizeof(controller->scan_heard_dwell_us));
		kern_memset(controller->scan_heard_frames, 0,
			    sizeof(controller->scan_heard_frames));
		kern_memset(controller->scan_heard_decoded, 0,
			    sizeof(controller->scan_heard_decoded));
		kern_memset(controller->scan_heard_failed, 0,
			    sizeof(controller->scan_heard_failed));
		controller->scan_heard_generation = generation;
	}

	/* A 5 GHz channel: the 2.4 GHz part of the scan is over. */
	channel = controller->scan_session.channel;
	if (channel == 0U || channel > IWIFI_PCI_SCAN_HEARD_CHANNELS) {
		/* Logs the 2.4 GHz counts of the scan. */
		iwifi_pci_scan_heard_flush(controller);
		controller->scan_heard_started = 0U;
		return;
	}

	/* Starts the dwell; the counts are logged later. */
	controller->scan_heard_start_us = now;
	controller->scan_heard_started = 1U;
	controller->scan_heard_pending = 1U;
}

/* Notes the end of a 2.4 GHz channel's dwell (its completion at NOW). */
static void
iwifi_pci_scan_heard_complete(
	struct iwifi_pci_controller *controller,
	uint64_t now)
{
	uint64_t dwell;
	uint8_t channel;

	/* The dwell is kept only for the trace. */
	if (!INTEL_WIFI_SCAN_TRACE)
		return;

	/* Only a dwell that was started in this scan, on a 2.4 GHz channel. */
	channel = controller->scan_session.channel;
	if (!controller->scan_heard_started ||
	    controller->scan_heard_generation !=
		    controller->scan_session.common_generation ||
	    channel == 0U || channel > IWIFI_PCI_SCAN_HEARD_CHANNELS) {
		return;
	}
	controller->scan_heard_started = 0U;

	/* Keeps the dwell, at least 1 us so that the channel shows. */
	dwell = 1U;
	if (now > controller->scan_heard_start_us)
		dwell = now - controller->scan_heard_start_us;
	if (dwell > UINT32_MAX)
		dwell = UINT32_MAX;
	controller->scan_heard_dwell_us[channel - 1U] = (uint32_t)dwell;
}

/*
 * Counts a frame notification of a running scan on its 2.4 GHz channel, and
 * names the BSSID of a decoded beacon or probe response (MPDU) the first
 * time the epoch hears it: the channel scanned, the PHY's channel, flags and
 * rate word, the signal, the frame control and the length.  RESULT is the
 * decoder's; MPDU is NULL for a frame that is not a beacon or probe
 * response.  No frame body is logged.
 */
static void
iwifi_pci_scan_heard_frame(
	struct iwifi_pci_controller *controller,
	int result,
	const struct intel_wifi_rx_delivery *mpdu)
{
	const uint8_t *bssid;
	unsigned channel;
	unsigned index;
	uint16_t frame_control;
	int compared;

	/* Only a running scan's frames, and only for the trace. */
	if (!INTEL_WIFI_SCAN_TRACE || !controller->scan_initialized ||
	    controller->scan_session.phase != INTEL_WIFI_SCAN_SESSION_RUNNING)
		return;

	/* Counts the frame on the 2.4 GHz channel being scanned. */
	channel = controller->scan_session.channel;
	if (channel != 0U && channel <= IWIFI_PCI_SCAN_HEARD_CHANNELS &&
	    controller->scan_heard_generation ==
		    controller->scan_session.common_generation) {
		index = channel - 1U;
		if (controller->scan_heard_frames[index] < UINT16_MAX)
			controller->scan_heard_frames[index]++;
		if (result != INTEL_WIFI_RX_OK &&
		    controller->scan_heard_failed[index] < UINT16_MAX)
			controller->scan_heard_failed[index]++;
		if (result == INTEL_WIFI_RX_OK && mpdu != NULL &&
		    controller->scan_heard_decoded[index] < UINT16_MAX)
			controller->scan_heard_decoded[index]++;
	}

	/* Only a decoded beacon or probe response names its BSSID. */
	if (result != INTEL_WIFI_RX_OK || mpdu == NULL || mpdu->length < 22U)
		return;

	/* A new epoch names every BSSID again. */
	if (controller->scan_heard_epoch != controller->hardware_epoch) {
		controller->scan_heard_epoch = controller->hardware_epoch;
		controller->scan_heard_bssid_count = 0U;
	}

	/* Looks for the BSSID among those already named. */
	bssid = mpdu->frame + 16U;
	for (index = 0U; index < controller->scan_heard_bssid_count; index++) {
		/* Compares the BSSID with a named one. */
		compared = kern_memcmp(controller->scan_heard_bssid[index], bssid, 6U);
		if (compared == 0)
			return;
	}

	/* A full table names no more. */
	if (controller->scan_heard_bssid_count >= IWIFI_PCI_SCAN_HEARD_BSSID_MAX)
		return;

	/* Keeps the BSSID as named. */
	kern_memcpy(controller->scan_heard_bssid[
			    controller->scan_heard_bssid_count], bssid, 6U);
	controller->scan_heard_bssid_count++;

	/* Writes the first sighting. */
	frame_control = (uint16_t)((uint16_t)mpdu->frame[0U] |
				   ((uint16_t)mpdu->frame[1U] << 8));
	kern_logf("intel-wifi: scan heard bssid=%02x:%02x:%02x:%02x:%02x:%02x "
		  "scan-channel=%u channel=%u rssi=%d rate=%08x phy-flags=%04x "
		  "frame-control=%04x length=%u generation=%llu\n",
		  (unsigned)bssid[0], (unsigned)bssid[1], (unsigned)bssid[2],
		  (unsigned)bssid[3], (unsigned)bssid[4], (unsigned)bssid[5],
		  channel, (unsigned)mpdu->channel, (int)mpdu->rssi_dbm,
		  (unsigned)controller->rx_phy.rate_flags,
		  (unsigned)controller->rx_phy.phy_flags, (unsigned)frame_control,
		  (unsigned)mpdu->length,
		  (unsigned long long)controller->scan_session.common_generation);
}

/*
 * Logs a receive notification dropped during a running scan.
 *
 * For the 8000 family's frame notification, a frame whose check sequence
 * failed is not logged (noise); any other drop is logged once per address 3
 * (the BSSID of a beacon) and scan, for at most eight of them, with the
 * result, the frame control, the lengths and the status word.  Other
 * layouts log the first drop of each result per scan.  No frame body is
 * logged.
 */
static void
iwifi_pci_scan_drop_log(
	struct iwifi_pci_controller *controller,
	const struct intel_wifi_protocol_message *message,
	int result)
{
	const struct intel_wifi_fw_api *api;
	const uint8_t *frame;
	uint8_t bssid[6];
	uint32_t status;
	uint32_t bit;
	unsigned frame_control;
	unsigned frame_length;
	unsigned index;
	int pair;

	/* Only a running scan's drops are logged. */
	if (!controller->scan_initialized ||
	    controller->scan_session.phase !=
		    INTEL_WIFI_SCAN_SESSION_RUNNING) {
		return;
	}

	/* A new scan logs again. */
	if (controller->scan_drop_generation !=
	    controller->scan_session.common_generation) {
		controller->scan_drop_generation =
			controller->scan_session.common_generation;
		controller->scan_drop_logged = 0U;
		controller->scan_drop_bssid_count = 0U;
	}

	/* Reads the frame head and status of an 8000 family notification. */
	kern_memset(bssid, 0, sizeof(bssid));
	frame_control = 0U;
	frame_length = 0U;
	status = 0U;
	pair = 0;
	api = iwifi_pci_running_api(controller);
	if (api != NULL && api->rx_layout == INTEL_WIFI_FWAPI_RX_PHY_PAIR &&
	    message->payload != NULL &&
	    message->payload_length >= INTEL_WIFI_RX_PAIR_HEAD_SIZE + 22U) {
		pair = 1;
		frame = message->payload + INTEL_WIFI_RX_PAIR_HEAD_SIZE;
		frame_length = (unsigned)message->payload[0] |
			       ((unsigned)message->payload[1] << 8);
		frame_control = (unsigned)frame[0] | ((unsigned)frame[1] << 8);
		kern_memcpy(bssid, frame + 16U, sizeof(bssid));
		if ((size_t)frame_length + INTEL_WIFI_RX_PAIR_HEAD_SIZE +
			    INTEL_WIFI_RX_PAIR_STATUS_SIZE <=
		    message->payload_length) {
			status = (uint32_t)frame[frame_length] |
				 ((uint32_t)frame[frame_length + 1U] << 8) |
				 ((uint32_t)frame[frame_length + 2U] << 16) |
				 ((uint32_t)frame[frame_length + 3U] << 24);
		}
	}

	/* A frame of the 8000 family: once per BSSID, not for a bad check. */
	if (pair) {
		if ((status & IWIFI_PCI_RX_CHECK_FCS_GOOD) == 0U)
			return;
		for (index = 0U; index < controller->scan_drop_bssid_count;
		     index++) {
			if (kern_memcmp(controller->scan_drop_bssid[index], bssid,
					sizeof(bssid)) == 0) {
				return;
			}
		}
		if (controller->scan_drop_bssid_count >=
		    IWIFI_PCI_SCAN_DROP_BSSID_MAX) {
			return;
		}
		kern_memcpy(controller->scan_drop_bssid[
				    controller->scan_drop_bssid_count],
			    bssid, sizeof(bssid));
		controller->scan_drop_bssid_count++;
	} else {
		/* Another layout: the first drop of each result. */
		if (result < 0 || result >= 32)
			return;
		bit = 1U << (unsigned)result;
		if ((controller->scan_drop_logged & bit) != 0U)
			return;
		controller->scan_drop_logged |= bit;
	}

	/* Writes the drop. */
	kern_logf("intel-wifi: scan frame dropped result=%d group=%u "
		  "opcode=%02x payload=%u frame-length=%u frame-control=%04x "
		  "status=%08x bssid=%02x:%02x:%02x:%02x:%02x:%02x\n",
		  result, (unsigned)message->group, (unsigned)message->opcode,
		  (unsigned)message->payload_length, frame_length, frame_control,
		  (unsigned)status, (unsigned)bssid[0], (unsigned)bssid[1],
		  (unsigned)bssid[2], (unsigned)bssid[3], (unsigned)bssid[4],
		  (unsigned)bssid[5]);
}

/* Normalizes MPDU v5, reports scan frames, and dispatches connection frames. */
static int
iwifi_pci_rx_dispatch(
	struct iwifi_pci_controller *controller,
	const struct intel_wifi_protocol_message *message)
{
	const struct intel_wifi_fw_api *api;
	struct intel_wifi_bss_entry bss_entry;
	struct intel_wifi_rx_delivery mpdu;
	uint16_t frame_control;
	uint16_t subtype;
	int decode_result;
	int dispatch_result;
	int result;

	/* Decodes the frame into cleared staging. */
	kern_memset(&bss_entry, 0, sizeof(bss_entry));
	kern_memset(&mpdu, 0, sizeof(mpdu));
	iwifi_pci_scrub(controller->runtime_frame,
			sizeof(controller->runtime_frame));
	api = iwifi_pci_running_api(controller);
	if (api != NULL && api->rx_layout == INTEL_WIFI_FWAPI_RX_PHY_PAIR) {
		/* The 8000 family: the frame of the last PHY notification. */
		result = drv_intel_wifi_rx_mpdu_decode_pair(
			message, controller->hardware_epoch,
			&controller->rx_phy, controller->runtime_frame,
			sizeof(controller->runtime_frame), &mpdu);
	} else if (api != NULL &&
		   api->rx_layout == INTEL_WIFI_FWAPI_RX_DESCRIPTOR_48) {
		/* The 9000 family: the 48-byte descriptor. */
		result = drv_intel_wifi_rx_mpdu_decode_48(
			message, controller->hardware_epoch,
			controller->runtime_frame,
			sizeof(controller->runtime_frame), &mpdu);
	} else {
		/* The 64-byte descriptor of the newer images. */
		result = drv_intel_wifi_rx_mpdu_decode(
			message, controller->hardware_epoch,
			controller->runtime_frame,
			sizeof(controller->runtime_frame), &mpdu);
	}
	if (result != INTEL_WIFI_RX_OK) {
		/*
		 * A malformed or unsupported over-the-air frame is local to
		 * this receive slot.  Dropping it must not quarantine the
		 * firmware epoch.
		 */
		iwifi_pci_scrub(controller->runtime_frame,
				sizeof(controller->runtime_frame));

		/* Logs the first drop of each result during a scan. */
		iwifi_pci_scan_drop_log(controller, message, result);
		iwifi_pci_scan_heard_frame(controller, result, NULL);

		/* Succeeded: the frame is dropped. */
		return 0;
	}

	/* Reads the frame control field. */
	frame_control = (uint16_t)((uint16_t)mpdu.frame[0U] |
				   ((uint16_t)mpdu.frame[1U] << 8));
	subtype = frame_control & 0x00f0U;

	/* Counts the frame of a running scan for the scan trace. */
	if ((frame_control & 0x000cU) == 0U &&
	    (subtype == 0x0080U || subtype == 0x0050U))
		iwifi_pci_scan_heard_frame(controller, INTEL_WIFI_RX_OK, &mpdu);
	else
		iwifi_pci_scan_heard_frame(controller, INTEL_WIFI_RX_OK, NULL);

	/* Hands a beacon or probe response of a running scan to the scan. */
	if (controller->scan_initialized &&
	    controller->scan_session.phase ==
		    INTEL_WIFI_SCAN_SESSION_RUNNING &&
	    (frame_control & 0x000cU) == 0U &&
	    (subtype == 0x0080U || subtype == 0x0050U)) {
		/* Records the BSS in the staging set of the scan generation. */
		if (controller->bss_staging_initialized &&
		    controller->bss_staging_generation ==
			    controller->scan_session.common_generation) {
			/* Records a frame that decodes as a BSS. */
			decode_result = drv_intel_wifi_bss_decode(
				&mpdu, controller->scan_session.common_generation,
				controller->hardware_epoch, &bss_entry);
			if (decode_result == INTEL_WIFI_BSS_OK) {
				/*
				 * Use the same monotonic observation point
				 * immediately before both private and common
				 * admission decisions.
				 */
				bss_entry.last_seen_ticks = clock_ticks();
				(void)drv_intel_wifi_bss_cache_observe(
					&controller->bss_staging_cache,
					&bss_entry);
			}
		}

		/*
		 * Scan observation copies/latches data without entering radio
		 * callbacks.
		 */
		(void)wlan_station_report_scan_frame(
			controller->station,
			controller->scan_session.common_generation, mpdu.frame,
			mpdu.length, mpdu.rssi_dbm, mpdu.channel);
	}

	/* Hands the frame to the connection, when there is one. */
	dispatch_result = 0;
	if (controller->connection_generation != 0U) {
		dispatch_result = iwifi_pci_connection_rx_dispatch(
			controller, &mpdu, frame_control);
	}

	/* Clears the copies. */
	iwifi_pci_scrub(&bss_entry, sizeof(bss_entry));
	iwifi_pci_scrub(controller->runtime_frame,
			sizeof(controller->runtime_frame));
	if (dispatch_result != 0)
		return dispatch_result;

	/* Succeeded. */
	return 0;
}

/* Converts private coordinator outcomes to one common scan error latch. */
static void
iwifi_pci_scan_report_error(
	struct iwifi_pci_controller *controller,
	int result)
{
	int error;

	/* Nothing to report without a running scan generation. */
	if (controller == NULL ||
	    controller->station == NULL ||
	    !controller->scan_initialized ||
	    controller->scan_session.common_generation == 0U) {
		return;
	}

	/* Logs a failure, discards the staging set and latches the error. */
	error = iwifi_pci_scan_result_errno(result);
	if (error != 0) {
		kern_logf("intel-wifi: scan generation=%u failed result=%d "
			   "error=%d phase=%u\n",
			   (unsigned)controller->scan_session.common_generation,
			   result, error, controller->scan_session.phase);
		iwifi_pci_bss_staging_discard(controller);

		/*
		 * This latch only wakes common work; lifecycle_lock remains the
		 * owner.
		 */
		(void)wlan_station_report_scan_error(
			controller->station,
			controller->scan_session.common_generation, error);
	}
}

/* Maps the scan session's results to errno values. */
static int
iwifi_pci_scan_result_errno(
	int result)
{
	/* Maps each result. */
	switch (result) {
	case INTEL_WIFI_SCAN_SESSION_OK:
	case INTEL_WIFI_SCAN_SESSION_COMPLETE:
	case INTEL_WIFI_SCAN_SESSION_ABORTED:
		/* A success, a completed or an aborted scan. */
		return 0;
	case INTEL_WIFI_SCAN_SESSION_INVALID:
		/* An invalid argument. */
		return EINVAL;
	case INTEL_WIFI_SCAN_SESSION_UNSUPPORTED:
		/* An unsupported firmware. */
		return ENOTSUP;
	case INTEL_WIFI_SCAN_SESSION_BUSY:
		/* A session still running. */
		return EBUSY;
	case INTEL_WIFI_SCAN_SESSION_STALE:
	case INTEL_WIFI_SCAN_SESSION_DUPLICATE:
	case INTEL_WIFI_SCAN_SESSION_OUT_OF_ORDER:
		/* An event that does not belong to the current scan. */
		return ESTALE;
	case INTEL_WIFI_SCAN_SESSION_TIMEOUT:
		/* A timeout. */
		return ETIMEDOUT;
	case INTEL_WIFI_SCAN_SESSION_COMMAND:
	case INTEL_WIFI_SCAN_SESSION_FAILED:
	default:
		/* Any other failure is an I/O failure. */
		return EIO;
	}
}

/* Dispatches one recycled-safe copy; no DMA pointer crosses this boundary. */
static int
iwifi_pci_runtime_event_dispatch(
	struct iwifi_pci_controller *controller,
	const uint8_t *bytes,
	size_t length,
	const struct intel_wifi_boot_received_event *event)
{
	struct intel_wifi_event decoded;
	struct intel_wifi_protocol_message message;
	uint64_t now;
	int tx_event;
	int handled;
	int legacy;
	int result;

	/* Refuses missing arguments and an event of another epoch or length. */
	if (controller == NULL ||
	    bytes == NULL ||
	    event == NULL ||
	    event->generation == 0U ||
	    event->generation != controller->hardware_epoch ||
	    event->length != length) {
		return EINVAL;
	}

	/* Clears the decoded event and the message. */
	kern_memset(&decoded, 0, sizeof(decoded));
	kern_memset(&message, 0, sizeof(message));

	/* Decodes the event. */
	result = iwifi_pci_event_message(bytes, length, event, &decoded,
					 &message);
	if (result != 0)
		return result;

	/* Reads the clock. */
	result = iwifi_pci_clock_us(controller, &now);
	if (result != 0)
		return EIO;

	/* Notes whether the device runs the older images' commands. */
	legacy = 0;
	if (controller->model->boot_flow == INTEL_WIFI_BOOT_SPLIT)
		legacy = 1;

	/* Hands a transmit event to the transmit ring. */
	tx_event = iwifi_pci_tx_event(&decoded);
	if (tx_event) {
		/* An older image's response keeps its wire family. */
		if (legacy) {
			message.group = decoded.flags &
				(uint8_t)~INTEL_WIFI_PROTOCOL_COMMAND_FAILED_MASK;
		}

		/* Reports a failed dispatch. */
		result = iwifi_pci_tx_dispatch(controller, &message);
		if (result != 0)
			return result;

		/* Succeeded. */
		return 0;
	}

	/*
	 * Hands a second-generation block-ack notice to the transmit rings:
	 * it retires the frames the firmware sent in an aggregate.
	 */
	if (!legacy &&
	    message.group == INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC &&
	    message.opcode == INTEL_WIFI_BLOCKACK_NOTICE_OPCODE) {
		/* Reports a failed dispatch. */
		result = iwifi_pci_blockack_dispatch(controller, &message);
		if (result != 0)
			return result;

		/* Succeeded. */
		return 0;
	}

	/*
	 * Hands a second-generation release of held frames (the firmware's
	 * timer, or a block-ack request of the access point) to the receive
	 * sessions.
	 */
	if (!legacy &&
	    message.group == INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC &&
	    (message.opcode == INTEL_WIFI_BLOCKACK_RELEASE_OPCODE ||
	     message.opcode == INTEL_WIFI_BLOCKACK_REQUEST_RELEASE_OPCODE) &&
	    (decoded.queue & 0x80U) != 0U) {
		/* Reports a failed dispatch. */
		result = iwifi_pci_rx_release_dispatch(controller, &message);
		if (result != 0)
			return result;

		/* Succeeded. */
		return 0;
	}

	/*
	 * Matches the answer of a command sent without waiting; a ring the
	 * answer finds untrusted is a failed dispatch.
	 */
	if ((decoded.queue & 0x80U) == 0U) {
		handled = 0;
		result = iwifi_pci_cmdq_dispatch(controller, bytes, length,
						 decoded.queue, decoded.index,
						 &handled);
		if (result != 0)
			return result;

		/* Succeeded: the answer was one of them. */
		if (handled)
			return 0;
	}

	/* Hands a command answer to the scan session. */
	if ((decoded.queue & 0x80U) == 0U) {
		/* Reports a failed dispatch. */
		result = iwifi_pci_scan_command_dispatch(
			controller, bytes, length, now);
		if (result != 0)
			return result;

		/* Succeeded. */
		return 0;
	}

	/*
	 * Hands a scan notification to the scan session; an older image may
	 * send it in either classic family.
	 */
	if ((message.group == INTEL_WIFI_SCAN_FAMILY_CLASSIC ||
	     (legacy &&
	      message.group == INTEL_WIFI_SCAN_FAMILY_CLASSIC_WIDE)) &&
	    (message.opcode == INTEL_WIFI_SCAN_FINISHED_OPCODE ||
	     message.opcode == INTEL_WIFI_SCAN_PASS_FINISHED_OPCODE)) {
		/* Reports a failed dispatch. */
		result = iwifi_pci_scan_notification_dispatch(
			controller, &message, now);
		if (result != 0)
			return result;

		/* Succeeded. */
		return 0;
	}

	/*
	 * Keeps an 8000-family PHY notification for the frame after it; one
	 * that does not decode leaves the frame without radio information,
	 * which drops it.
	 */
	if (legacy &&
	    message.group == INTEL_WIFI_RX_FRAME_FAMILY &&
	    message.opcode == INTEL_WIFI_RX_PHY_OPCODE) {
		result = drv_intel_wifi_rx_phy_decode(
			&message, controller->hardware_epoch,
			&controller->rx_phy);
		if (result != INTEL_WIFI_RX_OK)
			controller->rx_phy.valid = 0U;

		/* Succeeded: an over-the-air notification is local to it. */
		return 0;
	}

	/* Hands a received frame to the receive path. */
	if (message.group == INTEL_WIFI_RX_FRAME_FAMILY &&
	    message.opcode == INTEL_WIFI_RX_FRAME_OPCODE) {
		/* Reports a failed dispatch. */
		result = iwifi_pci_rx_dispatch(controller, &message);
		if (result != 0)
			return result;

		/* Succeeded. */
		return 0;
	}

	/* Logs a rate the firmware's rate control announced. */
	if (!legacy &&
	    message.group == INTEL_WIFI_RATEFW_GROUP &&
	    message.opcode == INTEL_WIFI_RATEFW_NOTICE_OPCODE) {
		iwifi_pci_ratefw_notice(controller, &message);

		/* Succeeded: the notification only informs. */
		return 0;
	}

	/*
	 * Hands a time reservation notice to the association session: the
	 * newer images' in the MAC configuration family, the older images'
	 * time event notice in the classic family.
	 */
	if (((!legacy &&
	      message.group == INTEL_WIFI_ASSOC_FAMILY_LINK_SETUP &&
	      message.opcode ==
		      INTEL_WIFI_ASSOC_TIME_RESERVATION_NOTICE_OPCODE) ||
	     (legacy &&
	      message.group == INTEL_WIFI_ASSOC_FAMILY_CLASSIC &&
	      message.opcode == INTEL_WIFI_ASSOC_LEGACY_TIME_NOTICE_OPCODE)) &&
	    controller->association_initialized) {
		/* An expired, ignored, repeated or stale notice is accepted. */
		result = drv_intel_wifi_assoc_session_event_accept(
			&controller->association, &message,
			controller->connection_generation,
			controller->hardware_epoch);
		if (result == INTEL_WIFI_ASSOC_SESSION_EXPIRED ||
		    result == INTEL_WIFI_ASSOC_EVENT_IGNORED ||
		    result == INTEL_WIFI_ASSOC_DUPLICATE ||
		    result == INTEL_WIFI_ASSOC_STALE) {
			return 0;
		}

		/* Reports the failure. */
		return EIO;
	}

	/* Succeeded: any other event is ignored. */
	return 0;
}

/* Retains an exact post-recycle notification until the common gate unwinds. */
static int
iwifi_pci_deferred_event_enqueue(
	struct iwifi_pci_controller *controller,
	const uint8_t *bytes,
	const struct intel_wifi_boot_received_event *received)
{
	struct iwifi_pci_deferred_event *slot;
	unsigned index;

	/* Refuses missing arguments and an event of another epoch or size. */
	if (controller == NULL ||
	    bytes == NULL ||
	    received == NULL ||
	    received->length == 0U ||
	    received->length > INTEL_WIFI_BOOT_EVENT_CAPACITY ||
	    received->generation == 0U ||
	    received->generation != controller->hardware_epoch) {
		return EINVAL;
	}

	/* Refuses an event when the queue is full, which fails the waited command. */
	if (controller->deferred_event_count >= IWIFI_DEFERRED_EVENT_LIMIT) {
		kern_logf("intel-wifi: notification queue full during a "
			  "waited command\n");
		return ENOBUFS;
	}

	/* Copies the event to the tail of the queue. */
	index = (controller->deferred_event_head +
		 controller->deferred_event_count) %
		IWIFI_DEFERRED_EVENT_LIMIT;
	slot = &controller->deferred_event[index];
	kern_memset(slot, 0, sizeof(*slot));
	slot->received = *received;
	kern_memcpy(slot->bytes, bytes, received->length);
	controller->deferred_event_count++;

	/* Asks for a poll to drain the queue. */
	if (controller->net_device != NULL)
		net_device_schedule_poll(controller->net_device);

	/* Succeeded. */
	return 0;
}

/* Dispatches one copied notification only from the outer poll safe point. */
static int
iwifi_pci_deferred_event_drain_one(
	struct iwifi_pci_controller *controller)
{
	struct iwifi_pci_deferred_event *slot;
	struct intel_wifi_boot_received_event received;
	int result;

	/* Nothing to drain. */
	if (controller == NULL || controller->deferred_event_count == 0U)
		return ENOENT;

	/* A drain already runs. */
	if (controller->deferred_event_draining)
		return EBUSY;

	/* Refuses a slot of an invalid size. */
	slot = &controller->deferred_event[controller->deferred_event_head];
	if (slot->received.length == 0U ||
	    slot->received.length > sizeof(controller->deferred_dispatch_event)) {
		return EIO;
	}

	/* Takes the oldest event off the queue. */
	received = slot->received;
	kern_memcpy(controller->deferred_dispatch_event, slot->bytes,
	       received.length);
	iwifi_pci_scrub(slot, sizeof(*slot));
	controller->deferred_event_head =
		(controller->deferred_event_head + 1U) %
		IWIFI_DEFERRED_EVENT_LIMIT;
	controller->deferred_event_count--;

	/* Dispatches the event and clears its copy. */
	controller->deferred_event_draining = 1U;
	result = iwifi_pci_runtime_event_dispatch(
		controller, controller->deferred_dispatch_event,
		received.length, &received);
	iwifi_pci_scrub(controller->deferred_dispatch_event, received.length);
	controller->deferred_event_draining = 0U;
	if (result != 0)
		return result;

	/* Succeeded. */
	return 0;
}

/* Scrubs every copied notification when its firmware epoch is retired. */
static void
iwifi_pci_deferred_event_clear(
	struct iwifi_pci_controller *controller)
{
	/* Nothing to clear without a controller. */
	if (controller == NULL)
		return;

	/* Empties the queue and clears every copy. */
	controller->deferred_event_head = 0U;
	controller->deferred_event_count = 0U;
	controller->deferred_event_draining = 0U;
	iwifi_pci_scrub(controller->deferred_event,
			sizeof(controller->deferred_event));
	iwifi_pci_scrub(controller->deferred_dispatch_event,
			sizeof(controller->deferred_dispatch_event));
}

/* Reads a little-endian 32-bit value. */
static uint32_t
iwifi_pci_get_le32(
	const uint8_t bytes[4])
{
	/* Assembles the word from its four bytes, least significant first. */
	return (uint32_t)bytes[0U] | ((uint32_t)bytes[1U] << 8) |
	       ((uint32_t)bytes[2U] << 16) | ((uint32_t)bytes[3U] << 24);
}

/* Coherent TX allocations need only an ordered visibility boundary. */
static int
iwifi_pci_tx_sync_for_device(
	void *argument,
	const struct drv_dma_buffer *buffer,
	size_t offset,
	size_t length)
{
	struct iwifi_pci_controller *controller;
	int coherent;

	/*
	 * Refuses missing arguments, a range outside the buffer and a controller
	 * without a runtime.
	 */
	controller = argument;
	if (controller == NULL ||
	    buffer == NULL ||
	    buffer->address == NULL ||
	    buffer->device_address == 0U ||
	    offset > buffer->size ||
	    length > buffer->size - offset ||
	    !controller->runtime_initialized) {
		return -1;
	}

	/* Refuses DMA memory that is not coherent. */
	coherent = drv_dma_device_is_coherent(controller->frame_ring.dma_device);
	if (!coherent)
		return -1;

	/* Succeeded: orders the writes before the device reads them. */
	kern_io_write_barrier();
	return 0;
}

/* Rings only the API89 queue-1 write-pointer doorbell. */
static int
iwifi_pci_tx_write32(
	void *argument,
	uint32_t offset,
	uint32_t value)
{
	struct iwifi_pci_controller *controller;
	int result;

	/* Refuses any other register and a missing register write. */
	controller = argument;
	if (controller == NULL ||
	    offset != INTEL_WIFI_TX_RING_WRITE_POINTER_REGISTER ||
	    controller->mmio.ops == NULL ||
	    controller->mmio.ops->csr_write32 == NULL) {
		return -1;
	}

	/* Orders the ring's writes before the doorbell, then rings it. */
	kern_io_write_barrier();
	result = controller->mmio.ops->csr_write32(
		controller->mmio.argument, offset, value);
	if (result != 0)
		return result;

	/* Succeeded. */
	return 0;
}

/* Reads the device clock for the association session; UINT64_MAX on failure. */
static uint64_t
iwifi_pci_assoc_clock_us(
	void *argument)
{
	uint64_t now;
	int result;

	/* A failed read is the end of time, which expires every command. */
	result = iwifi_pci_clock_us(argument, &now);
	if (result != 0)
		return UINT64_MAX;

	/* Reports the time. */
	return now;
}

/* Converts one common-clock deadline into a bounded device-clock interval. */
static int
iwifi_pci_command_timeout(
	struct iwifi_pci_controller *controller,
	uint64_t deadline_ticks,
	uint64_t now_us,
	uint64_t *timeout_us,
	uint64_t *deadline_us)
{
	uint64_t now_ticks;
	uint64_t remaining_ticks;
	uint64_t remaining_us;

	/* Refuses missing arguments. */
	if (controller == NULL || timeout_us == NULL || deadline_us == NULL)
		return EINVAL;
	remaining_us = IWIFI_DIRECT_TIMEOUT_US;

	/* Bounds the interval by a set deadline. */
	if (deadline_ticks != 0U && deadline_ticks != UINT64_MAX) {
		/* Refuses a deadline that has passed. */
		now_ticks = clock_ticks();
		if (now_ticks >= deadline_ticks)
			return ETIMEDOUT;

		/*
		 * Converts the remaining ticks, keeping the bound on overflow.
		 */
		remaining_ticks = deadline_ticks - now_ticks;
		if (remaining_ticks > UINT64_MAX / 1000000U) {
			remaining_us = IWIFI_DIRECT_TIMEOUT_US;
		} else {
			remaining_us =
				kern_ticks_to_us(remaining_ticks);

			/* Rounds a remainder below 1 us up to 1 us. */
			if (remaining_us == 0U)
				remaining_us = 1U;

			/* Never exceeds the bound. */
			if (remaining_us > IWIFI_DIRECT_TIMEOUT_US)
				remaining_us = IWIFI_DIRECT_TIMEOUT_US;
		}
	}

	/* Refuses a deadline beyond the device clock. */
	if (now_us > UINT64_MAX - remaining_us)
		return EOVERFLOW;

	/* Succeeded: reports the interval and the deadline. */
	*timeout_us = remaining_us;
	*deadline_us = now_us + remaining_us;
	return 0;
}

/*
 * Reads a bounded AX210-family SRAM range while an outer command owns the NIC.
 * The HBUS data window advances by one dword after every successful read.
 */
static int
iwifi_pci_sram_read_locked(
	struct iwifi_pci_controller *controller,
	uint32_t address,
	uint32_t *words,
	size_t count)
{
	size_t index;
	int result;

	/*
	 * Refuses missing arguments, a misplaced or misaligned range, a range
	 * beyond the address space, a NIC not held awake, and missing register
	 * access.
	 */
	if (controller == NULL ||
	    words == NULL ||
	    count == 0U ||
	    !drv_intel_wifi_error_log_address_valid(controller->model->family,
						    address) ||
	    count - 1U > (UINT32_MAX - address) / sizeof(uint32_t) ||
	    controller->mmio.wake_hold_depth == 0U ||
	    controller->mmio.ops == NULL ||
	    controller->mmio.ops->csr_read32 == NULL ||
	    controller->mmio.ops->csr_write32 == NULL) {
		return EINVAL;
	}

	/* Points the data window at the address. */
	result = controller->mmio.ops->csr_write32(controller->mmio.argument,
						   IWIFI_CSR_SRAM_READ_ADDRESS,
						   address);
	if (result != 0)
		return EIO;
	kern_io_barrier();

	/* Reads the words in turn. */
	for (index = 0U; index < count; index++) {
		/* A failed read clears what was read. */
		result = controller->mmio.ops->csr_read32(
			controller->mmio.argument, IWIFI_CSR_SRAM_READ_DATA,
			&words[index]);
		if (result != 0) {
			kern_memset(words, 0, count * sizeof(*words));

			/* Reports the failure. */
			return EIO;
		}
	}

	/* Succeeded. */
	return 0;
}

/*
 * Captures only the stable LMAC/UMAC error-table fields needed to identify a
 * firmware assertion.  The ALIVE pointers are firmware-owned SRAM addresses;
 * cache-control tag bits are not part of the address.
 *
 * The SRAM window is read only while the NIC is held awake.  A waited
 * command already holds it; the poll that finds the fatal cause does not,
 * so the dump takes its own hold for the reads and releases it after.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/
 * pcie/gen1_2/trans.c (iwl_trans_pcie_read_mem: the device memory is read
 * with NIC access grabbed, also after a firmware error).
 */
static void
iwifi_pci_firmware_error_dump(
	struct iwifi_pci_controller *controller)
{
	const struct intel_wifi_protocol_alive *alive;
	uint32_t lmac[IWIFI_LMAC_ERROR_WORD_COUNT];
	uint32_t umac[IWIFI_UMAC_ERROR_WORD_COUNT];
	uint32_t lmac_address;
	uint32_t umac_address;
	int lmac_result;
	int umac_result;
	int hold_result;
	int held;

	/* Nothing to read without a controller. */
	if (controller == NULL)
		return;

	/* The tables are known only from a healthy ALIVE. */
	alive = iwifi_pci_running_alive(controller);
	if (alive == NULL ||
	    alive->status != INTEL_WIFI_PROTOCOL_ALIVE_HEALTHY) {
		kern_logf("intel-wifi: firmware error table unavailable "
			   "alive=%u status=%04x\n",
			   (unsigned)(alive != NULL),
			   alive != NULL ? alive->status : 0U);

		/* Nothing can be read. */
		return;
	}

	/* Holds the NIC awake for the reads unless a command already does. */
	held = 0;
	if (controller->mmio.wake_hold_depth == 0U) {
		hold_result = drv_intel_wifi_mmio_wake_hold(&controller->mmio);
		if (hold_result != INTEL_WIFI_MMIO_OK) {
			kern_logf("intel-wifi: firmware error table unavailable "
				  "(the NIC does not wake: %d)\n",
				  hold_result);

			/* Nothing can be read. */
			return;
		}
		held = 1;
	}

	/* Reads both tables. */
	kern_memset(lmac, 0, sizeof(lmac));
	kern_memset(umac, 0, sizeof(umac));
	lmac_address = alive->lmac[0].error_log_address;
	umac_address = alive->umac.upper_error_log_address &
		       ~IWIFI_SRAM_POINTER_TAG_BITS;
	lmac_result = iwifi_pci_sram_read_locked(controller, lmac_address, lmac,
						 IWIFI_LMAC_ERROR_WORD_COUNT);
	umac_result = iwifi_pci_sram_read_locked(controller, umac_address, umac,
						 IWIFI_UMAC_ERROR_WORD_COUNT);

	/* Releases the hold the dump took; a failed release is only logged. */
	if (held && iwifi_pci_wake_release(controller) != 0)
		kern_logf("intel-wifi: NIC release after the error dump failed\n");

	/* Logs the LMAC table, or why it could not be read. */
	if (lmac_result == 0) {
		kern_logf(
			"intel-wifi: LMAC firmware error ptr=%08x valid=%08x "
			"id=%08x data=%08x/%08x/%08x hcmd=%08x last=%08x "
			"isr=%08x/%08x/%08x/%08x/%08x\n",
			lmac_address, lmac[0U], lmac[1U], lmac[7U], lmac[8U],
			lmac[9U], lmac[23U], lmac[29U], lmac[24U], lmac[25U],
			lmac[26U], lmac[27U], lmac[28U]);
	} else {
		kern_logf("intel-wifi: LMAC firmware error unavailable "
			   "ptr=%08x result=%d\n",
			   lmac_address, lmac_result);
	}

	/* Logs the UMAC table, or why it could not be read. */
	if (umac_result == 0) {
		kern_logf(
			"intel-wifi: UMAC firmware error ptr=%08x valid=%08x "
			"id=%08x data=%08x/%08x/%08x hcmd=%08x isr=%08x\n",
			umac_address, umac[0U], umac[1U], umac[6U], umac[7U],
			umac[8U], umac[13U], umac[14U]);
	} else {
		kern_logf("intel-wifi: UMAC firmware error unavailable "
			   "ptr=%08x result=%d\n",
			   umac_address, umac_result);
	}

	/* Notes a firmware that reports its platform data missing. */
	if (umac_result == 0 && iwifi_pci_umac_error_pnvm_missing(umac[1U])) {
		kern_logf("intel-wifi: firmware reports PNVM data missing "
			  "(UMAC id=%08x)\n", umac[1U]);
	}

	/* Notes a table that holds the fill pattern, not a written table. */
	if (lmac_result == 0 && (lmac[0U] & 0xfffffff0U) == 0xa5a5a5a0U) {
		kern_logf("intel-wifi: LMAC firmware error table holds the "
			  "fill pattern (%08x); it was not written\n",
			  lmac[0U]);
	}
	if (umac_result == 0 && (umac[0U] & 0xfffffff0U) == 0xa5a5a5a0U) {
		kern_logf("intel-wifi: UMAC firmware error table holds the "
			  "fill pattern (%08x); it was not written\n",
			  umac[0U]);
	}
}

/*
 * Reports whether a UMAC error id is the firmware's report that its platform
 * data (PNVM) is missing; the top four bits of the id are flags.
 */
static int
iwifi_pci_umac_error_pnvm_missing(
	uint32_t id)
{
	/* The id the firmware raises when it needs platform data it lacks. */
	return (id & ~0xf0000000U) == 0x0010070dU;
}

/*
 * The firmware layouts of the running operational image: the two-image
 * coordinator's while its runtime image runs, the operational start's while
 * its image runs; NULL when no operational image runs.
 */
static const struct intel_wifi_fw_api *
iwifi_pci_running_api(
	const struct iwifi_pci_controller *controller)
{
	/* A two-image device runs on the coordinator's image. */
	if (controller->model->boot_flow == INTEL_WIFI_BOOT_SPLIT) {
		if (controller->boot_split.state !=
		    INTEL_WIFI_BOOT_SPLIT_STATE_RUNNING) {
			return NULL;
		}
		return &controller->boot_split.api;
	}

	/* A unified device runs on the operational start's image. */
	if (!controller->runtime_initialized ||
	    controller->runtime_start.state !=
		    INTEL_WIFI_RUNTIME_START_STATE_RUNNING) {
		return NULL;
	}
	return &controller->runtime_start.api;
}

/*
 * The command transaction of the running operational image, or NULL when no
 * operational image runs or its transaction is not set up.
 */
static struct intel_wifi_command_transaction *
iwifi_pci_running_commands(
	struct iwifi_pci_controller *controller)
{
	/* A two-image device sends through the coordinator's transaction. */
	if (controller->model->boot_flow == INTEL_WIFI_BOOT_SPLIT) {
		if (controller->boot_split.state !=
			    INTEL_WIFI_BOOT_SPLIT_STATE_RUNNING ||
		    !controller->boot_split.commands.initialized) {
			return NULL;
		}
		return &controller->boot_split.commands;
	}

	/* A unified device sends through the operational start's. */
	if (!controller->runtime_initialized ||
	    controller->runtime_start.state !=
		    INTEL_WIFI_RUNTIME_START_STATE_RUNNING ||
	    !controller->runtime_start.commands_initialized) {
		return NULL;
	}
	return &controller->runtime_start.commands;
}

/*
 * The ALIVE of the running operational image, which names its error tables,
 * or NULL when none was accepted.
 */
static const struct intel_wifi_protocol_alive *
iwifi_pci_running_alive(
	const struct iwifi_pci_controller *controller)
{
	/* A two-image device: the runtime image's ALIVE. */
	if (controller->model->boot_flow == INTEL_WIFI_BOOT_SPLIT) {
		if (!controller->boot_split.runtime_alive_valid)
			return NULL;
		return &controller->boot_split.runtime_alive;
	}

	/* A unified device: the operational start's ALIVE. */
	if (!controller->runtime_start.alive_accepted)
		return NULL;
	return &controller->runtime_start.alive;
}

/*
 * Performs one exact synchronous command while lifecycle_lock owns the
 * transport.  Asynchronous notifications are copied to a bounded queue and
 * dispatched only after the outer common callback has unwound; only the
 * matching oldest command response retires the slot.
 */
static int
iwifi_pci_direct_command(
	struct iwifi_pci_controller *controller,
	const struct intel_wifi_command_request *request,
	uint64_t deadline_ticks,
	uint8_t *response,
	size_t response_capacity,
	size_t *response_length,
	struct intel_wifi_protocol_message *completed_message,
	struct intel_wifi_protocol_pending_command *completed_pending)
{
	const uint8_t *error_payload;
	const char *reason;
	uint16_t bad_sequence;
	uint32_t error_type;
	uint32_t error_service;
	uint8_t event_group;
	uint64_t slot_address;
	struct intel_wifi_boot_received_event received;
	struct intel_wifi_command_transaction *commands;
	struct intel_wifi_trans_gen1 *gen1;
	struct intel_wifi_command_handle handle;
	struct intel_wifi_command_entry *entry;
	struct intel_wifi_event decoded;
	struct intel_wifi_protocol_pending_command pending;
	uint64_t deadline_us;
	uint64_t now_us;
	uint64_t timeout_us;
	size_t pending_count;
	size_t unwaited_count;
	size_t length;
	unsigned index;
	int command_submitted;
	int decode_result;
	int handled;
	int tx_event;
	int lock_result;
	int result;
	int unlock_result;

	/* Refuses missing arguments. */
	if (controller == NULL ||
	    request == NULL ||
	    response_length == NULL ||
	    (response_capacity != 0U && response == NULL)) {
		return EBUSY;
	}

	/* Refuses a controller whose operational firmware is not running. */
	commands = iwifi_pci_running_commands(controller);
	if (commands == NULL || !controller->runtime_active)
		return EBUSY;

	/* Refuses a firmware that a recovery has given up on, without waiting. */
	if (controller->firmware_halted)
		return EIO;

	/*
	 * Refuses a second waited command while another command is
	 * outstanding.  Commands sent without waiting may stay on the ring:
	 * their answers come first and are matched during the wait.
	 */
	pending_count = drv_intel_wifi_command_pending_count(commands);
	unwaited_count = drv_intel_wifi_cmdq_count(&controller->cmdq);
	if (pending_count != unwaited_count)
		return EBUSY;
	*response_length = 0U;

	/* Clears the optional message output. */
	if (completed_message != NULL)
		kern_memset(completed_message, 0, sizeof(*completed_message));

	/* Clears the optional pending-command output and the cause records. */
	if (completed_pending != NULL)
		kern_memset(completed_pending, 0, sizeof(*completed_pending));
	kern_memset(&handle, 0, sizeof(handle));
	kern_memset(&pending, 0, sizeof(pending));
	controller->command_fh_causes = 0U;
	controller->command_hw_causes = 0U;
	controller->command_raw_fh_causes = 0U;
	controller->command_raw_hw_causes = 0U;

	/* Converts the deadline into a timeout. */
	result = iwifi_pci_clock_us(controller, &now_us);
	if (result == 0) {
		result = iwifi_pci_command_timeout(controller, deadline_ticks,
						   now_us, &timeout_us,
						   &deadline_us);
	}

	/* Reports a failed conversion. */
	if (result != 0)
		return result;

	/* Holds the NIC awake. */
	lock_result = iwifi_pci_wake_hold(controller);
	if (lock_result != 0)
		return EIO;
	command_submitted = 0;

	/* Submits the command and keeps its pending record. */
	result = drv_intel_wifi_command_submit(commands, request, now_us,
						timeout_us, &handle);
	if (result == INTEL_WIFI_COMMAND_OK) {
		command_submitted = 1;
		entry = &commands->entry[handle.token.index];
		pending = entry->pending;
		result = 0;
	} else {
		result = EIO;
	}

	/* Starts counting the events received. */
	index = 0U;

	/* Receives events until the answer arrives or the bounds run out. */
	while (result == 0 && index < IWIFI_DIRECT_EVENT_LIMIT) {
		kern_memset(&received, 0, sizeof(received));

		/* A timeout or a receive failure ends the wait. */
		result = iwifi_pci_receive_event(
			controller, deadline_us, controller->runtime_event,
			sizeof(controller->runtime_event), &received);
		if (result == INTEL_WIFI_BOOT_RECEIVE_TIMEOUT) {
			result = ETIMEDOUT;
			break;
		}

		/* A receive failure ends the wait. */
		if (result != INTEL_WIFI_BOOT_RECEIVE_OK) {
			result = EIO;
			break;
		}

		/* Refuses an event of another epoch or of an invalid size. */
		if (received.generation != controller->hardware_epoch ||
		    received.length == 0U ||
		    received.length > sizeof(controller->runtime_event)) {
			result = EIO;
			break;
		}

		/* Refuses an event that does not decode. */
		decode_result = drv_intel_wifi_event_decode(
			controller->runtime_event, received.length, &decoded);
		if (decode_result != INTEL_WIFI_SUCCESS) {
			result = EIO;
			break;
		}

		/*
		 * Defers a transmit event, or retires its frame at once while a
		 * rollback flushes the queues.  A flush answers every frame of
		 * the two queues ahead of its own answer, so the frames it
		 * retires are not counted against the event bound; the command's
		 * deadline still bounds the wait.
		 */
		tx_event = iwifi_pci_tx_event(&decoded);
		if (tx_event) {
			if (controller->tx_retire_unreported) {
				result = iwifi_pci_tx_retire_unreported(
					controller, controller->runtime_event,
					&received);
			} else {
				result = iwifi_pci_deferred_event_enqueue(
					controller, controller->runtime_event,
					&received);
				index++;
			}
			iwifi_pci_scrub(controller->runtime_event,
					received.length);
			continue;
		}

		/* Defers a notification, logging a command rejection. */
		if ((decoded.queue & 0x80U) != 0U) {
			event_group =
				decoded.flags &
				(uint8_t)~INTEL_WIFI_PROTOCOL_COMMAND_FAILED_MASK;

			/* Logs the firmware's rejection of a command. */
			if (event_group == INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC &&
			    decoded.command.opcode ==
				    IWIFI_COMMAND_REJECTION_OPCODE) {
				/* Logs a well-formed rejection's fields. */
				error_payload = controller->runtime_event +
						decoded.payload_offset;
				if (decoded.payload_length ==
				    IWIFI_COMMAND_REJECTION_SIZE) {
					bad_sequence =
						(uint16_t)error_payload[6U] |
						((uint16_t)error_payload[7U]
						 << 8);
					error_type =
						iwifi_pci_get_le32(error_payload);
					error_service = iwifi_pci_get_le32(
						error_payload + 8U);
					kern_logf("intel-wifi: firmware "
						   "command error "
						   "type=%08x command=%02x "
						   "sequence=%04x "
						   "service=%08x\n",
						   error_type,
						   error_payload[4U],
						   bad_sequence,
						   error_service);
				} else {
					kern_logf("intel-wifi: malformed "
						   "firmware "
						   "command error length=%u\n",
						   (unsigned)decoded
							   .payload_length);
				}
			}

			/* Defers the notification. */
			result = iwifi_pci_deferred_event_enqueue(
				controller, controller->runtime_event,
				&received);
			iwifi_pci_scrub(controller->runtime_event,
					received.length);
			index++;
			continue;
		}

		/* Matches the answer of a command sent without waiting. */
		if (decoded.queue != handle.token.queue ||
		    decoded.index != handle.token.index) {
			handled = 0;
			result = iwifi_pci_cmdq_dispatch(
				controller, controller->runtime_event,
				received.length, decoded.queue, decoded.index,
				&handled);

			/* A ring the answer finds untrusted ends the wait. */
			if (result != 0) {
				iwifi_pci_scrub(controller->runtime_event,
						received.length);
				break;
			}

			/* Counts a matched answer and waits on. */
			if (handled) {
				iwifi_pci_scrub(controller->runtime_event,
						received.length);
				index++;
				continue;
			}
		}

		/* Completes the command with its answer. */
		length = 0U;
		result = drv_intel_wifi_command_complete(
			commands,
			controller->runtime_event, received.length,
			controller->hardware_epoch, response,
			response_capacity, &length);
		if (result == INTEL_WIFI_COMMAND_OK) {
			*response_length = length;

			/* Reports the pending record when it is asked for. */
			if (completed_pending != NULL)
				*completed_pending = pending;

			/*
			 * Reports the answer as a message when it is asked for.
			 */
			if (completed_message != NULL) {
				completed_message->opcode =
					decoded.command.opcode;
				completed_message->group =
					decoded.flags &
					(uint8_t)~INTEL_WIFI_PROTOCOL_COMMAND_FAILED_MASK;
				completed_message->version =
					pending.response_version;
				completed_message->flags =
					decoded.flags;
				completed_message->queue =
					decoded.queue;
				completed_message->index =
					decoded.index;
				completed_message->generation =
					controller->hardware_epoch;
				completed_message->payload = response;
				completed_message->payload_length =
					length;
			}

			/* Retires the command. */
			result = 0;
			command_submitted = 0;
		} else {
			kern_logf(
				"intel-wifi: command completion "
				"rejected "
				"request=%02x/%02x response=%02x/%02x "
				"flags=%02x queue=%02x index=%02x "
				"payload=%u "
				"expected=%u..%u result=%d\n",
				(unsigned)request->command.group,
				(unsigned)request->command.opcode,
				(unsigned)(decoded.flags &
					   (uint8_t)~INTEL_WIFI_PROTOCOL_COMMAND_FAILED_MASK),
				(unsigned)decoded.command.opcode,
				(unsigned)decoded.flags,
				(unsigned)decoded.queue,
				(unsigned)decoded.index,
				(unsigned)decoded.payload_length,
				(unsigned)request
					->minimum_response_length,
				(unsigned)request
					->maximum_response_length,
				result);
			result = EIO;
		}

		/* Clears the event and ends the wait. */
		iwifi_pci_scrub(controller->runtime_event,
				received.length);
		break;
	}

	/* An exhausted event budget is a timeout. */
	if (result == 0 && index == IWIFI_DIRECT_EVENT_LIMIT)
		result = ETIMEDOUT;

	/* Dumps the firmware's error tables after a fatal cause. */
	if (result != 0 &&
	    command_submitted &&
	    ((controller->command_fh_causes &
	      INTEL_WIFI_TRANSPORT_QUEUE_CAUSE_FAULT) != 0U ||
	     (controller->command_hw_causes &
	      INTEL_WIFI_TRANSPORT_EVENT_FATAL_CAUSES) != 0U)) {
		iwifi_pci_firmware_error_dump(controller);
	}

	/* Names the bound a timed-out command ran out of. */
	if (index == IWIFI_DIRECT_EVENT_LIMIT)
		reason = "event-limit";
	else
		reason = "deadline";

	/* Logs a first-generation timeout with its queues' state. */
	gen1 = drv_intel_wifi_trans_gen1_of(&controller->trans);
	if (result == ETIMEDOUT && command_submitted && gen1 != NULL) {
		kern_logf("intel-wifi: command timeout opcode=%02x group=%02x "
			   "token=%u events=%u reason=%s "
			   "int=%08x fh-int=%08x rx-read=%u rx-write=%u "
			   "cmd-read=%u cmd-write=%u cmd-used=%u\n",
			   (unsigned)request->command.opcode,
			   (unsigned)request->command.group,
			   (unsigned)handle.token.index, index, reason,
			   controller->command_raw_fh_causes,
			   controller->command_raw_hw_causes,
			   (unsigned)gen1->rx_read, (unsigned)gen1->rx_write,
			   (unsigned)gen1->command.read_ptr,
			   (unsigned)gen1->command.write_ptr,
			   (unsigned)gen1->command.used);
	}

	/* Logs a timed-out command with the transport's state. */
	if (result == ETIMEDOUT && command_submitted && gen1 == NULL) {
		/* Names the ring slot of the command. */
		slot_address = controller->transport.memory
				       .command_slots_device_address +
			       (uint64_t)handle.token.index *
				       INTEL_WIFI_TRANSPORT_COMMAND_SLOT_SIZE;
		kern_logf(
			"intel-wifi: command timeout opcode=%02x group=%02x "
			"token=%u events=%u reason=%s slot-page=%03x "
			"fh=%08x hw=%08x raw-fh=%08x raw-hw=%08x "
			"rx-head=%u rx-tail=%u ring-head=%u ring-tail=%u "
			"used=%u\n",
			(unsigned)request->command.opcode,
			(unsigned)request->command.group,
			(unsigned)handle.token.index, index,
			reason,
			(unsigned)(slot_address & UINT64_C(0xfff)),
			controller->command_fh_causes,
			controller->command_hw_causes,
			controller->command_raw_fh_causes,
			controller->command_raw_hw_causes,
			(unsigned)controller->transport.rx_head,
			(unsigned)controller->transport.rx_tail,
			(unsigned)controller->transport.command_ring.head,
			(unsigned)controller->transport.command_ring.tail,
			(unsigned)controller->transport.command_ring.used);
	}

	/* Cancels a command that did not complete. */
	if (result != 0 && command_submitted) {
		(void)drv_intel_wifi_command_cancel(commands, &handle);
	}

	/* Releases the NIC; a failed release fails a successful command. */
	unlock_result = iwifi_pci_wake_release(controller);
	if (result == 0 && unlock_result != 0)
		result = EIO;

	/* Reports the failure. */
	if (result != 0)
		return result;

	/* Succeeded. */
	return 0;
}

/*
 * Lets a two-image device's running image keep rate table commands on the
 * command ring without waiting for their answers, when the image's rate
 * table layout is one the driver encodes.  Called with the table already
 * emptied; leaves hostrate_enabled 0 when the image or its command
 * transaction does not offer it.
 */
static void
iwifi_pci_hostrate_epoch_start(
	struct iwifi_pci_controller *controller)
{
	struct intel_wifi_command_transaction *commands;
	int result;

	/* Keeps the basic rate for an image whose rate table is unknown. */
	result = drv_intel_wifi_ratetable_validate(
		iwifi_pci_running_api(controller));
	if (result != INTEL_WIFI_RATETABLE_OK) {
		kern_logf("intel-wifi: the image takes no rate table; data "
			  "keeps the basic rate\n");
		return;
	}

	/* Refuses an epoch without a running command transaction. */
	commands = iwifi_pci_running_commands(controller);
	if (commands == NULL)
		return;

	/* Lets the table's commands stay on the ring beside a waited one. */
	result = drv_intel_wifi_command_pending_limit_set(
		commands, 1U + INTEL_WIFI_CMDQ_SLOTS);
	if (result != INTEL_WIFI_COMMAND_OK) {
		kern_logf("intel-wifi: commands without waiting refused "
			  "(%d); data keeps the basic rate\n",
			  result);
		return;
	}

	/* From here the rate table is sent at every association. */
	controller->hostrate_enabled = 1U;
}

/*
 * Empties the table of commands sent without waiting for a new epoch, and
 * lets the epoch's image keep such commands on the command ring.
 *
 * Only an image whose firmware chooses the transmit rate sends them; its
 * command transaction then takes one waited command beside every entry of
 * the table.  Any other image keeps sending one command at a time.
 */
static void
iwifi_pci_cmdq_epoch_start(
	struct iwifi_pci_controller *controller)
{
	const struct intel_wifi_fw_api *api;
	struct intel_wifi_command_transaction *commands;
	int result;

	/* Empties the table and stamps it with the epoch. */
	drv_intel_wifi_cmdq_init(&controller->cmdq, controller->hardware_epoch);
	controller->ratefw_enabled = 0U;
	controller->ratefw_generation = 0U;
	controller->hostrate_enabled = 0U;
	controller->hostrate_generation = 0U;
	controller->rx_session_enabled = 0U;
	controller->tx_progress_us = 0U;

	/* A two-image device's firmware takes the host's rate table. */
	if (controller->model->boot_flow == INTEL_WIFI_BOOT_SPLIT) {
		iwifi_pci_hostrate_epoch_start(controller);
		return;
	}

	/* The other older images send every command waited for. */
	if (controller->model->boot_flow != INTEL_WIFI_BOOT_UNIFIED_GEN3)
		return;

	/* Keeps the basic rate for an image whose firmware does not choose it. */
	api = iwifi_pci_running_api(controller);
	result = drv_intel_wifi_ratefw_validate(api);
	if (result != INTEL_WIFI_RATEFW_OK) {
		kern_logf("intel-wifi: the image offers no firmware rate "
			  "control; data keeps the basic rate\n");
		return;
	}

	/* Refuses an epoch without a running command transaction. */
	commands = iwifi_pci_running_commands(controller);
	if (commands == NULL)
		return;

	/* Lets the table's commands stay on the ring beside a waited one. */
	result = drv_intel_wifi_command_pending_limit_set(
		commands, 1U + INTEL_WIFI_CMDQ_SLOTS);
	if (result != INTEL_WIFI_COMMAND_OK) {
		kern_logf("intel-wifi: commands without waiting refused "
			  "(%d); data keeps the basic rate\n",
			  result);
		return;
	}

	/*
	 * From here the firmware's rate control is configured at every
	 * association, through commands that are not waited for.
	 */
	controller->ratefw_enabled = 1U;

	/* Receive sessions take the same commands, in the encoded layout. */
	if (api->rx_session_layout == INTEL_WIFI_BLOCKACK_SESSION_LAYOUT)
		controller->rx_session_enabled = 1U;
}

/* Forgets the commands sent without waiting when their epoch ends. */
static void
iwifi_pci_cmdq_epoch_end(
	struct iwifi_pci_controller *controller)
{
	/* Empties the table; the ring that held the commands is gone. */
	drv_intel_wifi_cmdq_init(&controller->cmdq, 0U);
	iwifi_pci_scrub(controller->cmdq_answer,
			sizeof(controller->cmdq_answer));

	/*
	 * Forgets the epoch's rate control, its receive sessions (the
	 * firmware that kept them is gone) and the ring's progress.
	 */
	controller->ratefw_enabled = 0U;
	controller->ratefw_generation = 0U;
	controller->hostrate_enabled = 0U;
	controller->hostrate_generation = 0U;
	iwifi_pci_hostrate_stop(controller);
	controller->rx_session_enabled = 0U;
	iwifi_pci_scrub(controller->rx_session,
			sizeof(controller->rx_session));
	controller->tx_progress_us = 0U;
}

/*
 * Puts one command on the command ring without waiting for its answer, and
 * records it in the table with its connection and followup.
 *
 * Reports ENOBUFS when the table or the ring has no room, ENETDOWN when the
 * epoch's image takes no such command, and EIO when the ring refused the
 * command.  A command that reached the ring but could not be recorded
 * latches a recovery: its answer could no longer be told from another.
 */
static int
iwifi_pci_cmdq_submit(
	struct iwifi_pci_controller *controller,
	const struct intel_wifi_command_request *request,
	const struct intel_wifi_cmdq_entry *entry)
{
	struct intel_wifi_command_transaction *commands;
	struct intel_wifi_command_handle handle;
	struct intel_wifi_cmdq_entry record;
	uint64_t now_us;
	unsigned count;
	int release_result;
	int result;

	/* Refuses an epoch whose image takes no command without waiting. */
	commands = iwifi_pci_running_commands(controller);
	if (commands == NULL ||
	    !controller->runtime_active ||
	    (!controller->ratefw_enabled && !controller->hostrate_enabled)) {
		return ENETDOWN;
	}

	/* Refuses a firmware that a recovery has given up on. */
	if (controller->firmware_halted)
		return EIO;

	/* Refuses a command the table has no entry left for. */
	count = drv_intel_wifi_cmdq_count(&controller->cmdq);
	if (count >= INTEL_WIFI_CMDQ_SLOTS)
		return ENOBUFS;

	/* Reads the device clock the transaction's own deadline runs on. */
	result = iwifi_pci_clock_us(controller, &now_us);
	if (result != 0)
		return EIO;

	/* Holds the NIC awake while the doorbell is rung. */
	result = iwifi_pci_wake_hold(controller);
	if (result != 0)
		return EIO;

	/* Puts the command on the ring. */
	kern_memset(&handle, 0, sizeof(handle));
	result = drv_intel_wifi_command_submit(commands, request, now_us,
					       IWIFI_DIRECT_TIMEOUT_US,
					       &handle);

	/* Releases the NIC. */
	release_result = iwifi_pci_wake_release(controller);

	/* Reports a full ring as no room. */
	if (result == INTEL_WIFI_COMMAND_FULL)
		return ENOBUFS;

	/*
	 * Reports any other refusal; a ring the refusal left untrusted needs
	 * the epoch reset.
	 */
	if (result != INTEL_WIFI_COMMAND_OK) {
		/* Starts the recovery of an untrusted ring. */
		if (result == INTEL_WIFI_COMMAND_DOORBELL_FAILED ||
		    result == INTEL_WIFI_COMMAND_POISONED ||
		    result == INTEL_WIFI_COMMAND_TRANSPORT_FAILED) {
			iwifi_pci_recovery_latch_locked(controller, EIO);
		}

		/* Reports the refusal. */
		return EIO;
	}

	/* Records the command with its ring slot and the time its answer is due. */
	record = *entry;
	record.queue = handle.token.queue;
	record.index = handle.token.index;
	record.deadline_ticks = clock_ticks() +
				kern_ms_to_ticks(IWIFI_CMDQ_ANSWER_MS);
	result = drv_intel_wifi_cmdq_add(&controller->cmdq, &record);
	if (result != INTEL_WIFI_CMDQ_OK) {
		kern_logf("intel-wifi: command %02x/%02x on the ring but "
			  "not recorded (%d)\n",
			  (unsigned)request->command.group,
			  (unsigned)request->command.opcode, result);
		iwifi_pci_recovery_latch_locked(controller, EIO);
		return EIO;
	}

	/*
	 * Reports a failed release as the waited commands do; the command is
	 * on the ring and its answer is still matched.
	 */
	if (release_result != 0)
		return EIO;

	/* Succeeded: the answer is matched when it arrives. */
	return 0;
}

/*
 * Matches a command answer against the commands sent without waiting, and
 * runs the followup of the one it answers.
 *
 * *handled says whether the answer was one of them.  Reports EIO when the
 * table and the command ring disagree, which the caller treats as fatal.  A
 * command the firmware refused only stops the feature it served.
 */
static int
iwifi_pci_cmdq_dispatch(
	struct iwifi_pci_controller *controller,
	const uint8_t *bytes,
	size_t length,
	uint8_t queue,
	uint8_t index,
	int *handled)
{
	struct intel_wifi_command_transaction *commands;
	struct intel_wifi_cmdq_entry answered;
	size_t answer_length;
	unsigned count;
	int session_result;
	int completed;
	int matched;

	/* Nothing is handled until the answer is found in the table. */
	*handled = 0;

	/* Nothing is awaited while the table is empty. */
	count = drv_intel_wifi_cmdq_count(&controller->cmdq);
	if (count == 0U)
		return 0;

	/* Finds the command the answer names; another answer is not ours. */
	kern_memset(&answered, 0, sizeof(answered));
	matched = drv_intel_wifi_cmdq_answer(&controller->cmdq, queue, index,
					     &answered);
	if (matched == INTEL_WIFI_CMDQ_NOT_FOUND)
		return 0;

	/* Refuses a table that cannot be read. */
	if (matched != INTEL_WIFI_CMDQ_OK && matched != INTEL_WIFI_CMDQ_STALE)
		return EIO;

	/* The answer is one of ours, whatever happens to it next. */
	*handled = 1;

	/* Refuses an epoch without a running command transaction. */
	commands = iwifi_pci_running_commands(controller);
	if (commands == NULL)
		return EIO;

	/* Retires the command's slot of the ring with its answer. */
	answer_length = 0U;
	completed = drv_intel_wifi_command_complete(
		commands, bytes, length, controller->hardware_epoch,
		controller->cmdq_answer, sizeof(controller->cmdq_answer),
		&answer_length);

	/*
	 * A refusal by the firmware or an answer of the wrong shape still
	 * retires the slot; anything else leaves the ring untrusted.
	 */
	if (completed != INTEL_WIFI_COMMAND_OK &&
	    completed != INTEL_WIFI_COMMAND_FIRMWARE_FAILED &&
	    completed != INTEL_WIFI_COMMAND_MALFORMED &&
	    completed != INTEL_WIFI_COMMAND_VERSION_MISMATCH) {
		iwifi_pci_scrub(controller->cmdq_answer,
				sizeof(controller->cmdq_answer));
		kern_logf("intel-wifi: answer of command kind=%u not "
			  "retired (%d)\n",
			  (unsigned)answered.kind, completed);
		return EIO;
	}

	/* A receive session command reads its answer before it is cleared. */
	session_result = 0;
	if (matched != INTEL_WIFI_CMDQ_STALE &&
	    (answered.followup == INTEL_WIFI_CMDQ_FOLLOWUP_SESSION_BOUND ||
	     answered.followup == INTEL_WIFI_CMDQ_FOLLOWUP_SESSION_RELEASED)) {
		session_result = iwifi_pci_rx_session_answer(
			controller, &answered, completed, answer_length);
	}
	iwifi_pci_scrub(controller->cmdq_answer,
			sizeof(controller->cmdq_answer));
	if (session_result != 0)
		return session_result;

	/*
	 * The answer of an ended connection's command runs no followup; a rate
	 * table it was holding back for this connection is sent now.
	 */
	if (matched == INTEL_WIFI_CMDQ_STALE) {
		if (answered.kind == INTEL_WIFI_CMDQ_RATETABLE)
			iwifi_pci_hostrate_held_send(controller);
		return 0;
	}

	/* Notes the outcome of a rate configuration. */
	if (answered.followup == INTEL_WIFI_CMDQ_FOLLOWUP_RATEFW_APPLIED) {
		if (completed != INTEL_WIFI_COMMAND_OK) {
			/* The firmware refused it: data keeps the basic rate. */
			kern_logf("intel-wifi: firmware rate configuration "
				  "refused (%d); data keeps the basic rate\n",
				  completed);
		} else if (answered.connection_generation != 0U &&
			   answered.connection_generation ==
				   controller->connection_generation) {
			/*
			 * The connection's data frames go at the firmware's
			 * rate from the next one on.
			 */
			controller->ratefw_generation =
				answered.connection_generation;
			kern_logf_debug(KERN_LOG_CLASS_NET,
				"intel-wifi: firmware rate control on for "
				"data\n");
		}
	}

	/* Runs the followup of a rate table's answer. */
	if (answered.kind == INTEL_WIFI_CMDQ_RATETABLE)
		iwifi_pci_hostrate_answered(controller, &answered, completed);

	/* Succeeded: the answer is consumed. */
	return 0;
}

/*
 * Reports ETIMEDOUT when a command sent without waiting has not been
 * answered in time; the caller resets the epoch, as for the timeout of a
 * waited command.
 */
static int
iwifi_pci_cmdq_expiry_check(
	struct iwifi_pci_controller *controller)
{
	struct intel_wifi_cmdq_entry expired;
	uint64_t now_ticks;
	unsigned count;
	int result;

	/* Nothing can be overdue while the table is empty. */
	count = drv_intel_wifi_cmdq_count(&controller->cmdq);
	if (count == 0U)
		return 0;

	/* Looks for an answer that is overdue. */
	now_ticks = clock_ticks();
	kern_memset(&expired, 0, sizeof(expired));
	result = drv_intel_wifi_cmdq_expired(&controller->cmdq, now_ticks,
					     &expired);
	if (result == INTEL_WIFI_CMDQ_OK)
		return 0;

	/* Refuses a table that cannot be read. */
	if (result != INTEL_WIFI_CMDQ_EXPIRED)
		return EIO;

	/* Reports the overdue command, which resets the epoch. */
	kern_logf("intel-wifi: command timeout kind=%u queue=%02x index=%02x "
		  "(sent without waiting)\n",
		  (unsigned)expired.kind, (unsigned)expired.queue,
		  (unsigned)expired.index);
	return ETIMEDOUT;
}

/*
 * Tells the firmware's rate control what the connection's data may use,
 * without waiting for the answer.
 *
 * With an agreed link, the link's amendment, streams, MCS sets and coding:
 * at 20 MHz until the keys are set (authorized 0), at the link's width
 * after.  Without one, the access point's legacy rates of the band (no CCK
 * on 5 GHz), or the rates every station of the band supports when the
 * access point's are unknown, at 20 MHz.  The chains are the transmit
 * chains the NVM names.  Until the answer arrives, and when the firmware
 * refuses, data keeps the basic rate.  A failure is logged and does not
 * fail the association.
 */
static void
iwifi_pci_ratefw_configure(
	struct iwifi_pci_controller *controller,
	int authorized)
{
	static const char *const mode_names[] = {
		"?", "legacy", "ht", "vht", "he"
	};
	const struct wlan_link_capabilities *link;
	const struct intel_wifi_fw_api *api;
	struct intel_wifi_ratefw_config config;
	struct intel_wifi_command_request request;
	struct intel_wifi_cmdq_entry entry;
	uint8_t payload[INTEL_WIFI_RATEFW_CONFIG_V6_SIZE];
	const char *mode_name;
	size_t length;
	uint16_t rates;
	uint8_t chains;
	int band_5ghz;
	int result;

	/* Nothing to configure for an image whose firmware keeps no rate. */
	if (!controller->ratefw_enabled ||
	    controller->connection_generation == 0U ||
	    !controller->selected_bss_valid) {
		return;
	}

	/* Takes the transmit chains the NVM names, or the first one. */
	chains = controller->runtime_start.nvm.tx_chain_mask &
		 (INTEL_WIFI_RATEFW_CHAIN_A | INTEL_WIFI_RATEFW_CHAIN_B);
	if (chains == 0U)
		chains = INTEL_WIFI_RATEFW_CHAIN_A;

	/* Takes the access point's legacy rates of the band. */
	rates = controller->selected_metadata.legacy_rates;
	band_5ghz = 0;
	if (controller->selected_metadata.channel > 14U)
		band_5ghz = 1;
	if (band_5ghz)
		rates &= (uint16_t)~IWIFI_LEGACY_RATES_CCK;

	/* Offers the band's mandatory rates when the access point named none. */
	if (rates == 0U) {
		if (band_5ghz) {
			rates = IWIFI_LEGACY_RATES_OFDM_MANDATORY;
		} else {
			rates = IWIFI_LEGACY_RATES_CCK;
		}
	}

	/*
	 * Builds the configuration of the access point's station from the
	 * agreed link, or from the legacy rates without one.
	 */
	link = iwifi_pci_link(controller);
	if (link != NULL) {
		result = drv_intel_wifi_ratefw_config_from_link(
			link, INTEL_WIFI_ASSOC_PEER_SLOT, chains,
			(uint8_t)authorized, &config);
	} else {
		result = drv_intel_wifi_ratefw_config_legacy(
			INTEL_WIFI_ASSOC_PEER_SLOT, rates, chains, &config);
	}

	/* Names the image's layout, and the channel context under layout 6. */
	api = iwifi_pci_running_api(controller);
	if (result == INTEL_WIFI_RATEFW_OK) {
		result = drv_intel_wifi_ratefw_config_layout_set(
			api, INTEL_WIFI_ASSOC_PHY_CONTEXT_SLOT, &config);
	}
	if (result == INTEL_WIFI_RATEFW_OK) {
		result = drv_intel_wifi_ratefw_config_encode(
			&config, payload, sizeof(payload), &length);
	}
	if (result != INTEL_WIFI_RATEFW_OK) {
		kern_logf("intel-wifi: firmware rate configuration not built "
			  "(%d)\n",
			  result);
		return;
	}

	/* Describes the command; its answer carries at most a status word. */
	kern_memset(&request, 0, sizeof(request));
	request.command.group = INTEL_WIFI_RATEFW_GROUP;
	request.command.opcode = INTEL_WIFI_RATEFW_CONFIG_OPCODE;
	request.command.version = config.layout;
	request.payload = payload;
	request.payload_length = length;
	request.response_version = 0U;
	request.minimum_response_length = 0U;
	request.maximum_response_length = IWIFI_CMDQ_ANSWER_MAX;

	/* Asks for data at the firmware's rate once the answer accepts it. */
	kern_memset(&entry, 0, sizeof(entry));
	entry.connection_generation = controller->connection_generation;
	entry.kind = INTEL_WIFI_CMDQ_RATEFW_CONFIG;
	entry.followup = INTEL_WIFI_CMDQ_FOLLOWUP_RATEFW_APPLIED;

	/* Sends the command without waiting. */
	result = iwifi_pci_cmdq_submit(controller, &request, &entry);
	if (result != 0) {
		kern_logf("intel-wifi: firmware rate configuration not sent "
			  "(%d); data keeps the basic rate\n",
			  result);
		return;
	}

	/* Names the configuration's amendment for the log. */
	mode_name = mode_names[0];
	if (link != NULL && link->mode < sizeof(mode_names) / sizeof(mode_names[0]))
		mode_name = mode_names[link->mode];
	else if (link == NULL)
		mode_name = mode_names[1];

	/* Logs what was offered. */
	kern_logf_debug(KERN_LOG_CLASS_NET,
		"intel-wifi: firmware rate configuration sent mode=%s "
		"rates=%03x chains=%x width-code=%u\n",
		mode_name, (unsigned)config.legacy_rates,
		(unsigned)config.chains, (unsigned)config.max_width);
}

/*
 * Tells the firmware's rate control the link's full width once the
 * connection's keys are active: once per connection, after the initial
 * pair (activated by the key installation) or a later activation.
 */
static void
iwifi_pci_ratefw_widen(
	struct iwifi_pci_controller *controller)
{
	const struct wlan_link_capabilities *link;
	int active;

	/* A connection without a link, or already widened, has nothing to do. */
	link = iwifi_pci_link(controller);
	if (link == NULL || controller->ratefw_widened)
		return;

	/* Waits for an active pair of keys. */
	active = iwifi_pci_keys_have_active(controller);
	if (!active)
		return;

	/* Sends the configuration at the link's width, once. */
	controller->ratefw_widened = 1U;
	iwifi_pci_ratefw_configure(controller, 1);
}

/*
 * Reads the device clock in milliseconds, the unit the rate control counts
 * its intervals in.  Reports EIO when the clock cannot be read.
 */
static int
iwifi_pci_hostrate_clock_ms(
	struct iwifi_pci_controller *controller,
	uint64_t *now_ms)
{
	uint64_t now_us;
	int result;

	/* Reads the device clock. */
	result = iwifi_pci_clock_us(controller, &now_us);
	if (result != 0)
		return EIO;

	/* Succeeded: the time in milliseconds. */
	*now_ms = now_us / 1000U;
	return 0;
}

/*
 * Writes one rate and its success probability as text for the log: a legacy
 * rate in Mbit/s, any other rate with its streams, width and guard interval.
 */
static void
iwifi_pci_hostrate_rate_text(
	char *text,
	size_t capacity,
	const struct intel_wifi_rate *rate,
	uint32_t success_ppm)
{
	static const char *const kind_names[] = {
		"?", "cck", "ofdm", "ht", "vht", "he"
	};
	static const unsigned width_mhz[] = { 20U, 40U, 80U, 160U };
	static const uint16_t legacy_tenths[INTEL_WIFI_RATE_LEGACY_COUNT] = {
		10U, 20U, 55U, 110U, 60U, 90U, 120U, 180U, 240U, 360U, 480U,
		540U
	};
	const char *kind;
	const char *guard;
	unsigned tenths;
	unsigned width;

	/* Names the amendment of the rate. */
	kind = kind_names[0];
	if (rate->kind < sizeof(kind_names) / sizeof(kind_names[0]))
		kind = kind_names[rate->kind];

	/* Writes a legacy rate in Mbit/s. */
	if (rate->kind == INTEL_WIFI_RATE_CCK ||
	    rate->kind == INTEL_WIFI_RATE_OFDM) {
		/* Takes the rate of the legacy index; an unknown one is 0. */
		tenths = 0U;
		if (rate->legacy_index < INTEL_WIFI_RATE_LEGACY_COUNT)
			tenths = legacy_tenths[rate->legacy_index];

		/* Writes the rate with the probability in thousandths. */
		(void)kern_snprintf(text, capacity,
				    "%s %u.%u Mbit/s prob=%u", kind,
				    tenths / 10U, tenths % 10U,
				    (unsigned)(success_ppm / 1000U));
		return;
	}

	/* Takes the width in MHz and the guard interval. */
	width = 0U;
	if (rate->width < sizeof(width_mhz) / sizeof(width_mhz[0]))
		width = width_mhz[rate->width];
	guard = "0.8";
	if (rate->guard_ns == 400U)
		guard = "0.4";

	/* Writes the MCS, the streams, the width and the guard interval. */
	(void)kern_snprintf(text, capacity,
			    "%s mcs=%u nss=%u width=%u gi=%s prob=%u", kind,
			    (unsigned)rate->mcs, (unsigned)rate->nss, width,
			    guard, (unsigned)(success_ppm / 1000U));
}

/*
 * Logs the rates the rate control builds its table from when the best one
 * changed since the last line, at most once a second.
 */
static void
iwifi_pci_hostrate_log(
	struct iwifi_pci_controller *controller)
{
	struct intel_wifi_ratectl_summary summary;
	char best[IWIFI_HOSTRATE_TEXT_MAX];
	char second[IWIFI_HOSTRATE_TEXT_MAX];
	char reliable[IWIFI_HOSTRATE_TEXT_MAX];
	uint64_t now_ticks;
	uint32_t word;
	int result;

	/* Describes the rates the table is built from. */
	kern_memset(&summary, 0, sizeof(summary));
	result = drv_intel_wifi_ratectl_summary(&controller->ratectl, &summary);
	if (result != INTEL_WIFI_RATECTL_OK)
		return;

	/*
	 * A best rate that differs from the logged one only in its antennas is
	 * not a new rate.
	 */
	result = drv_intel_wifi_ratetable_rate_encode(&summary.best, &word);
	if (result != INTEL_WIFI_RATETABLE_OK)
		return;
	word &= ~IWIFI_RATE_WORD_ANTENNAS;
	if (word == controller->hostrate_logged_word)
		return;

	/* Logs at most one change a second. */
	now_ticks = clock_ticks();
	if (now_ticks < controller->hostrate_log_ticks)
		return;
	controller->hostrate_log_ticks =
		now_ticks + kern_ms_to_ticks(IWIFI_HOSTRATE_LOG_INTERVAL_MS);
	controller->hostrate_logged_word = word;

	/* Writes the three rates. */
	iwifi_pci_hostrate_rate_text(best, sizeof(best), &summary.best,
				     summary.best_success_ppm);
	iwifi_pci_hostrate_rate_text(second, sizeof(second), &summary.second,
				     summary.second_success_ppm);
	iwifi_pci_hostrate_rate_text(reliable, sizeof(reliable),
				     &summary.reliable,
				     summary.reliable_success_ppm);

	/* Logs them, without the network's name. */
	kern_logf_debug(KERN_LOG_CLASS_NET,
		"intel-wifi: %s ratectl best=[%s] second=[%s] "
		"reliable=[%s]\n",
		controller->net_device->name, best, second, reliable);
}

/*
 * Logs that a rate table could not be sent, at most once a second.
 */
static void
iwifi_pci_hostrate_failure_log(
	struct iwifi_pci_controller *controller,
	const char *what,
	int error)
{
	uint64_t now_ticks;

	/* Logs at most once a second. */
	now_ticks = clock_ticks();
	if (now_ticks < controller->hostrate_log_ticks)
		return;
	controller->hostrate_log_ticks =
		now_ticks + kern_ms_to_ticks(IWIFI_HOSTRATE_LOG_INTERVAL_MS);

	/* Logs the failure. */
	kern_logf("intel-wifi: rate table %s failed (%d); data keeps its "
		  "rate\n",
		  what, error);
}

/*
 * Puts an encoded rate table on the command ring without waiting for its
 * answer; the answer runs followup with step.
 *
 * Reports what the command table reports: ENOBUFS when the table or the
 * ring has no room.
 */
static int
iwifi_pci_hostrate_submit(
	struct iwifi_pci_controller *controller,
	const uint8_t *payload,
	size_t length,
	uint8_t followup,
	uint8_t step)
{
	struct intel_wifi_command_request request;
	struct intel_wifi_cmdq_entry entry;

	/* Describes the command; its answer carries at most a status word. */
	kern_memset(&request, 0, sizeof(request));
	request.command.group = INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC;
	request.command.opcode = INTEL_WIFI_RATETABLE_OPCODE;
	request.command.version = INTEL_WIFI_RATETABLE_LAYOUT;
	request.payload = payload;
	request.payload_length = length;
	request.response_version = 0U;
	request.minimum_response_length = 0U;
	request.maximum_response_length = IWIFI_CMDQ_ANSWER_MAX;

	/* Records the connection, the followup and its step. */
	kern_memset(&entry, 0, sizeof(entry));
	entry.connection_generation = controller->connection_generation;
	entry.kind = INTEL_WIFI_CMDQ_RATETABLE;
	entry.followup = followup;
	entry.step = step;

	/* Sends the command without waiting. */
	return iwifi_pci_cmdq_submit(controller, &request, &entry);
}

/*
 * Sends a rate table of the access point's station to the firmware, or keeps
 * it until the table sent before is answered.
 *
 * One table awaits its answer at a time.  A newer table replaces one that
 * is held, and a table that cannot be sent for want of room is sent again by
 * the next poll.  A session's step followup is never lost to a newer table
 * of the plain followup: the newer table takes it over, so the session's
 * step is answered by the table that is in place.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * rs.c (rs_send_lq_cmd) and mvm/utils.c (iwl_mvm_send_lq_cmd): one LQ_CMD
 * of the station's table per update.
 */
static void
iwifi_pci_hostrate_send(
	struct iwifi_pci_controller *controller,
	struct intel_wifi_ratetable *table,
	uint8_t followup,
	uint8_t step)
{
	uint8_t payload[INTEL_WIFI_RATETABLE_SIZE];
	uint8_t old[INTEL_WIFI_RATETABLE_SIZE];
	size_t length;
	size_t old_length;
	int result;

	/* Nothing to send without a rate control. */
	if (!controller->hostrate_running)
		return;

	/* A table of this call replaces one that waited to be sent again. */
	if (controller->hostrate_resend) {
		/* A session's step followup is not lost. */
		if (controller->hostrate_resend_followup ==
			    INTEL_WIFI_CMDQ_FOLLOWUP_TX_SESSION_STEP &&
		    followup == INTEL_WIFI_CMDQ_FOLLOWUP_RATETABLE_APPLIED) {
			followup = controller->hostrate_resend_followup;
			step = controller->hostrate_resend_step;
		}
		controller->hostrate_resend = 0U;
		controller->hostrate_resend_followup = 0U;
		controller->hostrate_resend_step = 0U;
	}

	/* Encodes the table for the access point's station. */
	table->station = INTEL_WIFI_ASSOC_PEER_SLOT;
	kern_memset(payload, 0, sizeof(payload));
	length = 0U;
	result = drv_intel_wifi_ratetable_encode(table, payload,
						 sizeof(payload), &length);
	if (result != INTEL_WIFI_RATETABLE_OK) {
		iwifi_pci_hostrate_failure_log(controller, "encode", result);
		return;
	}

	/* Keeps the table while the one sent before is unanswered. */
	if (drv_intel_wifi_cmdq_pending(&controller->cmdq,
					INTEL_WIFI_CMDQ_RATETABLE)) {
		/* A session's step followup of the held table is not lost. */
		if (controller->cmdq.held_table_valid != 0U &&
		    controller->hostrate_held_followup ==
			    INTEL_WIFI_CMDQ_FOLLOWUP_TX_SESSION_STEP &&
		    followup == INTEL_WIFI_CMDQ_FOLLOWUP_RATETABLE_APPLIED) {
			followup = controller->hostrate_held_followup;
			step = controller->hostrate_held_step;
		}

		/* Holds the table, replacing the one held before. */
		result = drv_intel_wifi_cmdq_table_hold(
			&controller->cmdq, controller->connection_generation,
			payload, length);
		if (result != INTEL_WIFI_CMDQ_OK) {
			iwifi_pci_hostrate_failure_log(controller, "hold",
						       result);
			return;
		}
		controller->hostrate_held_followup = followup;
		controller->hostrate_held_step = step;
		return;
	}

	/*
	 * A table still held without one awaiting an answer is out of date; it
	 * is dropped, and a session's step followup it carried goes on.
	 */
	if (controller->cmdq.held_table_valid != 0U) {
		old_length = 0U;
		result = drv_intel_wifi_cmdq_table_take(
			&controller->cmdq, controller->connection_generation,
			old, sizeof(old), &old_length);
		if (result == INTEL_WIFI_CMDQ_OK &&
		    controller->hostrate_held_followup ==
			    INTEL_WIFI_CMDQ_FOLLOWUP_TX_SESSION_STEP &&
		    followup == INTEL_WIFI_CMDQ_FOLLOWUP_RATETABLE_APPLIED) {
			followup = controller->hostrate_held_followup;
			step = controller->hostrate_held_step;
		}
		controller->hostrate_held_followup = 0U;
		controller->hostrate_held_step = 0U;
		iwifi_pci_scrub(old, sizeof(old));
	}

	/* Sends the table without waiting. */
	result = iwifi_pci_hostrate_submit(controller, payload, length,
					   followup, step);
	if (result == ENOBUFS) {
		/* The next poll builds the table again and sends it. */
		controller->hostrate_resend = 1U;
		controller->hostrate_resend_followup = followup;
		controller->hostrate_resend_step = step;
		return;
	}
	if (result != 0)
		iwifi_pci_hostrate_failure_log(controller, "send", result);
}

/*
 * Sends the table that was held while another was unanswered, now that the
 * unanswered one is answered; without it nothing changes.
 */
static void
iwifi_pci_hostrate_held_send(
	struct iwifi_pci_controller *controller)
{
	uint8_t payload[INTEL_WIFI_RATETABLE_SIZE];
	size_t length;
	uint8_t followup;
	uint8_t step;
	int result;

	/* Takes the table of this connection; a table of another is dropped. */
	length = 0U;
	result = drv_intel_wifi_cmdq_table_take(
		&controller->cmdq, controller->connection_generation, payload,
		sizeof(payload), &length);
	if (result != INTEL_WIFI_CMDQ_OK)
		return;

	/* Takes the followup its answer will run. */
	followup = controller->hostrate_held_followup;
	step = controller->hostrate_held_step;
	controller->hostrate_held_followup = 0U;
	controller->hostrate_held_step = 0U;

	/* Sends it without holding it again. */
	if (controller->hostrate_running) {
		result = iwifi_pci_hostrate_submit(controller, payload, length,
						   followup, step);
		if (result == ENOBUFS) {
			controller->hostrate_resend = 1U;
			controller->hostrate_resend_followup = followup;
			controller->hostrate_resend_step = step;
		} else if (result != 0) {
			iwifi_pci_hostrate_failure_log(controller, "send",
						       result);
		}
	}
	iwifi_pci_scrub(payload, sizeof(payload));
}

/*
 * Runs the followup of a rate table's answer: the firmware accepting the
 * table lets the connection's data go from the station's rate table, and
 * a table that was held meanwhile is sent now.
 */
static void
iwifi_pci_hostrate_answered(
	struct iwifi_pci_controller *controller,
	const struct intel_wifi_cmdq_entry *answered,
	int completed)
{
	/* Notes the outcome of a rate table the plain followup names. */
	if (answered->followup == INTEL_WIFI_CMDQ_FOLLOWUP_RATETABLE_APPLIED) {
		if (completed != INTEL_WIFI_COMMAND_OK) {
			/* The firmware refused it: data keeps its rate. */
			kern_logf("intel-wifi: rate table refused (%d); data "
				  "keeps its rate\n",
				  completed);
		} else if (controller->hostrate_running &&
			   answered->connection_generation != 0U &&
			   answered->connection_generation ==
				   controller->connection_generation) {
			/*
			 * The connection's data frames go from the station's
			 * rate table from the next one on.
			 */
			if (controller->hostrate_generation == 0U)
				kern_logf_debug(KERN_LOG_CLASS_NET,
					"intel-wifi: host rate control on "
					"for data\n");
			controller->hostrate_generation =
				answered->connection_generation;
		}
	}

	/* Sends a table that waited for this answer. */
	iwifi_pci_hostrate_held_send(controller);
}

/*
 * Starts the host's rate control of a connection once its association is
 * set: the first table goes to the firmware, and until the firmware accepts
 * it the data keeps the basic rate.
 *
 * Only a two-image device whose image takes the rate table has one.  The
 * rates are the agreed link's, at 20 MHz until the keys are set; without a
 * link, the access point's legacy rates of the band (no CCK on 5 GHz) or the
 * band's mandatory rates when the access point named none.  A failure is
 * logged and the data keeps the basic rate.
 */
static void
iwifi_pci_hostrate_start(
	struct iwifi_pci_controller *controller)
{
	struct wlan_link_capabilities local;
	const struct wlan_link_capabilities *link;
	struct intel_wifi_ratetable table;
	uint64_t now_ms;
	uint16_t rates;
	unsigned band;
	uint8_t chains;
	int result;

	/* Nothing to start for an image that takes no rate table. */
	if (!controller->hostrate_enabled ||
	    controller->connection_generation == 0U ||
	    !controller->selected_bss_valid) {
		return;
	}

	/* A rate control of an earlier connection is forgotten. */
	iwifi_pci_hostrate_stop(controller);

	/* Takes the band of the channel. */
	band = WLAN_BAND_2GHZ;
	if (controller->selected_metadata.channel > 14U)
		band = WLAN_BAND_5GHZ;

	/* Takes the transmit chains the NVM names, or the first one. */
	chains = controller->boot_split.nvm.nvm.tx_chain_mask & 0x03U;
	if (chains == 0U)
		chains = 0x01U;

	/* Takes the access point's legacy rates of the band. */
	rates = controller->selected_metadata.legacy_rates;
	if (band == WLAN_BAND_5GHZ)
		rates &= (uint16_t)~IWIFI_LEGACY_RATES_CCK;

	/* Offers the band's mandatory rates when the access point named none. */
	if (rates == 0U) {
		if (band == WLAN_BAND_5GHZ)
			rates = IWIFI_LEGACY_RATES_OFDM_MANDATORY;
		else
			rates = IWIFI_LEGACY_RATES_CCK;
	}

	/* Takes the agreed link, or describes a legacy one from the rates. */
	link = iwifi_pci_link(controller);
	if (link == NULL) {
		kern_memset(&local, 0, sizeof(local));
		local.mode = WLAN_LINK_LEGACY;
		local.legacy_rates = rates;
		link = &local;
	}

	/* Reads the clock the rate control's intervals run on. */
	result = iwifi_pci_hostrate_clock_ms(controller, &now_ms);
	if (result != 0) {
		kern_logf("intel-wifi: rate control not started: no clock; "
			  "data keeps the basic rate\n");
		return;
	}

	/* Starts the rate control on the link's rates. */
	result = drv_intel_wifi_ratectl_init(&controller->ratectl, link, band,
					     chains, now_ms);
	if (result != INTEL_WIFI_RATECTL_OK) {
		kern_logf("intel-wifi: rate control not started (%d); data "
			  "keeps the basic rate\n",
			  result);
		return;
	}
	controller->hostrate_running = 1U;

	/* Builds the first table. */
	kern_memset(&table, 0, sizeof(table));
	result = drv_intel_wifi_ratectl_table_build(&controller->ratectl,
						    &table);
	if (result != INTEL_WIFI_RATECTL_OK) {
		kern_logf("intel-wifi: first rate table not built (%d); data "
			  "keeps the basic rate\n",
			  result);
		iwifi_pci_hostrate_stop(controller);
		return;
	}

	/* Sends it; the answer lets the data go from the table. */
	iwifi_pci_hostrate_send(controller, &table,
				INTEL_WIFI_CMDQ_FOLLOWUP_RATETABLE_APPLIED, 0U);
	iwifi_pci_hostrate_log(controller);
}

/*
 * Forgets the host's rate control of the connection: the data goes at the
 * basic rate again, and the commands of the rate control are dropped.
 */
static void
iwifi_pci_hostrate_stop(
	struct iwifi_pci_controller *controller)
{
	/* Forgets the rate control and the table commands it kept. */
	drv_intel_wifi_ratectl_reset(&controller->ratectl);
	controller->hostrate_running = 0U;
	controller->hostrate_widened = 0U;
	controller->hostrate_generation = 0U;
	controller->hostrate_resend = 0U;
	controller->hostrate_resend_followup = 0U;
	controller->hostrate_resend_step = 0U;
	controller->hostrate_held_followup = 0U;
	controller->hostrate_held_step = 0U;
	controller->hostrate_logged_word = 0U;
	controller->hostrate_log_ticks = 0U;
}

/*
 * Advances the rate control to now, sends the table it makes when its rates
 * changed, and sends one that was refused for want of room.
 */
static void
iwifi_pci_hostrate_poll(
	struct iwifi_pci_controller *controller,
	uint64_t now_ms)
{
	struct intel_wifi_ratetable table;
	int changed;
	int result;

	/* Nothing to advance without a rate control. */
	if (!controller->hostrate_running)
		return;

	/* Advances the intervals; a new table is ready when changed. */
	kern_memset(&table, 0, sizeof(table));
	changed = 0;
	result = drv_intel_wifi_ratectl_poll(&controller->ratectl, now_ms,
					     &table, &changed);
	if (result != INTEL_WIFI_RATECTL_OK)
		return;

	/* Sends the new table. */
	if (changed) {
		iwifi_pci_hostrate_send(
			controller, &table,
			INTEL_WIFI_CMDQ_FOLLOWUP_RATETABLE_APPLIED, 0U);
	} else if (controller->hostrate_resend) {
		/* Sends the current table again; it was refused for room. */
		result = drv_intel_wifi_ratectl_table_build(
			&controller->ratectl, &table);
		if (result == INTEL_WIFI_RATECTL_OK) {
			iwifi_pci_hostrate_send(
				controller, &table,
				controller->hostrate_resend_followup,
				controller->hostrate_resend_step);
		}
	}

	/* Logs a changed best rate. */
	iwifi_pci_hostrate_log(controller);
}

/*
 * Lets the host's rate control use the link's full width once the
 * connection's keys are active: once per connection, after the initial pair
 * (activated by the key installation) or a later activation.
 */
static void
iwifi_pci_hostrate_widen(
	struct iwifi_pci_controller *controller)
{
	uint64_t now_ms;
	int active;
	int result;

	/* A connection without a rate control, or already widened, is done. */
	if (!controller->hostrate_running || controller->hostrate_widened)
		return;

	/* Waits for an active pair of keys. */
	active = iwifi_pci_keys_have_active(controller);
	if (!active)
		return;

	/* Reads the clock the rate control's intervals run on. */
	result = iwifi_pci_hostrate_clock_ms(controller, &now_ms);
	if (result != 0)
		return;

	/* Takes the wider rates in, once. */
	controller->hostrate_widened = 1U;
	result = drv_intel_wifi_ratectl_authorize(&controller->ratectl, now_ms);
	if (result != INTEL_WIFI_RATECTL_OK)
		return;

	/* Lets the rates it chooses reach the firmware without waiting. */
	iwifi_pci_hostrate_poll(controller, now_ms);
}

/*
 * Registers the radio's HT and VHT capabilities with the station, once,
 * while it is still down.
 *
 * Only a second-generation image whose firmware chooses the rate and a
 * controller with its data ring offer them, and a two-image device whose
 * firmware takes the host's rate table.  The firmware reorders the
 * frames of a receive block-ack session and tells how far each may be
 * released; receive sessions are offered only by an image whose session
 * command the driver encodes.  Every data frame's completion is reported
 * once (by its TX response, a block-ack notice or the watchdog) or left to
 * the end of its connection, so the common layer may hold the packets until
 * then and the network device tells TCP so.  A two-image device offers
 * neither receive sessions nor completion reports yet, and its width is 80
 * MHz.  A failure leaves the station without them: it associates as
 * before, with legacy rates.
 */
static void
iwifi_pci_capabilities_register(
	struct iwifi_pci_controller *controller)
{
	const struct intel_wifi_fw_api *api;
	struct intel_wifi_caps_input input;
	struct wlan_radio_capabilities capabilities;
	int split;
	int result;

	/* Nothing to do once registered, or without a station. */
	if (controller->capabilities_registered || controller->station == NULL)
		return;

	/*
	 * Only the firmware's rate control and the data ring, or the host's
	 * rate table of a two-image device, carry HT and VHT.
	 */
	split = controller->model->boot_flow == INTEL_WIFI_BOOT_SPLIT;
	if (split) {
		if (!controller->hostrate_enabled)
			return;
	} else if (controller->model->boot_flow !=
			   INTEL_WIFI_BOOT_UNIFIED_GEN3 ||
		   !controller->ratefw_enabled ||
		   !controller->data_ring_allocated) {
		return;
	}

	/*
	 * Describes the radio from the NVM, the adapter and the firmware.  A
	 * two-image device keeps its NVM with the coordinator, runs at 80 MHz
	 * at most and keeps the rate to the host.
	 */
	kern_memset(&input, 0, sizeof(input));
	input.nvm = &controller->runtime_start.nvm;
	input.max_width_mhz = IWIFI_MAX_WIDTH_OTHER_MHZ;
	if (controller->model->family == INTEL_WIFI_FAMILY_AX210)
		input.max_width_mhz = IWIFI_MAX_WIDTH_AX210_MHZ;
	input.firmware_rate_control = 1U;
	input.firmware_reorder = 1U;
	input.tx_done = 1U;
	if (split) {
		input.nvm = &controller->boot_split.nvm.nvm;
		input.max_width_mhz = IWIFI_MAX_WIDTH_OTHER_MHZ;
		input.firmware_rate_control = 0U;
		input.firmware_reorder = 0U;
		input.tx_done = 0U;
		input.describe_he = 0U;
	} else {
		/*
		 * Describes the HE capabilities when the NVM allows 802.11ax
		 * and the regulatory domain does not forbid it.  A domain word
		 * that does not apply (the regulatory domain is not the
		 * firmware's) forbids nothing.
		 */
		if (input.nvm->standard_11ax != 0U &&
		    (controller->regulatory_capability_valid == 0U ||
		     (controller->regulatory_capability &
		      IWIFI_REGULATORY_11AX_FORBIDDEN) == 0U)) {
			input.describe_he = 1U;
		}
	}
	kern_memset(&capabilities, 0, sizeof(capabilities));
	result = drv_intel_wifi_caps_build(&input, &capabilities);
	if (result != INTEL_WIFI_CAPS_OK) {
		kern_logf("intel-wifi: radio capabilities not built (%d); "
			  "legacy rates only\n",
			  result);
		return;
	}

	/* An image without the session command declines every session. */
	api = iwifi_pci_running_api(controller);
	if (split ||
	    api == NULL ||
	    api->rx_session_layout != INTEL_WIFI_BLOCKACK_SESSION_LAYOUT) {
		capabilities.flags &= ~(WLAN_RADIO_CAP_RX_BA |
					WLAN_RADIO_CAP_REORDER_FIRMWARE);
		capabilities.rx_ba_window_max = 0U;
	}

	/* Hands the description to the station. */
	result = wlan_station_capabilities_set(controller->station,
					       &capabilities);
	if (result != 0) {
		kern_logf("intel-wifi: radio capabilities not registered "
			  "(%d); legacy rates only\n",
			  result);
		return;
	}

	/*
	 * Succeeded: the next connections may agree HT and VHT links, and
	 * TCP may bound what it queues in the device.
	 */
	controller->capabilities_registered = 1U;
	if ((capabilities.flags & WLAN_RADIO_CAP_TX_DONE) != 0U)
		controller->net_device->capabilities |= NET_DEVICE_CAP_TX_DONE;
	kern_logf_debug(KERN_LOG_CLASS_NET,
		"intel-wifi: radio capabilities registered ht=%x vht=%x "
		"width=%u flags=%x rx-window=%u he=%u\n",
		(unsigned)capabilities.band[WLAN_BAND_5GHZ].ht_capability_info,
		(unsigned)capabilities.band[WLAN_BAND_5GHZ].vht_capability_info,
		(unsigned)input.max_width_mhz, (unsigned)capabilities.flags,
		(unsigned)capabilities.rx_ba_window_max,
		(unsigned)((capabilities.band[WLAN_BAND_5GHZ].flags &
			    WLAN_BAND_CAP_HE) != 0U));
}

/*
 * Reports the link the current connection agreed, or NULL when it agreed
 * none.
 */
static const struct wlan_link_capabilities *
iwifi_pci_link(
	const struct iwifi_pci_controller *controller)
{
	/* A link of another connection, or none, is not the current one. */
	if (controller->link_generation == 0U ||
	    controller->link_generation != controller->connection_generation) {
		return NULL;
	}

	/* Reports the link. */
	return &controller->link;
}

/*
 * Reports the NVM of the image that is running: the two-image
 * coordinator's, or the operational start's.
 */
static const struct intel_wifi_protocol_nvm *
iwifi_pci_link_nvm(
	const struct iwifi_pci_controller *controller)
{
	/* A two-image device keeps its NVM with the coordinator. */
	if (controller->model->boot_flow == INTEL_WIFI_BOOT_SPLIT)
		return &controller->boot_split.nvm.nvm;

	/* Every other device keeps it with the operational start. */
	return &controller->runtime_start.nvm;
}

/*
 * Narrows a 5 GHz link to the widest width the regulatory words allow for
 * every 20 MHz channel it covers, moving the centre to the narrower block
 * that holds the primary channel.  *limit reports the sub-channel that
 * stopped the width the link agreed, and why.
 */
static void
iwifi_pci_link_narrow(
	const struct iwifi_pci_controller *controller,
	struct wlan_link_capabilities *link,
	struct intel_wifi_caps_regulatory_output *limit)
{
	const struct intel_wifi_protocol_nvm *nvm;
	struct intel_wifi_caps_regulatory_input input;
	int result;

	/* Describes the link and the regulatory words the decision reads. */
	nvm = iwifi_pci_link_nvm(controller);
	kern_memset(&input, 0, sizeof(input));
	input.channels = nvm->channel_5ghz;
	input.words = controller->regulatory_5ghz;
	input.count = nvm->channel_5ghz_count;
	input.domain_capability = controller->regulatory_capability;
	input.domain_valid = (uint8_t)controller->regulatory_capability_valid;
	input.primary_channel = link->primary_channel;
	input.center_channel = link->center_channel;
	input.width_code = link->width_code;

	/* Decides the widest width the regulatory words allow. */
	kern_memset(limit, 0, sizeof(*limit));
	result = drv_intel_wifi_caps_regulatory_width(&input, limit);
	if (result != INTEL_WIFI_CAPS_OK) {
		/* Keeps the narrowest link when the decision cannot be made. */
		limit->width_code = WLAN_LINK_WIDTH_20;
		limit->center_channel = link->primary_channel;
		limit->limit_channel = link->primary_channel;
		limit->limit_reason = INTEL_WIFI_CAPS_REGULATORY_ABSENT;
	}

	/* Moves the link to the width and the centre decided. */
	link->width_code = limit->width_code;
	link->center_channel = limit->center_channel;

	/* The short guard interval of a width no longer used goes with it. */
	if (link->width_code < WLAN_LINK_WIDTH_160)
		link->flags &= ~WLAN_LINK_SGI_160;
	if (link->width_code < WLAN_LINK_WIDTH_80)
		link->flags &= ~WLAN_LINK_SGI_80;
	if (link->width_code < WLAN_LINK_WIDTH_40)
		link->flags &= ~WLAN_LINK_SGI_40;
}

/*
 * Logs the regulatory state a 5 GHz connection runs under: the country code
 * and the domain's capability word of the country answer, and how many of
 * the channels are usable, allow active scanning (the others are passive),
 * need radar detection or are for indoor use.
 */
static void
iwifi_pci_regulatory_log(
	const struct iwifi_pci_controller *controller)
{
	struct intel_wifi_caps_regulatory_summary summary;
	const struct intel_wifi_protocol_nvm *nvm;
	int result;

	/* Counts the channels by their flags. */
	nvm = iwifi_pci_link_nvm(controller);
	result = drv_intel_wifi_caps_regulatory_summarize(
		controller->regulatory_5ghz, nvm->channel_5ghz_count, &summary);
	if (result != INTEL_WIFI_CAPS_OK)
		return;

	/* Logs the capability word only when the domain's word applies. */
	if (controller->regulatory_capability_valid != 0U) {
		kern_logf_debug(KERN_LOG_CLASS_NET,
			"intel-wifi: %s regulatory country=%04x capabilities=%04x "
			"5GHz channels usable=%u active=%u passive=%u radar=%u "
			"indoor=%u\n",
			controller->net_device->name,
			(unsigned)controller->regulatory_country,
			(unsigned)controller->regulatory_capability,
			(unsigned)summary.usable, (unsigned)summary.active,
			(unsigned)summary.passive, (unsigned)summary.radar,
			(unsigned)summary.indoor);
	} else {
		kern_logf_debug(KERN_LOG_CLASS_NET,
			"intel-wifi: %s regulatory country=%04x capabilities=none "
			"5GHz channels usable=%u active=%u passive=%u radar=%u "
			"indoor=%u\n",
			controller->net_device->name,
			(unsigned)controller->regulatory_country,
			(unsigned)summary.usable, (unsigned)summary.active,
			(unsigned)summary.passive, (unsigned)summary.radar,
			(unsigned)summary.indoor);
	}
}

/*
 * Takes over the link the association agreed: right before the
 * association is set up, the common layer hands it over; the driver
 * narrows it to the regulatory width and keeps it for the connection.
 */
static int
iwifi_radio_link_capabilities_set(
	void *context,
	uint64_t generation,
	const struct wlan_link_capabilities *link,
	uint64_t deadline)
{
	static const char *const mode_names[] = {
		"?", "legacy", "HT", "VHT", "HE"
	};
	static const unsigned width_mhz[] = { 20U, 40U, 80U, 160U };
	static const char *const limit_names[] = {
		"none", "not in the channel list", "not usable",
		"width not allowed", "regulatory domain"
	};
	struct iwifi_pci_controller *controller;
	struct wlan_link_capabilities narrowed;
	struct intel_wifi_caps_regulatory_output limit;
	const char *mode_name;
	int result;

	/* The link is only copied, which needs no deadline. */
	(void)deadline;

	/* Refuses a missing controller. */
	controller = context;
	if (controller == NULL)
		return ENODEV;

	/* Refuses an unset generation, a missing link and codes out of range. */
	if (generation == 0U ||
	    link == NULL ||
	    link->mode < WLAN_LINK_LEGACY ||
	    link->mode > WLAN_LINK_HE ||
	    link->width_code > WLAN_LINK_WIDTH_160) {
		return EINVAL;
	}
	mutex_lock(&controller->lifecycle_lock);

	/* Refuses a stopped runtime, another connection and a radio without links. */
	result = 0;
	if (!controller->runtime_active ||
	    controller->close_pending ||
	    controller->recovery_pending ||
	    controller->recovery_running ||
	    !controller->selected_bss_valid) {
		result = ENETDOWN;
	} else if (controller->connection_generation != generation) {
		result = ESTALE;
	} else if (!controller->capabilities_registered) {
		result = EOPNOTSUPP;
	}

	/* Keeps the link narrowed to the regulatory width. */
	if (result == 0) {
		narrowed = *link;
		kern_memset(&limit, 0, sizeof(limit));
		limit.width_code = narrowed.width_code;
		if (controller->selected_metadata.channel > 14U) {
			iwifi_pci_regulatory_log(controller);
			iwifi_pci_link_narrow(controller, &narrowed, &limit);
		}
		controller->link = narrowed;
		controller->link_generation = generation;
		controller->ratefw_widened = 0U;

		/* Logs the link, without the network's name. */
		mode_name = mode_names[narrowed.mode];
		kern_logf_debug(KERN_LOG_CLASS_NET,
			"intel-wifi: %s link mode=%s width=%u nss=%u "
			"primary=%u center=%u qos=%u sgi=%02x ampdu-exp=%u "
			"density=%u (regulatory width=%u)\n",
			controller->net_device->name, mode_name,
			width_mhz[narrowed.width_code],
			(unsigned)narrowed.tx_nss,
			(unsigned)narrowed.primary_channel,
			(unsigned)narrowed.center_channel,
			(unsigned)((narrowed.flags & WLAN_LINK_QOS) != 0U),
			(unsigned)((narrowed.flags >> 4) & 0x0fU),
			(unsigned)narrowed.ampdu_exponent,
			(unsigned)narrowed.mpdu_density_code,
			width_mhz[limit.width_code]);

		/* Logs the sub-channel that lowered the width, when one did. */
		if (limit.limit_reason != INTEL_WIFI_CAPS_REGULATORY_NONE) {
			kern_logf("intel-wifi: %s link narrowed from %u MHz to "
				  "%u MHz by channel %u (%s)\n",
				  controller->net_device->name,
				  width_mhz[link->width_code],
				  width_mhz[narrowed.width_code],
				  (unsigned)limit.limit_channel,
				  limit_names[limit.limit_reason]);
		}
	}

	mutex_unlock(&controller->lifecycle_lock);

	/* Reports the failure. */
	if (result != 0)
		return result;

	/* Succeeded: the association stage uses the link. */
	return 0;
}

/*
 * Describes the current connection's link for the association stage: the
 * channel's width and primary position, QoS and its EDCA, HT protection,
 * MIMO, the A-MPDU limits and, on a QoS link, the data queue's addresses.
 * A two-image device's data queue belongs to its transport, so its link
 * names no queue.  Leaves *assoc_link zero when the connection agreed no
 * link.
 */
static int
iwifi_pci_link_update(
	struct iwifi_pci_controller *controller,
	struct intel_wifi_assoc_link *assoc_link)
{
	const struct wlan_link_capabilities *link;
	const struct wlan_link_edca *edca;
	struct intel_wifi_assoc_edca *entry;
	unsigned category;
	int offset;
	int split;
	int result;

	/* A connection without a link adds nothing. */
	kern_memset(assoc_link, 0, sizeof(*assoc_link));
	link = iwifi_pci_link(controller);
	if (link == NULL)
		return 0;

	/*
	 * Describes the width and the primary channel's position: its
	 * distance from the centre in 20 MHz channels (4 channel numbers),
	 * 0-3 below the centre and 4-7 above it.
	 */
	assoc_link->valid = 1U;
	assoc_link->width_code = link->width_code;
	if (link->width_code != WLAN_LINK_WIDTH_20) {
		offset = (int)link->primary_channel - (int)link->center_channel;
		if (offset < 0) {
			assoc_link->position = (uint8_t)((-offset - 2) / 4);
		} else {
			assoc_link->position = (uint8_t)(4 + (offset - 2) / 4);
		}
	}

	/*
	 * Asks for HT protection as the access point's HT protection mode
	 * does: for non-member and non-HT mixed protection always, for 20 MHz
	 * protection when the link is wider than 20 MHz.
	 *
	 * Procedure referenced: Linux 7.2
	 * drivers/net/wireless/intel/iwlwifi/mvm/mac-ctxt.c
	 * (iwl_mvm_set_fw_protection_flags).
	 */
	if (link->mode >= WLAN_LINK_HT) {
		assoc_link->ht = 1U;
		if (link->ht_protection == 1U || link->ht_protection == 3U)
			assoc_link->protection = 1U;
		if (link->ht_protection == 2U &&
		    link->width_code != WLAN_LINK_WIDTH_20) {
			assoc_link->protection = 1U;
		}

		/*
		 * The access point receives two streams, and its A-MPDU
		 * limits in the codes of the station command (exponents
		 * above 7 are beyond its fields).
		 *
		 * Procedure referenced: Linux 7.2
		 * drivers/net/wireless/intel/iwlwifi/mvm/mld-sta.c
		 * (iwl_mvm_mld_cfg_sta) and mvm/sta.c
		 * (iwl_mvm_get_sta_ampdu_dens).
		 */
		if (link->tx_nss > 1U)
			assoc_link->mimo = 1U;
		assoc_link->ampdu_spacing = (uint8_t)(link->mpdu_density_code & 7U);
		assoc_link->ampdu_exponent = link->ampdu_exponent;
		if (assoc_link->ampdu_exponent > 7U)
			assoc_link->ampdu_exponent = 7U;
	}

	/*
	 * Carries the access point's HE parameters of an HE link: its BSS
	 * colour (6 bits) and whether the colour is disabled.  Another link
	 * carries none.
	 */
	if (link->mode == WLAN_LINK_HE) {
		assoc_link->he = 1U;
		assoc_link->he_bss_color = (uint8_t)(link->he_bss_color & 0x3fU);
		assoc_link->he_color_disabled =
			(uint8_t)((link->he_flags & WLAN_LINK_HE_COLOR_DISABLED) != 0U);
	}

	/* A link without QoS needs no EDCA and no data queue. */
	if ((link->flags & WLAN_LINK_QOS) == 0U)
		return 0;

	/* Refuses a QoS link without the ring its data needs. */
	split = controller->model->boot_flow == INTEL_WIFI_BOOT_SPLIT;
	if (!split && !controller->data_ring_allocated)
		return EIO;

	/*
	 * Copies the access point's EDCA; a category the commands cannot
	 * carry (a reversed window, values out of range) keeps the default.
	 */
	assoc_link->qos = 1U;
	for (category = 0U; category < INTEL_WIFI_ASSOC_EDCA_COUNT; category++) {
		edca = &link->edca[category];
		entry = &assoc_link->edca[category];
		if (edca->ecw_min > 15U ||
		    edca->ecw_max > 15U ||
		    edca->ecw_min > edca->ecw_max ||
		    edca->aifsn > 15U ||
		    edca->txop_32us > 2047U) {
			*entry = controller->association.profile.edca[category];
			continue;
		}
		entry->aifsn = edca->aifsn;
		entry->ecw_min = edca->ecw_min;
		entry->ecw_max = edca->ecw_max;
		entry->txop_32us = edca->txop_32us;
	}

	/* A two-image device's association stage starts the transport's queue. */
	if (split)
		return 0;

	/* Builds the data queue's command, whose addresses the stage sends. */
	result = drv_intel_wifi_tx_ring_queue_add_build(
		&controller->data_ring, IWIFI_PEER_SLOT, IWIFI_DATA_TID,
		&controller->data_queue_config);
	if (result != INTEL_WIFI_TX_RING_OK) {
		result = iwifi_pci_tx_ring_result_errno(result);
		return result;
	}
	assoc_link->data_queue = 1U;
	assoc_link->data_queue_byte_count_address =
		controller->data_queue_config.byte_count_address;
	assoc_link->data_queue_descriptor_address =
		controller->data_queue_config.tfd_address;

	/* Succeeded: the association stage carries the link. */
	return 0;
}

/*
 * Logs a rate the firmware's rate control announced for the access point's
 * station: a changed rate, at most once a second.
 */
static void
iwifi_pci_ratefw_notice(
	struct iwifi_pci_controller *controller,
	const struct intel_wifi_protocol_message *message)
{
	static const char *const kind_names[] = {
		"?", "cck", "ofdm", "ht", "vht", "he"
	};
	static const uint16_t legacy_tenths[INTEL_WIFI_RATE_LEGACY_COUNT] = {
		10U, 20U, 55U, 110U, 60U, 90U, 120U, 180U, 240U, 360U, 480U,
		540U
	};
	struct intel_wifi_ratefw_notice notice;
	const char *kind;
	uint64_t now_ticks;
	unsigned tenths;
	int result;

	/* Nothing to log for an image whose firmware keeps no rate. */
	if (!controller->ratefw_enabled)
		return;

	/* Decodes the notification; one that does not decode is dropped. */
	kern_memset(&notice, 0, sizeof(notice));
	result = drv_intel_wifi_ratefw_notice_decode(message, &notice);
	if (result != INTEL_WIFI_RATEFW_OK)
		return;

	/* Only a changed rate of the access point's station is logged. */
	if ((notice.flags & INTEL_WIFI_RATEFW_NOTICE_RATE_CHANGED) == 0U)
		return;
	if (notice.station != INTEL_WIFI_ASSOC_PEER_SLOT)
		return;
	/*
	 * A word that differs from the logged one only in its antennas is not
	 * a new rate: the firmware alternates the antenna of one stream.
	 */
	if ((notice.rate_word & ~IWIFI_RATE_WORD_ANTENNAS) ==
	    (controller->ratefw_logged_word & ~IWIFI_RATE_WORD_ANTENNAS)) {
		return;
	}

	/* Logs at most one change a second. */
	now_ticks = clock_ticks();
	if (now_ticks < controller->ratefw_log_ticks)
		return;
	controller->ratefw_log_ticks =
		now_ticks + kern_ms_to_ticks(IWIFI_RATEFW_LOG_INTERVAL_MS);
	controller->ratefw_logged_word = notice.rate_word;

	/* A rate word the decoder does not know is logged raw. */
	if (!notice.rate_valid ||
	    notice.rate.kind >= sizeof(kind_names) / sizeof(kind_names[0])) {
		kern_logf_debug(KERN_LOG_CLASS_NET,
			"intel-wifi: firmware rate word=%08x\n",
			(unsigned)notice.rate_word);
		return;
	}
	kind = kind_names[notice.rate.kind];

	/* Logs a legacy rate in Mbit/s. */
	if (notice.rate.kind == INTEL_WIFI_RATE_CCK ||
	    notice.rate.kind == INTEL_WIFI_RATE_OFDM) {
		/* Takes the rate of the legacy index; an unknown one is 0. */
		tenths = 0U;
		if (notice.rate.legacy_index < INTEL_WIFI_RATE_LEGACY_COUNT)
			tenths = legacy_tenths[notice.rate.legacy_index];

		/* Logs the rate. */
		kern_logf_debug(KERN_LOG_CLASS_NET,
			"intel-wifi: firmware rate %s %u.%u Mbit/s "
			"antennas=%x word=%08x\n",
			kind, tenths / 10U, tenths % 10U,
			(unsigned)notice.rate.antennas,
			(unsigned)notice.rate_word);
		return;
	}

	/* Logs an MCS rate with its streams, width and guard interval. */
	kern_logf_debug(KERN_LOG_CLASS_NET,
		"intel-wifi: firmware rate %s mcs=%u nss=%u width-code=%u "
		"gi=%u antennas=%x word=%08x\n",
		kind, (unsigned)notice.rate.mcs, (unsigned)notice.rate.nss,
		(unsigned)notice.rate.width, (unsigned)notice.rate.guard_ns,
		(unsigned)notice.rate.antennas,
		(unsigned)notice.rate_word);
}

/*
 * Sends one association command for the association session and normalizes
 * its answer; the queue commands also set up or reset the transmit ring.
 */
static int
iwifi_pci_assoc_exchange(
	void *argument,
	const struct intel_wifi_assoc_command *command,
	struct intel_wifi_assoc_reply *reply)
{
	uint16_t flags;
	uint16_t queue;
	uint16_t reserved;
	uint16_t write_pointer;
	struct iwifi_pci_controller *controller;
	struct intel_wifi_command_request request;
	struct intel_wifi_protocol_message message;
	struct intel_wifi_protocol_pending_command pending;
	size_t minimum;
	size_t maximum;
	size_t response_length;
	int same;
	int result;

	/*
	 * Refuses missing arguments and a command of another connection or
	 * firmware boot.
	 */
	controller = argument;
	if (controller == NULL ||
	    command == NULL ||
	    reply == NULL ||
	    command->common_generation != controller->connection_generation ||
	    command->hardware_epoch != controller->hardware_epoch) {
		return INTEL_WIFI_ASSOC_INVALID;
	}

	/* Bounds the answer by the kind the command expects. */
	minimum = 0U;
	maximum = 0U;
	if (command->response_kind == INTEL_WIFI_ASSOC_RESPONSE_STATUS_ZERO) {
		minimum = 4U;
		maximum = 4U;
	} else if (command->response_kind == INTEL_WIFI_ASSOC_RESPONSE_QUEUE) {
		minimum = INTEL_WIFI_ASSOC_QUEUE_RESPONSE_SIZE;
		maximum = INTEL_WIFI_ASSOC_QUEUE_RESPONSE_SIZE;
	} else if (command->response_kind ==
		   INTEL_WIFI_ASSOC_RESPONSE_IGNORED &&
		   ((command->step >= INTEL_WIFI_ASSOC_STEP_LEGACY_FIRST &&
		     command->step <= INTEL_WIFI_ASSOC_STEP_LEGACY_LAST) ||
		    command->step == INTEL_WIFI_ASSOC_STEP_LEGACY_PHY_WIDEN ||
		    command->step ==
			    INTEL_WIFI_ASSOC_STEP_LEGACY_DATA_QUEUE_AGGREGATE ||
		    command->step == INTEL_WIFI_ASSOC_STEP_LEGACY_TX_FLUSH)) {
		/* An older image's answer that is not read: at most 16 bytes. */
		maximum = INTEL_WIFI_ASSOC_RESPONSE_MAX;
	} else if (command->response_kind ==
		   INTEL_WIFI_ASSOC_RESPONSE_IGNORED) {
		maximum = INTEL_WIFI_ASSOC_IGNORED_RESPONSE_MAX;
	} else if (command->response_kind ==
		   INTEL_WIFI_ASSOC_RESPONSE_STATION) {
		/* An older image's station answer: one status word. */
		minimum = 4U;
		maximum = 4U;
	} else if (command->response_kind ==
		   INTEL_WIFI_ASSOC_RESPONSE_TIME_EVENT) {
		/* An older image's time event answer. */
		minimum = INTEL_WIFI_ASSOC_LEGACY_TIME_ANSWER_SIZE;
		maximum = INTEL_WIFI_ASSOC_LEGACY_TIME_ANSWER_SIZE;
	}

	/* A queue addition must be the one the transmit ring builds. */
	if (command->step == INTEL_WIFI_ASSOC_STEP_QUEUE_ENABLE) {
		/* Builds the ring's queue command. */
		result = drv_intel_wifi_tx_path_queue_add_build(
			&controller->tx_path, IWIFI_PEER_SLOT,
			INTEL_WIFI_TX_RING_MANAGEMENT_TID,
			&controller->tx_queue_config);
		if (result != INTEL_WIFI_TX_RING_OK)
			return INTEL_WIFI_ASSOC_INVALID;

		/* Refuses a command of another length. */
		if (command->payload_length !=
		    sizeof(controller->tx_queue_config.command)) {
			return INTEL_WIFI_ASSOC_INVALID;
		}

		/* Refuses other command bytes. */
		same = kern_memcmp(command->payload,
				   controller->tx_queue_config.command,
				   sizeof(controller->tx_queue_config.command));
		if (same != 0)
			return INTEL_WIFI_ASSOC_INVALID;
	}

	/* A data queue addition must be the one the data ring builds. */
	if (command->step == INTEL_WIFI_ASSOC_STEP_DATA_QUEUE_ENABLE) {
		/* Refuses an addition without the data ring. */
		if (!controller->data_ring_allocated)
			return INTEL_WIFI_ASSOC_INVALID;

		/* Builds the data ring's queue command. */
		result = drv_intel_wifi_tx_ring_queue_add_build(
			&controller->data_ring, IWIFI_PEER_SLOT, IWIFI_DATA_TID,
			&controller->data_queue_config);
		if (result != INTEL_WIFI_TX_RING_OK)
			return INTEL_WIFI_ASSOC_INVALID;

		/* Refuses a command of another length. */
		if (command->payload_length !=
		    sizeof(controller->data_queue_config.command)) {
			return INTEL_WIFI_ASSOC_INVALID;
		}

		/* Refuses other command bytes. */
		same = kern_memcmp(command->payload,
				   controller->data_queue_config.command,
				   sizeof(controller->data_queue_config.command));
		if (same != 0)
			return INTEL_WIFI_ASSOC_INVALID;
	}

	/*
	 * Describes the command; a wide header carries the wire version, a
	 * narrow one the layout version.
	 */
	kern_memset(&request, 0, sizeof(request));
	request.command.group = command->group;
	request.command.opcode = command->opcode;
	if (command->header == INTEL_WIFI_ASSOC_HEADER_WIDE)
		request.command.version = command->wire_version;
	else
		request.command.version = command->layout_version;
	request.payload = command->payload;
	request.payload_length = command->payload_length;
	request.response_version = command->response_version;
	request.minimum_response_length = minimum;
	request.maximum_response_length = maximum;
	kern_memset(&message, 0, sizeof(message));
	kern_memset(&pending, 0, sizeof(pending));
	kern_memset(reply, 0, sizeof(*reply));
	response_length = 0U;

	/* Sends the command; a failure is a timeout or an I/O failure. */
	result = iwifi_pci_direct_command(
		controller, &request, controller->control_deadline_ticks,
		reply->payload, sizeof(reply->payload), &response_length,
		&message, &pending);
	if (result != 0) {
		kern_logf("intel-wifi: association exchange failed step=%u "
			   "opcode=%02x group=%02x result=%d\n",
			   command->step, command->opcode, command->group,
			   result);

		/* Reports a timeout as a timeout. */
		if (result == ETIMEDOUT)
			return INTEL_WIFI_ASSOC_TIMEOUT;

		/* Reports any other failure as an I/O failure. */
		return INTEL_WIFI_ASSOC_IO;
	}

	/* Describes the answer. */
	reply->step = command->step;
	reply->response_version = command->response_version;
	reply->sequence = command->sequence;
	reply->common_generation = command->common_generation;
	reply->hardware_epoch = command->hardware_epoch;
	reply->payload_length = response_length;

	/*
	 * Completes the ring's queue for an addition, resets it for a removal.
	 */
	if (command->step == INTEL_WIFI_ASSOC_STEP_QUEUE_ENABLE) {
		/* Logs and refuses an answer the ring does not accept. */
		result = drv_intel_wifi_tx_path_queue_add_complete(
			&controller->tx_path, &controller->tx_queue_config,
			controller->hardware_epoch,
			controller->connection_generation, &message, &pending);
		if (result != INTEL_WIFI_TX_RING_OK) {
			/* Decodes the queue word, when it arrived. */
			queue = 0;
			flags = 0;
			write_pointer = 0;
			reserved = 0;
			if (response_length >= 2U) {
				queue = (uint16_t)reply->payload[0U] |
					((uint16_t)reply->payload[1U] << 8);
			}

			/* Decodes the flags word, when it arrived. */
			if (response_length >= 4U) {
				flags = (uint16_t)reply->payload[2U] |
					((uint16_t)reply->payload[3U] << 8);
			}

			/* Decodes the write pointer, when it arrived. */
			if (response_length >= 6U) {
				write_pointer =
					(uint16_t)reply->payload[4U] |
					((uint16_t)reply->payload[5U] << 8);
			}

			/* Decodes the reserved word, when it arrived. */
			if (response_length >= 8U) {
				reserved = (uint16_t)reply->payload[6U] |
					   ((uint16_t)reply->payload[7U] << 8);
			}

			/* Logs the answer. */
			kern_logf("intel-wifi: queue add response rejected "
				   "result=%d "
				   "length=%u qid=%u flags=%04x wp=%u "
				   "reserved=%04x\n",
				   result, (unsigned)response_length,
				   (unsigned)queue, (unsigned)flags,
				   (unsigned)write_pointer, (unsigned)reserved);

			/* Reports the refused answer. */
			return INTEL_WIFI_ASSOC_FIRMWARE;
		}
	} else if (command->step == INTEL_WIFI_ASSOC_STEP_QUEUE_REMOVE) {
		/* A failed reset is an I/O failure. */
		result = drv_intel_wifi_tx_path_reset(&controller->tx_path, 1);
		if (result != INTEL_WIFI_TX_RING_OK)
			return INTEL_WIFI_ASSOC_IO;
	} else if (command->step == INTEL_WIFI_ASSOC_STEP_DATA_QUEUE_ENABLE) {
		/* Enables the data ring on the queue the answer names. */
		result = drv_intel_wifi_tx_ring_queue_add_complete(
			&controller->data_ring, &controller->data_queue_config,
			controller->hardware_epoch,
			controller->connection_generation, &message, &pending);
		if (result != INTEL_WIFI_TX_RING_OK) {
			kern_logf("intel-wifi: data queue add response rejected "
				  "result=%d length=%u\n",
				  result, (unsigned)response_length);
			return INTEL_WIFI_ASSOC_FIRMWARE;
		}

		/* Logs the queue the QoS data goes on. */
		kern_logf_debug(KERN_LOG_CLASS_NET,
			"intel-wifi: data queue %u of TID 0 set up\n",
			(unsigned)controller->data_ring.queue);
	} else if (command->step == INTEL_WIFI_ASSOC_STEP_DATA_QUEUE_REMOVE) {
		/*
		 * The firmware removed the queue: the ring's frames are
		 * dropped and the ring is set back.  A failed reset is an
		 * I/O failure.
		 */
		if (controller->data_ring.pending_count != 0U) {
			kern_logf_debug(KERN_LOG_CLASS_NET,
				"intel-wifi: data queue removed, %u frames "
				"dropped\n",
				(unsigned)controller->data_ring.pending_count);
		}

		/* Sets the ring back and forgets its reporting flags. */
		result = drv_intel_wifi_tx_ring_reset(&controller->data_ring, 1);
		if (result != INTEL_WIFI_TX_RING_OK)
			return INTEL_WIFI_ASSOC_IO;
		iwifi_pci_reports_discard(
			controller, controller->data_report_completion,
			sizeof(controller->data_report_completion));
	} else if (command->step == INTEL_WIFI_ASSOC_STEP_LEGACY_TX_FLUSH) {
		/*
		 * Waits for the flushed frames to come back.  Queues that are
		 * not empty in time are left to the queue stop, which refuses
		 * them; a dead firmware fails the exchange.
		 */
		result = iwifi_pci_assoc_queues_wait_empty(controller,
							   command->deadline);
		if (result != INTEL_WIFI_ASSOC_OK &&
		    result != INTEL_WIFI_ASSOC_TIMEOUT)
			return INTEL_WIFI_ASSOC_IO;
	}

	/* Succeeded: *reply holds the answer. */
	return INTEL_WIFI_ASSOC_OK;
}

/*
 * Starts a first-generation transmit queue for the association session
 * before the firmware is told to enable it, and names the firmware epoch and
 * the connection whose frames the data transmit path takes.
 */
static int
iwifi_pci_assoc_queue_start(
	void *argument,
	uint8_t queue,
	uint16_t *ssn)
{
	struct iwifi_pci_controller *controller;
	struct intel_wifi_trans_gen1 *gen1;
	uint16_t start;
	int result;

	/* Refuses missing arguments and a transport of another generation. */
	controller = argument;
	if (controller == NULL || ssn == NULL)
		return INTEL_WIFI_ASSOC_INVALID;
	gen1 = drv_intel_wifi_trans_gen1_of(&controller->trans);
	if (gen1 == NULL || controller->connection_generation == 0U)
		return INTEL_WIFI_ASSOC_INVALID;

	/* Starts the queue at the sequence number asked for, or one after. */
	start = 0U;
	result = drv_intel_wifi_trans_gen1_txq_enable(gen1, queue, *ssn, &start);
	if (result != INTEL_WIFI_TRANS_OK) {
		kern_logf("intel-wifi: transmit queue %u start failed "
			   "result=%d\n",
			   (unsigned)queue, result);
		return INTEL_WIFI_ASSOC_IO;
	}

	/* Takes the connection's frames on the running epoch. */
	result = drv_intel_wifi_trans_gen1_tx_bind(
		gen1, controller->hardware_epoch,
		controller->connection_generation);
	if (result != INTEL_WIFI_TRANS_OK)
		return INTEL_WIFI_ASSOC_INVALID;

	/* Succeeded: the firmware sets the queue up from start. */
	*ssn = start;
	return INTEL_WIFI_ASSOC_OK;
}

/*
 * Stops a first-generation transmit queue for the association session's
 * rollback, before the firmware is told to disable it.
 *
 * The rollback has flushed the queues and waited for them, so the queue is
 * empty.  A queue that still holds frames is refused, and nothing of it is
 * cleared: the firmware may still read those descriptors, and disabling the
 * queue under it makes it assert.  The rollback then fails, and the device
 * stop that follows resets the device before the frames are dropped.  Once
 * neither connection queue runs, the data transmit path takes no frame.
 */
static int
iwifi_pci_assoc_queue_stop(
	void *argument,
	uint8_t queue)
{
	uint64_t cookies[INTEL_WIFI_GEN1_DATA_QUEUE_SLOTS_MAX];
	struct iwifi_pci_controller *controller;
	struct intel_wifi_trans_gen1 *gen1;
	size_t pending;
	size_t count;
	int result;

	/* Refuses a missing controller and a transport of another generation. */
	controller = argument;
	if (controller == NULL)
		return INTEL_WIFI_ASSOC_INVALID;
	gen1 = drv_intel_wifi_trans_gen1_of(&controller->trans);
	if (gen1 == NULL)
		return INTEL_WIFI_ASSOC_INVALID;

	/* Refuses a queue whose frames the firmware may still read. */
	pending = drv_intel_wifi_trans_gen1_tx_pending_count(gen1, queue);
	if (pending != 0U) {
		kern_logf("intel-wifi: transmit queue %u still holds %u frames; "
			  "left to the device reset\n",
			  (unsigned)queue, (unsigned)pending);
		return INTEL_WIFI_ASSOC_IO;
	}

	/* Stops the empty queue. */
	count = 0U;
	result = drv_intel_wifi_trans_gen1_txq_disable(
		gen1, queue, cookies, INTEL_WIFI_GEN1_DATA_QUEUE_SLOTS_MAX, &count);
	if (result != INTEL_WIFI_TRANS_OK || count != 0U) {
		kern_logf("intel-wifi: transmit queue %u stop failed "
			   "result=%d\n",
			   (unsigned)queue, result);
		return INTEL_WIFI_ASSOC_IO;
	}

	/* The path takes no frame once neither connection queue runs. */
	if (!drv_intel_wifi_tx_path_enabled(&controller->tx_path))
		(void)drv_intel_wifi_trans_gen1_tx_bind(gen1, 0U, 0U);

	/* Succeeded: the queue holds nothing more. */
	return INTEL_WIFI_ASSOC_OK;
}

/*
 * Waits after the rollback's flush until the transport has retired every
 * frame of the connection's two transmit queues, at most
 * IWIFI_TX_FLUSH_WAIT_US and no closer than IWIFI_TX_FLUSH_WAIT_MARGIN_US to
 * the flush command's deadline (command_deadline_us, on the session's
 * clock), so that the answer the wait follows is not taken as late.
 *
 * The flushed frames come back as transmit responses; each retires its frame
 * without a report (the connection's reports are forgotten).  A notification
 * is deferred as during a waited command, and an answer to a command sent
 * without waiting is matched.  A wait that runs out is logged and reported
 * as TIMEOUT; the rollback goes on, and the queue stop refuses a queue that
 * still holds frames.
 *
 * Procedure referenced: Linux 7.2
 * drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/trans.c
 * (iwl_trans_pcie_wait_txq_empty: the host's read pointer must reach the
 * write pointer within the flush wait, and a queue that does not empty is
 * logged).
 */
static int
iwifi_pci_assoc_queues_wait_empty(
	struct iwifi_pci_controller *controller,
	uint64_t command_deadline_us)
{
	struct intel_wifi_boot_received_event received;
	struct intel_wifi_trans_gen1 *gen1;
	struct intel_wifi_event decoded;
	uint64_t deadline_us;
	uint64_t now_us;
	size_t data_pending;
	size_t management_pending;
	int decode_result;
	int handled;
	int tx_event;
	int result;

	/* Refuses a transport of another generation. */
	gen1 = drv_intel_wifi_trans_gen1_of(&controller->trans);
	if (gen1 == NULL)
		return INTEL_WIFI_ASSOC_INVALID;

	/* Bounds the wait by its own time and by the command's deadline. */
	result = iwifi_pci_clock_us(controller, &now_us);
	if (result != 0)
		return INTEL_WIFI_ASSOC_IO;
	deadline_us = now_us + IWIFI_TX_FLUSH_WAIT_US;
	if (command_deadline_us < IWIFI_TX_FLUSH_WAIT_MARGIN_US)
		deadline_us = now_us;
	else if (deadline_us > command_deadline_us - IWIFI_TX_FLUSH_WAIT_MARGIN_US)
		deadline_us = command_deadline_us - IWIFI_TX_FLUSH_WAIT_MARGIN_US;

	/* Takes events until both queues are empty or the time runs out. */
	for (;;) {
		/* Both queues empty: the wait is over. */
		data_pending = drv_intel_wifi_trans_gen1_tx_pending_count(
			gen1, INTEL_WIFI_TX_LEGACY_DATA_QUEUE);
		management_pending = drv_intel_wifi_trans_gen1_tx_pending_count(
			gen1, INTEL_WIFI_TX_LEGACY_MANAGEMENT_QUEUE);
		if (data_pending == 0U && management_pending == 0U)
			break;

		/* Receives the next event; the time running out ends the wait. */
		kern_memset(&received, 0, sizeof(received));
		result = iwifi_pci_receive_event(
			controller, deadline_us, controller->runtime_event,
			sizeof(controller->runtime_event), &received);
		if (result == INTEL_WIFI_BOOT_RECEIVE_TIMEOUT) {
			kern_logf("intel-wifi: transmit queues not empty after "
				  "the flush (data=%u management=%u)\n",
				  (unsigned)data_pending,
				  (unsigned)management_pending);
			return INTEL_WIFI_ASSOC_TIMEOUT;
		}

		/* A failed receive, a fatal one included, fails the wait. */
		if (result != INTEL_WIFI_BOOT_RECEIVE_OK)
			return INTEL_WIFI_ASSOC_IO;

		/* Refuses an event of another epoch or of an invalid size. */
		if (received.generation != controller->hardware_epoch ||
		    received.length == 0U ||
		    received.length > sizeof(controller->runtime_event)) {
			iwifi_pci_scrub(controller->runtime_event,
					sizeof(controller->runtime_event));
			return INTEL_WIFI_ASSOC_IO;
		}

		/* Refuses an event that does not decode. */
		decode_result = drv_intel_wifi_event_decode(
			controller->runtime_event, received.length, &decoded);
		if (decode_result != INTEL_WIFI_SUCCESS) {
			iwifi_pci_scrub(controller->runtime_event,
					received.length);
			return INTEL_WIFI_ASSOC_IO;
		}

		/*
		 * Retires a transmit response's frame, defers a notification and
		 * matches the answer of a command sent without waiting.
		 */
		tx_event = iwifi_pci_tx_event(&decoded);
		handled = 1;
		if (tx_event) {
			result = iwifi_pci_tx_retire_unreported(
				controller, controller->runtime_event,
				&received);
		} else if ((decoded.queue & 0x80U) != 0U) {
			result = iwifi_pci_deferred_event_enqueue(
				controller, controller->runtime_event,
				&received);
		} else {
			handled = 0;
			result = iwifi_pci_cmdq_dispatch(
				controller, controller->runtime_event,
				received.length, decoded.queue, decoded.index,
				&handled);
		}
		iwifi_pci_scrub(controller->runtime_event, received.length);

		/* An event that could not be taken fails the wait. */
		if (result != 0 || !handled)
			return INTEL_WIFI_ASSOC_IO;
	}

	/* Succeeded: both queues are empty. */
	return INTEL_WIFI_ASSOC_OK;
}

/*
 * Retires the frames a transmit response says the firmware is done with,
 * without reporting them, while a first-generation rollback empties the
 * queues.
 *
 * A flush dumps the queue's frames and need not answer each in order, so a
 * response retires every frame of its queue before the scheduler position
 * it carries, not only the frame it names.  A frame whose completion was to
 * be reported counts as dropped, once: its flag is cleared, so the end of
 * the connection does not count it again, and the common layer gives its
 * packet back at the end of the generation.  The transport frees each
 * frame's slot and cookie.  A response that retires nothing (stale,
 * repeated, or before a bound connection) is ignored, as the ordinary
 * dispatch ignores it.
 *
 * Procedure referenced: Linux 7.2
 * drivers/net/wireless/intel/iwlwifi/mvm/tx.c (iwl_mvm_rx_tx_cmd_single:
 * the scheduler's position in the response, iwl_trans_reclaim up to it)
 * and pcie/gen1_2/tx.c (iwl_pcie_reclaim: every TFD before the position).
 */
static int
iwifi_pci_tx_retire_unreported(
	struct iwifi_pci_controller *controller,
	const uint8_t *bytes,
	const struct intel_wifi_boot_received_event *received)
{
	struct intel_wifi_tx_legacy_response response;
	struct intel_wifi_tx_ring_retired retired;
	struct intel_wifi_protocol_message message;
	struct intel_wifi_trans_gen1 *gen1;
	struct intel_wifi_gen1_txq *txq;
	struct intel_wifi_event decoded;
	uint16_t position;
	uint8_t *reports;
	unsigned count;
	int data;
	int result;

	/* Nothing to retire without the transmit path of a first-generation device. */
	gen1 = drv_intel_wifi_trans_gen1_of(&controller->trans);
	if (!controller->tx_ring_allocated || gen1 == NULL)
		return 0;

	/* Decodes the response with the wire family of the older images. */
	kern_memset(&decoded, 0, sizeof(decoded));
	kern_memset(&message, 0, sizeof(message));
	result = iwifi_pci_event_message(bytes, received->length, received,
					 &decoded, &message);
	if (result != 0)
		return result;
	message.group = decoded.flags &
			(uint8_t)~INTEL_WIFI_PROTOCOL_COMMAND_FAILED_MASK;
	message.queue &= 0x7fU;

	/* Ignores a response of another epoch or one that does not decode. */
	if (message.generation != gen1->tx_hardware_generation)
		return 0;
	kern_memset(&response, 0, sizeof(response));
	result = drv_intel_wifi_tx_legacy_response_decode(&message, &response);
	if (result != INTEL_WIFI_TX_OK && result != INTEL_WIFI_TX_FAILED)
		return 0;

	/* Ignores a response of a queue that carries no data or does not run. */
	data = drv_intel_wifi_gen1_dma_queue_index(response.queue) - 1;
	if (data < 0 || data >= (int)INTEL_WIFI_GEN1_DATA_QUEUES)
		return 0;
	txq = &gen1->data[data];
	if (!txq->active || txq->used == 0U)
		return 0;

	/*
	 * Turns the response's TFD position into the queue's 12-bit sequence:
	 * the low eight bits of a queue's sequence are its TFD index.
	 */
	position = (uint16_t)((txq->read_sequence +
			       (uint16_t)(((uint16_t)response.scheduler_sequence -
					   txq->read_sequence) & 0xffU)) &
			      0x0fffU);

	/* Retires every frame before the position, counting the reported ones. */
	reports = iwifi_pci_ring_reports(controller, IWIFI_RING_MANAGEMENT);
	for (count = 0U; count < INTEL_WIFI_GEN1_DATA_QUEUE_SLOTS_MAX; count++) {
		kern_memset(&retired, 0, sizeof(retired));
		result = drv_intel_wifi_trans_gen1_path_retire_before(
			gen1, response.queue, position, &retired);
		if (result != INTEL_WIFI_TX_RING_OK)
			break;
		if (reports[retired.handle.index] != 0U) {
			reports[retired.handle.index] = 0U;
			controller->counts.tx_dropped++;
		}
	}

	/* The position reached, or none in flight: nothing more to retire. */
	if (result == INTEL_WIFI_TX_RING_OK ||
	    result == INTEL_WIFI_TX_RING_PENDING ||
	    result == INTEL_WIFI_TX_RING_STALE ||
	    result == INTEL_WIFI_TX_RING_NOT_READY) {
		return 0;
	}

	/* Logs and refuses a path that could not retire a frame. */
	kern_logf("intel-wifi: TX response refused during the flush "
		  "result=%d queue=%u position=%u\n",
		  result, (unsigned)response.queue, (unsigned)position);
	return EIO;
}

/* Maps the association session's results to errno values. */
static int
iwifi_pci_assoc_result_errno(
	int result)
{
	/* Maps each result. */
	switch (result) {
	case INTEL_WIFI_ASSOC_OK:
	case INTEL_WIFI_ASSOC_AUTH_READY:
	case INTEL_WIFI_ASSOC_COMPLETE:
	case INTEL_WIFI_ASSOC_ROLLED_BACK:
		/* A success, the end of a stage, or a finished rollback. */
		return 0;
	case INTEL_WIFI_ASSOC_INVALID:
		/* An invalid argument. */
		return EINVAL;
	case INTEL_WIFI_ASSOC_UNSUPPORTED:
		/* An unsupported firmware. */
		return ENOTSUP;
	case INTEL_WIFI_ASSOC_PENDING:
		/* A session still running. */
		return EBUSY;
	case INTEL_WIFI_ASSOC_STALE:
	case INTEL_WIFI_ASSOC_DUPLICATE:
	case INTEL_WIFI_ASSOC_OUT_OF_ORDER:
		/* An answer that does not belong to the current command. */
		return ESTALE;
	case INTEL_WIFI_ASSOC_TIMEOUT:
		/* A timeout. */
		return ETIMEDOUT;
	case INTEL_WIFI_ASSOC_FIRMWARE:
	case INTEL_WIFI_ASSOC_IO:
	case INTEL_WIFI_ASSOC_ROLLBACK_FAILED:
	default:
		/* Any other failure is an I/O failure. */
		return EIO;
	}
}

/* Maps the transmit ring's results to errno values. */
static int
iwifi_pci_tx_ring_result_errno(
	int result)
{
	/* Maps each result. */
	switch (result) {
	case INTEL_WIFI_TX_RING_OK:
		/* A success. */
		return 0;
	case INTEL_WIFI_TX_RING_INVALID:
		/* An invalid argument. */
		return EINVAL;
	case INTEL_WIFI_TX_RING_UNSUPPORTED:
		/* An unsupported firmware. */
		return ENOTSUP;
	case INTEL_WIFI_TX_RING_NOT_READY:
		/* A ring that is not running. */
		return ENETDOWN;
	case INTEL_WIFI_TX_RING_FULL:
	case INTEL_WIFI_TX_RING_PENDING:
		/* A ring with no room or a pending operation. */
		return EBUSY;
	case INTEL_WIFI_TX_RING_STALE:
	case INTEL_WIFI_TX_RING_OUT_OF_ORDER:
		/* An answer that does not belong to the ring. */
		return ESTALE;
	case INTEL_WIFI_TX_RING_DUPLICATE:
		/* A cookie already in use. */
		return EEXIST;
	case INTEL_WIFI_TX_RING_TIMEOUT:
		/* A timeout. */
		return ETIMEDOUT;
	case INTEL_WIFI_TX_RING_NO_MEMORY:
		/* No memory. */
		return ENOMEM;
	case INTEL_WIFI_TX_RING_TX_FAILED:
	case INTEL_WIFI_TX_RING_IO_ERROR:
	case INTEL_WIFI_TX_RING_POISONED:
	case INTEL_WIFI_TX_RING_BARRIER_REQUIRED:
	case INTEL_WIFI_TX_RING_KICK_FAILED:
	case INTEL_WIFI_TX_RING_MALFORMED:
	default:
		/* Any other failure is an I/O failure. */
		return EIO;
	}
}

/* Maps the key state's results to errno values. */
static int
iwifi_pci_key_result_errno(
	int result)
{
	/* Maps each result. */
	switch (result) {
	case INTEL_WIFI_KEY_OK:
	case INTEL_WIFI_KEY_DUPLICATE:
		/* A success or a repeat of one. */
		return 0;
	case INTEL_WIFI_KEY_INVALID:
		/* An invalid argument. */
		return EINVAL;
	case INTEL_WIFI_KEY_UNSUPPORTED:
		/* An unsupported firmware. */
		return ENOTSUP;
	case INTEL_WIFI_KEY_STALE:
		/* A key of another connection or generation. */
		return ESTALE;
	case INTEL_WIFI_KEY_MISSING:
	default:
		/* A missing key, and any other failure. */
		return ENOENT;
	}
}

/* Copies only scan-derived metadata which belongs to this firmware epoch. */
static int
iwifi_pci_assoc_profile(
	struct iwifi_pci_controller *controller,
	const struct wlan_bss_record *bss,
	uint64_t connection_generation,
	struct intel_wifi_assoc_profile *profile)
{
	struct drv_intel_wifi_bss_assoc_metadata metadata;
	struct intel_wifi_bss_entry entry;
	struct intel_wifi_tx_queue_config queue;
	int present;
	int legacy;
	int result;

	/*
	 * Refuses missing arguments, an unpublished scan, a missing ring and an
	 * unset generation.
	 */
	if (controller == NULL ||
	    bss == NULL ||
	    profile == NULL ||
	    connection_generation == 0U) {
		return EINVAL;
	}

	/* Refuses, and says why, a join without a published scan or a ring. */
	present = iwifi_pci_scan_channel_present(controller, bss->channel);
	if (!controller->bss_published_initialized ||
	    !controller->tx_ring_allocated ||
	    !present) {
		kern_logf("intel-wifi: join refused: scan published=%u "
			  "channel %u covered=%d ring=%u\n",
			  (unsigned)controller->bss_published_initialized,
			  (unsigned)bss->channel, present,
			  (unsigned)controller->tx_ring_allocated);
		return EINVAL;
	}
	kern_memset(&entry, 0, sizeof(entry));

	/* Finds the BSS in the published scan. */
	result = drv_intel_wifi_bss_cache_lookup(
		&controller->bss_published_cache, bss->bssid, bss->channel,
		controller->hardware_epoch, &entry);
	if (result != INTEL_WIFI_BSS_OK) {
		/* A BSS the scan did not see is missing. */
		if (result == INTEL_WIFI_BSS_NOT_FOUND)
			return ENOENT;

		/* Any other failure is a stale scan. */
		return ESTALE;
	}

	/* Takes the BSS's association metadata. */
	kern_memset(&metadata, 0, sizeof(metadata));

	/* Takes the BSS's association metadata. */
	result = drv_intel_wifi_bss_assoc_metadata(
		&entry, connection_generation, controller->hardware_epoch,
		&metadata);
	if (result != INTEL_WIFI_BSS_OK)
		return EIO;
	kern_memset(&queue, 0, sizeof(queue));

	/*
	 * Builds the management queue's addresses; the older images' queues
	 * belong to the host transport, which the session starts itself.
	 */
	legacy = 0;
	if (controller->model->boot_flow == INTEL_WIFI_BOOT_SPLIT)
		legacy = 1;
	if (!legacy) {
		result = drv_intel_wifi_tx_path_queue_add_build(
			&controller->tx_path, IWIFI_PEER_SLOT,
			INTEL_WIFI_TX_RING_MANAGEMENT_TID, &queue);
		if (result != INTEL_WIFI_TX_RING_OK) {
			result = iwifi_pci_tx_ring_result_errno(result);
			return result;
		}
	}

	/* Describes the addresses, the channel and the receive chains. */
	kern_memset(profile, 0, sizeof(*profile));
	kern_memcpy(profile->station_address, controller->net_device->hwaddr, 6U);
	kern_memcpy(profile->bssid, metadata.bssid, 6U);
	profile->channel = metadata.channel;
	profile->channel_width_mhz = INTEL_WIFI_ASSOC_CHANNEL_WIDTH_MHZ;
	if (legacy) {
		/*
		 * The older images also take the transmit chains and the
		 * listen interval the association request announces; the
		 * common WLAN layer announces one beacon interval.
		 */
		profile->rx_chain_mask =
			controller->boot_split.nvm.nvm.rx_chain_mask;
		profile->tx_chain_mask =
			controller->boot_split.nvm.nvm.tx_chain_mask;
		profile->listen_interval = IWIFI_LISTEN_INTERVAL;
	} else {
		profile->rx_chain_mask =
			controller->runtime_start.nvm.rx_chain_mask;
	}

	/*
	 * Preserve the mandatory 1 Mbps fallback bitmap used by the reference
	 * command ABI even on 5 GHz, where the firmware does not use CCK.
	 */
	if (profile->channel <= 14U)
		profile->cck_ack_rates = IWIFI_ASSOC_CCK_ACK_RATES;
	else
		profile->cck_ack_rates = 1U;

	/*
	 * Mandatory 5 GHz basic OFDM rates: 6, 12, and 24 Mbit/s.  Do not
	 * advertise every optional OFDM rate as an ACK/basic rate.
	 */
	profile->ofdm_ack_rates = IWIFI_ASSOC_OFDM_ACK_RATES;

	/* A short preamble is used on 2.4 GHz when the BSS allows it. */
	profile->short_preamble = 0U;
	if (profile->channel <= 14U &&
	    (metadata.capability & IWIFI_CAPABILITY_SHORT_PREAMBLE) != 0U) {
		profile->short_preamble = 1U;
	}

	/*
	 * Short-slot timing is mandatory in the 5 GHz OFDM-only band even when
	 * the AP omits the 2.4-GHz capability bit from its beacon.
	 */
	profile->short_slot = 0U;
	if (profile->channel > 14U ||
	    (metadata.capability & IWIFI_CAPABILITY_SHORT_SLOT) != 0U) {
		profile->short_slot = 1U;
	}

	/*
	 * The common association profile does not negotiate WMM.
	 * Keep data frames non-QoS even when the scanned BSS advertises WMM;
	 * enabling QoS here would make the common 802.11 layer reject its own
	 * data frames before a matching WMM association contract exists.
	 */
	profile->qos = 0U;
	profile->beacon_interval_tu = metadata.beacon_interval_tu;
	if (metadata.tim_valid != 0U)
		profile->dtim_period = metadata.dtim_period;
	else
		profile->dtim_period = 0U;
	profile->queue_byte_count_address = queue.byte_count_address;
	profile->queue_descriptor_address = queue.tfd_address;

	/* Safe legacy EDCA defaults: BE, BK, VI, VO. */
	profile->edca[0U].ecw_min = 4U;
	profile->edca[0U].ecw_max = 10U;
	profile->edca[0U].aifsn = 3U;
	profile->edca[1U].ecw_min = 4U;
	profile->edca[1U].ecw_max = 10U;
	profile->edca[1U].aifsn = 7U;
	profile->edca[2U].ecw_min = 3U;
	profile->edca[2U].ecw_max = 4U;
	profile->edca[2U].aifsn = 2U;
	profile->edca[2U].txop_32us = 94U;
	profile->edca[3U].ecw_min = 2U;
	profile->edca[3U].ecw_max = 3U;
	profile->edca[3U].aifsn = 2U;
	profile->edca[3U].txop_32us = 47U;

	/* Succeeded: selects the BSS and clears the copies. */
	controller->selected_bss = entry;
	controller->selected_metadata = metadata;
	controller->selected_bss_valid = 1U;
	iwifi_pci_scrub(&queue, sizeof(queue));
	iwifi_pci_scrub(&metadata, sizeof(metadata));
	iwifi_pci_scrub(&entry, sizeof(entry));
	return 0;
}

/* Forgets the connection: its BSS, session, keys and transmit state. */
static void
iwifi_pci_connection_clear(
	struct iwifi_pci_controller *controller)
{
	uint8_t key_index;

	/* Nothing to clear without a controller. */
	if (controller == NULL)
		return;

	/*
	 * Marks the connection's commands still on the ring: their answers
	 * are matched and dropped.  Its data frames stop going at the
	 * firmware's rate, and the rate log starts over.
	 */
	if (controller->connection_generation != 0U) {
		(void)drv_intel_wifi_cmdq_cancel(&controller->cmdq,
						 controller->connection_generation);
	}
	controller->ratefw_generation = 0U;
	controller->hostrate_generation = 0U;
	iwifi_pci_hostrate_stop(controller);
	controller->ratefw_logged_word = 0U;
	controller->ratefw_log_ticks = 0U;
	controller->ratefw_widened = 0U;

	/*
	 * Forgets the receive sessions, whose closes are on the ring if the
	 * firmware still keeps them.
	 */
	iwifi_pci_scrub(controller->rx_session,
			sizeof(controller->rx_session));

	/* Forgets the connection's link. */
	controller->link_generation = 0U;
	iwifi_pci_scrub(&controller->link, sizeof(controller->link));

	/* Clears the connection's state, its session and its keys. */
	controller->connection_generation = 0U;
	controller->control_deadline_ticks = 0U;
	controller->selected_bss_valid = 0U;
	controller->association_initialized = 0U;
	controller->keys_initialized = 0U;
	iwifi_pci_scrub(&controller->selected_bss,
			sizeof(controller->selected_bss));
	iwifi_pci_scrub(&controller->selected_metadata,
			sizeof(controller->selected_metadata));
	iwifi_pci_scrub(&controller->association,
			sizeof(controller->association));
	iwifi_pci_scrub(&controller->keys, sizeof(controller->keys));
	iwifi_pci_staged_key_clear(&controller->staged_pairwise_key);
	iwifi_pci_tx_key_clear(controller);

	/* Clears each staged group key. */
	for (key_index = 0U; key_index < INTEL_WIFI_KEY_INDEX_LIMIT;
	     key_index++) {
		iwifi_pci_staged_key_clear(
			&controller->staged_group_key[key_index]);
	}

	/* Clears the retired keys and the transmit state. */
	controller->retired_pairwise_key_generation = 0U;
	iwifi_pci_scrub(controller->retired_group_key_generation,
			sizeof(controller->retired_group_key_generation));
	iwifi_pci_scrub(controller->retired_group_key_remove,
			sizeof(controller->retired_group_key_remove));
	iwifi_pci_scrub(&controller->tx_queue_config,
			sizeof(controller->tx_queue_config));
	iwifi_pci_reports_discard(controller, controller->tx_report_completion,
				  sizeof(controller->tx_report_completion));
	iwifi_pci_scrub(&controller->data_queue_config,
			sizeof(controller->data_queue_config));
	iwifi_pci_reports_discard(controller,
				  controller->data_report_completion,
				  sizeof(controller->data_report_completion));

	/* Logs what the connection carried and starts the counts over. */
	iwifi_pci_counts_log(controller);
	iwifi_pci_scrub(&controller->counts, sizeof(controller->counts));
	controller->blockack_notice_logged = 0U;
}

/*
 * Performs the association state machine's finite reverse-order teardown.
 *
 * On a first-generation device the transmit responses that arrive meanwhile
 * retire their frames at once: the rollback flushes the queues, and their
 * responses would overflow the deferred queue of the waited commands.
 */
static int
iwifi_pci_assoc_rollback(
	struct iwifi_pci_controller *controller,
	uint64_t generation)
{
	struct intel_wifi_trans_gen1 *gen1;
	int result;

	/* Refuses a missing controller. */
	if (controller == NULL)
		return EINVAL;

	/* Retires the responses of a first-generation device during the teardown. */
	gen1 = drv_intel_wifi_trans_gen1_of(&controller->trans);
	if (gen1 != NULL)
		controller->tx_retire_unreported = 1U;
	result = iwifi_pci_assoc_rollback_run(controller, generation);
	controller->tx_retire_unreported = 0U;

	/* Reports a teardown that did not finish. */
	if (result != 0)
		return result;

	/* Succeeded: the connection is forgotten. */
	return 0;
}

/* Runs the teardown of iwifi_pci_assoc_rollback. */
static int
iwifi_pci_assoc_rollback_run(
	struct iwifi_pci_controller *controller,
	uint64_t generation)
{
	uint64_t now;
	int idle;
	int result;

	/* A connection without a session is only forgotten. */
	if (!controller->association_initialized) {
		/* Refuses another connection's generation. */
		if (controller->connection_generation != 0U &&
		    generation != 0U &&
		    controller->connection_generation != generation) {
			return ESTALE;
		}

		/* Forgets the connection. */
		iwifi_pci_connection_clear(controller);

		/* Succeeded. */
		return 0;
	}

	/* Refuses another connection's generation. */
	if (generation != 0U && generation != controller->connection_generation)
		return ESTALE;

	/* Closes the receive sessions before the station they belong to goes. */
	iwifi_pci_rx_sessions_close(controller);

	/* Removes every key the firmware may hold. */
	if (controller->keys_initialized) {
		/* Reports a failed removal. */
		result = iwifi_pci_keys_remove_all(
			controller, controller->control_deadline_ticks);
		if (result != 0)
			return result;
	}

	/* Reads the clock. */
	result = iwifi_pci_clock_us(controller, &now);
	if (result != 0)
		return EIO;

	/* Cancels the session and drives its rollback. */
	result = drv_intel_wifi_assoc_cancel(&controller->association,
					      controller->connection_generation,
					      controller->hardware_epoch, now);
	if (result == INTEL_WIFI_ASSOC_PENDING ||
	    result == INTEL_WIFI_ASSOC_ROLLED_BACK) {
		result = drv_intel_wifi_assoc_drive(
			&controller->association, &iwifi_assoc_ops, controller);
	}

	/* Reports a rollback that did not finish. */
	if (result != INTEL_WIFI_ASSOC_ROLLED_BACK &&
	    result != INTEL_WIFI_ASSOC_OK) {
		result = iwifi_pci_assoc_result_errno(result);
		return result;
	}

	/* Refuses a transmit ring that still runs or holds frames. */
	if (drv_intel_wifi_tx_path_enabled(&controller->tx_path) ||
	    drv_intel_wifi_tx_path_pending_count(&controller->tx_path) != 0U) {
		return EIO;
	}

	/* Refuses a data ring that still runs or holds frames. */
	idle = iwifi_pci_data_ring_idle(controller);
	if (!idle)
		return EIO;

	/* Succeeded: forgets the connection. */
	iwifi_pci_connection_clear(controller);

	/* Succeeded. */
	return 0;
}

/* Enables own and broadcast/multicast reception after MAC association. */
static int
iwifi_pci_mcast_filter_configure(
	struct iwifi_pci_controller *controller,
	uint64_t deadline_ticks)
{
	struct intel_wifi_command_request request;
	uint8_t payload[INTEL_WIFI_ASSOC_MULTICAST_LIST_SIZE];
	size_t response_length;
	int result;

	/* Refuses a missing controller and a connection without a BSS. */
	if (controller == NULL || !controller->selected_bss_valid)
		return EINVAL;
	kern_memset(payload, 0, sizeof(payload));

	/* Encodes the filter for the BSSID. */
	result = drv_intel_wifi_assoc_mcast_filter_encode(
		controller->selected_metadata.bssid, payload, sizeof(payload));
	if (result != INTEL_WIFI_ASSOC_OK) {
		iwifi_pci_scrub(payload, sizeof(payload));
		result = iwifi_pci_assoc_result_errno(result);
		return result;
	}

	/* Describes the command, which has an empty answer. */
	kern_memset(&request, 0, sizeof(request));
	request.command.group = INTEL_WIFI_ASSOC_FAMILY_CLASSIC;
	request.command.opcode = INTEL_WIFI_ASSOC_MULTICAST_LIST_OPCODE;
	request.command.version = INTEL_WIFI_ASSOC_MULTICAST_LIST_VERSION;
	request.payload = payload;
	request.payload_length = sizeof(payload);
	request.response_version = 0U;
	request.minimum_response_length = 0U;
	request.maximum_response_length = 0U;
	response_length = 0U;

	/* Sends the command; an answer with a payload is an I/O failure. */
	result = iwifi_pci_direct_command(controller, &request, deadline_ticks,
					  NULL, 0U, &response_length, NULL,
					  NULL);
	if (result == 0 && response_length != 0U)
		result = EIO;
	iwifi_pci_scrub(payload, sizeof(payload));
	if (result != 0)
		return result;

	/* Succeeded: the filter is set. */
	return 0;
}

/*
 * Programs the PM-off client table after multicast admission, in the layout
 * (and with the command version) the running image speaks.
 */
static int
iwifi_pci_mac_power_configure(
	struct iwifi_pci_controller *controller,
	uint64_t deadline_ticks)
{
	struct intel_wifi_command_request request;
	const struct intel_wifi_fw_api *api;
	uint8_t payload[INTEL_WIFI_ASSOC_POWER_SAVE_MAX];
	uint8_t response[INTEL_WIFI_ASSOC_POWER_SAVE_RESPONSE_SIZE];
	uint32_t beacon_interval_ms;
	size_t response_length;
	size_t length;
	uint8_t version;
	int validate_result;
	int result;

	/* Refuses a connection without a BSS or a beacon interval. */
	if (controller == NULL ||
	    !controller->selected_bss_valid ||
	    controller->selected_metadata.beacon_interval_tu == 0U) {
		return EINVAL;
	}

	/*
	 * One TU is 1.024 ms; round up so keep-alive never undershoots the
	 * advertised beacon interval when converting to the codec's ms input.
	 */
	beacon_interval_ms =
		((uint32_t)controller->selected_metadata.beacon_interval_tu *
			 1024U +
		 999U) /
		1000U;
	kern_memset(payload, 0, sizeof(payload));
	kern_memset(response, 0, sizeof(response));

	/* Refuses a controller whose operational image is not running. */
	api = iwifi_pci_running_api(controller);
	if (api == NULL)
		return EINVAL;

	/* Encodes the table in the image's layout. */
	length = 0U;
	version = 0U;
	result = drv_intel_wifi_assoc_mac_power_request_build(
		api, controller->selected_metadata.dtim_period,
		beacon_interval_ms, payload, sizeof(payload), &length,
		&version);
	if (result != INTEL_WIFI_ASSOC_OK) {
		iwifi_pci_scrub(payload, sizeof(payload));
		result = iwifi_pci_assoc_result_errno(result);
		return result;
	}

	/* Describes the command and its optional status answer. */
	kern_memset(&request, 0, sizeof(request));
	request.command.group = INTEL_WIFI_ASSOC_FAMILY_CLASSIC;
	request.command.opcode = INTEL_WIFI_ASSOC_POWER_SAVE_OPCODE;
	request.command.version = version;
	request.payload = payload;
	request.payload_length = length;
	request.response_version = 0U;
	request.minimum_response_length = 0U;
	request.maximum_response_length = sizeof(response);
	response_length = 0U;

	/* Sends the command and checks its answer. */
	result = iwifi_pci_direct_command(controller, &request, deadline_ticks,
					  response, sizeof(response),
					  &response_length, NULL, NULL);
	if (result == 0) {
		validate_result =
			drv_intel_wifi_assoc_mac_power_response_validate(
				response, response_length);
		result = iwifi_pci_assoc_result_errno(validate_result);
	}

	/* Clears the answer and the table. */
	iwifi_pci_scrub(response, sizeof(response));
	iwifi_pci_scrub(payload, sizeof(payload));
	if (result != 0)
		return result;

	/* Succeeded: power save is off. */
	return 0;
}

/* Removes every tuple still reachable by firmware before station teardown. */
static int
iwifi_pci_keys_remove_all(
	struct iwifi_pci_controller *controller,
	uint64_t deadline_ticks)
{
	uint8_t command[INTEL_WIFI_KEY_COMMAND_SIZE];
	uint8_t index;
	uint64_t generation;
	size_t length;
	int encode_result;
	int result;

	/* Nothing to remove without a key state. */
	if (controller == NULL || !controller->keys_initialized)
		return 0;
	result = 0;

	/* Removes each group key the firmware may hold. */
	for (index = 0U; index < INTEL_WIFI_KEY_INDEX_LIMIT && result == 0;
	     index++) {
		/* Takes the active key, else a programmed staged one. */
		generation = controller->keys.active_group[index];
		if (generation == 0U &&
		    controller->staged_group_key[index].valid &&
		    controller->staged_group_key[index].programmed) {
			generation = controller->staged_group_key[index]
					     .request.key_generation;
		}

		/* Else takes a retired key still to be removed. */
		if (generation == 0U &&
		    controller->retired_group_key_remove[index]) {
			generation =
				controller->retired_group_key_generation[index];
		}

		/* Encodes and sends the removal. */
		if (generation != 0U) {
			kern_memset(command, 0, sizeof(command));

			/* Sends a removal that encoded. */
			encode_result = iwifi_pci_key_remove_encode(
				controller, generation,
				INTEL_WIFI_KEY_GROUP_KEY, index, command,
				&length);
			result = iwifi_pci_key_result_errno(encode_result);
			if (result == 0) {
				result = iwifi_pci_key_command(
					controller, command, length,
					deadline_ticks);
			}

			/* Clears the encoded removal. */
			drv_intel_wifi_key_command_scrub(command);
		}
	}

	/* Removes the pairwise key the firmware may hold. */
	if (result == 0) {
		/* Takes the active key, else a programmed staged one. */
		generation = controller->keys.active_pairwise;
		if (generation == 0U &&
		    controller->staged_pairwise_key.valid &&
		    controller->staged_pairwise_key.programmed) {
			generation = controller->staged_pairwise_key.request
					     .key_generation;
		}

		/* Encodes and sends the removal. */
		if (generation != 0U) {
			kern_memset(command, 0, sizeof(command));

			/* The transmit path no longer takes the key. */
			if (generation == controller->tx_key_generation)
				iwifi_pci_tx_key_clear(controller);

			/* Sends a removal that encoded. */
			encode_result = iwifi_pci_key_remove_encode(
				controller, generation,
				INTEL_WIFI_KEY_PAIRWISE, 0U, command,
				&length);
			result = iwifi_pci_key_result_errno(encode_result);
			if (result == 0) {
				result = iwifi_pci_key_command(
					controller, command, length,
					deadline_ticks);
			}

			/* Clears the encoded removal. */
			drv_intel_wifi_key_command_scrub(command);
		}
	}

	/* Reports the failure. */
	if (result != 0)
		return result;

	/* Succeeded: the firmware holds no key. */
	return 0;
}

/*
 * Issues one exact key command of length bytes; caller scrubs its payload.
 *
 * The API 89 image's key command may be answered with one word that is not
 * read.  The older images' station key command is answered with one status
 * word, and anything but success is a failure.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * sta.c (iwl_mvm_send_sta_key: the status of the older images' answer).
 */
static int
iwifi_pci_key_command(
	struct iwifi_pci_controller *controller,
	const uint8_t *payload,
	size_t length,
	uint64_t deadline_ticks)
{
	struct intel_wifi_command_request request;
	uint8_t response[4U];
	uint32_t status;
	size_t response_length;
	int legacy;
	int result;

	/* Refuses missing arguments. */
	if (controller == NULL || payload == NULL)
		return EINVAL;
	legacy = iwifi_pci_key_legacy(controller);

	/* Describes the key command. */
	kern_memset(&request, 0, sizeof(request));
	if (legacy) {
		/* The older images' station key command, in the classic group. */
		request.command.group = INTEL_WIFI_ASSOC_FAMILY_CLASSIC;
		request.command.opcode = INTEL_WIFI_KEY_LEGACY_OPCODE;
		request.command.version = 0U;
		request.payload = payload;
		request.payload_length = length;
		request.response_version = 0U;
		request.minimum_response_length = sizeof(response);
		request.maximum_response_length = sizeof(response);
	} else {
		request.command.group = INTEL_WIFI_KEY_FAMILY;
		request.command.opcode = INTEL_WIFI_KEY_OPCODE;

		/*
		 * SEC_KEY layout is v1 in the command table; API89 wide headers
		 * use v0.
		 */
		request.command.version = INTEL_WIFI_KEY_WIRE_VERSION;
		request.payload = payload;
		request.payload_length = INTEL_WIFI_KEY_COMMAND_SIZE;
		request.response_version = INTEL_WIFI_KEY_RESPONSE_VERSION;
		request.minimum_response_length = 0U;
		request.maximum_response_length = sizeof(response);
	}

	/* Sends the command and keeps the status of an older image's answer. */
	kern_memset(response, 0, sizeof(response));
	response_length = 0U;
	result = iwifi_pci_direct_command(controller, &request, deadline_ticks,
					  response, sizeof(response),
					  &response_length, NULL, NULL);
	status = iwifi_pci_get_le32(response);
	iwifi_pci_scrub(response, sizeof(response));
	if (result != 0)
		return result;

	/* Refuses an older image's answer that is not a success. */
	if (legacy && status != INTEL_WIFI_KEY_LEGACY_SUCCESS) {
		kern_logf("intel-wifi: key command refused status=%08x\n",
			   (unsigned)status);
		return EIO;
	}

	/* Succeeded: the firmware accepted the command. */
	return 0;
}

/*
 * Reports whether the device takes the older images' key command: 1 for a
 * two-image device, 0 for the API 89 image.
 */
static int
iwifi_pci_key_legacy(
	const struct iwifi_pci_controller *controller)
{
	/* The two-image devices run the older images. */
	if (controller->model->boot_flow == INTEL_WIFI_BOOT_SPLIT)
		return 1;
	return 0;
}

/*
 * Encodes the command that installs a key, for the access point's station
 * of the older images, and reports its length.
 */
static int
iwifi_pci_key_add_encode(
	const struct iwifi_pci_controller *controller,
	const struct intel_wifi_key_request *request,
	uint8_t command[INTEL_WIFI_KEY_COMMAND_SIZE],
	size_t *length)
{
	int result;

	/* The older images' station key command. */
	if (iwifi_pci_key_legacy(controller)) {
		result = drv_intel_wifi_key_legacy_add_encode(
			request, IWIFI_PEER_SLOT, command, length);
		return result;
	}

	/* The API 89 image's key command. */
	*length = INTEL_WIFI_KEY_COMMAND_SIZE;
	result = drv_intel_wifi_key_add_encode(request, command);
	return result;
}

/*
 * Encodes the command that removes a key of the connection, for the access
 * point's station of the older images, and reports its length.
 */
static int
iwifi_pci_key_remove_encode(
	const struct iwifi_pci_controller *controller,
	uint64_t key_generation,
	enum intel_wifi_key_kind kind,
	uint8_t key_index,
	uint8_t command[INTEL_WIFI_KEY_COMMAND_SIZE],
	size_t *length)
{
	int result;

	/* The older images' station key command. */
	if (iwifi_pci_key_legacy(controller)) {
		result = drv_intel_wifi_key_legacy_remove_encode(
			kind, key_index, IWIFI_PEER_SLOT, command, length);
		return result;
	}

	/* The API 89 image's key command. */
	*length = INTEL_WIFI_KEY_COMMAND_SIZE;
	result = drv_intel_wifi_key_remove_encode(
		controller->connection_generation, key_generation, kind,
		key_index, command);
	return result;
}

/* Erases the pairwise key the transmit path of an older image keeps. */
static void
iwifi_pci_tx_key_clear(
	struct iwifi_pci_controller *controller)
{
	/* Clears the key bytes and forgets its generation. */
	iwifi_pci_scrub(controller->tx_key, sizeof(controller->tx_key));
	controller->tx_key_generation = 0U;
}

/* Retains one replacement secret only until its checked activation barrier. */
static int
iwifi_pci_staged_key_store(
	struct iwifi_pci_staged_key *staged,
	const struct intel_wifi_key_request *request)
{
	int same;

	/* Refuses missing arguments. */
	if (staged == NULL || request == NULL)
		return EINVAL;

	/* A staged slot accepts only the same key again. */
	if (staged->valid) {
		/* Refuses another key. */
		if (staged->request.connection_generation !=
			    request->connection_generation ||
		    staged->request.key_generation != request->key_generation ||
		    staged->request.receive_packet_number !=
			    request->receive_packet_number ||
		    staged->request.kind != request->kind ||
		    staged->request.key_index != request->key_index) {
			return EBUSY;
		}

		/* A programmed key's bytes are erased; its fields match. */
		if (staged->programmed)
			return 0;

		/* Refuses other key bytes. */
		same = kern_memcmp(staged->request.key, request->key,
				   INTEL_WIFI_KEY_BYTES);
		if (same != 0)
			return EBUSY;

		/* Succeeded: the same key is already staged. */
		return 0;
	}

	/* Succeeded: stages the key. */
	staged->request = *request;
	staged->valid = 1U;
	staged->programmed = 0U;
	return 0;
}

/* Marks the key hardware-owned before crossing the uncertain command edge. */
static int
iwifi_pci_staged_key_program(
	struct iwifi_pci_controller *controller,
	struct iwifi_pci_staged_key *staged,
	uint64_t deadline_ticks)
{
	uint8_t command[INTEL_WIFI_KEY_COMMAND_SIZE];
	size_t length;
	int encode_result;
	int result;

	/* Refuses missing arguments and an empty slot. */
	if (controller == NULL || staged == NULL || !staged->valid)
		return EINVAL;

	/* A programmed key needs nothing more. */
	if (staged->programmed)
		return 0;
	kern_memset(command, 0, sizeof(command));

	/* Encodes the addition and sends it. */
	encode_result = iwifi_pci_key_add_encode(controller, &staged->request,
						 command, &length);
	result = iwifi_pci_key_result_errno(encode_result);
	if (result == 0) {
		staged->programmed = 1U;
		result = iwifi_pci_key_command(controller, command, length,
					       deadline_ticks);

		/*
		 * An older image's transmit path keeps the pairwise key the
		 * firmware now holds, for the transmit commands.
		 */
		if (result == 0 &&
		    iwifi_pci_key_legacy(controller) &&
		    staged->request.kind == INTEL_WIFI_KEY_PAIRWISE) {
			kern_memcpy(controller->tx_key, staged->request.key,
				    sizeof(controller->tx_key));
			controller->tx_key_generation =
				staged->request.key_generation;
		}

		/*
		 * Once ADD crossed the command transport boundary it is not
		 * retryable: a timeout cannot prove whether firmware installed
		 * it. Erase the controller-owned plaintext even if the
		 * subsequent global fail-closed reset also fails and leaves
		 * this object quarantined.
		 */
		iwifi_pci_scrub(staged->request.key,
				sizeof(staged->request.key));
	}

	/* Clears the encoded command. */
	drv_intel_wifi_key_command_scrub(command);
	if (result != 0)
		return result;

	/* Succeeded: the firmware holds the key. */
	return 0;
}

/* Clears one staging slot, key bytes included. */
static void
iwifi_pci_staged_key_clear(
	struct iwifi_pci_staged_key *staged)
{
	/* Clears a slot that exists. */
	if (staged != NULL)
		iwifi_pci_scrub(staged, sizeof(*staged));
}

/* Reports whether any key is active: 1 when one is, 0 when none is. */
static int
iwifi_pci_keys_have_active(
	const struct iwifi_pci_controller *controller)
{
	uint8_t index;

	/* No key is active without a key state. */
	if (controller == NULL || !controller->keys_initialized)
		return 0;

	/* The pairwise key is active. */
	if (controller->keys.active_pairwise != 0U)
		return 1;

	/* Looks for an active group key. */
	for (index = 0U; index < INTEL_WIFI_KEY_INDEX_LIMIT; index++) {
		/* A group key is active. */
		if (controller->keys.active_group[index] != 0U)
			return 1;
	}

	/* No key is active. */
	return 0;
}

/*
 * Reports whether a key request names the connection's addresses: the BSSID
 * for a pairwise key, the broadcast address for a group key.  1 when it does,
 * 0 when not.
 */
static int
iwifi_pci_key_request_address_valid(
	const struct iwifi_pci_controller *controller,
	const struct wlan_radio_key_request *request)
{
	static const uint8_t broadcast[6] = {0xffU, 0xffU, 0xffU,
					     0xffU, 0xffU, 0xffU};
	int same;

	/* Rejects missing arguments and a connection without a BSS. */
	if (controller == NULL ||
	    request == NULL ||
	    !controller->selected_bss_valid) {
		return 0;
	}

	/* A pairwise key is at index 0 and names the BSSID. */
	if (request->kind == WLAN_RADIO_KEY_PAIRWISE) {
		/* Rejects any other index. */
		if (request->key_index != 0U)
			return 0;

		/* Rejects any other address. */
		same = kern_memcmp(request->address,
				   controller->selected_metadata.bssid, 6U);
		if (same != 0)
			return 0;

		/* The addresses match. */
		return 1;
	}

	/* Rejects any other kind. */
	if (request->kind != WLAN_RADIO_KEY_GROUP)
		return 0;

	/* A group key names the broadcast address. */
	same = kern_memcmp(request->address, broadcast, sizeof(broadcast));
	if (same != 0)
		return 0;

	/* The addresses match. */
	return 1;
}

/* An uncertain key command is recoverable only after a global DMA reset. */
static int
iwifi_pci_key_fail_closed(
	struct iwifi_pci_controller *controller,
	int error)
{
	int stop_error;

	/* Without a controller, reports the error, or EIO for none. */
	if (controller == NULL) {
		/* Reports the error. */
		if (error != 0)
			return error;

		/* Reports a failure without a reason. */
		return EIO;
	}

	/* Logs the failure and stops the session. */
	kern_logf("intel-wifi: fail-closed key/association path error=%d "
		   "phase=%u step=%u resources=%08x\n",
		   error, controller->association.phase,
		   controller->association.step,
		   controller->association.resources);
	stop_error = iwifi_pci_session_stop(controller);

	/* The independent owner can retry after this radio callback returns. */
	if (stop_error != 0) {
		controller->quarantined = 1U;
		iwifi_pci_stop_defer_locked(controller, stop_error);
	} else {
		controller->quarantined = 0U;
	}

	/*
	 * The device is still up: as after a poll recovery, the retirement
	 * thread starts the epoch again, after the deferred stop when one is
	 * owed and within the same bound on restarts.  Without it, scans and
	 * joins fail with ENETDOWN until the user cycles the interface.
	 */
	iwifi_pci_reopen_request_locked(controller);

	/* Reports the unproven stop; no resource absence is claimed. */
	if (stop_error != 0)
		return stop_error;

	/* Reports the error, or EIO for none, after a proven stop. */
	if (error != 0)
		return error;

	/* Reports a failure without a reason. */
	return EIO;
}

/*
 * Reports whether the device's transmit rings are watched by the time they
 * stand still (the second-generation rings and a two-image device's
 * transmit path) instead of by each frame's deadline: 1 when they are.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/
 * iwl-config.h (IWL_DEF_WD_TIMEOUT, 2500 ms) for the time a queue may stand
 * still.
 */
static int
iwifi_pci_tx_watched(
	const struct iwifi_pci_controller *controller)
{
	/* Both the unified second-generation flow and the two-image flow. */
	if (controller->model->boot_flow == INTEL_WIFI_BOOT_UNIFIED_GEN3 ||
	    controller->model->boot_flow == INTEL_WIFI_BOOT_SPLIT) {
		return 1;
	}

	/* The other flows keep each frame's deadline. */
	return 0;
}

/*
 * Queues one frame on a transmit ring under the caller's deadline: the
 * data ring of TID 0 for ring_index IWIFI_RING_DATA, else the ring of the
 * device's transmit path.
 */
static int
iwifi_pci_tx_submit(
	struct iwifi_pci_controller *controller,
	const struct intel_wifi_tx_request *request,
	uint64_t deadline_ticks,
	int report_completion,
	unsigned ring_index)
{
	struct intel_wifi_tx_ring_handle handle;
	uint8_t *reports;
	uint64_t *progress;
	uint64_t deadline_us;
	uint64_t now_us;
	uint64_t timeout_us;
	size_t pending;
	int ring_was_empty;
	int result;

	/* Refuses missing arguments, a flag other than 0 or 1, and no ring. */
	if (controller == NULL ||
	    request == NULL ||
	    (report_completion != 0 && report_completion != 1) ||
	    ring_index >= IWIFI_RING_COUNT ||
	    !controller->tx_ring_allocated) {
		return EINVAL;
	}

	/* Refuses the data ring while no QoS link has its queue set up. */
	if (ring_index == IWIFI_RING_DATA &&
	    (!controller->data_ring_allocated ||
	     !controller->data_ring.enabled)) {
		return ENETDOWN;
	}

	/* Converts the deadline into a timeout. */
	result = iwifi_pci_clock_us(controller, &now_us);
	if (result == 0) {
		result = iwifi_pci_command_timeout(controller, deadline_ticks,
						   now_us, &timeout_us,
						   &deadline_us);
	}

	/* Reports a failed conversion. */
	if (result != 0)
		return result;
	(void)deadline_us;
	kern_memset(&handle, 0, sizeof(handle));

	/*
	 * The caller's deadline only bounds the acceptance of the frame.  A
	 * watched ring (a second-generation ring, or a two-image device's
	 * transmit path) is watched from its last progress instead: a frame
	 * keeps the watchdog time, which runs out only after the ring has
	 * stood still that long (iwifi_pci_ring_timeout_check), and a frame
	 * queued on an empty ring is the ring's progress.
	 */
	ring_was_empty = 0;
	if (iwifi_pci_tx_watched(controller)) {
		timeout_us = IWIFI_TX_QUEUE_WATCHDOG_US;
		if (ring_index == IWIFI_RING_DATA) {
			pending = controller->data_ring.pending_count;
		} else {
			pending = drv_intel_wifi_tx_path_pending_count(
				&controller->tx_path);
		}
		if (pending == 0U)
			ring_was_empty = 1;
	}

	/*
	 * Queues the frame on the ring.  The data ring keeps its last slots
	 * from a frame whose sender sends it again: a refusal leaves the ring
	 * as it was and costs that sender only time.
	 */
	if (ring_index == IWIFI_RING_DATA) {
		result = drv_intel_wifi_tx_ring_admit(&controller->data_ring,
						      request->yield != 0U);
		if (result == INTEL_WIFI_TX_RING_OK) {
			result = drv_intel_wifi_tx_ring_submit(
				&controller->data_ring, request, now_us,
				timeout_us, &handle);
		}
	} else {
		result = drv_intel_wifi_tx_path_submit(&controller->tx_path,
						       request, now_us,
						       timeout_us, &handle);
	}

	/* A failure that poisons the ring starts recovery. */
	if (result != INTEL_WIFI_TX_RING_OK) {
		/* Starts recovery for a ring that needs a reset. */
		if (result == INTEL_WIFI_TX_RING_KICK_FAILED ||
		    result == INTEL_WIFI_TX_RING_POISONED ||
		    result == INTEL_WIFI_TX_RING_BARRIER_REQUIRED) {
			iwifi_pci_recovery_latch_locked(controller, EIO);
		}

		/* Reports the failure. */
		result = iwifi_pci_tx_ring_result_errno(result);
		return result;
	}

	/* Starts the watchdog of a ring that was empty. */
	progress = iwifi_pci_ring_progress(controller, ring_index);
	if (ring_was_empty)
		*progress = now_us;

	/* Records whether the frame's completion is reported, and counts it. */
	reports = iwifi_pci_ring_reports(controller, ring_index);
	if (report_completion != 0) {
		reports[handle.index] = 1U;
		controller->counts.tx_accepted++;
	} else {
		reports[handle.index] = 0U;
	}

	/* Succeeded: the frame is queued. */
	return 0;
}

/* Reports where a ring keeps whether each slot's completion is reported. */
static uint8_t *
iwifi_pci_ring_reports(
	struct iwifi_pci_controller *controller,
	unsigned ring_index)
{
	/* The data ring keeps its own flags. */
	if (ring_index == IWIFI_RING_DATA)
		return controller->data_report_completion;

	/* The ring of the transmit path. */
	return controller->tx_report_completion;
}

/* Reports where a ring keeps the time it last advanced. */
static uint64_t *
iwifi_pci_ring_progress(
	struct iwifi_pci_controller *controller,
	unsigned ring_index)
{
	/* The data ring keeps its own time. */
	if (ring_index == IWIFI_RING_DATA)
		return &controller->data_progress_us;

	/* The ring of the transmit path. */
	return &controller->tx_progress_us;
}

/*
 * Reports whether the data ring holds no frame and runs no firmware queue:
 * 1 when it is idle (or does not exist), 0 when not.
 */
static int
iwifi_pci_data_ring_idle(
	const struct iwifi_pci_controller *controller)
{
	/* A controller without the ring has nothing in it. */
	if (!controller->data_ring_allocated)
		return 1;

	/* A ring the firmware still runs, or that holds frames, is busy. */
	if (controller->data_ring.enabled ||
	    controller->data_ring.pending_count != 0U) {
		return 0;
	}

	/* The ring is idle. */
	return 1;
}

/*
 * Reports one retired frame of a ring to the common layer when its
 * completion was asked for: acknowledged for a sent frame, EIO for one the
 * firmware could not send (result INTEL_WIFI_TX_RING_TX_FAILED).
 */
static int
iwifi_pci_tx_report(
	struct iwifi_pci_controller *controller,
	unsigned ring_index,
	const struct intel_wifi_tx_ring_retired *retired,
	int result)
{
	struct wlan_station *station;
	uint8_t *reports;
	unsigned report_completion;
	int acknowledged;
	int status;
	int report_result;

	/* Takes the frame's reporting flag. */
	reports = iwifi_pci_ring_reports(controller, ring_index);
	report_completion = reports[retired->handle.index];
	reports[retired->handle.index] = 0U;
	station = NULL;

	/* A frame without reporting is retired. */
	if (!report_completion)
		return 0;
	controller->counts.tx_completed++;

	/* Logs a failed transmission. */
	if (result == INTEL_WIFI_TX_RING_TX_FAILED) {
		kern_logf("intel-wifi: TX failed generation=%u cookie=%u "
			   "acknowledged=%u failure=%u/%u\n",
			   (unsigned)retired->handle.connection_generation,
			   (unsigned)retired->handle.cookie,
			   retired->acknowledged, retired->rts_retries,
			   retired->frame_retries);
	}

	/* A station that is gone takes no report. */
	report_result = iwifi_pci_operation_enter_locked(controller, &station);
	if (report_result == ENODEV)
		return 0;

	/* Refuses an operation that could not be entered. */
	if (report_result != 0)
		return EIO;

	/* Reports a sent frame as acknowledged, a failed one as EIO. */
	if (result == INTEL_WIFI_TX_RING_OK) {
		acknowledged = 1;
		status = 0;
	} else {
		acknowledged = 0;
		status = EIO;
	}

	/*
	 * Completion can advance WPA and synchronously enter another radio op.
	 */
	mutex_unlock(&controller->lifecycle_lock);

	/* Reports the completion. */
	report_result = wlan_station_report_tx_complete(
		station, retired->handle.connection_generation,
		retired->handle.cookie, acknowledged, status);
	mutex_lock(&controller->lifecycle_lock);

	iwifi_pci_operation_leave_locked(controller);

	/* A stale report or a station that left is not a failure. */
	if (report_result != 0 &&
	    report_result != ESTALE &&
	    report_result != ENODEV) {
		return EIO;
	}

	/* Succeeded: the completion is reported. */
	return 0;
}

/*
 * Retires every frame of a second-generation ring before a 16-bit queue
 * position and reports them; *count says how many.  The frames the ring
 * retires are the ones the firmware is done with: a frame whose TX response
 * kept a failure is reported as failed, every other as sent.  A position
 * that is not one in flight retires nothing.
 *
 * The caller passes the hardware and connection generations it read from
 * the ring before it first released the lifecycle lock.  Reporting a frame
 * releases the lock, and the ring may be reset and set up again for another
 * connection meanwhile; the loop stops as soon as the ring is not the one
 * the position was named for.
 */
static int
iwifi_pci_ring_retire_before(
	struct iwifi_pci_controller *controller,
	unsigned ring_index,
	uint16_t position,
	uint32_t hardware_generation,
	uint64_t connection_generation,
	unsigned *count)
{
	struct intel_wifi_tx_ring_retired retired;
	struct intel_wifi_frame_ring *ring;
	uint64_t now_us;
	unsigned retired_count;
	int clock_result;
	int report_error;
	int result;

	/* Takes the ring. */
	if (ring_index == IWIFI_RING_DATA)
		ring = &controller->data_ring;
	else
		ring = &controller->frame_ring;

	/* Starts the count of retired frames. */
	retired_count = 0U;
	*count = 0U;

	/* Retires nothing in a ring that is not the one the position names. */
	if (!ring->enabled ||
	    ring->hardware_generation != hardware_generation ||
	    ring->connection_generation != connection_generation) {
		return 0;
	}

	/*
	 * Retires the frames one at a time, oldest first, until the position;
	 * a ring holds at most INTEL_WIFI_TX_RING_INFLIGHT_LIMIT of them.
	 */
	for (;;) {
		/* Retires the oldest frame when the position has passed it. */
		kern_memset(&retired, 0, sizeof(retired));
		result = drv_intel_wifi_tx_ring_retire_before(ring, position,
							      &retired);
		if (result != INTEL_WIFI_TX_RING_OK &&
		    result != INTEL_WIFI_TX_RING_TX_FAILED) {
			break;
		}
		retired_count++;

		/* Reports it; a failed report fails the dispatch. */
		report_error = iwifi_pci_tx_report(controller, ring_index,
						   &retired, result);
		if (report_error != 0) {
			*count = retired_count;
			return report_error;
		}

		/*
		 * Stops when the report let the ring be reset or set up for
		 * another connection: the position is not its position.
		 */
		if (!ring->enabled ||
		    ring->hardware_generation != hardware_generation ||
		    ring->connection_generation != connection_generation) {
			result = INTEL_WIFI_TX_RING_NOT_READY;
			break;
		}

		/* Stops a loop the ring's limit cannot explain. */
		if (retired_count > INTEL_WIFI_TX_RING_INFLIGHT_LIMIT)
			return EIO;
	}

	/* A retired frame is the ring's progress. */
	if (retired_count != 0U) {
		clock_result = iwifi_pci_clock_us(controller, &now_us);
		if (clock_result == 0)
			*iwifi_pci_ring_progress(controller, ring_index) = now_us;
	}

	/* Hands the count back. */
	*count = retired_count;

	/* Nothing before the position, or a position not in flight, is no failure. */
	if (result == INTEL_WIFI_TX_RING_PENDING ||
	    result == INTEL_WIFI_TX_RING_STALE ||
	    result == INTEL_WIFI_TX_RING_NOT_READY) {
		return 0;
	}

	/* Refuses any other outcome of the ring. */
	return EIO;
}

/*
 * Logs a queue position the firmware named that is not one in flight,
 * without changing the ring.
 *
 * A position behind the oldest frame is a repeat or an old notice; one
 * beyond the newest frame disagrees with what the driver queued.  Either
 * way the ring retires nothing for it, and the line is written at most once
 * a second.  source says where the position came from.
 */
static void
iwifi_pci_position_check(
	struct iwifi_pci_controller *controller,
	unsigned ring_index,
	const char *source,
	uint16_t position)
{
	struct intel_wifi_frame_ring *ring;
	uint64_t now_ticks;
	uint16_t distance;
	const char *side;

	/* Takes the ring. */
	if (ring_index == IWIFI_RING_DATA)
		ring = &controller->data_ring;
	else
		ring = &controller->frame_ring;

	/* A position in flight needs no log. */
	distance = (uint16_t)(position - ring->read_sequence);
	if (distance <= ring->pending_count)
		return;

	/* Writes the line at most once a second. */
	now_ticks = clock_ticks();
	if (now_ticks < controller->tx_position_log_ticks)
		return;
	controller->tx_position_log_ticks =
		now_ticks + kern_ms_to_ticks(IWIFI_TX_POSITION_LOG_INTERVAL_MS);

	/* Says on which side of the frames in flight the position lies. */
	if (distance >= IWIFI_TX_POSITION_BEHIND_MIN)
		side = "behind";
	else
		side = "ahead";
	kern_logf("intel-wifi: TX position refused source=%s ring=%u "
		  "position=%u oldest=%u pending=%u (%s)\n",
		  source, ring_index, (unsigned)position,
		  (unsigned)ring->read_sequence, (unsigned)ring->pending_count,
		  side);
}

/*
 * Retires an exact TX response before publishing its common completion.
 *
 * On a second-generation device the response's queue picks the ring.  The
 * response carries a queue position, the one before which the firmware is
 * done with every frame; the ring retires only up to that position.  The
 * frame the response names keeps its outcome in the ring until a position
 * passes it, which a response that precedes its own position leaves for a
 * later response or a block-ack notice.
 */
static int
iwifi_pci_tx_dispatch(
	struct iwifi_pci_controller *controller,
	const struct intel_wifi_protocol_message *message)
{
	struct intel_wifi_tx_ring_retired retired;
	struct intel_wifi_protocol_message tx_message;
	struct intel_wifi_tx_legacy_response response;
	struct intel_wifi_frame_ring *ring;
	uint64_t connection_generation;
	uint64_t statistics_generation;
	uint64_t now_us;
	uint64_t now_ticks;
	uint32_t hardware_generation;
	uint16_t next_position;
	uint16_t response_queue;
	unsigned ring_index;
	unsigned count;
	int clock_result;
	int statistics;
	int result;

	/* Refuses missing arguments. */
	if (controller == NULL || message == NULL)
		return EINVAL;

	/* Nothing to retire without a ring. */
	if (!controller->tx_ring_allocated)
		return 0;
	kern_memset(&retired, 0, sizeof(retired));
	tx_message = *message;
	tx_message.queue &= 0x7fU;

	/*
	 * Reads what a two-image device's response says of the rate before the
	 * frame is reported: reporting releases the lifecycle lock and the
	 * message may not outlive it.  A response that does not decode is not
	 * counted.
	 */
	statistics = 0;
	statistics_generation = 0U;
	kern_memset(&response, 0, sizeof(response));
	if (controller->model->boot_flow == INTEL_WIFI_BOOT_SPLIT &&
	    controller->hostrate_running) {
		result = drv_intel_wifi_tx_legacy_response_decode(&tx_message,
								  &response);
		if (result == INTEL_WIFI_TX_OK || result == INTEL_WIFI_TX_FAILED) {
			statistics = 1;
			statistics_generation = controller->connection_generation;
		}
	}

	/*
	 * Picks the ring by the queue the response names (the 16-bit word at
	 * byte 36 of the transmit response, intel-wifi-tx.c).
	 */
	ring_index = IWIFI_RING_MANAGEMENT;
	if (controller->data_ring_allocated &&
	    controller->data_ring.enabled &&
	    message->payload != NULL &&
	    message->payload_length >= 38U) {
		response_queue = (uint16_t)((uint16_t)message->payload[36U] |
					    ((uint16_t)message->payload[37U] << 8));
		if (response_queue == controller->data_ring.queue)
			ring_index = IWIFI_RING_DATA;
	}

	/*
	 * Remembers which connection of the ring the response belongs to,
	 * before the lock is released for the first time.
	 */
	if (ring_index == IWIFI_RING_DATA)
		ring = &controller->data_ring;
	else
		ring = &controller->frame_ring;
	hardware_generation = ring->hardware_generation;
	connection_generation = ring->connection_generation;

	/* Takes the response into the ring. */
	if (ring_index == IWIFI_RING_DATA) {
		result = drv_intel_wifi_tx_ring_complete(&controller->data_ring,
							 &tx_message, &retired);
	} else {
		result = drv_intel_wifi_tx_path_complete(&controller->tx_path,
							 &tx_message, &retired);
	}

	/*
	 * A second-generation ring that retired no frame for the response
	 * has nothing to report; what it kept or refused is logged.
	 */
	if (controller->model->boot_flow == INTEL_WIFI_BOOT_UNIFIED_GEN3) {
		/*
		 * The response names a frame in flight that its position has
		 * not passed; the ring kept its outcome.
		 */
		if (result == INTEL_WIFI_TX_RING_OUT_OF_ORDER) {
			now_ticks = clock_ticks();
			if (now_ticks >= controller->tx_early_response_log_ticks &&
			    message->payload != NULL &&
			    message->payload_length >= 46U) {
				controller->tx_early_response_log_ticks =
					now_ticks +
					kern_ms_to_ticks(IWIFI_TX_POSITION_LOG_INTERVAL_MS);
				next_position = (uint16_t)((uint16_t)message->payload[44U] |
							   ((uint16_t)message->payload[45U] << 8));
				kern_logf("intel-wifi: TX response before its position "
					  "ring=%u slot=%u oldest=%u pending=%u "
					  "position=%u acknowledged=%u\n",
					  ring_index, (unsigned)tx_message.index,
					  (unsigned)ring->read_sequence,
					  (unsigned)ring->pending_count,
					  (unsigned)next_position,
					  (unsigned)ring->slot[tx_message.index].outcome_acknowledged);
			}
			return 0;
		}

		/* The position is the oldest frame; nothing is retired. */
		if (result == INTEL_WIFI_TX_RING_PENDING)
			return 0;

		/*
		 * The ring refused the position as not in flight.  A response
		 * of another queue was refused by the decoder instead, and its
		 * position is not this ring's.
		 */
		if (result == INTEL_WIFI_TX_RING_STALE) {
			if (message->payload != NULL &&
			    message->payload_length >= 46U) {
				response_queue = (uint16_t)((uint16_t)message->payload[36U] |
							    ((uint16_t)message->payload[37U] << 8));
				next_position = (uint16_t)((uint16_t)message->payload[44U] |
							   ((uint16_t)message->payload[45U] << 8));
				if (response_queue == ring->queue) {
					iwifi_pci_position_check(controller,
								 ring_index,
								 "response",
								 next_position);
				}
			}
			return 0;
		}
	}

	/* Ignores a repeated, stale or early response. */
	if (result == INTEL_WIFI_TX_RING_DUPLICATE ||
	    result == INTEL_WIFI_TX_RING_STALE ||
	    result == INTEL_WIFI_TX_RING_NOT_READY) {
		return 0;
	}

	/* Refuses any other failure than a failed transmission, and logs it. */
	if (result != INTEL_WIFI_TX_RING_OK &&
	    result != INTEL_WIFI_TX_RING_TX_FAILED) {
		kern_logf("intel-wifi: TX response refused result=%d ring=%u "
			  "index=%u length=%u\n",
			  result, ring_index, (unsigned)tx_message.index,
			  (unsigned)message->payload_length);
		return EIO;
	}

	/*
	 * A retired frame is the ring's progress; a clock that cannot be read
	 * leaves the watchdog where it was.
	 */
	clock_result = iwifi_pci_clock_us(controller, &now_us);
	if (clock_result == 0)
		*iwifi_pci_ring_progress(controller, ring_index) = now_us;

	/* Reports the frame. */
	result = iwifi_pci_tx_report(controller, ring_index, &retired, result);
	if (result != 0)
		return result;

	/*
	 * Counts the frame for the host's rate control when the connection and
	 * the rate control are still the ones the response was read for.  A
	 * response of an older table, or of a frame that did not go from the
	 * table, tells nothing of the rates and is not counted.
	 */
	if (statistics &&
	    controller->hostrate_running &&
	    controller->connection_generation == statistics_generation &&
	    response.queue == INTEL_WIFI_GEN1_AGGREGATE_QUEUE &&
	    response.rate_index_invalid == 0U) {
		(void)drv_intel_wifi_ratectl_frame_result(
			&controller->ratectl, response.table_color,
			response.initial_rate, response.frame_retries,
			response.acknowledged);
	}

	/* Advances the rate control with the clock read above. */
	if (statistics && clock_result == 0)
		iwifi_pci_hostrate_poll(controller, now_us / 1000U);

	/*
	 * A second-generation response also retires the frames up to the
	 * queue position it names (the low 16 bits of the word at byte 44 of
	 * the transmit response, intel-wifi-tx.c): the firmware is done with
	 * them.  The ring checks that the position lies in flight; a position
	 * short of the next frame retires nothing.
	 */
	if (controller->model->boot_flow == INTEL_WIFI_BOOT_UNIFIED_GEN3 &&
	    message->payload != NULL &&
	    message->payload_length >= 46U) {
		next_position = (uint16_t)((uint16_t)message->payload[44U] |
					   ((uint16_t)message->payload[45U] << 8));
		result = iwifi_pci_ring_retire_before(controller, ring_index,
						      next_position,
						      hardware_generation,
						      connection_generation,
						      &count);
		if (result != 0)
			return result;
	}

	/* Succeeded: the completion is reported. */
	return 0;
}

/*
 * Retires the frames a block-ack notice of the firmware names.
 *
 * The firmware sends the frames of TID 0 in aggregates on its own, and
 * those frames get no TX response: the notice names, for each queue it
 * concerns, the position before which every frame is done.  Each frame is
 * reported as sent unless a TX response kept a failure for it; the firmware
 * kept its retries.  A position that is not one in flight retires nothing.
 * A notice that does not decode, or that names a queue of no ring of the
 * connection, is dropped and logged at most once a second; the ring then
 * advances with the next response or notice, or its watchdog.
 */
static int
iwifi_pci_blockack_dispatch(
	struct iwifi_pci_controller *controller,
	const struct intel_wifi_protocol_message *message)
{
	struct intel_wifi_blockack_retire retire[IWIFI_BLOCKACK_RETIRE_MAX];
	struct intel_wifi_blockack_notice notice;
	uint64_t connection_generation[IWIFI_RING_COUNT];
	uint64_t now_ticks;
	uint32_t hardware_generation[IWIFI_RING_COUNT];
	unsigned ring_index;
	unsigned count;
	unsigned entry;
	int known;
	int decoded;
	int result;

	/* Nothing to retire without a ring. */
	if (!controller->tx_ring_allocated)
		return 0;

	/*
	 * Remembers which connection each ring belongs to, before the lock
	 * is released for the first time.
	 */
	hardware_generation[IWIFI_RING_MANAGEMENT] =
		controller->frame_ring.hardware_generation;
	connection_generation[IWIFI_RING_MANAGEMENT] =
		controller->frame_ring.connection_generation;
	hardware_generation[IWIFI_RING_DATA] =
		controller->data_ring.hardware_generation;
	connection_generation[IWIFI_RING_DATA] =
		controller->data_ring.connection_generation;

	/* Decodes the notice and its queue entries. */
	kern_memset(&notice, 0, sizeof(notice));
	kern_memset(retire, 0, sizeof(retire));
	decoded = drv_intel_wifi_blockack_notice_decode(message, &notice,
							 retire,
							 IWIFI_BLOCKACK_RETIRE_MAX);

	/*
	 * Logs the shape of the connection's first notice: its length must
	 * hold the fixed part and every queue entry it announces.
	 */
	controller->counts.notice_count++;
	if (!controller->blockack_notice_logged) {
		controller->blockack_notice_logged = 1U;
		kern_logf_debug(KERN_LOG_CLASS_NET,
			"intel-wifi: first block-ack notice length=%u "
			"entries=%u peers=%u sent=%u acknowledged=%u "
			"decode=%d\n",
			(unsigned)message->payload_length,
			(unsigned)notice.entry_count,
			(unsigned)notice.peer_tid_count,
			(unsigned)notice.sent, (unsigned)notice.acknowledged,
			decoded);
	}

	/* Retires each entry's ring up to its position. */
	known = 1;
	if (decoded == INTEL_WIFI_BLOCKACK_OK) {
		for (entry = 0U; entry < notice.entry_count; entry++) {
			/* Picks the ring of the entry's queue. */
			if (controller->frame_ring.enabled &&
			    retire[entry].queue == controller->frame_ring.queue) {
				ring_index = IWIFI_RING_MANAGEMENT;
			} else if (controller->data_ring_allocated &&
				   controller->data_ring.enabled &&
				   retire[entry].queue ==
					   controller->data_ring.queue) {
				ring_index = IWIFI_RING_DATA;
			} else {
				known = 0;
				continue;
			}

			/* Logs a position that is not one in flight. */
			iwifi_pci_position_check(controller, ring_index,
						 "notice", retire[entry].index);

			/*
			 * Retires up to the position, the 16-bit queue
			 * position, which the ring counts in the same space.
			 */
			result = iwifi_pci_ring_retire_before(
				controller, ring_index, retire[entry].index,
				hardware_generation[ring_index],
				connection_generation[ring_index], &count);
			controller->counts.notice_retired += count;
			if (result != 0)
				return result;
		}
	}

	/* A notice that is understood entirely needs no log. */
	if (decoded == INTEL_WIFI_BLOCKACK_OK && known)
		return 0;
	controller->counts.notice_dropped++;

	/* Logs a dropped notice or entry at most once a second. */
	now_ticks = clock_ticks();
	if (now_ticks >= controller->blockack_log_ticks) {
		controller->blockack_log_ticks =
			now_ticks +
			kern_ms_to_ticks(IWIFI_BLOCKACK_LOG_INTERVAL_MS);
		kern_logf("intel-wifi: block-ack notice dropped (decode=%d "
			  "length=%u entries=%u)\n",
			  decoded, (unsigned)message->payload_length,
			  (unsigned)notice.entry_count);
	}

	/* Succeeded: what could be retired is retired. */
	return 0;
}

/*
 * Asks the firmware to open the receive block-ack session of a TID the
 * access point asked for, without waiting for the answer.
 *
 * The answer names the firmware's session; it is tied to the TID and
 * reported to the common layer when it arrives (iwifi_pci_rx_session_answer).
 * The answer's own deadline bounds the wait, as for every command sent
 * without waiting.  A TID whose previous session is still being opened or
 * closed takes no new one (EBUSY).
 */
static int
iwifi_radio_rx_ba_start(
	void *context,
	uint64_t generation,
	uint8_t tid,
	uint16_t start_sequence,
	uint16_t window,
	uint64_t deadline_ticks)
{
	struct iwifi_pci_controller *controller;
	int result;

	/* The answer's own deadline bounds the request. */
	(void)deadline_ticks;

	/* Refuses a missing controller. */
	controller = context;
	if (controller == NULL)
		return ENODEV;

	/* Refuses an unset generation, a TID, sequence or window out of range. */
	if (generation == 0U ||
	    tid >= WLAN_TID_DATA_COUNT ||
	    start_sequence >= 4096U ||
	    window == 0U ||
	    window > IWIFI_RX_SESSION_WINDOW_MAX) {
		return EINVAL;
	}
	mutex_lock(&controller->lifecycle_lock);

	/* Refuses a stopped runtime, another connection and a busy TID. */
	if (!controller->runtime_active ||
	    controller->close_pending ||
	    controller->recovery_pending ||
	    controller->recovery_running) {
		result = ENETDOWN;
	} else if (controller->connection_generation != generation) {
		result = ESTALE;
	} else if (!controller->rx_session_enabled) {
		result = EOPNOTSUPP;
	} else if (controller->rx_session[tid].state !=
		   IWIFI_RX_SESSION_IDLE) {
		result = EBUSY;
	} else {
		/* Sends the open command and waits for its answer. */
		result = iwifi_pci_rx_session_send(controller, tid, 1, 0U,
						   start_sequence, window);
		if (result == 0) {
			controller->rx_session[tid].state =
				IWIFI_RX_SESSION_OPENING;
			controller->rx_session[tid].window = window;
			controller->rx_session[tid].seen = 0U;
		}
	}

	mutex_unlock(&controller->lifecycle_lock);

	/* Reports the failure. */
	if (result != 0)
		return result;

	/* Succeeded: the answer is reported when it arrives. */
	return 0;
}

/*
 * Closes the receive block-ack session of a TID in the firmware, without
 * waiting for the answer.
 *
 * An open session is forgotten at once: its frames are handed on without
 * the reorder word from here on.  A session whose answer has not arrived
 * is closed when the answer names it.  A failure to send the close is
 * logged; the firmware then keeps the session until its connection ends.
 */
static int
iwifi_radio_rx_ba_stop(
	void *context,
	uint64_t generation,
	uint8_t tid)
{
	struct iwifi_pci_controller *controller;
	struct iwifi_pci_rx_session *entry;
	int result;

	/* Refuses a missing controller. */
	controller = context;
	if (controller == NULL)
		return ENODEV;

	/* Refuses an unset generation and a TID out of range. */
	if (generation == 0U || tid >= WLAN_TID_DATA_COUNT)
		return EINVAL;
	mutex_lock(&controller->lifecycle_lock);

	/* Refuses another connection's stop. */
	result = 0;
	entry = &controller->rx_session[tid];
	if (controller->connection_generation != generation) {
		result = ESTALE;
	} else if (entry->state == IWIFI_RX_SESSION_OPEN) {
		/* Forgets the session, then closes it in the firmware. */
		entry->state = IWIFI_RX_SESSION_IDLE;
		if (controller->runtime_active &&
		    controller->rx_session_enabled) {
			result = iwifi_pci_rx_session_send(controller, tid, 0,
							   entry->session, 0U,
							   0U);
			if (result != 0) {
				kern_logf("intel-wifi: receive block-ack close "
					  "tid=%u not sent (%d)\n",
					  (unsigned)tid, result);
				result = 0;
			}
		}
	} else if (entry->state == IWIFI_RX_SESSION_OPENING) {
		/* Closes the session once its answer names it. */
		entry->state = IWIFI_RX_SESSION_CLOSING;
	}

	mutex_unlock(&controller->lifecycle_lock);

	/* Reports the failure. */
	if (result != 0)
		return result;

	/* Succeeded: the session is gone, or goes when its answer arrives. */
	return 0;
}

/*
 * Puts the command that opens (open 1) or closes (open 0) the receive
 * session of a TID on the command ring, without waiting; the caller holds
 * the lifecycle lock.  Opening names the start sequence and the window;
 * the session number is only logged when closing.
 */
static int
iwifi_pci_rx_session_send(
	struct iwifi_pci_controller *controller,
	uint8_t tid,
	int open,
	uint8_t session,
	uint16_t start_sequence,
	uint16_t window)
{
	struct intel_wifi_command_request request;
	struct intel_wifi_cmdq_entry entry;
	uint8_t payload[INTEL_WIFI_BLOCKACK_SESSION_SIZE];
	size_t length;
	int result;

	/* The session number reaches only the log. */
	(void)session;

	/* Encodes the command for the access point's station. */
	length = 0U;
	if (open) {
		result = drv_intel_wifi_blockack_session_open_encode(
			INTEL_WIFI_ASSOC_PEER_SLOT, tid, start_sequence, window,
			payload, sizeof(payload), &length);
	} else {
		result = drv_intel_wifi_blockack_session_close_encode(
			INTEL_WIFI_ASSOC_PEER_SLOT, tid, payload, sizeof(payload),
			&length);
	}
	if (result != INTEL_WIFI_BLOCKACK_OK)
		return EINVAL;

	/*
	 * Describes the command; the open answer carries the session number
	 * (4 bytes), the close answer at most a status word.
	 */
	kern_memset(&request, 0, sizeof(request));
	request.command.group = INTEL_WIFI_BLOCKACK_SESSION_GROUP;
	request.command.opcode = INTEL_WIFI_BLOCKACK_SESSION_OPCODE;
	request.command.version = INTEL_WIFI_BLOCKACK_SESSION_LAYOUT;
	request.payload = payload;
	request.payload_length = length;
	request.response_version = 0U;
	request.minimum_response_length = 0U;
	if (open) {
		request.minimum_response_length =
			INTEL_WIFI_BLOCKACK_SESSION_ANSWER_SIZE;
	}
	request.maximum_response_length = IWIFI_CMDQ_ANSWER_MAX;

	/* Records what the answer is for. */
	kern_memset(&entry, 0, sizeof(entry));
	entry.connection_generation = controller->connection_generation;
	entry.tid = tid;
	if (open) {
		entry.kind = INTEL_WIFI_CMDQ_SESSION_OPEN;
		entry.followup = INTEL_WIFI_CMDQ_FOLLOWUP_SESSION_BOUND;
	} else {
		entry.kind = INTEL_WIFI_CMDQ_SESSION_CLOSE;
		entry.followup = INTEL_WIFI_CMDQ_FOLLOWUP_SESSION_RELEASED;
	}

	/* Sends the command without waiting. */
	result = iwifi_pci_cmdq_submit(controller, &request, &entry);
	iwifi_pci_scrub(payload, sizeof(payload));
	if (result != 0)
		return result;

	/* Succeeded: the answer is matched when it arrives. */
	return 0;
}

/*
 * Runs the followup of a receive session command's answer; the caller
 * holds the lifecycle lock and the answer is still in cmdq_answer.
 *
 * An open answer ties the session it names to the TID and reports the
 * session to the common layer, or reports the refusal.  A session stopped
 * before its answer arrived, or one whose number another TID already
 * holds, is closed again.  A refused close is only logged.  Reports EIO
 * only when the table and the answer disagree beyond repair.
 */
static int
iwifi_pci_rx_session_answer(
	struct iwifi_pci_controller *controller,
	const struct intel_wifi_cmdq_entry *answered,
	int completed,
	size_t answer_length)
{
	struct intel_wifi_protocol_message message;
	struct iwifi_pci_rx_session *entry;
	uint8_t number;
	uint8_t other;
	int decoded;
	int result;

	/* An answer of no TID is dropped. */
	if (answered->tid >= WLAN_TID_DATA_COUNT)
		return 0;
	entry = &controller->rx_session[answered->tid];

	/* A close answer only says whether the firmware took it. */
	if (answered->followup == INTEL_WIFI_CMDQ_FOLLOWUP_SESSION_RELEASED) {
		if (completed != INTEL_WIFI_COMMAND_OK) {
			kern_logf("intel-wifi: receive block-ack close tid=%u "
				  "refused (%d)\n",
				  (unsigned)answered->tid, completed);
		}
		return 0;
	}

	/* Reads the session number of an accepted open. */
	number = 0U;
	decoded = INTEL_WIFI_BLOCKACK_INVALID;
	if (completed == INTEL_WIFI_COMMAND_OK) {
		kern_memset(&message, 0, sizeof(message));
		message.group = INTEL_WIFI_BLOCKACK_SESSION_GROUP;
		message.opcode = INTEL_WIFI_BLOCKACK_SESSION_OPCODE;
		message.generation = controller->hardware_epoch;
		message.payload = controller->cmdq_answer;
		message.payload_length = answer_length;
		decoded = drv_intel_wifi_blockack_session_answer_decode(
			&message, &number);
	}

	/* A session no longer wanted is closed as soon as it is known. */
	if (entry->state != IWIFI_RX_SESSION_OPENING) {
		if (entry->state == IWIFI_RX_SESSION_CLOSING)
			entry->state = IWIFI_RX_SESSION_IDLE;
		if (decoded == INTEL_WIFI_BLOCKACK_OK) {
			result = iwifi_pci_rx_session_send(
				controller, answered->tid, 0, number, 0U, 0U);
			if (result != 0) {
				kern_logf("intel-wifi: receive block-ack close "
					  "tid=%u not sent (%d)\n",
					  (unsigned)answered->tid, result);
			}
		}
		return 0;
	}

	/* A refused open is reported as such. */
	if (decoded != INTEL_WIFI_BLOCKACK_OK) {
		entry->state = IWIFI_RX_SESSION_IDLE;
		kern_logf("intel-wifi: receive block-ack tid=%u refused "
			  "(%d/%d)\n",
			  (unsigned)answered->tid, completed, decoded);
		iwifi_pci_rx_session_report(controller,
					    answered->connection_generation,
					    answered->tid, EIO);
		return 0;
	}

	/* A number another TID holds cannot be told apart: closes it again. */
	for (other = 0U; other < WLAN_TID_DATA_COUNT; other++) {
		if (other != answered->tid &&
		    controller->rx_session[other].state ==
			    IWIFI_RX_SESSION_OPEN &&
		    controller->rx_session[other].session == number) {
			break;
		}
	}
	if (other < WLAN_TID_DATA_COUNT) {
		entry->state = IWIFI_RX_SESSION_IDLE;
		kern_logf("intel-wifi: receive block-ack tid=%u named session "
			  "%u of tid=%u; closed\n",
			  (unsigned)answered->tid, (unsigned)number,
			  (unsigned)other);
		(void)iwifi_pci_rx_session_send(controller, answered->tid, 0,
						number, 0U, 0U);
		iwifi_pci_rx_session_report(controller,
					    answered->connection_generation,
					    answered->tid, EIO);
		return 0;
	}

	/* Ties the session to the TID and reports it. */
	entry->state = IWIFI_RX_SESSION_OPEN;
	entry->session = number;
	controller->counts.rx_sessions++;
	kern_logf_debug(KERN_LOG_CLASS_NET,
		"intel-wifi: receive block-ack tid=%u session=%u "
		"window=%u\n",
		(unsigned)answered->tid, (unsigned)number,
		(unsigned)entry->window);
	iwifi_pci_rx_session_report(controller, answered->connection_generation,
				    answered->tid, 0);

	/* Succeeded: the answer is consumed. */
	return 0;
}

/*
 * Reports the outcome of a receive session to the common layer; the caller
 * holds the lifecycle lock, which the report needs not drop: it only
 * latches the outcome for the network worker.  A report of an ended
 * connection is dropped.
 */
static void
iwifi_pci_rx_session_report(
	struct iwifi_pci_controller *controller,
	uint64_t generation,
	uint8_t tid,
	int error)
{
	struct wlan_station *station;
	int result;

	/* A station that is gone takes no report. */
	station = NULL;
	result = iwifi_pci_operation_enter_locked(controller, &station);
	if (result != 0)
		return;

	/* Latches the outcome. */
	result = wlan_station_report_rx_ba(station, generation, tid, error);
	iwifi_pci_operation_leave_locked(controller);

	/* Logs a report the station refused for another reason than its age. */
	if (result != 0 && result != ESTALE && result != ENODEV) {
		kern_logf("intel-wifi: receive block-ack tid=%u not reported "
			  "(%d)\n",
			  (unsigned)tid, result);
	}
}

/*
 * Closes every receive session of the connection in the firmware before
 * its keys and station go; the caller holds the lifecycle lock.  A session
 * whose answer has not arrived is closed when the answer names it.  Without
 * a running epoch that takes the commands, the sessions are only forgotten.
 */
static void
iwifi_pci_rx_sessions_close(
	struct iwifi_pci_controller *controller)
{
	struct iwifi_pci_rx_session *entry;
	uint8_t tid;
	int result;

	/* Closes or marks each TID's session. */
	for (tid = 0U; tid < WLAN_TID_DATA_COUNT; tid++) {
		entry = &controller->rx_session[tid];
		if (entry->state == IWIFI_RX_SESSION_OPENING) {
			/* Closes the session once its answer names it. */
			entry->state = IWIFI_RX_SESSION_CLOSING;
		} else if (entry->state == IWIFI_RX_SESSION_OPEN) {
			/* Forgets the session, then closes it in the firmware. */
			entry->state = IWIFI_RX_SESSION_IDLE;
			if (!controller->runtime_active ||
			    !controller->rx_session_enabled) {
				continue;
			}
			result = iwifi_pci_rx_session_send(controller, tid, 0,
							   entry->session, 0U,
							   0U);
			if (result != 0) {
				kern_logf("intel-wifi: receive block-ack close "
					  "tid=%u not sent (%d)\n",
					  (unsigned)tid, result);
			}
		}
	}
}

/*
 * Finds the TID whose open receive session the firmware numbered session:
 * 1 with *tid set, or 0 when no TID holds it.
 */
static int
iwifi_pci_rx_session_tid(
	const struct iwifi_pci_controller *controller,
	uint8_t session,
	uint8_t *tid)
{
	uint8_t index;

	/* Looks through the open sessions. */
	for (index = 0U; index < WLAN_TID_DATA_COUNT; index++) {
		if (controller->rx_session[index].state ==
			    IWIFI_RX_SESSION_OPEN &&
		    controller->rx_session[index].session == session) {
			*tid = index;
			return 1;
		}
	}

	/* No TID holds the session. */
	return 0;
}

/*
 * Attaches the firmware's reorder word to the report of a received frame
 * that belongs to an open receive session.
 *
 * Only an individually addressed QoS data frame that carries data, of the
 * TID the session is tied to, gets it; any other frame keeps a report
 * without it and is handed on as it arrives.  Until the first frame of a
 * session was handed on, a frame the firmware marks as already released is
 * handed on too, as the firmware's window may start before the session's
 * first frame.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mld/
 * agg.c (iwl_mld_reorder: the session's TID check and the old frames
 * before the first one).
 */
static void
iwifi_pci_rx_reorder_describe(
	struct iwifi_pci_controller *controller,
	const struct intel_wifi_rx_delivery *mpdu,
	struct wlan_radio_rx_frame *report)
{
	struct intel_wifi_blockack_reorder reorder;
	struct iwifi_pci_rx_session *entry;
	uint8_t frame_tid;
	uint8_t tid;
	int found;
	int result;

	/* Only a frame with the word, in an epoch of receive sessions. */
	if (!mpdu->reorder_valid || !controller->rx_session_enabled)
		return;

	/* Only a frame the firmware placed in a session tied to a TID. */
	kern_memset(&reorder, 0, sizeof(reorder));
	result = drv_intel_wifi_blockack_reorder_decode(mpdu->reorder,
							&reorder);
	if (result != INTEL_WIFI_BLOCKACK_OK || !reorder.in_session)
		return;
	found = iwifi_pci_rx_session_tid(controller, reorder.session, &tid);
	if (!found)
		return;

	/*
	 * Only an individually addressed QoS data frame that carries data, of
	 * the session's TID.
	 */
	result = drv_intel_wifi_blockack_frame_tid(mpdu->frame, mpdu->length,
						   &frame_tid);
	if (result != INTEL_WIFI_BLOCKACK_OK || frame_tid != tid)
		return;

	/* Hands on an old frame before the session's first one untouched. */
	entry = &controller->rx_session[tid];
	if (reorder.old && !entry->seen)
		return;
	entry->seen = 1U;

	/* Describes the frame's place in the session. */
	report->reorder_flags = WLAN_RADIO_REORDER_VALID;
	if (reorder.old)
		report->reorder_flags |= WLAN_RADIO_REORDER_OLD;
	report->reorder_next = reorder.next_sequence;
	controller->counts.rx_reordered++;
}

/*
 * Hands a release of the firmware to the common layer: every held frame of
 * the session before the sequence number it names may be delivered.
 *
 * A timer release names only the session; a release a block-ack request
 * caused also names the station and the TID, which must be the session's.
 * A release of a session the connection does not hold is dropped.  The
 * release is delivered with the lifecycle lock dropped, as a received
 * frame is.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mld/
 * agg.c (iwl_mld_handle_frame_release_notif,
 * iwl_mld_handle_bar_frame_release_notif).
 */
static int
iwifi_pci_rx_release_dispatch(
	struct iwifi_pci_controller *controller,
	const struct intel_wifi_protocol_message *message)
{
	struct intel_wifi_blockack_release release;
	struct wlan_station *station;
	uint64_t generation;
	uint8_t tid;
	int request;
	int found;
	int result;

	/* Nothing to release without a connection and its sessions. */
	if (controller->connection_generation == 0U ||
	    !controller->rx_session_enabled) {
		return 0;
	}

	/* Decodes the release; one that does not decode is dropped. */
	kern_memset(&release, 0, sizeof(release));
	request = 0;
	if (message->opcode == INTEL_WIFI_BLOCKACK_RELEASE_OPCODE) {
		result = drv_intel_wifi_blockack_release_decode(message,
								&release);
	} else {
		request = 1;
		result = drv_intel_wifi_blockack_request_release_decode(
			message, &release);
	}
	if (result != INTEL_WIFI_BLOCKACK_OK)
		return 0;

	/* Finds the session's TID; a request release must name the same. */
	found = iwifi_pci_rx_session_tid(controller, release.session, &tid);
	if (!found)
		return 0;
	if (request &&
	    (release.tid != tid ||
	     release.station != INTEL_WIFI_ASSOC_PEER_SLOT)) {
		return 0;
	}

	/* Counts the release. */
	if (request)
		controller->counts.rx_request_releases++;
	else
		controller->counts.rx_releases++;

	/* A station that is gone takes no release. */
	station = NULL;
	result = iwifi_pci_operation_enter_locked(controller, &station);
	if (result == ENODEV)
		return 0;
	if (result != 0)
		return EIO;
	generation = controller->connection_generation;

	/* The delivery may enter a radio op: the lock is dropped. */
	mutex_unlock(&controller->lifecycle_lock);
	(void)wlan_station_report_rx_release(station, generation, tid,
					     release.next_sequence);
	mutex_lock(&controller->lifecycle_lock);
	iwifi_pci_operation_leave_locked(controller);

	/* Succeeded: what the release allowed is delivered. */
	return 0;
}

/*
 * Counts the frames of a ring whose completion was to be reported and
 * clears their flags: they go without a report, and the common layer gives
 * their packets back at the end of the connection.
 */
static void
iwifi_pci_reports_discard(
	struct iwifi_pci_controller *controller,
	uint8_t *reports,
	size_t size)
{
	size_t index;

	/* Counts the flagged slots. */
	for (index = 0U; index < size; index++) {
		if (reports[index] != 0U)
			controller->counts.tx_dropped++;
	}

	/* Clears the flags. */
	iwifi_pci_scrub(reports, size);
}

/*
 * Logs what the connection carried when it ends: the transmit counts (the
 * accepted frames are the completed ones and the dropped ones), the
 * block-ack notices and the receive sessions.  A connection that sent
 * nothing is not logged.
 */
static void
iwifi_pci_counts_log(
	struct iwifi_pci_controller *controller)
{
	const struct iwifi_pci_traffic_counts *counts;

	/* Nothing to log for a connection without traffic, or without a device. */
	counts = &controller->counts;
	if ((counts->tx_accepted == 0U && counts->rx_sessions == 0U) ||
	    controller->net_device == NULL) {
		return;
	}

	/* Logs the counts. */
	kern_logf_debug(KERN_LOG_CLASS_NET,
		"intel-wifi: %s tx accepted=%llu completed=%llu "
		"dropped=%llu block-ack notices=%llu retired=%llu "
		"refused=%llu\n",
		controller->net_device->name,
		(unsigned long long)counts->tx_accepted,
		(unsigned long long)counts->tx_completed,
		(unsigned long long)counts->tx_dropped,
		(unsigned long long)counts->notice_count,
		(unsigned long long)counts->notice_retired,
		(unsigned long long)counts->notice_dropped);
	kern_logf_debug(KERN_LOG_CLASS_NET,
		"intel-wifi: %s rx block-ack sessions=%u reordered=%llu "
		"releases=%u request-releases=%u\n",
		controller->net_device->name, (unsigned)counts->rx_sessions,
		(unsigned long long)counts->rx_reordered,
		(unsigned)counts->rx_releases,
		(unsigned)counts->rx_request_releases);
}

/*
 * Fails one uncertain oldest TX of any ring and resets the complete
 * hardware epoch.
 */
static int
iwifi_pci_tx_timeout_check(
	struct iwifi_pci_controller *controller,
	uint64_t now_us)
{
	unsigned ring_index;
	int result;

	/* Nothing can time out without a ring. */
	if (controller == NULL || !controller->tx_ring_allocated)
		return 0;

	/* Checks the ring of the transmit path, then the data ring. */
	for (ring_index = 0U; ring_index < IWIFI_RING_COUNT; ring_index++) {
		result = iwifi_pci_ring_timeout_check(controller, ring_index,
						      now_us);
		if (result != 0)
			return result;
	}

	/* Succeeded: no ring timed out. */
	return 0;
}

/* Fails one uncertain oldest TX of one ring; ETIMEDOUT resets the epoch. */
static int
iwifi_pci_ring_timeout_check(
	struct iwifi_pci_controller *controller,
	unsigned ring_index,
	uint64_t now_us)
{
	struct intel_wifi_tx_ring_handle handle;
	struct wlan_station *station;
	uint8_t *reports;
	uint64_t progress_us;
	uint64_t still_us;
	unsigned report_completion;
	int watched;
	int enter_result;
	int report_result;
	int result;

	/* Nothing can time out on a ring without pending frames. */
	if (ring_index == IWIFI_RING_DATA) {
		if (!controller->data_ring_allocated ||
		    !controller->data_ring.enabled ||
		    controller->data_ring.pending_count == 0U) {
			return 0;
		}
	} else if (!drv_intel_wifi_tx_path_enabled(&controller->tx_path) ||
		   drv_intel_wifi_tx_path_pending_count(&controller->tx_path) ==
			   0U) {
		return 0;
	}

	/*
	 * A watched ring times out only after it has stood still for the
	 * watchdog time.  Its head was queued no later than the last progress
	 * and keeps the watchdog time from then, so its deadline has passed
	 * as well once this time has.
	 */
	watched = 0;
	still_us = 0U;
	if (iwifi_pci_tx_watched(controller)) {
		/* A clock behind the last progress has not run the time out. */
		progress_us = *iwifi_pci_ring_progress(controller, ring_index);
		if (now_us < progress_us)
			return 0;
		still_us = now_us - progress_us;
		if (still_us < IWIFI_TX_QUEUE_WATCHDOG_US)
			return 0;
		watched = 1;
	}

	/* Takes the oldest frame whose time ran out. */
	kern_memset(&handle, 0, sizeof(handle));
	if (ring_index == IWIFI_RING_DATA) {
		result = drv_intel_wifi_tx_ring_timeout_oldest(
			&controller->data_ring, now_us, &handle);
	} else {
		result = drv_intel_wifi_tx_path_timeout_oldest(
			&controller->tx_path, now_us, &handle);
	}

	/* The oldest frame is still within its time. */
	if (result == INTEL_WIFI_TX_RING_PENDING ||
	    result == INTEL_WIFI_TX_RING_NOT_READY) {
		return 0;
	}

	/* Refuses any outcome other than a timeout. */
	if (result != INTEL_WIFI_TX_RING_TIMEOUT)
		return EIO;

	/* Logs how long a watched ring stood still. */
	if (watched) {
		kern_logf("intel-wifi: TX queue stuck for %u ms ring=%u\n",
			  (unsigned)(still_us / 1000U), ring_index);
	}

	/* Logs the timeout and takes the frame's reporting flag. */
	kern_logf(
		"intel-wifi: TX completion timeout generation=%u cookie=%u\n",
		(unsigned)handle.connection_generation,
		(unsigned)handle.cookie);
	reports = iwifi_pci_ring_reports(controller, ring_index);
	report_completion = reports[handle.index];
	reports[handle.index] = 0U;
	station = NULL;

	/* Reports the timed-out frame to a station that takes reports. */
	report_result = 0;
	if (report_completion) {
		controller->counts.tx_completed++;
		/* Reports through an entered operation. */
		enter_result = iwifi_pci_operation_enter_locked(controller,
								&station);
		if (enter_result == 0) {
			mutex_unlock(&controller->lifecycle_lock);
			report_result = wlan_station_report_tx_complete(
				station, handle.connection_generation,
				handle.cookie, 0, ETIMEDOUT);
			mutex_lock(&controller->lifecycle_lock);
			iwifi_pci_operation_leave_locked(controller);
		}
	}

	/* A failed report is an I/O failure. */
	if (report_result != 0 &&
	    report_result != ESTALE &&
	    report_result != ENODEV) {
		return EIO;
	}

	/* Reports the timeout, which resets the epoch. */
	return ETIMEDOUT;
}

/* Classifies one copied MPDU against the current connection and key epoch. */
static int
iwifi_pci_connection_rx_dispatch(
	struct iwifi_pci_controller *controller,
	const struct intel_wifi_rx_delivery *mpdu,
	uint16_t frame_control)
{
	struct wlan_radio_rx_frame report;
	struct wlan_station *station;
	enum intel_wifi_key_kind kind;
	uint64_t key_generation;
	uint8_t key_index;
	unsigned type;
	int result;

	/* Refuses missing arguments and a missing connection. */
	if (controller == NULL ||
	    mpdu == NULL ||
	    mpdu->frame == NULL ||
	    controller->connection_generation == 0U) {
		return EINVAL;
	}

	/* Passes only management and data frames. */
	type = frame_control & 0x000cU;
	if (type != 0U && type != 0x0008U)
		return 0;

	/* Describes the frame. */
	kern_memset(&report, 0, sizeof(report));
	report.generation = controller->connection_generation;
	report.frame = mpdu->frame;
	report.length = mpdu->length;
	report.rssi_dbm = mpdu->rssi_dbm;
	report.channel = mpdu->channel;

	/*
	 * A CCMP frame carries its key; any other protected frame is dropped.
	 */
	if (mpdu->cipher == INTEL_WIFI_RX_PROTECTION_CCMP) {
		/*
		 * Drops a frame without a key state, too short or undecrypted.
		 */
		if (!controller->keys_initialized ||
		    mpdu->length < 10U ||
		    !mpdu->decrypted) {
			return 0;
		}

		/* A group-addressed frame uses a group key at its index. */
		if ((mpdu->frame[4U] & 1U) != 0U)
			kind = INTEL_WIFI_KEY_GROUP_KEY;
		else
			kind = INTEL_WIFI_KEY_PAIRWISE;
		if (kind == INTEL_WIFI_KEY_PAIRWISE)
			key_index = 0U;
		else
			key_index = mpdu->key_index;

		/* Drops a frame whose key is not known. */
		result = drv_intel_wifi_key_state_rx_generation(
			&controller->keys, controller->connection_generation,
			kind, key_index, controller->hardware_epoch,
			&key_generation);
		if (result != INTEL_WIFI_KEY_OK)
			return 0;

		/* Describes the key. */
		report.key_generation = key_generation;
		report.packet_number = mpdu->packet_number;
		report.cipher = WLAN_RADIO_CIPHER_CCMP;
		report.decrypted = 1U;
		report.key_index = key_index;
	} else if (mpdu->cipher != INTEL_WIFI_RX_PROTECTION_NONE) {
		/* Drops a frame of another protection. */
		return 0;
	}

	/* Places a frame of a receive session in the firmware's order. */
	iwifi_pci_rx_reorder_describe(controller, mpdu, &report);

	/* Hands the frame to the station. */
	station = NULL;

	/* A station that is gone takes no frame. */
	result = iwifi_pci_operation_enter_locked(controller, &station);
	if (result == ENODEV)
		return 0;
	if (result != 0)
		return EIO;

	/*
	 * Frame ingestion may advance WPA and synchronously enter a radio op.
	 */
	mutex_unlock(&controller->lifecycle_lock);

	/* Reports the frame. */
	(void)wlan_station_report_frame(station, &report);
	mutex_lock(&controller->lifecycle_lock);

	iwifi_pci_operation_leave_locked(controller);

	/*
	 * Once the private descriptor and crypto envelope have validated, every
	 * common result is a per-frame policy/drop/control outcome.  It must
	 * not quarantine otherwise healthy DMA or firmware state.
	 */
	return 0;
}

/* Performs a stopped NVM pass followed by one retained runtime pass. */
static int
iwifi_net_open(
	struct net_device *device)
{
	struct iwifi_pci_controller *controller;
	int busy;
	int error;

	/* Refuses a missing device. */
	if (device == NULL)
		return ENODEV;

	/* Refuses a device without a controller. */
	controller = device->driver_data;
	if (controller == NULL)
		return ENODEV;
	mutex_lock(&controller->lifecycle_lock);

	/*
	 * Independent retirement must release its epoch before open can reuse
	 * it.
	 */
	busy = wlan_station_stop_busy(controller->station);
	if (busy) {
		mutex_unlock(&controller->lifecycle_lock);

		/* Reports the failure. */
		return EBUSY;
	}

	/*
	 * A controller suspended for the sleep is not opened until its resume.
	 */
	if (controller->suspended) {
		mutex_unlock(&controller->lifecycle_lock);

		/* Failed: the controller is suspended. */
		return EBUSY;
	}

	/* Starts the epoch. */
	error = iwifi_pci_open_locked(controller, 0);

	/*
	 * An open by the user starts a fresh count of restarts, and replaces any
	 * restart a recovery asked for.
	 */
	if (error == 0) {
		controller->net_opened = 1U;
		controller->reopen_pending = 0U;
		controller->reopen_attempts = 0U;
	}

	/* Lets the poll, the timers, and the retirement thread in again. */
	mutex_unlock(&controller->lifecycle_lock);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Suspends the controller for S0 idle.
 *
 * Only a radio that is off goes to sleep this way: no runtime session runs
 * on the controller, so D3hot loses nothing the next open does not start
 * afresh.  A radio that is on refuses with EBUSY: the network daemon turns
 * it off before the sleep (Wi-Fi's own suspend is later work).  Opens are
 * refused until the resume.
 */
static int
iwifi_pci_suspend(
	struct drv_pci_device *device)
{
	struct iwifi_pci_controller *controller;
	int busy;

	/* A controller that is not there has nothing to suspend. */
	controller = drv_pci_device_driver_data(device);
	if (controller == NULL)
		return 0;

	/*
	 * Refuses a radio that is on; otherwise refuses opens until the resume.
	 */
	mutex_lock(&controller->lifecycle_lock);

	busy = 0;
	if (controller->net_opened ||
	    controller->reopen_pending ||
	    controller->active_dma != NULL ||
	    controller->split_bound) {
		busy = 1;
	}

	/* Suspends a controller whose radio is off. */
	if (!busy)
		controller->suspended = 1U;

	mutex_unlock(&controller->lifecycle_lock);

	/* Says why a radio that is on stops the sleep. */
	if (busy) {
		kern_logf_debug(KERN_LOG_CLASS_NET,
			"intel-wifi: the radio is on; it is turned off "
			"before the sleep\n");
		return EBUSY;
	}

	/* Succeeded: the controller may go to D3hot. */
	return 0;
}

/*
 * Resumes the controller after S0 idle: opens are taken again; the next
 * open boots the firmware as it always does.
 */
static int
iwifi_pci_resume(
	struct drv_pci_device *device)
{
	struct iwifi_pci_controller *controller;

	/* A controller that is not there has nothing to resume. */
	controller = drv_pci_device_driver_data(device);
	if (controller == NULL)
		return 0;

	/* Takes opens again. */
	mutex_lock(&controller->lifecycle_lock);

	controller->suspended = 0U;

	mutex_unlock(&controller->lifecycle_lock);

	/* Succeeded: the radio can be turned on again. */
	return 0;
}

/*
 * Starts a new epoch: a stopped NVM pass followed by one retained runtime
 * pass, after retiring an earlier stopped epoch.  The lifecycle mutex is held
 * by the caller, the device open or the recovery's restart.  The
 * retirement of the earlier epoch drops the mutex for a while; a restart
 * whose device was closed in that window starts nothing (ECANCELED).
 */
static int
iwifi_pci_open_locked(
	struct iwifi_pci_controller *controller,
	int restarting)
{
	struct intel_wifi_protocol_command_table table;
	struct intel_wifi_protocol_nvm nvm;
	const struct intel_wifi_fw_api *api;
	struct drv_dma_device *dma_device;
	struct wlan_station *station;
	const char *stage;
	unsigned long enabled;
	int step_result;
	int coherent;
	int cleanup_error;
	int error;

	/*
	 * Finishes an earlier stopped epoch before publishing a fresh scan
	 * profile.
	 */
	if (!controller->detaching &&
	    controller->ready &&
	    controller->station_attached &&
	    (controller->close_pending || controller->session_stopped)) {
		/* Reports a close that did not finish. */
		error = iwifi_pci_close_locked(controller);
		if (error != 0)
			return error;
	}

	/* The user closed the device while the earlier epoch was retired. */
	if (restarting && !controller->net_opened)
		return ECANCELED;

	/*
	 * Refuses a detaching, unready, quarantined or unattached controller;
	 * a running one opens again only while it admits operations.
	 */
	if (controller->detaching ||
	    !controller->ready ||
	    controller->quarantined ||
	    !controller->station_attached) {
		error = ENODEV;
	} else if (controller->runtime_active) {
		/* A running controller is busy while it does not admit. */
		if (controller->operation_admission_open &&
		    !controller->recovery_pending &&
		    !controller->recovery_running) {
			error = 0;
		} else {
			error = EBUSY;
		}
	} else if (controller->operations_active != 0U) {
		error = EBUSY;
	} else {
		/* Starts from a closed admission and a fresh session. */
		controller->operation_admission_open = 0U;
		controller->session_stopped = 0U;
		controller->firmware_halted = 0U;
		dma_device = drv_pci_device_dma(controller->device);
		kern_memset(&table, 0, sizeof(table));
		kern_memset(&nvm, 0, sizeof(nvm));
		stage = "dma-coherency";

		/* Requires coherent DMA. */
		error = 0;
		if (dma_device == NULL) {
			error = EIO;
		} else {
			coherent = drv_dma_device_is_coherent(dma_device);
			if (!coherent)
				error = EIO;
		}

		/* Brings the firmware up the way the device's row says. */
		if (error == 0) {
			if (controller->model->boot_flow ==
			    INTEL_WIFI_BOOT_SPLIT) {
				error = iwifi_pci_firmware_start_split(
					controller, dma_device, &stage);
			} else {
				error = iwifi_pci_firmware_start_unified(
					controller, dma_device, &table, &nvm,
					&stage);
			}
		}

		/* Takes the layouts of the running image. */
		api = NULL;
		if (error == 0) {
			stage = "api-validation";
			api = iwifi_pci_running_api(controller);
			if (api == NULL)
				error = ENOTSUP;
		}

		/* Requires the association command versions. */
		if (error == 0) {
			step_result = drv_intel_wifi_assoc_validate(api);
			if (step_result != INTEL_WIFI_ASSOC_OK)
				error = ENOTSUP;
		}

		/* Requires the key command versions. */
		if (error == 0) {
			step_result = drv_intel_wifi_key_validate(api);
			if (step_result != INTEL_WIFI_KEY_OK)
				error = ENOTSUP;
		}

		/* Requires the transmit command versions. */
		if (error == 0) {
			step_result = drv_intel_wifi_tx_path_validate(
				&controller->tx_path, api);
			if (step_result != INTEL_WIFI_TX_RING_OK)
				error = ENOTSUP;
		}

		/* Allocates the transmit ring. */
		if (error == 0) {
			stage = "tx-ring";

			/* Counts the management cookies down from the top. */
			step_result = drv_intel_wifi_tx_path_allocate(
				&controller->tx_path, dma_device,
				&iwifi_tx_ring_ops, controller);
			if (step_result != INTEL_WIFI_TX_RING_OK)
				error = ENOMEM;
			if (error == 0) {
				controller->tx_ring_allocated = 1U;
				controller->next_management_cookie = UINT64_MAX;
			}
		}

		/*
		 * Allocates the second-generation ring of TID 0's QoS data.
		 * Without it the radio offers no HT or VHT link and keeps the
		 * legacy rates.
		 */
		if (error == 0 &&
		    controller->model->boot_flow == INTEL_WIFI_BOOT_UNIFIED_GEN3 &&
		    !controller->data_ring_allocated) {
			step_result = drv_intel_wifi_tx_ring_allocate(
				dma_device, &iwifi_tx_ring_ops, controller,
				&controller->data_ring);
			if (step_result == INTEL_WIFI_TX_RING_OK) {
				controller->data_ring_allocated = 1U;
			} else {
				kern_logf("intel-wifi: data ring not allocated "
					  "(%d); legacy rates only\n",
					  step_result);
			}
		}

		/* Initializes scanning. */
		if (error == 0) {
			stage = "scan-init";
			error = iwifi_pci_scan_initialize(controller);
		}

		/* Empties the table of commands sent without waiting. */
		if (error == 0)
			iwifi_pci_cmdq_epoch_start(controller);

		/* Offers the radio's HT and VHT links while the station is down. */
		if (error == 0)
			iwifi_pci_capabilities_register(controller);

		/* Marks the runtime active for the interrupt handler. */
		if (error == 0) {
			enabled =
				spin_lock_irqsave(&controller->interrupt_lock);
			controller->runtime_active = 1U;
			spin_unlock_irqrestore(&controller->interrupt_lock,
					       enabled);
		}

		/* Opens the common station. */
		station = controller->station;
		if (error == 0) {
			stage = "station-open";
			if (station == NULL)
				error = ENODEV;
			else
				error = wlan_station_open(station);
		}

		/*
		 * Opens admission, or stops the session of a failed open and
		 * quarantines a controller whose stop failed.
		 */
		if (error == 0) {
			controller->operation_admission_open = 1U;

			/*
			 * An interrupt that arrives while the epoch starts is
			 * only latched, because the handler polls an active
			 * runtime alone, and the vector stays masked until a
			 * receive re-arms it.  Gives the active epoch one poll
			 * to claim the pending cause, read the ring and
			 * re-arm.  A user open gets this poll from the
			 * network device after the driver open returns; a
			 * recovery restart does not pass through it.
			 */
			if (controller->net_device != NULL)
				net_device_schedule_poll(
					controller->net_device);
		} else {
			kern_logf(
				"intel-wifi: open failed stage=%s error=%d\n",
				stage, error);

			/* Stops the session; a failed stop quarantines. */
			cleanup_error = iwifi_pci_session_stop(controller);
			if (cleanup_error != 0) {
				controller->quarantined = 1U;
				error = cleanup_error;
			}
		}

		/* Clears the table description and the NVM copy. */
		iwifi_pci_scrub(&table, sizeof(table));
		iwifi_pci_scrub(&nvm, sizeof(nvm));
	}

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded: the epoch runs and admission is open. */
	return 0;
}

/*
 * Brings up a device with one firmware image: a first boot that reads the
 * NVM and stops, then the operational start.  The lifecycle mutex is held by
 * the caller.  *stage names the step that failed.
 */
static int
iwifi_pci_firmware_start_unified(
	struct iwifi_pci_controller *controller,
	struct drv_dma_device *dma_device,
	struct intel_wifi_protocol_command_table *table,
	struct intel_wifi_protocol_nvm *nvm,
	const char **stage)
{
	int boot_result;
	int runtime_result;
	int step_result;
	int error;
	int ltr_enabled;

	/* Starts with both coordinators succeeding and no LTR. */
	boot_result = INTEL_WIFI_BOOT_OK;
	runtime_result = INTEL_WIFI_RUNTIME_START_OK;
	ltr_enabled = 0;
	error = 0;

	/* Initializes the first-boot coordinator. */
	if (error == 0) {
		*stage = "boot-init";
		step_result = drv_intel_wifi_boot_init(
			&controller->boot,
			&iwifi_runtime_start_ops.boot,
			controller, dma_device,
			&controller->mmio,
			&controller->trans,
			controller->model,
			(uint16_t)controller->hardware_revision,
			controller->hardware_epoch);
		if (step_result != INTEL_WIFI_BOOT_OK)
			error = EIO;
	}

	/*
	 * Gives a row that chose its board variant the variant, and the
	 * scratch MAC id made of the silicon revision and the MAC step.
	 */
	if (error == 0 && controller->variant != NULL) {
		controller->boot.variant = controller->variant;
		controller->boot.scratch_revision =
			drv_intel_wifi_device_effective_revision(
				controller->identity.hardware_revision,
				drv_intel_wifi_device_mac_step(
					controller->identity.hardware_revision,
					controller->identity.cnv_id));
	}

	/* Runs the first boot, which reads the NVM and stops. */
	if (error == 0) {
		*stage = "firmware-boot";
		controller->boot_initialized = 1U;

		/*
		 * Hands the TOP reset mark to the boot and clears it first, so
		 * that the pass is taken once and a fatal cause of this boot
		 * itself marks the next one.
		 */
		controller->boot.top_reset_pending =
			controller->top_reset_pending;
		controller->top_reset_pending = 0U;
		boot_result = drv_intel_wifi_boot_run(
			&controller->boot, nvm);
		if (boot_result != INTEL_WIFI_BOOT_OK)
			error = EIO;
		controller->hardware_epoch =
			controller->boot.generation;

		/* Notes a reset that went on without the indication. */
		if (boot_result == INTEL_WIFI_BOOT_OK &&
		    controller->mmio.master_disable_timed_out) {
			kern_logf("intel-wifi: master-disable "
				   "indication "
				   "timed out; PCI bus master disabled "
				   "and reset "
				   "completed\n");
		}

		/* Logs the coordinator's state after a failure. */
		if (error != 0) {
			kern_logf(
				"intel-wifi: first boot failed "
				"result=%d "
				"last=%u state=%u generation=%u "
				"files=%u dma=%u "
				"exposed=%u hardware=%u transport=%u "
				"alive=%u "
				"pnvm=%u init=%u commands=%u nvm=%u\n",
				boot_result,
				controller->boot.last_error,
				controller->boot.state,
				controller->boot.generation,
				controller->boot.files_loaded,
				controller->boot.dma_prepared,
				controller->boot.dma_exposed,
				controller->boot.hardware_touched,
				controller->boot.transport_bound,
				controller->boot.alive_accepted,
				controller->boot.pnvm_accepted,
				controller->boot.init_accepted,
				controller->boot.command_table_valid,
				controller->boot.nvm_valid);
		}

		/* Logs the last event received before a failure. */
		if (error != 0 &&
		    controller->last_receive_length != 0U) {
			kern_logf("intel-wifi: last rx length=%u "
				   "opcode=%02x "
				   "group=%02x index=%02x queue=%02x "
				   "version=%u\n",
				   (unsigned)controller
					   ->last_receive_length,
				   controller->last_receive_header[4U],
				   controller->last_receive_header[5U],
				   controller->last_receive_header[6U],
				   controller->last_receive_header[7U],
				   controller->last_receive_version);
		}
	}

	/* Borrows the command-version table of the first boot. */
	if (error == 0) {
		*stage = "command-table";
		step_result = drv_intel_wifi_boot_command_table(
			&controller->boot, table);
		if (step_result != INTEL_WIFI_BOOT_OK)
			error = EIO;
	}

	/* Reads the LTR choice. */
	if (error == 0) {
		*stage = "ltr";
		error = iwifi_pci_ltr_enabled(controller, &ltr_enabled);
	}

	/* Initializes the operational start coordinator. */
	if (error == 0) {
		*stage = "runtime-init";
		step_result = drv_intel_wifi_runtime_start_init(
			&controller->runtime_start,
			&iwifi_runtime_start_ops, controller,
			dma_device, &controller->mmio,
			&controller->trans,
			controller->model,
			(uint16_t)controller->hardware_revision,
			table, nvm,
			ltr_enabled,
			controller->hardware_epoch);
		if (step_result != INTEL_WIFI_RUNTIME_START_OK)
			error = EIO;
	}

	/*
	 * Gives a row that chose its board variant the variant, and the
	 * scratch MAC id the first boot used.
	 */
	if (error == 0 && controller->variant != NULL) {
		controller->runtime_start.variant = controller->variant;
		controller->runtime_start.scratch_revision =
			drv_intel_wifi_device_effective_revision(
				controller->identity.hardware_revision,
				drv_intel_wifi_device_mac_step(
					controller->identity.hardware_revision,
					controller->identity.cnv_id));
	}

	/* Starts the operational firmware. */
	if (error == 0) {
		/* Logs the coordinator's state after a failure. */
		*stage = "runtime-start";
		controller->runtime_initialized = 1U;
		runtime_result = drv_intel_wifi_runtime_start_run(
			&controller->runtime_start);
		if (runtime_result != INTEL_WIFI_RUNTIME_START_OK)
			error = EIO;
		controller->hardware_epoch =
			controller->runtime_start.generation;
		if (error != 0) {
			kern_logf(
				"intel-wifi: runtime start failed "
				"result=%d "
				"last=%u state=%u generation=%u "
				"files=%u dma=%u "
				"exposed=%u hardware=%u transport=%u "
				"alive=%u "
				"pnvm=%u init=%u profile=%u mcc=%u "
				"nic=%u\n",
				runtime_result,
				controller->runtime_start.last_error,
				controller->runtime_start.state,
				controller->runtime_start.generation,
				controller->runtime_start.files_loaded,
				controller->runtime_start.dma_prepared,
				controller->runtime_start.dma_exposed,
				controller->runtime_start
					.hardware_touched,
				controller->runtime_start
					.transport_bound,
				controller->runtime_start
					.alive_accepted,
				controller->runtime_start.pnvm_accepted,
				controller->runtime_start.init_accepted,
				controller->runtime_start.profile_valid,
				controller->runtime_start.mcc_valid,
				controller->runtime_start.wake_held);
		}

		/* Logs the last event received before a failure. */
		if (error != 0 &&
		    controller->last_receive_length != 0U) {
			kern_logf("intel-wifi: last runtime rx "
				   "length=%u "
				   "opcode=%02x group=%02x index=%02x "
				   "queue=%02x "
				   "version=%u\n",
				   (unsigned)controller
					   ->last_receive_length,
				   controller->last_receive_header[4U],
				   controller->last_receive_header[5U],
				   controller->last_receive_header[6U],
				   controller->last_receive_header[7U],
				   controller->last_receive_version);
		}
	}

	/* Reports the first failure. */
	return error;
}

/*
 * Logs where a first-generation image load got to: the step, the section and
 * chunk, the wait that ran out, and after a failure the registers read right
 * then and the PCI status word, whose error bits stay set over the stop.
 */
static void
iwifi_pci_split_load_log(
	struct iwifi_pci_controller *controller,
	const char *image,
	const struct intel_wifi_gen1_load_trace *trace)
{
	const uint32_t *registers;
	uint16_t pci_status;
	int error;

	/* The step and where in the image it was. */
	kern_logf_debug(KERN_LOG_CLASS_NET,
		"intel-wifi: %s image load step=%u result=%d section=%u "
		"offset=%08x dest=%08x length=%08x chunks=%u wait=%u "
		"register=%08x waited=%u bounce=%08x%08x\n",
		image,
		(unsigned)trace->step,
		(int)trace->result,
		(unsigned)trace->section,
		(unsigned)trace->offset,
		(unsigned)trace->destination,
		(unsigned)trace->length,
		(unsigned)trace->chunks,
		(unsigned)trace->wait,
		(unsigned)trace->wait_register,
		(unsigned)trace->waited_us,
		(unsigned)(trace->bounce_address >> 32),
		(unsigned)trace->bounce_address);

	/* A load that ended well read no registers. */
	if (trace->step == INTEL_WIFI_GEN1_LOAD_COMPLETE)
		return;

	/* The PCI status word; all ones when it cannot be read. */
	pci_status = 0xffffU;
	error = drv_pci_device_config_read16(controller->device, IWIFI_PCI_STATUS, &pci_status);
	if (error != 0)
		pci_status = 0xffffU;

	/* The registers of the failure. */
	registers = trace->registers;
	kern_logf("intel-wifi: %s image load registers read=%u held=%u "
		   "int=%08x mask=%08x fh-int=%08x gp=%08x reset=%08x "
		   "load-status=%08x tx-config=%08x tx-buffer=%08x "
		   "tx-status=%08x tx-error=%08x chick=%08x cpu-reset=%08x "
		   "pci-status=%04x\n",
		   image,
		   (unsigned)trace->registers_read,
		   (unsigned)trace->held_read,
		   (unsigned)registers[INTEL_WIFI_GEN1_TRACE_INT],
		   (unsigned)registers[INTEL_WIFI_GEN1_TRACE_INT_MASK],
		   (unsigned)registers[INTEL_WIFI_GEN1_TRACE_FH_INT],
		   (unsigned)registers[INTEL_WIFI_GEN1_TRACE_GP_CONTROL],
		   (unsigned)registers[INTEL_WIFI_GEN1_TRACE_RESET],
		   (unsigned)registers[INTEL_WIFI_GEN1_TRACE_LOAD_STATUS],
		   (unsigned)registers[INTEL_WIFI_GEN1_TRACE_TX_CONFIG],
		   (unsigned)registers[INTEL_WIFI_GEN1_TRACE_TX_BUFFER],
		   (unsigned)registers[INTEL_WIFI_GEN1_TRACE_TX_STATUS],
		   (unsigned)registers[INTEL_WIFI_GEN1_TRACE_TX_ERROR],
		   (unsigned)registers[INTEL_WIFI_GEN1_TRACE_LMPM_CHICK],
		   (unsigned)registers[INTEL_WIFI_GEN1_TRACE_CPU_RESET],
		   (unsigned)pci_status);

	/* The function and the bridges its DMA passes. */
	iwifi_pci_split_path_log(controller);
}

/*
 * Reads the command word of the function and of each function above it, up
 * to a fixed depth; all ones where there is no function or no word.
 */
static void
iwifi_pci_split_path_commands(
	struct iwifi_pci_controller *controller,
	uint16_t *commands)
{
	struct drv_pci_device *device;
	unsigned depth;

	/* From the function upward. */
	device = controller->device;
	for (depth = 0U; depth < IWIFI_PCI_PATH_DEPTH_MAX; depth++) {
		/* One word per depth. */
		commands[depth] = 0xffffU;
		if (device != NULL &&
		    drv_pci_device_config_read16(device, IWIFI_PCI_COMMAND,
						 &commands[depth]) != 0) {
			commands[depth] = 0xffffU;
		}
		if (device != NULL)
			device = drv_pci_device_upstream(device);
	}
}

/*
 * Logs the function and each function above it, up to a fixed depth: the
 * command word before and after the bind turned bus mastering on and now, the
 * status word, a bridge's secondary status and the PCI Express device status,
 * all ones where a word cannot be read.
 */
static void
iwifi_pci_split_path_log(
	struct iwifi_pci_controller *controller)
{
	struct drv_pci_device *device;
	struct drv_pci_address address;
	uint16_t command;
	uint16_t status;
	uint16_t secondary;
	uint16_t express;
	unsigned capability;
	unsigned depth;

	/* From the function upward. */
	device = controller->device;
	for (depth = 0U; device != NULL && depth < IWIFI_PCI_PATH_DEPTH_MAX; depth++) {
		/* The command and status words. */
		if (drv_pci_device_config_read16(device, IWIFI_PCI_COMMAND, &command) != 0)
			command = 0xffffU;
		if (drv_pci_device_config_read16(device, IWIFI_PCI_STATUS, &status) != 0)
			status = 0xffffU;

		/* A bridge's secondary status. */
		secondary = 0xffffU;
		if (drv_pci_device_is_bridge(device) &&
		    drv_pci_device_config_read16(device, IWIFI_PCI_SECONDARY_STATUS,
						 &secondary) != 0) {
			secondary = 0xffffU;
		}

		/* The PCI Express device status. */
		express = 0xffffU;
		if (drv_pci_device_find_capability(device, IWIFI_PCIE_CAPABILITY,
						   &capability) == 0 &&
		    drv_pci_device_config_read16(device,
						 capability + IWIFI_PCIE_DEVICE_STATUS,
						 &express) != 0) {
			express = 0xffffU;
		}

		/* One line per function. */
		drv_pci_device_address(device, &address);
		kern_logf_debug(KERN_LOG_CLASS_NET,
			"intel-wifi: init image load path depth=%u pci=%04x:%02x:%02x.%u "
			"command-before-bind=%04x command-after-bind=%04x command=%04x "
			"status=%04x secondary-status=%04x express-status=%04x\n",
			depth,
			(unsigned)address.segment,
			(unsigned)address.bus,
			(unsigned)address.device,
			(unsigned)address.function,
			(unsigned)controller->split_path_before[depth],
			(unsigned)controller->split_path_after[depth],
			(unsigned)command,
			(unsigned)status,
			(unsigned)secondary,
			(unsigned)express);

		/* One function further up. */
		device = drv_pci_device_upstream(device);
	}
}

/*
 * Logs the NVM read of a two-image run: the reader's progress and the
 * sections it kept, then the parsed values and the station address.
 */
static void
iwifi_pci_split_nvm_log(
	const struct intel_wifi_boot_split *split)
{
	const struct intel_wifi_nvm_store *store;
	const struct intel_wifi_nvm_parsed *nvm;
	static const uint8_t types[7] = {
		INTEL_WIFI_NVM_SECTION_SW,
		INTEL_WIFI_NVM_SECTION_REGULATORY,
		INTEL_WIFI_NVM_SECTION_CALIBRATION,
		INTEL_WIFI_NVM_SECTION_PRODUCTION,
		INTEL_WIFI_NVM_SECTION_HW,
		INTEL_WIFI_NVM_SECTION_MAC_OVERRIDE,
		INTEL_WIFI_NVM_SECTION_PHY_SKU
	};
	long length[7];
	size_t index;

	/* A run that sent no NVM request has nothing to log. */
	store = &split->nvm_store;
	if (store->requests == 0U)
		return;

	/* Takes each section's length, -1 for one that is absent. */
	for (index = 0U; index < 7U; index++) {
		length[index] = -1L;
		if (store->section[types[index]].present)
			length[index] = (long)store->section[types[index]].length;
	}

	/* Logs the reader's progress and the sections. */
	kern_logf_debug(KERN_LOG_CLASS_NET,
		"intel-wifi: init image nvm result=%u requests=%u used=%u "
		"sw=%ld regulatory=%ld calibration=%ld production=%ld "
		"hw=%ld mac-override=%ld phy-sku=%ld\n",
		(unsigned)split->nvm_result,
		(unsigned)store->requests,
		(unsigned)store->used,
		length[0], length[1], length[2], length[3],
		length[4], length[5], length[6]);

	/* Logs the WFMP words of an address read that failed. */
	if (split->wfmp_result != INTEL_WIFI_MMIO_OK) {
		kern_logf_debug(KERN_LOG_CLASS_NET,
			"intel-wifi: init image nvm wfmp result=%u wfmp=%08x %08x\n",
			(unsigned)split->wfmp_result,
			(unsigned)split->wfmp_raw[0],
			(unsigned)split->wfmp_raw[1]);
	}

	/* The rest needs a parsed NVM. */
	if (!split->nvm_valid)
		return;

	/* Logs the parsed values and the address. */
	nvm = &split->nvm;
	kern_logf_debug(KERN_LOG_CLASS_NET,
		"intel-wifi: init image nvm version=%08x radio=%08x sku=%08x "
		"lar=%u firmware-regulatory=%u tx=%x rx=%x addresses=%u "
		"channels-24=%u/%u channels-5=%u/%u "
		"address=%02x:%02x:%02x:%02x:%02x:%02x source=%u\n",
		(unsigned)nvm->version,
		(unsigned)nvm->radio_config,
		(unsigned)nvm->sku,
		(unsigned)nvm->lar_enabled,
		(unsigned)nvm->nvm.firmware_regulatory,
		(unsigned)nvm->nvm.tx_chain_mask,
		(unsigned)nvm->nvm.rx_chain_mask,
		(unsigned)nvm->nvm.hardware_address_count,
		(unsigned)nvm->nvm.valid_24ghz_count,
		(unsigned)nvm->nvm.channel_24ghz_count,
		(unsigned)nvm->nvm.valid_5ghz_count,
		(unsigned)nvm->nvm.channel_5ghz_count,
		nvm->address[0], nvm->address[1], nvm->address[2],
		nvm->address[3], nvm->address[4], nvm->address[5],
		(unsigned)nvm->address_source);
}

/* Logs an image's ALIVE: its status, versions, error logs and scheduler base. */
static void
iwifi_pci_split_alive_log(
	const char *image,
	const struct intel_wifi_protocol_alive *alive)
{
	/* One line per image. */
	kern_logf_debug(KERN_LOG_CLASS_NET,
		"intel-wifi: %s image alive status=%04x "
		"lmac=%u.%u umac=%u.%u error-log=%08x "
		"umac-error-log=%08x scd-base=%08x\n",
		image,
		alive->status,
		(unsigned)alive->lmac[0].major,
		(unsigned)alive->lmac[0].minor,
		(unsigned)alive->umac.major,
		(unsigned)alive->umac.minor,
		(unsigned)alive->lmac[0].error_log_address,
		(unsigned)alive->umac.upper_error_log_address,
		(unsigned)alive->lmac[0].scheduler_sram_base);
}

/*
 * Logs the calibration of a two-image run: what was sent, the lengths of the
 * answers, whether the initialization completed, and the PHY database kept
 * (section lengths, -1 for one that is absent).
 */
static void
iwifi_pci_split_calibration_log(
	const struct intel_wifi_boot_split *split)
{
	const struct intel_wifi_phydb *db;
	long cfg;
	long nch;

	/* A run that kept nothing and sent nothing has nothing to log. */
	db = &split->phydb;
	if (split->phydb_events == 0U && split->tx_ant_sent == 0U)
		return;

	/* Takes the lengths of the two sections without a group. */
	cfg = -1L;
	nch = -1L;
	if (db->cfg.present)
		cfg = (long)db->cfg.size;
	if (db->nch.present)
		nch = (long)db->nch.size;

	/* Logs the commands, the end of the initialization and the database. */
	kern_logf_debug(KERN_LOG_CLASS_NET,
		"intel-wifi: init image calibration tx-ant=%x "
		"phy-config=%08x answers=%u/%u init-complete=%u "
		"phydb events=%u stored=%u result=%u last=%u/%u cfg=%ld "
		"nch=%ld papd=%u txp=%u used=%u\n",
		(unsigned)split->tx_ant_sent,
		(unsigned)split->phy_config_sent,
		(unsigned)split->tx_ant_answer,
		(unsigned)split->phy_config_answer,
		(unsigned)split->init_complete,
		(unsigned)split->phydb_events,
		(unsigned)db->stored,
		(unsigned)split->phydb_result,
		(unsigned)db->last_type,
		(unsigned)db->last_length,
		cfg,
		nch,
		(unsigned)db->papd_count,
		(unsigned)db->txp_count,
		(unsigned)db->used);
}

/*
 * Logs the first configuration of the runtime image: the paging command's
 * flags and blocks, the shared-memory answer (its length and the shared
 * memory, the first transmit FIFO, the first receive FIFO and the page
 * buffer it reports, 0 for a word the answer lacks), the raw result of the
 * smart-FIFO command, the PHY database sections handed back, the PHY
 * configuration word and the length of its answer, the optional commands
 * sent (a mask of INTEL_WIFI_BOOT_SPLIT_SENT_*), the auxiliary queue's start
 * and the auxiliary station's status, whether the link reports latency
 * tolerance, and whether every command was answered; then the country
 * answer and the scan setup.
 */
static void
iwifi_pci_split_runtime_log(
	const struct intel_wifi_boot_split *split)
{
	/* A run that never reached the runtime image's ALIVE configured nothing. */
	if (!split->runtime_alive_valid)
		return;

	/*
	 * Logs the configuration.  The shared-memory words are those of its
	 * second layout: the shared memory at 0 and 4, the first transmit FIFO's
	 * size at 20, the first receive FIFO's size at 52 and the page buffer at
	 * 60 and 64.
	 *
	 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
	 * debug.h (struct iwl_shared_mem_cfg_v2).
	 */
	kern_logf_debug(KERN_LOG_CLASS_NET,
		"intel-wifi: runtime image config paging=%08x blocks=%u "
		"smem=%u shared=%08x/%08x txf0=%08x rxf1=%08x page-buffer=%08x/%08x "
		"sf=%u phydb=%u phy-config=%08x answer=%u sent=%04x aux-queue=%u "
		"aux-status=%08x ltr=%u configured=%u\n",
		(unsigned)split->paging_flags,
		(unsigned)split->paging_blocks,
		(unsigned)split->smem_length,
		(unsigned)iwifi_pci_split_smem_word(split, 0U),
		(unsigned)iwifi_pci_split_smem_word(split, 4U),
		(unsigned)iwifi_pci_split_smem_word(split, 20U),
		(unsigned)iwifi_pci_split_smem_word(split, 52U),
		(unsigned)iwifi_pci_split_smem_word(split, 60U),
		(unsigned)iwifi_pci_split_smem_word(split, 64U),
		(unsigned)split->sf_result,
		(unsigned)split->phydb_commands,
		(unsigned)split->runtime_phy_config_sent,
		(unsigned)split->runtime_phy_config_answer,
		(unsigned)split->runtime_sent,
		(unsigned)split->aux_queue_start,
		(unsigned)split->aux_station_status,
		(unsigned)split->ltr_enabled,
		(unsigned)split->runtime_configured);

	/*
	 * Logs the country answer (code, status, source asked and answered,
	 * capability byte, channel words) and the scan setup (length and
	 * listed channels).
	 */
	kern_logf_debug(KERN_LOG_CLASS_NET,
		"intel-wifi: runtime image country valid=%u mcc=%04x country=%c%c status=%u "
		"source=%02x/%02x cap=%02x geo=%04x channels=%u result=%u "
		"scan-config=%u scan-channels=%u\n",
		(unsigned)split->mcc_valid,
		(unsigned)split->mcc.mcc,
		iwifi_pci_country_char((uint8_t)(split->mcc.mcc >> 8)),
		iwifi_pci_country_char((uint8_t)split->mcc.mcc),
		(unsigned)split->mcc.status,
		(unsigned)split->mcc_source,
		(unsigned)split->mcc.source,
		(unsigned)split->mcc.capabilities,
		(unsigned)split->mcc.geographic_info,
		(unsigned)split->mcc.channel_count,
		(unsigned)split->mcc_result,
		(unsigned)split->scan_config_length,
		(unsigned)split->scan_config_channels);

	/*
	 * Logs the check scan: whether it completed, the last scan codec
	 * result, the request's length and listed channels, the completion's
	 * status and energy-scan status, the pass reports with the channel
	 * count and last channel of the last one, the received PHY
	 * notifications and frames, the other notifications and the time it
	 * took.
	 */
	kern_logf_debug(KERN_LOG_CLASS_NET,
		"intel-wifi: runtime image scan done=%u result=%u request=%u profile=%u "
		"status=%u ebs=%u passes=%u channels=%u last=%u rx-phy=%u rx-frames=%u "
		"other=%u elapsed-ms=%u\n",
		(unsigned)split->scan_done,
		(unsigned)split->scan_result,
		(unsigned)split->scan_request_length,
		(unsigned)split->scan_profile_channels,
		(unsigned)split->scan_status,
		(unsigned)split->scan_ebs_status,
		(unsigned)split->scan_passes,
		(unsigned)split->scan_channels,
		(unsigned)split->scan_last_channel,
		(unsigned)split->scan_rx_phy,
		(unsigned)split->scan_rx_frames,
		(unsigned)split->scan_other,
		(unsigned)(split->scan_elapsed_us / 1000U));
}

/* Shows a country code byte as itself when it is a letter or a digit. */
static int
iwifi_pci_country_char(
	uint8_t value)
{
	/* Letters and digits print as themselves. */
	if ((value >= 'A' && value <= 'Z') || (value >= '0' && value <= '9'))
		return value;

	/* Anything else prints as a question mark. */
	return '?';
}

/* Reads a little-endian word of the shared-memory answer, 0 past its end. */
static uint32_t
iwifi_pci_split_smem_word(
	const struct intel_wifi_boot_split *split,
	size_t offset)
{
	const uint8_t *bytes;

	/* A word the answer does not hold reads as zero. */
	if (offset + 4U > split->smem_length)
		return 0U;

	/* The low byte comes first. */
	bytes = split->smem_answer + offset;
	return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 |
	       (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

/*
 * Brings up a device with separate initialization and runtime images.  The
 * lifecycle mutex is held by the caller.  *stage names the step that failed.
 *
 * The two-image coordinator runs the initialization image through its NVM
 * read and calibration, brings the runtime image up to its ALIVE, gives it
 * its first configuration and leaves it running; the values of the run are
 * logged either way.  The session stop ends the running image.
 */
static int
iwifi_pci_firmware_start_split(
	struct iwifi_pci_controller *controller,
	struct drv_dma_device *dma_device,
	const char **stage)
{
	struct intel_wifi_boot_split *split;
	const struct intel_wifi_trans_gen1 *gen1;
	const char *image;
	uint32_t last_wait;
	uint32_t last_register;
	unsigned tx_started;
	int ltr_enabled;
	int result;

	/* Starts the run's interrupt-cause record afresh. */
	controller->command_fh_causes = 0U;
	controller->command_hw_causes = 0U;
	controller->command_raw_fh_causes = 0U;
	controller->command_raw_hw_causes = 0U;

	/* Prepares the two-image coordinator. */
	*stage = "boot-split-init";
	split = &controller->boot_split;
	result = drv_intel_wifi_boot_split_init(split,
						&iwifi_boot_split_ops,
						controller,
						dma_device,
						&controller->trans,
						controller->model,
						controller->hardware_epoch);
	if (result != INTEL_WIFI_BOOT_SPLIT_OK)
		return EIO;

	/* Tells the coordinator whether the link reports latency tolerance. */
	*stage = "ltr";
	ltr_enabled = 0;
	result = iwifi_pci_ltr_enabled(controller, &ltr_enabled);
	if (result != 0)
		return result;
	if (ltr_enabled)
		split->ltr_enabled = 1U;

	/* Runs the initialization image and takes the epoch the run used. */
	*stage = "boot-split";
	result = drv_intel_wifi_boot_split_run(split);
	controller->hardware_epoch = split->generation;

	/* Logs the initialization image's ALIVE and its scheduler bases. */
	gen1 = drv_intel_wifi_trans_gen1_of(&controller->trans);
	if (split->alive_valid) {
		/* The transmit side started unless that step failed. */
		iwifi_pci_split_alive_log("init", &split->alive);
		tx_started = 1U;
		if (split->failed_step == INTEL_WIFI_BOOT_SPLIT_STEP_TX_START)
			tx_started = 0U;
		kern_logf_debug(KERN_LOG_CLASS_NET,
			"intel-wifi: init image scd-base device=%08x "
			"alive=%08x tx-start=%u\n",
			(unsigned)split->init_scheduler_base,
			(unsigned)split->alive.lmac[0].scheduler_sram_base,
			tx_started);
	}

	/* Takes the transport's record of its last wait, which the stop's. */
	last_wait = 0U;
	last_register = 0U;
	if (gen1 != NULL) {
		last_wait = gen1->last_wait;
		last_register = gen1->last_register;
	}

	/* Logs where the last image's load got to and the registers of a failure. */
	image = "init";
	if (split->runtime_started)
		image = "runtime";
	if (gen1 != NULL && gen1->load_trace.step != INTEL_WIFI_GEN1_LOAD_NONE)
		iwifi_pci_split_load_log(controller, image, &gen1->load_trace);

	/* Logs the secure-boot status of both CPUs. */
	if (split->cpu_status_valid) {
		kern_logf_debug(KERN_LOG_CLASS_NET,
			"intel-wifi: init image secure-boot cpu1=%08x "
			"cpu2=%08x\n",
			(unsigned)split->cpu_status[0],
			(unsigned)split->cpu_status[1]);
	}

	/* Logs the NVM the initialization image handed out and its calibration. */
	iwifi_pci_split_nvm_log(split);
	iwifi_pci_split_calibration_log(split);

	/* Logs the runtime image's ALIVE, its scheduler bases and its secure boot. */
	if (split->runtime_alive_valid && gen1 != NULL) {
		/* The transmit side started unless that step failed. */
		iwifi_pci_split_alive_log("runtime", &split->runtime_alive);
		tx_started = 1U;
		if (split->failed_step == INTEL_WIFI_BOOT_SPLIT_STEP_RT_TX_START)
			tx_started = 0U;
		kern_logf_debug(KERN_LOG_CLASS_NET,
			"intel-wifi: runtime image scd-base device=%08x "
			"alive=%08x tx-start=%u\n",
			(unsigned)gen1->scheduler_base,
			(unsigned)split->runtime_alive.lmac[0].scheduler_sram_base,
			tx_started);
	}
	if (split->runtime_cpu_status_valid) {
		kern_logf_debug(KERN_LOG_CLASS_NET,
			"intel-wifi: runtime image secure-boot cpu1=%08x "
			"cpu2=%08x\n",
			(unsigned)split->runtime_cpu_status[0],
			(unsigned)split->runtime_cpu_status[1]);
	}

	/* Logs how far the runtime image's first configuration went. */
	iwifi_pci_split_runtime_log(split);

	/*
	 * Logs where the run stopped, with the last notification passed over and
	 * the interrupt causes the run saw (the first generation's CSR_INT and
	 * FH_INT).  A failure reaches the console and is reported as an I/O
	 * failure; a run that went through is a diagnostic.
	 */
	if (result != INTEL_WIFI_BOOT_SPLIT_OK) {
		kern_logf("intel-wifi: two-image boot result=%d step=%u "
			  "other-events=%u last-other=%02x/%02x stop-wait=%u "
			  "stop-register=%08x int=%08x fh-int=%08x\n",
			  result,
			  (unsigned)split->failed_step,
			  (unsigned)split->other_events,
			  (unsigned)split->last_other_group,
			  (unsigned)split->last_other_opcode,
			  (unsigned)last_wait,
			  (unsigned)last_register,
			  (unsigned)controller->command_raw_fh_causes,
			  (unsigned)controller->command_raw_hw_causes);
		return EIO;
	}
	kern_logf_debug(KERN_LOG_CLASS_NET,
		"intel-wifi: two-image boot result=%d step=%u "
		"other-events=%u last-other=%02x/%02x stop-wait=%u "
		"stop-register=%08x int=%08x fh-int=%08x\n",
		result,
		(unsigned)split->failed_step,
		(unsigned)split->other_events,
		(unsigned)split->last_other_group,
		(unsigned)split->last_other_opcode,
		(unsigned)last_wait,
		(unsigned)last_register,
		(unsigned)controller->command_raw_fh_causes,
		(unsigned)controller->command_raw_hw_causes);

	/* Succeeded: the runtime image runs; the session stop ends it. */
	return 0;
}

/*
 * Chooses the transport, the data transmit path and the interrupt kind of the
 * controller's device row.
 *
 * The AX210 generation runs on one MSI-X vector and the first generation on
 * one MSI vector; both keep their transport state in the controller.
 */
static int
iwifi_pci_transport_select(
	struct iwifi_pci_controller *controller)
{
	const struct intel_wifi_device *model;
	int result;

	/* The first generation: its transport, data queues and MSI. */
	model = controller->model;
	if (model->transport == INTEL_WIFI_TRANS_GEN1) {
		result = drv_intel_wifi_trans_gen1_init(
			&controller->trans_gen1, &controller->mmio, model);
		if (result != INTEL_WIFI_TRANS_OK)
			return EINVAL;
		drv_intel_wifi_trans_gen1_bind(&controller->trans,
					       &controller->trans_gen1, model);
		controller->tx_path.ops =
			drv_intel_wifi_trans_gen1_tx_path_ops();
		controller->tx_path.state = &controller->trans_gen1;
		controller->irq_allow = DRV_PCI_IRQ_ALLOW_MSI;
		controller->irq_type = DRV_PCI_IRQ_MSI;
		return 0;
	}

	/* Refuses a row of a transport the driver does not have. */
	if (model->transport != INTEL_WIFI_TRANS_GEN2)
		return ENODEV;

	/* The AX210 generation: its transport, data ring and MSI-X. */
	drv_intel_wifi_trans_gen2_bind(&controller->trans, &controller->transport,
				       model);
	controller->tx_path.ops = drv_intel_wifi_tx_ring_path_ops();
	controller->tx_path.state = &controller->frame_ring;
	controller->irq_allow = DRV_PCI_IRQ_ALLOW_MSIX;
	controller->irq_type = DRV_PCI_IRQ_MSIX;
	return 0;
}

/*
 * Reconciles common retirement only after all driver operations can be joined.
 */
static int
iwifi_pci_close_locked(
	struct iwifi_pci_controller *controller)
{
	struct wlan_station *station;
	uint64_t deadline;
	int log;
	int error;
	int stop_error;

	/*
	 * Denies new forwards while preserving every existing lease until it
	 * returns.
	 */
	controller->close_pending = 1U;
	controller->operation_admission_open = 0U;

	/* Joins the operations in flight. */
	deadline = iwifi_pci_lifecycle_deadline();
	error = iwifi_pci_operations_join_locked(controller, deadline);
	if (error != 0)
		return error;

	/* Takes the attached station. */
	if (controller->station_attached)
		station = controller->station;
	else
		station = NULL;

	/*
	 * Gives common retirement its own bounded window outside the callback
	 * mutex.
	 */
	mutex_unlock(&controller->lifecycle_lock);

	/* Waits for the station's close. */
	if (station == NULL) {
		error = ENODEV;
	} else {
		deadline = iwifi_pci_lifecycle_deadline();
		error = iwifi_pci_station_close_wait(station, deadline);
	}

	/* Retakes the lifecycle lock. */
	mutex_lock(&controller->lifecycle_lock);

	/* Logs a close that needs the checked stop, at most once a second. */
	if (error != 0) {
		/* Logs the error. */
		log = iwifi_pci_log_rejection(controller);
		if (log) {
			kern_logf("intel-wifi: common close requires checked "
				   "stop (%d)\n",
				   error);
		}
	}

	/*
	 * A failed inverse still requires a checked stop, never a reset under a
	 * live pin.
	 */
	if (controller->operations_active != 0U)
		return EBUSY;

	/* Stops the session while the station is quiesced. */
	stop_error = wlan_station_quiesce_begin(station);
	if (stop_error != 0)
		return stop_error;
	stop_error = iwifi_pci_session_stop(controller);
	wlan_station_quiesce_end(station);

	/* A failed stop quarantines the controller. */
	if (stop_error != 0) {
		controller->quarantined = 1U;
		return stop_error;
	}

	/*
	 * Successful global stop lets outstanding key/association inverses
	 * prove absence.
	 */
	controller->quarantined = 0U;
	mutex_unlock(&controller->lifecycle_lock);

	/* Waits for the station's close again. */
	deadline = iwifi_pci_lifecycle_deadline();
	error = iwifi_pci_station_close_wait(station, deadline);
	mutex_lock(&controller->lifecycle_lock);
	if (error == 0)
		controller->close_pending = 0U;

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Closes the epoch without losing the ability to retry an incomplete close. */
static void
iwifi_net_close(
	struct net_device *device)
{
	struct iwifi_pci_controller *controller;
	int log;
	int error;

	/* Retires carrier visibility before closing driver admission. */
	if (device == NULL)
		return;
	(void)net_device_set_carrier(device, 0);

	/* Nothing to close without a controller. */
	controller = device->driver_data;
	if (controller == NULL)
		return;
	mutex_lock(&controller->lifecycle_lock);

	/* A closed device is not restarted behind the user's back. */
	controller->net_opened = 0U;
	controller->reopen_pending = 0U;

	/* Closes the epoch between the station's stop request and its end. */
	wlan_station_stop_request(controller->station);
	error = iwifi_pci_close_locked(controller);
	wlan_station_stop_complete(controller->station, error);

	/* Logs a close left pending, at most once a second. */
	if (error != 0) {
		/* Logs the error. */
		log = iwifi_pci_log_rejection(controller);
		if (log) {
			kern_logf("intel-wifi: checked close pending (%d)\n",
				   error);
		}
	}

	mutex_unlock(&controller->lifecycle_lock);
}

/*
 * Bounds repeated rejection diagnostics while the lifecycle mutex is held:
 * reports 1 when a diagnostic may be logged now, 0 when not.
 */
static int
iwifi_pci_log_rejection(
	struct iwifi_pci_controller *controller)
{
	uint64_t now;
	uint64_t period;

	/*
	 * Keeps the first diagnostic and emits at most one retry diagnostic per
	 * second.
	 */
	now = clock_ticks();
	if (now < controller->reject_log_deadline)
		return 0;

	/* Sets the next deadline one second ahead, saturating the clock. */
	period = kern_ms_to_ticks(1000U);
	if (UINT64_MAX - now < period)
		controller->reject_log_deadline = UINT64_MAX;
	else
		controller->reject_log_deadline = now + period;

	/* A diagnostic may be logged. */
	return 1;
}

/* Keeps Ethernet conversion and CCMP framing in the common WLAN station. */
static int
iwifi_net_transmit(
	struct net_device *device,
	struct packet_buf *packet)
{
	struct iwifi_pci_controller *controller;
	struct wlan_station *station;
	int error;

	/* Refuses a missing packet. */
	if (packet == NULL)
		return EINVAL;

	/* Drops the packet of a missing device. */
	if (device == NULL) {
		packet_buf_free(packet);

		/* Reports the failure. */
		return ENODEV;
	}

	/* Drops the packet of a device without a controller. */
	controller = device->driver_data;
	if (controller == NULL) {
		packet_buf_free(packet);

		/* Reports the failure. */
		return ENODEV;
	}

	/* Opens the epoch under the lifecycle lock. */
	mutex_lock(&controller->lifecycle_lock);

	/* Enters an operation of a running, admitting controller. */
	if (!controller->runtime_active ||
	    controller->quarantined ||
	    !controller->operation_admission_open ||
	    !controller->station_attached) {
		/* A ready controller is down; any other has no device. */
		station = NULL;
		if (controller->ready)
			error = ENETDOWN;
		else
			error = ENODEV;
	} else {
		error = iwifi_pci_operation_enter_locked(controller, &station);
	}

	mutex_unlock(&controller->lifecycle_lock);

	/* Drops the packet when no operation was entered. */
	if (station == NULL) {
		packet_buf_free(packet);

		/* Reports the failure. */
		return error;
	}

	/* Hands the packet to the station and leaves the operation. */
	error = wlan_station_transmit(station, packet);
	mutex_lock(&controller->lifecycle_lock);

	iwifi_pci_operation_leave_locked(controller);

	mutex_unlock(&controller->lifecycle_lock);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

#if CONFIG_INTEL_WIFI_TEST_NMI
/*
 * Arms the forced NMI once the initial keys are active and none is armed,
 * while the budget of this boot lasts.
 */
static void
iwifi_pci_test_nmi_arm(
	struct iwifi_pci_controller *controller)
{
	/* Arms once per set of keys, within the budget of the boot. */
	if (controller->test_nmi_deadline != 0U ||
	    controller->test_nmi_count >= IWIFI_TEST_NMI_LIMIT ||
	    !iwifi_pci_keys_have_active(controller)) {
		return;
	}
	controller->test_nmi_deadline =
		clock_ticks() + kern_ms_to_ticks(IWIFI_TEST_NMI_DELAY_MS);
}

/*
 * Forces a firmware NMI once the armed time has come while the device is
 * held awake: a two-image device (the families before 9000) sets the
 * driver bit of its NMI register, the others ring the NMI bit of the
 * upper-CPU doorbell.
 */
static void
iwifi_pci_test_nmi_check(
	struct iwifi_pci_controller *controller)
{
	uint32_t address;
	uint32_t value;
	int result;
	int release_result;

	/* Nothing to do while none is armed or the time has not come. */
	if (controller->test_nmi_deadline == 0U ||
	    clock_ticks() < controller->test_nmi_deadline) {
		return;
	}

	/* Picks the device's NMI register and bit. */
	address = controller->mmio.profile.upper_cpu_prph_base +
		  IWIFI_PRPH_FIRMWARE_DOORBELL;
	value = IWIFI_FIRMWARE_DOORBELL_NMI;
	if (controller->model->boot_flow == INTEL_WIFI_BOOT_SPLIT) {
		address = IWIFI_PRPH_LEGACY_SET_NMI;
		value = IWIFI_LEGACY_SET_NMI_DRIVER;
	}

	/* Fires only once per arming. */
	controller->test_nmi_deadline = 0U;
	controller->test_nmi_count++;
	result = drv_intel_wifi_mmio_wake_hold(&controller->mmio);
	if (result == INTEL_WIFI_MMIO_OK) {
		result = drv_intel_wifi_mmio_prph_write32(&controller->mmio,
							  address, value);
		release_result =
			drv_intel_wifi_mmio_wake_release(&controller->mmio);
		if (result == INTEL_WIFI_MMIO_OK)
			result = release_result;
	}
	kern_logf("intel-wifi: test NMI fired count=%u result=%d\n",
		   controller->test_nmi_count, result);
}
#endif

/*
 * Drains up to budget runtime events, checks transmit timeouts, starts a
 * recovery on a fatal error, and reports the number of events handled.
 */
static unsigned
iwifi_net_poll_receive(
	struct net_device *device,
	unsigned budget)
{
	struct iwifi_pci_controller *controller;
	struct intel_wifi_boot_received_event event;
	struct intel_wifi_command_transaction *commands;
	uint64_t now;
	unsigned count;
	unsigned reschedule;
	unsigned pending;
	unsigned long enabled;
	int dispatch_result;
	int fatal_error;
	int result;

	/* Nothing to poll without a device or a budget. */
	if (device == NULL || budget == 0U)
		return 0U;

	/* Nothing to poll without a controller. */
	controller = device->driver_data;
	if (controller == NULL)
		return 0U;
	count = 0U;
	mutex_lock(&controller->lifecycle_lock);

	/* A poll already running is asked to poll once more. */
	if (controller->poll_active) {
		controller->poll_reschedule = 1U;
		mutex_unlock(&controller->lifecycle_lock);

		/* No event was handled here. */
		return 0U;
	}

	/* Nothing to poll on a stopped or quarantined controller. */
	if (!controller->runtime_active || controller->quarantined) {
		mutex_unlock(&controller->lifecycle_lock);

		/* No event was handled. */
		return 0U;
	}

	/* A pending recovery's error stops the loop before it starts. */
	controller->poll_active = 1U;
	if (controller->recovery_pending)
		fatal_error = controller->recovery_error;
	else
		fatal_error = 0;

	/* Handles events until the budget runs out or nothing is left. */
	while (fatal_error == 0 &&
	       count < budget &&
	       controller->runtime_active &&
	       !controller->quarantined) {
		/* Drains deferred events first. */
		if (controller->deferred_event_count != 0U) {
			/* A busy drain waits for the next poll. */
			result = iwifi_pci_deferred_event_drain_one(controller);
			if (result == EBUSY)
				break;
			if (result != 0) {
				fatal_error = result;
				break;
			}

			/* Counts the drained event. */
			count++;
			continue;
		}

		/* Reads the clock. */
		result = iwifi_pci_clock_us(controller, &now);
		if (result != 0) {
			fatal_error = EIO;
			break;
		}

		/* Receives the next event. */
		kern_memset(&event, 0, sizeof(event));

		/* Receives the next event; none arriving ends the loop. */
		result = iwifi_pci_receive_event(
			controller, now, controller->runtime_event,
			sizeof(controller->runtime_event), &event);
		if (result == INTEL_WIFI_BOOT_RECEIVE_TIMEOUT)
			break;
		if (result != INTEL_WIFI_BOOT_RECEIVE_OK) {
			commands = iwifi_pci_running_commands(controller);
			pending = 0U;
			if (commands != NULL) {
				pending = (unsigned)
					drv_intel_wifi_command_pending_count(
						commands);
			}
			kern_logf(
				"intel-wifi: runtime receive failed result=%d "
				"scan-phase=%u pending=%u\n",
				result, controller->scan_session.phase,
				pending);
			fatal_error = EIO;
			break;
		}

		/* Dispatches the event and clears its bytes. */
		dispatch_result = iwifi_pci_runtime_event_dispatch(
			controller, controller->runtime_event, event.length,
			&event);
		iwifi_pci_scrub(controller->runtime_event, event.length);

		/* A failed dispatch is fatal. */
		if (dispatch_result != 0) {
			kern_logf(
				"intel-wifi: runtime dispatch failed error=%d "
				"length=%u opcode=%02x group=%02x index=%02x "
				"queue=%02x "
				"version=%u scan-phase=%u\n",
				dispatch_result, (unsigned)event.length,
				controller->last_receive_header[4U],
				controller->last_receive_header[5U],
				controller->last_receive_header[6U],
				controller->last_receive_header[7U],
				controller->last_receive_version,
				controller->scan_session.phase);
			fatal_error = dispatch_result;
			break;
		}

		/* Counts the dispatched event. */
		count++;
	}

	/* Checks the transmit timeouts of a healthy controller. */
	if (fatal_error == 0 &&
	    controller->runtime_active &&
	    !controller->quarantined) {
		/* A failed check is fatal. */
		result = iwifi_pci_clock_us(controller, &now);
		if (result == 0)
			result = iwifi_pci_tx_timeout_check(controller, now);
		if (result == 0)
			result = iwifi_pci_cmdq_expiry_check(controller);
		if (result != 0)
			fatal_error = result;

		/* Advances the host's rate control of a healthy controller. */
		if (fatal_error == 0)
			iwifi_pci_hostrate_poll(controller, now / 1000U);
	}

#if CONFIG_INTEL_WIFI_TEST_NMI
	/* Forces the test NMI of a healthy controller when it is due. */
	if (fatal_error == 0 &&
	    controller->runtime_active &&
	    !controller->quarantined) {
		iwifi_pci_test_nmi_check(controller);
	}
#endif

	/* Runs the recovery of a fatal error. */
	if (fatal_error != 0) {
		/* Latches the error unless a recovery is already pending. */
		if (!controller->recovery_pending) {
			iwifi_pci_recovery_latch_locked(controller,
							fatal_error);
		}

		/* Runs the recovery. */
		(void)iwifi_pci_recovery_run_locked(controller);
	}

	/*
	 * Polls again for a request, a recovery, deferred events, a full budget
	 * or a latched interrupt, while receiving is enabled.
	 */
	enabled = spin_lock_irqsave(&controller->interrupt_lock);

	reschedule = 0U;
	if ((controller->poll_reschedule ||
	     controller->recovery_pending ||
	     controller->deferred_event_count != 0U ||
	     count >= budget ||
	     controller->irq_latched) &&
	    controller->receive_enabled &&
	    controller->runtime_active &&
	    !controller->quarantined) {
		reschedule = 1U;
	}

	spin_unlock_irqrestore(&controller->interrupt_lock, enabled);

	/* Ends the poll. */
	controller->poll_active = 0U;
	controller->poll_reschedule = 0U;

	mutex_unlock(&controller->lifecycle_lock);

	/* Schedules the next poll. */
	if (reschedule)
		net_device_schedule_poll(device);

	/* Reports the number of events handled. */
	return count;
}

/*
 * Admits a WLAN ioctl by the controller's state and hands it to the common
 * station.
 */
static int
iwifi_net_ioctl(
	struct net_device *device,
	unsigned long request,
	void *argument)
{
	struct iwifi_pci_controller *controller;
	int log;
	int result;

	/* Refuses a missing device. */
	if (device == NULL)
		return ENODEV;

	/* Refuses a device without a controller. */
	controller = device->driver_data;
	if (controller == NULL)
		return ENODEV;
	mutex_lock(&controller->lifecycle_lock);

	/*
	 * Admits the queries, and a disconnect of a stopped session, always;
	 * any other request needs a running controller.
	 */
	if (!controller->station_attached || controller->detaching) {
		result = ENODEV;
	} else if (request == SIOCGWLANSTATUS ||
		   request == SIOCGWLANSCAN ||
		   request == SIOCGWLANBSS ||
		   (request == SIOCSWLANDISCONNECT &&
		    controller->session_stopped)) {
		result = 0;
	} else if (request == SIOCSWLANDISCONNECT &&
		   !controller->quarantined &&
		   (controller->recovery_pending ||
		    controller->recovery_running)) {
		/*
		 * A disconnect that arrives while recovery is stopping the
		 * session waits for it: the session ends stopped and the retry
		 * is admitted then.  EBUSY is the retryable answer; ENETDOWN
		 * made networkd's cleanup after a refused key fail, and the
		 * user read "Network is down" instead of the refusal.
		 */
		result = EBUSY;
	} else if (!controller->runtime_active ||
		   controller->quarantined ||
		   controller->recovery_pending ||
		   controller->recovery_running) {
		result = ENETDOWN;
	} else {
		result = 0;
	}

	/* Logs a refused connect, at most once a second. */
	if (request == SIOCSWLANCONNECT && result != 0) {
		/* Logs the controller's state. */
		log = iwifi_pci_log_rejection(controller);
		if (log) {
			kern_logf("intel-wifi: connect ioctl rejected "
				   "result=%d runtime=%u "
				   "quarantined=%u recovery=%u/%u attached=%u "
				   "detaching=%u\n",
				   result, controller->runtime_active,
				   controller->quarantined,
				   controller->recovery_pending,
				   controller->recovery_running,
				   controller->station_attached,
				   controller->detaching);
		}
	}

	mutex_unlock(&controller->lifecycle_lock);

	/* Reports the refusal. */
	if (result != 0)
		return result;

	/* Hands the request to the station. */
	result = wlan_station_ioctl(device, request, argument);
	if (result != 0)
		return result;

	/* Succeeded. */
	return 0;
}

/* Frees the controller only after the last removed net-device reference. */
static void
iwifi_net_release(
	void *driver_data)
{
	struct iwifi_pci_controller *controller;

	/* Nothing to free without a controller. */
	controller = driver_data;
	if (controller == NULL)
		return;

	/* Clears and frees the controller. */
	iwifi_pci_scrub(controller, sizeof(*controller));
	kern_free(controller);
}

/* Starts one finite asynchronous firmware scan on the selected channel. */
static int
iwifi_radio_scan_channel_start(
	void *context,
	uint64_t generation,
	uint32_t step_index,
	uint32_t channel,
	uint64_t deadline)
{
	struct iwifi_pci_controller *controller;
	uint64_t now;
	int present;
	int cache_result;
	int result;

	/* Refuses a missing controller. */
	controller = context;
	if (controller == NULL)
		return ENODEV;

	/*
	 * Refuses an unset generation, a channel out of range and no deadline.
	 */
	if (generation == 0U || channel > UINT8_MAX || deadline == 0U)
		return EINVAL;

	/* Checks the controller under the lifecycle lock. */
	mutex_lock(&controller->lifecycle_lock);

	/* Refuses a controller that cannot scan now. */
	if (!controller->ready ||
	    controller->detaching ||
	    controller->quarantined ||
	    controller->close_pending ||
	    controller->recovery_pending ||
	    controller->recovery_running ||
	    !controller->runtime_active ||
	    !controller->scan_initialized ||
	    !controller->station_attached ||
	    controller->station == NULL) {
		/* A ready controller is down; any other has no device. */
		if (controller->ready)
			result = ENETDOWN;
		else
			result = ENODEV;
		mutex_unlock(&controller->lifecycle_lock);

		/* Reports the failure. */
		return result;
	}

	/* Refuses a step beyond the scan's channels. */
	if (step_index >= controller->scan_session.full_profile.channel_count) {
		mutex_unlock(&controller->lifecycle_lock);

		/* Reports the failure. */
		return EINVAL;
	}

	/* Refuses a channel the scan does not cover. */
	present = iwifi_pci_scan_channel_present(controller, (uint8_t)channel);
	if (!present) {
		mutex_unlock(&controller->lifecycle_lock);

		/* Reports the failure. */
		return EINVAL;
	}

	/* Reads the clock. */
	result = iwifi_pci_clock_us(controller, &now);

	/*
	 * Common starts a fresh staging set for each scan generation.  Preserve
	 * the published set until this entire generation completes
	 * successfully.
	 */
	if (result == 0 && (!controller->bss_staging_initialized ||
			    controller->bss_staging_generation != generation)) {
		/* Starts an empty staging cache for the generation. */
		iwifi_pci_bss_staging_discard(controller);
		cache_result = drv_intel_wifi_bss_cache_init(
			&controller->bss_staging_cache,
			controller->hardware_epoch);
		if (cache_result == INTEL_WIFI_BSS_OK)
			result = 0;
		else
			result = EIO;
		if (result == 0) {
			controller->bss_staging_initialized = 1U;
			controller->bss_staging_generation = generation;
		}
	}

	/* Starts the channel's scan. */
	if (result == 0) {
		result = drv_intel_wifi_scan_session_begin_channel(
			&controller->scan_session, generation, (uint8_t)channel,
			now);
	} else {
		result = INTEL_WIFI_SCAN_SESSION_FAILED;
	}

	/* Records the step, or discards the staging set of a failed start. */
	if (result == INTEL_WIFI_SCAN_SESSION_OK)
		controller->scan_step_index = step_index;
	else
		iwifi_pci_bss_staging_discard(controller);

	mutex_unlock(&controller->lifecycle_lock);

	/* Reports the failure. */
	result = iwifi_pci_scan_result_errno(result);
	if (result != 0)
		return result;

	/* Succeeded: the channel's scan runs. */
	return 0;
}

/* Retires the matching asynchronous scan or requests a bounded retry. */
static int
iwifi_radio_scan_stop(
	void *context,
	uint64_t generation)
{
	struct iwifi_pci_controller *controller;
	uint64_t now;
	uint8_t phase;
	int error;
	int result;

	/* Refuses a missing controller. */
	controller = context;
	if (controller == NULL)
		return ENODEV;

	/* Refuses an unset generation. */
	if (generation == 0U)
		return EINVAL;

	/* Checks the scan under the lifecycle lock. */
	mutex_lock(&controller->lifecycle_lock);

	/* Refuses a recovery that has not started. */
	if (controller->recovery_pending && !controller->recovery_running) {
		mutex_unlock(&controller->lifecycle_lock);

		/* Reports the failure. */
		return ENETDOWN;
	}

	/* Nothing runs on a stopped runtime or without a scan session. */
	if (!controller->runtime_active || !controller->scan_initialized) {
		mutex_unlock(&controller->lifecycle_lock);

		/* Succeeded. */
		return 0;
	}

	/* Nothing runs without a scan generation. */
	if (controller->scan_session.common_generation == 0U) {
		mutex_unlock(&controller->lifecycle_lock);

		/* Succeeded. */
		return 0;
	}

	/* Refuses another generation's scan. */
	if (controller->scan_session.common_generation != generation) {
		mutex_unlock(&controller->lifecycle_lock);

		/* Reports the failure. */
		return ESTALE;
	}

	/* An idle session has nothing to stop. */
	phase = controller->scan_session.phase;
	if (phase == INTEL_WIFI_SCAN_SESSION_IDLE) {
		mutex_unlock(&controller->lifecycle_lock);

		/* Succeeded. */
		return 0;
	}

	/*
	 * Takes a finished scan's result, or expires and aborts a running one.
	 */
	if (phase == INTEL_WIFI_SCAN_SESSION_TERMINAL) {
		result = controller->scan_session.terminal_result;
	} else {
		/* Expires the session at the current time. */
		error = iwifi_pci_clock_us(controller, &now);
		if (error != 0) {
			result = INTEL_WIFI_SCAN_SESSION_FAILED;
		} else {
			result = drv_intel_wifi_scan_session_expire(
				&controller->scan_session, now);
		}

		/* Aborts a session that is still running. */
		phase = controller->scan_session.phase;
		if (result == INTEL_WIFI_SCAN_SESSION_OK &&
		    phase == INTEL_WIFI_SCAN_SESSION_RUNNING) {
			result = drv_intel_wifi_scan_session_abort(
				&controller->scan_session, generation, now);
		}
	}

	/* A scan still stopping is retried. */
	if (result == INTEL_WIFI_SCAN_SESSION_OK ||
	    result == INTEL_WIFI_SCAN_SESSION_BUSY) {
		mutex_unlock(&controller->lifecycle_lock);

		/* Reports the failure. */
		return EBUSY;
	}

	/* A completed scan publishes the set after its last channel. */
	if (result == INTEL_WIFI_SCAN_SESSION_COMPLETE) {
		/* Publishes after the final step. */
		if (controller->scan_step_index + 1U ==
		    controller->scan_session.full_profile.channel_count) {
			/*
			 * A set already published needs no second publication.
			 */
			if (!controller->bss_staging_initialized &&
			    controller->bss_published_generation == generation) {
				error = 0;
			} else {
				error = iwifi_pci_bss_staging_publish(
					controller, generation);
			}

			/*
			 * A scan that completed proves the epoch works:
			 * restarts count from zero again.
			 */
			if (error == 0)
				controller->reopen_attempts = 0U;
		} else {
			/*
			 * One common generation spans every channel.  Keep
			 * private metadata from earlier channels until the
			 * final step publishes the complete set; association
			 * may select any of those BSSes.
			 */
			error = 0;
		}

		mutex_unlock(&controller->lifecycle_lock);

		/* Reports the failure. */
		if (error != 0)
			return error;

		/* Succeeded: the channel's scan is retired. */
		return 0;
	}

	/* An aborted or repeated scan is retired. */
	if (result == INTEL_WIFI_SCAN_SESSION_ABORTED ||
	    result == INTEL_WIFI_SCAN_SESSION_DUPLICATE) {
		iwifi_pci_bss_staging_discard(controller);
		mutex_unlock(&controller->lifecycle_lock);

		/* Succeeded. */
		return 0;
	}

	/*
	 * An expired or failed command leaves firmware ownership ambiguous, and
	 * a timed-out command poisons the command transaction until a device
	 * reset.  The whole epoch is stopped by the poll's recovery owner, not
	 * here inside the common scan timer, and the recovery then has the
	 * retirement thread start a new epoch.  Until the stop, this
	 * call answers ENETDOWN to the common retry; after it, the runtime is
	 * inactive and the retry succeeds, so no producer is stranded behind the
	 * common WLAN barrier.
	 */
	error = iwifi_pci_scan_result_errno(result);
	kern_logf("intel-wifi: scan stop generation=%u phase=%u result=%d "
		   "error=%d; recovering\n",
		   (unsigned)generation, phase, result, error);
	iwifi_pci_bss_staging_discard(controller);
	iwifi_pci_recovery_latch_locked(controller, error);

	mutex_unlock(&controller->lifecycle_lock);

	/*
	 * Failed: the scan is over and the stop is retried after the recovery.
	 */
	if (error != 0)
		return error;

	/*
	 * Failed without a mapped reason: still retryable after the recovery.
	 */
	return EIO;
}

/*
 * Starts a connection to bss: builds the association profile and runs the
 * authentication stage of the firmware's association session.
 */
static int
iwifi_radio_connect_start(
	void *context,
	uint64_t generation,
	const struct wlan_bss_record *bss,
	uint64_t deadline)
{
	struct iwifi_pci_controller *controller;
	struct intel_wifi_assoc_profile profile;
	uint64_t now;
	uint64_t ticks;
	int log;
	int result;

	/* Refuses a missing controller. */
	controller = context;
	if (controller == NULL) {
		kern_logf("intel-wifi: connect refused: no controller\n");
		return ENODEV;
	}

	/* Refuses an unset generation, a missing BSS and an unset deadline. */
	if (generation == 0U || bss == NULL || deadline == 0U) {
		kern_logf("intel-wifi: connect refused: an argument is unset "
			   "(no BSS when both are set) generation=%llu "
			   "deadline=%llu\n",
			   (unsigned long long)generation,
			   (unsigned long long)deadline);
		return EINVAL;
	}

	/* Refuses a deadline that has passed. */
	ticks = clock_ticks();
	if (ticks >= deadline) {
		kern_logf("intel-wifi: connect refused: the deadline passed "
			   "now=%llu deadline=%llu\n",
			   (unsigned long long)ticks,
			   (unsigned long long)deadline);
		return EINVAL;
	}
	mutex_lock(&controller->lifecycle_lock);

	/* Refuses a stopped runtime and a connection already in progress. */
	if (!controller->runtime_active ||
	    controller->close_pending ||
	    controller->quarantined ||
	    controller->recovery_pending ||
	    controller->recovery_running ||
	    !controller->tx_ring_allocated ||
	    controller->association_initialized ||
	    controller->connection_generation != 0U) {
		/* Logs the refusal, at most once a second. */
		log = iwifi_pci_log_rejection(controller);
		if (log) {
			kern_logf("intel-wifi: connect admission rejected "
				   "runtime=%u "
				   "quarantined=%u recovery=%u/%u tx-ring=%u "
				   "association=%u "
				   "generation=%u\n",
				   controller->runtime_active,
				   controller->quarantined,
				   controller->recovery_pending,
				   controller->recovery_running,
				   controller->tx_ring_allocated,
				   controller->association_initialized,
				   (unsigned)controller->connection_generation);
		}

		/* A running controller is busy; any other is down. */
		if (controller->runtime_active)
			result = EBUSY;
		else
			result = ENETDOWN;
		mutex_unlock(&controller->lifecycle_lock);

		/* Reports the refusal. */
		return result;
	}

	/* Builds the profile and reads the clock. */
	kern_memset(&profile, 0, sizeof(profile));
	result = iwifi_pci_assoc_profile(controller, bss, generation, &profile);
	if (result == 0)
		result = iwifi_pci_clock_us(controller, &now);

	/* Records the connection and starts its key state. */
	if (result == 0) {
		controller->connection_generation = generation;
		controller->control_deadline_ticks = deadline;

		/* Starts the key state; a failure is an I/O failure. */
		result = drv_intel_wifi_key_state_init(
			&controller->keys, controller->hardware_epoch,
			generation);
		if (result == INTEL_WIFI_KEY_OK)
			controller->keys_initialized = 1U;
		else
			result = EIO;
	}

	/* Runs the authentication stage of the association session. */
	if (result == 0) {
		/* Begins the session and drives it. */
		result = drv_intel_wifi_assoc_begin(
			&controller->association,
			iwifi_pci_running_api(controller),
			&profile, generation,
			controller->hardware_epoch, now);
		if (result == INTEL_WIFI_ASSOC_OK) {
			controller->association_initialized = 1U;
			result = drv_intel_wifi_assoc_drive(
				&controller->association, &iwifi_assoc_ops,
				controller);
		}

		/* Logs a session that stopped before the stage ended. */
		if (result != INTEL_WIFI_ASSOC_AUTH_READY) {
			kern_logf(
				"intel-wifi: association drive stopped "
				"result=%d "
				"phase=%u step=%u failure=%d resources=%08x\n",
				result, controller->association.phase,
				controller->association.step,
				controller->association.failure,
				controller->association.resources);
		}

		/* Translates the session's result. */
		result = iwifi_pci_assoc_result_errno(result);
	}

	/*
	 * Undoes a failed start: a rolled-back session clears the connection,
	 * and any other one fails the keys closed.
	 */
	if (result != 0 && controller->association_initialized) {
		/* Clears a connection whose session rolled back cleanly. */
		if (controller->association.phase ==
			    INTEL_WIFI_ASSOC_PHASE_IDLE &&
		    !drv_intel_wifi_tx_path_enabled(&controller->tx_path) &&
		    drv_intel_wifi_tx_path_pending_count(&controller->tx_path) ==
			    0U &&
		    !controller->data_ring.enabled &&
		    controller->data_ring.pending_count == 0U) {
			iwifi_pci_connection_clear(controller);
		} else {
			result = iwifi_pci_key_fail_closed(controller, result);
		}
	} else if (result != 0 && controller->connection_generation != 0U) {
		iwifi_pci_connection_clear(controller);
	}

	/* Logs the outcome. */
	if (result != 0) {
		kern_logf("intel-wifi: association start failed result=%d "
			   "phase=%u step=%u failure=%d resources=%08x\n",
			   result, controller->association.phase,
			   controller->association.step,
			   controller->association.failure,
			   controller->association.resources);
	} else {
		kern_logf_debug(KERN_LOG_CLASS_NET,
			"intel-wifi: association hardware ready "
			"generation=%u\n",
			(unsigned)generation);
	}

	/* Clears the profile. */
	iwifi_pci_scrub(&profile, sizeof(profile));

	mutex_unlock(&controller->lifecycle_lock);

	/* Reports the failure. */
	if (result != 0)
		return result;

	/* Succeeded: the station may authenticate. */
	return 0;
}

/* Rolls back the connection of generation. */
static int
iwifi_radio_disconnect(
	void *context,
	uint64_t generation)
{
	struct iwifi_pci_controller *controller;
	int log;
	int result;

	/* Refuses a missing controller. */
	controller = context;
	if (controller == NULL)
		return ENODEV;

	/* Refuses an unset generation. */
	if (generation == 0U)
		return EINVAL;
	mutex_lock(&controller->lifecycle_lock);

	/* Refuses a recovery that has not started; otherwise rolls back. */
	if (controller->recovery_pending && !controller->recovery_running) {
		result = ENETDOWN;
	} else {
		/* Rolls the session back under the lifecycle deadline. */
		controller->control_deadline_ticks =
			iwifi_pci_lifecycle_deadline();
		result = iwifi_pci_assoc_rollback(controller, generation);

		/* Logs a failed rollback, at most once a second. */
		if (result != 0) {
			log = iwifi_pci_log_rejection(controller);
			if (log) {
				kern_logf("intel-wifi: association rollback "
					   "failed generation=%u result=%d "
					   "phase=%u step=%u failure=%d\n",
					   (unsigned)generation, result,
					   controller->association.phase,
					   controller->association.step,
					   controller->association.failure);
			}
		}

		/* A failure of a live connection fails the keys closed. */
		if (result != 0 &&
		    result != ESTALE &&
		    controller->runtime_active) {
			result = iwifi_pci_key_fail_closed(controller, result);
		}
	}

	mutex_unlock(&controller->lifecycle_lock);

	/* Reports the failure. */
	if (result != 0)
		return result;

	/* Succeeded. */
	return 0;
}

/* Sends one management frame of the connection of generation. */
static int
iwifi_radio_management_transmit(
	void *context,
	uint64_t generation,
	const uint8_t *frame,
	size_t length,
	uint64_t deadline)
{
	struct iwifi_pci_controller *controller;
	struct intel_wifi_tx_request request;
	unsigned attempt;
	int log;
	int result;

	/* Refuses a missing controller. */
	controller = context;
	if (controller == NULL)
		return ENODEV;

	/* Refuses an unset generation, an empty frame and an unset deadline. */
	if (generation == 0U || frame == NULL || length == 0U || deadline == 0U)
		return EINVAL;
	mutex_lock(&controller->lifecycle_lock);

	/* Refuses a stopped runtime, a disabled ring and another connection. */
	if (!controller->runtime_active ||
	    controller->close_pending ||
	    controller->recovery_pending ||
	    controller->recovery_running ||
	    !drv_intel_wifi_tx_path_enabled(&controller->tx_path) ||
	    controller->connection_generation != generation) {
		/* Logs the refusal, at most once a second. */
		log = iwifi_pci_log_rejection(controller);
		if (log) {
			kern_logf("intel-wifi: management TX rejected "
				   "runtime=%u "
				   "recovery=%u/%u ring=%u "
				   "expected-generation=%u generation=%u\n",
				   controller->runtime_active,
				   controller->recovery_pending,
				   controller->recovery_running,
				   (unsigned)drv_intel_wifi_tx_path_enabled(
					   &controller->tx_path),
				   (unsigned)controller->connection_generation,
				   (unsigned)generation);
		}

		/* Refuses the frame. */
		result = ENETDOWN;
	} else {
		/* Describes the frame. */
		kern_memset(&request, 0, sizeof(request));
		request.connection_generation = generation;
		request.frame = frame;
		request.length = length;
		request.frame_class = INTEL_WIFI_TX_FRAME_MANAGEMENT;
		if (controller->selected_metadata.channel > 14U)
			request.band_5ghz = 1U;
		else
			request.band_5ghz = 0U;

		/* Retries with a fresh cookie while the cookie is in use. */
		result = EEXIST;
		attempt = 0U;
		while (attempt < INTEL_WIFI_TX_RING_DESCRIPTOR_SLOTS &&
		       result == EEXIST) {
			/*
			 * Takes the next cookie, counting down and skipping 0.
			 */
			if (controller->next_management_cookie == 0U)
				controller->next_management_cookie = UINT64_MAX;
			request.cookie = controller->next_management_cookie--;
			result = iwifi_pci_tx_submit(controller, &request,
						     deadline, 0,
						     IWIFI_RING_MANAGEMENT);
			attempt++;
		}
	}

	mutex_unlock(&controller->lifecycle_lock);

	/* Reports the failure. */
	if (result != 0)
		return result;

	/* Succeeded: the frame is queued. */
	return 0;
}

/*
 * Runs the association stage of the session with the access point's answer,
 * then sets the multicast filter and the power configuration (an older
 * image's stage sends both itself).
 */
static int
iwifi_radio_association_set(
	void *context,
	uint64_t generation,
	const uint8_t bssid[6],
	uint16_t aid,
	uint64_t deadline)
{
	struct iwifi_pci_controller *controller;
	struct intel_wifi_assoc_update update;
	uint64_t now;
	uint64_t ticks;
	int legacy;
	int same;
	int result;

	/* Refuses a missing controller. */
	controller = context;
	if (controller == NULL)
		return ENODEV;

	/*
	 * Refuses an unset generation, a missing BSSID, an association id out
	 * of range and an unset deadline.
	 */
	if (generation == 0U ||
	    bssid == NULL ||
	    aid == 0U ||
	    aid > 2007U ||
	    deadline == 0U) {
		return EINVAL;
	}

	/* Refuses a deadline that has passed. */
	ticks = clock_ticks();
	if (ticks >= deadline)
		return EINVAL;
	mutex_lock(&controller->lifecycle_lock);

	/* Refuses a stopped runtime, a missing session and another network. */
	result = 0;
	if (!controller->runtime_active ||
	    controller->close_pending ||
	    controller->recovery_pending ||
	    controller->recovery_running ||
	    !controller->association_initialized ||
	    !controller->selected_bss_valid) {
		result = ENETDOWN;
	} else if (controller->connection_generation != generation) {
		result = ESTALE;
	} else {
		/* Refuses another BSSID. */
		same = kern_memcmp(bssid, controller->selected_metadata.bssid,
				   6U);
		if (same != 0)
			result = ESTALE;
	}

	/* Runs the association stage and configures the association. */
	if (result == 0) {
		/* Describes the access point's answer. */
		kern_memset(&update, 0, sizeof(update));
		update.association_id = aid;
		update.dtim_period = controller->selected_metadata.dtim_period;
		update.dtim_count = controller->selected_metadata.dtim_count;
		update.beacon_arrive_time =
			controller->selected_metadata.beacon_arrive_time;
		update.beacon_timestamp = controller->selected_metadata.beacon_timestamp;

		/* Adds the link the association agreed, when there is one. */
		result = iwifi_pci_link_update(controller, &update.link);

		/* Runs the stage under the caller's deadline. */
		if (result == 0)
			result = iwifi_pci_clock_us(controller, &now);
		if (result == 0) {
			/* Begins the stage and drives it. */
			controller->control_deadline_ticks = deadline;
			result = drv_intel_wifi_assoc_begin_update(
				&controller->association, &update, generation,
				controller->hardware_epoch, now);
			if (result == INTEL_WIFI_ASSOC_OK) {
				result = drv_intel_wifi_assoc_drive(
					&controller->association,
					&iwifi_assoc_ops, controller);
			}

			/* Requires the session to end associated. */
			result = iwifi_pci_assoc_result_errno(result);
			if (result == 0 &&
			    controller->association.phase !=
				    INTEL_WIFI_ASSOC_PHASE_ASSOCIATED) {
				result = EIO;
			}

			/*
			 * A two-image device's data queue now builds aggregates
			 * for a QoS link; the transport numbers the QoS data
			 * of the connection from here.
			 */
			if (result == 0 && update.link.qos != 0U &&
			    controller->model->boot_flow ==
				    INTEL_WIFI_BOOT_SPLIT) {
				result = iwifi_pci_data_queue_aggregate(
					controller);
			}

			/*
			 * Sets the multicast filter and the power configuration;
			 * an older image's association stage already sent both.
			 */
			legacy = 0;
			if (controller->association.station_api ==
			    INTEL_WIFI_STATION_API_LEGACY) {
				legacy = 1;
			}

			/* Sets the multicast filter. */
			if (result == 0 && !legacy) {
				/* Configures it and logs a failure. */
				result = iwifi_pci_mcast_filter_configure(
					controller, deadline);
				if (result != 0) {
					kern_logf(
						"intel-wifi: post-association "
						"multicast configuration "
						"failed (%d)\n",
						result);
				}
			}

			/* Sets the power configuration. */
			if (result == 0 && !legacy) {
				/* Configures it and logs a failure. */
				result = iwifi_pci_mac_power_configure(
					controller, deadline);
				if (result != 0) {
					kern_logf(
						"intel-wifi: post-association "
						"power configuration failed "
						"(%d)\n",
						result);
				}
			}

			/*
			 * Lets the firmware choose the rate of the data, at
			 * 20 MHz until the keys are set.
			 */
			if (result == 0 && !legacy)
				iwifi_pci_ratefw_configure(controller, 0);

			/*
			 * Starts the host's rate control of an older image,
			 * at 20 MHz until the keys are set.
			 */
			if (result == 0 && legacy)
				iwifi_pci_hostrate_start(controller);

			/* A failure fails the keys closed. */
			if (result != 0) {
				result = iwifi_pci_key_fail_closed(controller,
								   result);
			}
		}

		/* Clears the answer. */
		iwifi_pci_scrub(&update, sizeof(update));
	}

	mutex_unlock(&controller->lifecycle_lock);

	/* Reports the failure. */
	if (result != 0)
		return result;

	/* Succeeded: the station is associated. */
	return 0;
}

/*
 * Turns the aggregation of a two-image device's data queue on in the
 * transport once the association stage has set the firmware's queue up
 * for it.  The queue is empty: no frame of the connection was queued yet.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * sta.c (iwl_mvm_sta_alloc_queue, iwl_mvm_sta_tx_agg_oper): a data queue is
 * set up as an aggregation queue from the start, and the driver numbers its
 * QoS data for the connection's life.
 */
static int
iwifi_pci_data_queue_aggregate(
	struct iwifi_pci_controller *controller)
{
	struct intel_wifi_trans_gen1 *gen1;
	int result;

	/* Refuses a transport of another generation. */
	gen1 = drv_intel_wifi_trans_gen1_of(&controller->trans);
	if (gen1 == NULL)
		return EIO;

	/* Turns the aggregation on. */
	result = drv_intel_wifi_trans_gen1_txq_aggregate(
		gen1, INTEL_WIFI_GEN1_AGGREGATE_QUEUE, 1U, NULL);
	if (result != INTEL_WIFI_TRANS_OK) {
		kern_logf("intel-wifi: data queue aggregation failed "
			  "result=%d\n",
			  result);
		return EIO;
	}

	/* Succeeded: the queue numbers the QoS data. */
	return 0;
}

/* Rolls back the association of generation. */
static int
iwifi_radio_association_clear(
	void *context,
	uint64_t generation,
	uint64_t deadline)
{
	struct iwifi_pci_controller *controller;
	int result;

	/* Refuses a missing controller. */
	controller = context;
	if (controller == NULL)
		return ENODEV;

	/* Refuses an unset generation and an unset deadline. */
	if (generation == 0U || deadline == 0U)
		return EINVAL;
	mutex_lock(&controller->lifecycle_lock);

	/* Refuses a recovery that has not started; otherwise rolls back. */
	if (controller->recovery_pending && !controller->recovery_running) {
		result = ENETDOWN;
	} else {
		/* A failure of a live connection fails the keys closed. */
		controller->control_deadline_ticks = deadline;
		result = iwifi_pci_assoc_rollback(controller, generation);
		if (result != 0 &&
		    result != ESTALE &&
		    controller->runtime_active) {
			result = iwifi_pci_key_fail_closed(controller, result);
		}
	}

	mutex_unlock(&controller->lifecycle_lock);

	/* Reports the failure. */
	if (result != 0)
		return result;

	/* Succeeded: the association is rolled back. */
	return 0;
}

/* Sends one frame of the connection, checking its key when it is encrypted. */
static int
iwifi_radio_frame_transmit(
	void *context,
	const struct wlan_radio_tx_request *request)
{
	struct iwifi_pci_controller *controller;
	struct intel_wifi_tx_request tx;
	const struct wlan_link_capabilities *link;
	unsigned ring_index;
	int split;
	int result;

	/* Refuses a missing controller. */
	controller = context;
	if (controller == NULL)
		return ENODEV;
	split = controller->model->boot_flow == INTEL_WIFI_BOOT_SPLIT;

	/*
	 * Refuses a missing request, unset generation and cookie, an empty
	 * frame and an unset deadline.
	 */
	if (request == NULL ||
	    request->generation == 0U ||
	    request->cookie == 0U ||
	    request->frame == NULL ||
	    request->length == 0U ||
	    request->deadline_ticks == 0U) {
		return EINVAL;
	}

	/* Checks the controller under the lifecycle lock. */
	mutex_lock(&controller->lifecycle_lock);

	/* Refuses a stopped runtime, a disabled ring and another connection. */
	if (!controller->runtime_active ||
	    controller->close_pending ||
	    controller->recovery_pending ||
	    controller->recovery_running ||
	    !drv_intel_wifi_tx_path_enabled(&controller->tx_path)) {
		result = ENETDOWN;
	} else if (controller->connection_generation != request->generation) {
		result = ESTALE;
	} else {
		/* Describes the frame. */
		kern_memset(&tx, 0, sizeof(tx));
		tx.connection_generation = request->generation;
		tx.cookie = request->cookie;
		tx.key_generation = request->key_generation;
		tx.packet_number = request->packet_number;
		tx.frame = request->frame;
		tx.length = request->length;
		tx.encrypted = request->encrypted;
		tx.key_index = request->key_index;
		if ((request->flags & WLAN_RADIO_TX_YIELD) != 0U)
			tx.yield = 1U;
		if (controller->selected_metadata.channel > 14U)
			tx.band_5ghz = 1U;
		else
			tx.band_5ghz = 0U;

		/*
		 * Leaves the rate of a data frame to the firmware once it has
		 * accepted the connection's rate configuration; a two-image
		 * device sends from the station's rate table once it has
		 * accepted the host's table.
		 */
		tx.firmware_rate = 0U;
		if (split) {
			if (controller->hostrate_generation != 0U &&
			    controller->hostrate_generation ==
				    request->generation) {
				tx.firmware_rate = 1U;
			}
		} else if (controller->ratefw_generation != 0U &&
			   controller->ratefw_generation ==
				   request->generation) {
			tx.firmware_rate = 1U;
		}

		/*
		 * A two-image device's transport keeps the data queue for the
		 * QoS data of a QoS link.
		 */
		link = iwifi_pci_link(controller);
		if (split && link != NULL && (link->flags & WLAN_LINK_QOS) != 0U)
			tx.qos_link = 1U;

		/* Translates the frame class; refuses any other. */
		if (request->frame_class == WLAN_RADIO_FRAME_MANAGEMENT)
			tx.frame_class = INTEL_WIFI_TX_FRAME_MANAGEMENT;
		else if (request->frame_class == WLAN_RADIO_FRAME_EAPOL)
			tx.frame_class = INTEL_WIFI_TX_FRAME_EAPOL;
		else if (request->frame_class == WLAN_RADIO_FRAME_DATA)
			tx.frame_class = INTEL_WIFI_TX_FRAME_DATA;
		else
			result = EINVAL;

		/* Checks the key of an encrypted frame and queues the frame. */
		if (request->frame_class == WLAN_RADIO_FRAME_MANAGEMENT ||
		    request->frame_class == WLAN_RADIO_FRAME_EAPOL ||
		    request->frame_class == WLAN_RADIO_FRAME_DATA) {
			/* Refuses a key that does not match the frame. */
			result = 0;
			if (request->encrypted) {
				/* A frame without a key state has no key. */
				if (controller->keys_initialized) {
					result = drv_intel_wifi_key_state_tx_validate(
						&controller->keys,
						request->generation,
						request->key_generation,
						request->key_index,
						request->packet_number,
						controller->hardware_epoch);
				} else {
					result = INTEL_WIFI_KEY_MISSING;
				}

				/* Translates the key state's result. */
				result = iwifi_pci_key_result_errno(result);

				/*
				 * An older image takes the pairwise key with the
				 * frame; another key is not kept for it.
				 */
				if (result == 0 &&
				    iwifi_pci_key_legacy(controller)) {
					if (controller->tx_key_generation == 0U ||
					    controller->tx_key_generation !=
						    request->key_generation) {
						result = ESTALE;
					} else {
						tx.key = controller->tx_key;
					}
				}
			}

			/*
			 * Queues the frame: QoS data on the ring of its TID,
			 * every other frame on the management ring.  Only TID
			 * 0 has a queue.  A two-image device has no data ring:
			 * its transmit path takes the data queue's frames too.
			 */
			ring_index = IWIFI_RING_MANAGEMENT;
			if (result == 0 && request->tid != WLAN_TID_NONE) {
				if (request->tid != IWIFI_DATA_TID)
					result = EINVAL;
				else if (!split)
					ring_index = IWIFI_RING_DATA;
			}
			if (result == 0) {
				result = iwifi_pci_tx_submit(
					controller, &tx,
					request->deadline_ticks, 1, ring_index);
			}
		}

		/* Clears the description. */
		iwifi_pci_scrub(&tx, sizeof(tx));
	}

	mutex_unlock(&controller->lifecycle_lock);

	/* Reports the failure. */
	if (result != 0)
		return result;

	/* Succeeded: the frame is queued. */
	return 0;
}

/*
 * Installs one pairwise or group key, and activates the first complete pair
 * of the initial handshake.
 */
static int
iwifi_radio_key_install(
	void *context,
	const struct wlan_radio_key_request *request)
{
	struct iwifi_pci_controller *controller;
	struct iwifi_pci_staged_key *staged;
	struct intel_wifi_key_request key;
	uint8_t index;
	uint64_t group_generation;
	uint64_t now;
	int active_before;
	int active;
	int valid;
	int state_result;
	int result;

	/* Refuses a missing controller. */
	controller = context;
	if (controller == NULL)
		return ENODEV;

	/*
	 * Refuses a missing request, unset generations and an unset deadline.
	 */
	if (request == NULL ||
	    request->generation == 0U ||
	    request->key_generation == 0U ||
	    request->deadline_ticks == 0U) {
		return EINVAL;
	}

	/* Refuses a deadline that has passed. */
	now = clock_ticks();
	if (now >= request->deadline_ticks)
		return EINVAL;

	/*
	 * Refuses another kind, an index out of range, and a pairwise key at any
	 * index but 0.
	 */
	if ((request->kind != WLAN_RADIO_KEY_PAIRWISE &&
	     request->kind != WLAN_RADIO_KEY_GROUP) ||
	    request->key_index >= INTEL_WIFI_KEY_INDEX_LIMIT ||
	    (request->kind == WLAN_RADIO_KEY_PAIRWISE &&
	     request->key_index != 0U)) {
		return EINVAL;
	}

	/* Checks the controller under the lifecycle lock. */
	mutex_lock(&controller->lifecycle_lock);

	/*
	 * Refuses a stopped runtime, a stale connection and a foreign address.
	 */
	kern_memset(&key, 0, sizeof(key));
	result = 0;
	if (!controller->runtime_active ||
	    controller->close_pending ||
	    controller->recovery_pending ||
	    controller->recovery_running ||
	    !controller->keys_initialized) {
		result = ENETDOWN;
	} else if (controller->connection_generation != request->generation) {
		result = ESTALE;
	} else {
		/*
		 * Refuses a request whose addresses are not the connection's.
		 */
		valid = iwifi_pci_key_request_address_valid(controller, request);
		if (!valid)
			result = EINVAL;
	}

	/* Stages, programs and activates the key. */
	if (result == 0) {
		/* Copies the request into the private key. */
		key.connection_generation = request->generation;
		key.key_generation = request->key_generation;
		key.receive_packet_number = request->receive_packet_number;
		key.key_index = request->key_index;
		if (request->kind == WLAN_RADIO_KEY_PAIRWISE)
			key.kind = INTEL_WIFI_KEY_PAIRWISE;
		else
			key.kind = INTEL_WIFI_KEY_GROUP_KEY;
		kern_memcpy(key.key, request->key, sizeof(key.key));

		/* Selects the key's staging slot. */
		if (key.kind == INTEL_WIFI_KEY_PAIRWISE)
			staged = &controller->staged_pairwise_key;
		else
			staged = &controller->staged_group_key[key.key_index];
		active_before = iwifi_pci_keys_have_active(controller);

		/* A key that is already active needs nothing more. */
		if ((key.kind == INTEL_WIFI_KEY_PAIRWISE &&
		     controller->keys.active_pairwise == key.key_generation) ||
		    (key.kind == INTEL_WIFI_KEY_GROUP_KEY &&
		     controller->keys.active_group[key.key_index] ==
			     key.key_generation)) {
			result = 0;
		} else {
			/* Stages the key and records it as installed. */
			result = iwifi_pci_staged_key_store(staged, &key);
			if (result == 0) {
				state_result = drv_intel_wifi_key_state_installed(
					&controller->keys, &key,
					controller->hardware_epoch);
			} else {
				state_result = INTEL_WIFI_KEY_INVALID;
			}

			/* A repeat of an installed key is not a failure. */
			if (result == 0 &&
			    state_result != INTEL_WIFI_KEY_OK &&
			    state_result != INTEL_WIFI_KEY_DUPLICATE) {
				result = iwifi_pci_key_result_errno(
					state_result);
			}

			/*
			 * Initial keys must be live before common sends its
			 * first M4. Replacement keys remain private until
			 * keys_activate().
			 */
			if (result == 0 && !active_before) {
				result = iwifi_pci_staged_key_program(
					controller, staged,
					request->deadline_ticks);
			}
		}

		/*
		 * The initial common handshake installs pairwise then group
		 * keys but has no separate activation callback.  Activate that
		 * first complete pair only after both firmware ACKs.
		 */
		active = 1;
		if (result == 0)
			active = iwifi_pci_keys_have_active(controller);
		if (result == 0 &&
		    !active &&
		    controller->staged_pairwise_key.valid &&
		    controller->staged_pairwise_key.programmed) {
			/* Finds the first programmed group key. */
			group_generation = 0U;
			index = 0U;
			while (index < INTEL_WIFI_KEY_INDEX_LIMIT &&
			       group_generation == 0U) {
				/* Takes a programmed group key's generation. */
				if (controller->staged_group_key[index].valid &&
				    controller->staged_group_key[index]
					    .programmed) {
					group_generation =
						controller
							->staged_group_key
								[index]
							.request.key_generation;
				}

				/* Moves to the next slot. */
				index++;
			}

			/* Activates the pair once a group key is programmed. */
			if (group_generation != 0U) {
				/* Records the pair as the active keys. */
				state_result = drv_intel_wifi_key_state_activate(
					&controller->keys,
					request->generation,
					controller->staged_pairwise_key
						.request.key_generation,
					group_generation,
					controller->hardware_epoch);
				result = iwifi_pci_key_result_errno(
					state_result);

				/* Forgets the staged keys of an active pair. */
				if (result == 0) {
					iwifi_pci_staged_key_clear(
						&controller
							 ->staged_pairwise_key);
					for (index = 0U;
					     index <
					     INTEL_WIFI_KEY_INDEX_LIMIT;
					     index++) {
						iwifi_pci_staged_key_clear(
							&controller->staged_group_key
								 [index]);
					}
				}
			}
		}

		/* A failure after programming fails the keys closed. */
		if (result != 0 && staged != NULL && staged->programmed)
			result = iwifi_pci_key_fail_closed(controller, result);

		/*
		 * Lets the rate control use the link's width once the initial
		 * pair is active.
		 */
		if (result == 0) {
			iwifi_pci_ratefw_widen(controller);
			iwifi_pci_hostrate_widen(controller);
		}

#if CONFIG_INTEL_WIFI_TEST_NMI
		if (result == 0)
			iwifi_pci_test_nmi_arm(controller);
#endif
	}

	/* Clears the private copy of the key. */
	iwifi_pci_scrub(&key, sizeof(key));

	mutex_unlock(&controller->lifecycle_lock);

	/* Reports the failure. */
	if (result != 0)
		return result;

	/* Succeeded: the key is installed. */
	return 0;
}

/* Removes one pairwise or group key from the firmware and the key state. */
static int
iwifi_radio_key_delete(
	void *context,
	uint64_t generation,
	enum wlan_radio_key_kind kind,
	uint8_t key_index,
	uint64_t key_generation,
	uint64_t deadline)
{
	struct iwifi_pci_controller *controller;
	struct iwifi_pci_staged_key *staged;
	enum intel_wifi_key_kind private_kind;
	uint8_t command[INTEL_WIFI_KEY_COMMAND_SIZE];
	size_t length;
	int active_match;
	int programmed;
	int retired_match;
	int remove;
	int state_result;
	int result;

	/* Refuses a missing controller. */
	controller = context;
	if (controller == NULL)
		return ENODEV;

	/*
	 * Refuses unset generations and deadline, another kind, an index out of
	 * range, and a pairwise key at any index but 0.
	 */
	if (generation == 0U ||
	    key_generation == 0U ||
	    deadline == 0U ||
	    (kind != WLAN_RADIO_KEY_PAIRWISE && kind != WLAN_RADIO_KEY_GROUP) ||
	    key_index >= INTEL_WIFI_KEY_INDEX_LIMIT ||
	    (kind == WLAN_RADIO_KEY_PAIRWISE && key_index != 0U)) {
		return EINVAL;
	}

	/* Translates the kind. */
	if (kind == WLAN_RADIO_KEY_PAIRWISE)
		private_kind = INTEL_WIFI_KEY_PAIRWISE;
	else
		private_kind = INTEL_WIFI_KEY_GROUP_KEY;
	kern_memset(command, 0, sizeof(command));
	mutex_lock(&controller->lifecycle_lock);

	/*
	 * A proven global stop retired every key, including the core's pending
	 * inverse.
	 */
	if (controller->session_stopped) {
		result = 0;
	} else if (!controller->runtime_active ||
		   (controller->recovery_pending &&
		    !controller->recovery_running) ||
		   !controller->keys_initialized) {
		result = ENETDOWN;
	} else if (controller->connection_generation != generation) {
		result = ESTALE;
	} else {
		/* Selects the key's staging slot. */
		if (private_kind == INTEL_WIFI_KEY_PAIRWISE)
			staged = &controller->staged_pairwise_key;
		else
			staged = &controller->staged_group_key[key_index];

		/* Notes whether the firmware holds the key as staged. */
		programmed = 0;
		if (staged->valid &&
		    staged->request.key_generation == key_generation &&
		    staged->programmed) {
			programmed = 1;
		}

		/* Notes whether the key is the active one. */
		active_match = 0;
		if (private_kind == INTEL_WIFI_KEY_PAIRWISE) {
			/* Compares with the active pairwise key. */
			if (controller->keys.active_pairwise == key_generation)
				active_match = 1;
		} else if (controller->keys.active_group[key_index] ==
			   key_generation) {
			active_match = 1;
		}

		/* Notes whether the key is the one an activation retired. */
		retired_match = 0;
		if (private_kind == INTEL_WIFI_KEY_PAIRWISE) {
			/* Compares with the retired pairwise key. */
			if (controller->retired_pairwise_key_generation ==
			    key_generation) {
				retired_match = 1;
			}
		} else if (controller->retired_group_key_generation
				   [key_index] == key_generation) {
			retired_match = 1;
		}

		/*
		 * The firmware holds the key when it is programmed, active, or
		 * a retired group key still to be removed.
		 */
		remove = 0;
		if (programmed ||
		    active_match ||
		    (retired_match &&
		     private_kind == INTEL_WIFI_KEY_GROUP_KEY &&
		     controller->retired_group_key_remove[key_index])) {
			remove = 1;
		}

		/* The transmit path no longer takes a pairwise key removed. */
		if (private_kind == INTEL_WIFI_KEY_PAIRWISE &&
		    key_generation == controller->tx_key_generation) {
			iwifi_pci_tx_key_clear(controller);
		}

		/* Encodes the removal of a key the firmware holds. */
		result = 0;
		length = 0U;
		if (remove) {
			state_result = iwifi_pci_key_remove_encode(
				controller, key_generation, private_kind,
				key_index, command, &length);
			result = iwifi_pci_key_result_errno(state_result);
		}

		/* Sends the removal. */
		if (result == 0 && remove) {
			result = iwifi_pci_key_command(controller, command,
						       length, deadline);
		}

		/* Records the removal of a staged or active key. */
		if (result == 0 &&
		    ((staged->valid &&
		      staged->request.key_generation == key_generation) ||
		     active_match)) {
			state_result = drv_intel_wifi_key_state_removed(
				&controller->keys, generation, private_kind,
				key_index, key_generation,
				controller->hardware_epoch);
			result = iwifi_pci_key_result_errno(state_result);
		}

		/* Forgets the staged key. */
		if (result == 0 &&
		    staged->valid &&
		    staged->request.key_generation == key_generation) {
			iwifi_pci_staged_key_clear(staged);
		}

		/* Forgets the retired key. */
		if (result == 0 && retired_match) {
			/* Clears the retired generation of the key's kind. */
			if (private_kind == INTEL_WIFI_KEY_PAIRWISE) {
				controller->retired_pairwise_key_generation =
					0U;
			} else {
				controller->retired_group_key_generation
					[key_index] = 0U;
				controller
					->retired_group_key_remove[key_index] =
					0U;
			}
		}

		/* A failure on a key the firmware may hold fails closed. */
		if (result != 0 &&
		    (programmed || active_match || retired_match)) {
			result = iwifi_pci_key_fail_closed(controller, result);
		}
	}

	/* Clears the encoded command. */
	drv_intel_wifi_key_command_scrub(command);

	mutex_unlock(&controller->lifecycle_lock);

	/* Reports the failure. */
	if (result != 0)
		return result;

	/* Succeeded: the key is removed. */
	return 0;
}

/*
 * Activates a staged pairwise and group key pair, retiring the keys it
 * replaces.
 */
static int
iwifi_radio_keys_activate(
	void *context,
	uint64_t generation,
	uint64_t pairwise_key_generation,
	uint64_t group_key_generation,
	uint64_t deadline)
{
	struct iwifi_pci_controller *controller;
	struct iwifi_pci_staged_key *group;
	uint64_t old_group[INTEL_WIFI_KEY_INDEX_LIMIT];
	uint64_t old_pairwise;
	uint64_t now;
	uint8_t group_index;
	uint8_t index;
	int command_crossed;
	int state_result;
	int result;

	/* Refuses a missing controller. */
	controller = context;
	if (controller == NULL)
		return ENODEV;

	/* Refuses unset generations and an unset deadline. */
	if (generation == 0U ||
	    pairwise_key_generation == 0U ||
	    group_key_generation == 0U ||
	    deadline == 0U) {
		return EINVAL;
	}

	/* Refuses a deadline that has passed. */
	now = clock_ticks();
	if (now >= deadline)
		return EINVAL;
	mutex_lock(&controller->lifecycle_lock);

	/* Refuses a stopped runtime and a stale connection. */
	if (!controller->runtime_active ||
	    controller->close_pending ||
	    controller->recovery_pending ||
	    controller->recovery_running ||
	    !controller->keys_initialized) {
		result = ENETDOWN;
	} else if (controller->connection_generation != generation) {
		result = ESTALE;
	} else {
		/* Finds the staged group key of the generation. */
		group = NULL;
		group_index = 0U;
		while (group_index < INTEL_WIFI_KEY_INDEX_LIMIT &&
		       group == NULL) {
			/* Takes the slot that holds the generation. */
			if (controller->staged_group_key[group_index].valid &&
			    controller->staged_group_key[group_index]
					    .request.key_generation ==
				    group_key_generation) {
				group = &controller->staged_group_key
						 [group_index];
			} else {
				group_index++;
			}
		}

		/* Remembers the keys the activation replaces. */
		old_pairwise = controller->keys.active_pairwise;
		kern_memcpy(old_group, controller->keys.active_group,
		       sizeof(old_group));
		command_crossed = 0;

		/* Programs a group key the firmware does not hold yet. */
		result = 0;
		if (group != NULL && !group->programmed) {
			command_crossed = 1;
			result = iwifi_pci_staged_key_program(controller, group,
							      deadline);
		}

		/* Programs a pairwise key the firmware does not hold yet. */
		if (result == 0 &&
		    controller->staged_pairwise_key.valid &&
		    controller->staged_pairwise_key.request.key_generation ==
			    pairwise_key_generation &&
		    !controller->staged_pairwise_key.programmed) {
			command_crossed = 1;
			result = iwifi_pci_staged_key_program(
				controller, &controller->staged_pairwise_key,
				deadline);
		}

		/* Records the pair as the active keys. */
		if (result == 0) {
			state_result = drv_intel_wifi_key_state_activate(
				&controller->keys, generation,
				pairwise_key_generation,
				group_key_generation,
				controller->hardware_epoch);
			result = iwifi_pci_key_result_errno(state_result);
		}

		/* Retires the replaced keys and forgets the staged ones. */
		if (result == 0) {
			/* Retires a replaced pairwise key. */
			if (old_pairwise != 0U &&
			    old_pairwise != pairwise_key_generation) {
				controller->retired_pairwise_key_generation =
					old_pairwise;
			}

			/* Retires each replaced group key. */
			for (index = 0U; index < INTEL_WIFI_KEY_INDEX_LIMIT;
			     index++) {
				/*
				 * A key in another slot must still be removed.
				 */
				if (old_group[index] != 0U &&
				    old_group[index] != group_key_generation) {
					controller->retired_group_key_generation
						[index] = old_group[index];
					if (index != group_index) {
						controller->retired_group_key_remove
							[index] = 1U;
					} else {
						controller->retired_group_key_remove
							[index] = 0U;
					}
				}
			}

			/* Forgets the staged keys. */
			iwifi_pci_staged_key_clear(
				&controller->staged_pairwise_key);
			for (index = 0U; index < INTEL_WIFI_KEY_INDEX_LIMIT;
			     index++) {
				iwifi_pci_staged_key_clear(
					&controller->staged_group_key[index]);
			}
		} else if (command_crossed) {
			/*
			 * A failure after a key command fails the keys closed.
			 */
			result = iwifi_pci_key_fail_closed(controller, result);
		}

		/* Clears the copy of the replaced keys. */
		iwifi_pci_scrub(old_group, sizeof(old_group));

		/* Lets the rate control use the link's width once keys are set. */
		if (result == 0) {
			iwifi_pci_ratefw_widen(controller);
			iwifi_pci_hostrate_widen(controller);
		}

#if CONFIG_INTEL_WIFI_TEST_NMI
		if (result == 0)
			iwifi_pci_test_nmi_arm(controller);
#endif
	}

	mutex_unlock(&controller->lifecycle_lock);

	/* Reports the failure. */
	if (result != 0)
		return result;

	/* Succeeded: the pair is active. */
	return 0;
}

/*
 * The common work pin retains this context; hardware access stays serialized.
 */
static int
iwifi_radio_stop_retry(
	void *context)
{
	struct iwifi_pci_controller *controller;
	int error;

	/* Retries the close under the lifecycle lock. */
	controller = context;
	mutex_lock(&controller->lifecycle_lock);

	error = iwifi_pci_close_locked(controller);

	mutex_unlock(&controller->lifecycle_lock);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Starts a new epoch a recovery asked for.
 *
 * Runs on the WLAN retirement thread with the station's work pin held and no
 * common lease, so the close inside the open can join common retirement.
 */
static int
iwifi_radio_restart(
	void *context)
{
	struct iwifi_pci_controller *controller;
	unsigned attempt;
	int error;

	/* Refuses a missing controller. */
	controller = context;
	if (controller == NULL)
		return ENODEV;
	mutex_lock(&controller->lifecycle_lock);

	/*
	 * A request the user's close or open replaced, or a detach, needs
	 * nothing.
	 */
	if (!controller->reopen_pending ||
	    !controller->net_opened ||
	    controller->detaching) {
		controller->reopen_pending = 0U;
		mutex_unlock(&controller->lifecycle_lock);

		/* Succeeded: nothing was owed. */
		return 0;
	}

	/* Counts this restart against the bound before it runs. */
	controller->reopen_pending = 0U;
	controller->reopen_attempts++;
	attempt = controller->reopen_attempts;

	/* Retires the stopped epoch and starts a new one, as an open does. */
	error = iwifi_pci_open_locked(controller, 1);
	/* A restart that failed is told on the console. */
	if (error != 0) {
		kern_logf("intel-wifi: restarted after recovery attempt=%u error=%d\n",
			   attempt, error);
	} else {
		kern_logf_debug(KERN_LOG_CLASS_NET,
			"intel-wifi: restarted after recovery attempt=%u error=%d\n",
			attempt, error);
	}

	/*
	 * A failed start is tried again on a later pass, within the same bound.
	 */
	if (error != 0 && error != ECANCELED)
		iwifi_pci_reopen_request_locked(controller);

	/* Lets the poll and the timers in again. */
	mutex_unlock(&controller->lifecycle_lock);

	/* Reports the failure; a later pass or the user's cycle tries again. */
	if (error != 0)
		return error;

	/* Succeeded: scans and joins are admitted again. */
	return 0;
}

/* Stops the session and quarantines a controller whose stop failed. */
static int
iwifi_radio_quiesce(
	void *context)
{
	struct iwifi_pci_controller *controller;
	int error;

	/* Refuses a missing controller. */
	controller = context;
	if (controller == NULL)
		return ENODEV;
	mutex_lock(&controller->lifecycle_lock);

	/* Stops the session; a failed stop quarantines the controller. */
	error = iwifi_pci_session_stop(controller);
	if (error != 0)
		controller->quarantined = 1U;

	mutex_unlock(&controller->lifecycle_lock);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Erases temporary and terminal controller-owned identity/state bytes. */
static void
iwifi_pci_scrub(
	void *memory,
	size_t length)
{
	volatile uint8_t *byte;

	/* Clears every byte through a volatile pointer. */
	byte = memory;
	while (length != 0U) {
		*byte++ = 0U;
		length--;
	}
}
