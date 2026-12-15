/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x controller: the state of one adapter shared by the driver's
 * hardware-facing files (pci, mmio, dma, mcuq, fwload, txrx, radio,
 * recover).
 *
 * One controller exists per attached PCI function, from attach to detach.
 * Its lifecycle lock serializes the firmware, the rings, the MCU transport
 * and the connection copy; the interrupt lock covers only the interrupt
 * latch; the MMIO lock covers only the remap window.  Lock order:
 * lifecycle, then MMIO.  The interrupt lock is taken with no other lock.
 * Reports to the WLAN layer are made with the lifecycle lock dropped.
 *
 * Fields are grouped by the file that writes them.  A later stage adds the
 * fields it needs to its own group only.
 */

#ifndef KERN_DRIVERS_MT792X_INTERNAL_H
#define KERN_DRIVERS_MT792X_INTERNAL_H

#include <stddef.h>
#include <stdint.h>

#include <drivers/generic/dma.h>
#include <drivers/pci/pci.h>
#include <drivers/kapi/lock.h>
#include <drivers/kapi/net/wlan.h>
#include <drivers/kapi/net/wlan-link.h>

#include "mt792x-caps.h"
#include "mt792x-devices.h"
#include "mt792x-fwfile.h"
#include "mt792x-publish.h"
#include "mt792x-mcu.h"
#include "mt792x-report.h"
#include "mt792x-ring.h"
#include "mt792x-token.h"

/*
 * The buffer sizes of the rings and the number of transmit tokens.
 *
 * A token buffer holds the frame's TXD and TXP (MT792X_TXWI_SIZE) and then
 * the frame; the data ring's descriptors point into token buffers, so a
 * TXD and TXP live as long as their token.  Token slot s (the slot
 * drv_mt792x_token_slot() names) owns bytes s * MT792X_TX_TOKEN_BUFFER_SIZE
 * up to (s + 1) * MT792X_TX_TOKEN_BUFFER_SIZE of token_buffers; the table
 * has MT792X_TX_TOKEN_COUNT slots.  An MCU slot holds one command's
 * headers and payload; an FWDL slot one firmware piece.
 */
#define MT792X_RX_BUFFER_SIZE 4096U
#define MT792X_TX_TOKEN_BUFFER_SIZE 2560U
#define MT792X_TX_TOKEN_COUNT 256U
#define MT792X_MCU_SLOT_SIZE 2112U
#define MT792X_FWDL_SLOT_SIZE 4096U

/* How many adapters the driver keeps in its registry at once. */
#define MT792X_CONTROLLER_MAX 4U

/* The lost-token watchdog: a token out this long is a stalled transmitter. */
#define MT792X_TOKEN_STALL_MS 5000U

/*
 * The MCU transport limits: async slots, queued unsolicited events, the
 * firmware's answer limit (only its expiry is fatal), and how long a
 * parked sequence number stays unused (the firmware limit, so a late
 * answer is never taken for another command's; an answer frees it
 * earlier).
 */
#define MT792X_MCU_ASYNC_MAX 8U
#define MT792X_MCU_EVENT_QUEUE_MAX 16U
#define MT792X_MCU_TIMEOUT_MS 3000U
#define MT792X_MCU_SEQ_QUIET_MS 3000U

/* How many unified command numbers have their first answer logged. */
#define MT792X_MCU_ANSWER_ID_MAX 32U

/* Whom an async command's answer is for (struct mt792x_mcu_async). */
#define MT792X_MCU_PURPOSE_IGNORE 0U
#define MT792X_MCU_PURPOSE_ORPHAN 1U
#define MT792X_MCU_PURPOSE_RX_BA 2U
#define MT792X_MCU_PURPOSE_TX_BA_ON 3U
#define MT792X_MCU_PURPOSE_TX_BA_OFF 4U

/* The controller's lifecycle. */
enum mt792x_state {
	MT792X_STATE_ATTACHED = 1,
	MT792X_STATE_PUBLISHED = 2,
	MT792X_STATE_STARTING = 3,
	MT792X_STATE_RUNNING = 4,
	MT792X_STATE_STOPPING = 5,
	MT792X_STATE_RECOVERING = 6,
	MT792X_STATE_STOPPED_FOR_RESTART = 7,
	MT792X_STATE_QUARANTINED = 8
};

/* What made the firmware epoch fatal; the first cause wins. */
enum mt792x_fatal {
	MT792X_FATAL_NONE = 0,
	MT792X_FATAL_MCU_ERROR = 1,
	MT792X_FATAL_COREDUMP = 2,
	MT792X_FATAL_COMMAND_TIMEOUT = 3,
	MT792X_FATAL_TX_STALL = 4,
	MT792X_FATAL_RING_INDEX = 5,
	MT792X_FATAL_DMA_BUSY = 6,
	MT792X_FATAL_TEST = 7
};

/* The ring roles, the index into the controller's ring arrays. */
enum mt792x_ring_role {
	MT792X_RING_TX_DATA = 0,
	MT792X_RING_TX_MCU = 1,
	MT792X_RING_TX_FWDL = 2,
	MT792X_RING_TX_COUNT = 3
};
enum mt792x_rx_role {
	MT792X_RING_RX_EVENT = 0,
	MT792X_RING_RX_EVENT2 = 1,
	MT792X_RING_RX_DATA = 2,
	MT792X_RING_RX_DATA2 = 3,
	MT792X_RING_RX_COUNT = 4
};

/*
 * The MMIO access state (written by mt792x-mmio): the BAR mapping, the
 * remap layout and the remap register's cached value.
 */
struct mt792x_mmio {
	volatile uint8_t *base;
	size_t size;
	const struct mt792x_remap_layout *remap;
	struct spinlock lock;
	uint32_t l1_cached;
	uint32_t l2_cached;
	uint8_t l1_valid;
	uint8_t l2_valid;
	uint64_t refusal_log_ticks;
	uint32_t refusal_count;
	uint8_t refusal_logged;
	uint8_t reserved_mmio[3];
	/* How many accesses went through the L2 window (a layout that restores the remap register only). */
	uint32_t l2_accesses;
	/* The first restore of the remap register: what it held, the selection it took and what it held after. */
	uint32_t restore_before;
	uint32_t restore_selected;
	uint32_t restore_after;
	uint8_t restore_logged;
	uint8_t reserved_restore[3];
};

/*
 * One transmit ring's memory and indexes (written by mt792x-dma, txrx).
 * slots and slot_size are the per-slot buffers of the MCU and FWDL rings
 * (slot_size 0 for the data ring); slot_token records the token of each
 * data slot (0 for none).
 */
struct mt792x_tx_ring {
	uint8_t hw_index;
	uint8_t present;
	uint16_t reserved;
	struct mt792x_tx_ring_state state;
	struct drv_dma_buffer descriptors;
	struct drv_dma_buffer slots;
	uint32_t slot_size;
	uint16_t slot_token[MT792X_RING_COUNT_MAX];
	uint64_t last_progress_ticks;
	uint8_t index_refusals;
	uint8_t reserved2[7];
	uint64_t index_log_ticks;
};

/* One receive ring's memory and indexes. */
struct mt792x_rx_ring {
	uint8_t hw_index;
	uint8_t present;
	uint16_t reserved;
	struct mt792x_rx_ring_state state;
	struct drv_dma_buffer descriptors;
	struct drv_dma_buffer buffers;
};

/*
 * What the receive-ring service counted and when it last logged (written by
 * mt792x-txrx).
 *
 * The three txfree_* counters are the TX-free entries whose token the
 * table refused, by reason; complete_lost counts completions the report
 * queue had no entry for.  rx_errors counts receive descriptors and
 * packets that could not be read, rx_other the packets of a kind the driver
 * ignores, rx_undeliverable the frames the chip or the WLAN layer cannot
 * take (damaged, translated, aggregated), rx_plain_mismatch the delivered
 * plain frames of a station with a key that the chip flagged as a cipher
 * mismatch, rx_dropped the frames lost for
 * lack of a frame slot or a report entry, and rx_data_stops how many times
 * a data ring stopped for lack of a frame slot.  high_token_seen is set
 * once a token above 0x1fff has come back.  A log tick of 0 means the line
 * was never written.
 */
struct mt792x_txrx_counts {
	unsigned txfree_range;
	unsigned txfree_unused;
	unsigned txfree_stale;
	unsigned complete_lost;
	unsigned rx_errors;
	unsigned rx_other;
	unsigned rx_undeliverable;
	unsigned rx_plain_mismatch;
	unsigned rx_dropped;
	unsigned rx_data_stops;
	/* How many event packets' ring descriptor lengths were logged this epoch. */
	unsigned event_lengths_logged;
	/* How many delivered frames came from hardware band 1 (a 5 GHz result of a row with two bands). */
	unsigned rx_band1_frames;
	/* How many TX-free notices were logged word by word (connac3). */
	unsigned txfree_raw_logged;
	uint64_t refusal_log_ticks;
	uint64_t complete_log_ticks;
	uint8_t high_token_seen;
	uint8_t reserved_counts[7];
};

/*
 * One command whose answer is outstanding outside the waited path: an async
 * command, or a waited command whose caller gave up before the firmware's
 * limit (purpose MT792X_MCU_PURPOSE_ORPHAN; its answer is dropped).
 */
struct mt792x_mcu_async {
	uint8_t in_use;
	uint8_t seq;
	uint8_t tid;
	uint8_t purpose;
	uint64_t deadline_ticks;
	uint64_t generation;
	struct mt792x_mcu_command command;
};

/* The MCU transport (written by mt792x-mcuq). */
struct mt792x_mcuq {
	uint8_t seq_counter;
	uint8_t waiting;
	uint8_t waited_seq;
	uint8_t halted;
	uint8_t answer_ready;
	uint8_t reserved[3];
	struct mt792x_mcu_command waited_command;
	int32_t waited_status;
	uint8_t answer[MT792X_MCU_PAYLOAD_MAX];
	size_t answer_length;
	struct mt792x_mcu_async async[MT792X_MCU_ASYNC_MAX];
	uint8_t event_queue[MT792X_MCU_EVENT_QUEUE_MAX][MT792X_RX_BUFFER_SIZE / 8];
	size_t event_length[MT792X_MCU_EVENT_QUEUE_MAX];
	unsigned event_head;
	unsigned event_count;
	uint64_t seq_quiet_until[16];
	unsigned events_dropped;
	unsigned quiet_answers;
	unsigned unmatched_answers;
	unsigned ignore_expired;
	unsigned seq_exhausted;
	unsigned events_malformed;
	int answer_error;
	uint64_t ignore_log_ticks;
	/* How many answers' event header lengths were logged this epoch. */
	unsigned answers_logged;
	uint8_t coredump_logged;
	uint8_t reserved_queue[7];
	/* How many firmware log or debug events arrived since the controller was made. */
	unsigned debug_events;
	/* The unified commands whose first answer was logged (their numbers) and how many there are. */
	uint16_t answer_ids_logged[MT792X_MCU_ANSWER_ID_MAX];
	uint8_t answer_id_count;
	uint8_t reserved_answers[7];
};

/* The connection copy of one WLAN generation (written by mt792x-radio). */
struct mt792x_connection {
	uint64_t generation;
	uint8_t active;
	uint8_t associated;
	uint8_t keyed;
	uint8_t roc_granted;
	uint8_t roc_token;
	uint8_t has_link;
	uint8_t band;
	uint8_t channel;
	uint16_t ap_wcid;
	uint16_t aid;
	uint8_t bssid[6];
	uint64_t pairwise_key_generation;
	uint64_t group_key_generation;
	uint64_t pending_pairwise_key_generation;
	uint64_t pending_group_key_generation;
	struct wlan_link_capabilities link;
	uint8_t tx_ba_state[WLAN_TID_DATA_COUNT];
	uint8_t rx_ba_state[WLAN_TID_DATA_COUNT];
	uint8_t tx_ba_draining[WLAN_TID_DATA_COUNT];
	uint64_t tx_ba_deadline[WLAN_TID_DATA_COUNT];
	uint16_t tx_next_sequence[WLAN_TID_DATA_COUNT];
	uint8_t group_record;
	uint8_t reserved[7];
	/* The access point's signal in dBm from the scan that found it (0 when unknown). */
	int32_t rssi_dbm;
	/* The basic rates of the BSS as legacy_rates bits, set with the association. */
	uint16_t basic_rates;
	uint16_t beacon_interval;
	/* What the firmware holds for the connection: the BSS, the access point's record, a channel reservation. */
	uint8_t bss_bound;
	uint8_t ap_record;
	uint8_t roc_held;
	uint8_t reserved_connection[5];
	/* The keys installed for a rekey, held until the WLAN layer activates them (the chip holds none of them yet); their generations are pending_*_key_generation. */
	uint8_t pending_pairwise_key[16];
	uint8_t pending_group_key[16];
	uint8_t pending_group_key_index;
	uint8_t reserved_keys[7];
	/* The sequence number each TID's transmit block-ack session starts at, noted when its preparation ends. */
	uint16_t tx_ba_start[WLAN_TID_DATA_COUNT];
	/* The hardware band index of the connection: the row's value for the channel's band, then (rows whose band_mode is not SINGLE) the band a channel reservation's grant names. */
	uint8_t band_index;
	/* The security the BSS information tells the firmware: MT792X_BSS_SECURITY_OPEN until the connection's first key, MT792X_BSS_SECURITY_CCMP from then on. */
	uint8_t security;
	uint8_t reserved_band[6];
	/* How many beacon losses the firmware reported before the association, which are counted and logged only. */
	uint32_t beacon_loss_early;
	uint32_t reserved_loss;
	/* The firmware watches the access point's beacons: the beacon filter was sent and not yet aborted. */
	uint8_t beacon_filter;
	uint8_t reserved_filter[7];
};

/* One adapter. */
struct mt792x_controller {
	/* Written by mt792x-pci. */
	struct drv_pci_device *pci;
	const struct mt792x_device *row;
	const struct mt792x_device *pci_row;
	struct mt792x_identity identity;
	struct drv_pci_mapping bar;
	struct drv_pci_irq irq;
	void *irq_cookie;
	struct drv_dma_device *dma;
	struct net_device *net_device;
	struct wlan_station *station;
	struct mutex lifecycle_lock;
	struct spinlock interrupt_lock;
	enum mt792x_state state;
	uint8_t irq_latched;
	uint8_t irq_enabled;
	uint8_t session_stopped;
	uint8_t restart_attempts;
	uint8_t poll_reschedule;
	uint8_t reporting;
	uint8_t reserved_pci[2];
	uint32_t irq_mask;
	uint64_t epoch;
	struct mt792x_report_queue *reports;
	struct drv_pci_enable_state enable_state;
	struct drv_pci_bar original_bar;
	uint8_t bar_claimed;
	uint8_t bar_mapped;
	uint8_t state_saved;
	uint8_t bar_moved;
	uint8_t irq_allocated;
	uint8_t irq_established;
	uint8_t registered;
	uint8_t driver_data_set;
	/* Whether the net device is registered, the station attached, a detach under way. */
	uint8_t net_live;
	uint8_t station_attached;
	uint8_t detaching;
	uint8_t reserved_publish;
	/* The claim the publication thread holds on the adapter; see mt792x-publish.h. */
	struct mt792x_publish_state publish;
	/* The MCU notice causes the poll acknowledged, and when it last logged one. */
	unsigned mcu_notices;
	uint64_t mcu_notice_log_ticks;

	/* Written by mt792x-mmio. */
	struct mt792x_mmio mmio;

	/* Written by mt792x-dma and mt792x-txrx. */
	struct mt792x_tx_ring tx[MT792X_RING_TX_COUNT];
	struct mt792x_rx_ring rx[MT792X_RING_RX_COUNT];
	struct mt792x_token_table tokens;
	struct drv_dma_buffer token_buffers;
	struct mt792x_txrx_counts txrx_counts;

	/* Written by mt792x-mcuq. */
	struct mt792x_mcuq mcuq;

	/* Written by mt792x-fwload. */
	struct mt792x_ram_info ram_info;
	struct mt792x_patch_info patch_info;
	struct mt792x_nic_caps nic;
	uint8_t firmware_cnm;
	uint8_t scan_seq;
	uint8_t hw_type;
	uint8_t reserved_fw;
	/* How many tries the last firmware start took (1 or 2). */
	uint8_t fwload_attempts;
	/* Whether the chip reported the power-on state before the download. */
	uint8_t fwload_power_seen;
	/* How many CLC rules the last firmware start sent. */
	uint16_t fwload_clc_rules;

	/* Written by mt792x-radio. */
	struct mt792x_connection connection;
	uint64_t scan_generation;
	uint32_t scan_step;
	uint8_t scan_active;
	uint8_t scan_hw_seq;
	uint8_t reserved_radio[2];
	/* Whether a channel scan awaits its scan-done event. */
	uint8_t scan_outstanding;
	/* Whether the scan-done with an unexpected number was logged. */
	uint8_t scan_mismatch_logged;
	/* How many scan-done events were logged for their raw payload. */
	uint8_t scan_done_logged;
	/* How many scan-done events that end no channel (connac3: no BASIC TLV) were logged for their raw payload. */
	uint8_t scan_partial_logged;
	/* How many events of an unhandled identifier were logged. */
	uint8_t event_unhandled_logged;
	/* Scan-done events that came with no scan outstanding. */
	unsigned scan_done_stale;
	/* Scan-done events accepted although their number did not match. */
	unsigned scan_done_loose;
	/* Transmit-done events of the firmware, which are only counted. */
	unsigned tx_done_events;
	/* The last number given to a channel reservation. */
	uint8_t roc_token_seq;
	uint8_t reserved_roc[7];
	/*
	 * Where the radio builds the commands that do not fit a small stack
	 * buffer (the scan request is over 1 KB).  Used with the lifecycle lock
	 * held, one command at a time; the command is copied to the ring before
	 * the lock is released.
	 */
	uint8_t radio_payload[MT792X_MCU_PAYLOAD_MAX];
	/* When a command that did not fit was last logged. */
	uint64_t radio_build_log_ticks;

	/* Written by mt792x-recover. */
	enum mt792x_fatal fatal;
	int fatal_detail;
	uint8_t recovering;
	uint8_t quarantined;
	uint8_t restart_pending;
	uint8_t reserved_recover;
	/* Whether a restart is owed after a recovery: set when the recovery ends, cleared by the restart, a close or an open. */
	uint8_t restart_owed;
	/* The test fatal's schedule (CONFIG_MT792X_TEST_FATAL): 0 idle, 1 waiting to fire, 2 fired and waiting for the report, 3 done for this connection. */
	uint8_t test_state;
	/* How many test fatals were raised since boot. */
	uint8_t test_count;
	uint8_t reserved_recover2[5];
	/* When the test fatal's current step is due. */
	uint64_t test_due_ticks;
};

#endif
